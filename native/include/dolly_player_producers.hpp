#pragma once
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <utility>
#include <cstdint>
#include <mutex>
#include <optional>

namespace dolly::player_capture {
template <unsigned Capacity> class CaptureEventSlots {
    std::array<std::atomic<unsigned>, Capacity> references{};
    std::atomic<unsigned> cursor{0};

public:
    std::optional<unsigned> acquire() {
        const auto first = cursor.fetch_add(1, std::memory_order_relaxed) % Capacity;
        for (unsigned n = 0; n < Capacity; ++n) {
            const auto index = (first + n) % Capacity;
            unsigned free = 0;
            if (references[index].compare_exchange_strong(free, 1, std::memory_order_acq_rel))
                return index;
        }
        return std::nullopt;
    }
    void retain(unsigned index) { references[index].fetch_add(1, std::memory_order_acq_rel); }
    void release(unsigned index) { references[index].fetch_sub(1, std::memory_order_release); }
    void reset() {
        for (auto& r : references)
            r.store(0);
        cursor.store(0);
    }
};
struct CaptureImageClock {
    std::uint64_t epoch = 0;
    double phase = -1;
    bool matches(std::uint64_t image_epoch, double time) const noexcept {
        return std::isfinite(time) && time >= 0 && phase == time && epoch == image_epoch;
    }
    bool accept(std::uint64_t image_epoch, double time) noexcept {
        if (!std::isfinite(time) || time < 0)
            return false;
        if (phase < 0) {
            epoch = image_epoch;
            phase = time;
        }
        return matches(image_epoch, time);
    }
};
inline long long capture_frame_index(double time, double fps) {
    return static_cast<long long>(std::floor(time * fps + 1e-6));
}

struct ProducerEntry {
    std::uint64_t frame = 0, instance = 0, records = 0, event = 0;
    std::uint32_t owner = 0;
    std::uint32_t record[8]{};
};

namespace detail {
inline std::uint64_t mix64(std::uint64_t x) noexcept {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}
inline std::size_t producer_key_hash(std::uint64_t frame, std::uint64_t instance,
                                     std::uint64_t records) noexcept {
    return static_cast<std::size_t>(mix64(frame ^ mix64(instance ^ mix64(records))));
}
constexpr std::size_t next_pow2_min4(std::size_t n) noexcept {
    std::size_t p = 4;
    while (p < n)
        p <<= 1;
    return p;
}
}

template <unsigned Capacity> class ProducerTable {
    static_assert(Capacity > 0 && Capacity < 0xFFFFu, "ProducerTable Capacity must fit in uint16_t");
    static constexpr std::size_t kHashSize = detail::next_pow2_min4(static_cast<std::size_t>(Capacity) * 2u);
    static constexpr std::size_t kHashMask = kHashSize - 1u;
    static constexpr std::uint16_t kEmpty = 0xFFFFu;
    static constexpr std::size_t kRecordsBuckets = 256u;

public:
    struct Snapshot {
        std::array<ProducerEntry, Capacity> entries{};
        unsigned count = 0;
    };
    ProducerTable() {
        index_.fill(kEmpty);
        records_refcount_.fill(0);
    }
    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        state_.count = rotate_ = 0;
        index_.fill(kEmpty);
        records_refcount_.fill(0);
    }
    void store(const ProducerEntry& entry) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::size_t h = detail::producer_key_hash(entry.frame, entry.instance, entry.records);
        std::size_t pos = h & kHashMask;
        while (index_[pos] != kEmpty) {
            const std::uint16_t slot = index_[pos];
            auto& prior = state_.entries[slot];
            if (prior.frame == entry.frame && prior.instance == entry.instance &&
                prior.records == entry.records) {
                if (prior.owner != 0)
                    --records_refcount_[records_bucket(prior.records)];
                prior = entry;
                if (entry.owner != 0)
                    ++records_refcount_[records_bucket(entry.records)];
                return;
            }
            pos = (pos + 1u) & kHashMask;
        }
        unsigned slot = state_.count;
        if (slot < Capacity) {
            ++state_.count;
            index_[pos] = static_cast<std::uint16_t>(slot);
        } else {
            slot = rotate_;
            rotate_ = (rotate_ + 1u) % Capacity;
            const auto& evicted = state_.entries[slot];
            if (evicted.owner != 0)
                --records_refcount_[records_bucket(evicted.records)];
            erase_index_slot(static_cast<std::uint16_t>(slot), evicted.frame,
                             evicted.instance, evicted.records);
            insert_index_slot(static_cast<std::uint16_t>(slot), h);
        }
        state_.entries[slot] = entry;
        if (entry.owner != 0)
            ++records_refcount_[records_bucket(entry.records)];
    }
    std::optional<ProducerEntry> lookup(std::uint64_t frame, std::uint64_t instance,
                                        std::uint64_t records) const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::size_t pos = detail::producer_key_hash(frame, instance, records) & kHashMask;
        while (index_[pos] != kEmpty) {
            const auto& entry = state_.entries[index_[pos]];
            if (entry.frame == frame && entry.instance == instance && entry.records == records)
                return entry; // owner=0 intentionally masks a replaced owner.
            pos = (pos + 1u) & kHashMask;
        }
        return std::nullopt;
    }
    template <class OutVec>
    void copy_matching_into(std::uint64_t frame, std::uint64_t records,
                            std::uint64_t max_instance, OutVec& out) const {
        out.clear();
        std::lock_guard<std::mutex> lock(mutex_);
        if (records_refcount_[records_bucket(records)] == 0)
            return;
        for (unsigned i = 0; i < state_.count; ++i) {
            const auto& entry = state_.entries[i];
            if (entry.owner && entry.frame == frame && entry.records == records &&
                entry.instance < max_instance) {
                out.push_back(entry);
            }
        }
    }
    Snapshot snapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return state_;
    }

