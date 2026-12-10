#pragma once
// The replay loop region and bookmark block (DLYDWS01): the open replay's In /
// Out points, the loop toggle and its hold, the Resume offer, the export range
// and up to 32 coloured bookmarks, for the Kara transport, Quick Search and
// the Export drawer (B-12).
//
// dolly/demo_workspace_wire.py mirrors this layout (HEADER, ROW, WIRE_OFFSET,
// BLOCK_BYTES); tests assert the two stay in step byte for byte. Do not wrap
// this header in a namespace named `dolly` (see AGENTS.md rule 1).
//
// Layout, seqlocked like every block (Python "<8s8I8I2I" header, "<IBBH32s"
// rows, 80 + 32 * 40 = 1,360 bytes):
//     0  magic[8]     "DLYDWS01"
//     8  sequence     odd while writing, even when stable
//    12  abi          kWireAbi (1)
//    16  flags        kFlag* below (mask 0x3FF)
//    20  revision     bumps when anything below or a flag changes
//    24  in_tick
//    28  out_tick
//    32  resume_tick
//    36  marker_count 0..32
//    40  keys[8]      vk | modifiers << 16, 0 unbound: set_loop_in, set_loop_out,
//                     toggle_loop_region, clear_loop_region, add_demo_marker,
//                     then three reserved zeros
//    72  range_ticks  out - in when kFlagRangeOk, else 0
//    76  reserved     0
//    80  markers[32]  tick u32 | color u8 (0..7) | flags u8 (0) | reserved u16 (0)
//                     | label char[32] (UTF-8, NUL padded, not necessarily terminated)
//
// Offset: the unused tail of the FX filter page (kEditorDemoWorkspaceOffset =
// kEditorFxFilterOffset + 13,312 = 2,294,784); kMappingBytes does not move.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

#include "dolly_protocol.hpp"

namespace demo_workspace_wire {

constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'D', 'W', 'S', '0', '1'};
constexpr std::uint32_t kWireAbi = 1;
constexpr std::size_t kWireOffset = dolly::kEditorDemoWorkspaceOffset;
constexpr std::uint32_t kMaxMarkers = 32;
constexpr std::size_t kLabelBytes = 32;
constexpr std::uint32_t kKeySlots = 8;
constexpr std::uint32_t kKeyActions = 5;
constexpr std::uint32_t kMarkerColors = 8;
// A shorter loop thrashes the seek path (dolly/demo_workspace.MIN_LOOP_TICKS).
constexpr std::int64_t kMinLoopTicks = 16;
constexpr std::int64_t kMaxTick = 0x7FFFFFFF;

constexpr std::uint32_t kFlagAvailable = 1u << 0; // a replay workspace is open (never in Stage)
constexpr std::uint32_t kFlagHasIn = 1u << 1;
constexpr std::uint32_t kFlagHasOut = 1u << 2;
constexpr std::uint32_t kFlagLoopOn = 1u << 3;   // the user's loop toggle (persisted)
constexpr std::uint32_t kFlagLoopHeld = 1u << 4; // suspended for playback / recording / export
constexpr std::uint32_t kFlagSeamless = 1u << 5; // Fast Replay Engine loop (0: classic fallback)
constexpr std::uint32_t kFlagResume = 1u << 6;   // resume_tick is on offer
constexpr std::uint32_t kFlagRangeOn = 1u << 7;  // "Use In/Out range" is on
constexpr std::uint32_t kFlagRangeOk = 1u << 8;  // range export allowed for the current source
constexpr std::uint32_t kFlagReadOnly = 1u << 9; // the workspace is newer / unsaveable
constexpr std::uint32_t kFlagMask = 0x3FFu;

// keys[] slots (editor_actions.REPLAY_LOOP_ACTIONS order) and their defaults
// while nothing is published: [, ], Shift+L, Alt+L, M (Ctrl 1, Alt 2, Shift 4).
enum KeySlot : std::uint32_t { kKeyLoopIn = 0, kKeyLoopOut, kKeyLoopToggle, kKeyLoopClear, kKeyAddMarker };
constexpr std::uint32_t kDefaultKeys[kKeyActions] = {0xDB, 0xDD, 0x4C | (4u << 16), 0x4C | (2u << 16),
                                                     0x4D};

