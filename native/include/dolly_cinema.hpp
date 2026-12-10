#pragma once
// Cinematography pack: camera Look-At, rack-focus DOF, procedural camera
// shake and viewport guide flags. Pure and deterministic; dolly/cinema.py is
// the bit-for-bit (< 1e-6) twin and both test suites pin the same reference
// values, so an authored AE / USD camera export matches native playback.
//
// Per rendered frame at shot time `phase`: the path (and attach) is
// evaluated, Look-At turns pitch / yaw toward the target (roll is kept), the
// shake adds a camera-local offset and angle deltas, and rack focus drives
// the Citadel focus distance from the camera -> target distance.
#include <array>
#include <cstddef>
#include <cstdint>

namespace dolly::cinema {

// Anchor and shake preset ids are wire-stable: append only.
enum class Anchor : std::uint32_t { Origin = 0, Pelvis, Chest, Head, Count };
enum class Shake : std::uint32_t { Off = 0, Handheld, Breath, Walk, Impact, Count };
constexpr std::uint32_t kAnchorCount = std::uint32_t(Anchor::Count);
constexpr std::uint32_t kShakeCount = std::uint32_t(Shake::Count);

// Default character anchor heights above the origin (scaled by the object's
// scale); props and lights use 0.
double anchor_offset_z(Anchor anchor) noexcept;

constexpr double kWeightMax = 1.0;
constexpr double kOffsetLimit = 1000.0;
constexpr double kFocusOffsetLimit = 500.0;
constexpr double kSmoothingMax = 2.0;
constexpr double kIntensityMax = 3.0;
constexpr double kSpeedMin = 0.25, kSpeedMax = 4.0;
constexpr std::uint32_t kSeedMin = 1, kSeedMax = 9999;
constexpr double kFocusMin = 1.0, kFocusMax = 10000.0;
constexpr std::size_t kMaxShakeKeys = 16;
constexpr double kShakeKeyTimeMax = 3600.0;
// Encoded as `value` on EditorAction::SetCameraShake (ID 191), disjoint from
// presets 0..4 so kEditorActionLast stays unchanged.
constexpr std::uint32_t kShakeKeyOpAdd = 10;
constexpr std::uint32_t kShakeKeyOpDelete = 11;
constexpr std::uint32_t kShakeKeyOpClear = 12;

struct ShakeKey {
    double time = 0.0;
    double intensity = 1.0;
    double speed = 1.0;
};

// Replay hero Look-At / Focus target UIDs set the top bit and carry the live
// replay hero's entity_index (1..16383), keeping placed Scene object UIDs
// (small positive integers) completely disjoint.
constexpr std::uint32_t kReplayHeroUidBit = 0x80000000u;
constexpr bool is_replay_hero_uid(std::uint32_t uid) noexcept {
    return (uid & kReplayHeroUidBit) != 0u && (uid & ~kReplayHeroUidBit) != 0u;
}
constexpr std::uint32_t replay_hero_uid(std::uint32_t entity_index) noexcept {
    return entity_index ? (kReplayHeroUidBit | (entity_index & ~kReplayHeroUidBit)) : 0u;
}
constexpr std::uint32_t replay_hero_entity_index(std::uint32_t uid) noexcept {
    return is_replay_hero_uid(uid) ? (uid & ~kReplayHeroUidBit) : 0u;
}

struct Settings {
    std::uint32_t look_at_uid = 0;
    Anchor look_at_anchor = Anchor::Head;
    double look_at_weight = 1.0;
    std::array<double, 3> look_at_offset{};
    std::uint32_t focus_uid = 0;
    Anchor focus_anchor = Anchor::Head;
    double focus_offset = 0.0;
    double focus_smoothing = 0.0;
    Shake shake = Shake::Off;
    double shake_intensity = 1.0;
    double shake_speed = 1.0;
    std::uint32_t shake_seed = 1;
    std::uint32_t shake_key_count = 0;
    std::array<ShakeKey, kMaxShakeKeys> shake_keys{};
    bool look_at_enabled() const noexcept { return look_at_uid != 0 && look_at_weight > 0.0; }
    bool focus_enabled() const noexcept { return focus_uid != 0; }
    bool shake_enabled() const noexcept {
        if (shake == Shake::Off)
            return false;
        if (shake_key_count == 0)
            return shake_intensity > 0.0;
        for (std::uint32_t i = 0; i < shake_key_count && i < kMaxShakeKeys; ++i)
            if (shake_keys[i].intensity > 0.0)
                return true;
        return false;
    }
    bool valid() const noexcept;
};

// -- Wire: EditorCinemaConfig (editor mapping) and the DLYSHOT4 shot block ---
// Unused mapping tail after the Scene Builder keys block (ends 2 MiB + 60104).
constexpr std::size_t kEditorCinemaOffset = 2 * 1024 * 1024 + 60128;
constexpr std::uint32_t kWireAbi = 1;
#pragma pack(push, 1)
struct Wire {
    char magic[8]; // "DLYCINE1"
    std::uint32_t sequence, abi, flags, look_at_uid, look_at_anchor;
    float look_at_weight, look_at_offset[3];
    std::uint32_t focus_uid, focus_anchor;
    float focus_offset, focus_smoothing;
    std::uint32_t shake_preset;
    float shake_intensity, shake_speed;
    std::uint32_t shake_seed;
};
#pragma pack(pop)
static_assert(sizeof(Wire) == 76, "Python cinema wire layout must match");
static_assert(offsetof(Wire, sequence) == 8, "Seqlocked block layout");
static_assert(kEditorCinemaOffset + sizeof(Wire) <= 2 * 1024 * 1024 + 61440,
              "Cinema config fits the existing mapping");
// Validates magic, ABI, flags and every range; `out` is untouched on failure.
bool decode(const Wire& wire, Settings& out) noexcept;
bool decode(const void* data, std::size_t size, Settings& out) noexcept;
Wire encode(const Settings& settings, std::uint32_t sequence = 0) noexcept;

// Optional keyframeable camera-shake block right after DLYCINE1 (ends 60204)
// and before DLYATMO1 (starts 60416): 16-byte header + 16 x 12-byte keys = 208 B.
constexpr std::size_t kEditorShakeKeysOffset = 2 * 1024 * 1024 + 60204;
constexpr std::uint16_t kShakeKeysAbi = 1;
#pragma pack(push, 1)
struct ShakeKeyWire {
    float time;
    float intensity;
    float speed;
};
struct ShakeKeysWire {
    char magic[8]; // "DLYSHK1\0"
    std::uint32_t sequence;
    std::uint16_t abi;
    std::uint16_t count;
    ShakeKeyWire keys[kMaxShakeKeys];
};
#pragma pack(pop)
static_assert(sizeof(ShakeKeyWire) == 12, "ShakeKeyWire size");
static_assert(sizeof(ShakeKeysWire) == 208, "Python shake keys wire layout must match");
static_assert(offsetof(ShakeKeysWire, sequence) == 8, "Seqlocked shake keys layout");
static_assert(kEditorShakeKeysOffset >= kEditorCinemaOffset + sizeof(Wire),
              "Shake keys follow cinema wire");
static_assert(kEditorShakeKeysOffset + sizeof(ShakeKeysWire) <= 2 * 1024 * 1024 + 60416,
              "Shake keys fit before atmosphere block");
bool decode_shake_keys(const ShakeKeysWire& wire, Settings& out) noexcept;
bool decode_shake_keys(const void* data, std::size_t size, Settings& out) noexcept;
ShakeKeysWire encode_shake_keys(const Settings& settings, std::uint32_t sequence = 0) noexcept;

// -- Deterministic shake -----------------------------------------------------
std::uint32_t splitmix32(std::uint32_t value) noexcept;
std::uint32_t channel_salt(std::uint32_t channel, std::uint32_t octave) noexcept;
double value_noise(double x, std::uint32_t salt, std::uint32_t seed_hash) noexcept;
double fbm(double t, std::uint32_t channel, std::uint32_t seed, double base) noexcept;
// (local right, local forward, local up, dpitch, dyaw, droll) at shot time t.
using ShakeSample = std::array<double, 6>;
// Smoothstep-interpolated (intensity, speed) at shot time t (falls back to
// constant settings.shake_intensity / shake_speed when no keys are authored).
void sample_shake_params(const Settings& settings, double t, double& out_intensity,
                         double& out_speed) noexcept;
ShakeSample evaluate_shake(Shake preset, double intensity, double speed, std::uint32_t seed,
                           double t) noexcept;
ShakeSample evaluate_shake_at(const Settings& settings, double t) noexcept;
// Source forward / right / up of (pitch, yaw, roll) in degrees.
void angle_vectors(double pitch, double yaw, double roll, double forward[3], double right[3],
                   double up[3]) noexcept;
// Adds a shake sample in the camera's local basis (position xyz, angles pyr).
void apply_shake(double position[3], double angles[3], const ShakeSample& offsets) noexcept;

// -- Look-At -----------------------------------------------------------------
double wrap180(double value) noexcept;
// Turns pitch / yaw toward `target` by `weight` (0..1), keeping roll.
void apply_look_at(const double position[3], double angles[3], const double target[3],
                   double weight) noexcept;

// -- Rack focus --------------------------------------------------------------
double rack_focus_distance(const double camera[3], const double target[3],
                           double offset) noexcept;
struct RackFocusFilter {
    double state = 0.0;
    bool primed = false;
    void reset() noexcept {
        state = 0.0;
        primed = false;
    }
    double sample(double raw, double dt, double smoothing) noexcept;
};

// -- Viewport guides (EditorFramingGridConfig::flags) -------------------------
constexpr std::uint32_t kGuideThirds = 0x1, kGuideCross = 0x2, kGuideSafe = 0x4;
constexpr std::uint32_t kGuideBits = kGuideThirds | kGuideCross | kGuideSafe;
constexpr std::uint32_t kFramingExtended = 0x8000;
constexpr std::uint32_t kAspectShift = 4, kAspectMask = 7;
constexpr std::uint32_t kOpacityShift = 8, kOpacityMask = 0x7f;
constexpr std::uint32_t kSocialShift = 16, kSocialMask = 3;
constexpr std::uint32_t kSocialPresetCount = 4; // 0 off, 1 TikTok, 2 Reels, 3 Shorts
// Every 3-bit slot is a preset: 0 off, 1 2.39, 2 2.00, 3 1.85, 4 16:9,
// 5 9:16, 6 4:3, 7 1:1 square.
constexpr std::uint32_t kAspectPresetCount = 8;
constexpr std::uint32_t kAspectVertical = 5; // 9:16, hosts the social safe zones
static_assert(kAspectPresetCount == kAspectMask + 1, "Aspect presets fill the 3-bit field");
constexpr std::uint32_t kOpacityDefault = 75;
struct FramingGuide {
    std::uint32_t guides = 0; // kGuide* bits
    std::uint32_t aspect = 0; // 0 off, 1 2.39, 2 2.00, 3 1.85, 4 16:9, 5 9:16, 6 4:3, 7 1:1
    std::uint32_t opacity = kOpacityDefault;
    std::uint32_t social_safe = 0; // 0 off, 1 TikTok, 2 Reels, 3 Shorts (9:16 matte)
    bool active() const noexcept { return (guides & kGuideBits) != 0 || aspect != 0; }
};
// Legacy flags 1 (no extended bit) show thirds + centre cross, no matte.
bool valid_framing_flags(std::uint32_t flags) noexcept;
FramingGuide decode_framing_flags(std::uint32_t flags) noexcept;
std::uint32_t encode_framing_flags(const FramingGuide& guide) noexcept;
double aspect_ratio(std::uint32_t preset) noexcept;
// Centred active frame inside width x height for an aspect preset.
struct Rect {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};
Rect matte_rect(float width, float height, std::uint32_t preset) noexcept;

} // namespace dolly::cinema
