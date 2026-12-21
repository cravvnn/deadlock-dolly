#include "dolly_replay_stream.hpp"

#include <chrono>
#include <cmath>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <thread>
#include <vector>

using namespace dolly::replay_stream;

static int gFailures = 0;
static void check(bool okay, const char* what) {
    if (!okay) {
        std::fprintf(stderr, "replay stream check failed: %s\n", what);
        ++gFailures;
    }
}
#define REQUIRE(condition) check((condition), #condition)

// A ring formatted the way DollyReplayServer.exe formats it.
struct TestRing {
    explicit TestRing(std::uint64_t capacity) : size(kHeaderBytes + capacity) {
        memory = static_cast<unsigned char*>(::operator new(size, std::align_val_t(4096)));
        std::memset(memory, 0, size);
        header = reinterpret_cast<SharedHeader*>(memory);
        std::memcpy(header->magic, kMagic, sizeof(kMagic));
        header->version = kVersion;
        header->header_bytes = kHeaderBytes;
        header->ring_capacity = capacity;
        header->ring_offset = kHeaderBytes;
        header->handed_server_tick = kNoTick;
        header->active_replay_tick = kNoTick;
        header->handed_demo_tick = kNoTick;
        header->attach_demo_tick = kNoTick;
        header->executed_demo_tick = kNoTick;
        header->executed_server_tick = kNoTick;
        header->stub_base_tick = 64000;
        std::memcpy(header->stub_name, "dolly_stream_1_2.dem", sizeof("dolly_stream_1_2.dem"));
        header->state_flags = kServerReady | kArmed | kPaused;
    }
    ~TestRing() { ::operator delete(memory, std::align_val_t(4096)); }
    void put(std::uint64_t position, const void* data, std::size_t n) {
        const std::uint64_t capacity = header->ring_capacity;
        auto* src = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < n; ++i)
            memory[kHeaderBytes + ((position + i) & (capacity - 1))] = src[i];
    }
    // The producer side of ring.go: returns false when full.
    bool write(std::uint32_t server, std::uint32_t replay, std::uint32_t demo_tick,
               std::size_t payload_size, std::uint32_t seq = 0, std::uint32_t flags = 0) {
        std::vector<unsigned char> payload(payload_size);
        for (std::size_t i = 0; i < payload_size; ++i)
            payload[i] = static_cast<unsigned char>(server + i);
        std::vector<unsigned char> frame;
        append_frame(frame, kDemPacket, demo_tick, payload.data(), payload.size());
        const std::uint64_t need = (kEnvelopeBytes + frame.size() + 7) & ~std::uint64_t(7);
        const std::uint64_t w = header->write_pos.load();
        if (need > header->ring_capacity - (w - header->read_pos.load()))
            return false;
        Envelope e{
            std::uint32_t(kEnvelopeBytes + frame.size()), server, replay, replay * 2, seq, flags};
        put(w, &e, sizeof(e));
        put(w + kEnvelopeBytes, frame.data(), frame.size());
        header->write_pos.store(w + need);
        return true;
    }
    // Discard as the server does on a seek.
    std::uint64_t discard(std::uint32_t seq) {
        for (;;) {
            std::uint64_t r = header->read_pos.load();
            const std::uint64_t w = header->write_pos.load();
            if (r == w)
                return r;
            if (header->read_pos.compare_exchange_strong(r, w)) {
                header->cancel_generation.store(seq);
                header->ring_generation.fetch_add(1);
                return r;
            }
        }
    }
    std::size_t size;
    unsigned char* memory = nullptr;
    SharedHeader* header = nullptr;
};

// Reads one record through the slots the engine's header reader uses.
struct ReadRecord {
    int cmd = 0, tick = 0, size = 0;
    std::vector<unsigned char> payload;
};
static ReadRecord engine_read(void* object) {
    ReadRecord r;
    r.cmd = call_slot<int>(object, kSlotGetVarInt32);
    r.tick = call_slot<int>(object, kSlotGetVarInt32);
    r.size = call_slot<int>(object, kSlotGetVarInt32);
    r.payload.resize(static_cast<std::size_t>(r.size));
    call_slot<void>(object, kSlotGet, static_cast<void*>(r.payload.data()), r.size);
    return r;
}

