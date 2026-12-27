#pragma once
// Kara In-Game Film Strip (Drop 5: C4-6) read-only wire contract (`DLYFLM01`).
//
// Seqlocked 8 KiB page appended strictly at offset 2,375,680 so no earlier
// shared-memory block offset moves. Deliberately outside `namespace dolly` to
// avoid bridge_win.cpp anonymous-namespace ambiguity under MSVC.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace film_wire {

inline constexpr char kMagic[8] = {'D', 'L', 'Y', 'F', 'L', 'M', '0', '1'};
inline constexpr std::uint32_t kAbi = 1;
inline constexpr std::size_t kOffset = 2375680;
inline constexpr std::size_t kPageBytes = 8192;
inline constexpr std::size_t kMaxVisibleShots = 16;

enum ShotMode : std::uint8_t {
    kModeReplay = 0,
    kModeStage = 1,
    kModeCount = 2,
};

enum TransitionKind : std::uint8_t {
    kTransitionCut = 0,
    kTransitionDissolve = 1,
    kTransitionFade = 2,
    kTransitionWipeLeft = 3,
    kTransitionWipeRight = 4,
    kTransitionCount = 5,
};

inline constexpr std::uint32_t kFlagHasFilm = 1u << 0;
inline constexpr std::uint32_t kFlagSwitching = 1u << 1;
inline constexpr std::uint32_t kFlagCanExport = 1u << 2;
inline constexpr std::uint32_t kFlagDirty = 1u << 3;
inline constexpr std::uint32_t kFlagHasMissing = 1u << 4;
inline constexpr std::uint32_t kFlagMask = 0x1Fu;

inline constexpr std::uint8_t kRowActive = 1u << 0;
inline constexpr std::uint8_t kRowEnabled = 1u << 1;
inline constexpr std::uint8_t kRowMissing = 1u << 2;
inline constexpr std::uint8_t kRowFlagMask = 0x07u;

#pragma pack(push, 1)
struct WireHeader {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t shot_count;
    std::uint32_t active_index;
    std::uint32_t window_start;
    std::uint32_t visible_count;
    std::uint32_t total_duration_ms;
    std::uint32_t reserved;
    char film_name[64];
    char status_line[64];
};

struct WireRow {
    std::uint32_t shot_hash;
    std::uint8_t mode;
    std::uint8_t transition;
    std::uint8_t flags;
    std::uint8_t reserved_b;
    std::uint16_t duration_ds;
    std::uint16_t transition_ms;
    char label[64];
    char detail[48];
};

struct WireBlock {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t shot_count;
    std::uint32_t active_index;
    std::uint32_t window_start;
    std::uint32_t visible_count;
    std::uint32_t total_duration_ms;
    std::uint32_t reserved;
    char film_name[64];
    char status_line[64];
    WireRow rows[kMaxVisibleShots];
};
#pragma pack(pop)

static_assert(sizeof(WireHeader) == 172, "DLYFLM01 header is 172 bytes");
static_assert(sizeof(WireRow) == 124, "DLYFLM01 row is 124 bytes");
static_assert(sizeof(WireBlock) == 2156 && sizeof(WireBlock) <= kPageBytes,
              "DLYFLM01 block is 2156 bytes and fits inside its 8 KiB page");
static_assert(offsetof(WireBlock, sequence) == 8, "DLYFLM01 seqlock sequence offset");
static_assert(offsetof(WireBlock, rows) == sizeof(WireHeader),
              "DLYFLM01 rows start immediately after WireHeader");

struct Snapshot {
    bool available = false;
    std::uint32_t sequence = 0;
    std::uint32_t flags = 0;
    std::uint32_t shot_count = 0;
    std::uint32_t active_index = ~0u;
    std::uint32_t window_start = 0;
    std::uint32_t visible_count = 0;
    std::uint32_t total_duration_ms = 0;
    char film_name[64]{};
    char status_line[64]{};
    WireRow rows[kMaxVisibleShots]{};

    bool has_film() const noexcept { return (flags & kFlagHasFilm) != 0; }
    bool is_switching() const noexcept { return (flags & kFlagSwitching) != 0; }
    bool can_export() const noexcept { return (flags & kFlagCanExport) != 0; }
    bool is_dirty() const noexcept { return (flags & kFlagDirty) != 0; }
    bool has_missing() const noexcept { return (flags & kFlagHasMissing) != 0; }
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

inline bool decode(const WireBlock& w, Snapshot& out) noexcept {
    out = Snapshot{};
    if (std::memcmp(w.magic, kMagic, sizeof(kMagic)) != 0 || w.sequence == 0 ||
        (w.sequence & 1u) != 0 || w.abi != kAbi || (w.flags & ~kFlagMask) != 0 ||
        w.visible_count > kMaxVisibleShots) {
        return false;
    }
    out.available = true;
    out.sequence = w.sequence;
    out.flags = w.flags & kFlagMask;
    out.shot_count = w.shot_count;
    out.active_index = w.active_index;
    out.window_start = w.window_start;
    out.visible_count = w.visible_count;
    out.total_duration_ms = w.total_duration_ms;
    copy_cstr(out.film_name, sizeof(out.film_name), w.film_name);
    copy_cstr(out.status_line, sizeof(out.status_line), w.status_line);
    for (std::uint32_t i = 0; i < w.visible_count; ++i) {
        const WireRow& src = w.rows[i];
        if (src.mode >= kModeCount || src.transition >= kTransitionCount ||
            (src.flags & ~kRowFlagMask) != 0) {
            out = Snapshot{};
            return false;
        }
        WireRow r{};
        r.shot_hash = src.shot_hash;
        r.mode = src.mode;
        r.transition = src.transition;
        r.flags = src.flags & kRowFlagMask;
        r.reserved_b = 0;
        r.duration_ds = src.duration_ds;
        r.transition_ms = src.transition_ms;
        copy_cstr(r.label, sizeof(r.label), src.label);
        copy_cstr(r.detail, sizeof(r.detail), src.detail);
        out.rows[i] = r;
    }
    return true;
}

}  // namespace film_wire
