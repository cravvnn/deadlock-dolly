// DLYFXF01 Live FX filter block: the byte layout Python packs ("<8s10I" header,
// "<IIBBH128s40s24s" rows), decode validation, the encode round trip, the
// Stage cue filter (hide all, solo, hidden paths without case) and the editor
// action payloads of SetFxHidden .. ResetFxFilter (229..232).
#include "dolly_editor.hpp"
#include "dolly_fx_filter_wire.hpp"
#include "dolly_protocol.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace dolly;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void put_u32(std::vector<unsigned char>& bytes, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i)
        bytes[at + i] = static_cast<unsigned char>(v >> (8 * i));
}
void put_u16(std::vector<unsigned char>& bytes, std::size_t at, std::uint16_t v) {
    bytes[at] = static_cast<unsigned char>(v);
    bytes[at + 1] = static_cast<unsigned char>(v >> 8);
}
void put_str(std::vector<unsigned char>& bytes, std::size_t at, const char* text) {
    std::memcpy(bytes.data() + at, text, std::strlen(text));
}

constexpr std::size_t kHeader = 48;
constexpr std::size_t kRow = 204;

struct PyRow {
    std::uint64_t hash;
    std::uint8_t category, flags;
    std::uint16_t instances;
    const char* path;
    const char* name;
    const char* owner;
};

// A block packed field by field at Python's offsets (not through the C++
// struct), so a layout drift on either side fails here.
std::vector<unsigned char> python_block(const std::vector<PyRow>& rows, std::uint32_t flags,
                                        std::uint32_t key = 'V') {
    std::vector<unsigned char> b(sizeof(fx_filter::Wire), 0);
    std::memcpy(b.data(), "DLYFXF01", 8);
    std::uint32_t live = 0, hidden = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const PyRow& r = rows[i];
        const std::size_t at = kHeader + i * kRow;
        put_u32(b, at, std::uint32_t(r.hash));
        put_u32(b, at + 4, std::uint32_t(r.hash >> 32));
        b[at + 8] = r.category;
        b[at + 9] = r.flags;
        put_u16(b, at + 10, r.instances);
        put_str(b, at + 12, r.path);
        put_str(b, at + 140, r.name);
        put_str(b, at + 180, r.owner);
        live += (r.flags & fx_filter::kItemEmitting) ? 1u : 0u;
        hidden += (r.flags & fx_filter::kItemHidden) ? 1u : 0u;
    }
    put_u32(b, 8, 12);  // sequence
    put_u32(b, 12, 1);  // abi
    put_u32(b, 16, flags);
    put_u32(b, 20, 7);  // revision
    put_u32(b, 24, std::uint32_t(rows.size()));
    put_u32(b, 28, live);
    put_u32(b, 32, hidden);
    put_u32(b, 36, 40000);
    put_u32(b, 40, key);
    return b;
}

std::optional<fx_filter::Snapshot> decode_bytes(const std::vector<unsigned char>& b) {
    fx_filter::Wire w{};
    std::memcpy(&w, b.data(), sizeof(w));
    return fx_filter::decode(w);
}

const std::vector<PyRow> kRows{
    {0x82c84e544b1ab301ull, fx_filter::kAbilities, fx_filter::kItemEmitting, 2,
     "particles/abilities/sprint/sprint.vpcf", "Sprint", "Sprint"},
    {0x6fb00b4ffb416d04ull, fx_filter::kCombat, fx_filter::kItemHidden, 1,
     "particles/impact_fx/headshot.vpcf", "Headshot", "Combat"},
    {0x2b6ecfac619c1c2eull, fx_filter::kWorld, 0, 1,
     "particles/npc/trooper/trooper_muzzle_flash.vpcf", "Muzzle flash", "Trooper"},
};