static void test_layout_and_validation() {
    // The execution fields take the first reserved words after the diagnostics.
    static_assert(offsetof(SharedHeader, unexpected_calls) == 136, "diagnostics end");
    static_assert(offsetof(SharedHeader, executed_demo_tick) == 140, "executed demo tick");
    static_assert(offsetof(SharedHeader, executed_server_tick) == 144, "executed server tick");
    static_assert(offsetof(SharedHeader, reserved0) == 148, "reserved after execution fields");
    static_assert(offsetof(SharedHeader, match_clock_seq) == 1280, "match clock seq");
    static_assert(offsetof(SharedHeader, match_clock_anchors) == 1296, "match clock anchors");
    static_assert(sizeof(SharedHeader) == kHeaderBytes, "header size unchanged");
    TestRing ring(4096);
    REQUIRE(validate_ring(ring.memory, ring.size) == ring.header);
    REQUIRE(validate_ring(ring.memory, kHeaderBytes + 1024) == nullptr);
    ring.header->ring_capacity = 6000;
    REQUIRE(validate_ring(ring.memory, ring.size) == nullptr);
    ring.header->ring_capacity = 4096;
    ring.header->magic[7] = '2';
    REQUIRE(validate_ring(ring.memory, ring.size) == nullptr);
    ring.header->magic[7] = '1';
    ring.header->version = 2;
    REQUIRE(validate_ring(ring.memory, ring.size) == nullptr);
    // Varints and framing agree with encoding/binary.
    std::vector<unsigned char> frame;
    const unsigned char payload[300] = {};
    append_frame(frame, kDemPacket | kDemCompressed, 1u << 20, payload, sizeof(payload));
    std::int32_t cmd = 0;
    std::uint32_t tick = 0;
    std::size_t at = 0;
    REQUIRE(parse_frame(frame.data(), frame.size(), cmd, tick, at));
    REQUIRE(cmd == 71 && tick == (1u << 20) && frame.size() - at == 300);
    REQUIRE(!parse_frame(frame.data(), frame.size() - 1, cmd, tick, at));
    const unsigned char too_long[] = {0x80, 0x80, 0x80, 0x80, 0x80, 0x01};
    std::size_t pos = 0;
    std::uint32_t value = 0;
    REQUIRE(!decode_varint32(too_long, sizeof(too_long), pos, value));
    static_assert(kEngineProfileCount >= 1, "a reviewed engine profile");
    REQUIRE(find_profile(kEngineProfiles[0].sha256, kEngineProfiles[0].image_size) ==
            &kEngineProfiles[0]);
    REQUIRE(find_profile(kEngineProfiles[0].sha256, kEngineProfiles[0].image_size + 1) == nullptr);
    REQUIRE(same_file_name("C:\\x\\dolly_stream_1_2.dem", "dolly_stream_1_2.dem"));
    REQUIRE(same_file_name("replays/DOLLY_STREAM_1_2", "dolly_stream_1_2.dem"));
    REQUIRE(!same_file_name("dolly_stream_1_3.dem", "dolly_stream_1_2.dem"));
    REQUIRE(!same_file_name("", "dolly_stream_1_2.dem"));
}

static void test_wrap_around_through_slots() {
    TestRing ring(4096);
    StreamBuffer buffer;
    buffer.arm(RingReader(ring.header, ring.size), nullptr, 100);
    void* object = buffer.object();
    std::uint32_t written = 0, read = 0;
    std::int64_t logical = 0;
    while (read < 500) {
        while (written < 500 &&
               ring.write(64000 + written, written, 101 + written, 50 + written * 13 % 700))
            ++written;
        ReadRecord r = engine_read(object);
        REQUIRE(r.cmd == kDemPacket);
        REQUIRE(r.tick == int(101 + read));
        REQUIRE(r.size == int(50 + read * 13 % 700));
        bool same = true;
        for (int i = 0; i < r.size; ++i)
            same =
                same && r.payload[std::size_t(i)] == static_cast<unsigned char>(64000 + read + i);
        REQUIRE(same);
        REQUIRE(ring.header->handed_server_tick.load() == 64000 + read);
        REQUIRE(ring.header->active_replay_tick.load() == read);
        REQUIRE(ring.header->active_replay_time_bits.load() == read * 2);
        REQUIRE(ring.header->handed_demo_tick.load() == 101 + read);
        std::vector<unsigned char> frame;
        append_frame(frame, kDemPacket, 101 + read, r.payload.data(), r.payload.size());
        logical += std::int64_t(frame.size());
        REQUIRE(call_slot<int>(object, kSlotTellGet) == int(logical));
        ++read;
    }
    REQUIRE(ring.header->write_pos.load() > 4096 * 20);
    REQUIRE(ring.header->records_handed.load() == 500);
    REQUIRE(buffer.counters().stalls.load() == 0 && buffer.counters().short_reads.load() == 0);
}

