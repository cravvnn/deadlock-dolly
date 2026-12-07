#include "dolly_cut_thumbs.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>

namespace dolly::cut_thumbs {
namespace {
struct Slot {
    std::uint64_t key = 0;
    void* texture = nullptr;
    std::uint64_t used = 0;
};
std::mutex gMutex;
Slot gSlots[kSlots];
std::uint64_t gClock = 0;
bool gPending = false;
std::uint64_t gPendingKey = 0;
int gPendingDelay = 0;
}  // namespace

std::uint64_t key_of(std::uint32_t cam_id, double start) noexcept {
    const double centis = std::isfinite(start) ? std::round(std::max(0.0, start) * 100.0) : 0.0;
    return (std::uint64_t(cam_id) << 40) | (std::uint64_t(centis) & 0xFFFFFFFFFFull) | (1ull << 63);
}

void request(std::uint64_t key, int delay) noexcept {
    std::lock_guard<std::mutex> lock(gMutex);
    gPending = true;
    gPendingKey = key;
    gPendingDelay = delay < 0 ? 0 : delay;
}

ImTextureID lookup(std::uint64_t key) noexcept {
    std::lock_guard<std::mutex> lock(gMutex);
    for (auto& slot : gSlots)
        if (slot.texture && slot.key == key) {
            slot.used = ++gClock;
            return reinterpret_cast<ImTextureID>(slot.texture);
        }
    return ImTextureID{};
}

bool due(std::uint64_t& key) noexcept {
    std::lock_guard<std::mutex> lock(gMutex);
    if (!gPending)
        return false;
    if (gPendingDelay > 0) {
        --gPendingDelay;
        return false;
    }
    gPending = false;
    key = gPendingKey;
    return true;
}

void* store(std::uint64_t key, void* texture) noexcept {
    std::lock_guard<std::mutex> lock(gMutex);
    Slot* target = nullptr;
    for (auto& slot : gSlots)
        if (slot.texture && slot.key == key) {
            target = &slot;
            break;
        }
    if (!target)
        for (auto& slot : gSlots)
            if (!slot.texture) {
                target = &slot;
                break;
            }
    if (!target) {
        target = &gSlots[0];
        for (auto& slot : gSlots)
            if (slot.used < target->used)
                target = &slot;
    }
    void* evicted = target->texture;
    target->key = key;
    target->texture = texture;
    target->used = ++gClock;
    return evicted == texture ? nullptr : evicted;
}

void take_all(void* (&out)[kSlots]) noexcept {
    std::lock_guard<std::mutex> lock(gMutex);
    for (unsigned i = 0; i < kSlots; ++i) {
        out[i] = gSlots[i].texture;
        gSlots[i] = Slot{};
    }
    gPending = false;
}

unsigned cached() noexcept {
    std::lock_guard<std::mutex> lock(gMutex);
    unsigned count = 0;
    for (const auto& slot : gSlots)
        count += slot.texture ? 1u : 0u;
    return count;
}

bool pending() noexcept {
    std::lock_guard<std::mutex> lock(gMutex);
    return gPending;
}

}  // namespace dolly::cut_thumbs
