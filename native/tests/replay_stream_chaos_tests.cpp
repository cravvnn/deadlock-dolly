#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "dolly_replay_stream.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <new>
#include <string>
#include <thread>
#include <vector>

using namespace dolly::replay_stream;

namespace {

int gFailures = 0;

void check(bool okay, const char* what) {
    if (!okay) {
        std::fprintf(stderr, "replay stream chaos check failed: %s\n", what);
        ++gFailures;
    }
}
#define REQUIRE(condition) check((condition), #condition)

struct DummyServer {
    HANDLE process = nullptr;
    DWORD pid = 0;

    bool start() {
        wchar_t exe[MAX_PATH]{};
        const DWORD len = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (len == 0 || len >= MAX_PATH)
            return false;
        std::wstring cmd = std::wstring(L"\"") + exe + L"\" --dummy-server";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                            nullptr, &si, &pi))
            return false;
        CloseHandle(pi.hThread);
        process = pi.hProcess;
        pid = pi.dwProcessId;
        return true;
    }

    void kill() {
        if (!process)
            return;
        TerminateProcess(process, 1);
        WaitForSingleObject(process, 5000);
        CloseHandle(process);
        process = nullptr;
        pid = 0;
    }

    ~DummyServer() { kill(); }
};

struct NamedTestRing {
    std::wstring name;
    HANDLE mapping = nullptr;
    unsigned char* view = nullptr;
    SharedHeader* header = nullptr;
    std::size_t size = 0;

    bool create(std::uint64_t capacity, DWORD server_pid) {
        wchar_t buf[64]{};
        std::swprintf(buf, 64, L"Local\\DollyReplayRing_%lu",
                      static_cast<unsigned long>(GetCurrentProcessId()));
        name = buf;
        size = kHeaderBytes + static_cast<std::size_t>(capacity);
        mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                     static_cast<DWORD>(size), name.c_str());
        if (!mapping)
            return false;
        view = static_cast<unsigned char*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, size));
        if (!view) {
            CloseHandle(mapping);
            mapping = nullptr;
            return false;
        }
        std::memset(view, 0, size);
        header = reinterpret_cast<SharedHeader*>(view);
        std::memcpy(header->magic, kMagic, sizeof(kMagic));
        header->version = kVersion;
        header->header_bytes = kHeaderBytes;
        header->ring_capacity = capacity;
        header->ring_offset = kHeaderBytes;
        header->handed_server_tick.store(kNoTick, std::memory_order_relaxed);
        header->active_replay_tick.store(kNoTick, std::memory_order_relaxed);
        header->handed_demo_tick.store(kNoTick, std::memory_order_relaxed);
        header->attach_demo_tick.store(kNoTick, std::memory_order_relaxed);
        header->executed_demo_tick.store(kNoTick, std::memory_order_relaxed);
        header->executed_server_tick.store(kNoTick, std::memory_order_relaxed);
        const float interval = 1.0f / 64.0f;
        std::memcpy(&header->tick_interval_bits, &interval, sizeof(interval));
        header->total_ticks = 4096;
        header->server_pid = server_pid;
        header->stub_base_tick = 64000;
        std::memcpy(header->stub_name, "dolly_stream_chaos.dem", sizeof("dolly_stream_chaos.dem"));
        std::memcpy(header->replay_name, "match.dem", sizeof("match.dem"));
        header->state_flags.store(kServerReady | kArmed | kPaused, std::memory_order_release);
        return true;
    }

    void put(std::uint64_t position, const void* data, std::size_t n) {
        const std::uint64_t capacity = header->ring_capacity;
        auto* src = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < n; ++i)
            view[kHeaderBytes + ((position + i) & (capacity - 1))] = src[i];
    }

    bool write(std::uint32_t server, std::uint32_t replay, std::uint32_t demo_tick,
               std::size_t payload_size) {
        std::vector<unsigned char> payload(payload_size);
        for (std::size_t i = 0; i < payload_size; ++i)
            payload[i] = static_cast<unsigned char>(server + i);
        std::vector<unsigned char> frame;
        append_frame(frame, kDemPacket, demo_tick, payload.data(), payload.size());
        const std::uint64_t need = (kEnvelopeBytes + frame.size() + 7) & ~std::uint64_t(7);
        const std::uint64_t w = header->write_pos.load(std::memory_order_acquire);
        if (need > header->ring_capacity - (w - header->read_pos.load(std::memory_order_acquire)))
            return false;
        Envelope e{std::uint32_t(kEnvelopeBytes + frame.size()), server, replay, replay * 2, 0, 0};
        put(w, &e, sizeof(e));
        put(w + kEnvelopeBytes, frame.data(), frame.size());
        header->write_pos.store(w + need, std::memory_order_release);
        return true;
    }

    void close_owner() {
        if (view) {
            UnmapViewOfFile(view);
            view = nullptr;
            header = nullptr;
        }
        if (mapping) {
            CloseHandle(mapping);
            mapping = nullptr;
        }
    }

    bool mapping_exists() const {
        HANDLE probe = OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str());
        if (probe) {
            CloseHandle(probe);
            return true;
        }
        return false;
    }

    ~NamedTestRing() { close_owner(); }
};

