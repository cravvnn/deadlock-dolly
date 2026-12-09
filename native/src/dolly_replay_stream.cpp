#include "dolly_replay_stream.hpp"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstring>
#include <thread>

namespace dolly::replay_stream {

SharedHeader* validate_ring(void* mapping, std::size_t size) noexcept {
    if (!mapping || size < kHeaderBytes || reinterpret_cast<std::uintptr_t>(mapping) % 64)
        return nullptr;
    auto* header = static_cast<SharedHeader*>(mapping);
    if (std::memcmp(header->magic, kMagic, sizeof(kMagic)) || header->version != kVersion ||
        header->header_bytes != kHeaderBytes || header->ring_offset != kHeaderBytes)
        return nullptr;
    const std::uint64_t capacity = header->ring_capacity;
    if (capacity < 4096 || (capacity & (capacity - 1)) || capacity > size - kHeaderBytes)
        return nullptr;
    if (!std::memchr(header->stub_name, 0, sizeof(header->stub_name)))
        return nullptr;
    return header;
}

bool decode_varint32(const unsigned char* data, std::size_t size, std::size_t& pos,
                     std::uint32_t& value) noexcept {
    std::uint32_t out = 0;
    for (int i = 0; i < 5; ++i) {
        if (pos >= size)
            return false;
        const unsigned char byte = data[pos++];
        out |= std::uint32_t(byte & 0x7f) << (7 * i);
        if (!(byte & 0x80)) {
            value = out;
            return true;
        }
    }
    return false;
}

bool parse_frame(const unsigned char* data, std::size_t size, std::int32_t& cmd,
                 std::uint32_t& tick, std::size_t& payload) noexcept {
    std::size_t pos = 0;
    std::uint32_t raw_cmd = 0, raw_tick = 0, length = 0;
    if (!decode_varint32(data, size, pos, raw_cmd) || !decode_varint32(data, size, pos, raw_tick) ||
        !decode_varint32(data, size, pos, length) || size - pos != length)
        return false;
    cmd = static_cast<std::int32_t>(raw_cmd);
    tick = raw_tick;
    payload = pos;
    return true;
}

static void append_varint(std::vector<unsigned char>& out, std::uint32_t value) {
    while (value >= 0x80) {
        out.push_back(static_cast<unsigned char>(value | 0x80));
        value >>= 7;
    }
    out.push_back(static_cast<unsigned char>(value));
}

void append_frame(std::vector<unsigned char>& out, std::int32_t cmd, std::uint32_t tick,
                  const unsigned char* payload, std::size_t size) {
    append_varint(out, static_cast<std::uint32_t>(cmd));
    append_varint(out, tick);
    append_varint(out, static_cast<std::uint32_t>(size));
    if (size)
        out.insert(out.end(), payload, payload + size);
}

RingReader::RingReader(SharedHeader* header, std::size_t mapping_size) noexcept {
    if (!validate_ring(header, mapping_size))
        return;
    header_ = header;
    ring_ = reinterpret_cast<const unsigned char*>(header) + kHeaderBytes;
    capacity_ = header->ring_capacity;
}

void RingReader::copy_out(std::uint64_t position, void* out, std::size_t size) const noexcept {
    const std::uint64_t at = position & (capacity_ - 1);
    const std::size_t first =
        static_cast<std::size_t>(std::min<std::uint64_t>(size, capacity_ - at));
    std::memcpy(out, ring_ + at, first);
    if (first < size)
        std::memcpy(static_cast<unsigned char*>(out) + first, ring_, size - first);
}

std::uint64_t RingReader::unread() const noexcept {
    if (!header_)
        return 0;
    return header_->write_pos.load(std::memory_order_acquire) -
           header_->read_pos.load(std::memory_order_acquire);
}

bool RingReader::claim(Envelope& envelope, std::vector<unsigned char>& frame) noexcept {
    if (!header_)
        return false;
    for (;;) {
        std::uint64_t read = header_->read_pos.load(std::memory_order_acquire);
        const std::uint64_t write = header_->write_pos.load(std::memory_order_acquire);
        if (read == write)
            return false;
        Envelope e{};
        copy_out(read, &e, sizeof(e));
        if (e.total_bytes < kEnvelopeBytes || e.total_bytes > write - read ||
            e.total_bytes > capacity_) {
            // A discard may have recycled these bytes; only a stable read_pos means corrupt.
            if (header_->read_pos.load(std::memory_order_acquire) == read)
                return false;
            continue;
        }
        try {
            frame.resize(e.total_bytes - kEnvelopeBytes);
        } catch (...) {
            return false;
        }
        copy_out(read + kEnvelopeBytes, frame.data(), frame.size());
        const std::uint64_t end = read + ((std::uint64_t(e.total_bytes) + 7) & ~std::uint64_t(7));
        if (!header_->read_pos.compare_exchange_strong(read, end, std::memory_order_acq_rel,
                                                       std::memory_order_acquire))
            continue;
        std::int32_t cmd = 0;
        std::uint32_t tick = 0;
        std::size_t payload = 0;
        header_->handed_server_tick.store(e.server_tick, std::memory_order_release);
        header_->active_replay_tick.store(e.replay_tick, std::memory_order_release);
        header_->active_replay_time_bits.store(e.replay_time_bits, std::memory_order_release);
        header_->active_seek_seq.store(e.seek_seq, std::memory_order_release);
        if (parse_frame(frame.data(), frame.size(), cmd, tick, payload))
            header_->handed_demo_tick.store(tick, std::memory_order_release);
        header_->records_handed.fetch_add(1, std::memory_order_acq_rel);
        envelope = e;
        return true;
    }
}

void ClockHistory::store(Slot& slot, const ClockRecord& record) noexcept {
    const std::uint32_t seq = slot.seq.load(std::memory_order_relaxed);
    slot.seq.store(seq + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    slot.demo_tick.store(record.demo_tick, std::memory_order_relaxed);
    slot.server_tick.store(record.server_tick, std::memory_order_relaxed);
    slot.replay_tick.store(record.replay_tick, std::memory_order_relaxed);
    slot.replay_time_bits.store(record.replay_time_bits, std::memory_order_relaxed);
    slot.flags.store(record.flags, std::memory_order_relaxed);
    slot.seq.store(seq + 2, std::memory_order_release);
}

void ClockHistory::clear() noexcept {
    for (Slot& slot : slots_)
        store(slot, ClockRecord{});
    next_.store(0, std::memory_order_release);
}

void ClockHistory::push(const ClockRecord& record) noexcept {
    const std::uint32_t at = next_.load(std::memory_order_relaxed);
    store(slots_[at % kClockHistory], record);
    next_.store(at + 1, std::memory_order_release);
}

bool ClockHistory::find(std::uint32_t playback, ClockRecord& out) const noexcept {
    bool found = false;
    std::uint32_t best = 0;
    // Oldest slot first, so on equal demo ticks the record claimed last wins.
    const std::uint32_t next = next_.load(std::memory_order_acquire);
    for (std::size_t i = 0; i < kClockHistory; ++i) {
        const Slot& slot = slots_[(next + i) % kClockHistory];
        const std::uint32_t before = slot.seq.load(std::memory_order_acquire);
        if (before & 1)
            continue; // being rewritten; it is a newer record than any being executed
        ClockRecord record;
        record.demo_tick = slot.demo_tick.load(std::memory_order_relaxed);
        record.server_tick = slot.server_tick.load(std::memory_order_relaxed);
        record.replay_tick = slot.replay_tick.load(std::memory_order_relaxed);
        record.replay_time_bits = slot.replay_time_bits.load(std::memory_order_relaxed);
        record.flags = slot.flags.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (slot.seq.load(std::memory_order_relaxed) != before || record.demo_tick == kNoTick)
            continue;
        // Distance of the record's demo tick behind the playback tick, wrap-safe.
        const std::uint32_t behind = playback - record.demo_tick;
        if (behind > 0x7fffffffu)
            continue; // claimed ahead of the playback tick: not executed yet
        if (!found || behind <= best) {
            found = true;
            best = behind;
            out = record;
        }
    }
    return found;
}

bool stream_view_time(const ClockRecord& executed, std::uint32_t playback_tick, double fraction,
                      double interval, double& time) noexcept {
    if (!std::isfinite(fraction) || fraction < 0 || fraction > 1 || !std::isfinite(interval) ||
        interval < .001 || interval > .2)
        return false;
    double ticks = double(executed.replay_tick);
    if (!(executed.flags & kRecordIdle))
        ticks += playback_tick == executed.demo_tick ? fraction : 1.0;
    time = ticks * interval;
    return true;
}

StreamBuffer::StreamBuffer() noexcept : vtable_(vtable()) {}

const void* const* StreamBuffer::vtable() noexcept {
    static const void* const table[kSlotCount] = {
        reinterpret_cast<const void*>(&slot_destroy),
        reinterpret_cast<const void*>(&slot_init),
        reinterpret_cast<const void*>(&slot_is_initialized),
        reinterpret_cast<const void*>(&slot_is_valid),
        reinterpret_cast<const void*>(&slot_seek_put),
        reinterpret_cast<const void*>(&slot_seek_get),
        reinterpret_cast<const void*>(&slot_tell_put),
        reinterpret_cast<const void*>(&slot_tell_get),
        reinterpret_cast<const void*>(&slot_tell_max_put),
        reinterpret_cast<const void*>(&slot_flush),
        reinterpret_cast<const void*>(&slot_get),
        reinterpret_cast<const void*>(&slot_put),
        reinterpret_cast<const void*>(&slot_get_varint32),
        reinterpret_cast<const void*>(&slot_13),
        reinterpret_cast<const void*>(&slot_copy_out),
    };
    return table;
}

void StreamBuffer::arm(RingReader reader, void* original, std::uint32_t demo_tick,
                       std::uint64_t logical_offset) noexcept {
    reader_ = reader;
    current_.clear();
    cursor_ = 0;
    logical_ = static_cast<std::int64_t>(logical_offset);
    last_demo_tick_ = demo_tick;
    clock_.clear();
    original_.store(original, std::memory_order_release);
    closed_.store(false, std::memory_order_release);
}

void StreamBuffer::disarm() noexcept {
    closed_.store(true, std::memory_order_release);
}

void* StreamBuffer::take_original() noexcept {
    return original_.exchange(nullptr, std::memory_order_acq_rel);
}

void StreamBuffer::next_record() noexcept {
    current_.clear();
    cursor_ = 0;
    Envelope envelope{};
    bool claimed = !closed() && reader_.claim(envelope, current_);
    if (!claimed && !closed() && seeking_wait_us_) {
        // The server discarded the queued records for a seek and is writing the seek record;
        // waiting for it keeps the client from executing an empty tick in between.
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::microseconds(seeking_wait_us_);
        for (;;) {
            SharedHeader* header = reader_.header();
            const std::uint32_t flags =
                header ? header->state_flags.load(std::memory_order_acquire) : 0;
            if (!(flags & kSeeking) || (flags & kClosing) || closed() ||
                std::chrono::steady_clock::now() >= deadline)
                break;
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            claimed = reader_.claim(envelope, current_);
            if (claimed)
                break;
        }
    }
    if (!claimed && !closed() && lockstep_wait_us_) {
        // Lock-step export steps the server one record per rendered tick; a record that is
        // a moment late is waited for rather than replaced by a stall.
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::microseconds(lockstep_wait_us_);
        for (;;) {
            SharedHeader* header = reader_.header();
            const std::uint32_t flags =
                header ? header->state_flags.load(std::memory_order_acquire) : 0;
            if (!(flags & kLockstepExport) || (flags & (kPaused | kClosing | kAtEnd)) || closed() ||
                std::chrono::steady_clock::now() >= deadline)
                break;
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            claimed = reader_.claim(envelope, current_);
            if (claimed)
                break;
        }
    }
    if (claimed) {
        std::int32_t cmd = 0;
        std::uint32_t tick = 0;
        std::size_t payload = 0;
        if (parse_frame(current_.data(), current_.size(), cmd, tick, payload)) {
            last_demo_tick_ = std::max(last_demo_tick_, tick);
            clock_.push(ClockRecord{tick, envelope.server_tick, envelope.replay_tick,
                                    envelope.replay_time_bits, envelope.flags});
            counters_.records.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        current_.clear();
    }
    // Empty ring: an empty DEM_Packet (CDemoPacket.data = "") one demo tick ahead. It holds
    // no net_Tick or PacketEntities, so the client's server tick and delta_from chain stay
    // exactly where the server left them, and the player's tick gate paces the retries.
    static const unsigned char kEmptyPacket[] = {0x1a, 0x00};
    ++last_demo_tick_;
    try {
        append_frame(current_, kDemPacket, last_demo_tick_, kEmptyPacket, sizeof(kEmptyPacket));
    } catch (...) {
        current_.clear();
    }
    counters_.stalls.fetch_add(1, std::memory_order_relaxed);
    if (SharedHeader* header = reader_.header()) {
        header->stall_count.fetch_add(1, std::memory_order_acq_rel);
        header->handed_demo_tick.store(last_demo_tick_, std::memory_order_release);
    }
}

void StreamBuffer::count_short_read() noexcept {
    counters_.short_reads.fetch_add(1, std::memory_order_relaxed);
    if (SharedHeader* header = reader_.header())
        header->short_reads.fetch_add(1, std::memory_order_acq_rel);
}

void StreamBuffer::count_refused_seek() noexcept {
    counters_.refused_seeks.fetch_add(1, std::memory_order_relaxed);
    if (SharedHeader* header = reader_.header())
        header->refused_seeks.fetch_add(1, std::memory_order_acq_rel);
}

void StreamBuffer::count_unexpected_call() noexcept {
    counters_.unexpected_calls.fetch_add(1, std::memory_order_relaxed);
    if (SharedHeader* header = reader_.header())
        header->unexpected_calls.fetch_add(1, std::memory_order_acq_rel);
}

void* StreamBuffer::slot_destroy(StreamBuffer* self, unsigned flags) noexcept {
    // CDemoFile::Close deletes its buffer through slot 0. The engine believes it owns the
    // buffer it originally created, so that one is destroyed with the engine's own flags;
    // this object is Dolly's and stays alive.
    self->counters_.destroyed.fetch_add(1, std::memory_order_relaxed);
    self->closed_.store(true, std::memory_order_release);
    if (SharedHeader* header = self->reader_.header()) {
        header->state_flags.fetch_and(~std::uint32_t(kStreamAttached), std::memory_order_acq_rel);
        header->state_flags.fetch_or(kClientDetached, std::memory_order_acq_rel);
        header->client_status.store(static_cast<std::uint32_t>(Gate::Detached),
                                    std::memory_order_release);
    }
    if (void* original = self->take_original())
        call_slot<void*>(original, kSlotDestroy, flags);
    return self;
}

bool StreamBuffer::slot_init(StreamBuffer* self, void*) noexcept {
    self->count_unexpected_call();
    return false;
}

bool StreamBuffer::slot_is_initialized(StreamBuffer* self) noexcept {
    return slot_is_valid(self);
}

bool StreamBuffer::slot_is_valid(StreamBuffer* self) noexcept {
    // Stays valid after a server disconnect: stall records keep the demo alive and frozen
    // until the user stops it.
    return !self->closed();
}

void StreamBuffer::slot_seek_put(StreamBuffer* self, bool, int) noexcept {
    self->count_unexpected_call();
}

void StreamBuffer::slot_seek_get(StreamBuffer* self, bool absolute, int offset) noexcept {
    // The header reader skips unknown commands with a relative seek of their size. Forward
    // moves inside the current record are honoured; anything else would rewind a stream.
    const std::int64_t target = absolute ? std::int64_t(offset) : self->logical_ + offset;
    const std::int64_t delta = target - self->logical_;
    if (delta == 0)
        return;
    if (delta < 0 || std::uint64_t(delta) > self->remaining()) {
        self->count_refused_seek();
        return;
    }
    self->cursor_ += static_cast<std::size_t>(delta);
    self->logical_ = target;
}

int StreamBuffer::slot_tell_put(StreamBuffer* self) noexcept {
    self->count_unexpected_call();
    return INT_MAX;
}

int StreamBuffer::slot_tell_get(StreamBuffer* self) noexcept {
    return static_cast<int>(self->logical_ & INT_MAX);
}

int StreamBuffer::slot_tell_max_put(StreamBuffer*) noexcept {
    return INT_MAX;
}

void StreamBuffer::slot_flush(StreamBuffer*) noexcept {}

void StreamBuffer::slot_get(StreamBuffer* self, void* out, int size) noexcept {
    if (size <= 0 || !out)
        return;
    auto* dst = static_cast<unsigned char*>(out);
    std::size_t want = static_cast<std::size_t>(size);
    // Payload reads follow the size varint of the same record; crossing into a new record
    // only happens if the engine reads more than it framed, which is counted.
    for (int guard = 0; want && guard < 2; ++guard) {
        if (!self->remaining()) {
            self->count_short_read();
            self->next_record();
        }
        const std::size_t n = std::min(want, self->remaining());
        std::memcpy(dst, self->current_.data() + self->cursor_, n);
        self->cursor_ += n;
        self->logical_ += static_cast<std::int64_t>(n);
        dst += n;
        want -= n;
    }
    if (want) {
        std::memset(dst, 0, want);
        self->logical_ += static_cast<std::int64_t>(want);
        self->count_short_read();
    }
}

void StreamBuffer::slot_put(StreamBuffer* self, const void*, int) noexcept {
    self->count_unexpected_call();
}

int StreamBuffer::slot_get_varint32(StreamBuffer* self) noexcept {
    if (!self->remaining())
        self->next_record();
    std::size_t pos = self->cursor_;
    std::uint32_t value = 0;
    if (!decode_varint32(self->current_.data(), self->current_.size(), pos, value)) {
        // Framing never splits a varint; a malformed record is dropped whole.
        self->count_short_read();
        self->logical_ += static_cast<std::int64_t>(self->remaining());
        self->cursor_ = self->current_.size();
        return 0;
    }
    self->logical_ += static_cast<std::int64_t>(pos - self->cursor_);
    self->cursor_ = pos;
    return static_cast<int>(value);
}

int StreamBuffer::slot_13(StreamBuffer* self) noexcept {
    self->count_unexpected_call();
    return 0;
}

void* StreamBuffer::slot_copy_out(StreamBuffer* self, void* out) noexcept {
    self->count_unexpected_call();
    return out;
}

bool same_file_name(const char* a, const char* b) noexcept {
    if (!a || !b)
        return false;
    auto base = [](const char* s) {
        const char* out = s;
        for (const char* p = s; *p; ++p)
            if (*p == '/' || *p == '\\')
                out = p + 1;
        return out;
    };
    a = base(a);
    b = base(b);
    // The engine may report the name without the .dem suffix.
    auto stem = [](const char* s) {
        std::size_t n = std::strlen(s);
        if (n > 4 && (s[n - 4] == '.') && (s[n - 3] == 'd' || s[n - 3] == 'D') &&
            (s[n - 2] == 'e' || s[n - 2] == 'E') && (s[n - 1] == 'm' || s[n - 1] == 'M'))
            n -= 4;
        return n;
    };
    const std::size_t na = stem(a), nb = stem(b);
    if (!na || na != nb)
        return false;
    for (std::size_t i = 0; i < na; ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z')
            x = char(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z')
            y = char(y - 'A' + 'a');
        if (x != y)
            return false;
    }
    return true;
}

const EngineProfile* find_profile(const char* sha256, std::uint32_t image_size) noexcept {
    if (!sha256)
        return nullptr;
    for (const auto& profile : kEngineProfiles)
        if (profile.image_size == image_size && !std::strcmp(profile.sha256, sha256))
            return &profile;
    return nullptr;
}

Gate check_swap(const SwapInputs& in, const SharedHeader& ring, void*& original,
                std::uint64_t& stub_offset) noexcept {
    const std::uint32_t flags = ring.state_flags.load(std::memory_order_acquire);
    // One swap per server session: a stream the engine already released is not reused.
    if (!(flags & kArmed) || !(flags & kServerReady) || (flags & kClosing) ||
        (flags & (kStreamAttached | kClientDetached)))
        return Gate::NotArmed;
    if (!in.profile || !in.engine || !in.read)
        return Gate::EngineUnreviewed;
    const EngineProfile& p = *in.profile;
    std::uintptr_t table = 0;
    if (!in.player || !in.read(in.player, &table, sizeof(table)))
        return Gate::Unreadable;
    if (table != in.engine + p.player_vtable)
        return Gate::PlayerVtable;
    if (!in.playing || !same_file_name(in.demo_name, ring.stub_name))
        return Gate::DemoName;
    if (!in.paused)
        return Gate::NotPaused;
    std::uintptr_t buffer = 0, buffer_table = 0;
    if (!in.read(buffer_slot(in), &buffer, sizeof(buffer)) || !buffer ||
        !in.read(buffer, &buffer_table, sizeof(buffer_table)))
        return Gate::Unreadable;
    if (buffer_table != in.engine + p.disk_vtable && buffer_table != in.engine + p.memory_vtable)
        return Gate::BufferVtable;
    std::int32_t queue = 0;
    if (!in.read(in.player + p.queue_read, &queue, sizeof(queue)))
        return Gate::Unreadable;
    // While paused on a live demo, CDemoPlayer commonly holds one pre-fetched stub
    // packet in its read-ahead queue (queue_read >= 0), and CUtlBuffer::m_Get already
    // sits on the exact boundary past it. Reject only corrupt/out-of-range cursors.
    if (queue < -1 || queue >= 64)
        return Gate::ReadQueueBusy;
    unsigned char proof[256];
    if (p.proof_size > sizeof(proof) ||
        !in.read(in.engine + p.read_header_fn + p.proof_offset, proof, p.proof_size) ||
        std::memcmp(proof, p.proof, p.proof_size))
        return Gate::HeaderProof;
    // TellGet of both engine buffers is [[buffer + 8] + 0x10].
    std::uintptr_t inner = 0;
    std::int32_t get = 0;
    if (!in.read(buffer + p.buffer_inner, &inner, sizeof(inner)) || !inner ||
        !in.read(inner + p.buffer_get, &get, sizeof(get)) || get < 0)
        return Gate::Unreadable;
    original = reinterpret_cast<void*>(buffer);
    stub_offset = static_cast<std::uint64_t>(get);
    return Gate::Attached;
}

Gate swap_in(const SwapInputs& in, SharedHeader& ring, std::size_t mapping_size,
             StreamBuffer& buffer) noexcept {
    void* original = nullptr;
    std::uint64_t offset = 0;
    Gate gate = check_swap(in, ring, original, offset);
    if (gate == Gate::Attached && !buffer.closed())
        gate = Gate::Race; // still serving an earlier stream
    if (gate != Gate::Attached) {
        ring.client_status.store(static_cast<std::uint32_t>(gate), std::memory_order_release);
        return gate;
    }
    std::int32_t queue = -1;
    in.read(in.player + in.profile->queue_read, &queue, sizeof(queue));
    const std::uint32_t demo_tick =
        (in.demo_tick >= 0 ? std::uint32_t(in.demo_tick) : 0u) + (queue >= 0 ? 1u : 0u);
    buffer.arm(RingReader(&ring, mapping_size), original, demo_tick, offset);
    ring.attach_stub_offset.store(offset, std::memory_order_release);
    ring.attach_demo_tick.store(in.demo_tick >= 0 ? std::uint32_t(in.demo_tick) : kNoTick,
                                std::memory_order_release);
    // Nothing from this stream has executed yet.
    ring.executed_demo_tick.store(kNoTick, std::memory_order_release);
    ring.executed_server_tick.store(kNoTick, std::memory_order_release);
    auto* slot = reinterpret_cast<std::atomic<void*>*>(buffer_slot(in));
    void* expected = original;
    if (!slot->compare_exchange_strong(expected, buffer.object(), std::memory_order_acq_rel)) {
        buffer.take_original();
        buffer.disarm();
        ring.client_status.store(static_cast<std::uint32_t>(Gate::Race), std::memory_order_release);
        return Gate::Race;
    }
    ring.state_flags.fetch_and(~std::uint32_t(kClientDetached), std::memory_order_acq_rel);
    ring.state_flags.fetch_or(kStreamAttached, std::memory_order_acq_rel);
    ring.client_status.store(static_cast<std::uint32_t>(Gate::Attached), std::memory_order_release);
    return Gate::Attached;
}

bool swap_out(std::uintptr_t player_slot, SharedHeader* ring, StreamBuffer& buffer) noexcept {
    void* original = buffer.take_original();
    bool restored = false;
    if (original && player_slot) {
        auto* slot = reinterpret_cast<std::atomic<void*>*>(player_slot);
        void* expected = buffer.object();
        restored = slot->compare_exchange_strong(expected, original, std::memory_order_acq_rel);
        // If the player no longer holds the stream, the engine has replaced or released
        // the pointer itself; the original is left alone rather than freed off-thread.
    }
    if (ring) {
        ring->state_flags.fetch_and(~std::uint32_t(kStreamAttached), std::memory_order_acq_rel);
        ring->state_flags.fetch_or(kClientDetached, std::memory_order_acq_rel);
        ring->client_status.store(static_cast<std::uint32_t>(Gate::Detached),
                                  std::memory_order_release);
    }
    buffer.disarm();
    return restored;
}

} // namespace dolly::replay_stream
