#pragma once
// Live weather in the game overlay: the editor's weather block, the replay clock,
// the map collision grid, and the per-Present weather pass.
//
// Threads: the bridge worker polls the editor block, the game's view thread publishes
// the replay clock, a background thread bakes the map grid, and the game's Present
// thread renders. Every entry point is noexcept and does nothing when weather is off.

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

// Bridge worker: accept a newly published weather block from the shared mapping.
void poll_editor_block(const unsigned char* memory) noexcept;

// View thread: the replay clock for this view (seconds, tick interval), whether the
// replay is playing (a loaded demo), paused or seeking, and the heroes' world origins seen
// at that time (for hero wakes; at most 12 are used, in the order given), with each hero's
// stable slot (entity index) when known, for the replay's hero tracks.
// `replay_name` is the loaded replay's name as the game reports it: tracks are kept and
// drawn only when it is the replay whose store the editor named.
void publish_clock(double replay_time, double tick_interval, bool playing, bool paused,
                   bool seeking, const float (*heroes)[3] = nullptr, uint32_t hero_count = 0,
                   const uint32_t* slots = nullptr, const char* replay_name = nullptr) noexcept;

// View thread: whether hero positions are wanted (a replay's track store is open, or the
// weather is on with hero wakes or coating).
bool wants_heroes() noexcept;

// Present thread: whether the weather pass needs this frame's scene depth.
bool wants_scene_depth() noexcept;

// Game thread: the Stage scene's volumetric plumes (at most env::kMaxFluidEmitters; the
// rest are dropped), with world heights and a local floor of 0. The Present thread rebases
// each band onto the map floor under its emitter and draws them with the weather, or on
// their own when the weather is off. `count` 0 (or clear_emitters) removes them.
void set_emitters(const env::DirectionalEmitter* emitters, uint32_t count) noexcept;
void clear_emitters() noexcept;
// Any thread: how many plumes are published now.
uint32_t emitter_count() noexcept;

// Game thread: localized SDF fog volumes (L3-11) and Stage lights that scatter inside them.
void set_fog_volumes(const fog::FogVolume* volumes, uint32_t count) noexcept;
void clear_fog_volumes() noexcept;
uint32_t fog_volume_count() noexcept;
void set_fog_scatter_lights(const fog::StageLightScatter* lights, uint32_t count) noexcept;
void clear_fog_scatter_lights() noexcept;

// The shot's weather as last published by the editor, for the in-game Scene drawer.
// False before the editor has published any weather.
bool panel_settings(weather::Settings& out) noexcept;

// The shot's atmosphere (fog layer and sky swap) as last published, for the Scene drawer.
// False before the editor has published one.
bool panel_atmosphere(atmosphere::Settings& out) noexcept;

// How much of the ten seconds up to the moment on screen the replay's hero track store has
// seen (0..1), or -1 when no replay's store is open. For the Scene drawer's tracks line.
double hero_track_coverage() noexcept;

// Read-only weather facts for other screen passes (lens rain). Present thread only.
struct LensInputs {
    bool valid = false;       // weather on and a map grid ready
    bool raining = false;     // the shot's precipitation is rain
    float rain_rate = 0.0f;   // relative rate: preset rate x intensity x density
    float wind_xy[2] = {};    // steady wind, world units per second
    float under_cover = 0.0f; // 0 open sky above the camera .. 1 under a roof or deck
};
// `camera` is the rendered camera position in world units.
LensInputs lens_inputs(const float camera[3]) noexcept;

// Present thread: best walkable floor height at world (x, y) near or below
// `ref_z`, using the baked map collision grid when resident. Returns false when
// no map grid is loaded or (x, y) lies off the map.
bool ground_height_at(float x, float y, float ref_z, float& out_z) noexcept;

// Any thread: copy the latest live Replay hero world origins (up to `max_count`,
// capped at 12). Returns the number of origins copied. Used by XG-L3-04 camera
// model collision guard.
std::uint32_t live_hero_origins(float (*out)[3], std::uint32_t max_count) noexcept;

// --- Live depth surface probe ----------------------------------------------
// A single staged 1x1 depth texel, requested only while a tile is dragged in
// Surface placement mode. Nothing is copied when no probe is requested, so an
// idle editor pays no GPU cost at all. The request is published atomically from
// the UI thread; the Present thread services it from the verified scene depth.
struct SurfaceProbeResult {
    bool valid = false;
    float world_pos[3] = {};
    // The request serial this sample answers. Callers compare it with
    // surface_probe_serial() to reject a stale sample (older than 3 frames).
    std::uint64_t frame = 0;
};
// UI thread: ask for the surface under a screen point (CSS pixels). Coordinates
// outside the view are clamped by the Present side.
void request_surface_probe(float screen_x, float screen_y, float view_w, float view_h) noexcept;
// UI thread: stop probing (drag ended or left the viewport). A copy already in
// flight still completes; it is simply not requested again.
void clear_surface_probe() noexcept;
bool wants_surface_probe() noexcept;
std::uint64_t surface_probe_serial() noexcept;
SurfaceProbeResult surface_probe_result() noexcept;
// Present thread: service the request with this Present's verified scene depth.
// Called from render() before the weather gate so depth-driven placement works
// with weather off.
void surface_probe_present(ID3D11Device* device, ID3D11DeviceContext* context,
                           const depth::SceneFrame* frame) noexcept;