struct FakeEngine {
    explicit FakeEngine(const EngineProfile& p) : profile(p), image(p.image_size) {
        base = reinterpret_cast<std::uintptr_t>(image.data());
        std::memcpy(image.data() + p.read_header_fn + p.proof_offset, p.proof, p.proof_size);
        auto* disk = reinterpret_cast<void**>(image.data() + p.disk_vtable);
        for (int i = 0; i < kSlotCount; ++i)
            disk[i] = reinterpret_cast<void*>(&fake_slot);
        disk[kSlotDestroy] = reinterpret_cast<void*>(&fake_destroy);
    }
    static void* fake_destroy(void* self, unsigned flags) {
        if (hold_destroy.load(std::memory_order_acquire)) {
            in_destroy.store(true, std::memory_order_release);
            while (hold_destroy.load(std::memory_order_acquire))
                Sleep(1);
        }
        destroyed.fetch_add(1, std::memory_order_acq_rel);
        last_flags.store(flags, std::memory_order_release);
        in_destroy.store(false, std::memory_order_release);
        return self;
    }
    static int fake_slot(void*) { return 0; }
    static std::atomic<int> destroyed;
    static std::atomic<unsigned> last_flags;
    static std::atomic<bool> hold_destroy;
    static std::atomic<bool> in_destroy;
    const EngineProfile& profile;
    std::vector<unsigned char> image;
    std::uintptr_t base = 0;
};
std::atomic<int> FakeEngine::destroyed{0};
std::atomic<unsigned> FakeEngine::last_flags{0};
std::atomic<bool> FakeEngine::hold_destroy{false};
std::atomic<bool> FakeEngine::in_destroy{false};

struct FakePlayer {
    explicit FakePlayer(const FakeEngine& engine) : bytes(0x1400) {
        const auto& p = engine.profile;
        disk.vtable = engine.base + p.disk_vtable;
        disk.inner = reinterpret_cast<std::uintptr_t>(&utl);
        utl.get = 0x1234;
        put<std::uintptr_t>(0, engine.base + p.player_vtable);
        put<std::uintptr_t>(p.file_offset + p.buffer_offset,
                            reinterpret_cast<std::uintptr_t>(&disk));
        put<std::int32_t>(p.queue_read, -1);
    }
    template <class T> void put(std::uintptr_t offset, T value) {
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
    }
    template <class T> T get(std::uintptr_t offset) const {
        T value{};
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        return value;
    }
    std::uintptr_t address() const { return reinterpret_cast<std::uintptr_t>(bytes.data()); }
    void* current_buffer(const EngineProfile& p) const {
        return reinterpret_cast<void*>(get<std::uintptr_t>(p.file_offset + p.buffer_offset));
    }
    void clear_buffer(const EngineProfile& p) {
        put<std::uintptr_t>(p.file_offset + p.buffer_offset, 0);
    }
    void* load_buffer_atomic(const EngineProfile& p) const noexcept {
        auto* slot = reinterpret_cast<const std::atomic<void*>*>(
            bytes.data() + p.file_offset + p.buffer_offset);
        return slot->load(std::memory_order_acquire);
    }
    void store_buffer_atomic(const EngineProfile& p, void* value) noexcept {
        auto* slot =
            reinterpret_cast<std::atomic<void*>*>(bytes.data() + p.file_offset + p.buffer_offset);
        slot->store(value, std::memory_order_release);
    }
    void* exchange_buffer_atomic(const EngineProfile& p, void* value) noexcept {
        auto* slot =
            reinterpret_cast<std::atomic<void*>*>(bytes.data() + p.file_offset + p.buffer_offset);
        return slot->exchange(value, std::memory_order_acq_rel);
    }
    struct Utl {
        std::uint32_t fill[4];
        std::int32_t get;
    } utl{};
    struct Disk {
        std::uintptr_t vtable;
        std::uintptr_t inner;
    } disk{};
    std::vector<unsigned char> bytes;
};

