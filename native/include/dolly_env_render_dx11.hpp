#pragma once
// DX11 Screen-Space Volumetric Sandstorm / Ground-Fog Raymarch & Surface Coating Pass.
//
// Volumetric raymarch, floor-layer height sampling, flow-mapped 3D billow erosion,
// and edge-preserving depth normal reconstruction are adapted from SourceMVM
// (MIT License, Copyright (c) 2021 advancedfx.org, Copyright (c) 2026 Wockstajit (SOURCE:MVM)).

#include "dolly_fog_volume.hpp"
#include "dolly_wind_fluid_dx11.hpp"

#include <cstdint>
#include <memory>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11ShaderResourceView;
struct ID3D11RenderTargetView;

namespace dolly::env {

enum class AtmospherePreset : uint32_t {
    Off = 0,
    Sandstorm = 1,
    DustHaze = 2,
    GroundFog = 3,
    AshEmbers = 4,
    Rain = 5,
    Snow = 6,
};

struct EnvCamera {
    float position[3] = {0.0f, 0.0f, 0.0f};
    // Row-major 4x4 matrices using column-vector convention: clip = mul(view_proj, float4(world, 1))
    float view_proj[16] = {};
    float inv_view_proj[16] = {};
    float near_clip = 7.0f;
    float far_clip = 16000.0f;
    uint32_t width = 0;
    uint32_t height = 0;
    bool reversed_z = true;
    // Optional StructuredBuffer<ViewData> SRV with this frame's camera, built on the GPU
    // from the game's view constants. When set it replaces position and the matrices.
    ID3D11ShaderResourceView* gpu_view = nullptr;
};

// One straight piece of a recorded path (feet or base, world units), with the shot time at
// each end. `width_scale` narrows the footprint (1 = hero, <1 = smaller piece drag mark)
// and `kickup` enables running kick-up puffs (1 = heroes, 0 = track only).
struct TrailSegment {
    float a[3] = {};
    float time_a = 0.0f;
    float b[3] = {};
    float time_b = 0.0f;
    float width_scale = 1.0f;
    float kickup = 1.0f;
    float pad[2] = {};
};

// Wet ground footstep ripples: a short-lived expanding ring of water around a hero
// footstep, keyed to the replay time of the trail cell that made it.
struct FootRipple {
    float center[3] = {};
    float birth = 0.0f;    // replay time (s, the sim_time clock) the foot landed
    float strength = 0.0f; // 0..1, by the hero's speed
};
constexpr uint32_t kMaxFootRipples = 32;
constexpr float kFootRippleLife = 1.3f;     // seconds a ring lives
constexpr int kFootRippleEveryCells = 4;    // one footstep per 4 trail cells (4/15 s)
constexpr float kFootRippleMinSpeed = 60.0f; // world units per second: slower is standing
// Whether a trail segment ends in a footstep: a hero (kick-up) segment moving at least
// kFootRippleMinSpeed whose end lies on every kFootRippleEveryCells-th 1/15 s cell.
bool is_footstep(const TrailSegment& segment) noexcept;
// The ripples alive at `time` from footstep segments sorted by time_b: the newest first,
// at most `max_out`, none born after `through` (when >= 0) or more than kFootRippleLife
// ago. Pure in its inputs, so every frame at one replay time gets the same rings.
uint32_t footstep_ripples(const TrailSegment* sorted_steps, uint32_t count, float time,
                          float through, FootRipple* out, uint32_t max_out) noexcept;

struct EnvRenderParams {
    AtmospherePreset preset = AtmospherePreset::Sandstorm;
    float intensity = 1.0f;
    float height_ceiling = 180.0f;
    float density_scale = 1.0f;
    float wisp_strength = 1.0f;
    float coating_strength = 0.35f;
    float max_distance = 3600.0f;
    float sim_time = 0.0f;
    float wind_xy[2] = {180.0f, 95.0f};
    float sun_dir[3] = {0.52f, 0.30f, 0.80f};
    float sun_color[3] = {1.05f, 0.92f, 0.72f};
    float ambient_color[3] = {0.32f, 0.34f, 0.42f};
    bool enable_coating = true;
    bool enable_emitter_plumes = true;
    // Draw the emitter plumes even when the preset is Off or its intensity is 0 (scene
    // plumes with Weather Off). Without it such a frame matches the clean scene.
    bool standalone_plumes = false;
    // Fraction of the coating that has settled (0..1); see weather::coating_growth.
    float coating_growth = 1.0f;
    // How strongly wind moves the coating: drifts in still air, scoured in fast air.
    float coating_drift = 1.0f;
    // Heroes the coating leaves clean: feet positions (world), at most kMaxCoatingHeroes.
    static constexpr uint32_t kMaxCoatingHeroes = 12;
    float heroes[kMaxCoatingHeroes][3] = {};
    uint32_t hero_count = 0;
    // Rain puddles mirror the frame itself (screen-space reflections) only when this is
    // set; otherwise they mirror the sky alone. Off for layer plates other than Color.
    bool puddle_reflections = true;
    // Heroes leave trails in snow, sand and ash when paths have been set (set_hero_trails).
    bool hero_trails = true;
    // Running heroes kick up puffs of snow, sand or dust (with hero_trails).
    bool hero_kickup = true;
    // Seconds for falling snow or blowing sand to fill a fresh track in (0: by preset and
    // intensity). See weather::resolve.
    float trail_fill_seconds = 0.0f;
    // The shot's build-up (s; 0 = settled from the start) and its start on the sim_time
    // clock: a track made before the cover had settled only pressed what lay there then.
    float coating_build_up = 0.0f;
    float shot_start_time = 0.0f;
    // Hero tracks: segments ending after this time are not drawn yet (the newest 1/15 s grid
    // time reached, computed in double so a store filled live and one loaded from disk give
    // the same frame). Negative: use sim_time.
    float trails_through = -1.0f;
    // Above this many output pixels (1440p and up; 1080p stays whole), the haze and the
    // kick-up puffs are marched at half resolution and each pixel is rebuilt from that,
    // re-marching depth edges at full resolution so outlines stay exact. Exports turn it
    // off and always march every pixel.
    bool allow_half_res = true;
    uint64_t half_res_above_pixels = 1920ull * 1080ull;
    int march_steps = 64;
    // High quality adds richer ripples, splashes and puddle reflections; exports always set it.
    bool high_quality = false;
    // The shot's fog layer (atmosphere::Settings): its colour tints the preset's haze by its
    // opacity, and a ground fog thickens with it. 0 (the default) changes nothing.
    float fog_tint[3] = {0.0f, 0.0f, 0.0f};
    float fog_tint_alpha = 0.0f;
    // Clear indoors: when set, roofed spaces attenuate ground fog and volumetric haze to 0
    // using the map openness grid instead of keeping the default indoor residual floor.
    bool clear_indoors = false;
    // Wet ground 0..1 (the Weather drawer's Wet ground): near-horizontal upward ground
    // darkens and takes a sky / sun sheen, low-frequency puddle basins fill with it, and
    // hero footsteps on the trails (set_hero_trails) leave expanding ripple rings and
    // small water splashes. 0 (the default) skips all of it: the legacy pass, bit for bit.
    float wet_ground = 0.0f;
    // Colour-guided anti-halo edge splitting: on depth silhouettes the half-resolution air is
    // rebuilt only from neighbours of the pixel's own colour, and with depth coarser than the
    // picture a foreground rim pixel whose depth texel landed on the background takes the
    // foreground's depth. Off for the Effects plates, whose black / white difference must
    // not depend on the scene's colour. Steep outlines (over 8%) march at full resolution
    // either way.
    bool allow_color_guided_edge = true;
};

// The wet ground the pass draws: `wet_ground`, boosted smoothly by the rain's settled
// cover while the Rain preset falls; 0 whenever `wet_ground` is 0.
float effective_wet_ground(const EnvRenderParams& params) noexcept;

// The compile-time specialization a frame uses (see native/shaders/dolly_env_render.hlsl).
// composite_index: EnvCompositePS permutation 0..8 by (solid cover, wet surfaces, air march,
// plumes): 0 = wet only (no air); otherwise 1 + solid + 2 * wet + 4 * plumes. 8 is the full
// superset. kEnvPassthrough when nothing changes the frame.
// half_index: EnvHalfPS (plumes ? 2 : 0) | (kick-up ? 1 : 0). sun_bake_index: plumes ? 1 : 0.
constexpr uint8_t kEnvPassthrough = 0xFF;
constexpr uint32_t kEnvCompositePermutations = 9;
constexpr uint32_t kEnvHalfPermutations = 4;
constexpr uint32_t kEnvSunBakePermutations = 2;
struct EnvShaderSelection {
    uint8_t composite_index = 8;
    uint8_t half_index = 3;
    uint8_t sun_bake_index = 1;
    bool needs_sun_bake = true;
};
// Mirrors EnvRendererDX11::render's own conditions exactly. `emitter_count` counts emitters
// actually passed (0 with a null array); `has_trails_gpu`: hero trail segments are resident;
// `fog_volume_count`: active localized SDF fog volumes (L3-11).
EnvShaderSelection select_env_shaders(const EnvRenderParams& params, uint32_t emitter_count,
                                      bool has_trails_gpu,
                                      uint32_t fog_volume_count = 0) noexcept;
// The superset (composite 8, half 3, bake 1): every permutation must draw what it draws.
constexpr EnvShaderSelection kEnvSupersetSelection{8, 3, 1, true};

class EnvRendererDX11 {
public:
    EnvRendererDX11();
    ~EnvRendererDX11();
    EnvRendererDX11(const EnvRendererDX11&) = delete;
    EnvRendererDX11& operator=(const EnvRendererDX11&) = delete;

