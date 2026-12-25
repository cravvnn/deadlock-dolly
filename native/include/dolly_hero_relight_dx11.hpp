#pragma once
// Pre-Weather Hero-Only Isolation Lights DX11 Pass (Drop 2: C3-3).
//
// Evaluates per-light hero-only illumination onto the scene backbuffer strictly
// on pixels tagged by the live R8_UINT Hero-ID matte (dolly_player_capture.cpp),
// leaving all map/world/non-targeted-hero pixels untouched bit-for-bit.

#include "dolly_depth_scene.hpp"
#include "dolly_scene_sandbox.hpp"

#include <cstddef>
#include <cstdint>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11ShaderResourceView;

namespace dolly::hero_relight {

inline constexpr std::uint32_t kMaxIsolationLights = 16;

struct IsolationLight {
    float position[3]{};
    float radius = 512.0f;
    float direction[3]{1.0f, 0.0f, 0.0f};
    float cos_outer = 0.707f;
    float color[3]{1.0f, 0.95f, 0.9f};
    float intensity = 1.0f;
    float cos_inner = 0.866f;
    std::uint32_t light_type = scene_sandbox::kWireSpot;
    std::uint32_t isolation_mode = 1;  // 1 = AllHeroes, 2 = SpecificHero
    std::uint32_t target_uid = 0;      // Stage uid or (0x80000000 | entity_index)
    std::uint32_t target_slot = 0;     // Resolved 1..63 R8_UINT slot (0 if unmatched)
    bool natural_falloff = false;
};

// Collect all visible hero-isolation lights from a resolved Scene Sandbox config.
std::uint32_t collect_isolation_lights(const scene_sandbox::Config& config,
                                       IsolationLight* out,
                                       std::uint32_t capacity) noexcept;

// Publish the current frame's resolved isolation lights from scene_sandbox_runtime.
void submit_lights(const IsolationLight* lights, std::uint32_t count) noexcept;
void clear_lights() noexcept;

// True when at least one active hero-isolation light needs scene depth & hero matte.
bool wants_render() noexcept;
std::uint32_t active_light_count() noexcept;

// Render HeroRelightPS onto `target` BEFORE weather_runtime::render().
// Uses the live hero matte SRV + slot map from player_capture and depth from `frame`.
bool render(ID3D11Device* device, ID3D11DeviceContext* ctx,
            ID3D11RenderTargetView* target, const depth::SceneFrame* frame) noexcept;

// Direct test/offline entry point accepting explicit SRVs & camera matrices (for WARP CTest).
bool render_explicit(ID3D11Device* device, ID3D11DeviceContext* ctx,
                     ID3D11RenderTargetView* target, ID3D11ShaderResourceView* hero_matte_srv,
                     ID3D11ShaderResourceView* depth_srv, std::uint32_t width, std::uint32_t height,
                     const float inv_view_proj[16], const float cam_pos[3],
                     const IsolationLight* lights, std::uint32_t light_count) noexcept;

void release_gpu() noexcept;

}  // namespace dolly::hero_relight