bool read_test_memory(std::uintptr_t address, void* out, std::size_t size) {
    if (address < 0x10000)
        return false;
    if (size == sizeof(std::uintptr_t) && (address % alignof(std::uintptr_t)) == 0) {
        const std::uintptr_t value =
            reinterpret_cast<const std::atomic<std::uintptr_t>*>(address)->load(
                std::memory_order_acquire);
        std::memcpy(out, &value, sizeof(value));
        return true;
    }
    std::memcpy(out, reinterpret_cast<const void*>(address), size);
    return true;
}

struct ReadRecord {
    int cmd = 0;
    int tick = 0;
    int size = 0;
    std::vector<unsigned char> payload;
};

// Models CDemoPlayer's header reader (kEngineProof0): checks IsInitialized/IsValid before reading.
bool engine_try_read(void* object, ReadRecord& out) {
    if (!object || !call_slot<bool>(object, kSlotIsInitialized) ||
        !call_slot<bool>(object, kSlotIsValid))
        return false;
    out.cmd = call_slot<int>(object, kSlotGetVarInt32);
    out.tick = call_slot<int>(object, kSlotGetVarInt32);
    out.size = call_slot<int>(object, kSlotGetVarInt32);
    out.payload.resize(static_cast<std::size_t>(out.size));
    call_slot<void>(object, kSlotGet, static_cast<void*>(out.payload.data()), out.size);
    return true;
}

win::PollInputs make_inputs(const EngineProfile& profile, const FakeEngine& engine,
                            const FakePlayer& player, bool playing, bool paused) {
    win::PollInputs in;
    in.profile = &profile;
    in.engine = engine.base;
    in.player = player.address();
    in.playing = playing;
    in.paused = paused;
    in.demo_name = "replays\\dolly_stream_chaos.dem";
    in.demo_tick = 37;
    in.read = &read_test_memory;
    return in;
}

void test_stream_buffer_disarm_aborts_waits_and_signals_eof() {
    const std::size_t size = kHeaderBytes + 4096;
    auto* mem = static_cast<unsigned char*>(::operator new(size, std::align_val_t(4096)));
    std::memset(mem, 0, size);
    auto* header = reinterpret_cast<SharedHeader*>(mem);
    std::memcpy(header->magic, kMagic, sizeof(kMagic));
    header->version = kVersion;
    header->header_bytes = kHeaderBytes;
    header->ring_capacity = 4096;
    header->ring_offset = kHeaderBytes;
    std::memcpy(header->stub_name, "stub.dem", sizeof("stub.dem"));

    for (std::uint32_t wait_flag : {std::uint32_t(kLockstepExport), std::uint32_t(kSeeking)}) {
        header->state_flags.store(kServerReady | kArmed | kStreamAttached | wait_flag,
                                  std::memory_order_release);
        StreamBuffer buffer;
        buffer.set_lockstep_wait(2000000);
        buffer.set_seeking_wait(2000000);
        buffer.arm(RingReader(header, size), nullptr, 10);
        void* obj = buffer.object();

        std::atomic<bool> entered{false};
        const auto started = std::chrono::steady_clock::now();
        std::thread reader([&] {
            entered.store(true, std::memory_order_release);
            // Enters next_record() wait loop on the empty ring; disarm() must abort immediately.
            (void)call_slot<int>(obj, kSlotGetVarInt32);
        });
        while (!entered.load(std::memory_order_acquire))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        buffer.disarm();
        reader.join();

        const auto elapsed = std::chrono::steady_clock::now() - started;
        REQUIRE(elapsed < std::chrono::milliseconds(500));
        REQUIRE(!call_slot<bool>(obj, kSlotIsInitialized));
        REQUIRE(!call_slot<bool>(obj, kSlotIsValid));
    }
    ::operator delete(mem, std::align_val_t(4096));
}

