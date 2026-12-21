#include "dolly_replay_stream.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>

namespace dolly::replay_stream::win {
namespace {

StreamBuffer gBuffer;
SRWLOCK gLock = SRWLOCK_INIT;
HANDLE gMapping = nullptr;
void* gView = nullptr;
std::size_t gViewSize = 0;
SharedHeader* gHeader = nullptr;
HANDLE gServer = nullptr;
std::uintptr_t gPlayerSlot = 0;
ULONGLONG gNextOpen = 0;
std::atomic<bool> gAttached{false};

bool server_alive() noexcept {
    return gServer && WaitForSingleObject(gServer, 0) == WAIT_TIMEOUT;
}

bool engine_holds_stream(const PollInputs& in) noexcept {
    if (gBuffer.closed())
        return false;
    if (!gPlayerSlot || !in.read)
        return true;
    std::uintptr_t current = 0;
    if (!in.read(gPlayerSlot, &current, sizeof(current)))
        return true;
    return current == reinterpret_cast<std::uintptr_t>(gBuffer.object());
}

void close_mapping() noexcept {
    gAttached.store(false, std::memory_order_release);
    AcquireSRWLockExclusive(&gLock);
    if (gView)
        UnmapViewOfFile(gView);
    if (gMapping)
        CloseHandle(gMapping);
    if (gServer)
        CloseHandle(gServer);
    gView = nullptr;
    gMapping = nullptr;
    gServer = nullptr;
    gHeader = nullptr;
    gViewSize = 0;
    gPlayerSlot = 0;
    gNextOpen = 0;
    ReleaseSRWLockExclusive(&gLock);
}

bool open_mapping() noexcept {
    wchar_t name[64];
    std::swprintf(name, 64, L"Local\\DollyReplayRing_%lu", GetCurrentProcessId());
    HANDLE mapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
    if (!mapping)
        return false;
    auto* head =
        static_cast<SharedHeader*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, kHeaderBytes));
    std::uint64_t capacity = 0;
    std::uint32_t pid = 0;
    bool ok =
        head && !std::memcmp(head->magic, kMagic, sizeof(kMagic)) && head->version == kVersion;
    if (ok) {
        capacity = head->ring_capacity;
        pid = head->server_pid;
    }
    if (head)
        UnmapViewOfFile(head);
    if (!ok || !capacity || (capacity & (capacity - 1)) || capacity > (256ull << 20)) {
        CloseHandle(mapping);
        return false;
    }
    const std::size_t size = kHeaderBytes + static_cast<std::size_t>(capacity);
    void* view = MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, size);
    SharedHeader* header = view ? validate_ring(view, size) : nullptr;
    if (!header) {
        if (view)
            UnmapViewOfFile(view);
        CloseHandle(mapping);
        return false;
    }
    AcquireSRWLockExclusive(&gLock);
    gMapping = mapping;
    gView = view;
    gViewSize = size;
    gHeader = header;
    gServer = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;
    ReleaseSRWLockExclusive(&gLock);
    return true;
}

}

void poll(const PollInputs& in) noexcept {
    if (!gHeader) {
        const ULONGLONG now = GetTickCount64();
        if (now < gNextOpen)
            return;
        gNextOpen = now + 500;
        if (!open_mapping())
            return;
    }
    const bool held = engine_holds_stream(in);
    if (!held && !gBuffer.closed()) {
        gAttached.store(false, std::memory_order_release);
        gBuffer.disarm();
        gHeader->state_flags.fetch_and(~std::uint32_t(kStreamAttached), std::memory_order_acq_rel);
        gHeader->state_flags.fetch_or(kClientDetached, std::memory_order_acq_rel);
    }
    const std::uint32_t flags = gHeader->state_flags.load(std::memory_order_acquire);
    const bool server_gone = !server_alive() || (flags & kClosing);
    if (held) {
        if (server_gone && in.paused && gPlayerSlot && swap_out(gPlayerSlot, gHeader, gBuffer))
            close_mapping();
        return;
    }
    if (server_gone) {
        close_mapping();
        return;
    }
    if (!in.playing || !in.paused || !same_file_name(in.demo_name, gHeader->stub_name))
        return;
    SwapInputs swap;
    swap.profile = in.profile;
    swap.engine = in.engine;
    swap.player = in.player;
    swap.playing = in.playing;
    swap.paused = in.paused;
    swap.demo_name = in.demo_name;
    swap.demo_tick = in.demo_tick;
    swap.read = in.read;
    if (swap_in(swap, *gHeader, gViewSize, gBuffer) == Gate::Attached) {
        gPlayerSlot = buffer_slot(swap);
        gAttached.store(true, std::memory_order_release);
    }
}

