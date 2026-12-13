#pragma once
// Wave 2 zero-ABI-shift additive shared-memory wire blocks.
//
// All four blocks live strictly in the unused tail of the 16 KiB FX filter page
// (2,281,472..2,297,856) after DLYDWS01 (ends 2,296,144) and before DLYFX002
// (starts 2,297,856), so kMappingBytes (2,330,624) and every existing page
// offset stay completely unchanged:
//
//   DLYPFX02  2,296,192 .. 2,296,256  ( 64 B)  L3-16 God Rays + L3-04 Peaking/Zebras
//   DLYCAM02  2,296,256 .. 2,296,512  (256 B)  XG-L3-04 Collision/Clip + XG-L1-01 Time Domain + XG-L3-01 Modifiers
//   DLYSHC01  2,296,512 .. 2,297,280  (768 B)  XG-L3-03 ReShade Shader Uniform Curves
//   DLYCUT02  2,297,280 .. 2,297,744  (464 B)  L1-08 Attach-Camera Metadata per ShotCamera
//
// dolly/wave2_wire.py mirrors every offset, magic, struct size, and clamp.
// Do not wrap this header in a namespace named `dolly`.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "dolly_protocol.hpp"

namespace wave2 {

// ---- Offsets inside FX filter page tail (zero mapping growth) ---------------
inline constexpr std::size_t kPostFxExtOffset = dolly::kEditorFxFilterOffset + 14720;
inline constexpr std::size_t kCameraExtOffset = dolly::kEditorFxFilterOffset + 14784;
inline constexpr std::size_t kShaderCurvesOffset = dolly::kEditorFxFilterOffset + 15040;
inline constexpr std::size_t kCutAttachOffset = dolly::kEditorFxFilterOffset + 15808;

static_assert(kPostFxExtOffset == 2296192, "DLYPFX02 offset");
static_assert(kCameraExtOffset == 2296256, "DLYCAM02 offset");
static_assert(kShaderCurvesOffset == 2296512, "DLYSHC01 offset");
static_assert(kCutAttachOffset == 2297280, "DLYCUT02 offset");
static_assert(kPostFxExtOffset >= dolly::kEditorDemoWorkspaceOffset + dolly::kEditorDemoWorkspaceBytes,
              "DLYPFX02 follows DLYDWS01");

// ============================================================================
// 1. DLYPFX02: L3-16 Crepuscular God Rays + L3-04 Focus Peaking & Zebras (64 B)
// ============================================================================
inline constexpr char kPostFxExtMagic[8] = {'D', 'L', 'Y', 'P', 'F', 'X', '0', '2'};
inline constexpr std::uint32_t kPostFxExtAbi = 1;
inline constexpr std::uint32_t kPfx2GodRays = 1u << 0;
inline constexpr std::uint32_t kPfx2GodRaysAutoSun = 1u << 1;
inline constexpr std::uint32_t kPfx2FocusPeaking = 1u << 2; // non-recorded viewfinder only
inline constexpr std::uint32_t kPfx2Zebras = 1u << 3;       // non-recorded viewfinder only
inline constexpr std::uint32_t kPfx2FlagMask = 0xFu;

#pragma pack(push, 1)
struct PostFxExtWire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t peaking_color; // 0 Cyan, 1 Red, 2 Green, 3 Amber
    float god_rays_intensity;    // 0..2
    float god_rays_decay;        // 0.70..0.99
    float god_rays_sun_x;        // 0..1
    float god_rays_sun_y;        // 0..1
    float god_rays_tint;         // 0..1 (warm gold -> cool dawn)
    float focus_distance;        // 10..5000 units
    float focus_band;            // 0.02..0.50 relative band
    float peaking_strength;      // 0.2..1.0
    float zebra_threshold;       // 0.70..1.00
    float reserved;
};
#pragma pack(pop)
static_assert(sizeof(PostFxExtWire) == 64, "DLYPFX02 wire size must be 64 bytes");
static_assert(offsetof(PostFxExtWire, sequence) == 8, "Seqlock sequence at +8");
static_assert(kPostFxExtOffset + sizeof(PostFxExtWire) <= kCameraExtOffset, "DLYPFX02 precedes DLYCAM02");