void test_server_crash_while_unpaused_detaches_and_closes_mapping() {
    const EngineProfile& profile = kEngineProfiles[0];
    FakeEngine engine(profile);
    FakePlayer player(engine);
    FakeEngine::destroyed = 0;

    DummyServer server;
    REQUIRE(server.start());
    NamedTestRing ring;
    REQUIRE(ring.create(1 << 16, server.pid));

    // Attach while paused, then unpause and consume a live record.
    win::poll(make_inputs(profile, engine, player, true, true));
    REQUIRE(win::attached());
    REQUIRE(ring.header->state_flags.load(std::memory_order_acquire) & kStreamAttached);
    void* buf = player.current_buffer(profile);
    REQUIRE(buf != &player.disk);

    ring.header->state_flags.fetch_and(~std::uint32_t(kPaused), std::memory_order_acq_rel);
    REQUIRE(ring.write(64038, 100, 38, 16));
    ReadRecord rec;
    REQUIRE(engine_try_read(buf, rec));
    REQUIRE(rec.tick == 38 && rec.size == 16);

    // Force-kill the Fast Replay server while playback is UNPAUSED.
    server.kill();
    win::poll(make_inputs(profile, engine, player, true, false));

    // The stream must detach and signal EOF immediately without stalling forever.
    REQUIRE(!win::attached());
    const std::uint32_t flags = ring.header->state_flags.load(std::memory_order_acquire);
    REQUIRE(!(flags & kStreamAttached));
    REQUIRE((flags & kClientDetached) != 0);
    REQUIRE(ring.header->client_status.load(std::memory_order_acquire) ==
            static_cast<std::uint32_t>(Gate::Detached));
    REQUIRE(!call_slot<bool>(buf, kSlotIsInitialized));
    REQUIRE(!call_slot<bool>(buf, kSlotIsValid));
    REQUIRE(!engine_try_read(buf, rec));

    // Mapping must remain safely alive until CDemoFile::Close runs slot_destroy() (zero UAF).
    REQUIRE(player.current_buffer(profile) == buf);
    REQUIRE(call_slot<void*>(buf, kSlotDestroy, 1u) == buf);
    REQUIRE(FakeEngine::destroyed == 1 && FakeEngine::last_flags == 1);
    player.clear_buffer(profile);

    // Once the engine releases the buffer slot, the next poll() closes the mapping handle.
    win::poll(make_inputs(profile, engine, player, false, false));
    ring.close_owner();
    REQUIRE(!ring.mapping_exists());
}

void test_server_closing_flag_while_unpaused_and_reattach() {
    const EngineProfile& profile = kEngineProfiles[0];
    FakeEngine engine(profile);
    FakePlayer player(engine);
    FakeEngine::destroyed = 0;

    DummyServer server;
    REQUIRE(server.start());
    NamedTestRing ring;
    REQUIRE(ring.create(1 << 16, server.pid));

    win::poll(make_inputs(profile, engine, player, true, true));
    REQUIRE(win::attached());
    void* buf = player.current_buffer(profile);

    // Enter lockstep mode while unpaused, then signal kClosing from the server side.
    ring.header->state_flags.fetch_and(~std::uint32_t(kPaused), std::memory_order_acq_rel);
    ring.header->state_flags.fetch_or(kLockstepExport, std::memory_order_acq_rel);
    ring.header->state_flags.fetch_or(kClosing, std::memory_order_acq_rel);

    win::poll(make_inputs(profile, engine, player, true, false));
    REQUIRE(!win::attached());
    REQUIRE(!call_slot<bool>(buf, kSlotIsInitialized));
    REQUIRE(!call_slot<bool>(buf, kSlotIsValid));

    // Engine exits playback via CDemoFile::Close.
    REQUIRE(call_slot<void*>(buf, kSlotDestroy, 1u) == buf);
    REQUIRE(FakeEngine::destroyed == 1);
    player.clear_buffer(profile);

    win::poll(make_inputs(profile, engine, player, false, false));
    ring.close_owner();
    server.kill();
    REQUIRE(!ring.mapping_exists());

    // Verify a fresh server + mapping can immediately re-attach after teardown.
    FakePlayer player2(engine);
    DummyServer server2;
    REQUIRE(server2.start());
    NamedTestRing ring2;
    REQUIRE(ring2.create(1 << 16, server2.pid));
    win::poll(make_inputs(profile, engine, player2, true, true));
    REQUIRE(win::attached());
    REQUIRE(ring2.write(64050, 200, 38, 12));
    ReadRecord rec;
    REQUIRE(engine_try_read(player2.current_buffer(profile), rec));
    REQUIRE(rec.tick == 38 && rec.size == 12);

    // Cleanly tear down via paused release.
    win::release(player2.address(), true);
    REQUIRE(!win::attached());
    REQUIRE(player2.current_buffer(profile) == &player2.disk);
    ring2.close_owner();
    server2.kill();
    REQUIRE(!ring2.mapping_exists());
}