static void test_seek_discards_only_unread() {
    TestRing ring(1 << 16);
    StreamBuffer buffer;
    buffer.arm(RingReader(ring.header, ring.size), nullptr, 10);
    void* object = buffer.object();
    for (std::uint32_t i = 0; i < 4; ++i)
        REQUIRE(ring.write(70000 + i, 500 + i, 11 + i, 40));
    REQUIRE(engine_read(object).tick == 11);
    // The engine has the first record; the server discards the other three.
    // Envelope 24 + framing 3 + payload 40 = 67, padded to 72: the first record's end.
    const std::uint64_t from = ring.discard(7);
    REQUIRE(from == 72);
    REQUIRE(ring.header->read_pos.load() == ring.header->write_pos.load());
    REQUIRE(ring.header->ring_generation.load() == 1);
    REQUIRE(ring.header->handed_server_tick.load() == 70000);
    REQUIRE(ring.write(70001, 9000, 12, 64, 7, kRecordSeek));
    ReadRecord r = engine_read(object);
    REQUIRE(r.tick == 12 && r.size == 64);
    REQUIRE(ring.header->handed_server_tick.load() == 70001);
    REQUIRE(ring.header->active_replay_tick.load() == 9000);
    REQUIRE(ring.header->active_seek_seq.load() == 7);

    // A discard between the consumer's copy and its commit: the CAS fails and the record
    // is never handed.
    TestRing race(4096);
    REQUIRE(race.write(1, 1, 1, 10));
    std::uint64_t seen = race.header->read_pos.load();
    race.discard(1);
    REQUIRE(!race.header->read_pos.compare_exchange_strong(seen, seen + 48));
    RingReader reader(race.header, race.size);
    Envelope e{};
    std::vector<unsigned char> frame;
    REQUIRE(!reader.claim(e, frame));
    REQUIRE(race.header->handed_server_tick.load() == kNoTick);
}

static void test_stall_records() {
    TestRing ring(4096);
    StreamBuffer buffer;
    buffer.arm(RingReader(ring.header, ring.size), nullptr, 40);
    void* object = buffer.object();
    REQUIRE(ring.write(64041, 5, 41, 8));
    REQUIRE(engine_read(object).tick == 41);
    // Empty ring: one empty DEM_Packet per read, each a demo tick later, no server tick.
    for (int i = 0; i < 3; ++i) {
        ReadRecord r = engine_read(object);
        REQUIRE(r.cmd == kDemPacket && r.tick == 42 + i && r.size == 2);
        REQUIRE(r.payload[0] == 0x1a && r.payload[1] == 0x00);
    }
    REQUIRE(ring.header->stall_count.load() == 3);
    REQUIRE(ring.header->handed_demo_tick.load() == 44);
    REQUIRE(ring.header->handed_server_tick.load() == 64041);
    REQUIRE(buffer.counters().stalls.load() == 3);
    // The server catches up with demo ticks after the stalls.
    REQUIRE(ring.write(64042, 6, 45, 8));
    REQUIRE(engine_read(object).tick == 45);
    REQUIRE(ring.header->handed_server_tick.load() == 64042);
}