bool interested() noexcept {
    return gHeader || GetTickCount64() >= gNextOpen;
}

bool attached() noexcept {
    return gAttached.load(std::memory_order_acquire) && !gBuffer.closed();
}

bool active_clock(std::uint32_t playback_tick, ActiveClock& clock) noexcept {
    bool ok = false;
    AcquireSRWLockShared(&gLock);
    const std::uint32_t flags = gHeader ? gHeader->state_flags.load(std::memory_order_acquire) : 0;
    if (gHeader && !gBuffer.closed() && (flags & kStreamAttached)) {
        std::uint32_t tick = gHeader->active_replay_tick.load(std::memory_order_acquire);
        ClockRecord executed;
        clock.executed = gBuffer.executed_record(playback_tick, executed);
        if (clock.executed) {
            clock.record = executed;
            tick = executed.replay_tick;
        }
        const std::uint32_t bits = gHeader->tick_interval_bits;
        float interval = 0;
        std::memcpy(&interval, &bits, sizeof(interval));
        if (tick != kNoTick && interval > 0.001f && interval < 0.2f) {
            clock.replay_tick = tick;
            clock.replay_time = double(tick) * double(interval);
            clock.paused = (flags & kPaused) != 0;
            std::memcpy(clock.replay_name, gHeader->replay_name, sizeof(clock.replay_name) - 1);
            clock.replay_name[sizeof(clock.replay_name) - 1] = 0;
            ok = true;
        }
    }
    ReleaseSRWLockShared(&gLock);
    return ok;
}

bool match_clock(std::uint32_t playback_tick, MatchClockState& out) noexcept {
    out = {};
    bool ok = false;
    AcquireSRWLockShared(&gLock);
    const std::uint32_t flags = gHeader ? gHeader->state_flags.load(std::memory_order_acquire) : 0;
    if (gHeader && !gBuffer.closed() && (flags & kStreamAttached)) {
        const std::uint32_t bits = gHeader->tick_interval_bits;
        float interval = 0.0f;
        std::memcpy(&interval, &bits, sizeof(interval));
        if (interval > 0.001f && interval < 0.2f) {
            std::uint32_t tick = gHeader->active_replay_tick.load(std::memory_order_acquire);
            ClockRecord executed;
            if (playback_tick != kNoTick && gBuffer.executed_record(playback_tick, executed)) {
                out.executed = true;
                out.is_idle = (executed.flags & kRecordIdle) != 0;
                tick = executed.replay_tick;
            }
            out.replay_tick = tick;
            out.seek_seq = gHeader->active_seek_seq.load(std::memory_order_acquire);
            out.tick_interval = interval;
            out.has_anchors = read_match_clock_anchors(*gHeader, out.anchors, out.anchor_count);
            ok = (tick != kNoTick) || out.has_anchors;
        }
    }
    ReleaseSRWLockShared(&gLock);
    return ok;
}

void publish_executed(std::uint32_t demo_tick, std::uint32_t server_tick) noexcept {
    AcquireSRWLockShared(&gLock);
    if (gHeader && !gBuffer.closed() &&
        (gHeader->state_flags.load(std::memory_order_acquire) & kStreamAttached)) {
        gHeader->executed_demo_tick.store(demo_tick, std::memory_order_release);
        gHeader->executed_server_tick.store(server_tick, std::memory_order_release);
    }
    ReleaseSRWLockShared(&gLock);
}

void release(std::uintptr_t player, bool paused) noexcept {
    if (!gHeader || gBuffer.closed())
        return;
    if (paused && player && gPlayerSlot && swap_out(gPlayerSlot, gHeader, gBuffer))
        gAttached.store(false, std::memory_order_release);
}

}
