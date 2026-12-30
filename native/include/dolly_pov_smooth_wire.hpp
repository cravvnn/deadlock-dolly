#pragma once
// Zero-Phase Lookahead POV Smoothing wire config (DLYPOVS1) and optional
// pre-smoothed curve sidecar contract (DLYPVS01).
// Lives in the unused tail of the Anim waveform page immediately after DLYPSHK1
// (0-byte SHM growth; kMappingBytes stays 2,531,328 B).
#include "dolly_protocol.hpp"
#include "dolly_phys_shake_wire.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dolly::pov_smooth_wire {

// Placed immediately after DLYPSHK1 [2,327,808..2,328,320) in the unused tail
// of the Stage constraints page (DLYCON01).
constexpr std::size_t kOffset = kEditorStageConstraintsOffset + 14080;
constexpr std::uint32_t kAbi = 1;
constexpr char kMagic[8] = {'D', 'L', 'Y', 'P', 'O', 'V', 'S', '1'};
constexpr char kSidecarMagic[8] = {'D', 'L', 'Y', 'P', 'V', 'S', '0', '1'};
constexpr std::uint32_t kSidecarAbi = 1;
constexpr std::uint32_t kMaxSidecarSamples = 131072u; // ~36 min @ 60 Hz (~2 MiB)

constexpr std::uint32_t kFlagEnabled = 1u << 0;
constexpr std::uint32_t kFlagLookaheadReady = 1u << 1;
constexpr std::uint32_t kFlagUseSidecar = 1u << 2;
constexpr std::uint32_t kFlagShotLock = 1u << 3;

// SetPovSmoothing (EditorAction 279) op codes passed in value:
constexpr std::uint32_t kOpSetCore = 0;      // pose[0..5] = enabled, amount, lookahead_ms, shot_lock, shot_strength, limit_deg
constexpr std::uint32_t kOpSetFine = 1;      // pose[0..4] = small_jitter, flick_guard, steps, landing, lean
constexpr std::uint32_t kOpReset = 2;

#pragma pack(push, 1)
struct Wire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t target_slot;
    float amount;
    float lookahead_ms;
    float small_jitter;
    float flick_guard;
    float shot_strength;
    float steps;
    float landing;
    float lean;
    float limit_deg;
    float tick_rate;
    std::uint32_t sample_count;
    std::uint32_t first_tick;
    std::uint32_t last_tick;
    std::uint32_t curve_generation;
    char sidecar_token[32];
    std::uint32_t reserved[4];
};

struct SidecarHeader {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t target_slot;
    std::uint32_t sample_count;
    std::uint32_t first_tick;
    float tick_rate;
};

struct SidecarSample {
    std::int32_t tick;
    float pitch;
    float yaw;
    float roll;
};
#pragma pack(pop)

static_assert(sizeof(Wire) == 128, "DLYPOVS1 layout must match Python");
static_assert(offsetof(Wire, sequence) == 8, "Seqlocked DLYPOVS1 layout");
static_assert(sizeof(SidecarHeader) == 32, "DLYPVS01 header size");
static_assert(sizeof(SidecarSample) == 16, "DLYPVS01 sample size");
static_assert(kOffset == 2328320, "DLYPOVS1 offset");
static_assert(kOffset >= phys_shake_wire::kOffset + sizeof(phys_shake_wire::Wire),
              "DLYPOVS1 must not overlap DLYPSHK1");
static_assert(kOffset + sizeof(Wire) <=
                  kEditorStageConstraintsOffset + kEditorStageConstraintsPageBytes,
              "DLYPOVS1 fits in DLYCON01 page tail");

struct Config {
    std::uint32_t sequence = 0;
    bool enabled = false;
    bool lookahead_ready = false;
    bool use_sidecar = false;
    bool shot_lock = true;
    std::uint32_t target_slot = 0;
    float amount = 0.0f;
    float lookahead_ms = 120.0f;
    float small_jitter = 0.5f;
    float flick_guard = 0.5f;
    float shot_strength = 0.8f;
    float steps = 0.25f;
    float landing = 0.25f;
    float lean = 0.0f;
    float limit_deg = 25.0f;
    float tick_rate = 60.0f;
    std::uint32_t sample_count = 0;
    std::uint32_t first_tick = 0;
    std::uint32_t last_tick = 0;
    std::uint32_t curve_generation = 0;
    char sidecar_token[32]{};