static void test_lockstep_wait() {
    TestRing ring(4096);
    std::memcpy(ring.header->replay_name, "match.dem", sizeof("match.dem"));
    REQUIRE(std::strcmp(ring.header->replay_name, "match.dem") == 0);
    ring.header->state_flags = kServerReady | kArmed | kStreamAttached | kLockstepExport;
    StreamBuffer buffer;
    buffer.set_lockstep_wait(2000000);
    buffer.arm(RingReader(ring.header, ring.size), nullptr, 40);
    void* object = buffer.object();
    // A record that arrives while the engine waits is handed out instead of a stall.
    std::thread late([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        ring.write(64041, 5, 41, 8);
    });
    ReadRecord first = engine_read(object);
    late.join();
    REQUIRE(first.tick == 41 && first.size == 8);
    REQUIRE(ring.header->stall_count.load() == 0);
    // Nothing arrives: a stall once the wait runs out.
    buffer.set_lockstep_wait(5000);
    const auto started = std::chrono::steady_clock::now();
    ReadRecord stall = engine_read(object);
    REQUIRE(stall.size == 2 && stall.tick == 42);
    REQUIRE(std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(4));
    REQUIRE(ring.header->stall_count.load() == 1);
    // Paused, or not exporting: no wait at all.
    buffer.set_lockstep_wait(2000000);
    ring.header->state_flags.fetch_or(kPaused);
    const auto paused_at = std::chrono::steady_clock::now();
    REQUIRE(engine_read(object).size == 2);
    ring.header->state_flags.fetch_and(~std::uint32_t(kPaused | kLockstepExport));
    REQUIRE(engine_read(object).size == 2);
    REQUIRE(std::chrono::steady_clock::now() - paused_at < std::chrono::milliseconds(500));
    REQUIRE(ring.header->stall_count.load() == 3);
}

static void test_executed_clock() {
    TestRing ring(8192);
    StreamBuffer buffer;
    buffer.arm(RingReader(ring.header, ring.size), nullptr, 40);
    void* object = buffer.object();
    // The demo player claims records about four ticks ahead of what the client executes.
    for (std::uint32_t i = 0; i < 5; ++i)
        REQUIRE(ring.write(64041 + i, 5 + i, 41 + i, 8));
    for (int i = 0; i < 5; ++i)
        engine_read(object);
    REQUIRE(ring.header->active_replay_tick.load() == 9);
    ClockRecord record;
    // Keyed by the demo player's playback tick, not by the record claimed last.
    REQUIRE(!buffer.executed_record(kNoTick, record));
    REQUIRE(!buffer.executed_record(40, record));
    REQUIRE(buffer.executed_record(41, record));
    REQUIRE(record.demo_tick == 41 && record.server_tick == 64041 && record.replay_tick == 5 &&
            record.replay_time_bits == 10 && record.flags == 0);
    REQUIRE(buffer.executed_record(43, record) && record.replay_tick == 7 &&
            record.server_tick == 64043);
    // Past the last claimed record: the latest one before it.
    REQUIRE(buffer.executed_record(90, record) && record.replay_tick == 9);
    // A seek jumps the replay tick while demo ticks keep counting.
    REQUIRE(ring.write(64046, 3000, 46, 8, 1, kRecordSeek));
    REQUIRE(ring.write(64047, 3001, 47, 8, 1));
    engine_read(object);
    engine_read(object);
    REQUIRE(buffer.executed_record(45, record) && record.replay_tick == 9);
    REQUIRE(buffer.executed_record(46, record) && record.replay_tick == 3000 &&
            (record.flags & kRecordSeek));
    // Stall records are not remembered: their ticks show the record before them.
    REQUIRE(engine_read(object).size == 2);
    REQUIRE(buffer.executed_record(48, record) && record.replay_tick == 3001 &&
            record.demo_tick == 47);
    // A record framed at a demo tick a stall already used is executed at once; on a tie the
    // record claimed last wins.
    REQUIRE(ring.write(64048, 3002, 47, 8, 1));
    engine_read(object);
    REQUIRE(buffer.executed_record(48, record) && record.replay_tick == 3002);
    // Re-arming forgets the previous stream.
    buffer.arm(RingReader(ring.header, ring.size), nullptr, 60);
    REQUIRE(!buffer.executed_record(47, record));

    // The history keeps the last kClockHistory records and compares demo ticks wrap-safe.
    ClockHistory history;
    history.clear();
    for (std::uint32_t i = 0; i < kClockHistory + 6; ++i)
        history.push(ClockRecord{0xfffffff0u + i, 70000u + i, 100u + i, 0u, 0u});
    REQUIRE(!history.find(0xfffffff0u + 5, record));
    REQUIRE(history.find(0xfffffff0u + 6, record) && record.replay_tick == 106);
    REQUIRE(history.find(3, record) && record.demo_tick == 3 && record.replay_tick == 119);
    const std::uint32_t last = 0xfffffff0u + std::uint32_t(kClockHistory) + 5;
    REQUIRE(history.find(last + 45, record) && record.demo_tick == last &&
            record.replay_tick == 100 + std::uint32_t(kClockHistory) + 5);
}