// Bookmark palette (index -> 0xRRGGBB). 1 and 2 equal the death / kill marker
// hues on purpose; the flag shape, not the colour, tells a bookmark apart.
constexpr std::uint32_t kMarkerRgb[kMarkerColors] = {0xF5A64C, 0xFF727A, 0x65B5FF, 0x7BD88F,
                                                     0xC59BFF, 0xFFD866, 0x5FD4D0, 0xC8CCD4};

#pragma pack(push, 1)
struct WireMarker {
    std::uint32_t tick;
    std::uint8_t color;
    std::uint8_t flags;
    std::uint16_t reserved;
    char label[kLabelBytes];
};
struct Wire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t revision;
    std::uint32_t in_tick;
    std::uint32_t out_tick;
    std::uint32_t resume_tick;
    std::uint32_t marker_count;
    std::uint32_t keys[kKeySlots];
    std::uint32_t range_ticks;
    std::uint32_t reserved;
    WireMarker markers[kMaxMarkers];
};
#pragma pack(pop)
static_assert(sizeof(WireMarker) == 40, "Python <IBBH32s bookmark row must match");
static_assert(offsetof(WireMarker, color) == 4 && offsetof(WireMarker, label) == 8,
              "Bookmark row field offsets");
static_assert(offsetof(Wire, sequence) == 8 && offsetof(Wire, flags) == 16 &&
                  offsetof(Wire, in_tick) == 24 && offsetof(Wire, marker_count) == 36 &&
                  offsetof(Wire, keys) == 40 && offsetof(Wire, range_ticks) == 72 &&
                  offsetof(Wire, markers) == 80,
              "Seqlocked demo workspace header");
static_assert(sizeof(Wire) == 1360, "DLYDWS01 block is 1,360 bytes");
static_assert(sizeof(Wire) == dolly::kEditorDemoWorkspaceBytes, "DLYDWS01 size matches the protocol");
static_assert(kWireOffset == 2294784, "DLYDWS01 offset matches dolly/demo_workspace_wire.py WIRE_OFFSET");
static_assert(kWireOffset >= dolly::kEditorFxFilterOffset + 13104,
              "DLYDWS01 follows the DLYFXF01 block");
static_assert(kWireOffset + sizeof(Wire) <=
                  dolly::kEditorFxFilterOffset + dolly::kEditorFxFilterPageBytes,
              "DLYDWS01 fits the FX filter page tail");
static_assert(dolly::kEditorDemoWorkspaceOffset + sizeof(Wire) <= dolly::kMappingBytes,
              "DLYDWS01 fits the mapping");

struct Marker {
    std::uint32_t tick = 0;
    std::uint8_t color = 0;
    // The row's 32 label bytes plus a terminator: a full 32-byte label reads
    // exactly 32 bytes.
    char label[kLabelBytes + 1]{};
};

struct Snapshot {
    std::uint32_t sequence = 0;
    std::uint32_t flags = 0;
    std::uint32_t revision = 0;
    std::uint32_t in_tick = 0;
    std::uint32_t out_tick = 0;
    std::uint32_t resume_tick = 0;
    std::uint32_t marker_count = 0;
    std::uint32_t keys[kKeySlots]{};
    std::uint32_t range_ticks = 0;
    Marker markers[kMaxMarkers];
    bool has(std::uint32_t flag) const noexcept {
        return (flags & flag) != 0;
    }
    bool available() const noexcept {
        return has(kFlagAvailable);
    }
    bool has_in() const noexcept {
        return has(kFlagHasIn);
    }
    bool has_out() const noexcept {
        return has(kFlagHasOut);
    }
    // Both points set (the publisher keeps out - in >= kMinLoopTicks).
    bool complete() const noexcept {
        return has_in() && has_out() && out_tick > in_tick;
    }
    bool loop_on() const noexcept {
        return has(kFlagLoopOn);
    }
    bool loop_held() const noexcept {
        return has(kFlagLoopHeld);
    }
    bool seamless() const noexcept {
        return has(kFlagSeamless);
    }
    bool resume() const noexcept {
        return has(kFlagResume);
    }
    bool range_on() const noexcept {
        return has(kFlagRangeOn);
    }
    bool range_ok() const noexcept {
        return has(kFlagRangeOk);
    }
    bool read_only() const noexcept {
        return has(kFlagReadOnly);
    }
    // The bookmark at `tick`, or nullptr.
    const Marker* marker_at(std::uint32_t tick) const noexcept {
        for (std::uint32_t i = 0; i < marker_count && i < kMaxMarkers; ++i)
            if (markers[i].tick == tick)
                return &markers[i];
        return nullptr;
    }
};