    bool initialize(ID3D11Device* device, std::string* out_error = nullptr);
    void shutdown();

    // Brings the shaders' bytecode into the process cache: embedded at build time, so
    // normally instant; otherwise from the disk cache or compiled in parallel. Safe on any
    // thread: call it on a worker before the first initialize so the render thread never
    // waits for a compile. initialize() creates all 9 + 4 + 2 specialized shaders, so
    // switching weather never compiles.
    static void precompile() noexcept;
    static bool precompiled() noexcept;

    bool render(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* scene_color_srv,
                ID3D11ShaderResourceView* scene_depth_srv, ID3D11RenderTargetView* out_rtv,
                const EnvCamera& camera, const EnvRenderParams& params,
                const WindFluidSolverDX11& fluid, const DirectionalEmitter* emitters,
                uint32_t emitter_count);

    bool ready() const noexcept;

    // Tests: draw with this selection instead of select_env_shaders (nullptr: the normal
    // choice). An index out of range falls back to the superset.
    void force_shader_selection(const EnvShaderSelection* selection) noexcept;
    // The selection the last render() used.
    EnvShaderSelection last_shader_selection() const noexcept;
    // Whether trail segments are resident (select_env_shaders' has_trails_gpu).
    bool has_trails_gpu() const noexcept;