// The view time pairs the render fraction with the record executed at the demo player's
// playback tick, which steps on the same boundary as the fraction. Played through the
// stream buffer at several rates and frame rates, with the demo player executing about four
// records behind its claims, the clock never steps back and advances by the elapsed time.
static void test_stream_view_clock() {
    const double interval = 1.0 / 64;
    double time = -1;
    ClockRecord r{100, 64100, 5000, 0, 0};
    REQUIRE(stream_view_time(r, 100, .25, interval, time) && time == 5000.25 * interval);
    // Past the record (stall ticks), the clock holds at the end of its tick.
    REQUIRE(stream_view_time(r, 101, .5, interval, time) && time == 5001 * interval);
    // An idle keepalive holds its tick.
    r.flags = kRecordIdle;
    REQUIRE(stream_view_time(r, 100, .9, interval, time) && time == 5000 * interval);
    r.flags = 0;
    time = 7;
    REQUIRE(!stream_view_time(r, 100, 1.5, interval, time) && time == 7);
    REQUIRE(!stream_view_time(r, 100, -.1, interval, time) && time == 7);
    REQUIRE(!stream_view_time(r, 100, .5, 0, time) && time == 7);

    for (double speed : {.5, 1.0, 4.0}) {
        for (double fps : {30.0, 77.0, 144.0}) {
            TestRing ring(1 << 16);
            StreamBuffer buffer;
            buffer.arm(RingReader(ring.header, ring.size), nullptr, 0);
            void* object = buffer.object();
            const std::uint32_t replay0 = 33477;
            std::uint32_t written = 0, claimed = 0;
            double previous = -1, previous_ticks = 0;
            bool ok = true;
            for (int frame = 0; frame < 600 && ok; ++frame) {
                // The engine's playback clock: whole demo ticks and the render fraction.
                const double ticks = 1 + frame * speed * 64 / fps;
                const auto playback = static_cast<std::uint32_t>(std::floor(ticks));
                const double fraction = ticks - playback;
                // The server keeps a lead; the demo player claims four ticks ahead.
                while (written < playback + 8) {
                    ++written;
                    ok = ok && ring.write(64000 + written, replay0 + written, written, 16);
                }
                while (claimed < playback + 4) {
                    ok = ok && engine_read(object).tick == int(claimed + 1);
                    ++claimed;
                }
                ClockRecord executed;
                double view = 0;
                ok = ok && buffer.executed_record(playback, executed) &&
                     executed.demo_tick == playback &&
                     stream_view_time(executed, playback, fraction, interval, view);
                if (previous >= 0) {
                    ok = ok && view >= previous;
                    ok = ok && std::abs((view - previous) - (ticks - previous_ticks) * interval) < 1e-9;
                }
                previous = view;
                previous_ticks = ticks;
            }
            REQUIRE(ok);
        }
    }
}

static void test_seeking_wait() {
    TestRing ring(4096);
    ring.header->state_flags = kServerReady | kArmed | kStreamAttached | kSeeking;
    StreamBuffer buffer;
    buffer.set_lockstep_wait(0);
    buffer.set_seeking_wait(500000);
    buffer.arm(RingReader(ring.header, ring.size), nullptr, 40);
    void* object = buffer.object();
    // The seek record arrives while the engine waits: no stall.
    std::thread late([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        ring.write(64041, 3000, 41, 8, 1, kRecordSeek);
        ring.header->state_flags.fetch_and(~std::uint32_t(kSeeking));
    });
    ReadRecord seek = engine_read(object);
    late.join();
    REQUIRE(seek.tick == 41 && seek.size == 8);
    REQUIRE(ring.header->stall_count.load() == 0);
    // Not seeking: an empty ring stalls at once.
    auto started = std::chrono::steady_clock::now();
    REQUIRE(engine_read(object).size == 2);
    REQUIRE(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(250));
    REQUIRE(ring.header->stall_count.load() == 1);
    // Seeking but nothing arrives: a stall once the wait runs out.
    ring.header->state_flags.fetch_or(kSeeking);
    buffer.set_seeking_wait(3000);
    started = std::chrono::steady_clock::now();
    REQUIRE(engine_read(object).size == 2);
    REQUIRE(std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(2));
    REQUIRE(ring.header->stall_count.load() == 2);
    // Closing overrides seeking.
    buffer.set_seeking_wait(500000);
    ring.header->state_flags.fetch_or(kClosing);
    started = std::chrono::steady_clock::now();
    REQUIRE(engine_read(object).size == 2);
    REQUIRE(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(250));
    REQUIRE(ring.header->stall_count.load() == 3);
}