struct PostFxExt {
    std::uint32_t flags = kPfx2GodRaysAutoSun;
    std::uint32_t peaking_color = 0;
    float god_rays_intensity = 0.55f;
    float god_rays_decay = 0.94f;
    float god_rays_sun_x = 0.72f;
    float god_rays_sun_y = 0.22f;
    float god_rays_tint = 0.35f;
    float focus_distance = 320.0f;
    float focus_band = 0.12f;
    float peaking_strength = 0.85f;
    float zebra_threshold = 0.92f;

    bool god_rays() const noexcept { return (flags & kPfx2GodRays) != 0 && god_rays_intensity > 0.001f; }
    bool auto_sun() const noexcept { return (flags & kPfx2GodRaysAutoSun) != 0; }
    bool peaking() const noexcept { return (flags & kPfx2FocusPeaking) != 0; }
    bool zebras() const noexcept { return (flags & kPfx2Zebras) != 0; }
    bool viewfinder_active() const noexcept { return peaking() || zebras(); }
};

inline bool decode_post_fx_ext(const PostFxExtWire& w, PostFxExt& out) noexcept {
    if (std::memcmp(w.magic, kPostFxExtMagic, 8) != 0 || w.abi != kPostFxExtAbi ||
        (w.sequence & 1u) != 0 || (w.flags & ~kPfx2FlagMask) != 0)
        return false;
    auto fin = [](float v) noexcept { return std::isfinite(v); };
    if (!fin(w.god_rays_intensity) || !fin(w.god_rays_decay) || !fin(w.god_rays_sun_x) ||
        !fin(w.god_rays_sun_y) || !fin(w.god_rays_tint) || !fin(w.focus_distance) ||
        !fin(w.focus_band) || !fin(w.peaking_strength) || !fin(w.zebra_threshold))
        return false;
    out.flags = w.flags & kPfx2FlagMask;
    out.peaking_color = std::min<std::uint32_t>(w.peaking_color, 3u);
    out.god_rays_intensity = std::clamp(w.god_rays_intensity, 0.0f, 2.0f);
    out.god_rays_decay = std::clamp(w.god_rays_decay, 0.70f, 0.99f);
    out.god_rays_sun_x = std::clamp(w.god_rays_sun_x, 0.0f, 1.0f);
    out.god_rays_sun_y = std::clamp(w.god_rays_sun_y, 0.0f, 1.0f);
    out.god_rays_tint = std::clamp(w.god_rays_tint, 0.0f, 1.0f);
    out.focus_distance = std::clamp(w.focus_distance, 10.0f, 5000.0f);
    out.focus_band = std::clamp(w.focus_band, 0.02f, 0.50f);
    out.peaking_strength = std::clamp(w.peaking_strength, 0.20f, 1.0f);
    out.zebra_threshold = std::clamp(w.zebra_threshold, 0.70f, 1.0f);
    return true;
}

inline PostFxExtWire encode_post_fx_ext(const PostFxExt& s, std::uint32_t seq = 0) noexcept {
    PostFxExtWire w{};
    std::memcpy(w.magic, kPostFxExtMagic, 8);
    w.sequence = seq & ~1u;
    w.abi = kPostFxExtAbi;
    w.flags = s.flags & kPfx2FlagMask;
    w.peaking_color = std::min<std::uint32_t>(s.peaking_color, 3u);
    w.god_rays_intensity = std::clamp(s.god_rays_intensity, 0.0f, 2.0f);
    w.god_rays_decay = std::clamp(s.god_rays_decay, 0.70f, 0.99f);
    w.god_rays_sun_x = std::clamp(s.god_rays_sun_x, 0.0f, 1.0f);
    w.god_rays_sun_y = std::clamp(s.god_rays_sun_y, 0.0f, 1.0f);
    w.god_rays_tint = std::clamp(s.god_rays_tint, 0.0f, 1.0f);
    w.focus_distance = std::clamp(s.focus_distance, 10.0f, 5000.0f);
    w.focus_band = std::clamp(s.focus_band, 0.02f, 0.50f);
    w.peaking_strength = std::clamp(s.peaking_strength, 0.20f, 1.0f);
    w.zebra_threshold = std::clamp(s.zebra_threshold, 0.70f, 1.0f);
    return w;
}

