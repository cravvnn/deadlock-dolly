#pragma once
// Kara In-Game Export Queue Drawer (Drop 3: C4-4) read-only wire contract.
//
// Seqlocked 4 KiB page DLYQUE01 appended strictly at offset 2,338,816 right
// after DLYLGT02 so no existing shared-memory block offset moves. Deliberately
// outside `namespace dolly` to avoid bridge_win.cpp anonymous-namespace
// ambiguity under MSVC.

#include "dolly_protocol.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

namespace render_queue_wire {

inline constexpr char kMagic[8] = {'D', 'L', 'Y', 'Q', 'U', 'E', '0', '1'};
inline constexpr std::uint32_t kAbi = 1;
inline constexpr std::size_t kOffset = dolly::kEditorRenderQueueOffset;
inline constexpr std::size_t kPageBytes = dolly::kEditorRenderQueuePageBytes;
inline constexpr std::size_t kMaxVisibleRows = 16;

enum QueueState : std::uint32_t {
    kStateIdle = 0,
    kStateRunning = 1,
    kStatePausing = 2,
    kStatePaused = 3,
    kStatePausedAfterCrash = 4,
    kStateFault = 5,
    kStateCompleted = 6,
    kStateCount = 7,
};

enum ItemState : std::uint8_t {
    kItemPending = 0,
    kItemPreparing = 1,
    kItemRunning = 2,
    kItemPausedCrash = 3,
    kItemCompleted = 4,
    kItemFailed = 5,
    kItemSkipped = 6,
    kItemCancelled = 7,
    kItemStateCount = 8,
};

enum ItemKind : std::uint8_t {
    kKindShot = 0,
    kKindFilmShot = 1,
    kKindFilmStitch = 2,
    kKindStill = 3,
    kKindCount = 4,
};

inline constexpr std::uint32_t kFlagCanStart = 1u << 0;
inline constexpr std::uint32_t kFlagCanPause = 1u << 1;
inline constexpr std::uint32_t kFlagCanResume = 1u << 2;
inline constexpr std::uint32_t kFlagCanSkip = 1u << 3;
inline constexpr std::uint32_t kFlagCanRetry = 1u << 4;
inline constexpr std::uint32_t kFlagCanCancel = 1u << 5;
inline constexpr std::uint32_t kFlagHasWalRecovery = 1u << 6;
inline constexpr std::uint32_t kFlagMask = 0x7Fu;

inline constexpr std::uint16_t kRowFlagActive = 1u << 0;
inline constexpr std::uint16_t kRowFlagCanRetry = 1u << 1;
inline constexpr std::uint16_t kRowFlagCanSkip = 1u << 2;
inline constexpr std::uint16_t kRowFlagBlockedDep = 1u << 3;
inline constexpr std::uint16_t kRowFlagMask = 0x0Fu;

#pragma pack(push, 1)
struct Row {
    std::uint32_t item_hash;
    std::uint8_t state;
    std::uint8_t kind;
    std::uint8_t mode;
    std::uint8_t attempt;
    std::uint16_t progress_q15;
    std::uint16_t flags;
    char label[64];
    char summary[52];
};

struct Wire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t queue_state;
    std::uint32_t flags;
    std::uint32_t total_count;
    std::uint32_t completed_count;
    std::uint32_t failed_count;
    std::uint32_t skipped_count;
    std::uint32_t active_index;
    std::uint32_t window_start;
    std::uint32_t visible_count;
    float active_progress;
    float eta_seconds;
    std::uint32_t wal_generation;
    std::uint32_t reserved[2];
    char active_label[64];
    char status_line[64];
    Row rows[kMaxVisibleRows];
};
#pragma pack(pop)

static_assert(sizeof(Row) == 128, "DLYQUE01 row is 128 bytes");
static_assert(sizeof(Wire) == 2248 && sizeof(Wire) <= kPageBytes,
              "DLYQUE01 fits inside its 4 KiB page");
static_assert(offsetof(Wire, sequence) == 8, "DLYQUE01 seqlock sequence offset");
static_assert(kOffset == 2338816, "DLYQUE01 sits strictly after DLYLGT02");
static_assert(kOffset + kPageBytes <= dolly::kMappingBytes,
              "DLYQUE01 fits inside shared mapping");

