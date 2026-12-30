#pragma once
// Interactive Map Piece & Map Lamp Overrides wire block (DLYMAP01).
// Lives in the unused 4,064 B tail of the DLYLGT02 page (DLYLGT02 uses 4,128 B
// of 8,192 B), keeping kMappingBytes at 2,531,328 B (0-byte SHM growth).
//
// Only pieces and lamps explicitly edited (hidden/muted or moved/rotated/scaled)
// cross the wire, keeping the Outliner completely uncluttered while persisting
// deterministically across `.dolly.json` saves and map reloads.
#include "dolly_protocol.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dolly::map_edit_wire {

constexpr std::size_t kOffset = kEditorSceneLightMountOffset + 4160;
constexpr std::uint32_t kAbi = 1;
constexpr char kMagic[8] = {'D', 'L', 'Y', 'M', 'A', 'P', '0', '1'};
constexpr std::size_t kMaxEdits = 48;

constexpr std::uint32_t kFlagPiecePickMode = 1u << 0;
constexpr std::uint32_t kFlagLampPickMode = 1u << 1;
constexpr std::uint32_t kFlagGizmoEnabled = 1u << 2;
constexpr std::uint32_t kFlagInvertMap = 1u << 3;
constexpr std::uint32_t kFlagAllLightsOff = 1u << 4;

constexpr std::uint8_t kKindPiece = 0;
constexpr std::uint8_t kKindLamp = 1;

constexpr std::uint8_t kRowHidden = 1u << 0;
constexpr std::uint8_t kRowTransformed = 1u << 1;
constexpr std::uint8_t kRowSelected = 1u << 2;

// MapEditAction (EditorAction 282) op codes passed in value:
constexpr std::uint32_t kOpTogglePiecePick = 0;  // pose[0] = 0|1
constexpr std::uint32_t kOpToggleLampPick = 1;   // pose[0] = 0|1
constexpr std::uint32_t kOpSelectOrTouch = 2;    // pose[0]=key_lo, pose[1]=key_hi, pose[2]=kind, pose[3..5]=orig_pos, pose[6]=size_packed
constexpr std::uint32_t kOpSetHidden = 3;        // pose[0]=uid, pose[1]=hidden 0|1
constexpr std::uint32_t kOpTransform = 4;        // pose[0..2]=pos, pose[3..5]=angles, pose[6]=scale (selected or uid via value high bits)
constexpr std::uint32_t kOpResetOne = 5;         // pose[0]=uid (restores original transform/visibility & removes row)
constexpr std::uint32_t kOpRestoreAllPieces = 6;
constexpr std::uint32_t kOpToggleLampMute = 7;   // pose[0]=key_lo, pose[1]=key_hi, pose[2..4]=orig_pos, pose[5]=radius_or_size
constexpr std::uint32_t kOpRestoreAllLamps = 8;
constexpr std::uint32_t kOpSelectUid = 9;        // pose[0]=uid (0 clears selection)
constexpr std::uint32_t kOpToggleAllLightsOff = 10; // pose[0]=0|1 (mutes all live map lights)

// Deterministic 64-bit key from kind + 1-HU quantized world position + 2-HU quantized size.
inline std::uint64_t make_piece_key(std::uint8_t kind, const float orig_pos[3],
                                    const float orig_size[3]) noexcept {
    std::uint64_t h = 14695981039346656037ull ^ std::uint64_t(kind);
    h *= 1099511628211ull;
    const auto mix_i32 = [&](std::int32_t v) noexcept {
        for (int b = 0; b < 4; ++b) {
            h ^= std::uint64_t((std::uint32_t(v) >> (b * 8)) & 0xFFu);
            h *= 1099511628211ull;
        }
    };
    for (int i = 0; i < 3; ++i)
        mix_i32(std::int32_t(std::llround(double(orig_pos[i]))));
    for (int i = 0; i < 3; ++i)
        mix_i32(std::int32_t(std::llround(double(orig_size[i]) * 0.5)));
    return h ? h : 1ull;
}

#pragma pack(push, 1)
struct RowWire {
    std::uint64_t piece_key;
    std::uint32_t uid;
    std::uint8_t kind;
    std::uint8_t flags;
    std::uint16_t pad;
    float orig_pos[3];
    float orig_size[3];
    float pos[3];
    float angles[3];
    float scale;
    char label[12];
};

struct Wire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t count;
    std::int32_t selected_index;
    std::uint32_t map_hash;
    std::uint32_t reserved[8];
    RowWire rows[kMaxEdits];
};
#pragma pack(pop)

static_assert(sizeof(RowWire) == 80, "MapEdit RowWire size must match Python");
static_assert(sizeof(Wire) == 3904, "DLYMAP01 size must match Python");
static_assert(offsetof(Wire, sequence) == 8, "Seqlocked DLYMAP01 layout");
static_assert(kOffset == 2334784, "DLYMAP01 offset");
static_assert(kOffset + sizeof(Wire) <=
                  kEditorSceneLightMountOffset + kEditorSceneLightMountPageBytes,
              "DLYMAP01 fits in DLYLGT02 page tail");