// ============================================================================
// 2. DLYCAM02: XG-L3-04 Collision & Clip + XG-L1-01 Time Domain + XG-L3-01 Modifiers (256 B)
// ============================================================================
inline constexpr char kCameraExtMagic[8] = {'D', 'L', 'Y', 'C', 'A', 'M', '0', '2'};
inline constexpr std::uint32_t kCameraExtAbi = 1;
inline constexpr std::uint32_t kCam2CollisionGuard = 1u << 0;
inline constexpr std::uint32_t kCam2ClipOverride = 1u << 1;
inline constexpr std::uint32_t kCam2TimeDomainTicks = 1u << 2; // 0 Output seconds, 1 Game ticks
inline constexpr std::uint32_t kCam2SplineDrag = 1u << 3;
inline constexpr std::uint32_t kCam2FlagMask = 0xFu;

inline constexpr std::size_t kMaxCameraMods = 5;
enum ModifierKind : std::uint32_t {
    kModNone = 0,
    kModSpringDrag = 1,
    kModHandheld = 2,
    kModHorizonLock = 3,
    kModOrbitOffset = 4,
    kModSafeMath = 5,
    kModKindCount = 6,
};

#pragma pack(push, 1)
struct ModifierWire {
    std::uint32_t kind;
    std::uint32_t enabled;
    float weight;
    float p0, p1, p2, p3;
    std::uint32_t seed;
    float reserved[2];
};
struct CameraExtWire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t mod_count;
    float collision_cushion; // 4..96 units
    float floor_clearance;   // 4..64 units
    float near_clip;         // 1..128 units (Source 2 min 1.0)
    float far_clip;          // 512..65536 units
    ModifierWire mods[kMaxCameraMods];
    std::uint32_t pad[4];
};
#pragma pack(pop)
static_assert(sizeof(ModifierWire) == 40, "ModifierWire size");
static_assert(sizeof(CameraExtWire) == 256, "DLYCAM02 wire size must be 256 bytes");
static_assert(offsetof(CameraExtWire, sequence) == 8, "Seqlock sequence at +8");
static_assert(kCameraExtOffset + sizeof(CameraExtWire) <= kShaderCurvesOffset,
              "DLYCAM02 precedes DLYSHC01");

struct CameraModifier {
    ModifierKind kind = kModNone;
    bool enabled = false;
    float weight = 1.0f;
    float p0 = 0.0f, p1 = 0.0f, p2 = 0.0f, p3 = 0.0f;
    std::uint32_t seed = 1;
};

struct CameraExt {
    std::uint32_t flags = kCam2SplineDrag;
    float collision_cushion = 18.0f;
    float floor_clearance = 12.0f;
    float near_clip = 4.0f;
    float far_clip = 24000.0f;
    std::uint32_t mod_count = 0;
    std::array<CameraModifier, kMaxCameraMods> mods{};

    bool collision_guard() const noexcept { return (flags & kCam2CollisionGuard) != 0; }
    bool clip_override() const noexcept { return (flags & kCam2ClipOverride) != 0; }
    bool time_domain_ticks() const noexcept { return (flags & kCam2TimeDomainTicks) != 0; }
    bool spline_drag() const noexcept { return (flags & kCam2SplineDrag) != 0; }
};

inline bool decode_camera_ext(const CameraExtWire& w, CameraExt& out) noexcept {
    if (std::memcmp(w.magic, kCameraExtMagic, 8) != 0 || w.abi != kCameraExtAbi ||
        (w.sequence & 1u) != 0 || (w.flags & ~kCam2FlagMask) != 0 ||
        w.mod_count > kMaxCameraMods)
        return false;
    auto fin = [](float v) noexcept { return std::isfinite(v); };
    if (!fin(w.collision_cushion) || !fin(w.floor_clearance) || !fin(w.near_clip) ||
        !fin(w.far_clip))
        return false;
    out.flags = w.flags & kCam2FlagMask;
    out.collision_cushion = std::clamp(w.collision_cushion, 4.0f, 96.0f);
    out.floor_clearance = std::clamp(w.floor_clearance, 4.0f, 64.0f);
    out.near_clip = std::clamp(w.near_clip, 1.0f, 128.0f);
    out.far_clip = std::clamp(w.far_clip, 512.0f, 65536.0f);
    out.mod_count = w.mod_count;
    for (std::size_t i = 0; i < kMaxCameraMods; ++i) {
        const auto& m = w.mods[i];
        if (i < w.mod_count) {
            if (m.kind >= kModKindCount || !fin(m.weight) || !fin(m.p0) || !fin(m.p1) ||
                !fin(m.p2) || !fin(m.p3))
                return false;
            out.mods[i].kind = ModifierKind(m.kind);
            out.mods[i].enabled = m.enabled != 0;
            out.mods[i].weight = std::clamp(m.weight, 0.0f, 1.0f);
            out.mods[i].p0 = m.p0;
            out.mods[i].p1 = m.p1;
            out.mods[i].p2 = m.p2;
            out.mods[i].p3 = m.p3;
            out.mods[i].seed = m.seed ? m.seed : 1u;
        } else {
            out.mods[i] = CameraModifier{};
        }
    }
    return true;
}