static void test_scalar_slots() {
    TestRing ring(4096);
    StreamBuffer buffer;
    void* object = buffer.object();
    REQUIRE(*static_cast<const void* const* const*>(object) == StreamBuffer::vtable());
    REQUIRE(!call_slot<bool>(object, kSlotIsValid)); // not armed
    buffer.arm(RingReader(ring.header, ring.size), nullptr, 0);
    REQUIRE(call_slot<bool>(object, kSlotIsInitialized));
    REQUIRE(call_slot<bool>(object, kSlotIsValid));
    REQUIRE(!call_slot<bool>(object, kSlotInit, static_cast<void*>(nullptr)));
    REQUIRE(call_slot<int>(object, kSlotTellMaxPut) == INT_MAX);
    REQUIRE(call_slot<int>(object, kSlotTellPut) == INT_MAX);
    REQUIRE(call_slot<int>(object, kSlotTellGet) == 0);
    call_slot<void>(object, kSlotFlush);
    call_slot<void>(object, kSlotSeekPut, true, 5);
    const char text[] = "x";
    call_slot<void>(object, kSlotPut, static_cast<const void*>(text), 1);
    REQUIRE(call_slot<int>(object, kSlot13) == 0);
    int sink = 0;
    REQUIRE(call_slot<void*>(object, kSlotCopyOut, static_cast<void*>(&sink)) == &sink);
    REQUIRE(buffer.counters().unexpected_calls.load() == 6);
    REQUIRE(ring.header->unexpected_calls.load() == 6);

    // SeekGet: the header reader skips an unknown command's payload with a relative seek.
    REQUIRE(ring.write(64001, 1, 1, 20));
    REQUIRE(call_slot<int>(object, kSlotGetVarInt32) == kDemPacket);
    REQUIRE(call_slot<int>(object, kSlotGetVarInt32) == 1);
    REQUIRE(call_slot<int>(object, kSlotGetVarInt32) == 20);
    const int at = call_slot<int>(object, kSlotTellGet);
    call_slot<void>(object, kSlotSeekGet, false, 8);
    REQUIRE(call_slot<int>(object, kSlotTellGet) == at + 8);
    call_slot<void>(object, kSlotSeekGet, true, at + 8); // no-op absolute
    call_slot<void>(object, kSlotSeekGet, true, at);     // backward: refused
    call_slot<void>(object, kSlotSeekGet, false, 100);   // past the record: refused
    REQUIRE(buffer.counters().refused_seeks.load() == 2);
    REQUIRE(ring.header->refused_seeks.load() == 2);
    REQUIRE(call_slot<int>(object, kSlotTellGet) == at + 8);
    unsigned char rest[12];
    call_slot<void>(object, kSlotGet, static_cast<void*>(rest), 12);
    REQUIRE(rest[11] == static_cast<unsigned char>(64001 + 19));
    REQUIRE(buffer.counters().short_reads.load() == 0);
    REQUIRE(ring.header->short_reads.load() == 0);

    // Reading past the record's end is counted in the ring header as well.
    REQUIRE(ring.write(64002, 2, 2, 4));
    unsigned char over[40];
    call_slot<void>(object, kSlotGet, static_cast<void*>(over), 40);
    REQUIRE(buffer.counters().short_reads.load() >= 1);
    REQUIRE(ring.header->short_reads.load() == buffer.counters().short_reads.load());
}

// A fake engine image: the demo player vtable, both buffer vtables and the header-reader
// proof bytes at the reviewed RVAs.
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
        ++destroyed;
        last_flags = flags;
        return self;
    }
    static int fake_slot(void*) { return 0; }
    static int destroyed;
    static unsigned last_flags;
    const EngineProfile& profile;
    std::vector<unsigned char> image;
    std::uintptr_t base = 0;
};
int FakeEngine::destroyed = 0;
unsigned FakeEngine::last_flags = 0;