    // The drift potential over the map window (see map_grid::bake_drift_potential), n x n
    // values in 0..2. Until one is set (or after an empty one) the coating is even.
    bool set_drift_map(uint32_t n, const float* values);

    // Where a wall is within the wall search's reach (map_grid::wall_reach_mask, same size
    // as the map grid): elsewhere the search is skipped, which changes nothing it returns.
    // Without one (or after an empty one) every pixel searches.
    bool set_wall_reach(uint32_t width, uint32_t height, const uint8_t* mask);

    // The heroes' tracks as straight segments, each with the replay time (s, the renderer's
    // sim_time clock) at its two ends. Each frame stamps those walked to their end by its
    // time; an empty set (or none) means no trails. At most kMaxTrailSegments.
    // Light snow keeps tracks for up to an hour of replay: room for 12 heroes over that.
    static constexpr uint32_t kMaxTrailSegments = 1u << 20;
    bool set_hero_trails(const TrailSegment* segments, uint32_t count);
    // Adds segments after those set (the order does not matter to the stamp). False when the
    // buffer has no room left: set them all again instead.
    bool append_hero_trails(ID3D11DeviceContext* ctx, const TrailSegment* segments,
                            uint32_t count);

    // Localized SDF fog volumes (L3-11) and Stage lights that scatter inside them.
    // Rendered in the DX11 volumetric march alongside weather/plumes, depth-tested against
    // scene depth, and active even when global weather is Off.
    void set_fog_volumes(const fog::FogVolume* volumes, uint32_t count) noexcept;
    void set_fog_scatter_lights(const fog::StageLightScatter* lights, uint32_t count) noexcept;
    uint32_t fog_volume_count() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dolly::env