inline CameraExtWire encode_camera_ext(const CameraExt& s, std::uint32_t seq = 0) noexcept {
    CameraExtWire w{};
    std::memcpy(w.magic, kCameraExtMagic, 8);
    w.sequence = seq & ~1u;
    w.abi = kCameraExtAbi;
    w.flags = s.flags & kCam2FlagMask;
    w.mod_count = std::min<std::uint32_t>(s.mod_count, std::uint32_t(kMaxCameraMods));
    w.collision_cushion = std::clamp(s.collision_cushion, 4.0f, 96.0f);
    w.floor_clearance = std::clamp(s.floor_clearance, 4.0f, 64.0f);
    w.near_clip = std::clamp(s.near_clip, 1.0f, 128.0f);
    w.far_clip = std::clamp(s.far_clip, 512.0f, 65536.0f);
    for (std::size_t i = 0; i < w.mod_count; ++i) {
        const auto& m = s.mods[i];
        w.mods[i].kind = std::uint32_t(m.kind);
        w.mods[i].enabled = m.enabled ? 1u : 0u;
        w.mods[i].weight = std::clamp(m.weight, 0.0f, 1.0f);
        w.mods[i].p0 = m.p0;
        w.mods[i].p1 = m.p1;
        w.mods[i].p2 = m.p2;
        w.mods[i].p3 = m.p3;
        w.mods[i].seed = m.seed ? m.seed : 1u;
    }
    return w;
}

// Deterministic camera collision guard (XG-L3-04): lifts camera above floor +
// clearance and pushes camera away from a sampled surface/wall hit when within
// `cushion`.
inline bool apply_camera_collision_guard(double pos[3], double floor_z, bool has_floor,
                                         const double* hit_pos, const double* hit_normal,
                                         double cushion, double floor_clearance) noexcept {
    bool adjusted = false;
    if (has_floor && std::isfinite(floor_z)) {
        const double min_z = floor_z + std::clamp(floor_clearance, 4.0, 64.0);
        if (pos[2] < min_z) {
            pos[2] = min_z;
            adjusted = true;
        }
    }
    if (hit_pos && hit_normal) {
        const double nx = hit_normal[0], ny = hit_normal[1], nz = hit_normal[2];
        const double nlen = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (nlen > 1e-6) {
            const double ux = nx / nlen, uy = ny / nlen, uz = nz / nlen;
            const double dx = pos[0] - hit_pos[0];
            const double dy = pos[1] - hit_pos[1];
            const double dz = pos[2] - hit_pos[2];
            const double dist = dx * ux + dy * uy + dz * uz;
            const double c = std::clamp(cushion, 4.0, 96.0);
            if (dist < c) {
                const double push = c - dist;
                pos[0] += ux * push;
                pos[1] += uy * push;
                pos[2] += uz * push;
                adjusted = true;
            }
        }
    }
    return adjusted;
}

// Capsule obstacle representing a live Replay hero, placed Stage character, or
// placed Stage prop (axis-aligned vertical segment [z0..z1] with horizontal radius).
struct CollisionCapsule {
    double x = 0.0;
    double y = 0.0;
    double z0 = 0.0;
    double z1 = 84.0;
    double radius = 24.0;
};

// Deterministic model/hero collision guard (XG-L3-04): keeps the camera outside
// every capsule's surface plus `cushion` units.
inline bool apply_camera_model_collision_guard(double pos[3], const CollisionCapsule* caps,
                                               std::size_t count, double cushion) noexcept {
    if (!caps || count == 0)
        return false;
    bool adjusted = false;
    const double c = std::clamp(cushion, 4.0, 96.0);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& cap = caps[i];
        const double z0 = (std::min)(cap.z0, cap.z1);
        const double z1 = (std::max)(cap.z0, cap.z1);
        const double cz = std::clamp(pos[2], z0, z1);
        const double dx = pos[0] - cap.x;
        const double dy = pos[1] - cap.y;
        const double dz = pos[2] - cz;
        const double min_r = (std::max)(4.0, cap.radius) + c;
        const double d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < min_r * min_r) {
            const double d = std::sqrt(d2);
            if (d > 1e-4) {
                const double push = min_r - d;
                pos[0] += (dx / d) * push;
                pos[1] += (dy / d) * push;
                pos[2] += (dz / d) * push;
            } else {
                pos[0] += min_r;
            }
            adjusted = true;
        }
    }
    return adjusted;
}