struct Snapshot {
    bool available = false;
    std::uint32_t sequence = 0;
    std::uint32_t queue_state = kStateIdle;
    std::uint32_t flags = 0;
    std::uint32_t total_count = 0;
    std::uint32_t completed_count = 0;
    std::uint32_t failed_count = 0;
    std::uint32_t skipped_count = 0;
    std::uint32_t active_index = ~0u;
    std::uint32_t window_start = 0;
    std::uint32_t visible_count = 0;
    float active_progress = 0.0f;
    float eta_seconds = -1.0f;
    std::uint32_t wal_generation = 0;
    char active_label[64]{};
    char status_line[64]{};
    Row rows[kMaxVisibleRows]{};

    bool can_start() const noexcept { return (flags & kFlagCanStart) != 0; }
    bool can_pause() const noexcept { return (flags & kFlagCanPause) != 0; }
    bool can_resume() const noexcept { return (flags & kFlagCanResume) != 0; }
    bool can_skip() const noexcept { return (flags & kFlagCanSkip) != 0; }
    bool can_retry() const noexcept { return (flags & kFlagCanRetry) != 0; }
    bool can_cancel() const noexcept { return (flags & kFlagCanCancel) != 0; }
    bool has_wal_recovery() const noexcept { return (flags & kFlagHasWalRecovery) != 0; }
};

inline void copy_cstr(char* dst, std::size_t cap, const char* src) noexcept {
    if (!dst || cap == 0)
        return;
    std::size_t i = 0;
    for (; i + 1 < cap && src[i] != '\0'; ++i) {
        const unsigned char c = static_cast<unsigned char>(src[i]);
        dst[i] = (c < 0x20u || c == 0x7Fu) ? ' ' : src[i];
    }
    dst[i] = '\0';
}

inline std::optional<Snapshot> decode(const Wire& w) noexcept {
    if (std::memcmp(w.magic, kMagic, sizeof(kMagic)) != 0 || (w.sequence & 1u) != 0 ||
        w.abi != kAbi || w.queue_state >= kStateCount || (w.flags & ~kFlagMask) != 0 ||
        w.visible_count > kMaxVisibleRows)
        return std::nullopt;
    if (!std::isfinite(w.active_progress) || !std::isfinite(w.eta_seconds))
        return std::nullopt;
    Snapshot s;
    s.available = true;
    s.sequence = w.sequence;
    s.queue_state = w.queue_state;
    s.flags = w.flags & kFlagMask;
    s.total_count = w.total_count;
    s.completed_count = w.completed_count;
    s.failed_count = w.failed_count;
    s.skipped_count = w.skipped_count;
    s.active_index = w.active_index;
    s.window_start = w.window_start;
    s.visible_count = w.visible_count;
    s.active_progress = w.active_progress < 0.0f ? 0.0f
                                                 : (w.active_progress > 1.0f ? 1.0f : w.active_progress);
    s.eta_seconds = w.eta_seconds;
    s.wal_generation = w.wal_generation;
    copy_cstr(s.active_label, sizeof(s.active_label), w.active_label);
    copy_cstr(s.status_line, sizeof(s.status_line), w.status_line);
    for (std::uint32_t i = 0; i < w.visible_count; ++i) {
        Row r{};
        r.item_hash = w.rows[i].item_hash;
        r.state = w.rows[i].state < kItemStateCount ? w.rows[i].state : kItemPending;
        r.kind = w.rows[i].kind < kKindCount ? w.rows[i].kind : kKindShot;
        r.mode = w.rows[i].mode ? 1u : 0u;
        r.attempt = w.rows[i].attempt;
        r.progress_q15 = w.rows[i].progress_q15 > 32768u ? 32768u : w.rows[i].progress_q15;
        r.flags = w.rows[i].flags & kRowFlagMask;
        copy_cstr(r.label, sizeof(r.label), w.rows[i].label);
        copy_cstr(r.summary, sizeof(r.summary), w.rows[i].summary);
        s.rows[i] = r;
    }
    return s;
}

}  // namespace render_queue_wire