// Rejects the wrong magic or ABI, an odd sequence, unknown flags, a non-zero
// reserved field (header or row), more than 32 bookmarks, a colour above 7,
// bookmark ticks that are not strictly ascending and an Out at or before In.
// A zeroed block (nothing published) is rejected; the caller then treats the
// replay as having no workspace (no loop UI).
inline std::optional<Snapshot> decode(const Wire& wire) noexcept {
    if (std::memcmp(wire.magic, kWireMagic, sizeof(wire.magic)) != 0 || wire.abi != kWireAbi ||
        (wire.sequence & 1u) != 0 || (wire.flags & ~kFlagMask) != 0 ||
        wire.marker_count > kMaxMarkers || wire.reserved != 0)
        return std::nullopt;
    if ((wire.flags & kFlagHasIn) && (wire.flags & kFlagHasOut) && wire.out_tick <= wire.in_tick)
        return std::nullopt;
    Snapshot s;
    s.sequence = wire.sequence;
    s.flags = wire.flags;
    s.revision = wire.revision;
    s.in_tick = wire.in_tick;
    s.out_tick = wire.out_tick;
    s.resume_tick = wire.resume_tick;
    s.marker_count = wire.marker_count;
    std::memcpy(s.keys, wire.keys, sizeof(s.keys));
    s.range_ticks = wire.range_ticks;
    for (std::uint32_t i = 0; i < wire.marker_count; ++i) {
        const WireMarker& w = wire.markers[i];
        if (w.color >= kMarkerColors || w.flags != 0 || w.reserved != 0)
            return std::nullopt;
        if (i && w.tick <= wire.markers[i - 1].tick)
            return std::nullopt;
        Marker& m = s.markers[i];
        m.tick = w.tick;
        m.color = w.color;
        std::memcpy(m.label, w.label, kLabelBytes);
        m.label[kLabelBytes] = '\0';
    }
    return s;
}

// The block Python's pack() writes for these fields (HAS_IN / HAS_OUT /
// RESUME come from the snapshot's flags; an unavailable snapshot packs empty).
inline Wire encode(const Snapshot& s, std::uint32_t sequence = 0) noexcept {
    Wire w{};
    std::memcpy(w.magic, kWireMagic, sizeof(w.magic));
    w.sequence = sequence;
    w.abi = kWireAbi;
    w.revision = s.revision;
    std::memcpy(w.keys, s.keys, sizeof(w.keys));
    if (!(s.flags & kFlagAvailable))
        return w;
    w.flags = s.flags & kFlagMask;
    w.in_tick = (w.flags & kFlagHasIn) ? s.in_tick : 0;
    w.out_tick = (w.flags & kFlagHasOut) ? s.out_tick : 0;
    w.resume_tick = (w.flags & kFlagResume) ? s.resume_tick : 0;
    w.range_ticks = (w.flags & kFlagRangeOk) ? s.range_ticks : 0;
    const std::uint32_t count = std::min(s.marker_count, kMaxMarkers);
    w.marker_count = count;
    for (std::uint32_t i = 0; i < count; ++i) {
        w.markers[i].tick = s.markers[i].tick;
        w.markers[i].color = std::uint8_t(s.markers[i].color < kMarkerColors ? s.markers[i].color : 0);
        std::memcpy(w.markers[i].label, s.markers[i].label, kLabelBytes);
    }
    return w;
}