// Deterministic non-destructive camera modifier stack evaluation (XG-L3-01).
// Mirrors dolly/camera_modifiers.py bit-for-bit.
inline void apply_camera_modifiers(const CameraExt& ext, double t, double pos[3],
                                   double angles[3]) noexcept {
    const double kPi = 3.14159265358979323846;
    for (std::uint32_t i = 0; i < ext.mod_count && i < kMaxCameraMods; ++i) {
        const auto& m = ext.mods[i];
        if (!m.enabled || m.weight <= 0.0f)
            continue;
        const double w = std::clamp(double(m.weight), 0.0, 1.0);
        switch (m.kind) {
        case kModSpringDrag: {
            // Smooth damped lag bias on yaw/pitch/up driven by stiffness p0 and damping p1.
            const double freq = std::clamp(double(m.p0 > 0.0f ? m.p0 : 2.0f), 0.25, 12.0);
            const double amp = std::clamp(double(m.p1 != 0.0f ? m.p1 : 4.0f), 0.0, 64.0);
            const double lag = std::sin(t * freq * 0.5) * std::exp(-0.08 * std::fmod((std::max)(0.0, t), 10.0));
            pos[2] += lag * amp * 0.25 * w;
            angles[0] += lag * amp * 0.15 * w;
            break;
        }
        case kModHandheld: {
            const double freq = std::clamp(double(m.p0 > 0.0f ? m.p0 : 1.6f), 0.2, 8.0);
            const double amp = std::clamp(double(m.p1 > 0.0f ? m.p1 : 1.0f), 0.0, 5.0);
            const double ph = double(m.seed) * 1.37;
            const double sx = std::sin(t * freq * 2.0 * kPi + ph) * 0.65 +
                              std::sin(t * freq * 4.7 * kPi + ph * 1.9) * 0.35;
            const double sy = std::cos(t * freq * 1.7 * kPi + ph * 0.7) * 0.65 +
                              std::sin(t * freq * 3.9 * kPi + ph * 2.3) * 0.35;
            const double sr = std::sin(t * freq * 1.1 * kPi + ph * 1.3);
            pos[0] += sx * 2.2 * amp * w;
            pos[1] += sy * 2.2 * amp * w;
            pos[2] += (sx - sy) * 1.4 * amp * w;
            angles[0] += sy * 0.65 * amp * w;
            angles[1] += sx * 0.55 * amp * w;
            angles[2] += sr * 0.85 * amp * w;
            break;
        }
        case kModHorizonLock: {
            // Pulls camera roll toward target horizon angle p0 (default 0 deg).
            const double target_roll = std::clamp(double(m.p0), -45.0, 45.0);
            angles[2] = angles[2] + (target_roll - angles[2]) * w;
            break;
        }
        case kModOrbitOffset: {
            // Adds circular offset around current camera point: radius p0, deg/sec p1, lift p2.
            const double radius = std::clamp(double(m.p0), 0.0, 500.0);
            const double deg_s = std::clamp(double(m.p1), -360.0, 360.0);
            const double lift = std::clamp(double(m.p2), -200.0, 200.0);
            const double rad = (deg_s * t) * (kPi / 180.0);
            pos[0] += (std::cos(rad) - 1.0) * radius * w;
            pos[1] += std::sin(rad) * radius * w;
            pos[2] += lift * w;
            angles[1] += deg_s * t * w * 0.25;
            break;
        }
        case kModSafeMath: {
            // Parametric wave term: p0=amp_z, p1=freq_hz, p2=amp_roll_deg, p3=phase_rad.
            const double wave = std::sin(t * double(m.p1) * 2.0 * kPi + double(m.p3));
            pos[2] += wave * double(m.p0) * w;
            angles[2] += wave * double(m.p2) * w;
            break;
        }
        default:
            break;
        }
    }
}

// ============================================================================
// 3. DLYSHC01: XG-L3-03 Keyframable ReShade Uniform Curves (768 B)
// ============================================================================
inline constexpr char kShaderCurvesMagic[8] = {'D', 'L', 'Y', 'S', 'H', 'C', '0', '1'};
inline constexpr std::uint32_t kShaderCurvesAbi = 1;
inline constexpr std::size_t kMaxShaderCurves = 8;
inline constexpr std::size_t kMaxShaderCurveKeys = 6;
inline constexpr std::size_t kShaderUniformNameBytes = 32;