void test_layout() {
    static_assert(sizeof(fx_filter::WireItem) == kRow, "row size");
    static_assert(sizeof(fx_filter::Wire) == kHeader + 64 * kRow, "block size");
    static_assert(sizeof(fx_filter::Wire) == 13104, "block size in bytes");
    static_assert(offsetof(fx_filter::Wire, key) == 40 && offsetof(fx_filter::Wire, items) == 48,
                  "header offsets");
    static_assert(offsetof(fx_filter::WireItem, path) == 12 &&
                      offsetof(fx_filter::WireItem, name) == 140 &&
                      offsetof(fx_filter::WireItem, owner) == 180,
                  "row offsets");
    static_assert(kEditorFxFilterOffset == 2281472 && kEditorStageFxCpOffset == 2297856 &&
                      kEditorStageConstraintsOffset == 2314240 && kMappingBytes == 2342912,
                  "the FX filter page follows Collab and precedes DLYFX002 and DLYCON01");
    static_assert(fx_filter::kWireOffset + sizeof(fx_filter::Wire) <= kMappingBytes,
                  "the block fits the mapping");
    static_assert(unsigned(EditorAction::SetFxHidden) == 229 &&
                      unsigned(EditorAction::SetFxSolo) == 230 &&
                      unsigned(EditorAction::SetFxHideAll) == 231 &&
                      unsigned(EditorAction::ResetFxFilter) == 232 &&
                      unsigned(kEditorActionLast) > 232,
                  "FX filter actions are appended after 228");
    static_assert(unsigned(SceneKey::FxFilter) == kSceneKeyWireCount &&
                      kSceneKeyWireCount + 1 == kSceneKeyCount,
                  "the FX filter key rides outside DLYSCNK1");
}

