#pragma once
// The live FX filter block (DLYFXF01): the particle systems showing around the
// replay tick (or the Stage's placed FX cues) and the shot's filter over them,
// for the Replay FX drawer and the Stage FX filter card.
//
// dolly/fx_filter.py mirrors this layout (HEADER, ITEM, WIRE_OFFSET); tests
// assert the two stay in step. Do not wrap this header in a namespace named
// `dolly` (see AGENTS.md rule 1).
//
// Layout, seqlocked like every block (Python "<8s10I" header, "<IIBBH128s40s24s"
// rows, 48 + 64 * 204 = 13,104 bytes):
//     0  magic[8]    "DLYFXF01"
//     8  sequence    odd while writing, even when stable
//    12  abi         kWireAbi (1)
//    16  flags       bit0 available (a catalog is published), bit1 hide all,
//                    bit2 Stage (rows are placed FX cues), bit3 a solo is on
//    20  revision    bumps whenever the rows or the filter change
//    24  count       rows in use (0..kMaxItems)
//    28  live        systems emitting at the tick
//    32  hidden      systems the shot hides (rows with kItemHidden)
//    36  tick        replay tick (or Stage time in ms) the rows describe
//    40  key         the FX filter chord (SceneKey::FxFilter): vk | modifiers << 16,
//                    0 cleared (DLYSCNK1 is full, so the chord rides here)
//    44  reserved    0
//    48  items[64]   hash_lo, hash_hi, category, flags, instances, path, name, owner
//
// Offset: its own 16 KiB page appended after the Collab page
// (kEditorFxFilterOffset, 2,281,472); kMappingBytes grows to 2,297,856.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

#include "dolly_protocol.hpp"

namespace fx_filter {

constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'F', 'X', 'F', '0', '1'};
constexpr std::uint32_t kWireAbi = 1;
constexpr std::size_t kWireOffset = dolly::kEditorFxFilterOffset;
constexpr std::uint32_t kMaxItems = 64;
// Hidden systems a shot may keep (each always has a row, so a mute can be undone).
constexpr std::uint32_t kMaxHidden = 48;
constexpr std::size_t kPathBytes = 128;
constexpr std::size_t kNameBytes = 40;
constexpr std::size_t kOwnerBytes = 24;

constexpr std::uint32_t kFlagAvailable = 1u << 0;
constexpr std::uint32_t kFlagHideAll = 1u << 1;
constexpr std::uint32_t kFlagStage = 1u << 2;
constexpr std::uint32_t kFlagSolo = 1u << 3;
constexpr std::uint32_t kFlagMask = 0xFu;

constexpr std::uint8_t kItemEmitting = 1u << 0;
constexpr std::uint8_t kItemHidden = 1u << 1;
constexpr std::uint8_t kItemSolo = 1u << 2;
constexpr std::uint8_t kItemMask = 0x7u;

// Category tabs (dolly/fx_filter.py CATEGORIES).
enum Category : std::uint8_t { kAbilities = 0, kCombat = 1, kWorld = 2, kCategoryCount = 3 };

#pragma pack(push, 1)
struct WireItem {
    std::uint32_t hash_lo;
    std::uint32_t hash_hi;
    std::uint8_t category;
    std::uint8_t flags;
    std::uint16_t instances;
    char path[kPathBytes];
    char name[kNameBytes];
    char owner[kOwnerBytes];
};
struct Wire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t revision;
    std::uint32_t count;
    std::uint32_t live;
    std::uint32_t hidden;
    std::uint32_t tick;
    std::uint32_t key;
    std::uint32_t reserved;
    WireItem items[kMaxItems];
};
#pragma pack(pop)
static_assert(sizeof(WireItem) == 204, "Python <IIBBH128s40s24s FX filter row must match");
static_assert(offsetof(WireItem, path) == 12 && offsetof(WireItem, name) == 140 &&
                  offsetof(WireItem, owner) == 180,
              "FX filter row field offsets");
static_assert(offsetof(Wire, sequence) == 8 && offsetof(Wire, key) == 40 &&
                  offsetof(Wire, items) == 48,
              "Seqlocked FX filter header");
static_assert(sizeof(Wire) == 13104, "DLYFXF01 block is 13,104 bytes");
static_assert(kWireOffset == 2281472, "DLYFXF01 offset matches dolly/fx_filter.py WIRE_OFFSET");
static_assert(kWireOffset >= dolly::kEditorCollabOffset + dolly::kEditorCollabPageBytes,
              "DLYFXF01 follows the Collab page");
static_assert(kWireOffset + sizeof(Wire) <=
                  dolly::kEditorFxFilterOffset + dolly::kEditorFxFilterPageBytes,
              "DLYFXF01 fits its page");
static_assert(kWireOffset + sizeof(Wire) <= dolly::kMappingBytes, "DLYFXF01 fits the mapping");
static_assert(kMaxHidden < kMaxItems, "Every hidden system keeps a row");