#pragma pack(push, 1)
struct ShaderCurveWire {
    char uniform_name[kShaderUniformNameBytes];
    std::uint32_t key_count;
    std::uint32_t component_mask; // bit0..3 -> x,y,z,w (1 = scalar float)
    float base_value;
    float key_times[kMaxShaderCurveKeys];
    float key_values[kMaxShaderCurveKeys];
};
struct ShaderCurvesWire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t count;
    std::uint32_t flags;
    ShaderCurveWire curves[kMaxShaderCurves];
    std::uint32_t pad[2];
};
#pragma pack(pop)
static_assert(sizeof(ShaderCurveWire) == 92, "ShaderCurveWire size");
static_assert(sizeof(ShaderCurvesWire) == 768, "DLYSHC01 wire size must be 768 bytes");
static_assert(offsetof(ShaderCurvesWire, sequence) == 8, "Seqlock sequence at +8");
static_assert(kShaderCurvesOffset + sizeof(ShaderCurvesWire) <= kCutAttachOffset,
              "DLYSHC01 precedes DLYCUT02");

inline float evaluate_shader_curve(const ShaderCurveWire& c, double t) noexcept {
    const std::uint32_t n = std::min<std::uint32_t>(c.key_count, std::uint32_t(kMaxShaderCurveKeys));
    if (n == 0)
        return c.base_value;
    if (n == 1 || t <= double(c.key_times[0]))
        return c.key_values[0];
    if (t >= double(c.key_times[n - 1]))
        return c.key_values[n - 1];
    for (std::uint32_t i = 0; i + 1 < n; ++i) {
        const double ta = double(c.key_times[i]);
        const double tb = double(c.key_times[i + 1]);
        if (ta <= t && t <= tb) {
            const double span = tb - ta;
            if (span <= 1e-6)
                return c.key_values[i + 1];
            double u = std::clamp((t - ta) / span, 0.0, 1.0);
            u = u * u * (3.0 - 2.0 * u); // smooth Hermite interpolation
            return float(double(c.key_values[i]) + (double(c.key_values[i + 1]) - double(c.key_values[i])) * u);
        }
    }
    return c.key_values[n - 1];
}

// ============================================================================
// 4. DLYCUT02: L1-08 Attach-Camera Configs inside Blended Multi-Cam Cuts (464 B)
// ============================================================================
inline constexpr char kCutAttachMagic[8] = {'D', 'L', 'Y', 'C', 'U', 'T', '0', '2'};
inline constexpr std::uint16_t kCutAttachAbi = 1;
inline constexpr std::size_t kMaxCutAttachSlots = 8;

#pragma pack(push, 1)
struct CutAttachWire {
    std::uint32_t target_handle;
    std::uint32_t role_id;           // 0 None, 1 Selected, 2 Victim, 3 Killer, 4 HeroSlot
    std::uint32_t point;             // 0 Eyes, 1 Weapon, 2 Bone
    std::uint32_t lock_vertical_aim; // 0/1
    std::uint32_t bone_key;
    float offsets[6];                // Forward, Right, Up, Pitch, Yaw, Roll
    float fov;
    float pad[2];
};
struct CutAttachBlockWire {
    char magic[8];
    std::uint32_t sequence;
    std::uint16_t abi;
    std::uint16_t attach_mask;
    CutAttachWire slots[kMaxCutAttachSlots];
};
#pragma pack(pop)
static_assert(sizeof(CutAttachWire) == 56, "CutAttachWire size");
static_assert(sizeof(CutAttachBlockWire) == 464, "DLYCUT02 wire size must be 464 bytes");
static_assert(offsetof(CutAttachBlockWire, sequence) == 8, "Seqlock sequence at +8");
static_assert(kCutAttachOffset + sizeof(CutAttachBlockWire) <=
                  dolly::kEditorFxFilterOffset + dolly::kEditorFxFilterPageBytes,
              "DLYCUT02 fits cleanly inside the FX filter page tail with zero mapping growth");
static_assert(kCutAttachOffset + sizeof(CutAttachBlockWire) <= dolly::kEditorStageFxCpOffset,
              "DLYCUT02 ends strictly before DLYFX002");

} // namespace wave2