void test_decode() {
    const auto b = python_block(kRows, fx_filter::kFlagAvailable);
    const auto s = decode_bytes(b);
    require(s.has_value(), "a Python block did not decode");
    require(s->count == 3 && s->live == 1 && s->hidden == 1 && s->tick == 40000 &&
                s->revision == 7 && s->key == 'V' && s->available() && !s->hide_all() &&
                !s->stage() && !s->solo_active(),
            "header fields decoded wrong");
    require(s->items[0].hash == 0x82c84e544b1ab301ull && s->items[0].instances == 2 &&
                s->items[0].emitting() && std::strcmp(s->items[0].name, "Sprint") == 0 &&
                std::strcmp(s->items[2].owner, "Trooper") == 0 && s->items[1].hidden() &&
                s->items[1].category == fx_filter::kCombat,
            "rows decoded wrong");

    // Round trip through encode.
    const fx_filter::Wire again = fx_filter::encode(*s, 12);
    require(std::memcmp(&again, b.data(), sizeof(again)) == 0, "encode did not round trip");

    auto bad = [&](auto mutate, const char* message) {
        auto copy = b;
        mutate(copy);
        require(!decode_bytes(copy).has_value(), message);
    };
    bad([](auto& c) { c[0] = 'X'; }, "wrong magic accepted");
    bad([](auto& c) { put_u32(c, 12, 2); }, "wrong ABI accepted");
    bad([](auto& c) { put_u32(c, 8, 13); }, "a torn (odd) sequence accepted");
    bad([](auto& c) { put_u32(c, 16, 1u | 16u); }, "unknown header flags accepted");
    bad([](auto& c) { put_u32(c, 24, 65); }, "more rows than fit accepted");
    bad([](auto& c) { put_u32(c, 44, 1); }, "a non-zero reserved word accepted");
    bad([](auto& c) { put_u32(c, 40, 'V' | (8u << 16)); }, "unknown key modifiers accepted");
    bad([](auto& c) { c[kHeader + 8] = 3; }, "an unknown category accepted");
    bad([](auto& c) { c[kHeader + 9] = 0x40; }, "unknown row flags accepted");
    bad([](auto& c) { c[kHeader + 9] = 5u << fx_filter::kItemAbilitySlotShift; },
        "out-of-range ability slot (>4) accepted");
    {
        auto with_slot = b;
        with_slot[kHeader + 9] =
            fx_filter::kItemEmitting | std::uint8_t(3u << fx_filter::kItemAbilitySlotShift);
        const auto dec = decode_bytes(with_slot);
        require(dec.has_value() && dec->items[0].ability_slot() == 3u,
                "valid ability slot 1..4 failed to decode");
    }
    bad([](auto& c) { std::memset(c.data() + kHeader + 12, 'a', 128); },
        "an unterminated path accepted");
    bad([](auto& c) { std::memset(c.data() + kHeader + 12, 0, 128); }, "an empty path accepted");
    bad([](auto& c) { c[kHeader + 140 + 30] = 'x'; }, "bytes after a name's NUL accepted");
    bad([](auto& c) {
        put_u32(c, kHeader + kRow, std::uint32_t(0x82c84e544b1ab301ull));
        put_u32(c, kHeader + kRow + 4, std::uint32_t(0x82c84e544b1ab301ull >> 32));
    }, "two rows of one system accepted");
    bad([](auto& c) { put_u32(c, 28, 2); }, "a live count that disagrees accepted");
    bad([](auto& c) { put_u32(c, 32, 0); }, "a hidden count that disagrees accepted");
    bad([](auto& c) { c[kHeader + 9] = fx_filter::kItemSolo | fx_filter::kItemEmitting; },
        "a solo row without the solo flag accepted");
    bad([](auto& c) { put_u32(c, 16, fx_filter::kFlagAvailable | fx_filter::kFlagSolo); },
        "the solo flag without a solo row accepted");
    bad([](auto& c) { put_u32(c, 16, 0); }, "rows on an unavailable block accepted");
    require(!decode_bytes(std::vector<unsigned char>(sizeof(fx_filter::Wire), 0)).has_value(),
            "a zeroed block decoded");

    // Two solo rows never decode; encode keeps only the first.
    auto two = kRows;
    two[0].flags |= fx_filter::kItemSolo;
    two[2].flags |= fx_filter::kItemSolo;
    require(!decode_bytes(python_block(two, fx_filter::kFlagAvailable | fx_filter::kFlagSolo))
                 .has_value(),
            "two solo rows accepted");
    fx_filter::Snapshot snap = *s;
    snap.items[0].flags |= fx_filter::kItemSolo;
    snap.items[2].flags |= fx_filter::kItemSolo;
    const auto kept = fx_filter::decode(fx_filter::encode(snap, 4));
    require(kept && kept->solo_active() && kept->solo_item() == &kept->items[0] &&
                !kept->items[2].solo(),
            "encode kept more than one solo");

    // An empty, available list (nothing emitting) decodes.
    require(decode_bytes(python_block({}, fx_filter::kFlagAvailable)).has_value(),
            "an empty list did not decode");
    require(decode_bytes(python_block({}, 0)).has_value(),
            "an unavailable empty block did not decode");

    // More hidden rows than the shot can hold.
    std::vector<PyRow> many;
    static char paths[fx_filter::kMaxHidden + 1][64];
    for (std::uint32_t i = 0; i <= fx_filter::kMaxHidden; ++i) {
        std::snprintf(paths[i], sizeof(paths[i]), "particles/test/fx_%u.vpcf", i);
        many.push_back({0x1000ull + i, fx_filter::kWorld, fx_filter::kItemHidden, 1, paths[i],
                        "Effect", "World"});
    }
    require(!decode_bytes(python_block(many, fx_filter::kFlagAvailable)).has_value(),
            "more hidden rows than kMaxHidden accepted");
    many.pop_back();
    require(decode_bytes(python_block(many, fx_filter::kFlagAvailable)).has_value(),
            "kMaxHidden hidden rows rejected");
}

struct MockCue {
    std::uint32_t id = 0;
    char path[128]{};
};
struct MockConfig {
    std::uint32_t sequence = 0;
    std::uint32_t count = 0;
    MockCue cues[8];
};