void test_unpaused_crash_then_user_pauses_restores_original() {
    const EngineProfile& profile = kEngineProfiles[0];
    FakeEngine engine(profile);
    FakePlayer player(engine);
    FakeEngine::destroyed = 0;

    DummyServer server;
    REQUIRE(server.start());
    NamedTestRing ring;
    REQUIRE(ring.create(1 << 16, server.pid));

    win::poll(make_inputs(profile, engine, player, true, true));
    REQUIRE(win::attached());
    void* buf = player.current_buffer(profile);

    // Crash while unpaused: disarms immediately without swapping mid-read.
    server.kill();
    win::poll(make_inputs(profile, engine, player, true, false));
    REQUIRE(!win::attached());
    REQUIRE(!call_slot<bool>(buf, kSlotIsInitialized));
    REQUIRE(player.current_buffer(profile) == buf);

    // User pauses before CDemoFile::Close: poll() can now safely swap_out original and unmap.
    win::poll(make_inputs(profile, engine, player, true, true));
    REQUIRE(player.current_buffer(profile) == &player.disk);
    REQUIRE(FakeEngine::destroyed == 0);
    ring.close_owner();
    REQUIRE(!ring.mapping_exists());
}

void test_release_while_unpaused_disarms_without_uaf() {
    const EngineProfile& profile = kEngineProfiles[0];
    FakeEngine engine(profile);
    FakePlayer player(engine);
    FakeEngine::destroyed = 0;

    DummyServer server;
    REQUIRE(server.start());
    NamedTestRing ring;
    REQUIRE(ring.create(1 << 16, server.pid));

    win::poll(make_inputs(profile, engine, player, true, true));
    REQUIRE(win::attached());
    void* buf = player.current_buffer(profile);

    // Bridge detaches while playback is unpaused.
    win::release(player.address(), false);
    REQUIRE(!win::attached());
    REQUIRE(!call_slot<bool>(buf, kSlotIsInitialized));
    REQUIRE(!call_slot<bool>(buf, kSlotIsValid));
    const std::uint32_t flags = ring.header->state_flags.load(std::memory_order_acquire);
    REQUIRE(!(flags & kStreamAttached));
    REQUIRE((flags & kClientDetached) != 0);

    // Engine finishes playback and calls slot_destroy safely with gView still mapped.
    REQUIRE(call_slot<void*>(buf, kSlotDestroy, 1u) == buf);
    REQUIRE(FakeEngine::destroyed == 1);
    player.clear_buffer(profile);

    // Server dies and final poll closes the mapping cleanly.
    server.kill();
    win::poll(make_inputs(profile, engine, player, false, false));
    ring.close_owner();
    REQUIRE(!ring.mapping_exists());
}

