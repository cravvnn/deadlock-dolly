#pragma once
// Optical Sub-Frame Accumulation (Joint 3D Sobol DOF x Shutter, 16-64x HDR
// Still Accumulator, 4x Halton Video SSAA) and Zero-Relaunch Off-Axis Tiled
// 4K-16K Still wire contract (Drop 3: C2-1 + C2-2).
//
// Seqlocked 256-byte block DLYOPT01 placed inside the verified 976 B free tail
// of the Media shared-memory mapping at offset 7,216 (right after DLYAOV01 at
// 6,192..7,216, strictly before kMediaStatusOffset = 8,192; ZERO growth to
// kMediaMappingBytes). Deliberately outside `namespace dolly` to avoid
// bridge_win.cpp anonymous-namespace ambiguity under MSVC.

#include "dolly_media.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

namespace optical_still_wire {

inline constexpr char kMagic[8] = {'D', 'L', 'Y', 'O', 'P', 'T', '0', '1'};
inline constexpr std::uint32_t kAbi = 1;
inline constexpr std::size_t kOffset = dolly::kMediaAovOffset + sizeof(dolly::MediaAovCommand);
inline constexpr std::size_t kSize = 256;

enum Mode : std::uint32_t {
    kModeOff = 0,
    kModeStillOpticalHdr = 1,   // Paused-frame 16/32/64x aperture + Halton HDR still
    kModeVideoJointDof = 2,     // Joint 3D Sobol (t, u, v) optical DOF x shutter video
    kModeVideoSsaa4x = 3,       // 0-VRAM 4x Halton sub-pixel video SSAA
    kModeTiledStill = 4,        // Zero-relaunch off-axis tiled 4K/8K/16K still
    kModeCount = 5,
};

inline constexpr std::uint32_t kFlagActive = 1u << 0;
inline constexpr std::uint32_t kFlagOpticalDof = 1u << 1;
inline constexpr std::uint32_t kFlagSsaaHalton = 1u << 2;
inline constexpr std::uint32_t kFlagTiled = 1u << 3;
inline constexpr std::uint32_t kFlagSuppressPostDof = 1u << 4;
inline constexpr std::uint32_t kFlagSuppressPostFx = 1u << 5;
inline constexpr std::uint32_t kFlagFreezeWeather = 1u << 6;
inline constexpr std::uint32_t kFlagPreserveShear = 1u << 7;
inline constexpr std::uint32_t kFlagExposurePinned = 1u << 8;
inline constexpr std::uint32_t kFlagMask = 0x1FFu;

#pragma pack(push, 1)
struct Wire {
    char magic[8];                 // +0   "DLYOPT01"
    std::uint32_t sequence;        // +8   seqlock (even = stable)
    std::uint32_t abi;             // +12  1
    std::uint32_t mode;            // +16  Mode
    std::uint32_t flags;           // +20  kFlag*
    std::uint32_t optical_samples; // +24  1, 4, 8, 16, 32, 64
    std::uint32_t ssaa_samples;    // +28  1, 2, 4
    std::uint32_t sample_index;    // +32  active sub-sample index (0..optical_samples-1)
    std::uint32_t sharp_index;     // +36  designated unjittered center sample index
    std::uint32_t sobol_seed;      // +40  Owen-scramble seed
    std::uint32_t blades;          // +44  0 (circle) or 5..12
    float aperture_fstop;          // +48  f/1.2 .. f/22
    float focal_length_mm;         // +52  14 .. 200 mm
    float focus_distance;          // +56  Source units (10 .. 5000)
    float sensor_width_mm;         // +60  12 .. 70 mm (default 36)
    float blade_rotation_deg;      // +64  0 .. 360
    float anamorphic_squeeze;      // +68  0.5 .. 2.0
    float world_scale;             // +72  aperture world-unit scale (default 1.0)
    float fov_overscan;            // +76  1.0 .. 1.15 conservative culling margin
    std::uint32_t tile_index;      // +80
    std::uint32_t tile_count;      // +84
    float tile_origin_px[2];       // +88  global full-canvas pixel origin (x0 - pL, y0 - pT)
    float tile_size_px[2];         // +96  rendered tile width/height (with apron)
    float full_size_px[2];         // +104 stitched output width/height (up to 16384x16384)
    float proj_scale[2];           // +112 off-axis frustum scale (Sx, Sy)
    float proj_offset[2];          // +120 off-axis frustum offset (Ox, Oy)
    float jitter_px[2];            // +128 explicit sub-pixel jitter (jx, jy) in [-0.5, 0.5]
    float manual_aperture_uv[2];   // +136 optional explicit normalized disk sample (-1..1)
    std::uint32_t use_manual_uv;   // +144 1 = use manual_aperture_uv/jitter_px directly
    std::uint32_t odt_mode;        // +148 0=Deadlock, 1=AgX, 2=ACES, 3=LUT
    std::uint32_t reserved[26];    // +152..+255
};
#pragma pack(pop)

static_assert(sizeof(Wire) == kSize, "DLYOPT01 wire block is 256 bytes");
static_assert(offsetof(Wire, sequence) == 8, "DLYOPT01 seqlock offset");
static_assert(kOffset == 7216, "DLYOPT01 sits right after DLYAOV01");
static_assert(kOffset + sizeof(Wire) <= dolly::kMediaStatusOffset,
              "DLYOPT01 fits inside the 976 B media command tail");

struct Config {
    std::uint32_t mode = kModeOff;
    std::uint32_t flags = 0;
    std::uint32_t optical_samples = 1;
    std::uint32_t ssaa_samples = 1;
    std::uint32_t sample_index = 0;
    std::uint32_t sharp_index = 0;
    std::uint32_t sobol_seed = 0;
    std::uint32_t blades = 9;
    float aperture_fstop = 2.8f;
    float focal_length_mm = 50.0f;
    float focus_distance = 220.0f;
    float sensor_width_mm = 36.0f;
    float blade_rotation_deg = 0.0f;
    float anamorphic_squeeze = 1.0f;
    float world_scale = 1.0f;
    float fov_overscan = 1.0f;
    std::uint32_t tile_index = 0;
    std::uint32_t tile_count = 0;
    float tile_origin_px[2]{0.0f, 0.0f};
    float tile_size_px[2]{0.0f, 0.0f};
    float full_size_px[2]{0.0f, 0.0f};
    float proj_scale[2]{1.0f, 1.0f};
    float proj_offset[2]{0.0f, 0.0f};
    float jitter_px[2]{0.0f, 0.0f};
    float manual_aperture_uv[2]{0.0f, 0.0f};
    bool use_manual_uv = false;
    std::uint32_t odt_mode = 0;

