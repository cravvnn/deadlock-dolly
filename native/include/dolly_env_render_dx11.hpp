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
    float view_proj[16] = {};
    float inv_view_proj[16] = {};
    float near_clip = 7.0f;
    float far_clip = 16000.0f;
    uint32_t width = 0;
    uint32_t height = 0;
    bool reversed_z = true;
    ID3D11ShaderResourceView* gpu_view = nullptr;
};

struct TrailSegment {
    float a[3] = {};
    float time_a = 0.0f;
    float b[3] = {};
    float time_b = 0.0f;
    float width_scale = 1.0f;
    float kickup = 1.0f;
    float pad[2] = {};
};

struct FootRipple {
    float center[3] = {};
    float birth = 0.0f;
    float strength = 0.0f;
};
constexpr uint32_t kMaxFootRipples = 32;
constexpr float kFootRippleLife = 1.3f;
constexpr int kFootRippleEveryCells = 4;
constexpr float kFootRippleMinSpeed = 60.0f;
bool is_footstep(const TrailSegment& segment) noexcept;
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
    bool standalone_plumes = false;
    float coating_growth = 1.0f;
    float coating_drift = 1.0f;
    static constexpr uint32_t kMaxCoatingHeroes = 12;
    float heroes[kMaxCoatingHeroes][3] = {};
    uint32_t hero_count = 0;
    bool puddle_reflections = true;
    bool hero_trails = true;
    bool hero_kickup = true;
    float trail_fill_seconds = 0.0f;
    float coating_build_up = 0.0f;
    float shot_start_time = 0.0f;
    float trails_through = -1.0f;
    bool allow_half_res = true;
    uint64_t half_res_above_pixels = 1920ull * 1080ull;
    int march_steps = 64;
    bool high_quality = false;
    float fog_tint[3] = {0.0f, 0.0f, 0.0f};
    float fog_tint_alpha = 0.0f;
    bool clear_indoors = false;
    float wet_ground = 0.0f;
    bool allow_color_guided_edge = true;
};

float effective_wet_ground(const EnvRenderParams& params) noexcept;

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
EnvShaderSelection select_env_shaders(const EnvRenderParams& params, uint32_t emitter_count,
                                      bool has_trails_gpu,
                                      uint32_t fog_volume_count = 0,
                                      uint32_t beam_haze_count = 0) noexcept;
constexpr EnvShaderSelection kEnvSupersetSelection{8, 3, 1, true};

class EnvRendererDX11 {
public:
    EnvRendererDX11();
    ~EnvRendererDX11();
    EnvRendererDX11(const EnvRendererDX11&) = delete;
    EnvRendererDX11& operator=(const EnvRendererDX11&) = delete;

    bool initialize(ID3D11Device* device, std::string* out_error = nullptr);
    void shutdown();

    static void precompile() noexcept;
    static bool precompiled() noexcept;

    bool render(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* scene_color_srv,
                ID3D11ShaderResourceView* scene_depth_srv, ID3D11RenderTargetView* out_rtv,
                const EnvCamera& camera, const EnvRenderParams& params,
                const WindFluidSolverDX11& fluid, const DirectionalEmitter* emitters,
                uint32_t emitter_count);

    bool ready() const noexcept;

    void force_shader_selection(const EnvShaderSelection* selection) noexcept;
    EnvShaderSelection last_shader_selection() const noexcept;
    bool has_trails_gpu() const noexcept;

    bool set_drift_map(uint32_t n, const float* values);

    bool set_wall_reach(uint32_t width, uint32_t height, const uint8_t* mask);

    static constexpr uint32_t kMaxTrailSegments = 1u << 20;
    bool set_hero_trails(const TrailSegment* segments, uint32_t count);
    bool append_hero_trails(ID3D11DeviceContext* ctx, const TrailSegment* segments,
                            uint32_t count);

    void set_fog_volumes(const fog::FogVolume* volumes, uint32_t count) noexcept;
    void set_fog_scatter_lights(const fog::StageLightScatter* lights, uint32_t count) noexcept;
    uint32_t fog_volume_count() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