// --- Drag-start surface snapshot ---------------------------------------------
// Surface placement during a tile drag must never sample the live depth buffer
// once the drag's own 3D preview is in it (the preview would occlude itself and
// the drop point would jump between the preview and the floor every frame).
// Instead the drag asks for ONE full-screen copy of the scene depth for the
// camera pose at drag start, before the preview spawns. The Present thread
// copies it once, decodes it into a CPU array and releases the staging texture
// immediately; every later lookup is O(1) on the CPU with no GPU work at all.
// UI thread: ask for a snapshot of this camera pose (x, y, z, pitch, yaw, roll,
// fov). A Pending, Ready or Unavailable snapshot of the same pose (every
// component within 0.1) is kept; a different pose re-captures.
void begin_surface_snapshot(const double camera_pose[7]) noexcept;
// True while the requested copy has not been taken yet. After a few Presents
// with no usable scene depth (WARP, depth off) the snapshot is marked
// unavailable, so this never stalls a drag.
bool surface_snapshot_pending() noexcept;
// The world point under a screen point (CSS pixels in a view of view_w x
// view_h) from the Ready snapshot. False when no snapshot is ready, or the
// texel is sky / empty.
bool sample_surface_snapshot(float screen_x, float screen_y, float view_w, float view_h,
                             float out_world[3]) noexcept;
// Whether a Ready snapshot was taken for this camera pose (every component
// within 0.1). A lookup for a view the camera has since left would answer
// stale world points, so callers check this before sampling.
bool surface_snapshot_matches(const double camera_pose[7]) noexcept;
// Drop the snapshot, its CPU depth array and any staging copy now (drag end,
// cancel, release).
void clear_surface_snapshot() noexcept;
// Present thread: service a pending snapshot from this Present's verified
// scene depth. Called from render() before the weather gate.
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
// Install a Ready snapshot directly (tests; no GPU).
void install_surface_snapshot(const double camera_pose[7], std::uint32_t width,
                              std::uint32_t height, std::vector<float> device_z,
                              const depth::Projection& projection) noexcept;
// Whether a CPU depth array is currently held (tests: cleared means freed).
bool surface_snapshot_resident() noexcept;
} // namespace snapshot_detail

// Present thread: optional depth-of-field focus parameters forwarded from the
// active editor state so precipitation bokeh matches Citadel DOF.
void set_dof_optics(float focus_distance, float dof_strength) noexcept;

// How render() draws a frame. The defaults are the main viewport.
struct RenderOptions {
    // A secondary view (a camera preview picture-in-picture): draw the weather for this
    // frame's camera and depth exactly as the main viewport last left it, without stepping
    // the wind, servicing surface probes or snapshots, updating idle reclaim or the
    // profiler, uploading hero tracks or drift maps, logging status, or touching the main
    // viewport's colour / depth copies (it has its own). Draws nothing until the main
    // viewport has prepared the weather; marches at full size with a short step budget.
    bool freeze_simulation = false;
    // The colour `target` shows, when `target` is not `chain`'s back buffer (an offscreen
    // preview target). nullptr: `target`'s own texture for a frozen view, else the back
    // buffer. `chain` may be nullptr when this is set.
    ID3D11Texture2D* source_color = nullptr;
};

// Present thread, inside a dedicated device-state scope before ReShade and capture.
// Composites the weather into `target` (the back buffer) using the frame's verified
// scene depth and the game's per-view constants captured with it.
void render(ID3D11Device* device, ID3D11DeviceContext* context, IDXGISwapChain* chain,
            ID3D11RenderTargetView* target, const depth::SceneFrame* frame,
            const RenderOptions& options = {}) noexcept;

// Present thread: changes whenever the editor publishes new weather, sky / fog
// or trail settings (the camera-preview PiP recaptures on a change).
std::uint32_t settings_generation() noexcept;

// Present thread: drop every GPU resource (device loss, resize, shutdown).
void release() noexcept;

// Present thread: drop only the camera-preview PiP's full-resolution colour
// and depth copies (the PiP closed, suspended for a recording or sat idle for
// its reclaim window). They re-allocate lazily on the next PiP capture.
void reclaim_pip_surfaces() noexcept;
// Present thread: the bytes those PiP copies hold now (0 when reclaimed).
std::size_t pip_surface_bytes() noexcept;

// One-line status for diagnostics.
const char* status() noexcept;

} // namespace dolly::weather_runtime
