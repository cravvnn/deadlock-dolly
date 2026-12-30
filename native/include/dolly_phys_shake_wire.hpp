#pragma once
// Unified Physical Camera Shake & Timeline Knocks wire block (DLYPSHK1).
// Lives in the unused tail of the Anim waveform page (DLYWAV01 + DLYPFX01 end
// at +4504 of 8192 B), so kMappingBytes stays 2,531,328 B (0-byte SHM growth).
#include "dolly_protocol.hpp"
#include "dolly_proj_follow_wire.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dolly::phys_shake_wire {

// Relocated into the unused tail of the Stage constraints page (DLYCON01)
// immediately after DLYPRJ02 [2,327,680..2,327,808) so it never collides with
// DLYTME01 or DLYBUS01 in the Anim waveform page.
constexpr std::size_t kOffset = kEditorStageConstraintsOffset + 13568;
constexpr std::uint32_t kAbi = 1;
constexpr char kMagic[8] = {'D', 'L', 'Y', 'P', 'S', 'H', 'K', '1'};
constexpr std::size_t kMaxKnocks = 16;

constexpr std::uint32_t kFlagEnabled = 1u << 0;
constexpr std::uint32_t kFlagMatchFov = 1u << 1;
constexpr std::uint32_t kFlagPhysicalMode = 1u << 2;

constexpr std::uint32_t kApplyPaths = 1u << 0;
constexpr std::uint32_t kApplyFreecam = 1u << 1;
constexpr std::uint32_t kApplySpectating = 1u << 2;
constexpr std::uint32_t kApplyPreview = 1u << 3;
constexpr std::uint32_t kApplyAll = kApplyPaths | kApplyFreecam | kApplySpectating | kApplyPreview;

enum class KnockKind : std::uint32_t { Rattle = 0, Push = 1, Jolt = 2, Count = 3 };

// SetPhysicalShake (EditorAction 280) op codes passed in value:
constexpr std::uint32_t kOpSetParams = 0;      // pose[0..6] = amount, weight, momentum, steps, sway, hands, breathing
constexpr std::uint32_t kOpSetFlags = 1;       // pose[0] = enabled, pose[1] = match_fov, pose[2] = roll, pose[3] = apply_mask, pose[4] = seed
constexpr std::uint32_t kOpApplyRecipe = 2;    // pose[0] = preset (0 Off, 1 Handheld, 2 Breath, 3 Walk, 4 Impact)
constexpr std::uint32_t kOpAddKnock = 3;       // pose[0] = time, pose[1] = kind (0..2), pose[2] = strength (0..3), pose[3] = duration (0.05..5), pose[4] = seed
constexpr std::uint32_t kOpDeleteKnock = 4;    // pose[0] = knock index
constexpr std::uint32_t kOpClearKnocks = 5;

#pragma pack(push, 1)
struct KnockWire {
    float time;
    float strength;
    float duration;
    std::uint32_t kind;
    std::uint32_t seed;
};

struct Wire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t apply_mask;
    float amount;
    float sway;
    float hands;
    float breathing;
    float steps;
    float roll;
    float weight_kg;
    float momentum;
    std::uint32_t seed;
    std::uint32_t knock_count;
    std::uint32_t reserved[2];
    KnockWire knocks[kMaxKnocks];
    std::uint8_t pad[120];
};
#pragma pack(pop)

static_assert(sizeof(KnockWire) == 20, "KnockWire layout must match Python");
static_assert(sizeof(Wire) == 512, "DLYPSHK1 layout must match Python");
static_assert(offsetof(Wire, sequence) == 8, "Seqlocked DLYPSHK1 layout");
static_assert(kOffset == 2327808, "DLYPSHK1 offset");
static_assert(kOffset >= proj_follow_wire::kOffset + sizeof(proj_follow_wire::Wire),
              "DLYPSHK1 must not overlap DLYPRJ02");
static_assert(kOffset + sizeof(Wire) <=
                  kEditorStageConstraintsOffset + kEditorStageConstraintsPageBytes,
              "DLYPSHK1 fits in DLYCON01 page tail");

struct Knock {
    double time = 0.0;
    double strength = 1.0;
    double duration = 0.45;
    KnockKind kind = KnockKind::Rattle;
    std::uint32_t seed = 1;
};

struct Config {
    std::uint32_t sequence = 0;
    bool enabled = false;
    bool match_fov = true;
    bool physical_mode = false;
    std::uint32_t apply_mask = kApplyAll;
    double amount = 0.0;
    double sway = 0.6;
    double hands = 0.5;
    double breathing = 0.35;
    double steps = 0.0;
    double roll = 0.35;
    double weight_kg = 2.5;
    double momentum = 0.25;
    std::uint32_t seed = 1;
    std::uint32_t knock_count = 0;
    std::array<Knock, kMaxKnocks> knocks{};