// CDemoPlayer as far as the gate reads it, with a CDiskDemoBuffer and its CUtlBuffer.
struct FakePlayer {
    explicit FakePlayer(const FakeEngine& engine) : bytes(0x1400) {
        const auto& p = engine.profile;
        disk.vtable = engine.base + p.disk_vtable;
        disk.inner = reinterpret_cast<std::uintptr_t>(&utl);
        utl.fill[0] = 0;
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
    struct Utl {
        std::uint32_t fill[4];
        std::int32_t get;
    } utl{};
    static_assert(offsetof(Utl, get) == 0x10, "CUtlBuffer m_Get");
    struct Disk {
        std::uintptr_t vtable;
        std::uintptr_t inner;
    } disk{};
    std::vector<unsigned char> bytes;
};

static bool read_test_memory(std::uintptr_t address, void* out, std::size_t size) {
    if (address < 0x10000)
        return false;
    std::memcpy(out, reinterpret_cast<const void*>(address), size);
    return true;
}

static void test_gate_swap_and_teardown() {
    const EngineProfile& profile = kEngineProfiles[0];
    REQUIRE(profile.file_offset == 0x20 && profile.buffer_offset == 0x28 &&
            profile.queue_read == 0x1f8);
    FakeEngine engine(profile);
    TestRing ring(1 << 16);
    StreamBuffer buffer;
    auto fresh = [&](FakePlayer& player) {
        SwapInputs in;
        in.profile = &profile;
        in.engine = engine.base;
        in.player = player.address();
        in.playing = true;
        in.paused = true;
        in.demo_name = "replays\\dolly_stream_1_2.dem";
        in.demo_tick = 37;
        in.read = &read_test_memory;
        return in;
    };
    auto gate = [&](const SwapInputs& in) {
        void* original = nullptr;
        std::uint64_t offset = 0;
        return check_swap(in, *ring.header, original, offset);
    };
    {
        FakePlayer player(engine);
        SwapInputs in = fresh(player);
        REQUIRE(gate(in) == Gate::Attached);
        ring.header->state_flags.fetch_and(~std::uint32_t(kArmed));
        REQUIRE(gate(in) == Gate::NotArmed);
        ring.header->state_flags.fetch_or(kArmed | kClosing);
        REQUIRE(gate(in) == Gate::NotArmed);
        ring.header->state_flags.fetch_and(~std::uint32_t(kClosing));
        in.profile = nullptr;
        REQUIRE(gate(in) == Gate::EngineUnreviewed);
        in = fresh(player);
        player.put<std::uintptr_t>(0, engine.base + profile.player_vtable + 8);
        REQUIRE(gate(in) == Gate::PlayerVtable);
        player.put<std::uintptr_t>(0, engine.base + profile.player_vtable);
        in.demo_name = "143834373.dem";
        REQUIRE(gate(in) == Gate::DemoName);
        in = fresh(player);
        in.playing = false;
        REQUIRE(gate(in) == Gate::DemoName);
        in = fresh(player);
        in.paused = false;
        REQUIRE(gate(in) == Gate::NotPaused);
        in = fresh(player);
        player.disk.vtable = engine.base + profile.memory_vtable;
        REQUIRE(gate(in) == Gate::Attached);
        player.disk.vtable = engine.base + profile.memory_vtable + 8;
        REQUIRE(gate(in) == Gate::BufferVtable);
        player.disk.vtable = engine.base + profile.disk_vtable;
        player.put<std::int32_t>(profile.queue_read, 0);
        REQUIRE(gate(in) == Gate::Attached);
        player.put<std::int32_t>(profile.queue_read, 100);
        REQUIRE(gate(in) == Gate::ReadQueueBusy);
        player.put<std::int32_t>(profile.queue_read, -2);
        REQUIRE(gate(in) == Gate::ReadQueueBusy);
        player.put<std::int32_t>(profile.queue_read, -1);
        engine.image[profile.read_header_fn + profile.proof_offset + 3] ^= 0xff;
        REQUIRE(gate(in) == Gate::HeaderProof);
        engine.image[profile.read_header_fn + profile.proof_offset + 3] ^= 0xff;
        in.player = 0;
        REQUIRE(gate(in) == Gate::Unreadable);
        REQUIRE(swap_in(fresh(player), *ring.header, ring.size, buffer) == Gate::Attached);
        REQUIRE(ring.header->client_status.load() == std::uint32_t(Gate::Attached));
        REQUIRE(ring.header->state_flags.load() & kStreamAttached);
        REQUIRE(ring.header->attach_stub_offset.load() == 0x1234);
        REQUIRE(ring.header->attach_demo_tick.load() == 37);
        // A fresh attach has executed nothing from the stream yet.
        REQUIRE(ring.header->executed_demo_tick.load() == kNoTick);
        REQUIRE(ring.header->executed_server_tick.load() == kNoTick);
        REQUIRE(player.get<std::uintptr_t>(profile.file_offset + profile.buffer_offset) ==
                reinterpret_cast<std::uintptr_t>(buffer.object()));
        REQUIRE(buffer.original() == &player.disk);
        // Already attached: refused.
        REQUIRE(gate(fresh(player)) == Gate::NotArmed);
        // Records flow through the swapped pointer.
        REQUIRE(ring.write(64038, 900, 38, 16));
        void* through = reinterpret_cast<void*>(
            player.get<std::uintptr_t>(profile.file_offset + profile.buffer_offset));
        REQUIRE(engine_read(through).tick == 38);
        // Restore on disarm puts the engine buffer back.
        REQUIRE(swap_out(player.address() + profile.file_offset + profile.buffer_offset,
                         ring.header, buffer));
        REQUIRE(player.get<std::uintptr_t>(profile.file_offset + profile.buffer_offset) ==
                reinterpret_cast<std::uintptr_t>(&player.disk));
        REQUIRE(buffer.closed() && buffer.original() == nullptr);
        REQUIRE(!(ring.header->state_flags.load() & kStreamAttached));
        REQUIRE(ring.header->state_flags.load() & kClientDetached);
        REQUIRE(FakeEngine::destroyed == 0);
    }
    {
        // Disconnect before the bridge notices: CDemoFile::Close calls slot 0 on the stream.
        // The original engine buffer is destroyed with the engine's flags, exactly once, and
        // the stream object survives.
        FakePlayer player(engine);
        ring.header->state_flags.fetch_and(~std::uint32_t(kClientDetached | kStreamAttached));
        ring.header->executed_demo_tick.store(41);
        ring.header->executed_server_tick.store(64041);
        REQUIRE(swap_in(fresh(player), *ring.header, ring.size, buffer) == Gate::Attached);
        REQUIRE(ring.header->executed_demo_tick.load() == kNoTick);
        REQUIRE(ring.header->executed_server_tick.load() == kNoTick);
        void* through = reinterpret_cast<void*>(
            player.get<std::uintptr_t>(profile.file_offset + profile.buffer_offset));
        REQUIRE(call_slot<void*>(through, kSlotDestroy, 1u) == through);
        REQUIRE(FakeEngine::destroyed == 1 && FakeEngine::last_flags == 1);
        REQUIRE(buffer.closed() && buffer.original() == nullptr);
        REQUIRE(!call_slot<bool>(through, kSlotIsValid));
        REQUIRE(call_slot<void*>(through, kSlotDestroy, 1u) == through);
        REQUIRE(FakeEngine::destroyed == 1);
        REQUIRE(buffer.counters().destroyed.load() == 2);
        REQUIRE(ring.header->client_status.load() == std::uint32_t(Gate::Detached));
        // A later restore finds nothing to give back and leaves the pointer alone.
        REQUIRE(!swap_out(player.address() + profile.file_offset + profile.buffer_offset,
                          ring.header, buffer));
        REQUIRE(FakeEngine::destroyed == 1);
    }
    {
        // The gate reports the engine buffer and its read offset for the attach handshake.
        FakePlayer player(engine);
        ring.header->state_flags.fetch_and(~std::uint32_t(kClientDetached | kStreamAttached));
        SwapInputs in = fresh(player);
        void* original = nullptr;
        std::uint64_t offset = 0;
        REQUIRE(check_swap(in, *ring.header, original, offset) == Gate::Attached);
        REQUIRE(original == &player.disk && offset == 0x1234);
    }
}

int main() {
    test_layout_and_validation();
    test_wrap_around_through_slots();
    test_seek_discards_only_unread();
    test_stall_records();
    test_lockstep_wait();
    test_executed_clock();
    test_stream_view_clock();
    test_seeking_wait();
    test_scalar_slots();
    test_gate_swap_and_teardown();
    if (gFailures) {
        std::fprintf(stderr, "%d replay stream check(s) failed\n", gFailures);
        return 1;
    }
    std::puts("replay stream tests passed");
    return 0;
}