// A label cut to at most 32 UTF-8 bytes on a code-point boundary (the
// publisher's label_bytes), copied NUL padded into `out`.
inline std::size_t fit_label(const char* text, char (&out)[kLabelBytes + 1]) noexcept {
    std::memset(out, 0, sizeof(out));
    if (!text)
        return 0;
    std::size_t n = 0;
    while (n < kLabelBytes && text[n])
        ++n;
    if (text[n] && n == kLabelBytes)
        while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80)
            --n;
    std::memcpy(out, text, n);
    return n;
}

// ---- Editor action payloads (EditorAction SetLoopIn .. DismissDemoResume) ------------------
constexpr std::uint32_t kLabelSlots = 6;
constexpr std::uint32_t kSlotBytes = 6;
static_assert(kLabelSlots * kSlotBytes >= kLabelBytes, "Six slots carry a 32-byte label");

inline bool valid_tick(double v) noexcept {
    return std::isfinite(v) && v == std::floor(v) && v >= 0 && v <= double(kMaxTick);
}
// SetLoopIn / SetLoopOut: a tick, or -1 to clear the point.
inline bool valid_loop_point(double v) noexcept {
    return v == -1.0 || valid_tick(v);
}
// ToggleLoopRegion: 0 off, 1 on, 2 toggle.
inline bool valid_toggle(double v) noexcept {
    return v == 0.0 || v == 1.0 || v == 2.0;
}
// SetLoopRange: value 0, pose[0] in, pose[1] out, at least kMinLoopTicks apart.
inline bool valid_range(double in, double out) noexcept {
    return valid_tick(in) && valid_tick(out) && out - in >= double(kMinLoopTicks);
}
// One label slot: an exact integer below 2^48 (six little-endian bytes).
inline bool valid_label_slot(double v) noexcept {
    return std::isfinite(v) && v == std::floor(v) && v >= 0 && v < 281474976710656.0;
}

// SetDemoMarker's pose[1..6]: the label as six exact integers below 2^48,
// each six little-endian UTF-8 bytes (36-byte capacity, 32 used). An empty
// label packs as all zeros (the desktop names it "Mark N").
inline void pack_label_pose(const char* label, double (&out)[kLabelSlots]) noexcept {
    char fitted[kLabelBytes + 1];
    fit_label(label, fitted);
    unsigned char raw[kLabelSlots * kSlotBytes]{};
    std::memcpy(raw, fitted, kLabelBytes);
    for (std::uint32_t slot = 0; slot < kLabelSlots; ++slot) {
        std::uint64_t v = 0;
        for (std::uint32_t b = 0; b < kSlotBytes; ++b)
            v |= std::uint64_t(raw[slot * kSlotBytes + b]) << (8 * b);
        out[slot] = double(v);
    }
}
// The label back from six slots: false for an inexact or oversized slot or
// more than 32 bytes before the first NUL. `out` is NUL terminated.
inline bool unpack_label_pose(const double* slots, char (&out)[kLabelBytes + 1]) noexcept {
    std::memset(out, 0, sizeof(out));
    unsigned char raw[kLabelSlots * kSlotBytes]{};
    for (std::uint32_t slot = 0; slot < kLabelSlots; ++slot) {
        if (!valid_label_slot(slots[slot]))
            return false;
        const std::uint64_t v = std::uint64_t(slots[slot]);
        for (std::uint32_t b = 0; b < kSlotBytes; ++b)
            raw[slot * kSlotBytes + b] = static_cast<unsigned char>(v >> (8 * b));
    }
    std::size_t n = 0;
    while (n < sizeof(raw) && raw[n])
        ++n;
    if (n > kLabelBytes)
        return false;
    std::memcpy(out, raw, n);
    return true;
}
// SetDemoMarker: value the tick, pose[0] colour 0..7, pose[1..6] the label.
inline bool valid_marker(double tick, const double* pose) noexcept {
    if (!valid_tick(tick) || !pose)
        return false;
    const double color = pose[0];
    if (!(color == std::floor(color) && color >= 0 && color < double(kMarkerColors)))
        return false;
    char label[kLabelBytes + 1];
    return unpack_label_pose(pose + 1, label);
}

