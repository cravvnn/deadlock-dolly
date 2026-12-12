#pragma once
// Localized Fog Volumes (L3-11):
//   * Pure C++ analytic SDF box/sphere volume definition & reference evaluator
//     (matching the DX11 HLSL raymarcher bit-for-bit).
//   * Stage light scattering payload for fog volumes.
//   * Build-pinned native env_volumetric_fog_volume capability descriptor &
//     runtime host interface (native fidelity first when verified on the active
//     build; DX11 SDF raymarching as automatic patch-resilience fallback).
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace dolly::fog {

inline constexpr std::uint32_t kMaxFogVolumes = 16;
inline constexpr std::uint32_t kMaxFogScatterLights = 8;

inline constexpr float kDensityMin = 0.0f;
inline constexpr float kDensityMax = 4.0f;
inline constexpr float kExtentMin = 16.0f;
inline constexpr float kExtentMax = 16384.0f;
inline constexpr float kAspectMin = 0.05f;
inline constexpr float kAspectMax = 20.0f;
inline constexpr float kFalloffMin = 0.0f;
inline constexpr float kFalloffMax = 1.0f;

enum class Shape : std::uint32_t {
    Box = 0,
    Sphere = 1,
};

enum class Backend : std::uint32_t {
    NativeEnvVolumetricFog = 0,
    Dx11SdfFallback = 1,
};

struct FogVolume {
    std::uint32_t uid = 0;
    Shape shape = Shape::Box;
    float center[3] = {0.0f, 0.0f, 0.0f};
    // Orthonormal local basis (Source forward, left, up) for oriented boxes/ellipsoids.
    float axis_x[3] = {1.0f, 0.0f, 0.0f};
    float axis_y[3] = {0.0f, 1.0f, 0.0f};
    float axis_z[3] = {0.0f, 0.0f, 1.0f};
    // Scaled world half-extents along local X, Y, Z.
    float half_extents[3] = {256.0f, 256.0f, 128.0f};
    float color[3] = {0.72f, 0.78f, 0.86f};
    float density = 0.85f;
    float edge_falloff = 0.35f;   // 0..1 soft boundary feather fraction
    float height_falloff = 0.25f; // 0..1 vertical attenuation from bottom to top
    float active_weight = 1.0f;   // 0 = disabled, 1 = active
};

struct StageLightScatter {
    float position[3] = {0.0f, 0.0f, 0.0f};
    float radius = 640.0f;
    float color[3] = {1.0f, 0.85f, 0.65f};
    float intensity = 1.0f;
};

// Reference analytic SDF density at world point `p`, matching native/shaders/dolly_env_render.hlsl.
float evaluate_sdf_density(const FogVolume& volume, const float p[3]) noexcept;

// Build-pinned offline probe descriptor for Source 2 env_volumetric_fog_volume.
struct NativeFogVolumeBuildPin {
    std::uint32_t build = 0;
    const char* client_sha256 = "";
    const char* scenesystem_sha256 = "";
    const char* entity_class = "env_volumetric_fog_volume";
    const char* client_class = "C_EnvVolumetricFogVolume";
    bool live_verified = false;
};

// Offline probe result on Deadlock build 6913 (SourceRevision 11337474):
//   client.dll:      env_volumetric_fog_volume / C_EnvVolumetricFogVolume +
//                    m_bActive, m_vBoxMins, m_vBoxMaxs, m_flFogStrength,
//                    m_flFalloffExponent, m_flHeightFogDepth, m_fHeightFogEdgeWidth,
//                    m_nFalloffShape, m_bOverrideTintColor, m_fIndirectLightStrength,
//                    m_fSunLightStrength.
//   scenesystem.dll: CVolumetricFog / IVolumetricFog / CVolumetricFogRenderer.
// live_verified stays false until an in-game spawn/update probe passes on build 6913.
inline constexpr NativeFogVolumeBuildPin kBuild6913FogVolumePin{
    6913u,
    "64f021e1dbead528f175ee20504493d6788c31566e536c9e2df93ef4942a940d",
    "b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
    "env_volumetric_fog_volume",
    "C_EnvVolumetricFogVolume",
    false,
};

struct BackendSelection {
    Backend backend = Backend::Dx11SdfFallback;
    std::uint32_t build = 0;
    const char* reason = "build_not_pinned";
};

// Native-first capability gate: selects NativeEnvVolumetricFog only when the active
// DLL hashes match a live-verified pin and runtime native readiness is confirmed.
BackendSelection select_backend(std::string_view client_sha256,
                                std::string_view scenesystem_sha256,
                                bool runtime_native_ready,
                                bool force_fallback = false,
                                const NativeFogVolumeBuildPin* pin = &kBuild6913FogVolumePin) noexcept;

// Clean runtime interface for syncing localized fog volumes into Source 2's
// env_volumetric_fog_volume entities once live-verified on build 6913+.
class NativeFogVolumeHost {
public:
    virtual ~NativeFogVolumeHost() = default;
    virtual bool available() const noexcept = 0;
    virtual bool sync_volumes(const FogVolume* volumes, std::uint32_t count) noexcept = 0;
    virtual void clear() noexcept = 0;
};

// Default no-op host used while native env_volumetric_fog_volume is unverified or
// unavailable, keeping DX11 SDF fallback cleanly active with zero game hooks.
class NullNativeFogVolumeHost final : public NativeFogVolumeHost {
public:
    bool available() const noexcept override { return false; }
    bool sync_volumes(const FogVolume*, std::uint32_t) noexcept override { return false; }
    void clear() noexcept override {}
};

} // namespace dolly::fog