void test_close_mapping_defers_unmap_while_slot_destroy_in_flight() {
    const EngineProfile& profile = kEngineProfiles[0];
    FakeEngine engine(profile);
    FakePlayer player(engine);
    FakeEngine::destroyed.store(0, std::memory_order_release);
    FakeEngine::hold_destroy.store(true, std::memory_order_release);
    FakeEngine::in_destroy.store(false, std::memory_order_release);

    NamedTestRing ring;
    REQUIRE(ring.create(1 << 16, GetCurrentProcessId()));

    // Attach while paused, then unpause and signal server closing.
    win::poll(make_inputs(profile, engine, player, true, true));
    REQUIRE(win::attached());
    void* buf = player.load_buffer_atomic(profile);
    REQUIRE(buf != &player.disk);

    ring.header->state_flags.fetch_and(~std::uint32_t(kPaused), std::memory_order_acq_rel);
    ring.header->state_flags.fetch_or(kClosing, std::memory_order_acq_rel);

    // Simulate CDemoFile::Close() clearing m_pBuffer BEFORE invoking slot_destroy(), while
    // holding slot_destroy() inside CallScope past close_mapping()'s 50 ms quiesce spin.
    std::thread game_thread([&] {
        player.store_buffer_atomic(profile, nullptr);
        REQUIRE(call_slot<void*>(buf, kSlotDestroy, 1u) == buf);
    });

    const auto enter_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!FakeEngine::in_destroy.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < enter_deadline)
        std::this_thread::yield();
    REQUIRE(FakeEngine::in_destroy.load(std::memory_order_acquire));

    // Drop the test owner handle now so ring.mapping_exists() reflects win::gMapping alone.
    ring.close_owner();

    // First poll sees !held + kClosing, enters close_mapping(), times out waiting for quiesced(),
    // and MUST leave gView/gMapping alive while game_thread is still inside slot_destroy().
    win::poll(make_inputs(profile, engine, player, false, false));
    REQUIRE(ring.mapping_exists());

    // Release slot_destroy() and verify the next poll completes deferred close_mapping().
    FakeEngine::hold_destroy.store(false, std::memory_order_release);
    game_thread.join();
    REQUIRE(FakeEngine::destroyed.load(std::memory_order_acquire) == 1);

    win::poll(make_inputs(profile, engine, player, false, false));
    REQUIRE(!ring.mapping_exists());
}

