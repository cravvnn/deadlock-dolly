#pragma once

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11Texture2D;
struct IDXGISwapChain;
namespace dolly::depth {
struct SceneFrame;
struct Projection;
}
namespace dolly::env {
struct DirectionalEmitter;
}
namespace dolly::fog {
struct FogVolume;
struct StageLightScatter;
}
#include "dolly_atmosphere.hpp"
#include "dolly_weather_state.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace dolly::weather_runtime {

void poll_editor_block(const unsigned char* memory) noexcept;

void publish_clock(double replay_time, double tick_interval, bool playing, bool paused,
                   bool seeking, const float (*heroes)[3] = nullptr, uint32_t hero_count = 0,
                   const uint32_t* slots = nullptr, const char* replay_name = nullptr) noexcept;

bool wants_heroes() noexcept;

bool wants_scene_depth() noexcept;

void set_emitters(const env::DirectionalEmitter* emitters, uint32_t count) noexcept;
void clear_emitters() noexcept;
uint32_t emitter_count() noexcept;

void set_fog_volumes(const fog::FogVolume* volumes, uint32_t count) noexcept;
void clear_fog_volumes() noexcept;
uint32_t fog_volume_count() noexcept;
void set_fog_scatter_lights(const fog::StageLightScatter* lights, uint32_t count) noexcept;
void clear_fog_scatter_lights() noexcept;

bool panel_settings(weather::Settings& out) noexcept;

bool panel_atmosphere(atmosphere::Settings& out) noexcept;

double hero_track_coverage() noexcept;

struct LensInputs {
    bool valid = false;
    bool raining = false;
    float rain_rate = 0.0f;
    float wind_xy[2] = {};
    float under_cover = 0.0f;
};
LensInputs lens_inputs(const float camera[3]) noexcept;

bool ground_height_at(float x, float y, float ref_z, float& out_z) noexcept;

std::uint32_t live_hero_origins(float (*out)[3], std::uint32_t max_count) noexcept;
std::uint32_t live_hero_poses(float (*out_origins)[3], std::uint32_t* out_slots,
                              std::uint32_t max_count) noexcept;
void set_hero_pick_active(bool active) noexcept;
bool hero_pick_active() noexcept;

struct SurfaceProbeResult {
    bool valid = false;
    float world_pos[3] = {};
    std::uint64_t frame = 0;
};
void request_surface_probe(float screen_x, float screen_y, float view_w, float view_h) noexcept;
void clear_surface_probe() noexcept;
bool wants_surface_probe() noexcept;
std::uint64_t surface_probe_serial() noexcept;
SurfaceProbeResult surface_probe_result() noexcept;
void surface_probe_present(ID3D11Device* device, ID3D11DeviceContext* context,
                           const depth::SceneFrame* frame) noexcept;

void begin_surface_snapshot(const double camera_pose[7]) noexcept;
bool surface_snapshot_pending() noexcept;
bool sample_surface_snapshot(float screen_x, float screen_y, float view_w, float view_h,
                             float out_world[3]) noexcept;
bool surface_snapshot_matches(const double camera_pose[7]) noexcept;
void clear_surface_snapshot() noexcept;
void surface_snapshot_present(ID3D11Device* device, ID3D11DeviceContext* context,
                              const depth::SceneFrame* frame) noexcept;

namespace snapshot_detail {
// Decode a mapped depth subresource into device depth per texel, row by row
// with `row_pitch` bytes per row. `dxgi_format` is the staging format:
// R24G8_TYPELESS (4 bytes), R32_TYPELESS (4) or R32G8X24_TYPELESS (8, the
// float depth in the first four). Sky, empty and invalid texels become NaN.
bool decode_depth_texels(const void* data, std::size_t row_pitch, std::uint32_t width,
                         std::uint32_t height, unsigned dxgi_format,
                         std::vector<float>& out) noexcept;
void install_surface_snapshot(const double camera_pose[7], std::uint32_t width,
                              std::uint32_t height, std::vector<float> device_z,
                              const depth::Projection& projection) noexcept;
bool surface_snapshot_resident() noexcept;
}

void set_dof_optics(float focus_distance, float dof_strength) noexcept;

struct RenderOptions {
    bool freeze_simulation = false;
    ID3D11Texture2D* source_color = nullptr;
};

void render(ID3D11Device* device, ID3D11DeviceContext* context, IDXGISwapChain* chain,
            ID3D11RenderTargetView* target, const depth::SceneFrame* frame,
            const RenderOptions& options = {}) noexcept;

std::uint32_t settings_generation() noexcept;

void release() noexcept;

void reclaim_pip_surfaces() noexcept;
std::size_t pip_surface_bytes() noexcept;

const char* status() noexcept;

}