private:
    static std::size_t records_bucket(std::uint64_t records) noexcept {
        return static_cast<std::size_t>(detail::mix64(records)) & (kRecordsBuckets - 1u);
    }
    void insert_index_slot(std::uint16_t slot, std::size_t h) noexcept {
        std::size_t pos = h & kHashMask;
        while (index_[pos] != kEmpty)
            pos = (pos + 1u) & kHashMask;
        index_[pos] = slot;
    }
    void erase_index_slot(std::uint16_t target_slot, std::uint64_t frame,
                          std::uint64_t instance, std::uint64_t records) noexcept {
        std::size_t pos = detail::producer_key_hash(frame, instance, records) & kHashMask;
        while (index_[pos] != kEmpty) {
            if (index_[pos] == target_slot)
                break;
            pos = (pos + 1u) & kHashMask;
        }
        if (index_[pos] == kEmpty)
            return;
        std::size_t hole = pos;
        std::size_t scan = (hole + 1u) & kHashMask;
        while (index_[scan] != kEmpty) {
            const auto& e = state_.entries[index_[scan]];
            const std::size_t ideal =
                detail::producer_key_hash(e.frame, e.instance, e.records) & kHashMask;
            const std::size_t dist_scan = (scan - ideal) & kHashMask;
            const std::size_t dist_hole = (hole - ideal) & kHashMask;
            if (dist_hole < dist_scan) {
                index_[hole] = index_[scan];
                hole = scan;
            }
            scan = (scan + 1u) & kHashMask;
        }
        index_[hole] = kEmpty;
    }

    mutable std::mutex mutex_;
    Snapshot state_;
    std::array<std::uint16_t, kHashSize> index_{};
    std::array<std::uint16_t, kRecordsBuckets> records_refcount_{};
    unsigned rotate_ = 0;
};

template <class Entry, std::size_t N>
bool owner_class_remember(std::array<Entry, N>& entries, unsigned& count, unsigned& rotate,
                          std::uint32_t handle, bool player) noexcept {
    unsigned slot = count;
    if (slot < N) {
        ++count;
    } else {
        for (unsigned step = 0; step < N; ++step) {
            const unsigned candidate = static_cast<unsigned>((rotate + step) % N);
            if (!entries[candidate].player) {
                slot = candidate;
                rotate = static_cast<unsigned>((candidate + 1) % N);
                break;
            }
        }
    }
    if (slot >= N)
        return false;
    entries[slot].handle = handle;
    entries[slot].player = player;
    return true;
}

inline bool record_matches(std::uint32_t actual_id, std::uint32_t expected_id,
                           const std::uint32_t* actual, const std::uint32_t* expected) {
    if (actual_id != expected_id)
        return false;
    for (unsigned i = 0; i < 8; ++i)
        if (actual[i] != expected[i])
            return false;
    return true;
}

template <unsigned Capacity, class Lifetime = std::nullptr_t> class SubmittedOwners {
    static_assert(Capacity > 0 && Capacity < 0xFFFFu, "SubmittedOwners Capacity must fit in uint16_t");
    static constexpr std::size_t kHashSize = detail::next_pow2_min4(static_cast<std::size_t>(Capacity) * 2u);
    static constexpr std::size_t kHashMask = kHashSize - 1u;
    static constexpr std::uint16_t kEmpty = 0xFFFFu;

public:
    SubmittedOwners() { index_.fill(kEmpty); }
    std::uint64_t invalidate() {
        std::lock_guard<std::mutex> lock(mutex_);
        count_ = 0;
        lifetime_ = Lifetime{};
        index_.fill(kEmpty);
        return ++revision_;
    }
    bool publish(std::uint64_t revision, std::uint64_t context, std::uint64_t resource,
                 const ProducerEntry* entries, unsigned count, Lifetime lifetime = {}) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (revision != revision_ || count > Capacity)
            return false;
        context_ = context;
        resource_ = resource;
        lifetime_ = std::move(lifetime);
        index_.fill(kEmpty);
        for (unsigned i = 0; i < count; ++i) {
            entries_[i] = entries[i];
            // Preserve first-entry precedence matching the original linear scan.
            std::size_t pos = static_cast<std::size_t>(detail::mix64(entries[i].instance)) & kHashMask;
            while (index_[pos] != kEmpty) {
                if (entries_[index_[pos]].instance == entries[i].instance)
                    goto next_entry;
                pos = (pos + 1u) & kHashMask;
            }
            index_[pos] = static_cast<std::uint16_t>(i);
        next_entry:;
        }
        count_ = count;
        return true;
    }
    std::optional<ProducerEntry> lookup(std::uint64_t context, std::uint64_t resource,
                                        std::uint64_t instance) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (context != context_ || resource != resource_ || count_ == 0)
            return std::nullopt;
        std::size_t pos = static_cast<std::size_t>(detail::mix64(instance)) & kHashMask;
        while (index_[pos] != kEmpty) {
            const auto& entry = entries_[index_[pos]];
            if (entry.instance == instance)
                return entry;
            pos = (pos + 1u) & kHashMask;
        }
        return std::nullopt;
    }

private:
    mutable std::mutex mutex_;
    std::array<ProducerEntry, Capacity> entries_{};
    std::array<std::uint16_t, kHashSize> index_{};
    Lifetime lifetime_{};
    std::uint64_t context_ = 0, resource_ = 0, revision_ = 0;
    unsigned count_ = 0;
};
}