void test_multithreaded_concurrent_poll_release_and_stream_slots() {
    const EngineProfile& profile = kEngineProfiles[0];
    FakeEngine engine(profile);
    FakePlayer player(engine);
    FakeEngine::destroyed.store(0, std::memory_order_release);
    FakeEngine::hold_destroy.store(false, std::memory_order_release);

    // Synchronize only at ring-ownership handoff so Thread 2 never probes a non-existent
    // mapping and hits the 500 ms open_mapping() cooldown across 240 rapid-fire cycles.
    enum Phase : int {
        kIdle = 0,
        kActive = 1,
        kDrainRequested = 2,
        kDrained = 3,
        kClosingRing = 4,
    };
    std::atomic<int> phase{kIdle};
    std::atomic<bool> stop{false};
    std::atomic<bool> playing{true};
    std::atomic<bool> paused{true};
    std::atomic<bool> want_release{false};
    std::atomic<NamedTestRing*> active_ring{nullptr};
    std::atomic<int> poll_calls{0};
    std::atomic<int> release_calls{0};
    std::atomic<int> slot_reads{0};
    std::atomic<int> destroys_called{0};

    // Thread 2: concurrently hammers win::poll() and win::release() throughout every cycle.
    std::thread bridge_thread([&] {
        std::uint32_t iter = 0;
        while (!stop.load(std::memory_order_acquire)) {
            const int cur = phase.load(std::memory_order_acquire);
            if (cur == kIdle || cur == kDrained) {
                std::this_thread::yield();
                continue;
            }
            if (cur == kDrainRequested) {
                phase.store(kDrained, std::memory_order_release);
                continue;
            }
            if (cur == kClosingRing) {
                NamedTestRing* r = active_ring.load(std::memory_order_acquire);
                if (r && r->mapping_exists()) {
                    win::poll(make_inputs(profile, engine, player, false, false));
                    poll_calls.fetch_add(1, std::memory_order_relaxed);
                    win::release(player.address(), false);
                    release_calls.fetch_add(1, std::memory_order_relaxed);
                } else {
                    phase.store(kIdle, std::memory_order_release);
                }
                continue;
            }
            const bool is_playing = playing.load(std::memory_order_acquire);
            const bool is_paused = paused.load(std::memory_order_acquire);
            win::poll(make_inputs(profile, engine, player, is_playing, is_paused));
            poll_calls.fetch_add(1, std::memory_order_relaxed);
            if (want_release.load(std::memory_order_acquire) && ((++iter & 1u) == 0)) {
                win::release(player.address(), paused.load(std::memory_order_acquire));
                release_calls.fetch_add(1, std::memory_order_relaxed);
            }
            std::this_thread::yield();
        }
    });

    // Thread 1: drives 240 concurrent cycles covering clear-before-destroy ordering,
    // in-flight slot_get()/next_record() reads, unpaused-crash -> pause, and unpaused release.
    constexpr int kCycles = 240;
    for (int cycle = 0; cycle < kCycles; ++cycle) {
        player.store_buffer_atomic(profile, &player.disk);
        playing.store(true, std::memory_order_release);
        paused.store(true, std::memory_order_release);
        want_release.store(false, std::memory_order_release);

        NamedTestRing ring;
        REQUIRE(ring.create(1 << 16, GetCurrentProcessId()));
        REQUIRE(ring.write(64038u + static_cast<std::uint32_t>(cycle),
                           100u + static_cast<std::uint32_t>(cycle), 38u, 20));
        REQUIRE(ring.write(64039u + static_cast<std::uint32_t>(cycle),
                           101u + static_cast<std::uint32_t>(cycle), 39u, 20));
        active_ring.store(&ring, std::memory_order_release);
        phase.store(kActive, std::memory_order_release);

        // Wait until Thread 2's win::poll() arms StreamBuffer and swaps it into m_pBuffer.
        void* buf = &player.disk;
        const auto attach_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (buf == &player.disk && std::chrono::steady_clock::now() < attach_deadline) {
            buf = player.load_buffer_atomic(profile);
            if (buf == &player.disk)
                std::this_thread::yield();
        }
        REQUIRE(buf != &player.disk && buf != nullptr);

        // Unpause playback and read records via slot_get_varint32() / slot_get() / next_record().
        paused.store(false, std::memory_order_release);
        ring.header->state_flags.fetch_and(~std::uint32_t(kPaused), std::memory_order_acq_rel);
        ReadRecord rec;
        if (engine_try_read(buf, rec))
            slot_reads.fetch_add(1, std::memory_order_relaxed);
        if (engine_try_read(buf, rec))
            slot_reads.fetch_add(1, std::memory_order_relaxed);

        const int pattern = cycle % 3;
        if (pattern == 0) {
            // Pattern 0: enter lockstep next_record() wait while release() disarms it, then
            // set kClosing and clear m_pBuffer = nullptr BEFORE calling slot_destroy().
            ring.header->state_flags.fetch_or(kLockstepExport, std::memory_order_acq_rel);
            want_release.store(true, std::memory_order_release);
            unsigned char scratch[16]{};
            call_slot<void>(buf, kSlotGet, static_cast<void*>(scratch), 16);
            ring.header->state_flags.fetch_or(kClosing, std::memory_order_acq_rel);
            void* prev = player.exchange_buffer_atomic(profile, nullptr);
            if ((cycle & 1) != 0)
                std::this_thread::yield();
            if (prev == buf) {
                REQUIRE(call_slot<void*>(buf, kSlotDestroy, 1u) == buf);
                destroys_called.fetch_add(1, std::memory_order_relaxed);
            }
        } else if (pattern == 1) {
            // Pattern 1: unpaused server crash followed by user pausing (races swap_out() +
            // close_mapping() against slot_get()/next_record() and clear-before-destroy).
            ring.header->state_flags.fetch_or(kClosing, std::memory_order_acq_rel);
            unsigned char scratch[8]{};
            call_slot<void>(buf, kSlotGet, static_cast<void*>(scratch), 8);
            paused.store(true, std::memory_order_release);
            if ((cycle & 1) == 0) {
                // Wait for Thread 2's paused poll() to swap_out back to &player.disk.
                const auto swap_deadline =
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
                while (player.load_buffer_atomic(profile) == buf &&
                       std::chrono::steady_clock::now() < swap_deadline)
                    std::this_thread::yield();
            } else {
                // Race clear-before-destroy against the paused swap_out() + close_mapping().
                void* prev = player.exchange_buffer_atomic(profile, nullptr);
                if (prev == buf) {
                    REQUIRE(call_slot<void*>(buf, kSlotDestroy, 1u) == buf);
                    destroys_called.fetch_add(1, std::memory_order_relaxed);
                }
            }
        } else {
            // Pattern 2: unpaused win::release() while hammering all CallScope-guarded slots
            // and clear-before-destroy ordering.
            want_release.store(true, std::memory_order_release);
            unsigned char scratch[12]{};
            call_slot<void>(buf, kSlotGet, static_cast<void*>(scratch), 12);
            (void)call_slot<bool>(buf, kSlotInit, static_cast<void*>(nullptr));
            call_slot<void>(buf, kSlotSeekPut, true, 0);
            call_slot<void>(buf, kSlotSeekGet, true, -4);
            (void)call_slot<int>(buf, kSlotTellPut);
            call_slot<void>(buf, kSlotPut, static_cast<const void*>(scratch), 4);
            (void)call_slot<int>(buf, kSlot13);
            (void)call_slot<void*>(buf, kSlotCopyOut, static_cast<void*>(scratch));
            call_slot<void>(buf, kSlotFlush);
            ring.header->state_flags.fetch_or(kClosing, std::memory_order_acq_rel);
            void* prev = player.exchange_buffer_atomic(profile, nullptr);
            if (prev == buf) {
                REQUIRE(call_slot<void*>(buf, kSlotDestroy, 1u) == buf);
                destroys_called.fetch_add(1, std::memory_order_relaxed);
            }
        }

        // Ensure engine no longer holds buf before draining the mapping for this cycle.
        if (player.load_buffer_atomic(profile) == buf) {
            void* prev = player.exchange_buffer_atomic(profile, nullptr);
            if (prev == buf) {
                REQUIRE(call_slot<void*>(buf, kSlotDestroy, 1u) == buf);
                destroys_called.fetch_add(1, std::memory_order_relaxed);
            }
        }
        ring.header->state_flags.fetch_or(kClosing, std::memory_order_acq_rel);
        playing.store(false, std::memory_order_release);
        paused.store(false, std::memory_order_release);
        want_release.store(true, std::memory_order_release);

        // Handshake with Thread 2 so ring.close_owner() runs before Thread 2 finishes closing.
        phase.store(kDrainRequested, std::memory_order_release);
        while (phase.load(std::memory_order_acquire) != kDrained)
            std::this_thread::yield();
        ring.close_owner();
        phase.store(kClosingRing, std::memory_order_release);
        const auto close_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (phase.load(std::memory_order_acquire) != kIdle &&
               std::chrono::steady_clock::now() < close_deadline)
            std::this_thread::yield();
        REQUIRE(phase.load(std::memory_order_acquire) == kIdle);
        REQUIRE(!ring.mapping_exists());
        active_ring.store(nullptr, std::memory_order_release);
    }

    stop.store(true, std::memory_order_release);
    bridge_thread.join();

    REQUIRE(poll_calls.load(std::memory_order_acquire) >= kCycles);
    REQUIRE(release_calls.load(std::memory_order_acquire) > 0);
    REQUIRE(slot_reads.load(std::memory_order_acquire) >= kCycles);
    REQUIRE(destroys_called.load(std::memory_order_acquire) > 0);
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--dummy-server") == 0) {
        Sleep(60000);
        return 0;
    }

    test_stream_buffer_disarm_aborts_waits_and_signals_eof();
    test_server_crash_while_unpaused_detaches_and_closes_mapping();
    test_server_closing_flag_while_unpaused_and_reattach();
    test_unpaused_crash_then_user_pauses_restores_original();
    test_release_while_unpaused_disarms_without_uaf();
    test_close_mapping_defers_unmap_while_slot_destroy_in_flight();
    test_multithreaded_concurrent_poll_release_and_stream_slots();

    if (gFailures) {
        std::fprintf(stderr, "%d replay stream chaos check(s) failed\n", gFailures);
        return 1;
    }
    std::puts("replay stream chaos tests passed");
    return 0;
}