struct Item {
    std::uint64_t hash = 0;
    std::uint8_t category = kWorld;
    std::uint8_t flags = 0;
    std::uint16_t instances = 0;
    char path[kPathBytes]{};
    char name[kNameBytes]{};
    char owner[kOwnerBytes]{};
    bool emitting() const noexcept {
        return (flags & kItemEmitting) != 0;
    }
    bool hidden() const noexcept {
        return (flags & kItemHidden) != 0;
    }
    bool solo() const noexcept {
        return (flags & kItemSolo) != 0;
    }
};

struct Snapshot {
    std::uint32_t sequence = 0;
    std::uint32_t flags = 0;
    std::uint32_t revision = 0;
    std::uint32_t count = 0;
    std::uint32_t live = 0;
    std::uint32_t hidden = 0;
    std::uint32_t tick = 0;
    // The FX filter chord: vk | modifiers << 16 (0 cleared).
    std::uint32_t key = 0;
    Item items[kMaxItems];
    bool available() const noexcept {
        return (flags & kFlagAvailable) != 0;
    }
    bool hide_all() const noexcept {
        return (flags & kFlagHideAll) != 0;
    }
    bool stage() const noexcept {
        return (flags & kFlagStage) != 0;
    }
    bool solo_active() const noexcept {
        return (flags & kFlagSolo) != 0;
    }
    // The soloed row, or nullptr.
    const Item* solo_item() const noexcept {
        for (std::uint32_t i = 0; i < count && i < kMaxItems; ++i)
            if (items[i].solo())
                return &items[i];
        return nullptr;
    }
    // Whether the filter withholds the effect at `path` (Stage cues).
    bool suppressed(const char* path) const noexcept;
};

// A text field: NUL-terminated inside its bytes, every byte after the
// terminator NUL.
template <std::size_t N> inline bool terminated(const char (&text)[N]) noexcept {
    const void* nul = std::memchr(text, 0, N);
    if (!nul)
        return false;
    for (const char* q = static_cast<const char*>(nul); q < text + N; ++q)
        if (*q)
            return false;
    return true;
}

template <std::size_t N> inline void copy_text(char (&dst)[N], const char* src) noexcept {
    std::memset(dst, 0, N);
    if (!src)
        return;
    std::size_t n = 0;
    while (n + 1 < N && src[n])
        ++n;
    std::memcpy(dst, src, n);
}

// Rejects the wrong magic or ABI, unknown header or row flags, more rows than
// fit, an unknown category, an unterminated text field, a row without a path,
// two rows of one system, more than one solo row, a solo row without the solo
// flag (or the reverse) and counts that disagree with the rows. A zeroed block
// (nothing published) is rejected.
inline std::optional<Snapshot> decode(const Wire& wire) noexcept {
    if (std::memcmp(wire.magic, kWireMagic, sizeof(wire.magic)) != 0 || wire.abi != kWireAbi ||
        (wire.flags & ~kFlagMask) != 0 || wire.count > kMaxItems || (wire.sequence & 1u) != 0 ||
        wire.reserved != 0 || (wire.key >> 16) > 7u)
        return std::nullopt;
    Snapshot s;
    s.sequence = wire.sequence;
    s.flags = wire.flags;
    s.revision = wire.revision;
    s.count = wire.count;
    s.live = wire.live;
    s.hidden = wire.hidden;
    s.tick = wire.tick;
    s.key = wire.key;
    std::uint32_t live = 0, hidden = 0, solos = 0;
    for (std::uint32_t i = 0; i < wire.count; ++i) {
        const WireItem& w = wire.items[i];
        if (w.category >= kCategoryCount || (w.flags & ~kItemMask) != 0 || !terminated(w.path) ||
            !terminated(w.name) || !terminated(w.owner) || w.path[0] == '\0')
            return std::nullopt;
        Item& it = s.items[i];
        it.hash = std::uint64_t(w.hash_lo) | (std::uint64_t(w.hash_hi) << 32);
        for (std::uint32_t j = 0; j < i; ++j)
            if (s.items[j].hash == it.hash)
                return std::nullopt;
        it.category = w.category;
        it.flags = w.flags;
        it.instances = w.instances;
        std::memcpy(it.path, w.path, sizeof(it.path));
        std::memcpy(it.name, w.name, sizeof(it.name));
        std::memcpy(it.owner, w.owner, sizeof(it.owner));
        live += it.emitting() ? 1u : 0u;
        hidden += it.hidden() ? 1u : 0u;
        solos += it.solo() ? 1u : 0u;
    }
    if (live != wire.live || hidden != wire.hidden || hidden > kMaxHidden || solos > 1 ||
        (solos == 1) != ((wire.flags & kFlagSolo) != 0))
        return std::nullopt;
    if ((wire.flags & kFlagAvailable) == 0 && wire.count != 0)
        return std::nullopt;
    return s;
}