    bool active() const noexcept { return mode != kModeOff && (flags & kFlagActive) != 0; }
    bool tiled() const noexcept { return active() && (flags & kFlagTiled) != 0; }
    bool optical_dof() const noexcept { return active() && (flags & kFlagOpticalDof) != 0; }
    bool ssaa_halton() const noexcept { return active() && (flags & kFlagSsaaHalton) != 0; }
    bool suppress_post_dof() const noexcept { return active() && (flags & kFlagSuppressPostDof) != 0; }
    bool suppress_post_fx() const noexcept { return active() && (flags & kFlagSuppressPostFx) != 0; }
    bool freeze_weather() const noexcept { return active() && (flags & kFlagFreezeWeather) != 0; }
    bool preserve_shear() const noexcept { return active() && (flags & kFlagPreserveShear) != 0; }
};

inline float clamp_f(float v, float lo, float hi) noexcept {
    return v < lo ? lo : (v > hi ? hi : v);
}

inline std::optional<Config> decode(const Wire& w) noexcept {
    if (std::memcmp(w.magic, kMagic, sizeof(kMagic)) != 0 || (w.sequence & 1u) != 0 ||
        w.abi != kAbi || w.mode >= kModeCount || (w.flags & ~kFlagMask) != 0)
        return std::nullopt;
    const float floats[] = {
        w.aperture_fstop,       w.focal_length_mm,       w.focus_distance,
        w.sensor_width_mm,      w.blade_rotation_deg,    w.anamorphic_squeeze,
        w.world_scale,          w.fov_overscan,          w.tile_origin_px[0],
        w.tile_origin_px[1],    w.tile_size_px[0],       w.tile_size_px[1],
        w.full_size_px[0],      w.full_size_px[1],       w.proj_scale[0],
        w.proj_scale[1],        w.proj_offset[0],        w.proj_offset[1],
        w.jitter_px[0],         w.jitter_px[1],          w.manual_aperture_uv[0],
        w.manual_aperture_uv[1],
    };
    for (float f : floats) {
        if (!std::isfinite(f))
            return std::nullopt;
    }
    Config c;
    c.mode = w.mode;
    c.flags = w.flags & kFlagMask;
    c.optical_samples = (w.optical_samples == 0u || w.optical_samples > 64u) ? 1u : w.optical_samples;
    c.ssaa_samples = (w.ssaa_samples == 2u || w.ssaa_samples == 4u) ? w.ssaa_samples : 1u;
    c.sample_index = w.sample_index < c.optical_samples ? w.sample_index : 0u;
    c.sharp_index = w.sharp_index < c.optical_samples ? w.sharp_index : 0u;
    c.sobol_seed = w.sobol_seed;
    c.blades = (w.blades == 0u || (w.blades >= 5u && w.blades <= 12u)) ? w.blades : 9u;
    c.aperture_fstop = clamp_f(w.aperture_fstop, 1.2f, 22.0f);
    c.focal_length_mm = clamp_f(w.focal_length_mm, 14.0f, 200.0f);
    c.focus_distance = clamp_f(w.focus_distance, 10.0f, 5000.0f);
    c.sensor_width_mm = clamp_f(w.sensor_width_mm, 12.0f, 70.0f);
    c.blade_rotation_deg = clamp_f(w.blade_rotation_deg, 0.0f, 360.0f);
    c.anamorphic_squeeze = clamp_f(w.anamorphic_squeeze, 0.5f, 2.0f);
    c.world_scale = clamp_f(w.world_scale, 0.0f, 8.0f);
    c.fov_overscan = clamp_f(w.fov_overscan, 1.0f, 1.15f);
    c.tile_index = w.tile_index;
    c.tile_count = w.tile_count;
    c.tile_origin_px[0] = w.tile_origin_px[0];
    c.tile_origin_px[1] = w.tile_origin_px[1];
    c.tile_size_px[0] = clamp_f(w.tile_size_px[0], 0.0f, 16384.0f);
    c.tile_size_px[1] = clamp_f(w.tile_size_px[1], 0.0f, 16384.0f);
    c.full_size_px[0] = clamp_f(w.full_size_px[0], 0.0f, 16384.0f);
    c.full_size_px[1] = clamp_f(w.full_size_px[1], 0.0f, 16384.0f);
    c.proj_scale[0] = clamp_f(w.proj_scale[0], 0.25f, 32.0f);
    c.proj_scale[1] = clamp_f(w.proj_scale[1], 0.25f, 32.0f);
    c.proj_offset[0] = clamp_f(w.proj_offset[0], -32.0f, 32.0f);
    c.proj_offset[1] = clamp_f(w.proj_offset[1], -32.0f, 32.0f);
    c.jitter_px[0] = clamp_f(w.jitter_px[0], -1.0f, 1.0f);
    c.jitter_px[1] = clamp_f(w.jitter_px[1], -1.0f, 1.0f);
    c.manual_aperture_uv[0] = clamp_f(w.manual_aperture_uv[0], -1.0f, 1.0f);
    c.manual_aperture_uv[1] = clamp_f(w.manual_aperture_uv[1], -1.0f, 1.0f);
    c.use_manual_uv = w.use_manual_uv != 0u;
    c.odt_mode = w.odt_mode <= 3u ? w.odt_mode : 0u;
    return c;
}

}  // namespace optical_still_wire