    bool active() const noexcept { return enabled && amount > 1e-4f; }
};

inline bool finite_in(float v, float lo, float hi) noexcept {
    return std::isfinite(v) && v >= lo && v <= hi;
}

inline bool decode(const Wire& w, Config& out) noexcept {
    if (std::memcmp(w.magic, kMagic, sizeof(kMagic)) != 0 || w.abi != kAbi || (w.sequence & 1u) ||
        !std::memchr(w.sidecar_token, 0, sizeof(w.sidecar_token)))
        return false;
    if (!finite_in(w.amount, 0.0f, 1.0f) || !finite_in(w.lookahead_ms, 0.0f, 600.0f) ||
        !finite_in(w.small_jitter, 0.0f, 1.0f) || !finite_in(w.flick_guard, 0.0f, 1.0f) ||
        !finite_in(w.shot_strength, 0.0f, 1.0f) || !finite_in(w.steps, 0.0f, 1.0f) ||
        !finite_in(w.landing, 0.0f, 1.0f) || !finite_in(w.lean, 0.0f, 1.0f) ||
        !finite_in(w.limit_deg, 0.0f, 180.0f) || !finite_in(w.tick_rate, 1.0f, 512.0f))
        return false;
    Config c{};
    c.sequence = w.sequence;
    c.enabled = (w.flags & kFlagEnabled) != 0;
    c.lookahead_ready = (w.flags & kFlagLookaheadReady) != 0;
    c.use_sidecar = (w.flags & kFlagUseSidecar) != 0;
    c.shot_lock = (w.flags & kFlagShotLock) != 0;
    c.target_slot = w.target_slot;
    c.amount = w.amount;
    c.lookahead_ms = w.lookahead_ms;
    c.small_jitter = w.small_jitter;
    c.flick_guard = w.flick_guard;
    c.shot_strength = w.shot_strength;
    c.steps = w.steps;
    c.landing = w.landing;
    c.lean = w.lean;
    c.limit_deg = w.limit_deg;
    c.tick_rate = w.tick_rate;
    c.sample_count = std::min(w.sample_count, kMaxSidecarSamples);
    c.first_tick = w.first_tick;
    c.last_tick = w.last_tick;
    c.curve_generation = w.curve_generation;
    std::memcpy(c.sidecar_token, w.sidecar_token, sizeof(c.sidecar_token));
    out = c;
    return true;
}

inline Wire encode(const Config& c, std::uint32_t sequence = 0) noexcept {
    Wire w{};
    std::memcpy(w.magic, kMagic, sizeof(kMagic));
    w.sequence = sequence & ~1u;
    w.abi = kAbi;
    w.flags = (c.enabled ? kFlagEnabled : 0u) | (c.lookahead_ready ? kFlagLookaheadReady : 0u) |
              (c.use_sidecar ? kFlagUseSidecar : 0u) | (c.shot_lock ? kFlagShotLock : 0u);
    w.target_slot = c.target_slot;
    w.amount = std::clamp(c.amount, 0.0f, 1.0f);
    w.lookahead_ms = std::clamp(c.lookahead_ms, 0.0f, 600.0f);
    w.small_jitter = std::clamp(c.small_jitter, 0.0f, 1.0f);
    w.flick_guard = std::clamp(c.flick_guard, 0.0f, 1.0f);
    w.shot_strength = std::clamp(c.shot_strength, 0.0f, 1.0f);
    w.steps = std::clamp(c.steps, 0.0f, 1.0f);
    w.landing = std::clamp(c.landing, 0.0f, 1.0f);
    w.lean = std::clamp(c.lean, 0.0f, 1.0f);
    w.limit_deg = std::clamp(c.limit_deg, 0.0f, 180.0f);
    w.tick_rate = std::clamp(c.tick_rate, 1.0f, 512.0f);
    w.sample_count = std::min(c.sample_count, kMaxSidecarSamples);
    w.first_tick = c.first_tick;
    w.last_tick = c.last_tick;
    w.curve_generation = c.curve_generation;
    std::memcpy(w.sidecar_token, c.sidecar_token, sizeof(w.sidecar_token));
    w.sidecar_token[sizeof(w.sidecar_token) - 1] = '\0';
    return w;
}

} // namespace dolly::pov_smooth_wire