    bool active() const noexcept {
        return enabled && (amount > 1e-6 || momentum > 1e-6 || steps > 1e-6 || knock_count > 0);
    }
};

inline bool finite_in(float v, float lo, float hi) noexcept {
    return std::isfinite(v) && v >= lo && v <= hi;
}

inline bool decode(const Wire& w, Config& out) noexcept {
    if (std::memcmp(w.magic, kMagic, sizeof(kMagic)) != 0 || w.abi != kAbi || (w.sequence & 1u) ||
        w.knock_count > kMaxKnocks)
        return false;
    if (!finite_in(w.amount, 0.0f, 3.0f) || !finite_in(w.sway, 0.0f, 3.0f) ||
        !finite_in(w.hands, 0.0f, 3.0f) || !finite_in(w.breathing, 0.0f, 3.0f) ||
        !finite_in(w.steps, 0.0f, 3.0f) || !finite_in(w.roll, 0.0f, 3.0f) ||
        !finite_in(w.weight_kg, 0.2f, 25.0f) || !finite_in(w.momentum, 0.0f, 2.0f))
        return false;
    Config c{};
    c.sequence = w.sequence;
    c.enabled = (w.flags & kFlagEnabled) != 0;
    c.match_fov = (w.flags & kFlagMatchFov) != 0;
    c.physical_mode = (w.flags & kFlagPhysicalMode) != 0;
    c.apply_mask = w.apply_mask & kApplyAll;
    c.amount = double(w.amount);
    c.sway = double(w.sway);
    c.hands = double(w.hands);
    c.breathing = double(w.breathing);
    c.steps = double(w.steps);
    c.roll = double(w.roll);
    c.weight_kg = double(w.weight_kg);
    c.momentum = double(w.momentum);
    c.seed = std::clamp(w.seed, 1u, 9999u);
    c.knock_count = w.knock_count;
    for (std::uint32_t i = 0; i < w.knock_count; ++i) {
        const auto& k = w.knocks[i];
        if (!finite_in(k.time, 0.0f, 36000.0f) || !finite_in(k.strength, 0.0f, 3.0f) ||
            !finite_in(k.duration, 0.05f, 10.0f) || k.kind >= std::uint32_t(KnockKind::Count))
            return false;
        c.knocks[i] = Knock{double(k.time), double(k.strength), double(k.duration),
                            KnockKind(k.kind), std::clamp(k.seed, 1u, 9999u)};
    }
    out = c;
    return true;
}

inline Wire encode(const Config& c, std::uint32_t sequence = 0) noexcept {
    Wire w{};
    std::memcpy(w.magic, kMagic, sizeof(kMagic));
    w.sequence = sequence & ~1u;
    w.abi = kAbi;
    w.flags = (c.enabled ? kFlagEnabled : 0u) | (c.match_fov ? kFlagMatchFov : 0u) |
              (c.physical_mode ? kFlagPhysicalMode : 0u);
    w.apply_mask = c.apply_mask & kApplyAll;
    w.amount = float(std::clamp(c.amount, 0.0, 3.0));
    w.sway = float(std::clamp(c.sway, 0.0, 3.0));
    w.hands = float(std::clamp(c.hands, 0.0, 3.0));
    w.breathing = float(std::clamp(c.breathing, 0.0, 3.0));
    w.steps = float(std::clamp(c.steps, 0.0, 3.0));
    w.roll = float(std::clamp(c.roll, 0.0, 3.0));
    w.weight_kg = float(std::clamp(c.weight_kg, 0.2, 25.0));
    w.momentum = float(std::clamp(c.momentum, 0.0, 2.0));
    w.seed = std::clamp(c.seed, 1u, 9999u);
    w.knock_count = std::min<std::uint32_t>(c.knock_count, std::uint32_t(kMaxKnocks));
    for (std::uint32_t i = 0; i < w.knock_count; ++i) {
        const auto& k = c.knocks[i];
        w.knocks[i].time = float(std::clamp(k.time, 0.0, 36000.0));
        w.knocks[i].strength = float(std::clamp(k.strength, 0.0, 3.0));
        w.knocks[i].duration = float(std::clamp(k.duration, 0.05, 10.0));
        w.knocks[i].kind = std::min<std::uint32_t>(std::uint32_t(k.kind),
                                                   std::uint32_t(KnockKind::Count) - 1u);
        w.knocks[i].seed = std::clamp(k.seed, 1u, 9999u);
    }
    return w;
}

} // namespace dolly::phys_shake_wire