inline Wire encode(const Snapshot& s, std::uint32_t sequence = 0) noexcept {
    Wire w{};
    std::memcpy(w.magic, kWireMagic, sizeof(w.magic));
    w.sequence = sequence;
    w.abi = kWireAbi;
    w.revision = s.revision;
    w.tick = s.tick;
    w.key = (s.key >> 16) <= 7u ? s.key : 0u;
    const std::uint32_t count = s.count < kMaxItems ? s.count : kMaxItems;
    std::uint32_t solos = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        const Item& it = s.items[i];
        WireItem& o = w.items[i];
        o.hash_lo = std::uint32_t(it.hash);
        o.hash_hi = std::uint32_t(it.hash >> 32);
        o.category = it.category < kCategoryCount ? it.category : std::uint8_t(kWorld);
        o.flags = std::uint8_t(it.flags & kItemMask);
        if ((o.flags & kItemSolo) && solos++)
            o.flags = std::uint8_t(o.flags & ~kItemSolo);
        o.instances = it.instances;
        copy_text(o.path, it.path);
        copy_text(o.name, it.name);
        copy_text(o.owner, it.owner);
        w.live += (o.flags & kItemEmitting) ? 1u : 0u;
        w.hidden += (o.flags & kItemHidden) ? 1u : 0u;
    }
    w.count = count;
    w.flags = (s.flags & (kFlagAvailable | kFlagHideAll | kFlagStage)) | (solos ? kFlagSolo : 0u);
    if (count)
        w.flags |= kFlagAvailable;
    return w;
}

// Effect paths compare without case (rows carry the lower-case path).
inline bool same_path(const char* a, const char* b) noexcept {
    for (;; ++a, ++b) {
        const char x = (*a >= 'A' && *a <= 'Z') ? char(*a + 32) : *a;
        const char y = (*b >= 'A' && *b <= 'Z') ? char(*b + 32) : *b;
        if (x != y)
            return false;
        if (!x)
            return true;
    }
}

inline bool Snapshot::suppressed(const char* path) const noexcept {
    if (hide_all())
        return true;
    if (!path || !path[0])
        return false;
    if (const Item* solo = solo_item())
        return !same_path(solo->path, path);
    for (std::uint32_t i = 0; i < count && i < kMaxItems; ++i)
        if (items[i].hidden() && same_path(items[i].path, path))
            return true;
    return false;
}

// Whether the filter withholds anything a placed Stage FX cue could play.
inline bool filters_cues(const Snapshot& s) noexcept {
    return s.hide_all() || s.solo_active() || s.hidden != 0;
}

// The Stage FX cues the spawner plays under the filter: `in` without the
// suppressed cues, every kept cue unchanged (ids stay, so a kept effect never
// restarts and a removed one is released at once). `Config` is a
// stage_fx::Config (count, sequence, cues[i].path). Returns the cues removed.
template <class Config>
inline std::uint32_t filter_cues(const Config& in, const Snapshot& s, Config& out) noexcept {
    out.sequence = in.sequence;
    out.count = 0;
    std::uint32_t removed = 0;
    for (std::uint32_t i = 0; i < in.count; ++i) {
        if (s.suppressed(in.cues[i].path)) {
            ++removed;
            continue;
        }
        out.cues[out.count++] = in.cues[i];
    }
    return removed;
}

// Editor action payloads (EditorAction SetFxHidden .. ResetFxFilter). A hash
// travels as two exact 32-bit halves in doubles so a row that moved between
// frames never mutes the wrong system.
inline bool valid_half(double v) noexcept {
    return std::isfinite(v) && v == std::floor(v) && v >= 0 && v <= 4294967295.0;
}
inline std::uint64_t join_hash(double lo, double hi) noexcept {
    return std::uint64_t(lo) | (std::uint64_t(hi) << 32);
}
// SetFxHidden: value the row index, pose[0] 0 | 1, pose[1] hash_lo, pose[2] hash_hi.
inline bool valid_hidden(double row, double on, double lo, double hi) noexcept {
    return std::isfinite(row) && row == std::floor(row) && row >= 0 && row < kMaxItems &&
           (on == 0.0 || on == 1.0) && valid_half(lo) && valid_half(hi) && join_hash(lo, hi) != 0;
}
// SetFxSolo: value 0 clear | 1 set, pose[0] hash_lo, pose[1] hash_hi (a set needs a hash).
inline bool valid_solo(double set, double lo, double hi) noexcept {
    if (set == 0.0)
        return lo == 0.0 && hi == 0.0;
    return set == 1.0 && valid_half(lo) && valid_half(hi) && join_hash(lo, hi) != 0;
}
// SetFxHideAll: value 0 | 1, no pose.
inline bool valid_hide_all(double on) noexcept {
    return on == 0.0 || on == 1.0;
}

} // namespace fx_filter
