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
    bool look_at_enabled() const noexcept { return look_at_uid != 0 && look_at_weight > 0.0; }
    bool focus_enabled() const noexcept { return focus_uid != 0; }
    bool shake_enabled() const noexcept { return shake != Shake::Off && shake_intensity > 0.0; }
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

// -- Deterministic shake -----------------------------------------------------
std::uint32_t splitmix32(std::uint32_t value) noexcept;
std::uint32_t channel_salt(std::uint32_t channel, std::uint32_t octave) noexcept;
double value_noise(double x, std::uint32_t salt, std::uint32_t seed_hash) noexcept;
double fbm(double t, std::uint32_t channel, std::uint32_t seed, double base) noexcept;
// (local right, local forward, local up, dpitch, dyaw, droll) at shot time t.
using ShakeSample = std::array<double, 6>;
ShakeSample evaluate_shake(Shake preset, double intensity, double speed, std::uint32_t seed,
                           double t) noexcept;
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
constexpr std::uint32_t kAspectPresetCount = 6;
constexpr std::uint32_t kOpacityDefault = 75;
struct FramingGuide {
    std::uint32_t guides = 0; // kGuide* bits
    std::uint32_t aspect = 0; // 0 off, 1 2.39, 2 2.00, 3 1.85, 4 16:9, 5 9:16
    std::uint32_t opacity = kOpacityDefault;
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