struct Row {
    std::uint64_t piece_key = 0;
    std::uint32_t uid = 0;
    std::uint8_t kind = kKindPiece;
    bool hidden = false;
    bool transformed = false;
    bool selected = false;
    float orig_pos[3]{};
    float orig_size[3]{};
    float pos[3]{};
    float angles[3]{};
    float scale = 1.0f;
    char label[12]{};
};

struct Config {
    std::uint32_t sequence = 0;
    bool piece_pick_mode = false;
    bool lamp_pick_mode = false;
    bool gizmo_enabled = true;
    bool invert_map = false;
    bool all_lights_off = false;
    std::uint32_t count = 0;
    std::int32_t selected_index = -1;
    std::uint32_t map_hash = 0;
    std::array<Row, kMaxEdits> rows{};

    const Row* selected_row() const noexcept {
        if (selected_index < 0 || std::uint32_t(selected_index) >= count)
            return nullptr;
        return &rows[std::size_t(selected_index)];
    }
};

inline bool finite3(const float v[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

inline bool decode(const Wire& w, Config& out) noexcept {
    if (std::memcmp(w.magic, kMagic, sizeof(kMagic)) != 0 || w.abi != kAbi || (w.sequence & 1u) ||
        w.count > kMaxEdits)
        return false;
    if (w.selected_index < -1 || (w.selected_index >= 0 && std::uint32_t(w.selected_index) >= w.count))
        return false;
    Config c{};
    c.sequence = w.sequence;
    c.piece_pick_mode = (w.flags & kFlagPiecePickMode) != 0;
    c.lamp_pick_mode = (w.flags & kFlagLampPickMode) != 0;
    c.gizmo_enabled = (w.flags & kFlagGizmoEnabled) != 0;
    c.invert_map = (w.flags & kFlagInvertMap) != 0;
    c.all_lights_off = (w.flags & kFlagAllLightsOff) != 0;
    c.count = w.count;
    c.selected_index = w.selected_index;
    c.map_hash = w.map_hash;
    for (std::uint32_t i = 0; i < w.count; ++i) {
        const auto& rw = w.rows[i];
        if (!rw.piece_key || !rw.uid || rw.kind > kKindLamp || !finite3(rw.orig_pos) ||
            !finite3(rw.orig_size) || !finite3(rw.pos) || !finite3(rw.angles) ||
            !std::isfinite(rw.scale) || rw.scale < 0.05f || rw.scale > 20.0f)
            return false;
        Row& r = c.rows[i];
        r.piece_key = rw.piece_key;
        r.uid = rw.uid;
        r.kind = rw.kind;
        r.hidden = (rw.flags & kRowHidden) != 0;
        r.transformed = (rw.flags & kRowTransformed) != 0;
        r.selected = (rw.flags & kRowSelected) != 0;
        for (int a = 0; a < 3; ++a) {
            r.orig_pos[a] = rw.orig_pos[a];
            r.orig_size[a] = rw.orig_size[a];
            r.pos[a] = rw.pos[a];
            r.angles[a] = rw.angles[a];
        }
        r.scale = rw.scale;
        std::memcpy(r.label, rw.label, sizeof(r.label));
        r.label[sizeof(r.label) - 1] = '\0';
    }
    out = c;
    return true;
}

inline Wire encode(const Config& c, std::uint32_t sequence = 0) noexcept {
    Wire w{};
    std::memcpy(w.magic, kMagic, sizeof(kMagic));
    w.sequence = sequence & ~1u;
    w.abi = kAbi;
    w.flags = (c.piece_pick_mode ? kFlagPiecePickMode : 0u) |
              (c.lamp_pick_mode ? kFlagLampPickMode : 0u) |
              (c.gizmo_enabled ? kFlagGizmoEnabled : 0u) |
              (c.invert_map ? kFlagInvertMap : 0u) |
              (c.all_lights_off ? kFlagAllLightsOff : 0u);
    w.count = std::min<std::uint32_t>(c.count, std::uint32_t(kMaxEdits));
    w.selected_index =
        (c.selected_index >= 0 && std::uint32_t(c.selected_index) < w.count) ? c.selected_index : -1;
    w.map_hash = c.map_hash;
    for (std::uint32_t i = 0; i < w.count; ++i) {
        const Row& r = c.rows[i];
        auto& rw = w.rows[i];
        rw.piece_key = r.piece_key;
        rw.uid = r.uid;
        rw.kind = r.kind <= kKindLamp ? r.kind : kKindPiece;
        rw.flags = (r.hidden ? kRowHidden : 0u) | (r.transformed ? kRowTransformed : 0u) |
                   (r.selected ? kRowSelected : 0u);
        for (int a = 0; a < 3; ++a) {
            rw.orig_pos[a] = r.orig_pos[a];
            rw.orig_size[a] = r.orig_size[a];
            rw.pos[a] = r.pos[a];
            rw.angles[a] = r.angles[a];
        }
        rw.scale = std::clamp(r.scale, 0.05f, 20.0f);
        std::memcpy(rw.label, r.label, sizeof(rw.label));
        rw.label[sizeof(rw.label) - 1] = '\0';
    }
    return w;
}

} // namespace dolly::map_edit_wire