void test_suppressed_and_cues() {
    auto s = *decode_bytes(python_block(kRows, fx_filter::kFlagAvailable | fx_filter::kFlagStage));
    require(s.stage(), "Stage flag lost");
    require(s.suppressed("particles/impact_fx/headshot.vpcf") &&
                s.suppressed("PARTICLES/Impact_FX/HeadShot.vpcf"),
            "a hidden path (any case) was not suppressed");
    require(!s.suppressed("particles/abilities/sprint/sprint.vpcf") && !s.suppressed("") &&
                !s.suppressed(nullptr),
            "a shown path was suppressed");
    require(fx_filter::filters_cues(s), "a hidden row did not filter cues");

    MockConfig in{};
    in.sequence = 9;
    const char* paths[]{"particles/abilities/sprint/sprint.vpcf",
                        "particles/impact_fx/headshot.vpcf",
                        "particles/npc/trooper/trooper_muzzle_flash.vpcf"};
    for (std::uint32_t i = 0; i < 3; ++i) {
        in.cues[i].id = 10 + i;
        std::snprintf(in.cues[i].path, sizeof(in.cues[i].path), "%s", paths[i]);
    }
    in.count = 3;
    MockConfig out{};
    require(fx_filter::filter_cues(in, s, out) == 1 && out.count == 2 && out.sequence == 9 &&
                out.cues[0].id == 10 && out.cues[1].id == 12,
            "the hidden cue was not removed, or kept cues changed");

    // Solo: only the soloed path plays.
    s.items[2].flags |= fx_filter::kItemSolo;
    s.flags |= fx_filter::kFlagSolo;
    require(fx_filter::filter_cues(in, s, out) == 2 && out.count == 1 && out.cues[0].id == 12,
            "solo let another cue through");
    // Hide all: nothing plays.
    s.flags |= fx_filter::kFlagHideAll;
    require(fx_filter::filter_cues(in, s, out) == 3 && out.count == 0,
            "hide all let a cue through");

    // No filter: every cue plays unchanged.
    auto clear = *decode_bytes(python_block({kRows[0], kRows[2]}, fx_filter::kFlagAvailable));
    require(!fx_filter::filters_cues(clear) && fx_filter::filter_cues(in, clear, out) == 0 &&
                out.count == 3,
            "an empty filter removed cues");
}

void test_payloads() {
    const double lo = double(0x4b1ab301u), hi = double(0x82c84e54u);
    require(fx_filter::join_hash(lo, hi) == 0x82c84e544b1ab301ull, "hash halves joined wrong");
    require(fx_filter::valid_hidden(0, 1, lo, hi) && fx_filter::valid_hidden(63, 0, lo, hi),
            "a good SetFxHidden refused");
    require(!fx_filter::valid_hidden(64, 1, lo, hi) && !fx_filter::valid_hidden(-1, 1, lo, hi) &&
                !fx_filter::valid_hidden(1.5, 1, lo, hi) &&
                !fx_filter::valid_hidden(0, 2, lo, hi) &&
                !fx_filter::valid_hidden(0, 1, 0, 0) &&
                !fx_filter::valid_hidden(0, 1, 4294967296.0, hi) &&
                !fx_filter::valid_hidden(0, 1, lo + .5, hi) &&
                !fx_filter::valid_hidden(0, 1, std::numeric_limits<double>::quiet_NaN(), hi),
            "a bad SetFxHidden accepted");
    require(fx_filter::valid_solo(1, lo, hi) && fx_filter::valid_solo(0, 0, 0),
            "a good SetFxSolo refused");
    require(!fx_filter::valid_solo(1, 0, 0) && !fx_filter::valid_solo(0, lo, hi) &&
                !fx_filter::valid_solo(2, lo, hi),
            "a bad SetFxSolo accepted");
    require(fx_filter::valid_hide_all(0) && fx_filter::valid_hide_all(1) &&
                !fx_filter::valid_hide_all(2) && !fx_filter::valid_hide_all(-1),
            "SetFxHideAll validation wrong");
}
}  // namespace

int main() {
    try {
        test_layout();
        test_decode();
        test_suppressed_and_cues();
        test_payloads();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "fx_filter_tests: %s\n", error.what());
        return 1;
    }
    std::puts("fx_filter_tests: ok");
    return 0;
}