// ---- Transport geometry (pure, headless-testable) ------------------------------------------
// The bracket handles' hit rects in the ruler band, in design px along x.
// In is [xi - 3, xi + 9], Out [xo - 9, xo + 3] (biased into the region). When
// the two would touch (xo - xi < 18) they split at the midpoint into two
// 12 px rects that meet but never overlap. Rects are clipped to the track
// (+/- 3 px). A handle outside [x0, x1] gets no hit rect and instead an edge
// chevron just outside the ruler (left: [x0 - 13, x0 - 4], right:
// [x1 + 4, x1 + 13]); when both handles leave on one side only the nearer one
// keeps its chevron.
struct Span {
    float x0 = 0, x1 = 0;
    bool valid() const noexcept {
        return x1 > x0;
    }
};
struct HandleLayout {
    Span in_hit, out_hit;          // empty when the handle is unset or off view
    int in_edge = 0, out_edge = 0; // -1 left chevron, +1 right chevron, 0 none
    Span in_chevron, out_chevron;
};
constexpr float kHandleHalfInner = 9.0f, kHandleHalfOuter = 3.0f, kHandleSplit = 18.0f;
constexpr float kChevronGap = 4.0f, kChevronWidth = 9.0f;

inline HandleLayout handle_layout(bool has_in, float xi, bool has_out, float xo, float x0,
                                  float x1) noexcept {
    HandleLayout h;
    const auto edge_of = [&](float x) { return x < x0 ? -1 : (x > x1 ? 1 : 0); };
    const int ei = has_in ? edge_of(xi) : 0;
    const int eo = has_out ? edge_of(xo) : 0;
    const bool vi = has_in && ei == 0, vo = has_out && eo == 0;
    if (vi)
        h.in_hit = Span{xi - kHandleHalfOuter, xi + kHandleHalfInner};
    if (vo)
        h.out_hit = Span{xo - kHandleHalfInner, xo + kHandleHalfOuter};
    if (vi && vo && xo - xi < kHandleSplit) {
        const float mid = (xi + std::max(xi, xo)) * 0.5f;
        h.in_hit = Span{mid - 12.0f, mid};
        h.out_hit = Span{mid, mid + 12.0f};
    }
    const float lo = x0 - kHandleHalfOuter, hi = x1 + kHandleHalfOuter;
    for (Span* span : {&h.in_hit, &h.out_hit})
        if (span->valid()) {
            span->x0 = std::clamp(span->x0, lo, hi);
            span->x1 = std::clamp(span->x1, lo, hi);
        }
    h.in_edge = ei;
    h.out_edge = eo;
    // Both off the same side: keep the chevron nearer the view.
    if (ei != 0 && ei == eo) {
        if (ei < 0)
            h.in_edge = 0; // Out is nearer the left edge
        else
            h.out_edge = 0; // In is nearer the right edge
    }
    const Span left{x0 - kChevronGap - kChevronWidth, x0 - kChevronGap};
    const Span right{x1 + kChevronGap, x1 + kChevronGap + kChevronWidth};
    if (h.in_edge)
        h.in_chevron = h.in_edge < 0 ? left : right;
    if (h.out_edge)
        h.out_chevron = h.out_edge < 0 ? left : right;
    return h;
}

// Drag clamps (whole ticks): In stays in [min_tick, out - 16], Out in
// [in + 16, max_tick], so a dragged region is never shorter than 16 ticks.
inline std::int64_t clamp_drag_in(std::int64_t tick, bool has_out, std::int64_t out,
                                  std::int64_t min_tick, std::int64_t max_tick) noexcept {
    const std::int64_t hi = has_out ? std::min(max_tick, out - kMinLoopTicks) : max_tick;
    return std::max(min_tick, std::min(tick, hi));
}
inline std::int64_t clamp_drag_out(std::int64_t tick, bool has_in, std::int64_t in,
                                   std::int64_t min_tick, std::int64_t max_tick) noexcept {
    const std::int64_t lo = has_in ? std::max(min_tick, in + kMinLoopTicks) : min_tick;
    return std::min(max_tick, std::max(tick, lo));
}

} // namespace demo_workspace_wire
