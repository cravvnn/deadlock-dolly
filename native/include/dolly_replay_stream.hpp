#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "dolly_replay_stream_generated.hpp"

namespace dolly::replay_stream {

inline constexpr char kMagic[8] = {'D', 'L', 'Y', 'R', 'S', 'M', '0', '1'};
inline constexpr std::uint32_t kVersion = 1;
inline constexpr std::size_t kHeaderBytes = 4096;
inline constexpr std::size_t kEnvelopeBytes = 24;
inline constexpr std::size_t kStubNameOffset = 256;
inline constexpr std::size_t kStubNameBytes = 512;
inline constexpr std::size_t kReplayNameOffset = 768;
inline constexpr std::size_t kReplayNameBytes = 512;
inline constexpr std::size_t kMatchClockOffset = 1280;
inline constexpr std::size_t kMatchClockSlots = 16;
// Lock-step export: how long an empty ring is waited on before a stall record is handed out.
inline constexpr std::uint32_t kLockstepWaitMicroseconds = 100000;
inline constexpr std::uint32_t kSeekingWaitMicroseconds = 15000;
inline constexpr std::size_t kClockHistory = 64;
inline constexpr std::uint32_t kNoTick = 0xffffffffu;
inline constexpr std::int32_t kDemPacket = 7;
inline constexpr std::int32_t kDemCompressed = 64;

enum StateFlag : std::uint32_t {
    kServerReady = 1u << 0,
    kStreamAttached = 1u << 1,
    kPaused = 1u << 2,
    kLockstepExport = 1u << 3,
    kClosing = 1u << 4,
    kClientDetached = 1u << 5,
    kAtEnd = 1u << 6,
    kArmed = 1u << 7,
    kSeeking = 1u << 8,
};

enum RecordFlag : std::uint32_t {
    kRecordSeek = 1u << 0,
    kRecordLoop = 1u << 1,
    kRecordStep = 1u << 2,
    kRecordFilter = 1u << 3,
    kRecordIdle = 1u << 4,
};

enum MatchClockFlag : std::uint32_t {
    kMatchClockValid = 1u << 0,
    kMatchClockPaused = 1u << 1,
    kMatchClockPreGame = 1u << 2,
};

struct MatchClockAnchor {
    std::uint32_t replay_tick = 0;
    float seconds = 0.0f;
    std::uint32_t flags = 0;
};

struct SharedMatchClockAnchor {
    std::atomic<std::uint32_t> replay_tick;
    std::atomic<std::uint32_t> seconds_bits;
    std::atomic<std::uint32_t> flags;
    std::atomic<std::uint32_t> reserved;
};
static_assert(sizeof(SharedMatchClockAnchor) == 16, "match clock anchor is 16 bytes");

enum class Gate : std::uint32_t {
    None = 0,
    Attached = 1,
    Detached = 2,
    NotArmed = 10,
    EngineUnreviewed = 11,
    PlayerVtable = 12,
    DemoName = 13,
    NotPaused = 14,
    BufferVtable = 15,
    ReadQueueBusy = 16,
    HeaderProof = 17,
    Race = 18,
    Unreadable = 19,
};

struct SharedHeader {
    char magic[8];
    std::uint32_t version;
    std::uint32_t header_bytes;
    std::uint64_t ring_capacity;
    std::uint64_t ring_offset;
    std::atomic<std::uint64_t> write_pos;
    std::atomic<std::uint64_t> read_pos;
    std::atomic<std::uint64_t> ring_generation;
    std::atomic<std::uint64_t> cancel_generation;
    std::atomic<std::uint32_t> handed_server_tick;
    std::atomic<std::uint32_t> active_replay_tick;
    std::atomic<std::uint32_t> active_replay_time_bits;
    std::atomic<std::uint32_t> active_seek_seq;
    std::atomic<std::uint32_t> state_flags;
    std::uint32_t tick_interval_bits;
    std::uint32_t total_ticks;
    std::atomic<std::uint32_t> handed_demo_tick;
    std::atomic<std::uint64_t> attach_stub_offset;
    std::atomic<std::uint32_t> attach_demo_tick;
    std::uint32_t server_pid;
    std::atomic<std::uint32_t> stall_count;
    std::atomic<std::uint32_t> records_handed;
    std::atomic<std::uint32_t> client_status;
    std::uint32_t stub_base_tick;
    std::atomic<std::uint32_t> short_reads;
    std::atomic<std::uint32_t> refused_seeks;
    std::atomic<std::uint32_t> unexpected_calls;
    std::atomic<std::uint32_t> executed_demo_tick;
    std::atomic<std::uint32_t> executed_server_tick;
    unsigned char reserved0[kStubNameOffset - 148];
    char stub_name[kStubNameBytes];
    char replay_name[kReplayNameBytes];
    std::atomic<std::uint32_t> match_clock_seq;
    std::atomic<std::uint32_t> match_clock_count;
    std::uint32_t match_clock_pad[2];
    SharedMatchClockAnchor match_clock_anchors[kMatchClockSlots];
    unsigned char reserved1[kHeaderBytes - kMatchClockOffset - 16 -
                            kMatchClockSlots * sizeof(SharedMatchClockAnchor)];
};

static_assert(sizeof(std::atomic<std::uint64_t>) == 8 && sizeof(std::atomic<std::uint32_t>) == 4,
              "shared atomics must have the plain integer representation");
static_assert(std::atomic<std::uint64_t>::is_always_lock_free &&
                  std::atomic<std::uint32_t>::is_always_lock_free,
              "shared atomics must be lock free");
static_assert(sizeof(SharedHeader) == kHeaderBytes, "ring header is one page");
static_assert(offsetof(SharedHeader, version) == 8 && offsetof(SharedHeader, header_bytes) == 12 &&
                  offsetof(SharedHeader, ring_capacity) == 16 &&
                  offsetof(SharedHeader, ring_offset) == 24,
              "fixed header fields");
static_assert(offsetof(SharedHeader, write_pos) == 32 && offsetof(SharedHeader, read_pos) == 40 &&
                  offsetof(SharedHeader, ring_generation) == 48 &&
                  offsetof(SharedHeader, cancel_generation) == 56,
              "ring positions");
static_assert(offsetof(SharedHeader, handed_server_tick) == 64 &&
                  offsetof(SharedHeader, active_replay_tick) == 68 &&
                  offsetof(SharedHeader, active_replay_time_bits) == 72 &&
                  offsetof(SharedHeader, active_seek_seq) == 76 &&
                  offsetof(SharedHeader, state_flags) == 80,
              "client publication");
static_assert(offsetof(SharedHeader, tick_interval_bits) == 84 &&
                  offsetof(SharedHeader, total_ticks) == 88 &&
                  offsetof(SharedHeader, handed_demo_tick) == 92 &&
                  offsetof(SharedHeader, attach_stub_offset) == 96 &&
                  offsetof(SharedHeader, attach_demo_tick) == 104 &&
                  offsetof(SharedHeader, server_pid) == 108 &&
                  offsetof(SharedHeader, stall_count) == 112 &&
                  offsetof(SharedHeader, records_handed) == 116 &&
                  offsetof(SharedHeader, client_status) == 120 &&
                  offsetof(SharedHeader, stub_base_tick) == 124,
              "attach and diagnostics");
static_assert(offsetof(SharedHeader, short_reads) == 128 &&
                  offsetof(SharedHeader, refused_seeks) == 132 &&
                  offsetof(SharedHeader, unexpected_calls) == 136,
              "stream buffer diagnostics");
static_assert(offsetof(SharedHeader, executed_demo_tick) == 140 &&
                  offsetof(SharedHeader, executed_server_tick) == 144,
              "execution publication");
static_assert(offsetof(SharedHeader, stub_name) == kStubNameOffset, "stub name");
static_assert(offsetof(SharedHeader, replay_name) == kReplayNameOffset, "replay name");
static_assert(offsetof(SharedHeader, match_clock_seq) == kMatchClockOffset &&
                  offsetof(SharedHeader, match_clock_count) == kMatchClockOffset + 4 &&
                  offsetof(SharedHeader, match_clock_anchors) == kMatchClockOffset + 16,
              "match clock anchor ring");

inline bool read_match_clock_anchors(const SharedHeader& header,
                                     MatchClockAnchor (&out)[kMatchClockSlots],
                                     std::size_t& count) noexcept {
    count = 0;
    for (int attempt = 0; attempt < 8; ++attempt) {
        const std::uint32_t s1 = header.match_clock_seq.load(std::memory_order_acquire);
        if (s1 == 0 || (s1 & 1u) != 0)
            continue;
        std::uint32_t n = header.match_clock_count.load(std::memory_order_relaxed);
        if (n > kMatchClockSlots)
            n = static_cast<std::uint32_t>(kMatchClockSlots);
        for (std::uint32_t i = 0; i < n; ++i) {
            const auto& src = header.match_clock_anchors[i];
            out[i].replay_tick = src.replay_tick.load(std::memory_order_relaxed);
            const std::uint32_t bits = src.seconds_bits.load(std::memory_order_relaxed);
            std::memcpy(&out[i].seconds, &bits, sizeof(float));
            out[i].flags = src.flags.load(std::memory_order_relaxed);
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        if (header.match_clock_seq.load(std::memory_order_acquire) == s1) {
            count = n;
            return n > 0;
        }
    }
    return false;
}

struct Envelope {
    std::uint32_t total_bytes;
    std::uint32_t server_tick;
    std::uint32_t replay_tick;
    std::uint32_t replay_time_bits;
    std::uint32_t seek_seq;
    std::uint32_t flags;
};
static_assert(sizeof(Envelope) == kEnvelopeBytes, "record envelope");

SharedHeader* validate_ring(void* mapping, std::size_t size) noexcept;

bool decode_varint32(const unsigned char* data, std::size_t size, std::size_t& pos,
                     std::uint32_t& value) noexcept;

// Splits a framed record: command, demo tick and payload offset.
bool parse_frame(const unsigned char* data, std::size_t size, std::int32_t& cmd,
                 std::uint32_t& tick, std::size_t& payload) noexcept;

void append_frame(std::vector<unsigned char>& out, std::int32_t cmd, std::uint32_t tick,
                  const unsigned char* payload, std::size_t size);

class RingReader {
public:
    RingReader() = default;
    RingReader(SharedHeader* header, std::size_t mapping_size) noexcept;
    bool valid() const noexcept { return header_ != nullptr; }
    SharedHeader* header() const noexcept { return header_; }
    bool claim(Envelope& envelope, std::vector<unsigned char>& frame) noexcept;
    std::uint64_t unread() const noexcept;

private:
    void copy_out(std::uint64_t position, void* out, std::size_t size) const noexcept;
    SharedHeader* header_ = nullptr;
    const unsigned char* ring_ = nullptr;
    std::uint64_t capacity_ = 0;
};

// The IDemoBuffer slots, in engine vtable order (CDiskDemoBuffer / CRealMemoryDemoBuffer).
enum Slot : int {
    kSlotDestroy = 0,
    kSlotInit = 1,
    kSlotIsInitialized = 2,
    kSlotIsValid = 3,
    kSlotSeekPut = 4,
    kSlotSeekGet = 5,
    kSlotTellPut = 6,
    kSlotTellGet = 7,
    kSlotTellMaxPut = 8,
    kSlotFlush = 9,
    kSlotGet = 10,
    kSlotPut = 11,
    kSlotGetVarInt32 = 12,
    kSlot13 = 13,
    kSlotCopyOut = 14,
    kSlotCount = 15,
};

struct ClockRecord {
    std::uint32_t demo_tick = kNoTick;
    std::uint32_t server_tick = kNoTick;
    std::uint32_t replay_tick = 0;
    std::uint32_t replay_time_bits = 0;
    std::uint32_t flags = 0;
};

// Claimed records by demo tick, written by the engine thread as it claims them and read by
// the view thread. Each slot is a sequence lock, so a reader never sees a torn record.
class ClockHistory {
public:
    void clear() noexcept;
    void push(const ClockRecord& record) noexcept;
    // Finds the record the demo player executed at playback tick `playback`: the one with
    // the latest demo tick at or before it (wrap-safe), the last claimed on a tie. False
    // when no remembered record is at or before it.
    bool find(std::uint32_t playback, ClockRecord& out) const noexcept;

private:
    struct Slot {
        std::atomic<std::uint32_t> seq{0};
        std::atomic<std::uint32_t> demo_tick{kNoTick};
        std::atomic<std::uint32_t> server_tick{kNoTick};
        std::atomic<std::uint32_t> replay_tick{0};
        std::atomic<std::uint32_t> replay_time_bits{0};
        std::atomic<std::uint32_t> flags{0};
    };
    void store(Slot& slot, const ClockRecord& record) noexcept;
    Slot slots_[kClockHistory];
    std::atomic<std::uint32_t> next_{0};
};

struct StreamCounters {
    std::atomic<std::uint64_t> records{0};
    std::atomic<std::uint64_t> stalls{0};
    std::atomic<std::uint64_t> refused_seeks{0};
    std::atomic<std::uint64_t> short_reads{0};
    std::atomic<std::uint64_t> unexpected_calls{0};
    std::atomic<std::uint64_t> destroyed{0};
};

// DollyStreamBuffer: an object whose first word is a 15-slot vtable laid out like the
// engine's IDemoBuffer. Every slot takes the object as its first argument, which is the
// x64 `this` register. The object is never freed by the engine: slot 0 hands the call to
// the original buffer it replaced and marks the stream closed.
class StreamBuffer {
public:
    StreamBuffer() noexcept;
    StreamBuffer(const StreamBuffer&) = delete;
    StreamBuffer& operator=(const StreamBuffer&) = delete;

    // Starts serving `reader` after the stub record with demo tick `demo_tick` and
    // logical stream offset `logical_offset`, replacing `original`. Not thread safe
    // against concurrent slot calls: arm before the swap.
    void arm(RingReader reader, void* original, std::uint32_t demo_tick,
             std::uint64_t logical_offset = 0) noexcept;
    void disarm() noexcept;
    // Prevents any future slot entry from reading reader_ before close_mapping() unmaps gView.
    void begin_detach() noexcept { reader_detached_.store(true, std::memory_order_seq_cst); }
    bool quiesced() const noexcept {
        return active_calls_.load(std::memory_order_seq_cst) == 0;
    }
    void detach_reader() noexcept {
        reader_detached_.store(true, std::memory_order_seq_cst);
        reader_ = RingReader{};
    }
    void* take_original() noexcept;
    bool closed() const noexcept { return closed_.load(std::memory_order_acquire); }
    void set_lockstep_wait(std::uint32_t microseconds) noexcept {
        lockstep_wait_us_ = microseconds;
    }
    void set_seeking_wait(std::uint32_t microseconds) noexcept { seeking_wait_us_ = microseconds; }
    bool executed_record(std::uint32_t playback_tick, ClockRecord& out) const noexcept {
        return playback_tick != kNoTick && clock_.find(playback_tick, out);
    }
    void* original() const noexcept { return original_.load(std::memory_order_acquire); }
    const StreamCounters& counters() const noexcept { return counters_; }
    void* object() noexcept { return this; }
    static const void* const* vtable() noexcept;

    // Slot bodies; public for tests, called by the engine through the vtable.
    static void* slot_destroy(StreamBuffer* self, unsigned flags) noexcept;
    static bool slot_init(StreamBuffer* self, void* params) noexcept;
    static bool slot_is_initialized(StreamBuffer* self) noexcept;
    static bool slot_is_valid(StreamBuffer* self) noexcept;
    static void slot_seek_put(StreamBuffer* self, bool absolute, int offset) noexcept;
    static void slot_seek_get(StreamBuffer* self, bool absolute, int offset) noexcept;
    static int slot_tell_put(StreamBuffer* self) noexcept;
    static int slot_tell_get(StreamBuffer* self) noexcept;
    static int slot_tell_max_put(StreamBuffer* self) noexcept;
    static void slot_flush(StreamBuffer* self) noexcept;
    static void slot_get(StreamBuffer* self, void* out, int size) noexcept;
    static void slot_put(StreamBuffer* self, const void* data, int size) noexcept;
    static int slot_get_varint32(StreamBuffer* self) noexcept;
    static int slot_13(StreamBuffer* self) noexcept;
    static void* slot_copy_out(StreamBuffer* self, void* out) noexcept;

private:
    // Tracks in-flight vtable slot entries so close_mapping() never unmaps gView mid-call.
    // Dekker ordering with begin_detach() guarantees a slot either finishes before quiesced()
    // returns true or observes reader_ok == false and skips reader_.
    struct CallScope {
        StreamBuffer* self;
        bool reader_ok;
        explicit CallScope(StreamBuffer* s) noexcept : self(s) {
            self->active_calls_.fetch_add(1, std::memory_order_seq_cst);
            reader_ok = !self->reader_detached_.load(std::memory_order_seq_cst);
        }
        ~CallScope() noexcept { self->active_calls_.fetch_sub(1, std::memory_order_acq_rel); }
        CallScope(const CallScope&) = delete;
        CallScope& operator=(const CallScope&) = delete;
    };

    SharedHeader* active_header(bool reader_ok) const noexcept {
        return reader_ok ? reader_.header() : nullptr;
    }
    void next_record(bool reader_ok) noexcept;
    void count_short_read(bool reader_ok) noexcept;
    void count_refused_seek(bool reader_ok) noexcept;
    void count_unexpected_call(bool reader_ok) noexcept;
    std::size_t remaining() const noexcept { return current_.size() - cursor_; }

    const void* const* vtable_;
    RingReader reader_;
    std::vector<unsigned char> current_;
    std::size_t cursor_ = 0;
    std::int64_t logical_ = 0;
    std::uint32_t last_demo_tick_ = 0;
    std::atomic<void*> original_{nullptr};
    std::atomic<bool> closed_{true};
    std::atomic<bool> reader_detached_{true};
    std::atomic<std::uint32_t> active_calls_{0};
    std::uint32_t lockstep_wait_us_ = kLockstepWaitMicroseconds;
    std::uint32_t seeking_wait_us_ = kSeekingWaitMicroseconds;
    ClockHistory clock_;
    StreamCounters counters_;
};

// Type-erased call through a vtable slot, as the engine would make it.
template <class Result, class... Args> Result call_slot(void* object, int slot, Args... args) {
    auto table = *static_cast<void* const* const*>(object);
    return reinterpret_cast<Result (*)(void*, Args...)>(table[slot])(object, args...);
}

using ReadMemory = bool (*)(std::uintptr_t address, void* out, std::size_t size);

struct SwapInputs {
    const EngineProfile* profile = nullptr;
    std::uintptr_t engine = 0;
    std::uintptr_t player = 0;
    bool playing = false;
    bool paused = false;
    const char* demo_name = nullptr;
    std::int32_t demo_tick = -1;
    ReadMemory read = nullptr;
};

inline std::uintptr_t buffer_slot(const SwapInputs& in) noexcept {
    return in.player + in.profile->file_offset + in.profile->buffer_offset;
}

Gate check_swap(const SwapInputs& in, const SharedHeader& ring, void*& original,
                std::uint64_t& stub_offset) noexcept;

Gate swap_in(const SwapInputs& in, SharedHeader& ring, std::size_t mapping_size,
             StreamBuffer& buffer) noexcept;

// Puts the original buffer back if the player still points at `buffer`. Returns true when
// the pointer was restored; false when slot 0 already disposed of the original or the
// player no longer holds the stream (the original is then intentionally left alone).
bool swap_out(std::uintptr_t player_slot, SharedHeader* ring, StreamBuffer& buffer) noexcept;

bool stream_view_time(const ClockRecord& executed, std::uint32_t playback_tick, double fraction,
                      double interval, double& time) noexcept;

bool same_file_name(const char* a, const char* b) noexcept;

const EngineProfile* find_profile(const char* sha256, std::uint32_t image_size) noexcept;

#ifdef _WIN32
namespace win {
struct PollInputs {
    const EngineProfile* profile = nullptr;
    std::uintptr_t engine = 0;
    std::uintptr_t player = 0;
    bool playing = false;
    bool paused = false;
    const char* demo_name = nullptr;
    std::int32_t demo_tick = -1;
    ReadMemory read = nullptr;
};
void poll(const PollInputs& in) noexcept;
struct ActiveClock {
    std::uint32_t replay_tick = 0;
    double replay_time = 0;
    bool paused = false;
    bool executed = false;
    ClockRecord record;
    char replay_name[kReplayNameBytes] = {};
};
struct MatchClockState {
    std::uint32_t replay_tick = kNoTick;
    std::uint32_t seek_seq = 0;
    float tick_interval = 0.0f;
    bool executed = false;
    bool is_idle = false;
    bool has_anchors = false;
    std::size_t anchor_count = 0;
    MatchClockAnchor anchors[kMatchClockSlots] = {};
};
bool attached() noexcept;
bool active_clock(std::uint32_t playback_tick, ActiveClock& clock) noexcept;
bool match_clock(std::uint32_t playback_tick, MatchClockState& out) noexcept;
bool interested() noexcept;
void release(std::uintptr_t player, bool paused) noexcept;
void publish_executed(std::uint32_t demo_tick, std::uint32_t server_tick) noexcept;
}
#endif

}
