#pragma once
// Standalone game-free interactive preview of Kara's overlay (DollyOverlayPreview.exe).
// Runs the exact production OverlayPanel::draw_rail / draw_sandbox_scene / transport
// code inside a normal resizable Win32 + DX11 window (hardware DX11 with automatic
// WARP fallback) using rich synthetic Replay + Stage + Anim Audio data and live
// interactive action handlers covering every drawer, curve, and timeline control.
#include "../vendor/imgui/backends/imgui_impl_win32.h"
#include "dolly_anim_layers.hpp"
#include "dolly_atmosphere.hpp"
#include "dolly_curve_sculpt.hpp"
#include "dolly_dense_anim.hpp"
#include "dolly_lens_rain_runtime.hpp"
#include "dolly_lens_rain_wire.hpp"
#include "dolly_map_edit_runtime.hpp"
#include "dolly_map_edit_wire.hpp"
#include "dolly_optical_dof_wire.hpp"
#include "dolly_actor_look_dx11.hpp"
#include "dolly_dxr_sun_dx11.hpp"
#include "dolly_phys_shake_wire.hpp"
#include "dolly_pov_smooth_wire.hpp"
#include "dolly_proj_follow_runtime.hpp"
#include "dolly_proj_follow_wire.hpp"
#include "dolly_shot_timing.hpp"
#include "dolly_speed_curve.hpp"

namespace dolly {
static std::shared_ptr<const anim_layers::LayerStack> anim_layers_stub;
std::shared_ptr<const anim_layers::LayerStack> editor_anim_layers_snapshot() noexcept {
    return anim_layers_stub;
}
void editor_set_anim_layers_snapshot_for_test(
    std::shared_ptr<const anim_layers::LayerStack> snapshot) noexcept {
    anim_layers_stub = std::move(snapshot);
}
static std::shared_ptr<const dense_anim::DenseBundle> dense_anim_stub;
std::shared_ptr<const dense_anim::DenseBundle> editor_dense_anim_snapshot() noexcept {
    return dense_anim_stub;
}
void editor_set_dense_anim_snapshot_for_test(
    std::shared_ptr<const dense_anim::DenseBundle> snapshot) noexcept {
    dense_anim_stub = std::move(snapshot);
}
static phys_shake_wire::Config phys_shake_stub{};
phys_shake_wire::Config editor_phys_shake_config() noexcept {
    return phys_shake_stub;
}
void editor_set_phys_shake_config_for_test(const phys_shake_wire::Config* cfg) noexcept {
    phys_shake_stub = cfg ? *cfg : phys_shake_wire::Config{};
}
static pov_smooth_wire::Config pov_smooth_stub{};
pov_smooth_wire::Config editor_pov_smooth_config() noexcept {
    return pov_smooth_stub;
}
void editor_set_pov_smooth_config_for_test(const pov_smooth_wire::Config* cfg) noexcept {
    pov_smooth_stub = cfg ? *cfg : pov_smooth_wire::Config{};
}
static proj_follow_wire::Config proj_follow_v2_stub{};
proj_follow_wire::Config editor_proj_follow_v2_config() noexcept {
    return proj_follow_v2_stub;
}
void editor_set_proj_follow_v2_config_for_test(const proj_follow_wire::Config* cfg) noexcept {
    proj_follow_v2_stub = cfg ? *cfg : proj_follow_wire::Config{};
}
static proj_follow_runtime::LiveTelemetry proj_follow_telemetry_stub{};
proj_follow_runtime::LiveTelemetry editor_proj_follow_telemetry() noexcept {
    return proj_follow_telemetry_stub;
}
void editor_set_proj_follow_telemetry_for_test(
    const proj_follow_runtime::LiveTelemetry* telem) noexcept {
    proj_follow_telemetry_stub = telem ? *telem : proj_follow_runtime::LiveTelemetry{};
}
static std::shared_ptr<const map_edit_wire::Config> map_edit_stub;
std::shared_ptr<const map_edit_wire::Config> editor_map_edit_snapshot() noexcept {
    return map_edit_stub;
}
void editor_set_map_edit_snapshot_for_test(
    std::shared_ptr<const map_edit_wire::Config> snap) noexcept {
    map_edit_stub = std::move(snap);
}
static std::shared_ptr<const actor_look_wire::Config> actor_look_stub;
std::shared_ptr<const actor_look_wire::Config> editor_actor_look_snapshot() noexcept {
    return actor_look_stub;
}
void editor_set_actor_look_for_test(
    std::shared_ptr<const actor_look_wire::Config> snap) noexcept {
    if (snap)
        actor_look_dx11::update_config(*snap);
    else
        actor_look_dx11::clear();
    actor_look_stub = std::move(snap);
}
static std::shared_ptr<const dxr_sun_wire::Config> dxr_sun_stub;
std::shared_ptr<const dxr_sun_wire::Config> editor_dxr_sun_snapshot() noexcept {
    return dxr_sun_stub;
}
void editor_set_dxr_sun_for_test(
    std::shared_ptr<const dxr_sun_wire::Config> snap) noexcept {
    if (snap)
        dxr_sun_dx11::update_config(*snap);
    else
        dxr_sun_dx11::clear();
    dxr_sun_stub = std::move(snap);
}
} // namespace dolly

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace preview_app {
static IDXGISwapChain* g_swap = nullptr;
static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static UINT g_resize_w = 0, g_resize_h = 0;

struct CameraHistoryState {
    std::vector<dolly::CameraPose> poses;
    std::vector<double> times;
    std::vector<std::uint32_t> eases;
    std::vector<std::int32_t> ticks;
    std::vector<dolly::speed_curve::Key> speed_keys;
    unsigned selected = 0;
};

struct PreviewState {
    dolly::EditorReplayEvents replay_events{};
    dolly::EditorRoster roster{};
    std::vector<dolly::CameraPose> cam_poses;
    std::vector<double> cam_times;
    std::vector<std::uint32_t> cam_eases;
    std::vector<std::int32_t> cam_ticks{40500, 41400, 42400, 43545, 44600};
    std::vector<CameraHistoryState> undo_stack;
    std::vector<CameraHistoryState> redo_stack;
    dolly::weather::Settings weather{};
    ::atmosphere::Settings atmosphere{};
    ::lens_rain::Controls lens_rain{};
    ::post_fx::Settings post_fx{};
    ::optical_dof::Settings odof{};
    ::optical_dof::KeyframeTrack odof_keys{};
    ::wave2::CameraExt w2_cam{};
    ::wave2::PostFxExt w2_pfx{};
    std::uint32_t weather_seq = 2;
    std::uint32_t atmo_seq = 2;
    std::uint32_t lens_seq = 2;
    std::uint32_t odof_seq = 2;
    std::uint32_t next_uid = 200;
    std::uint32_t next_fx_id = 10;
    std::uint32_t next_constraint_id = 1;
    double tick_accum = 0.0;
    bool initialized = false;
};
static PreviewState g_state;

static void publish_preview_weather_and_atmo() {
    static std::vector<unsigned char> mapping(dolly::kMappingBytes);
    g_state.weather_seq += 2;
    g_state.atmo_seq += 2;
    g_state.lens_seq += 2;
    const auto wwire =
        dolly::weather::encode(g_state.weather, g_state.weather_seq, "dl_midtown", 0);
    std::memcpy(mapping.data() + dolly::weather::kWireOffset, &wwire, sizeof(wwire));
    const auto awire = ::atmosphere::encode(g_state.atmosphere, g_state.atmo_seq);
    std::memcpy(mapping.data() + ::atmosphere::kWireOffset, &awire, sizeof(awire));
    const auto aext = ::atmosphere::encode_ext(g_state.atmosphere.sky_tint, g_state.atmo_seq);
    std::memcpy(mapping.data() + ::atmosphere::kWireExtOffset, &aext, sizeof(aext));
    ::lens_rain::WireExtras lwire{};
    std::memcpy(lwire.magic, ::lens_rain::kWireMagic, sizeof(lwire.magic));
    lwire.sequence = g_state.lens_seq;
    lwire.abi = ::lens_rain::kWireAbiExtras;
    lwire.flags = g_state.lens_rain.enabled ? ::lens_rain::kWireFlagEnabled : 0u;
    lwire.start_tick = 40320;
    lwire.amount = g_state.lens_rain.look.amount;
    lwire.size = g_state.lens_rain.look.size;
    lwire.slide = g_state.lens_rain.look.slide;
    lwire.trails = g_state.lens_rain.look.trails;
    lwire.refraction = g_state.lens_rain.look.refraction;
    lwire.softness = g_state.lens_rain.look.softness;
    lwire.motion_reaction = g_state.lens_rain.motion_reaction;
    lwire.wet_ground = g_state.lens_rain.wet_ground;
    std::memcpy(mapping.data() + ::lens_rain::kWireOffset, &lwire, sizeof(lwire));
    dolly::weather_runtime::poll_editor_block(mapping.data());
    dolly::lens_rain_runtime::poll_editor_block(mapping.data());
}

static void publish_preview_weather() { publish_preview_weather_and_atmo(); }
static void publish_preview_atmosphere() { publish_preview_weather_and_atmo(); }

static void publish_preview_optical_dof() {
    static std::vector<unsigned char> mapping(dolly::kMappingBytes);
    g_state.odof_seq += 2;
    ::optical_dof::Wire w{};
    std::memcpy(w.magic, ::optical_dof::kWireMagic, 8);
    w.sequence = g_state.odof_seq;
    w.abi = ::optical_dof::kWireAbi;
    w.flags = g_state.odof.flags;
    w.blades = g_state.odof.blades;
    w.aperture_fstop = g_state.odof.aperture_fstop;
    w.focal_length_mm = g_state.odof.focal_length_mm;
    w.focus_distance = g_state.odof.focus_distance;
    w.sensor_width_mm = g_state.odof.sensor_width_mm;
    w.max_coc_px = g_state.odof.max_coc_px;
    w.blade_rotation = g_state.odof.blade_rotation;
    w.anamorphic_squeeze = g_state.odof.anamorphic_squeeze;
    w.catseye_strength = g_state.odof.catseye_strength;
    w.bokeh_highlight_boost = g_state.odof.bokeh_highlight_boost;
    w.bokeh_threshold = g_state.odof.bokeh_threshold;
    w.near_bias = g_state.odof.near_bias;
    w.far_bias = g_state.odof.far_bias;
    w.pull_push_strength = g_state.odof.pull_push_strength;
    w.quality = g_state.odof.quality;
    std::memcpy(mapping.data() + ::optical_dof::kWireOffset, &w, sizeof(w));
    const auto kw = ::optical_dof::encode_keyframes(g_state.odof_keys, g_state.odof_seq);
    std::memcpy(mapping.data() + ::optical_dof::kKeyframesWireOffset, &kw, sizeof(kw));
    dolly::post_fx_runtime::poll_editor_block(mapping.data());
}

static void publish_preview_speed_timing(const std::vector<dolly::speed_curve::Key>& keys) {
    auto cfg = std::make_shared<::shot_timing::Config>();
    cfg->sequence = dolly::shot_timing_stub ? dolly::shot_timing_stub->sequence + 2u : 2u;
    cfg->shot_duration = std::max(0.5, snapshot.duration);
    cfg->keys = keys;
    std::sort(cfg->keys.begin(), cfg->keys.end(),
              [](const dolly::speed_curve::Key& a, const dolly::speed_curve::Key& b) {
                  return a.time < b.time;
              });
    dolly::speed_curve::Map m = cfg->map();
    cfg->out_duration = m.empty() ? cfg->shot_duration : m.out_duration();
    dolly::editor_set_shot_timing_snapshot_for_test(cfg);
}

static void sync_camera_history_flags() {
    snapshot.camera_count = unsigned(g_state.cam_poses.size());
    if (snapshot.camera_count > 0) {
        snapshot.selected_camera =
            std::min(snapshot.selected_camera, snapshot.camera_count - 1);
        snapshot.duration = g_state.cam_times.size() >= 2
                                ? std::max(0.1, g_state.cam_times.back() - g_state.cam_times.front())
                                : 0.0;
    } else {
        snapshot.selected_camera = 0;
        snapshot.duration = 0.0;
    }
}

static void push_camera_undo() {
    CameraHistoryState h;
    h.poses = g_state.cam_poses;
    h.times = g_state.cam_times;
    h.eases = g_state.cam_eases;
    h.ticks = g_state.cam_ticks;
    h.selected = snapshot.selected_camera;
    if (dolly::shot_timing_stub)
        h.speed_keys = dolly::shot_timing_stub->keys;
    g_state.undo_stack.push_back(std::move(h));
    if (g_state.undo_stack.size() > 64)
        g_state.undo_stack.erase(g_state.undo_stack.begin());
    g_state.redo_stack.clear();
}

static void publish_preview_curves() {
    static std::unique_ptr<SyntheticViewer> viewer;
    if (!viewer)
        viewer = std::make_unique<SyntheticViewer>();
    sync_camera_history_flags();
    const unsigned count = unsigned(g_state.cam_poses.size());
    if (count == 0) {
        std::vector<unsigned char> empty(dolly::kVisualizationHeaderBytes, 0);
        viewer->publish(empty);
        viewer->tick();
        return;
    }
    const unsigned selected = std::min(snapshot.selected_camera, count - 1);
    const double first_t = g_state.cam_times.front();
    const double last_t = g_state.cam_times.back();

    // Build real DLYPATH with kind 0 (Step), kind 1 (Linear), or kind 3 (2D Cubic Bezier ease).
    std::vector<unsigned char> path{'D', 'L', 'Y', 'P', 'A', 'T', 'H', 0};
    append_u32(path, 1); // abi
    append_u32(path, count > 1 ? count - 1 : 0);
    append_u32(path, 7);
    append_u32(path, 0);
    append_double(path, std::max(0.0, last_t - first_t));
    append_double(path, first_t);
    append_double(path, last_t);
    for (double v : g_state.cam_poses.front())
        append_double(path, v);
    for (double v : g_state.cam_poses.back())
        append_double(path, v);
    for (unsigned i = 1; i < count; ++i) {
        const double t0 = g_state.cam_times[i - 1];
        const double t1 = std::max(t0 + 1e-4, g_state.cam_times[i]);
        append_double(path, t0);
        append_double(path, t1);
        const std::uint32_t ew = (i - 1 < g_state.cam_eases.size()) ? g_state.cam_eases[i - 1] : 0u;
        const bool is_step = ew == (dolly::kCameraEasePreset | 2u);
        const bool is_linear = ew == (dolly::kCameraEasePreset | 0u);
        const std::uint32_t bez_word =
            (ew & 0xC0000000u) == dolly::kCameraEaseBezier
                ? ew
                : dolly::camera_ease_word(1.0 / 3.0, 0.0, 2.0 / 3.0, 1.0);
        for (unsigned ch = 0; ch < 7; ++ch) {
            if (is_step) {
                append_u32(path, 0);
                append_u32(path, ch >= 3 ? 1u : 0u);
                append_double(path, g_state.cam_poses[i - 1][ch]);
                append_double(path, g_state.cam_poses[i][ch]);
                append_double(path, 0.0);
                append_double(path, 0.0);
            } else if (is_linear) {
                append_u32(path, 1);
                append_u32(path, ch >= 3 ? 1u : 0u);
                append_double(path, g_state.cam_poses[i - 1][ch]);
                append_double(path, g_state.cam_poses[i][ch]);
                append_double(path, 0.0);
                append_double(path, 0.0);
            } else {
                append_u32(path, 3);
                append_u32(path, bez_word);
                append_double(path, g_state.cam_poses[i - 1][ch]);
                append_double(path, g_state.cam_poses[i][ch]);
                append_double(path, 0.0);
                append_double(path, 1.0);
            }
        }
    }

    // Build DLYVIS01 ABI 4 packet with full editable key metadata + ease words.
    std::vector<unsigned char> packet{'D', 'L', 'Y', 'V', 'I', 'S', '0', '1'};
    append_u32(packet, 2); // even sequence
    append_u32(packet, 4); // ABI 4 (poses + ease + tangents)
    append_u32(packet, 1); // enabled
    append_u32(packet, selected);
    append_u32(packet, count);
    append_u32(packet, static_cast<std::uint32_t>(path.size()));
    append_u32(packet, 128);
    append_u32(packet, 16);
    append_u32(packet, camera_revision_stub);
    append_u64(packet, 0x12345678abcdef01ULL);
    append_u32(packet, count * 136u);
    append_u32(packet, 3u); // unwrapped | smooth_position
    append_u32(packet, 0u);
    for (unsigned i = 0; i < count; ++i)
        append_double(packet, g_state.cam_times[i]);
    for (unsigned i = 0; i < count; ++i) {
        for (double v : g_state.cam_poses[i])
            append_double(packet, v);
        append_u32(packet, 0u); // source = 0 (editable free camera)
        append_u32(packet, i < g_state.cam_eases.size() ? g_state.cam_eases[i] : 0u);
        for (unsigned axis = 0; axis < 3; ++axis) {
            append_u32(packet, 0u); // Auto tangent mode
            append_u32(packet, 0u);
            append_double(packet, 0.0);
            append_double(packet, 0.0);
        }
    }
    packet.insert(packet.end(), path.begin(), path.end());
    viewer->publish(packet);
    viewer->tick();
}

static void build_preview_replay_events() {
    auto& ev = g_state.replay_events;
    std::memset(&ev, 0, sizeof(ev));
    std::memcpy(ev.magic, "DLYKILL1", 8);
    ev.sequence = 2;
    ev.abi = 1;
    ev.status = 2;
    ev.total_ticks = 146926;

    static constexpr const char* kNames[12]{
        "Kettle", "mossfern", "dr_paprika", "lowtide", "Juno", "BigSpoon",
        "nyx", "Tofu", "old_marv", "pixelmoth", "Sable", "grubby"};
    ev.player_count = 12;
    for (unsigned i = 0; i < 12; ++i) {
        ev.players[i].id = i + 1;
        std::snprintf(ev.players[i].name, sizeof(ev.players[i].name), "%s", kNames[i]);
    }
    auto& ros = g_state.roster;
    std::memset(&ros, 0, sizeof(ros));
    ros.count = 12;
    for (unsigned i = 0; i < 12; ++i) {
        ros.players[i].handle = 19464200u + i;
        ros.players[i].entity_index = 64u + i;
        std::snprintf(ros.players[i].model_path, sizeof(ros.players[i].model_path),
                      "models/heroes_staging/%s/%s.vmdl", i % 2 == 0 ? "haze" : "abrams",
                      i % 2 == 0 ? "haze" : "abrams");
    }

    // Realistic sorted kills & deaths with multi-kill fight clusters matching Kara's prototype.
    std::vector<dolly::ReplayKill> kills;
    auto push_s = [&](double sec, std::uint16_t k, std::uint16_t v) {
        const std::int32_t tk = std::clamp(std::int32_t(std::lround(sec * 64.0)), 64, 146800);
        kills.push_back({tk, k, v});
    };
    const double p2_kills[]{190.9, 410.1, 524.1, 549.5, 553.2, 642.0, 655.4, 668.2, 681.5,
                            721.3, 980.8, 1004.6, 1419.0, 1466.8, 1890.0, 1929.0};
    for (std::size_t i = 0; i < std::size(p2_kills); ++i)
        push_s(p2_kills[i], 2, std::uint16_t(7 + (i % 6)));
    const double p2_deaths[]{321.0, 594.8, 661.0, 688.4, 745.7, 1189.0, 1701.0, 2120.0};
    for (std::size_t i = 0; i < std::size(p2_deaths); ++i)
        push_s(p2_deaths[i], std::uint16_t(7 + (i % 6)), 2);
    const double fights[][2]{{521, 556}, {640, 672}, {703, 731}, {976, 1009},
                             {1449, 1478}, {1688, 1716}, {1883, 1925}};
    for (std::size_t fi = 0; fi < std::size(fights); ++fi) {
        for (int k = 0; k < 5; ++k) {
            const double t =
                fights[fi][0] + 2.0 + (fights[fi][1] - fights[fi][0] - 4.0) * (double(k) / 4.0);
            const std::uint16_t killer = std::uint16_t(1 + ((fi * 3 + k) % 6));
            const std::uint16_t victim = std::uint16_t(7 + ((fi * 2 + k) % 6));
            push_s(t, killer == 2 ? 3 : killer, victim);
        }
    }
    std::sort(kills.begin(), kills.end(),
              [](const dolly::ReplayKill& a, const dolly::ReplayKill& b) { return a.tick < b.tick; });
    ev.count = std::min<std::uint32_t>(std::uint32_t(kills.size()), dolly::kReplayKills);
    for (std::uint32_t i = 0; i < ev.count; ++i)
        ev.kills[i] = kills[i];
    std::snprintf(ev.message, sizeof(ev.message), "%u kills in this replay", ev.count);
}

static void cleanup_rtv() {
    if (g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
}
static void create_rtv() {
    ID3D11Texture2D* back = nullptr;
    if (g_swap && SUCCEEDED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back))) && back) {
        g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
        back->Release();
    }
}
static LRESULT CALLBACK preview_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp))
        return true;
    switch (msg) {
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            g_resize_w = LOWORD(lp);
            g_resize_h = HIWORD(lp);
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_KEYMENU)
            return 0;
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace preview_app

static void populate_kara_sample_data(bool stage_mode) {
    namespace ss = dolly::scene_sandbox;
    namespace sr = dolly::scene_sandbox_runtime;
    namespace an = dolly::anim;
    using namespace preview_app;

    snapshot = {};
    snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused = true;
    snapshot.manual_active = snapshot.attach_available = snapshot.follow_available = true;
    snapshot.dof_available = snapshot.citadel_dof_available = true;
    snapshot.dof = {0.0, 40.0, 120.0, 600.0, 1800.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    snapshot.citadel_dof_sensor = 35.0;
    snapshot.citadel_dof_focus = 320.0;
    snapshot.stage = stage_mode;
    snapshot.owner = dolly::EditorOwner::Panel;
    snapshot.camera_count = 5;
    snapshot.selected_camera = 2;
    snapshot.horizontal_fov = 90.0;
    snapshot.duration = 6.0;
    snapshot.playhead = 3.0;
    snapshot.tick = 42400;
    snapshot.speed = 400;
    snapshot.playback_speed = 1.0;
    snapshot.playback_rate = 60;
    snapshot.video_fps = 60;
    snapshot.video_bitrate_mbps = 20;
    snapshot.video_shutter_samples = 1;
    snapshot.video_shutter_angle = 180;
    snapshot.view_width = 1920;
    snapshot.view_height = 1080;
    snapshot.pose = {-300.0, -260.0, 170.0, 22.0, 38.0, 0.0, 16.0 / 9.0};
    std::snprintf(snapshot.shot_name, sizeof(snapshot.shot_name), "Midtown Preview Shot");
    std::snprintf(snapshot.message, sizeof(snapshot.message),
                  stage_mode ? "Stage ready (preview)." : "Replay ready (preview).");

    // Kara prototype's 5 cameras with overlapping multi-channel Position/Rotation/Framing curves.
    g_state.cam_poses = {
        {-420.0, 240.0, 40.0, -8.0, -40.0, 0.0, 1.78},
        {-180.0, 120.0, 150.0, -14.0, -12.0, 3.0, 1.78},
        {60.0, -60.0, 300.0, -22.0, 18.0, -4.0, 1.60},
        {210.0, -210.0, 190.0, -12.0, 44.0, 2.0, 1.60},
        {360.0, -150.0, 120.0, -6.0, 66.0, 0.0, 1.78},
    };
    g_state.cam_times = {0.0, 1.5, 3.0, 4.5, 6.0};
    g_state.cam_eases = {
        dolly::kCameraEasePreset | 1u,
        dolly::kCameraEasePreset | 1u,
        dolly::kCameraEasePreset | 1u,
        dolly::kCameraEasePreset | 1u,
        0u,
    };
    g_state.cam_ticks = {40500, 41400, 42400, 43545, 44600};
    g_state.undo_stack.clear();
    g_state.redo_stack.clear();
    curve_camera_rows_stub = true;
    dolly::cinema_stub = {};
    dolly::cinema_stub_published = true;
    g_state.w2_cam = {};
    g_state.w2_pfx = {};
    dolly::wave2_camera_stub = std::make_shared<::wave2::CameraExt>(g_state.w2_cam);
    dolly::wave2_post_fx_stub = std::make_shared<::wave2::PostFxExt>(g_state.w2_pfx);

    build_preview_replay_events();

    dolly::preview_replay_events_hook = [](dolly::EditorReplayEvents& out) -> bool {
        out = g_state.replay_events;
        return true;
    };
    dolly::preview_roster_hook = [](dolly::EditorRoster& out) -> bool {
        out = g_state.roster;
        return true;
    };
    dolly::preview_lite_info_hook = [](dolly::EditorLiteReplayInfo& out) -> bool {
        out = {};
        std::memcpy(out.magic, "DLYLITE1", 8);
        out.abi = 1;
        out.revision = camera_revision_stub;
        out.first = 0;
        out.count = std::min<std::uint32_t>(std::uint32_t(g_state.cam_ticks.size()), 32u);
        out.flags = 3u; // replay known + active
        out.start_tick = 3389;
        out.total_ticks = 146926;
        out.tick_rate = 64.0;
        for (unsigned i = 0; i < out.count; ++i)
            out.ticks[i] = g_state.cam_ticks[i];
        return true;
    };

    // Demo workspace: In/Out region (40320..44800), Resume 10:39, and 3 colored bookmarks.
    {
        auto ws = std::make_shared<demo_workspace_wire::Snapshot>();
        ws->sequence = 2;
        ws->revision = 2;
        ws->flags = demo_workspace_wire::kFlagAvailable | demo_workspace_wire::kFlagHasIn |
                    demo_workspace_wire::kFlagHasOut | demo_workspace_wire::kFlagResume |
                    demo_workspace_wire::kFlagRangeOk;
        ws->in_tick = 40320;
        ws->out_tick = 44800;
        ws->resume_tick = 40896;
        ws->range_ticks = ws->out_tick - ws->in_tick;
        for (unsigned i = 0; i < demo_workspace_wire::kKeyActions; ++i)
            ws->keys[i] = demo_workspace_wire::kDefaultKeys[i];
        ws->marker_count = 3;
        ws->markers[0].tick = 24200;
        ws->markers[0].color = 3; // green
        std::snprintf(ws->markers[0].label, sizeof(ws->markers[0].label), "Lane gank");
        ws->markers[1].tick = 41450;
        ws->markers[1].color = 0; // amber
        std::snprintf(ws->markers[1].label, sizeof(ws->markers[1].label), "Team fight");
        ws->markers[2].tick = 78400;
        ws->markers[2].color = 4; // lavender
        std::snprintf(ws->markers[2].label, sizeof(ws->markers[2].label), "Midboss");
        dolly::editor_set_demo_workspace_snapshot_for_test(ws);
    }

    // Weather, Atmosphere, Lens Rain, Post-FX, Curves, and Speed Curve.
    g_state.weather = dolly::weather::preset_settings(dolly::weather::Preset::RainStorm);
    g_state.weather.intensity = 0.45f;
    g_state.weather.wind_direction = 42.0f;
    g_state.atmosphere = {};
    g_state.atmosphere.fog_alpha = 0.25f;
    g_state.atmosphere.fog_start = 420.0f;
    g_state.atmosphere.fog_end = 4200.0f;
    g_state.lens_rain = {};
    g_state.lens_rain.enabled = false;
    g_state.lens_rain.look.amount = 0.45f;
    g_state.lens_rain.look.size = 1.0f;
    g_state.lens_rain.look.slide = 0.7f;
    g_state.lens_rain.look.trails = 0.4f;
    g_state.lens_rain.look.refraction = 0.6f;
    g_state.lens_rain.look.softness = 0.25f;
    g_state.lens_rain.motion_reaction = 0.35f;
    g_state.lens_rain.wet_ground = 0.2f;
    publish_preview_weather_and_atmo();

    g_state.post_fx = test_post_fx_active();
    publish_test_post_fx(g_state.post_fx);
    publish_preview_curves();
    publish_preview_speed_timing({
        {0.8, 1.0, dolly::speed_curve::kEaseSmooth},
        {2.0, 0.35, dolly::speed_curve::kEaseSmooth},
        {3.8, 0.35, dolly::speed_curve::kEaseSmooth},
        {5.0, 1.0, dolly::speed_curve::kEaseSmooth},
    });

    auto& sb = dolly::scene_sandbox_stub;
    std::memset(&sb, 0, sizeof(sb));
    {
        std::error_code ec;
        const auto cache_dir =
            std::filesystem::temp_directory_path(ec) / "dolly_kara_preview_cache";
        std::filesystem::create_directories(cache_dir, ec);
        const auto idx_path = cache_dir / "vpk_sounds.idx";
        std::ofstream out(idx_path, std::ios::binary | std::ios::trunc);
        if (out) {
            out << "DLYVSIDX\t2\tpreview\n"
                << "101\tVoicelines\thaze\tHaze\thaze_seven_convo01\t1\tHaze -> Seven (1)\tsounds/vo/haze/haze_match_start_haze_seven_convo01_01.vsnd\tYou draw too much attention, Seven. Try keeping the lightning in check.\n"
                << "102\tVoicelines\tseven\tSeven\thaze_seven_convo01\t2\tSeven -> Haze (2)\tsounds/vo/seven/seven_match_start_haze_seven_convo01_02.vsnd\tSubtlety is for people who can be stopped. Stay out of the arc.\n"
                << "103\tVoicelines\thaze\tHaze\thaze_seven_convo01\t3\tHaze -> Seven (3)\tsounds/vo/haze/haze_match_start_haze_seven_convo01_03.vsnd\tNoted. I'll clean up whatever you miss.\n"
                << "104\tVoicelines\thaze\tHaze\thaze_abrams_convo01\t1\tHaze -> Abrams (1)\tsounds/vo/haze/haze_match_start_haze_abrams_convo01_01.vsnd\tStill carrying that tome around Midtown, Detective?\n"
                << "105\tVoicelines\tabrams\tAbrams\thaze_abrams_convo01\t2\tAbrams -> Haze (2)\tsounds/vo/abrams/abrams_match_start_haze_abrams_convo01_02.vsnd\tIt's saved my neck twice today. Watch the flank.\n"
                << "106\tVoicelines\tivy\tIvy\tivy_kelvin_convo01\t1\tIvy -> Kelvin (1)\tsounds/vo/ivy/ivy_match_start_ivy_kelvin_convo01_01.vsnd\tReady to freeze the lane, Kelvin? I've got the rooftops!\n"
                << "107\tVoicelines\tkelvin\tKelvin\tivy_kelvin_convo01\t2\tKelvin -> Ivy (2)\tsounds/vo/kelvin/kelvin_match_start_ivy_kelvin_convo01_02.vsnd\tAlways ready, my friend. Lead the way!\n"
                << "108\tVoicelines\tlash\tLash\tlash_bebop_convo01\t1\tLash -> Bebop (1)\tsounds/vo/lash/lash_match_start_lash_bebop_convo01_01.vsnd\tTry not to embarrass yourself out there, scrap heap.\n"
                << "109\tVoicelines\tbebop\tBebop\tlash_bebop_convo01\t2\tBebop -> Lash (2)\tsounds/vo/bebop/bebop_match_start_lash_bebop_convo01_02.vsnd\tKeep talking, mate. My uppercut's got your name on it.\n"
                << "201\tAbilities\thaze\tHaze\t\t0\tsmoke_bomb_cast\tsounds/abilities/haze/smoke_bomb_cast.vsnd\t\n"
                << "202\tAbilities\thaze\tHaze\t\t0\tbullet_dance_loop\tsounds/abilities/haze/bullet_dance_loop.vsnd\t\n"
                << "203\tAbilities\tseven\tSeven\t\t0\tstorm_cloud_activate\tsounds/abilities/seven/storm_cloud_activate.vsnd\t\n"
                << "204\tAbilities\tkelvin\tKelvin\t\t0\tice_beam_channel\tsounds/abilities/kelvin/ice_beam_channel.vsnd\t\n"
                << "301\tWeapons\thaze\tHaze\t\t0\thaze_smg_burst\tsounds/weapons/haze/haze_smg_burst.vsnd\t\n"
                << "302\tWeapons\tabrams\tAbrams\t\t0\tabrams_shotgun_fire\tsounds/weapons/abrams/abrams_shotgun_fire.vsnd\t\n";
        }
        const std::string dir_utf8 = cache_dir.u8string();
        std::snprintf(sb.cache_dir.data(), sb.cache_dir.size(), "%s", dir_utf8.c_str());
    }
    sb.sequence = 12;
    sb.flags = ss::kHeaderActive;
    sb.count = 4;
    sb.selected = 1; // Haze selected by default so Rig/Pose/Clips are populated immediately
    auto& crate = sb.items[0];
    crate.uid = 101;
    crate.flags = ss::kRowVisible | ss::kRowShadows;
    crate.library_index = ss::kStockPropIndex;
    crate.position[0] = -80.f;
    crate.position[1] = 60.f;
    crate.position[2] = 24.f;
    crate.scale = 1.0f;
    std::snprintf(crate.name, sizeof(crate.name), "Citi Crate 01");
    std::snprintf(crate.model, sizeof(crate.model), "models/props_street/citi_crate_01.vmdl");
    std::snprintf(crate.wire_model, sizeof(crate.wire_model),
                  "models/props_street/citi_crate_01.vmdl_c");
    auto& hero = sb.items[1];
    hero = crate;
    hero.uid = 102;
    hero.flags |= ss::kRowRig;
    hero.position[0] = 20.f;
    hero.position[1] = 0.f;
    hero.position[2] = 0.f;
    hero.angles[1] = 180.f;
    std::snprintf(hero.name, sizeof(hero.name), "Haze");
    std::snprintf(hero.model, sizeof(hero.model), "models/heroes_staging/haze/haze.vmdl");
    std::snprintf(hero.wire_model, sizeof(hero.wire_model),
                  "models/heroes_staging/haze/haze.vmdl_c");
    install_haze_rig(hero);

    auto& abrams = sb.items[2];
    abrams = hero;
    abrams.uid = 103;
    abrams.position[0] = 130.f;
    abrams.position[1] = 85.f;
    abrams.position[2] = 0.f;
    abrams.angles[1] = -145.f;
    std::snprintf(abrams.name, sizeof(abrams.name), "Abrams");
    std::snprintf(abrams.model, sizeof(abrams.model), "models/heroes_staging/atlas/atlas.vmdl");
    std::snprintf(abrams.wire_model, sizeof(abrams.wire_model),
                  "models/heroes_staging/atlas/atlas.vmdl_c");

    auto& spot = sb.items[3];
    std::memset(&spot, 0, sizeof(spot));
    spot.uid = 104;
    spot.is_light = true;
    spot.light_type = ss::kWireSpot;
    spot.flags = ss::kRowVisible | ss::kRowShadows;
    spot.position[0] = -40.f;
    spot.position[1] = -110.f;
    spot.position[2] = 150.f;
    spot.angles[0] = 42.f;
    spot.angles[1] = 65.f;
    spot.scale = 1.0f;
    spot.color[0] = 1.0f;
    spot.color[1] = 0.88f;
    spot.color[2] = 0.72f;
    spot.intensity = 2.4f;
    spot.radius = 480.f;
    spot.inner_cone = 24.f;
    spot.outer_cone = 48.f;
    std::snprintf(spot.name, sizeof(spot.name), "Key Spot");

    // Sample clips & Anim timeline strips + Pose/Move keys + Stage FX cue + Camera cuts.
    {
        auto catalog = std::make_shared<sr::ClipCatalog>();
        catalog->model = hero.model;
        catalog->ready = true;
        sr::ClipRow c1{}, c2{}, c3{}, c4{};
        c1.id = 0x1001; c1.name = "Item Run N"; c1.duration = 0.6f; c1.frames = 19; c1.looping = true; c1.category = 2;
        c2.id = 0x1002; c2.name = "Melee Light A"; c2.duration = 0.67f; c2.frames = 21; c2.category = 4;
        c3.id = 0x1003; c3.name = "Idle Combat"; c3.duration = 2.10f; c3.frames = 64; c3.looping = true; c3.category = 1;
        c4.id = 0x1004; c4.name = "Smoke Bomb Cast"; c4.duration = 1.15f; c4.frames = 35; c4.category = 5;
        catalog->rows = {c1, c2, c3, c4};
        catalog->own_count = 4;
        sr::clip_catalog_stub = catalog;
    }
    auto timeline = std::make_shared<an::Timeline>();
    timeline->sequence = 2;
    timeline->duration = 6.0f;
    timeline->playhead = 1.45f;
    timeline->loop = true;
    an::Strip run{};
    run.uid = hero.uid;
    run.clip_id = 0x1001;
    run.start = 0.0f;
    run.length = 1.6f;
    an::Strip melee = run;
    melee.clip_id = 0x1002;
    melee.start = 1.45f;
    melee.length = 1.8f;
    melee.loop = false;
    timeline->strips = {run, melee};
    an::PoseKey pk0{}, pk1{};
    pk0.uid = hero.uid; pk0.time = 0.4f;
    pk1.uid = hero.uid; pk1.time = 2.2f;
    timeline->poses = {pk0, pk1};
    an::MoveKey mk0{}, mk1{}, mk2{};
    mk0.uid = hero.uid; mk0.time = 0.0f; mk0.position[0] = 20.f; mk0.position[1] = 0.f; mk0.scale = 1.f;
    mk1.uid = hero.uid; mk1.time = 2.6f; mk1.position[0] = 95.f; mk1.position[1] = 20.f; mk1.scale = 1.f;
    mk2.uid = hero.uid; mk2.time = 5.2f; mk2.position[0] = 160.f; mk2.position[1] = -30.f; mk2.scale = 1.f;
    timeline->moves = {mk0, mk1, mk2};
    dolly::anim_timeline_stub = timeline;
    sr::anim_clock_stub = {};
    sr::anim_clock_stub.active = true;
    sr::anim_clock_stub.playing = false;
    sr::anim_clock_stub.running = false;
    sr::anim_clock_stub.duration = 6.0f;
    sr::anim_clock_stub.loop = true;
    sr::anim_clock_stub.time = 1.45;

    // Sample Stage FX cue ("Smoke bomb") matching Kara's Anim prototype.
    {
        auto fx = std::make_shared<dolly::stage_fx::Config>();
        fx->sequence = 2;
        fx->count = 1;
        auto& cue = fx->cues[0];
        cue.id = 1;
        cue.uid = hero.uid;
        cue.anchor = dolly::stage_fx::Anchor::Origin;
        cue.start = 1.75f;
        cue.duration = 1.65f;
        cue.scale = 1.0f;
        std::snprintf(cue.path, sizeof(cue.path),
                      "particles/abilities/haze/haze_smoke_bomb.vpcf");
        dolly::stage_fx_stub = fx;
    }

    // Multi-camera cuts stub (starts with Cam A covering the 6s timeline).
    {
        auto cuts = std::make_shared<dolly::camera_cuts::Config>();
        cuts->sequence = 2;
        cuts->active = 0;
        cuts->camera_mask = 1u;
        cuts->keys[0] = 5;
        std::snprintf(cuts->names[0], sizeof(cuts->names[0]), "Cam A");
        cuts->cuts = {{0u, 0.0f, 6.0f}};
        dolly::camera_cuts_stub = cuts;
    }

    dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(stage_mode));

    // Sample Multi-Bus Audio (Music + Voice + SFX + Face).
    auto aud = std::make_shared<dolly::EditorAnimAudioConfig>();
    std::memset(aud.get(), 0, sizeof(*aud));
    std::memcpy(aud->magic, "DLYAUD01", 8);
    aud->sequence = 2;
    aud->abi = 1;
    aud->flags = dolly::kAnimAudioHasAudio | dolly::kAnimAudioHasFaceBar |
                 dolly::kAnimAudioIncludeExport;
    aud->duration_s = 6.0f;
    aud->bpm = 120.0f;
    aud->peak_count = 180;
    aud->face_peak_count = 90;
    std::snprintf(aud->name, sizeof(aud->name), "midtown_score.wav");
    auto hash01 = [](unsigned n) -> float {
        n = (n ^ 61u) ^ (n >> 16);
        n *= 9u;
        n = n ^ (n >> 4);
        n *= 0x27d4eb2du;
        n = n ^ (n >> 15);
        return float(n & 0xFFFFu) / 65535.0f;
    };
    for (std::uint16_t i = 0; i < aud->peak_count; ++i) {
        const float t_s = (float(i) / float(aud->peak_count)) * aud->duration_s;
        const float beat_phase = std::fmod(t_s * 2.0f, 1.0f);
        const float kick = std::exp(-beat_phase * 7.5f) * 0.55f;
        const float snare_phase = std::fmod(t_s * 1.0f + 0.5f, 1.0f);
        const float snare = std::exp(-snare_phase * 11.0f) * 0.45f;
        const float body =
            0.24f + 0.34f * hash01(i * 17u + 3u) + 0.16f * hash01(i * 31u + 9u);
        const float phrase = 0.72f + 0.28f * std::sin(t_s * 1.15f);
        const float v = std::clamp((body + kick + snare) * phrase, 0.08f, 0.96f);
        aud->peaks[i] = std::uint8_t(v * 250.f);
    }
    for (std::uint16_t i = 0; i < aud->face_peak_count; ++i) {
        const float t_s = (float(i) / float(aud->face_peak_count)) * aud->duration_s;
        float v = 0.03f;
        if (t_s >= 0.88f && t_s <= 2.68f) {
            const float u = (t_s - 0.88f) / 1.80f;
            const float syl = std::max({
                std::exp(-std::pow((u - 0.14f) / 0.09f, 2.0f)) * 0.90f,
                std::exp(-std::pow((u - 0.38f) / 0.10f, 2.0f)) * 0.72f,
                std::exp(-std::pow((u - 0.64f) / 0.11f, 2.0f)) * 0.95f,
                std::exp(-std::pow((u - 0.86f) / 0.09f, 2.0f)) * 0.68f,
            });
            v = std::clamp(syl * (0.75f + 0.25f * hash01(i * 13u + 5u)), 0.04f, 0.95f);
        }
        aud->face_peaks[i] = std::uint8_t(v * 235.f);
    }
    dolly::anim_audio_stub = aud;

    auto bus = std::make_shared<dolly::EditorAnimBusConfig>();
    std::memset(bus.get(), 0, sizeof(*bus));
    std::memcpy(bus->magic, "DLYBUS01", 8);
    bus->sequence = 2;
    bus->abi = 1;
    bus->flags = dolly::kAnimBusAutoDuck | dolly::kAnimBusExportStems;
    bus->duck_amount_db = -8.0f;
    bus->clip_count = 2;
    auto& voice = bus->clips[0];
    voice.bus = 0;
    voice.clip_id = 1;
    voice.start_s = 0.85f;
    voice.duration_s = 1.9f;
    std::snprintf(voice.label, sizeof(voice.label), "Haze: Stay in the shadows");
    for (std::size_t i = 0; i < dolly::kAnimBusPeaks; ++i) {
        const float u = float(i) / float(dolly::kAnimBusPeaks - 1);
        const float syl = std::max({
            std::exp(-std::pow((u - 0.14f) / 0.09f, 2.0f)) * 0.95f,
            std::exp(-std::pow((u - 0.38f) / 0.10f, 2.0f)) * 0.78f,
            std::exp(-std::pow((u - 0.64f) / 0.11f, 2.0f)) * 0.98f,
            std::exp(-std::pow((u - 0.86f) / 0.09f, 2.0f)) * 0.72f,
        });
        const float tex = 0.45f + 0.55f * hash01(unsigned(i) * 23u + 7u);
        voice.peaks[i] = std::uint8_t(std::clamp(0.06f + syl * tex, 0.05f, 0.96f) * 245.f);
    }
    auto& sfx = bus->clips[1];
    sfx.bus = 1;
    sfx.clip_id = 2;
    sfx.start_s = 1.55f;
    sfx.duration_s = 0.95f;
    std::snprintf(sfx.label, sizeof(sfx.label), "smoke_bomb_cast");
    for (std::size_t i = 0; i < dolly::kAnimBusPeaks; ++i) {
        const float u = float(i) / float(dolly::kAnimBusPeaks - 1);
        const float pop = std::exp(-std::pow((u - 0.06f) / 0.06f, 2.0f)) * 0.95f;
        const float burst = std::exp(-std::pow((u - 0.36f) / 0.24f, 2.0f)) * 0.72f;
        const float hiss =
            (1.0f - u * 0.75f) * (0.28f + 0.48f * hash01(unsigned(i) * 41u + 11u));
        const float v = std::clamp(
            std::max(pop, burst * (0.6f + 0.4f * hash01(unsigned(i) * 19u)) + hiss * 0.5f),
            0.10f, 0.96f);
        sfx.peaks[i] = std::uint8_t(v * 245.f);
    }
    dolly::anim_bus_stub = bus;

    // Wave D1 + C8-1 + Interactive Map Editing sample state.
    {
        dolly::phys_shake_wire::Config ps{};
        ps.sequence = 2u;
        ps.enabled = true;
        ps.match_fov = true;
        ps.physical_mode = true;
        ps.amount = 1.0;
        ps.sway = 0.65;
        ps.hands = 0.55;
        ps.breathing = 0.35;
        ps.steps = 0.15;
        ps.roll = 0.35;
        ps.weight_kg = 2.5;
        ps.momentum = 0.30;
        ps.seed = 1u;
        ps.knock_count = 2u;
        ps.knocks[0] = {1.25, 1.0, 0.45, dolly::phys_shake_wire::KnockKind::Rattle, 1u};
        ps.knocks[1] = {3.40, 1.35, 0.55, dolly::phys_shake_wire::KnockKind::Jolt, 2u};
        dolly::editor_set_phys_shake_config_for_test(&ps);
        dolly::cinema_stub.shake = dolly::cinema::Shake::Handheld;
    }
    {
        dolly::pov_smooth_wire::Config pov{};
        pov.sequence = 2u;
        pov.enabled = true;
        pov.lookahead_ready = true;
        pov.use_sidecar = true;
        pov.shot_lock = true;
        pov.amount = 0.55f;
        pov.lookahead_ms = 140.0f;
        pov.small_jitter = 0.50f;
        pov.flick_guard = 0.50f;
        pov.shot_strength = 0.80f;
        pov.steps = 0.25f;
        pov.landing = 0.25f;
        pov.lean = 0.10f;
        pov.limit_deg = 25.0f;
        pov.sample_count = 360u;
        dolly::editor_set_pov_smooth_config_for_test(&pov);
    }
    {
        dolly::proj_follow_wire::Config prj{};
        prj.sequence = 2u;
        prj.slot_mask = dolly::proj_follow_wire::kSlotAll;
        prj.particle_fallback = true;
        prj.attach_aiming = false;
        prj.aiming_zoom_game = true;
        prj.invert_map = false;
        prj.blend_in_s = 0.25f;
        prj.blend_out_s = 0.35f;
        prj.hold_s = 0.50f;
        prj.aiming_fov = 0.0f;
        prj.aiming_offset[0] = 18.0f;
        prj.aiming_offset[1] = 12.0f;
        prj.aiming_offset[2] = 4.0f;
        prj.aiming_blend_s = 0.18f;
        dolly::editor_set_proj_follow_v2_config_for_test(&prj);
    }
    {
        auto map_cfg = std::make_shared<dolly::map_edit_wire::Config>();
        map_cfg->sequence = 2u;
        map_cfg->piece_pick_mode = false;
        map_cfg->lamp_pick_mode = false;
        map_cfg->gizmo_enabled = true;
        map_cfg->count = 4u;
        map_cfg->selected_index = 0;

        auto& r0 = map_cfg->rows[0];
        r0.uid = 1u;
        r0.kind = dolly::map_edit_wire::kKindPiece;
        r0.transformed = true;
        r0.selected = true;
        r0.orig_pos[0] = -110.f; r0.orig_pos[1] = 120.f; r0.orig_pos[2] = 48.f;
        r0.orig_size[0] = 84.f; r0.orig_size[1] = 36.f; r0.orig_size[2] = 96.f;
        r0.pos[0] = -92.f; r0.pos[1] = 134.f; r0.pos[2] = 48.f;
        r0.angles[1] = 12.f;
        r0.scale = 1.0f;
        r0.piece_key = dolly::map_edit_wire::make_piece_key(r0.kind, r0.orig_pos, r0.orig_size);
        std::snprintf(r0.label, sizeof(r0.label), "Archway 01");

        auto& r1 = map_cfg->rows[1];
        r1.uid = 2u;
        r1.kind = dolly::map_edit_wire::kKindPiece;
        r1.hidden = true;
        r1.orig_pos[0] = 80.f; r1.orig_pos[1] = -90.f; r1.orig_pos[2] = 22.f;
        r1.orig_size[0] = 34.f; r1.orig_size[1] = 34.f; r1.orig_size[2] = 44.f;
        r1.pos[0] = 80.f; r1.pos[1] = -90.f; r1.pos[2] = 22.f;
        r1.scale = 1.0f;
        r1.piece_key = dolly::map_edit_wire::make_piece_key(r1.kind, r1.orig_pos, r1.orig_size);
        std::snprintf(r1.label, sizeof(r1.label), "Street Bin");

        auto& r2 = map_cfg->rows[2];
        r2.uid = 3u;
        r2.kind = dolly::map_edit_wire::kKindLamp;
        r2.hidden = true;
        r2.orig_pos[0] = -140.f; r2.orig_pos[1] = 160.f; r2.orig_pos[2] = 180.f;
        r2.orig_size[0] = 256.f; r2.orig_size[1] = 256.f; r2.orig_size[2] = 256.f;
        r2.pos[0] = -140.f; r2.pos[1] = 160.f; r2.pos[2] = 180.f;
        r2.scale = 1.0f;
        r2.piece_key = dolly::map_edit_wire::make_piece_key(r2.kind, r2.orig_pos, r2.orig_size);
        std::snprintf(r2.label, sizeof(r2.label), "Lamp 1");

        auto& r3 = map_cfg->rows[3];
        r3.uid = 4u;
        r3.kind = dolly::map_edit_wire::kKindLamp;
        r3.hidden = true;
        r3.orig_pos[0] = 120.f; r3.orig_pos[1] = 110.f; r3.orig_pos[2] = 175.f;
        r3.orig_size[0] = 256.f; r3.orig_size[1] = 256.f; r3.orig_size[2] = 256.f;
        r3.pos[0] = 120.f; r3.pos[1] = 110.f; r3.pos[2] = 175.f;
        r3.scale = 1.0f;
        r3.piece_key = dolly::map_edit_wire::make_piece_key(r3.kind, r3.orig_pos, r3.orig_size);
        std::snprintf(r3.label, sizeof(r3.label), "Lamp 2");

        dolly::editor_set_map_edit_snapshot_for_test(map_cfg);
        dolly::map_edit_runtime::reset_for_test();
        const float lamp_p0[3]{-140.f, 160.f, 180.f};
        const float lamp_p1[3]{120.f, 110.f, 175.f};
        const float lamp_p2[3]{20.f, -140.f, 165.f};
        dolly::map_edit_runtime::observe_lamp_entity(0x1001u, lamp_p0, 256.f, nullptr, nullptr, 1u);
        dolly::map_edit_runtime::observe_lamp_entity(0x1002u, lamp_p1, 256.f, nullptr, nullptr, 1u);
        dolly::map_edit_runtime::observe_lamp_entity(0x1003u, lamp_p2, 256.f, nullptr, nullptr, 1u);
    }
    g_state.initialized = true;
}

static void install_kara_preview_handlers(dolly::OverlayPanel& panel) {
    using namespace preview_app;
    using A = dolly::EditorAction;

    dolly::preview_pip_jump_hook = [](const dolly::CameraPose& pose) { snapshot.pose = pose; };
    dolly::preview_framing_hook = [](double factor) {
        snapshot.horizontal_fov = std::clamp(snapshot.horizontal_fov / factor, 20.0, 140.0);
    };
    dolly::preview_action_hook = [&panel](A action, double value, const dolly::CameraPose* pose) {
        auto ws_mut = [&]() -> std::shared_ptr<demo_workspace_wire::Snapshot> {
            auto cur = dolly::editor_demo_workspace_snapshot();
            auto next = cur ? std::make_shared<demo_workspace_wire::Snapshot>(*cur)
                            : std::make_shared<demo_workspace_wire::Snapshot>();
            next->sequence += 2;
            next->revision += 1;
            return next;
        };
        auto commit_ws = [&](std::shared_ptr<demo_workspace_wire::Snapshot> ws) {
            dolly::editor_set_demo_workspace_snapshot_for_test(std::move(ws));
        };
        auto select_cam = [&](unsigned idx, bool seek_tick) {
            if (g_state.cam_poses.empty())
                return;
            const unsigned clamped = std::min(idx, unsigned(g_state.cam_poses.size() - 1));
            snapshot.selected_camera = clamped;
            snapshot.pose = g_state.cam_poses[clamped];
            snapshot.playhead = g_state.cam_times[clamped];
            if (seek_tick && clamped < g_state.cam_ticks.size())
                snapshot.tick = g_state.cam_ticks[clamped];
            publish_preview_curves();
        };

        switch (action) {
        case A::PlayPause:
            snapshot.paused = !snapshot.paused;
            break;
        case A::StepReplayTicks:
            snapshot.tick = std::clamp<std::int64_t>(
                snapshot.tick + std::int64_t(std::llround(value)), 0, 146926);
            break;
        case A::SeekReplayTick:
            snapshot.tick = std::clamp<std::int64_t>(std::int64_t(std::llround(value)), 0, 146926);
            break;
        case A::SeekShot:
            snapshot.playhead = std::clamp(value, 0.0, std::max(0.1, snapshot.duration));
            if (dolly::anim_timeline_stub) {
                auto next = std::make_shared<dolly::anim::Timeline>(*dolly::anim_timeline_stub);
                next->sequence += 2;
                next->playhead = float(std::clamp(value, 0.0, double(next->duration)));
                dolly::scene_sandbox_runtime::anim_clock_stub.time = next->playhead;
                dolly::anim_timeline_stub = next;
            }
            break;
        case A::SetPlaybackSpeed:
            snapshot.playback_speed = std::clamp(value, 0.05, 4.0);
            break;
        case A::SetPlaybackRate:
            snapshot.playback_rate = unsigned(std::clamp(int(std::lround(value)), 15, 240));
            break;
        case A::SetSpeed:
            snapshot.speed = std::clamp(value, 10.0, 4000.0);
            break;
        case A::SetPauseAfterCapture:
            snapshot.pause_after_capture = (value >= 0.5);
            break;
        case A::SetCameraInterpolation:
            snapshot.camera_interpolation =
                std::uint32_t(std::clamp(int(std::lround(value)), 0, 3));
            break;
        case A::SelectCamera:
            select_cam(unsigned(std::max(0.0, value)), true);
            break;
        case A::SelectCurveCamera:
            select_cam(unsigned(std::max(0.0, value)), false);
            break;
        case A::SeekCamera:
        case A::ViewCamera:
            select_cam(unsigned(std::max(0.0, value)), true);
            break;
        case A::PreviousView:
            if (!g_state.cam_poses.empty()) {
                const unsigned n = unsigned(g_state.cam_poses.size());
                select_cam((snapshot.selected_camera + n - 1) % n, true);
            }
            break;
        case A::NextView:
            if (!g_state.cam_poses.empty()) {
                const unsigned n = unsigned(g_state.cam_poses.size());
                select_cam((snapshot.selected_camera + 1) % n, true);
            }
            break;
        case A::LevelView:
            snapshot.pose[5] = 0.0;
            break;
        case A::Capture:
            if (g_state.cam_poses.size() < 32) {
                push_camera_undo();
                const double t_new = g_state.cam_times.empty() ? 0.0 : g_state.cam_times.back() + 1.5;
                g_state.cam_poses.push_back(snapshot.pose);
                g_state.cam_times.push_back(t_new);
                g_state.cam_eases.push_back(dolly::kCameraEasePreset | 1u);
                g_state.cam_ticks.push_back(std::int32_t(snapshot.tick));
                snapshot.selected_camera = unsigned(g_state.cam_poses.size() - 1);
                camera_revision_stub += 2;
                publish_preview_curves();
            }
            break;
        case A::Replace:
            if (snapshot.selected_camera < g_state.cam_poses.size()) {
                push_camera_undo();
                g_state.cam_poses[snapshot.selected_camera] = snapshot.pose;
                camera_revision_stub += 2;
                publish_preview_curves();
            }
            break;
        case A::ReplaceTime:
            if (snapshot.selected_camera < g_state.cam_poses.size()) {
                push_camera_undo();
                g_state.cam_poses[snapshot.selected_camera] = snapshot.pose;
                if (snapshot.selected_camera < g_state.cam_ticks.size())
                    g_state.cam_ticks[snapshot.selected_camera] = std::int32_t(snapshot.tick);
                camera_revision_stub += 2;
                publish_preview_curves();
            }
            break;
        case A::DeleteCamera: {
            const std::size_t idx = std::size_t(std::max(0.0, value));
            if (idx < g_state.cam_poses.size()) {
                push_camera_undo();
                g_state.cam_poses.erase(g_state.cam_poses.begin() + std::ptrdiff_t(idx));
                g_state.cam_times.erase(g_state.cam_times.begin() + std::ptrdiff_t(idx));
                g_state.cam_eases.erase(g_state.cam_eases.begin() + std::ptrdiff_t(idx));
                if (idx < g_state.cam_ticks.size())
                    g_state.cam_ticks.erase(g_state.cam_ticks.begin() + std::ptrdiff_t(idx));
                camera_revision_stub += 2;
                publish_preview_curves();
            }
            break;
        }
        case A::ClearCameraPath:
        case A::ResetCameraPath:
            if (!g_state.cam_poses.empty()) {
                push_camera_undo();
                g_state.cam_poses.clear();
                g_state.cam_times.clear();
                g_state.cam_eases.clear();
                g_state.cam_ticks.clear();
                camera_revision_stub += 2;
                publish_preview_curves();
            }
            break;
        case A::SetCameraCurveValue:
            if (pose) {
                const std::size_t idx = std::size_t(std::max(0.0, value));
                const int ch = int(std::lround((*pose)[1]));
                if (idx < g_state.cam_poses.size() && ch >= 0 && ch < 7 && std::isfinite((*pose)[2])) {
                    push_camera_undo();
                    g_state.cam_poses[idx][std::size_t(ch)] = (*pose)[2];
                    if (idx == snapshot.selected_camera)
                        snapshot.pose = g_state.cam_poses[idx];
                    camera_revision_stub += 2;
                    publish_preview_curves();
                }
            }
            break;
        case A::PreviewCameraCurveValue:
            // Curve editor already applies live_sample_delta smoothly every frame during drag;
            // mutating g_state.cam_poses here would double-apply the delta and break RMB cancel.
            break;
        case A::SetCameraEase:
            if (pose) {
                const std::size_t idx = std::size_t(std::max(0.0, value));
                const std::uint32_t word = std::uint32_t((*pose)[2]);
                if (idx < g_state.cam_eases.size() && dolly::valid_camera_ease_word(word)) {
                    push_camera_undo();
                    g_state.cam_eases[idx] = word;
                    camera_revision_stub += 2;
                    publish_preview_curves();
                }
            }
            break;
        case A::SetCameraTime:
            if (pose) {
                const std::size_t idx = std::size_t(std::max(0.0, value));
                if (idx < g_state.cam_times.size() && std::isfinite((*pose)[1])) {
                    push_camera_undo();
                    const double lo = idx > 0 ? g_state.cam_times[idx - 1] + 0.05 : 0.0;
                    const double hi =
                        idx + 1 < g_state.cam_times.size() ? g_state.cam_times[idx + 1] - 0.05 : 300.0;
                    g_state.cam_times[idx] = std::clamp((*pose)[1], lo, std::max(lo, hi));
                    camera_revision_stub += 2;
                    publish_preview_curves();
                }
            }
            break;
        case A::SetCameraRoll:
            if (pose) {
                const std::size_t idx = std::size_t(std::max(0.0, value));
                if (idx < g_state.cam_poses.size() && std::isfinite((*pose)[1])) {
                    push_camera_undo();
                    g_state.cam_poses[idx][5] = std::clamp((*pose)[1], -180.0, 180.0);
                    camera_revision_stub += 2;
                    publish_preview_curves();
                }
            }
            break;
        case A::ApplyCameraRig:
            if (pose) {
                push_camera_undo();
                const int rig_type = int((*pose)[0]);
                const double dur = std::clamp((*pose)[2], 0.5, 60.0);
                const double rad = std::clamp((*pose)[3], 20.0, 2000.0);
                const double sweep = std::clamp((*pose)[4], -720.0, 720.0);
                const double lift = std::clamp((*pose)[5], -1000.0, 1000.0);
                const unsigned n = 5;
                g_state.cam_poses.clear();
                g_state.cam_times.clear();
                g_state.cam_eases.clear();
                g_state.cam_ticks.clear();
                for (unsigned i = 0; i < n; ++i) {
                    const double u = double(i) / double(n - 1);
                    const double ang = (u * sweep) * 0.0174532925;
                    dolly::CameraPose cp = snapshot.pose;
                    if (rig_type == 1) {
                        cp[0] = -rad * 0.5 + rad * u;
                        cp[2] += lift * u;
                    } else {
                        cp[0] = std::cos(ang) * rad;
                        cp[1] = std::sin(ang) * rad;
                        cp[2] = 140.0 + lift * u;
                        cp[4] = std::fmod(u * sweep + 180.0, 360.0) - 180.0;
                    }
                    g_state.cam_poses.push_back(cp);
                    g_state.cam_times.push_back(u * dur);
                    g_state.cam_eases.push_back(dolly::kCameraEasePreset | 1u);
                    g_state.cam_ticks.push_back(std::int32_t(40500 + u * 4100));
                }
                snapshot.selected_camera = 0;
                camera_revision_stub += 2;
                publish_preview_curves();
            }
            break;
        case A::UndoShot:
            if (!g_state.undo_stack.empty()) {
                CameraHistoryState cur;
                cur.poses = g_state.cam_poses;
                cur.times = g_state.cam_times;
                cur.eases = g_state.cam_eases;
                cur.ticks = g_state.cam_ticks;
                cur.selected = snapshot.selected_camera;
                if (dolly::shot_timing_stub)
                    cur.speed_keys = dolly::shot_timing_stub->keys;
                g_state.redo_stack.push_back(std::move(cur));
                const auto prev = std::move(g_state.undo_stack.back());
                g_state.undo_stack.pop_back();
                g_state.cam_poses = prev.poses;
                g_state.cam_times = prev.times;
                g_state.cam_eases = prev.eases;
                g_state.cam_ticks = prev.ticks;
                snapshot.selected_camera = prev.selected;
                camera_revision_stub += 2;
                publish_preview_curves();
                publish_preview_speed_timing(prev.speed_keys);
            }
            break;
        case A::RedoShot:
            if (!g_state.redo_stack.empty()) {
                CameraHistoryState cur;
                cur.poses = g_state.cam_poses;
                cur.times = g_state.cam_times;
                cur.eases = g_state.cam_eases;
                cur.ticks = g_state.cam_ticks;
                cur.selected = snapshot.selected_camera;
                if (dolly::shot_timing_stub)
                    cur.speed_keys = dolly::shot_timing_stub->keys;
                g_state.undo_stack.push_back(std::move(cur));
                const auto next = std::move(g_state.redo_stack.back());
                g_state.redo_stack.pop_back();
                g_state.cam_poses = next.poses;
                g_state.cam_times = next.times;
                g_state.cam_eases = next.eases;
                g_state.cam_ticks = next.ticks;
                snapshot.selected_camera = next.selected;
                camera_revision_stub += 2;
                publish_preview_curves();
                publish_preview_speed_timing(next.speed_keys);
            }
            break;
        case A::PrepareCinematic:
            dolly::cinematic_status_stub = {};
            dolly::cinematic_status_stub.token = std::uint32_t(value);
            dolly::cinematic_status_stub.revision = pose ? std::uint32_t((*pose)[0]) : camera_revision_stub;
            dolly::cinematic_status_stub.state = 2; // Ready -> triggers PlayPath cleanly
            break;
        case A::PlayPath:
            snapshot.playing = !snapshot.playing;
            snapshot.paused = !snapshot.playing;
            break;
        case A::Stop:
            snapshot.playing = false;
            snapshot.paused = true;
            dolly::scene_sandbox_runtime::set_anim_playing(false);
            break;
        case A::FramingGrid:
            dolly::framing_grid_enabled_stub = !dolly::framing_grid_enabled_stub;
            if (!dolly::framing_grid_enabled_stub)
                dolly::framing_grid_flags_stub = 0;
            break;
        case A::SetFramingGuide:
            if (pose) {
                dolly::cinema::FramingGuide g{};
                g.aspect = std::uint32_t(std::clamp(int((*pose)[0]), 0, 7));
                g.opacity = std::uint32_t(std::clamp(int((*pose)[1]), 0, 100));
                g.guides = std::uint32_t(std::clamp(int((*pose)[2]), 0, 7));
                g.social_safe = std::uint32_t(std::clamp(int((*pose)[3]), 0, 3));
                dolly::framing_grid_flags_stub = dolly::cinema::encode_framing_flags(g);
                dolly::framing_grid_enabled_stub = g.active();
            }
            break;
        case A::SetCameraLookAt:
            if (pose) {
                dolly::cinema_stub.look_at_uid = std::uint32_t(std::max(0.0, value));
                dolly::cinema_stub.look_at_anchor =
                    dolly::cinema::Anchor(std::clamp(int((*pose)[0]), 0, 3));
                dolly::cinema_stub.look_at_weight = std::clamp((*pose)[1], 0.0, 1.0);
                for (std::size_t i = 0; i < 3; ++i)
                    dolly::cinema_stub.look_at_offset[i] = (*pose)[2 + i];
            }
            break;
        case A::SetCameraShake:
            if (pose) {
                const auto op = std::uint32_t(std::max(0.0, value));
                if (op == dolly::cinema::kShakeKeyOpAdd) {
                    if (dolly::cinema_stub.shake_key_count < dolly::cinema::kMaxShakeKeys) {
                        auto& k = dolly::cinema_stub.shake_keys[dolly::cinema_stub.shake_key_count++];
                        k.time = float((*pose)[0]);
                        k.intensity = float((*pose)[1]);
                        k.speed = float((*pose)[2]);
                    }
                } else if (op == dolly::cinema::kShakeKeyOpDelete) {
                    const auto idx = std::uint32_t(std::max(0.0, (*pose)[0]));
                    if (idx < dolly::cinema_stub.shake_key_count) {
                        for (std::uint32_t i = idx + 1; i < dolly::cinema_stub.shake_key_count; ++i)
                            dolly::cinema_stub.shake_keys[i - 1] = dolly::cinema_stub.shake_keys[i];
                        --dolly::cinema_stub.shake_key_count;
                    }
                } else if (op == dolly::cinema::kShakeKeyOpClear) {
                    dolly::cinema_stub.shake_key_count = 0;
                } else {
                    dolly::cinema_stub.shake =
                        dolly::cinema::Shake(std::clamp(int(value), 0, 4));
                    dolly::cinema_stub.shake_intensity = std::clamp((*pose)[0], 0.0, 3.0);
                    dolly::cinema_stub.shake_speed = std::clamp((*pose)[1], 0.25, 4.0);
                    dolly::cinema_stub.shake_seed = std::uint32_t(std::max(1.0, (*pose)[2]));
                }
            }
            break;
        case A::SetDofFocusTarget:
            if (pose) {
                dolly::cinema_stub.focus_uid = std::uint32_t(std::max(0.0, value));
                dolly::cinema_stub.focus_anchor =
                    dolly::cinema::Anchor(std::clamp(int((*pose)[0]), 0, 3));
                dolly::cinema_stub.focus_offset = std::clamp((*pose)[1], -500.0, 500.0);
                dolly::cinema_stub.focus_smoothing = std::clamp((*pose)[2], 0.0, 2.0);
            }
            break;
        case A::SetLoopIn: {
            auto ws = ws_mut();
            ws->in_tick = std::uint32_t(
                std::clamp<std::int64_t>(value > 0 ? std::int64_t(value) : snapshot.tick, 0, 146900));
            ws->flags |= demo_workspace_wire::kFlagHasIn | demo_workspace_wire::kFlagAvailable;
            if (!ws->has_out() || ws->out_tick <= ws->in_tick + 16)
                ws->out_tick = std::min<std::uint32_t>(146926, ws->in_tick + 3840);
            ws->flags |= demo_workspace_wire::kFlagHasOut;
            ws->range_ticks = ws->out_tick - ws->in_tick;
            commit_ws(ws);
            break;
        }
        case A::SetLoopOut: {
            auto ws = ws_mut();
            ws->out_tick = std::uint32_t(
                std::clamp<std::int64_t>(value > 0 ? std::int64_t(value) : snapshot.tick, 64, 146926));
            ws->flags |= demo_workspace_wire::kFlagHasOut | demo_workspace_wire::kFlagAvailable;
            if (!ws->has_in() || ws->in_tick + 16 >= ws->out_tick)
                ws->in_tick = ws->out_tick > 3840 ? ws->out_tick - 3840 : 0;
            ws->flags |= demo_workspace_wire::kFlagHasIn;
            ws->range_ticks = ws->out_tick - ws->in_tick;
            commit_ws(ws);
            break;
        }
        case A::ToggleLoopRegion: {
            auto ws = ws_mut();
            if (int(value) == 0)
                ws->flags &= ~demo_workspace_wire::kFlagLoopOn;
            else if (int(value) == 1)
                ws->flags |= demo_workspace_wire::kFlagLoopOn;
            else
                ws->flags ^= demo_workspace_wire::kFlagLoopOn;
            commit_ws(ws);
            break;
        }
        case A::ClearLoopRegion: {
            auto ws = ws_mut();
            ws->flags &= ~(demo_workspace_wire::kFlagHasIn | demo_workspace_wire::kFlagHasOut |
                           demo_workspace_wire::kFlagLoopOn);
            ws->in_tick = ws->out_tick = ws->range_ticks = 0;
            commit_ws(ws);
            break;
        }
        case A::SetLoopRange:
            if (pose) {
                auto ws = ws_mut();
                const std::uint32_t a = std::uint32_t(std::clamp(pose->at(0), 0.0, 146900.0));
                const std::uint32_t b = std::uint32_t(std::clamp(pose->at(1), double(a + 16), 146926.0));
                ws->in_tick = a;
                ws->out_tick = b;
                ws->range_ticks = b - a;
                ws->flags |= demo_workspace_wire::kFlagAvailable | demo_workspace_wire::kFlagHasIn |
                             demo_workspace_wire::kFlagHasOut;
                commit_ws(ws);
            }
            break;
        case A::SetExportLoopRange: {
            auto ws = ws_mut();
            if (value >= 0.5)
                ws->flags |= demo_workspace_wire::kFlagRangeOn;
            else
                ws->flags &= ~demo_workspace_wire::kFlagRangeOn;
            commit_ws(ws);
            break;
        }
        case A::SetDemoMarker: {
            auto ws = ws_mut();
            const std::uint32_t tk =
                std::uint32_t(std::clamp(value > 0 ? value : double(snapshot.tick), 0.0, 146926.0));
            const std::uint8_t col = pose ? std::uint8_t(std::clamp(int((*pose)[0]), 0, 7)) : 0u;
            char custom_label[demo_workspace_wire::kLabelBytes + 1]{};
            if (pose)
                demo_workspace_wire::unpack_label_pose(pose->data() + 1, custom_label);
            int found = -1;
            for (unsigned i = 0; i < ws->marker_count; ++i)
                if (ws->markers[i].tick == tk) {
                    found = int(i);
                    break;
                }
            if (found >= 0) {
                ws->markers[found].color = col;
                if (custom_label[0])
                    std::snprintf(ws->markers[found].label, sizeof(ws->markers[found].label), "%s",
                                  custom_label);
            } else if (ws->marker_count < demo_workspace_wire::kMaxMarkers) {
                auto& m = ws->markers[ws->marker_count++];
                m.tick = tk;
                m.color = col;
                if (custom_label[0])
                    std::snprintf(m.label, sizeof(m.label), "%s", custom_label);
                else
                    std::snprintf(m.label, sizeof(m.label), "Mark %u", ws->marker_count);
                std::sort(ws->markers, ws->markers + ws->marker_count,
                          [](const demo_workspace_wire::Marker& x,
                             const demo_workspace_wire::Marker& y) { return x.tick < y.tick; });
            }
            commit_ws(ws);
            break;
        }
        case A::RemoveDemoMarker: {
            auto ws = ws_mut();
            const std::uint32_t tk = std::uint32_t(std::max(0.0, value));
            unsigned dst = 0;
            for (unsigned i = 0; i < ws->marker_count; ++i)
                if (ws->markers[i].tick != tk)
                    ws->markers[dst++] = ws->markers[i];
            ws->marker_count = dst;
            commit_ws(ws);
            break;
        }
        case A::DismissDemoResume: {
            auto ws = ws_mut();
            ws->flags &= ~demo_workspace_wire::kFlagResume;
            commit_ws(ws);
            break;
        }
        case A::ReplayLiftToStage:
            snapshot.stage = true;
            panel.set_rail_mode(1, true);
            panel.set_dock_mode(3);
            break;
        case A::SetWeatherPreset:
            g_state.weather = dolly::weather::preset_settings(
                dolly::weather::Preset(std::clamp(int(value), 0, 7)));
            publish_preview_weather();
            break;
        case A::SetWeatherIntensity:
            g_state.weather.intensity = float(std::clamp(value, 0.1, 2.0));
            publish_preview_weather();
            break;
        case A::SetWeatherBuildUp:
            g_state.weather.build_up = float(std::clamp(value, 0.0, 60.0));
            publish_preview_weather();
            break;
        case A::SetWindDirection:
            g_state.weather.wind_direction = float(std::fmod(std::max(0.0, value), 360.0));
            publish_preview_weather();
            break;
        case A::SetWindSpeed:
            g_state.weather.wind_speed = float(std::clamp(value, 0.0, 2000.0));
            publish_preview_weather();
            break;
        case A::SetWindGusts:
            g_state.weather.gusts = float(std::clamp(value, 0.0, 2.0));
            publish_preview_weather();
            break;
        case A::SetWeatherHeroWakes:
            g_state.weather.hero_wakes = (value >= 0.5);
            publish_preview_weather();
            break;
        case A::SetWeatherHeroTracks:
            g_state.weather.hero_tracks = (value >= 0.5);
            publish_preview_weather();
            break;
        case A::SetFlakeSize:
            g_state.weather.flake_size = float(std::clamp(value, 0.25, 4.0));
            publish_preview_weather();
            break;
        case A::SetPrecipitationDensity:
            g_state.weather.density = float(std::clamp(value, 0.25, 4.0));
            publish_preview_weather();
            break;
        case A::SetWeatherCoating:
            g_state.weather.coating = float(std::clamp(value, 0.0, 2.0));
            publish_preview_weather();
            break;
        case A::SetWeatherHeightCeiling:
            g_state.weather.height_ceiling = float(std::clamp(value, 64.0, 8192.0));
            publish_preview_weather();
            break;
        case A::SetWeatherIncludeEffects:
            g_state.weather.include_in_effects = (value >= 0.5);
            publish_preview_weather();
            break;
        case A::SetWeatherQuality:
            g_state.weather.quality = dolly::weather::Quality(value >= 0.5 ? 1 : 0);
            publish_preview_weather();
            break;
        case A::SetFogColor:
            if (pose) {
                for (int c = 0; c < 3; ++c)
                    g_state.atmosphere.fog_color[c] = float(std::clamp((*pose)[c], 0.0, 1.0));
                publish_preview_atmosphere();
            }
            break;
        case A::SetFogOpacity:
            g_state.atmosphere.fog_alpha = float(std::clamp(value / 100.0, 0.0, 1.0));
            publish_preview_atmosphere();
            break;
        case A::SetFogStart:
            g_state.atmosphere.fog_start = float(std::max(0.0, value));
            publish_preview_atmosphere();
            break;
        case A::SetFogEnd:
            g_state.atmosphere.fog_end = float(std::max(10.0, value));
            publish_preview_atmosphere();
            break;
        case A::SetFogClearIndoors:
            g_state.atmosphere.fog_clear_indoors = (value >= 0.5);
            publish_preview_atmosphere();
            break;
        case A::SetSky: {
            const unsigned choice = unsigned(std::clamp(int(value), 0, int(::atmosphere::kSkyChoiceCount) - 1));
            if (choice == 0) {
                g_state.atmosphere.sky_kind = ::atmosphere::SkyKind::Off;
                g_state.atmosphere.sky_index = 0;
                g_state.atmosphere.sky_path.clear();
            } else if (choice <= ::atmosphere::kProceduralSkyCount) {
                g_state.atmosphere.sky_kind = ::atmosphere::SkyKind::Procedural;
                g_state.atmosphere.sky_index = choice - 1;
                g_state.atmosphere.sky_path.clear();
            } else if (choice <= ::atmosphere::kProceduralSkyCount + ::atmosphere::kStockSkyCount) {
                g_state.atmosphere.sky_kind = ::atmosphere::SkyKind::Stock;
                g_state.atmosphere.sky_index = choice - 1 - ::atmosphere::kProceduralSkyCount;
                g_state.atmosphere.sky_path = "preview_stock.dlysky";
            } else {
                g_state.atmosphere.sky_kind = ::atmosphere::SkyKind::Custom;
                g_state.atmosphere.sky_index = 0;
                g_state.atmosphere.sky_path = "preview_custom.hdr";
            }
            publish_preview_atmosphere();
            break;
        }
        case A::SetSkyYaw:
            g_state.atmosphere.sky_yaw = float(std::clamp(value, 0.0, 360.0));
            publish_preview_atmosphere();
            break;
        case A::SetSkyExposure:
            g_state.atmosphere.sky_exposure = float(std::clamp(value, 0.1, 4.0));
            publish_preview_atmosphere();
            break;
        case A::SetSkyTint:
            if (pose) {
                for (int c = 0; c < 3; ++c)
                    g_state.atmosphere.sky_tint[c] = float(std::clamp((*pose)[c], 0.0, 1.0));
                publish_preview_atmosphere();
            }
            break;
        case A::ResetAtmosphere:
            if (int(value) == 0) {
                g_state.atmosphere.fog_alpha = 0.0f;
                g_state.atmosphere.fog_start = ::atmosphere::kFogStartDefault;
                g_state.atmosphere.fog_end = ::atmosphere::kFogEndDefault;
                g_state.atmosphere.fog_clear_indoors = false;
                for (int c = 0; c < 3; ++c)
                    g_state.atmosphere.fog_color[c] = ::atmosphere::kFogColorDefault[c];
            } else {
                g_state.atmosphere.sky_kind = ::atmosphere::SkyKind::Off;
                g_state.atmosphere.sky_index = 0;
                g_state.atmosphere.sky_path.clear();
                g_state.atmosphere.sky_yaw = 0.0f;
                g_state.atmosphere.sky_exposure = 1.0f;
                g_state.atmosphere.sky_tint[0] = g_state.atmosphere.sky_tint[1] =
                    g_state.atmosphere.sky_tint[2] = 1.0f;
            }
            publish_preview_atmosphere();
            break;
        case A::SetLensRain:
            g_state.lens_rain.enabled = (value >= 0.5);
            publish_preview_weather_and_atmo();
            break;
        case A::SetLensAmount:
            g_state.lens_rain.look.amount = float(std::clamp(value, 0.0, 1.0));
            publish_preview_weather_and_atmo();
            break;
        case A::SetLensSize:
            g_state.lens_rain.look.size = float(std::clamp(value, 0.3, 3.0));
            publish_preview_weather_and_atmo();
            break;
        case A::SetLensSlide:
            g_state.lens_rain.look.slide = float(std::clamp(value, 0.0, 2.0));
            publish_preview_weather_and_atmo();
            break;
        case A::SetLensTrails:
            g_state.lens_rain.look.trails = float(std::clamp(value, 0.0, 1.0));
            publish_preview_weather_and_atmo();
            break;
        case A::SetLensRefraction:
            g_state.lens_rain.look.refraction = float(std::clamp(value, 0.0, 2.0));
            publish_preview_weather_and_atmo();
            break;
        case A::SetLensSoftness:
            g_state.lens_rain.look.softness = float(std::clamp(value, 0.0, 1.0));
            publish_preview_weather_and_atmo();
            break;
        case A::SetLensMotionReaction:
            g_state.lens_rain.motion_reaction = float(std::clamp(value, 0.0, 1.0));
            publish_preview_weather_and_atmo();
            break;
        case A::SetWetGround:
            g_state.lens_rain.wet_ground = float(std::clamp(value, 0.0, 1.0));
            publish_preview_weather_and_atmo();
            break;
        case A::SetPostFxToggle: {
            const std::uint32_t bit = 1u << unsigned(std::clamp(int(value), 0, 15));
            const bool on = pose ? ((*pose)[0] >= 0.5) : ((g_state.post_fx.flags & bit) == 0);
            if (on)
                g_state.post_fx.flags |= bit;
            else
                g_state.post_fx.flags &= ~bit;
            publish_test_post_fx(g_state.post_fx);
            break;
        }
        case A::SetPostFxScalar:
            if (pose) {
                const int max_i = int(std::size(g_state.post_fx.values)) - 1;
                const unsigned idx = unsigned(std::clamp(int(value), 0, max_i));
                g_state.post_fx.values[idx] = float((*pose)[0]);
                publish_test_post_fx(g_state.post_fx);
            }
            break;
        case A::SetPostFxWarpMode:
            g_state.post_fx.warp = std::uint32_t(std::clamp(int(value), 0, 2));
            publish_test_post_fx(g_state.post_fx);
            break;
        case A::SetPostFxLutPreset:
            g_state.post_fx.preset = std::uint32_t(std::clamp(int(value), 0, 5));
            publish_test_post_fx(g_state.post_fx);
            break;
        case A::ResetPostFx:
            g_state.post_fx = {};
            publish_test_post_fx(g_state.post_fx);
            break;
        case A::SetWave2PostFx:
            if (pose) {
                const int op = int((*pose)[0]);
                if (op == 0) {
                    if ((*pose)[1] >= 0.5)
                        g_state.w2_pfx.flags |= ::wave2::kPfx2GodRays;
                    else
                        g_state.w2_pfx.flags &= ~::wave2::kPfx2GodRays;
                } else if (op == 1) {
                    g_state.w2_pfx.god_rays_intensity = float((*pose)[1]);
                    g_state.w2_pfx.god_rays_decay = float((*pose)[2]);
                    g_state.w2_pfx.god_rays_tint = float((*pose)[3]);
                } else if (op == 2) {
                    if ((*pose)[1] >= 0.5)
                        g_state.w2_pfx.flags |= ::wave2::kPfx2FocusPeaking;
                    else
                        g_state.w2_pfx.flags &= ~::wave2::kPfx2FocusPeaking;
                } else if (op == 3) {
                    if ((*pose)[1] >= 0.5)
                        g_state.w2_pfx.flags |= ::wave2::kPfx2Zebras;
                    else
                        g_state.w2_pfx.flags &= ~::wave2::kPfx2Zebras;
                } else if (op == 4) {
                    g_state.w2_pfx.peaking_color = std::uint32_t(std::clamp(int((*pose)[1]), 0, 3));
                } else if (op == 5) {
                    g_state.w2_pfx.focus_distance = float((*pose)[1]);
                    g_state.w2_pfx.focus_band = float((*pose)[2]);
                    g_state.w2_pfx.peaking_strength = float((*pose)[3]);
                } else if (op == 6) {
                    g_state.w2_pfx.zebra_threshold = float((*pose)[1]);
                } else if (op == 8) {
                    g_state.odof.flags = std::uint32_t(int((*pose)[1])) & ::optical_dof::kFlagMask;
                    g_state.odof.blades = ::optical_dof::clamp_blades(std::uint32_t(int((*pose)[2])));
                    g_state.odof.quality =
                        std::uint32_t(std::clamp(int((*pose)[3]), 0, int(::optical_dof::kQualityCount) - 1));
                    publish_preview_optical_dof();
                } else if (op == 9) {
                    g_state.odof.aperture_fstop =
                        ::optical_dof::clamp_f(float((*pose)[1]), ::optical_dof::kMinFstop, ::optical_dof::kMaxFstop);
                    g_state.odof.focal_length_mm =
                        ::optical_dof::clamp_f(float((*pose)[2]), ::optical_dof::kMinFocalMm, ::optical_dof::kMaxFocalMm);
                    g_state.odof.focus_distance =
                        ::optical_dof::clamp_f(float((*pose)[3]), ::optical_dof::kMinFocusDist, ::optical_dof::kMaxFocusDist);
                    g_state.odof.sensor_width_mm =
                        ::optical_dof::clamp_f(float((*pose)[4]), ::optical_dof::kMinSensorMm, ::optical_dof::kMaxSensorMm);
                    publish_preview_optical_dof();
                } else if (op == 10) {
                    g_state.odof.max_coc_px =
                        ::optical_dof::clamp_f(float((*pose)[1]), ::optical_dof::kMinMaxCocPx, ::optical_dof::kMaxMaxCocPx);
                    g_state.odof.blade_rotation =
                        ::optical_dof::clamp_f(float((*pose)[2]), ::optical_dof::kMinBladeRot, ::optical_dof::kMaxBladeRot);
                    g_state.odof.anamorphic_squeeze =
                        ::optical_dof::clamp_f(float((*pose)[3]), ::optical_dof::kMinAnamorphic, ::optical_dof::kMaxAnamorphic);
                    g_state.odof.catseye_strength =
                        ::optical_dof::clamp_f(float((*pose)[4]), ::optical_dof::kMinCatseye, ::optical_dof::kMaxCatseye);
                    publish_preview_optical_dof();
                } else if (op == 11) {
                    g_state.odof.bokeh_highlight_boost =
                        ::optical_dof::clamp_f(float((*pose)[1]), ::optical_dof::kMinHighlightBoost, ::optical_dof::kMaxHighlightBoost);
                    g_state.odof.bokeh_threshold =
                        ::optical_dof::clamp_f(float((*pose)[2]), ::optical_dof::kMinBokehThresh, ::optical_dof::kMaxBokehThresh);
                    g_state.odof.near_bias =
                        ::optical_dof::clamp_f(float((*pose)[3]), ::optical_dof::kMinBias, ::optical_dof::kMaxBias);
                    g_state.odof.far_bias =
                        ::optical_dof::clamp_f(float((*pose)[4]), ::optical_dof::kMinBias, ::optical_dof::kMaxBias);
                    g_state.odof.pull_push_strength =
                        ::optical_dof::clamp_f(float((*pose)[5]), ::optical_dof::kMinPullPush, ::optical_dof::kMaxPullPush);
                    publish_preview_optical_dof();
                } else if (op == 12) {
                    const float t_key = ::optical_dof::clamp_f(float((*pose)[1]), 0.0f, 86400.0f);
                    const int idx = ::optical_dof::find_key_near(g_state.odof_keys, double(t_key));
                    ::optical_dof::Keyframe kf{};
                    kf.time_s = idx >= 0 ? g_state.odof_keys.keys[idx].time_s : t_key;
                    kf.focus_distance = ::optical_dof::clamp_f(float((*pose)[2]), ::optical_dof::kMinFocusDist, ::optical_dof::kMaxFocusDist);
                    kf.aperture_fstop = ::optical_dof::clamp_f(float((*pose)[3]), ::optical_dof::kMinFstop, ::optical_dof::kMaxFstop);
                    kf.focal_length_mm = ::optical_dof::clamp_f(float((*pose)[4]), ::optical_dof::kMinFocalMm, ::optical_dof::kMaxFocalMm);
                    kf.max_coc_px = ::optical_dof::clamp_f(float((*pose)[5]), ::optical_dof::kMinMaxCocPx, ::optical_dof::kMaxMaxCocPx);
                    const int er = int(std::lround((*pose)[6]));
                    kf.easing = (er >= 0 && er < int(::optical_dof::kEaseCount))
                                    ? std::uint32_t(er)
                                    : (idx >= 0 ? g_state.odof_keys.keys[idx].easing
                                                : ::optical_dof::kEaseSmooth);
                    if (idx >= 0) {
                        g_state.odof_keys.keys[idx] = kf;
                    } else if (g_state.odof_keys.count < ::optical_dof::kMaxKeyframes) {
                        g_state.odof_keys.keys[g_state.odof_keys.count++] = kf;
                    }
                    for (std::uint32_t i = 1; i < g_state.odof_keys.count; ++i) {
                        const auto cur = g_state.odof_keys.keys[i];
                        std::uint32_t j = i;
                        while (j > 0 && g_state.odof_keys.keys[j - 1].time_s > cur.time_s) {
                            g_state.odof_keys.keys[j] = g_state.odof_keys.keys[j - 1];
                            --j;
                        }
                        g_state.odof_keys.keys[j] = cur;
                    }
                    publish_preview_optical_dof();
                } else if (op == 13) {
                    const float t_key = ::optical_dof::clamp_f(float((*pose)[1]), 0.0f, 86400.0f);
                    std::uint32_t w_i = 0;
                    for (std::uint32_t i = 0; i < g_state.odof_keys.count; ++i) {
                        if (std::fabs(g_state.odof_keys.keys[i].time_s - t_key) > 0.05f)
                            g_state.odof_keys.keys[w_i++] = g_state.odof_keys.keys[i];
                    }
                    g_state.odof_keys.count = w_i;
                    publish_preview_optical_dof();
                } else if (op == 14) {
                    g_state.odof_keys.count = 0;
                    publish_preview_optical_dof();
                } else if (op == 15) {
                    const float t_key = float((*pose)[1]);
                    const std::uint32_t ec = std::uint32_t(
                        std::clamp(int(std::lround((*pose)[2])), 0, int(::optical_dof::kEaseCount) - 1));
                    if (t_key < 0.0f) {
                        for (std::uint32_t i = 0; i < g_state.odof_keys.count; ++i)
                            g_state.odof_keys.keys[i].easing = ec;
                    } else {
                        const int idx = ::optical_dof::find_key_near(g_state.odof_keys, double(t_key), 0.05);
                        if (idx >= 0)
                            g_state.odof_keys.keys[idx].easing = ec;
                    }
                    publish_preview_optical_dof();
                } else if (op == 16) {
                    const float old_t = ::optical_dof::clamp_f(float((*pose)[1]), 0.0f, 86400.0f);
                    const float new_t = ::optical_dof::clamp_f(float((*pose)[2]), 0.0f, 86400.0f);
                    const int idx = ::optical_dof::find_key_near(g_state.odof_keys, double(old_t), 0.05);
                    if (idx >= 0) {
                        g_state.odof_keys.keys[idx].time_s = new_t;
                        for (std::uint32_t i = 1; i < g_state.odof_keys.count; ++i) {
                            const auto cur = g_state.odof_keys.keys[i];
                            std::uint32_t j = i;
                            while (j > 0 && g_state.odof_keys.keys[j - 1].time_s > cur.time_s) {
                                g_state.odof_keys.keys[j] = g_state.odof_keys.keys[j - 1];
                                --j;
                            }
                            g_state.odof_keys.keys[j] = cur;
                        }
                        publish_preview_optical_dof();
                    }
                }
                dolly::wave2_post_fx_stub = std::make_shared<::wave2::PostFxExt>(g_state.w2_pfx);
            }
            break;
        case A::SetWave2Camera:
            if (pose) {
                const int op = int((*pose)[0]);
                if (op == 0) {
                    if ((*pose)[1] >= 0.5)
                        g_state.w2_cam.flags |= ::wave2::kCam2CollisionGuard;
                    else
                        g_state.w2_cam.flags &= ~::wave2::kCam2CollisionGuard;
                } else if (op == 1) {
                    g_state.w2_cam.collision_cushion = float((*pose)[1]);
                    g_state.w2_cam.floor_clearance = float((*pose)[2]);
                } else if (op == 2) {
                    if ((*pose)[1] >= 0.5)
                        g_state.w2_cam.flags |= ::wave2::kCam2ClipOverride;
                    else
                        g_state.w2_cam.flags &= ~::wave2::kCam2ClipOverride;
                } else if (op == 3) {
                    g_state.w2_cam.near_clip = float((*pose)[1]);
                    g_state.w2_cam.far_clip = float((*pose)[2]);
                } else if (op == 5) {
                    if ((*pose)[1] >= 0.5)
                        g_state.w2_cam.flags |= ::wave2::kCam2SplineDrag;
                    else
                        g_state.w2_cam.flags &= ~::wave2::kCam2SplineDrag;
                } else if (op == 6) {
                    const auto kind = ::wave2::ModifierKind(int((*pose)[1]));
                    const bool on = (*pose)[2] >= 0.5;
                    const float wgt = float(std::clamp((*pose)[3], 0.0, 1.0));
                    bool found = false;
                    for (std::uint32_t i = 0;
                         i < g_state.w2_cam.mod_count && i < ::wave2::kMaxCameraMods; ++i) {
                        if (g_state.w2_cam.mods[i].kind == kind) {
                            g_state.w2_cam.mods[i].enabled = on;
                            g_state.w2_cam.mods[i].weight = wgt;
                            found = true;
                            break;
                        }
                    }
                    if (!found && g_state.w2_cam.mod_count < ::wave2::kMaxCameraMods) {
                        auto& m = g_state.w2_cam.mods[g_state.w2_cam.mod_count++];
                        m.kind = kind;
                        m.enabled = on;
                        m.weight = wgt;
                    }
                }
                dolly::wave2_camera_stub = std::make_shared<::wave2::CameraExt>(g_state.w2_cam);
            }
            break;
        case A::ToggleCitadelGlow:
            snapshot.scene_appearance_flags ^= 1u;
            break;
        case A::ToggleHealthbars:
            snapshot.scene_appearance_flags ^= 2u;
            break;
        case A::NearPlayerOpacityFix:
            snapshot.scene_appearance_flags ^= 4u;
            break;
        case A::ToggleNoPopIn:
            snapshot.scene_appearance_flags ^= 16u;
            break;
        case A::ToggleAutoExposureLock:
            snapshot.scene_appearance_flags ^= 32u;
            break;
        case A::SetDebugView:
            snapshot.debug_view = unsigned(std::clamp(int(value), 0, 12));
            break;
        case A::SetCitadelDofEnabled:
            snapshot.citadel_dof_enabled = (value >= 0.5);
            break;
        case A::SetCitadelDofSensorSize:
            snapshot.citadel_dof_sensor = std::clamp(value, 0.1, 120.0);
            break;
        case A::SetCitadelDofFocusDistance:
            snapshot.citadel_dof_focus = std::clamp(value, 10.0, 10000.0);
            break;
        case A::SetConfettiEnabled:
            snapshot.confetti_enabled = (value >= 0.5);
            break;
        case A::SetParticlePreset:
            snapshot.confetti_preset = int(value);
            break;
        case A::SetParticleIntensity:
            snapshot.confetti_intensity = std::clamp(value, 0.1, 3.0);
            break;
        case A::SetConfettiSpawnHeight:
            snapshot.confetti_spawn_height = std::clamp(value, 50.0, 2000.0);
            break;
        case A::SetConfettiDespawnOnGround:
            snapshot.confetti_despawn_on_ground = (value >= 0.5);
            break;
        case A::SetAttachTarget:
            snapshot.attach_target_index = std::uint32_t(std::max(0.0, value));
            snapshot.attach_selected = (snapshot.attach_target_index != 0);
            break;
        case A::SetAttachPoint:
            snapshot.attach_point = unsigned(std::clamp(int(value), 0, 3));
            break;
        case A::SetAttachOffsets:
            if (pose) {
                for (int i = 0; i < 6; ++i)
                    snapshot.attach_offsets[std::size_t(i)] = (*pose)[std::size_t(i)];
            }
            break;
        case A::SetAttachSmoothing:
            snapshot.attach_smoothing = std::clamp(value, 0.0, 2.0);
            break;
        case A::SetAttachHide:
            snapshot.attach_hide = (value >= 0.5);
            break;
        case A::SetAttachVerticalAimLock:
            snapshot.attach_lock_vertical_aim = (value >= 0.5);
            break;
        case A::AttachPreview:
            snapshot.attach_preview = !snapshot.attach_preview;
            break;
        case A::AttachReset:
            std::memset(snapshot.attach_offsets, 0, sizeof(snapshot.attach_offsets));
            snapshot.attach_smoothing = 0.0;
            snapshot.attach_hide = false;
            snapshot.attach_lock_vertical_aim = false;
            break;
        case A::StartGameFollow:
            snapshot.follow_active = true;
            break;
        case A::StopGameFollow:
            snapshot.follow_active = false;
            break;
        case A::SetReplayHud:
            snapshot.replay_show_hud = (value >= 0.5);
            break;
        case A::SetVideoFps:
            snapshot.video_fps = unsigned(std::clamp(int(std::lround(value)), 15, 240));
            break;
        case A::SetVideoBitrate:
            snapshot.video_bitrate_mbps = unsigned(std::clamp(int(std::lround(value)), 1, 250));
            break;
        case A::SetVideoEncoder:
            snapshot.video_codec = unsigned(std::clamp(int(value), 0, 4));
            break;
        case A::SetVideoFixedStep:
            snapshot.video_fixed_step = (value >= 0.5);
            break;
        case A::SetVideoSpeed:
            snapshot.video_speed = std::clamp(value, 0.05, 4.0);
            break;
        case A::SetVideoSource:
            snapshot.video_pov = (value >= 0.5);
            break;
        case A::SetPovDuration:
            snapshot.pov_duration = std::clamp(value, 1.0, 300.0);
            break;
        case A::SetVideoDepth:
            snapshot.video_depth = (value >= 0.5);
            break;
        case A::SetVideoDepthExr:
            snapshot.video_depth_exr = (value >= 0.5);
            break;
        case A::SetVideoLayerWorld:
            snapshot.video_layer_world = (value >= 0.5);
            break;
        case A::SetVideoLayerPlayers:
            snapshot.video_layer_players = (value >= 0.5);
            break;
        case A::SetVideoLayerEffects:
            snapshot.video_layer_effects = (value >= 0.5);
            break;
        case A::SetVideoLayerSky:
            snapshot.video_layer_sky = (value >= 0.5);
            break;
        case A::SetVideoCleanWorldPlate:
            snapshot.video_clean_world_plate = (value >= 0.5);
            break;
        case A::SetVideoAeCamera:
            snapshot.video_ae_camera = (value >= 0.5);
            break;
        case A::SetVideoUsdCamera:
            snapshot.video_usd_camera = (value >= 0.5);
            break;
        case A::SetVideoSfxRef:
            snapshot.video_sfx_ref = (value >= 0.5);
            break;
        case A::SetVideoShutterSamples:
            snapshot.video_shutter_samples = unsigned(std::clamp(int(value), 1, 32));
            break;
        case A::SetVideoShutterAngle:
            snapshot.video_shutter_angle = unsigned(std::clamp(int(value), 45, 360));
            break;
        case A::SetVideoAov: {
            const auto code = unsigned(std::max(0.0, value));
            const unsigned field = code / 256u;
            const unsigned val = code % 256u;
            switch (field) {
            case dolly::kEditorAovFieldBeautyHdr: snapshot.video_aov_beauty_hdr = (val != 0); break;
            case dolly::kEditorAovFieldPlayersHdr: snapshot.video_aov_players_hdr = (val != 0); break;
            case dolly::kEditorAovFieldEmission: snapshot.video_aov_emission = (val != 0); break;
            case dolly::kEditorAovFieldShadows: snapshot.video_aov_shadows = (val != 0); break;
            case dolly::kEditorAovFieldShadowAo: snapshot.video_aov_shadow_ao = (val != 0); break;
            case dolly::kEditorAovFieldMultipart: snapshot.video_aov_multipart = (val != 0); break;
            case dolly::kEditorAovFieldNormalMode: snapshot.video_aov_normal_mode = std::min(val, 2u); break;
            case dolly::kEditorAovFieldCompression: snapshot.video_aov_compression = std::min(val, 2u); break;
            case dolly::kEditorAovFieldCryptoHero: snapshot.video_aov_crypto_hero = (val != 0); break;
            case dolly::kEditorAovFieldCryptoObject: snapshot.video_aov_crypto_object = (val != 0); break;
            case dolly::kEditorAovFieldCryptoMaterial: snapshot.video_aov_crypto_material = (val != 0); break;
            case dolly::kEditorAovFieldShutterProfile: snapshot.video_shutter_profile = val <= 2 ? val : 0; break;
            case dolly::kEditorAovFieldShutterCentered: snapshot.video_shutter_centered = (val != 0); break;
            case dolly::kEditorAovFieldShutterLinear: snapshot.video_shutter_linear = (val != 0); break;
            case dolly::kEditorAovFieldOdtMode: snapshot.video_odt_mode = val <= 3 ? val : 0; break;
            case dolly::kEditorAovFieldGameAudio: snapshot.video_game_audio = (val != 0); break;
            case dolly::kEditorAovFieldReconstructedAudio:
                snapshot.video_reconstructed_audio = (val != 0);
                break;
            default: break;
            }
            if (snapshot.video_aov_players_hdr || snapshot.video_aov_emission ||
                snapshot.video_aov_shadows || snapshot.video_aov_normal_mode != 0)
                snapshot.video_fixed_step = true;
            break;
        }
        case A::SetFxHidden:
        case A::SetFxSolo:
        case A::SetFxHideAll:
        case A::ResetFxFilter: {
            auto cur = dolly::editor_fx_filter_snapshot();
            if (cur) {
                auto next = std::make_shared<fx_filter::Snapshot>(*cur);
                next->sequence += 2;
                if (action == A::ResetFxFilter) {
                    next->flags &= ~fx_filter::kFlagHideAll;
                    for (unsigned i = 0; i < next->count; ++i)
                        next->items[i].flags &= ~(fx_filter::kItemHidden | fx_filter::kItemSolo);
                } else if (action == A::SetFxHideAll) {
                    if (value >= 0.5)
                        next->flags |= fx_filter::kFlagHideAll;
                    else
                        next->flags &= ~fx_filter::kFlagHideAll;
                } else if (action == A::SetFxHidden && pose) {
                    const bool hide = (*pose)[0] >= 0.5;
                    const std::uint64_t h =
                        std::uint64_t(std::uint32_t((*pose)[1])) |
                        (std::uint64_t(std::uint32_t((*pose)[2])) << 32);
                    for (unsigned i = 0; i < next->count; ++i) {
                        if (next->items[i].hash == h) {
                            if (hide)
                                next->items[i].flags |= fx_filter::kItemHidden;
                            else
                                next->items[i].flags &= ~fx_filter::kItemHidden;
                        }
                    }
                } else if (action == A::SetFxSolo) {
                    const bool on = value >= 0.5;
                    const std::uint64_t h =
                        pose ? (std::uint64_t(std::uint32_t((*pose)[0])) |
                                (std::uint64_t(std::uint32_t((*pose)[1])) << 32))
                             : 0ull;
                    for (unsigned i = 0; i < next->count; ++i) {
                        if (on && next->items[i].hash == h)
                            next->items[i].flags |= fx_filter::kItemSolo;
                        else
                            next->items[i].flags &= ~fx_filter::kItemSolo;
                    }
                }
                unsigned hidden_cnt = 0;
                for (unsigned i = 0; i < next->count; ++i)
                    if (next->items[i].hidden())
                        ++hidden_cnt;
                next->hidden = hidden_cnt;
                dolly::editor_set_fx_filter_snapshot_for_test(next);
            }
            break;
        }
        case A::SceneSandboxSelect: {
            auto& sb = dolly::scene_sandbox_stub;
            const int idx = int(value);
            sb.selected = (idx >= 0 && unsigned(idx) < sb.count) ? unsigned(idx) : ~0u;
            sb.sequence += 2;
            break;
        }
        case A::SceneSandboxTransform: {
            auto& sb = dolly::scene_sandbox_stub;
            const unsigned idx = unsigned(value);
            if (pose && idx < sb.count) {
                sb.items[idx].position[0] = float((*pose)[0]);
                sb.items[idx].position[1] = float((*pose)[1]);
                sb.items[idx].position[2] = float((*pose)[2]);
                sb.items[idx].angles[0] = float((*pose)[3]);
                sb.items[idx].angles[1] = float((*pose)[4]);
                sb.items[idx].angles[2] = float((*pose)[5]);
                if ((*pose)[6] > 0.01)
                    sb.items[idx].scale = float((*pose)[6]);
                sb.sequence += 2;
            }
            break;
        }
        case A::SceneSandboxSetColor: {
            auto& sb = dolly::scene_sandbox_stub;
            const unsigned idx = unsigned(value);
            if (pose && idx < sb.count) {
                for (int c = 0; c < 3; ++c)
                    sb.items[idx].color[c] = float(std::clamp((*pose)[c], 0.0, 1.0));
                sb.sequence += 2;
            }
            break;
        }
        case A::SceneSandboxSetLightType: {
            auto& sb = dolly::scene_sandbox_stub;
            const unsigned idx = unsigned(value);
            if (pose && idx < sb.count) {
                sb.items[idx].light_type = std::uint32_t((*pose)[0]);
                sb.sequence += 2;
            }
            break;
        }
        case A::SceneSandboxSetIntensity: {
            auto& sb = dolly::scene_sandbox_stub;
            const unsigned idx = unsigned(value);
            if (pose && idx < sb.count) {
                sb.items[idx].intensity = float(std::max(0.0, (*pose)[0]));
                sb.sequence += 2;
            }
            break;
        }
        case A::SceneSandboxSetRadius: {
            auto& sb = dolly::scene_sandbox_stub;
            const unsigned idx = unsigned(value);
            if (pose && idx < sb.count) {
                sb.items[idx].radius = float(std::max(1.0, (*pose)[0]));
                sb.sequence += 2;
            }
            break;
        }
        case A::SceneSandboxSetSoftness: {
            auto& sb = dolly::scene_sandbox_stub;
            const unsigned idx = unsigned(value);
            if (pose && idx < sb.count) {
                sb.items[idx].softness = float(std::clamp((*pose)[0], 0.0, 1.0));
                if ((*pose)[1] > 0.0)
                    sb.items[idx].intensity = float((*pose)[1]);
                sb.sequence += 2;
            }
            break;
        }
        case A::SceneSandboxSetCone: {
            auto& sb = dolly::scene_sandbox_stub;
            const unsigned idx = unsigned(value);
            if (pose && idx < sb.count) {
                if ((*pose)[0] > 0.0)
                    sb.items[idx].inner_cone = float((*pose)[0]);
                if ((*pose)[1] > 0.0)
                    sb.items[idx].outer_cone = float((*pose)[1]);
                sb.sequence += 2;
            }
            break;
        }
        case A::SceneSandboxSetFlags: {
            auto& sb = dolly::scene_sandbox_stub;
            const unsigned idx = unsigned(value);
            if (pose && idx < sb.count) {
                sb.items[idx].flags = std::uint32_t((*pose)[0]);
                sb.sequence += 2;
            }
            break;
        }
        case A::SceneSandboxPlaceLight: {
            auto& sb = dolly::scene_sandbox_stub;
            if (sb.count < dolly::scene_sandbox::kMaxItems) {
                auto& it = sb.items[sb.count];
                std::memset(&it, 0, sizeof(it));
                it.uid = g_state.next_uid++;
                const int lt = int(value);
                it.is_light = (lt < 10);
                it.light_type = std::uint32_t(lt >= 10 ? 0 : lt);
                it.flags = dolly::scene_sandbox::kRowVisible | dolly::scene_sandbox::kRowShadows |
                           (lt == 10 ? dolly::scene_sandbox::kRowPlume
                            : lt == 11 ? dolly::scene_sandbox::kRowFogVolume
                                       : 0u);
                it.scale = 1.0f;
                it.intensity = 2.0f;
                it.radius = 420.0f;
                it.inner_cone = 24.0f;
                it.outer_cone = 48.0f;
                it.color[0] = it.color[1] = it.color[2] = 1.0f;
                if (pose) {
                    it.position[0] = float((*pose)[0]);
                    it.position[1] = float((*pose)[1]);
                    it.position[2] = float((*pose)[2]);
                }
                std::snprintf(it.name, sizeof(it.name), "%s %u",
                              lt == 10   ? "Plume"
                              : lt == 11 ? "Fog Volume"
                                         : "Light",
                              sb.count + 1);
                sb.selected = sb.count++;
                sb.sequence += 2;
            }
            break;
        }
        case A::SceneSandboxDuplicate: {
            auto& sb = dolly::scene_sandbox_stub;
            const unsigned idx = unsigned(value);
            if (idx < sb.count && sb.count < dolly::scene_sandbox::kMaxItems) {
                sb.items[sb.count] = sb.items[idx];
                sb.items[sb.count].uid = g_state.next_uid++;
                sb.items[sb.count].position[0] += 48.0f;
                sb.selected = sb.count++;
                sb.sequence += 2;
            }
            break;
        }
        case A::SceneSandboxDelete: {
            auto& sb = dolly::scene_sandbox_stub;
            const unsigned idx = unsigned(value);
            if (idx < sb.count) {
                for (unsigned i = idx + 1; i < sb.count; ++i)
                    sb.items[i - 1] = sb.items[i];
                --sb.count;
                if (sb.selected >= sb.count)
                    sb.selected = sb.count ? sb.count - 1 : ~0u;
                sb.sequence += 2;
            }
            break;
        }
        case A::SceneSandboxClearAll: {
            auto& sb = dolly::scene_sandbox_stub;
            sb.count = 0;
            sb.selected = ~0u;
            sb.sequence += 2;
            break;
        }
        case A::SceneSandboxAimFromCamera: {
            auto& sb = dolly::scene_sandbox_stub;
            const unsigned idx = unsigned(value);
            if (pose && idx < sb.count) {
                sb.items[idx].position[0] = float((*pose)[0]);
                sb.items[idx].position[1] = float((*pose)[1]);
                sb.items[idx].position[2] = float((*pose)[2]);
                sb.items[idx].angles[0] = float((*pose)[3]);
                sb.items[idx].angles[1] = float((*pose)[4]);
                sb.items[idx].angles[2] = float((*pose)[5]);
                sb.sequence += 2;
            }
            break;
        }
        case A::SceneSandboxFocusCamera: {
            auto& sb = dolly::scene_sandbox_stub;
            const unsigned idx = unsigned(value);
            if (idx < sb.count) {
                const auto& it = sb.items[idx];
                snapshot.pose[0] = double(it.position[0]) - 220.0;
                snapshot.pose[1] = double(it.position[1]) - 180.0;
                snapshot.pose[2] = double(it.position[2]) + 135.0;
                snapshot.pose[3] = 20.0;
                snapshot.pose[4] = 38.0;
            }
            break;
        }
        case A::SceneAnimTimeline:
            if (pose && dolly::anim_timeline_stub) {
                auto next = std::make_shared<dolly::anim::Timeline>(*dolly::anim_timeline_stub);
                next->sequence += 2;
                const int op = int((*pose)[0]);
                if (op == 0) {
                    next->duration = float(std::clamp((*pose)[1], 0.5, 120.0));
                    dolly::scene_sandbox_runtime::anim_clock_stub.duration = next->duration;
                } else if (op == 1) {
                    const double t = std::clamp((*pose)[1], 0.0, double(next->duration));
                    next->playhead = float(t);
                    dolly::scene_sandbox_runtime::anim_clock_stub.time = t;
                } else if (op == 2) {
                    next->loop = ((*pose)[1] >= 0.5);
                    dolly::scene_sandbox_runtime::anim_clock_stub.loop = next->loop;
                } else if (op == 3) {
                    next->autokey = ((*pose)[1] >= 0.5);
                } else if (op == 4 && dolly::dense_anim_stub) {
                    const std::uint32_t uid = std::uint32_t(std::max(0.0, value));
                    auto next_dense =
                        std::make_shared<dolly::dense_anim::DenseBundle>(*dolly::dense_anim_stub);
                    next_dense->sequence += 2;
                    next_dense->streams.erase(
                        std::remove_if(next_dense->streams.begin(), next_dense->streams.end(),
                                       [uid](const auto& s) { return s.uid == uid; }),
                        next_dense->streams.end());
                    dolly::dense_anim_stub = next_dense;
                } else if (op == 5 && dolly::dense_anim_stub) {
                    const std::uint32_t uid = std::uint32_t(std::max(0.0, value));
                    auto next_dense =
                        std::make_shared<dolly::dense_anim::DenseBundle>(*dolly::dense_anim_stub);
                    next_dense->sequence += 2;
                    for (auto& s : next_dense->streams) {
                        if (s.uid == uid)
                            s.start_s = float(std::clamp((*pose)[1], 0.0, 120.0));
                    }
                    dolly::dense_anim_stub = next_dense;
                }
                dolly::anim_timeline_stub = next;
            }
            break;
        case A::SceneAnimClip:
            if (pose && dolly::anim_timeline_stub) {
                auto next = std::make_shared<dolly::anim::Timeline>(*dolly::anim_timeline_stub);
                next->sequence += 2;
                const int op = int((*pose)[0]);
                const unsigned idx = unsigned(std::max(0.0, value));
                if (op == 0 && idx < dolly::scene_sandbox_stub.count) {
                    dolly::anim::Strip st{};
                    st.uid = dolly::scene_sandbox_stub.items[idx].uid;
                    st.clip_id = std::uint32_t((*pose)[1]);
                    st.start = float(std::max(0.0, (*pose)[2]));
                    st.length = float(std::max(0.25, (*pose)[3] > 0.0 ? (*pose)[3] : 1.2));
                    st.loop = true;
                    next->strips.push_back(st);
                } else if (op == 1 && idx < next->strips.size()) {
                    auto& st = next->strips[idx];
                    if ((*pose)[1] >= 0.0) st.start = float((*pose)[1]);
                    if ((*pose)[2] >= 0.05) st.length = float((*pose)[2]);
                    if ((*pose)[3] >= 0.0) st.trim_in = float((*pose)[3]);
                    if ((*pose)[4] > 0.05) st.speed = float((*pose)[4]);
                } else if (op == 2 && idx < next->strips.size()) {
                    next->strips.erase(next->strips.begin() + std::ptrdiff_t(idx));
                } else if (op == 3 && idx < next->strips.size()) {
                    next->strips[idx].loop = !next->strips[idx].loop;
                }
                dolly::anim_timeline_stub = next;
            }
            break;
        case A::SceneAnimPoseKey:
            if (pose && dolly::anim_timeline_stub) {
                auto next = std::make_shared<dolly::anim::Timeline>(*dolly::anim_timeline_stub);
                next->sequence += 2;
                const int op = int((*pose)[0]);
                const unsigned idx = unsigned(std::max(0.0, value));
                if (op == 0 && idx < dolly::scene_sandbox_stub.count) {
                    dolly::anim::PoseKey pk{};
                    pk.uid = dolly::scene_sandbox_stub.items[idx].uid;
                    pk.time = float(std::clamp((*pose)[1], 0.0, double(next->duration)));
                    next->poses.push_back(pk);
                } else if (op == 1 && idx < next->poses.size()) {
                    next->poses[idx].time =
                        float(std::clamp((*pose)[1], 0.0, double(next->duration)));
                } else if (op == 2 && idx < next->poses.size()) {
                    const int e = std::clamp(int((*pose)[1]), 0, 2);
                    next->poses[idx].easing = dolly::anim::Easing(e);
                    next->poses[idx].bezier.on = false;
                } else if (op == 3 && idx < next->poses.size()) {
                    next->poses.erase(next->poses.begin() + std::ptrdiff_t(idx));
                } else if (op == 4 && idx < next->poses.size()) {
                    const int slot = dolly::anim::face_curve_channel((*pose)[1]);
                    if (slot >= 0)
                        dolly::anim::set_face_channel(next->poses[idx].pose, unsigned(slot),
                                                      float((*pose)[2]));
                    if ((*pose)[3] == 1.0)
                        next->poses[idx].time =
                            float(std::clamp((*pose)[4], 0.0, double(next->duration)));
                } else if (op == 5 && idx < next->poses.size()) {
                    next->poses[idx].bezier.on = true;
                    next->poses[idx].bezier.x1 = float((*pose)[1]);
                    next->poses[idx].bezier.y1 = float((*pose)[2]);
                    next->poses[idx].bezier.x2 = float((*pose)[3]);
                    next->poses[idx].bezier.y2 = float((*pose)[4]);
                }
                dolly::anim_timeline_stub = next;
            }
            break;
        case A::SceneAnimMoveKey:
            if (pose && dolly::anim_timeline_stub) {
                auto next = std::make_shared<dolly::anim::Timeline>(*dolly::anim_timeline_stub);
                next->sequence += 2;
                const int op = int((*pose)[0]);
                const unsigned idx = unsigned(std::max(0.0, value));
                if (op == 0 && idx < dolly::scene_sandbox_stub.count) {
                    dolly::anim::MoveKey mk{};
                    mk.uid = dolly::scene_sandbox_stub.items[idx].uid;
                    mk.time = float(std::clamp((*pose)[1], 0.0, double(next->duration)));
                    mk.position[0] = dolly::scene_sandbox_stub.items[idx].position[0];
                    mk.position[1] = dolly::scene_sandbox_stub.items[idx].position[1];
                    mk.position[2] = dolly::scene_sandbox_stub.items[idx].position[2];
                    mk.scale = dolly::scene_sandbox_stub.items[idx].scale;
                    next->moves.push_back(mk);
                } else if (op == 1 && idx < next->moves.size()) {
                    next->moves[idx].time =
                        float(std::clamp((*pose)[1], 0.0, double(next->duration)));
                } else if (op == 2 && idx < next->moves.size()) {
                    const int e = std::clamp(int((*pose)[1]), 0, 2);
                    next->moves[idx].easing = dolly::anim::Easing(e);
                    next->moves[idx].bezier.on = false;
                } else if (op == 3 && idx < next->moves.size()) {
                    next->moves.erase(next->moves.begin() + std::ptrdiff_t(idx));
                } else if (op == 4 && idx < next->moves.size()) {
                    const unsigned ch = unsigned(std::max(0.0, (*pose)[1]));
                    dolly::anim::set_move_channel(next->moves[idx], ch, float((*pose)[2]));
                    if ((*pose)[3] == 1.0)
                        next->moves[idx].time =
                            float(std::clamp((*pose)[4], 0.0, double(next->duration)));
                } else if (op == 5 && idx < next->moves.size()) {
                    next->moves[idx].bezier.on = true;
                    next->moves[idx].bezier.x1 = float((*pose)[1]);
                    next->moves[idx].bezier.y1 = float((*pose)[2]);
                    next->moves[idx].bezier.x2 = float((*pose)[3]);
                    next->moves[idx].bezier.y2 = float((*pose)[4]);
                }
                dolly::anim_timeline_stub = next;
            }
            break;
        case A::SceneAnimSpeed:
            if (pose) {
                namespace sc = dolly::speed_curve;
                std::vector<sc::Key> keys =
                    dolly::shot_timing_stub ? dolly::shot_timing_stub->keys : std::vector<sc::Key>{};
                const auto op = std::uint32_t((*pose)[0]);
                const std::size_t idx = std::size_t(std::max(0.0, value));
                push_camera_undo();
                if (op == sc::kOpAdd && keys.size() < sc::kMaxKeys) {
                    const double t = std::clamp((*pose)[1], 0.0, std::max(0.1, snapshot.duration));
                    sc::Map m;
                    if (!keys.empty())
                        m.compile(keys.data(), keys.size(), std::max(0.1, snapshot.duration));
                    const double sp = (*pose)[2] > 0.0 ? std::clamp((*pose)[2], sc::kSpeedMin, sc::kSpeedMax)
                                                       : (m.empty() ? 1.0 : m.speed_at(t));
                    const std::uint32_t ez = std::uint32_t(std::clamp(int((*pose)[3]), 0, 2));
                    keys.push_back({t, sp, ez});
                } else if (op == sc::kOpEdit && idx < keys.size()) {
                    keys[idx].time = std::clamp((*pose)[1], 0.0, std::max(0.1, snapshot.duration));
                    keys[idx].speed = std::clamp((*pose)[2], sc::kSpeedMin, sc::kSpeedMax);
                } else if (op == sc::kOpEase && idx < keys.size()) {
                    keys[idx].ease = std::uint32_t(std::clamp(int((*pose)[1]), 0, 2));
                } else if (op == sc::kOpDelete && idx < keys.size()) {
                    keys.erase(keys.begin() + std::ptrdiff_t(idx));
                } else if (op == sc::kOpReset) {
                    keys.clear();
                }
                publish_preview_speed_timing(keys);
            }
            break;
        case A::SceneAnimCut:
            if (pose && dolly::camera_cuts_stub) {
                auto next = std::make_shared<dolly::camera_cuts::Config>(*dolly::camera_cuts_stub);
                next->sequence += 2;
                const auto op = std::uint32_t((*pose)[0]);
                const unsigned idx = unsigned(std::max(0.0, value));
                if (op == dolly::camera_cuts::kCutAdd && next->cuts.size() < dolly::camera_cuts::kMaxCuts) {
                    next->cuts.push_back({idx, float(std::max(0.0, (*pose)[1])),
                                          float(std::max(0.25, (*pose)[2]))});
                } else if (op == dolly::camera_cuts::kCutEdit && idx < next->cuts.size()) {
                    next->cuts[idx].start = float(std::max(0.0, (*pose)[1]));
                    next->cuts[idx].duration = float(std::max(0.05, (*pose)[2]));
                } else if (op == dolly::camera_cuts::kCutSwitch && idx < next->cuts.size()) {
                    next->cuts[idx].cam_id = std::uint32_t(std::max(0.0, (*pose)[1]));
                } else if (op == dolly::camera_cuts::kCutSplit && idx < next->cuts.size()) {
                    const float split_t = float((*pose)[1]);
                    auto c = next->cuts[idx];
                    if (split_t > c.start + 0.05f && split_t < c.start + c.duration - 0.05f) {
                        dolly::camera_cuts::Cut right = c;
                        right.start = split_t;
                        right.duration = (c.start + c.duration) - split_t;
                        next->cuts[idx].duration = split_t - c.start;
                        next->cuts.insert(next->cuts.begin() + std::ptrdiff_t(idx + 1), right);
                    }
                } else if (op == dolly::camera_cuts::kCutDelete && idx < next->cuts.size()) {
                    next->cuts.erase(next->cuts.begin() + std::ptrdiff_t(idx));
                }
                dolly::camera_cuts_stub = next;
            }
            break;
        case A::SceneAnimFxAdd:
            if (pose && dolly::stage_fx_stub && dolly::stage_fx_stub->count < dolly::stage_fx::kMaxCues) {
                auto next = std::make_shared<dolly::stage_fx::Config>(*dolly::stage_fx_stub);
                next->sequence += 2;
                auto& c = next->cues[next->count++];
                c = {};
                c.id = g_state.next_fx_id++;
                c.uid = std::uint32_t(std::max(0.0, (*pose)[0]));
                c.anchor = dolly::stage_fx::Anchor(std::clamp(int((*pose)[1]), 0, 8));
                c.start = float(std::max(0.0, (*pose)[2]));
                c.duration = float(std::max(0.2, (*pose)[3] > 0.0 ? (*pose)[3] : 1.5));
                c.scale = 1.0f;
                std::snprintf(c.path, sizeof(c.path), "particles/abilities/haze/fx_cue_%u.vpcf", c.id);
                dolly::stage_fx_stub = next;
            }
            break;
        case A::SceneAnimFxEdit:
            if (pose && dolly::stage_fx_stub) {
                auto next = std::make_shared<dolly::stage_fx::Config>(*dolly::stage_fx_stub);
                next->sequence += 2;
                const int op = int((*pose)[0]);
                const unsigned idx = unsigned(std::max(0.0, value));
                if (idx < next->count) {
                    if (op == 0) {
                        next->cues[idx].start = float(std::max(0.0, (*pose)[1]));
                        next->cues[idx].duration = float(std::max(0.1, (*pose)[2]));
                    } else if (op == 1) {
                        for (unsigned i = idx + 1; i < next->count; ++i)
                            next->cues[i - 1] = next->cues[i];
                        --next->count;
                    }
                    dolly::stage_fx_stub = next;
                }
            }
            break;
        case A::SceneAnimAudio:
            if (pose && dolly::anim_audio_stub) {
                auto next = std::make_shared<dolly::EditorAnimAudioConfig>(*dolly::anim_audio_stub);
                next->sequence += 2;
                const int op = int((*pose)[0]);
                if (op == 1 && next->marker_count < dolly::kAnimAudioMarkers) {
                    auto& m = next->markers[next->marker_count++];
                    m.time_s = float(std::max(0.0, (*pose)[1]));
                    std::snprintf(m.label, sizeof(m.label), "Beat %u", next->marker_count);
                } else if (op == 2) {
                    const unsigned mi = unsigned(std::max(0.0, (*pose)[1]));
                    if (mi < next->marker_count) {
                        for (unsigned i = mi + 1; i < next->marker_count; ++i)
                            next->markers[i - 1] = next->markers[i];
                        --next->marker_count;
                    }
                } else if (op == 3) {
                    next->flags ^= dolly::kAnimAudioSnapBeats;
                } else if (op == 5) {
                    next->gain_db = float(std::clamp((*pose)[1], -36.0, 12.0));
                } else if (op == 6) {
                    next->flags ^= dolly::kAnimAudioMuted;
                } else if (op == 7) {
                    next->flags ^= dolly::kAnimAudioIncludeExport;
                } else if (op == 8) {
                    next->flags &= ~dolly::kAnimAudioHasAudio;
                }
                dolly::anim_audio_stub = next;
            }
            break;
        case A::SceneAnimLayer:
            if (pose) {
                namespace al = dolly::anim_layers;
                auto cur = dolly::editor_anim_layers_snapshot();
                auto next = cur ? std::make_shared<al::LayerStack>(*cur)
                                : std::make_shared<al::LayerStack>();
                next->sequence += 2u;
                const std::uint32_t uid = std::uint32_t(std::max(0.0, value));
                const std::uint32_t op = std::uint32_t(std::max(0.0, (*pose)[0]));
                const std::uint32_t lid = std::uint32_t(std::max(0.0, (*pose)[1]));
                auto find_mut = [&](std::uint32_t id) -> al::Layer* {
                    for (auto& ly : next->layers)
                        if (ly.uid == uid && ly.layer_id == id)
                            return &ly;
                    return nullptr;
                };
                if (op == dolly::kAnimLayerOpAdd) {
                    std::uint32_t max_id = 0, count = 0;
                    for (const auto& ly : next->layers) {
                        max_id = std::max(max_id, ly.layer_id);
                        if (ly.uid == uid)
                            ++count;
                    }
                    if (count < al::kMaxLayersPerChar) {
                        for (auto& ly : next->layers)
                            if (ly.uid == uid)
                                ly.active = false;
                        al::Layer nl{};
                        nl.layer_id = max_id + 1u;
                        nl.uid = uid;
                        nl.name = "Layer " + std::to_string(count + 1u);
                        nl.mode = al::LayerMode(std::clamp(int((*pose)[2]), 0, 1));
                        nl.mask = al::LayerMask(
                            std::clamp(int((*pose)[3]), 0, int(al::LayerMask::Count) - 1));
                        nl.order = count;
                        nl.weight = 1.0f;
                        nl.active = true;
                        next->layers.push_back(std::move(nl));
                    }
                } else if (op == dolly::kAnimLayerOpDelete) {
                    next->layers.erase(
                        std::remove_if(next->layers.begin(), next->layers.end(),
                                       [&](const al::Layer& ly) {
                                           return ly.uid == uid && ly.layer_id == lid;
                                       }),
                        next->layers.end());
                } else if (op == dolly::kAnimLayerOpSelect) {
                    for (auto& ly : next->layers)
                        if (ly.uid == uid)
                            ly.active = (lid != 0 && ly.layer_id == lid);
                } else if (al::Layer* ly = find_mut(lid)) {
                    if (op == dolly::kAnimLayerOpSetMode)
                        ly->mode = al::LayerMode(std::clamp(int((*pose)[2]), 0, 1));
                    else if (op == dolly::kAnimLayerOpSetMask)
                        ly->mask = al::LayerMask(
                            std::clamp(int((*pose)[2]), 0, int(al::LayerMask::Count) - 1));
                    else if (op == dolly::kAnimLayerOpSetWeight)
                        ly->weight = float(std::clamp((*pose)[2], 0.0, 1.0));
                    else if (op == dolly::kAnimLayerOpToggleMute)
                        ly->muted = !ly->muted;
                    else if (op == dolly::kAnimLayerOpToggleSolo)
                        ly->solo = !ly->solo;
                    else if (op == dolly::kAnimLayerOpToggleLock)
                        ly->locked = !ly->locked;
                    else if (op == dolly::kAnimLayerOpSetWeightKey) {
                        const double t_s = std::max(0.0, (*pose)[2]);
                        const float w = float(std::clamp((*pose)[3], 0.0, 1.0));
                        const std::uint32_t ez = std::uint32_t(std::clamp(int((*pose)[4]), 0, 2));
                        bool updated = false;
                        for (auto& wk : ly->weight_keys)
                            if (std::abs(wk.time - t_s) < 0.02) {
                                wk.weight = w;
                                wk.easing = ez;
                                updated = true;
                                break;
                            }
                        if (!updated)
                            ly->weight_keys.push_back({t_s, w, ez});
                        std::sort(ly->weight_keys.begin(), ly->weight_keys.end(),
                                  [](const al::WeightKey& a, const al::WeightKey& b) {
                                      return a.time < b.time;
                                  });
                    } else if (op == dolly::kAnimLayerOpDeleteWeightKey) {
                        const double t_s = (*pose)[2];
                        ly->weight_keys.erase(
                            std::remove_if(ly->weight_keys.begin(), ly->weight_keys.end(),
                                           [&](const al::WeightKey& wk) {
                                               return std::abs(wk.time - t_s) < 0.05;
                                           }),
                            ly->weight_keys.end());
                    } else if (op == dolly::kAnimLayerOpResetKeys) {
                        ly->pose_keys.clear();
                        ly->weight_keys.clear();
                    }
                }
                dolly::editor_set_anim_layers_snapshot_for_test(next);
            }
            break;
        case A::SceneCurveSculpt:
            break;
        case A::SetPovSmoothing:
            if (pose) {
                auto cfg = dolly::editor_pov_smooth_config();
                const auto op = std::uint32_t(std::max(0.0, value));
                if (op == dolly::pov_smooth_wire::kOpReset) {
                    cfg = dolly::pov_smooth_wire::Config{};
                } else if (op == dolly::pov_smooth_wire::kOpSetCore) {
                    cfg.enabled = (*pose)[0] >= 0.5;
                    cfg.amount = float(std::clamp((*pose)[1], 0.0, 1.0));
                    cfg.lookahead_ms = float(std::clamp((*pose)[2], 0.0, 600.0));
                    cfg.shot_lock = (*pose)[3] >= 0.5;
                    cfg.shot_strength = float(std::clamp((*pose)[4], 0.0, 1.0));
                    cfg.limit_deg = float(std::clamp((*pose)[5], 0.0, 180.0));
                } else if (op == dolly::pov_smooth_wire::kOpSetFine) {
                    cfg.small_jitter = float(std::clamp((*pose)[0], 0.0, 1.0));
                    cfg.flick_guard = float(std::clamp((*pose)[1], 0.0, 1.0));
                    cfg.steps = float(std::clamp((*pose)[2], 0.0, 1.0));
                    cfg.landing = float(std::clamp((*pose)[3], 0.0, 1.0));
                    cfg.lean = float(std::clamp((*pose)[4], 0.0, 1.0));
                }
                cfg.sequence += 2u;
                dolly::editor_set_pov_smooth_config_for_test(&cfg);
            }
            break;
        case A::SetPhysicalShake:
            if (pose) {
                auto cfg = dolly::editor_phys_shake_config();
                const auto op = std::uint32_t(std::max(0.0, value));
                if (op == dolly::phys_shake_wire::kOpSetParams) {
                    cfg.amount = std::clamp((*pose)[0], 0.0, 3.0);
                    cfg.weight_kg = std::clamp((*pose)[1], 0.2, 25.0);
                    cfg.momentum = std::clamp((*pose)[2], 0.0, 2.0);
                    cfg.steps = std::clamp((*pose)[3], 0.0, 3.0);
                    cfg.sway = std::clamp((*pose)[4], 0.0, 3.0);
                    cfg.hands = std::clamp((*pose)[5], 0.0, 3.0);
                    cfg.breathing = std::clamp((*pose)[6], 0.0, 3.0);
                } else if (op == dolly::phys_shake_wire::kOpSetFlags) {
                    cfg.enabled = (*pose)[0] >= 0.5;
                    cfg.match_fov = (*pose)[1] >= 0.5;
                    cfg.roll = std::clamp((*pose)[2], 0.0, 3.0);
                    cfg.apply_mask = std::uint32_t(std::clamp(int((*pose)[3]), 0, 15));
                    cfg.seed = std::uint32_t(std::clamp(int((*pose)[4]), 1, 9999));
                } else if (op == dolly::phys_shake_wire::kOpApplyRecipe) {
                    const int pre = std::clamp(int(std::lround((*pose)[0])), 0, 4);
                    cfg.enabled = (pre != 0);
                    cfg.physical_mode = (pre != 0);
                    static constexpr double kRecAmt[5]{0.0, 1.0, 0.8, 0.9, 1.6};
                    static constexpr double kRecWt[5]{2.5, 2.5, 4.5, 2.2, 1.2};
                    static constexpr double kRecMom[5]{0.25, 0.30, 0.15, 0.45, 0.85};
                    static constexpr double kRecStp[5]{0.0, 0.15, 0.0, 1.15, 0.40};
                    cfg.amount = kRecAmt[pre];
                    cfg.weight_kg = kRecWt[pre];
                    cfg.momentum = kRecMom[pre];
                    cfg.steps = kRecStp[pre];
                } else if (op == dolly::phys_shake_wire::kOpAddKnock) {
                    if (cfg.knock_count < dolly::phys_shake_wire::kMaxKnocks) {
                        auto& k = cfg.knocks[cfg.knock_count++];
                        k.time = std::clamp((*pose)[0], 0.0, 36000.0);
                        k.kind = dolly::phys_shake_wire::KnockKind(
                            std::clamp(int(std::lround((*pose)[1])), 0, 2));
                        k.strength = std::clamp((*pose)[2], 0.0, 3.0);
                        k.duration = std::clamp((*pose)[3], 0.05, 10.0);
                        k.seed = std::uint32_t(std::clamp(int((*pose)[4]), 1, 9999));
                    }
                } else if (op == dolly::phys_shake_wire::kOpDeleteKnock) {
                    const auto idx = std::uint32_t(std::max(0.0, (*pose)[0]));
                    if (idx < cfg.knock_count) {
                        for (std::uint32_t i = idx + 1u; i < cfg.knock_count; ++i)
                            cfg.knocks[i - 1u] = cfg.knocks[i];
                        --cfg.knock_count;
                    }
                } else if (op == dolly::phys_shake_wire::kOpClearKnocks) {
                    cfg.knock_count = 0u;
                }
                cfg.sequence += 2u;
                dolly::editor_set_phys_shake_config_for_test(&cfg);
            }
            break;
        case A::SetProjectileFollowV2:
            if (pose) {
                auto cfg = dolly::editor_proj_follow_v2_config();
                const auto op = std::uint32_t(std::max(0.0, value));
                if (op == dolly::proj_follow_wire::kOpSetSlotsAndTiming) {
                    const auto mask = std::uint32_t(std::max(0.0, (*pose)[0])) &
                                      dolly::proj_follow_wire::kSlotAll;
                    cfg.slot_mask = mask ? mask : dolly::proj_follow_wire::kSlotAll;
                    cfg.blend_in_s = float(std::clamp((*pose)[1], 0.0, 5.0));
                    cfg.blend_out_s = float(std::clamp((*pose)[2], 0.0, 5.0));
                    cfg.hold_s = float(std::clamp((*pose)[3], 0.0, 10.0));
                    cfg.particle_fallback = (*pose)[4] >= 0.5;
                } else if (op == dolly::proj_follow_wire::kOpSetAiming) {
                    cfg.attach_aiming = (*pose)[0] >= 0.5;
                    cfg.aiming_offset[0] = float(std::clamp((*pose)[1], -500.0, 500.0));
                    cfg.aiming_offset[1] = float(std::clamp((*pose)[2], -500.0, 500.0));
                    cfg.aiming_offset[2] = float(std::clamp((*pose)[3], -500.0, 500.0));
                    cfg.aiming_fov = float(std::clamp((*pose)[4], 0.0, 150.0));
                    cfg.aiming_zoom_game = (*pose)[5] >= 0.5;
                    cfg.aiming_blend_s = float(std::clamp((*pose)[6], 0.0, 3.0));
                } else if (op == dolly::proj_follow_wire::kOpSetAimingRot) {
                    cfg.aiming_rotate[0] = float(std::clamp((*pose)[0], -180.0, 180.0));
                    cfg.aiming_rotate[1] = float(std::clamp((*pose)[1], -180.0, 180.0));
                    cfg.aiming_rotate[2] = float(std::clamp((*pose)[2], -180.0, 180.0));
                    cfg.aiming_hold_s = float(std::clamp((*pose)[3], 0.0, 5.0));
                } else if (op == dolly::proj_follow_wire::kOpSetInvertMap) {
                    cfg.invert_map = (*pose)[0] >= 0.5;
                    if (auto cur_m = dolly::editor_map_edit_snapshot()) {
                        auto next_m = std::make_shared<dolly::map_edit_wire::Config>(*cur_m);
                        next_m->invert_map = cfg.invert_map;
                        next_m->sequence += 2u;
                        dolly::editor_set_map_edit_snapshot_for_test(next_m);
                    }
                }
                cfg.sequence += 2u;
                dolly::editor_set_proj_follow_v2_config_for_test(&cfg);
            }
            break;
        case A::MapEditAction:
            if (pose) {
                auto cur = dolly::editor_map_edit_snapshot();
                auto next = cur ? std::make_shared<dolly::map_edit_wire::Config>(*cur)
                                : std::make_shared<dolly::map_edit_wire::Config>();
                const auto op = std::uint32_t(std::max(0.0, value));
                auto find_uid = [&](std::uint32_t uid) -> int {
                    for (std::uint32_t i = 0; i < next->count; ++i)
                        if (next->rows[i].uid == uid)
                            return int(i);
                    return -1;
                };
                auto find_key = [&](std::uint64_t key) -> int {
                    for (std::uint32_t i = 0; i < next->count; ++i)
                        if (next->rows[i].piece_key == key)
                            return int(i);
                    return -1;
                };
                auto next_map_uid = [&]() -> std::uint32_t {
                    std::uint32_t mx = 0u;
                    for (std::uint32_t i = 0; i < next->count; ++i)
                        mx = std::max(mx, next->rows[i].uid);
                    return mx + 1u;
                };
                if (op == dolly::map_edit_wire::kOpTogglePiecePick) {
                    next->piece_pick_mode = (*pose)[0] >= 0.5;
                    if (next->piece_pick_mode)
                        next->lamp_pick_mode = false;
                } else if (op == dolly::map_edit_wire::kOpToggleLampPick) {
                    next->lamp_pick_mode = (*pose)[0] >= 0.5;
                    if (next->lamp_pick_mode)
                        next->piece_pick_mode = false;
                } else if (op == dolly::map_edit_wire::kOpSelectUid) {
                    const auto uid = std::uint32_t(std::max(0.0, (*pose)[0]));
                    next->selected_index = uid ? find_uid(uid) : -1;
                } else if (op == dolly::map_edit_wire::kOpSelectOrTouch) {
                    const std::uint64_t key =
                        std::uint64_t(std::uint32_t((*pose)[0])) |
                        (std::uint64_t(std::uint32_t((*pose)[1])) << 32);
                    int idx = find_key(key);
                    if (idx < 0 && next->count < dolly::map_edit_wire::kMaxEdits) {
                        idx = int(next->count++);
                        auto& r = next->rows[std::size_t(idx)];
                        r = {};
                        r.piece_key = key ? key : 1ull;
                        r.uid = next_map_uid();
                        r.kind = std::uint8_t((*pose)[2] >= 0.5 ? 1 : 0);
                        r.orig_pos[0] = r.pos[0] = float((*pose)[3]);
                        r.orig_pos[1] = r.pos[1] = float((*pose)[4]);
                        r.orig_pos[2] = r.pos[2] = float((*pose)[5]);
                        const std::uint64_t sp = std::uint64_t(std::max(0.0, (*pose)[6]));
                        r.orig_size[0] = float(sp & 0xFFFFu);
                        r.orig_size[1] = float((sp >> 16) & 0xFFFFu);
                        r.orig_size[2] = float((sp >> 32) & 0xFFFFu);
                        r.scale = 1.0f;
                        std::snprintf(r.label, sizeof(r.label), "Piece %u", r.uid);
                    }
                    next->selected_index = idx;
                } else if (op == dolly::map_edit_wire::kOpSetHidden) {
                    const int idx = find_uid(std::uint32_t(std::max(0.0, (*pose)[0])));
                    if (idx >= 0)
                        next->rows[std::size_t(idx)].hidden = (*pose)[1] >= 0.5;
                } else if (op == dolly::map_edit_wire::kOpTransform) {
                    if (next->selected_index >= 0 &&
                        std::uint32_t(next->selected_index) < next->count) {
                        auto& r = next->rows[std::size_t(next->selected_index)];
                        for (int a = 0; a < 3; ++a) {
                            r.pos[a] = float((*pose)[std::size_t(a)]);
                            r.angles[a] = float((*pose)[std::size_t(3 + a)]);
                        }
                        r.scale = float(std::clamp((*pose)[6], 0.05, 20.0));
                        r.transformed = true;
                    }
                } else if (op == dolly::map_edit_wire::kOpResetOne) {
                    const int idx = find_uid(std::uint32_t(std::max(0.0, (*pose)[0])));
                    if (idx >= 0) {
                        for (std::uint32_t i = std::uint32_t(idx) + 1u; i < next->count; ++i)
                            next->rows[i - 1u] = next->rows[i];
                        --next->count;
                        if (next->selected_index == idx)
                            next->selected_index = -1;
                        else if (next->selected_index > idx)
                            --next->selected_index;
                    }
                } else if (op == dolly::map_edit_wire::kOpRestoreAllPieces) {
                    std::uint32_t dst = 0u;
                    for (std::uint32_t i = 0; i < next->count; ++i)
                        if (next->rows[i].kind != dolly::map_edit_wire::kKindPiece)
                            next->rows[dst++] = next->rows[i];
                    next->count = dst;
                    next->selected_index = -1;
                } else if (op == dolly::map_edit_wire::kOpToggleLampMute) {
                    const std::uint64_t key =
                        std::uint64_t(std::uint32_t((*pose)[0])) |
                        (std::uint64_t(std::uint32_t((*pose)[1])) << 32);
                    const int idx = find_key(key);
                    if (idx >= 0) {
                        for (std::uint32_t i = std::uint32_t(idx) + 1u; i < next->count; ++i)
                            next->rows[i - 1u] = next->rows[i];
                        --next->count;
                        if (next->selected_index == idx)
                            next->selected_index = -1;
                        else if (next->selected_index > idx)
                            --next->selected_index;
                    } else if (next->count < dolly::map_edit_wire::kMaxEdits) {
                        auto& r = next->rows[next->count++];
                        r = {};
                        r.piece_key = key ? key : 1ull;
                        r.uid = next_map_uid();
                        r.kind = dolly::map_edit_wire::kKindLamp;
                        r.hidden = true;
                        r.orig_pos[0] = r.pos[0] = float((*pose)[2]);
                        r.orig_pos[1] = r.pos[1] = float((*pose)[3]);
                        r.orig_pos[2] = r.pos[2] = float((*pose)[4]);
                        const float rad = float(std::max(16.0, (*pose)[5]));
                        r.orig_size[0] = r.orig_size[1] = r.orig_size[2] = rad;
                        r.scale = 1.0f;
                        std::snprintf(r.label, sizeof(r.label), "Lamp %u", r.uid);
                    }
                } else if (op == dolly::map_edit_wire::kOpRestoreAllLamps) {
                    std::uint32_t dst = 0u;
                    for (std::uint32_t i = 0; i < next->count; ++i)
                        if (next->rows[i].kind != dolly::map_edit_wire::kKindLamp)
                            next->rows[dst++] = next->rows[i];
                    next->count = dst;
                    next->all_lights_off = false;
                    if (next->selected_index >= int(next->count))
                        next->selected_index = -1;
                } else if (op == dolly::map_edit_wire::kOpToggleAllLightsOff) {
                    next->all_lights_off = ((*pose)[0] >= 0.5);
                    if (next->all_lights_off)
                        next->lamp_pick_mode = false;
                }
                next->sequence += 2u;
                dolly::editor_set_map_edit_snapshot_for_test(next);
            }
            break;
        case A::ExportVnmClipMod:
            std::snprintf(snapshot.message, sizeof(snapshot.message),
                          "Exported animation mod .vpk (preview).");
            break;
        case A::UnifiedTimelineHistory:
            if (value < 0.5 && !g_state.undo_stack.empty()) {
                CameraHistoryState cur;
                cur.poses = g_state.cam_poses;
                cur.times = g_state.cam_times;
                cur.eases = g_state.cam_eases;
                cur.ticks = g_state.cam_ticks;
                cur.selected = snapshot.selected_camera;
                if (dolly::shot_timing_stub)
                    cur.speed_keys = dolly::shot_timing_stub->keys;
                g_state.redo_stack.push_back(std::move(cur));
                const auto prev = std::move(g_state.undo_stack.back());
                g_state.undo_stack.pop_back();
                g_state.cam_poses = prev.poses;
                g_state.cam_times = prev.times;
                g_state.cam_eases = prev.eases;
                g_state.cam_ticks = prev.ticks;
                snapshot.selected_camera = prev.selected;
                camera_revision_stub += 2;
                publish_preview_curves();
                publish_preview_speed_timing(prev.speed_keys);
            } else if (value >= 0.5 && !g_state.redo_stack.empty()) {
                CameraHistoryState cur;
                cur.poses = g_state.cam_poses;
                cur.times = g_state.cam_times;
                cur.eases = g_state.cam_eases;
                cur.ticks = g_state.cam_ticks;
                cur.selected = snapshot.selected_camera;
                if (dolly::shot_timing_stub)
                    cur.speed_keys = dolly::shot_timing_stub->keys;
                g_state.undo_stack.push_back(std::move(cur));
                const auto next = std::move(g_state.redo_stack.back());
                g_state.redo_stack.pop_back();
                g_state.cam_poses = next.poses;
                g_state.cam_times = next.times;
                g_state.cam_eases = next.eases;
                g_state.cam_ticks = next.ticks;
                snapshot.selected_camera = next.selected;
                camera_revision_stub += 2;
                publish_preview_curves();
                publish_preview_speed_timing(next.speed_keys);
            }
            break;
        case A::SetActorLook:
            if (pose) {
                namespace al = dolly::actor_look_wire;
                const auto cur = dolly::editor_actor_look_snapshot();
                auto next = cur ? std::make_shared<al::Config>(*cur)
                                : std::make_shared<al::Config>();
                const std::uint32_t op = static_cast<std::uint32_t>(value);
                const std::uint32_t uid = static_cast<std::uint32_t>((*pose)[0]);
                auto find_or_add = [&](std::uint32_t id) -> al::Row* {
                    for (std::uint32_t i = 0; i < next->count; ++i)
                        if (next->rows[i].uid == id)
                            return &next->rows[i];
                    if (next->count >= al::kMaxSlots)
                        return nullptr;
                    next->rows[next->count] = al::default_row(id);
                    return &next->rows[next->count++];
                };
                if (op == al::kOpReset) {
                    if (uid == al::kUidMasterSentinel || (*pose)[1] >= 0.5) {
                        next->count = 0;
                    } else {
                        std::uint32_t dst = 0;
                        for (std::uint32_t i = 0; i < next->count; ++i)
                            if (next->rows[i].uid != uid)
                                next->rows[dst++] = next->rows[i];
                        next->count = dst;
                    }
                } else if (op == al::kOpSetEnabled) {
                    if (auto* r = find_or_add(uid)) {
                        if ((*pose)[1] >= 0.5)
                            r->flags |= al::kFlagEnabled;
                        else
                            r->flags &= ~al::kFlagEnabled;
                    }
                } else if (op == al::kOpSetPreset) {
                    if (auto* r = find_or_add(uid))
                        *r = al::preset_row(static_cast<std::uint32_t>((*pose)[1]), uid);
                } else if (op == al::kOpSetTint) {
                    if (auto* r = find_or_add(uid)) {
                        r->flags |= al::kFlagEnabled;
                        r->tint_rgb[0] = float((*pose)[1]);
                        r->tint_rgb[1] = float((*pose)[2]);
                        r->tint_rgb[2] = float((*pose)[3]);
                        r->tint_strength = float((*pose)[4]);
                    }
                } else if (op == al::kOpSetEmissive) {
                    if (auto* r = find_or_add(uid)) {
                        r->flags |= al::kFlagEnabled;
                        r->emissive_rgb[0] = float((*pose)[1]);
                        r->emissive_rgb[1] = float((*pose)[2]);
                        r->emissive_rgb[2] = float((*pose)[3]);
                        r->emissive_strength = float((*pose)[4]);
                    }
                } else if (op == al::kOpSetRim) {
                    if (auto* r = find_or_add(uid)) {
                        r->flags |= al::kFlagEnabled;
                        r->rim_rgb[0] = float((*pose)[1]);
                        r->rim_rgb[1] = float((*pose)[2]);
                        r->rim_rgb[2] = float((*pose)[3]);
                        r->rim_strength = float((*pose)[4]);
                        r->rim_power = float((*pose)[5]);
                        if (r->rim_strength > 1e-4f)
                            r->flags |= al::kFlagFresnelRim;
                        else
                            r->flags &= ~al::kFlagFresnelRim;
                    }
                } else if (op == al::kOpSetSurface) {
                    if (auto* r = find_or_add(uid)) {
                        r->flags |= al::kFlagEnabled;
                        r->roughness_bias = float((*pose)[1]);
                        r->metallic = float((*pose)[2]);
                        r->outline_width = float((*pose)[3]);
                        r->toon_bands = static_cast<std::uint32_t>((*pose)[4]);
                        if (r->outline_width > 1e-3f)
                            r->flags |= al::kFlagOutline;
                        else
                            r->flags &= ~al::kFlagOutline;
                        if (r->toon_bands >= 2u)
                            r->flags |= al::kFlagCel;
                        else
                            r->flags &= ~al::kFlagCel;
                    }
                } else if (op == al::kOpSetGrade) {
                    if (auto* r = find_or_add(uid)) {
                        r->flags |= al::kFlagEnabled;
                        r->exposure = float((*pose)[1]);
                        r->saturation = float((*pose)[2]);
                        r->contrast = float((*pose)[3]);
                    }
                } else if (op == al::kOpSetFlags) {
                    if (auto* r = find_or_add(uid))
                        r->flags = static_cast<std::uint32_t>((*pose)[1]) & al::kFlagMask;
                } else if (op == al::kOpSetShadowTint) {
                    if (auto* r = find_or_add(uid)) {
                        r->flags |= al::kFlagEnabled;
                        r->shadow_tint_rgb[0] = float((*pose)[1]);
                        r->shadow_tint_rgb[1] = float((*pose)[2]);
                        r->shadow_tint_rgb[2] = float((*pose)[3]);
                    }
                }
                next->sequence += 2u;
                dolly::editor_set_actor_look_for_test(next);
            }
            break;
        case A::SetDxrSun:
            if (pose) {
                namespace dxr = dolly::dxr_sun_wire;
                const auto cur = dolly::editor_dxr_sun_snapshot();
                auto next = cur ? std::make_shared<dxr::Config>(*cur)
                                : std::make_shared<dxr::Config>();
                const std::uint32_t op = static_cast<std::uint32_t>(value);
                if (op == dxr::kOpReset) {
                    *next = dxr::Config{};
                } else if (op == dxr::kOpSetEnabled) {
                    if ((*pose)[0] >= 0.5)
                        next->flags |= dxr::kFlagEnabled;
                    else
                        next->flags &= ~dxr::kFlagEnabled;
                } else if (op == dxr::kOpSetPreset) {
                    const std::uint32_t p = static_cast<std::uint32_t>((*pose)[0]);
                    const bool en = (*pose)[1] >= 0.0 ? ((*pose)[1] >= 0.5) : next->enabled();
                    *next = dxr::preset_config(p, en);
                } else if (op == dxr::kOpSetAngles) {
                    next->preset = dxr::kPresetCustom;
                    next->azimuth_deg = float((*pose)[0]);
                    next->elevation_deg = float((*pose)[1]);
                    next->softness_deg = float((*pose)[2]);
                } else if (op == dxr::kOpSetLook) {
                    next->preset = dxr::kPresetCustom;
                    next->shadow_darkness = float((*pose)[0]);
                    next->sun_intensity = float((*pose)[1]);
                    next->bounce_lift = float((*pose)[2]);
                } else if (op == dxr::kOpSetSunColor) {
                    next->preset = dxr::kPresetCustom;
                    next->sun_color_rgb[0] = float((*pose)[0]);
                    next->sun_color_rgb[1] = float((*pose)[1]);
                    next->sun_color_rgb[2] = float((*pose)[2]);
                } else if (op == dxr::kOpSetShadowTint) {
                    next->preset = dxr::kPresetCustom;
                    next->shadow_tint_rgb[0] = float((*pose)[0]);
                    next->shadow_tint_rgb[1] = float((*pose)[1]);
                    next->shadow_tint_rgb[2] = float((*pose)[2]);
                }
                next->sequence += 2u;
                dolly::editor_set_dxr_sun_for_test(next);
            }
            break;
        default:
            break;
        }
    };
}

static void draw_preview_3d_backdrop(const dolly::EditorSnapshot& s, const ImVec2& sz,
                                     bool show_grid) {
    auto* bg = ImGui::GetBackgroundDrawList();
    bg->AddRectFilledMultiColor(ImVec2(0, 0), sz, IM_COL32(18, 21, 28, 255),
                                IM_COL32(23, 25, 34, 255), IM_COL32(12, 13, 18, 255),
                                IM_COL32(14, 16, 22, 255));

    const dolly::VisualizationView view{s.pose, std::clamp(s.horizontal_fov, 25.0, 135.0),
                                        double(sz.x), double(sz.y), 1.0};
    auto proj = [&](double x, double y, double z, ImVec2& out) -> bool {
        dolly::VisualizationPoint pt{};
        if (!dolly::project_visualization_point(view, {x, y, z}, pt))
            return false;
        out = ImVec2(float(pt.x), float(pt.y));
        return std::isfinite(out.x) && std::isfinite(out.y);
    };

    if (show_grid) {
        // 3D perspective floor grid on z = 0 (-600..600 u, 60 u step) + RGB origin axes.
        for (int g = -600; g <= 600; g += 60) {
            const bool major = (g % 180 == 0);
            const ImU32 col = major ? IM_COL32(255, 255, 255, 22) : IM_COL32(255, 255, 255, 10);
            ImVec2 a, b;
            if (proj(double(g), -600.0, 0.0, a) && proj(double(g), 600.0, 0.0, b))
                bg->AddLine(a, b, col, major ? 1.2f : 1.0f);
            if (proj(-600.0, double(g), 0.0, a) && proj(600.0, double(g), 0.0, b))
                bg->AddLine(a, b, col, major ? 1.2f : 1.0f);
        }
        ImVec2 o0, ox, oy, oz;
        if (proj(0, 0, 0, o0)) {
            if (proj(120, 0, 0, ox)) bg->AddLine(o0, ox, IM_COL32(235, 102, 97, 130), 1.5f);
            if (proj(0, 120, 0, oy)) bg->AddLine(o0, oy, IM_COL32(107, 212, 138, 130), 1.5f);
            if (proj(0, 0, 90, oz)) bg->AddLine(o0, oz, IM_COL32(105, 152, 238, 130), 1.5f);
        }
    }

    // Draw simple 3D silhouettes for placed Scene items so Stage view feels alive.
    const auto& sb = dolly::scene_sandbox_stub;
    for (unsigned i = 0; i < sb.count; ++i) {
        const auto& it = sb.items[i];
        if (!it.visible())
            continue;
        const bool sel = (i == sb.selected);
        const ImU32 col = it.is_light ? IM_COL32(240, 212, 130, sel ? 220 : 120)
                          : it.rig()  ? IM_COL32(215, 224, 240, sel ? 220 : 130)
                                      : IM_COL32(166, 174, 188, sel ? 210 : 110);
        const double x = it.position[0], y = it.position[1], z = it.position[2];
        const double h = it.rig() ? 76.0 : (it.is_light ? 20.0 : 38.0);
        const double r = it.rig() ? 18.0 : (it.is_light ? 12.0 : 22.0);
        ImVec2 base, top;
        if (proj(x, y, z, base) && proj(x, y, z + h, top)) {
            bg->AddLine(base, top, col, sel ? 2.2f : 1.5f);
            if (it.rig()) {
                ImVec2 shL, shR, head;
                if (proj(x, y - r, z + h * 0.72, shL) && proj(x, y + r, z + h * 0.72, shR))
                    bg->AddLine(shL, shR, col, sel ? 2.0f : 1.4f);
                if (proj(x, y, z + h * 0.92, head))
                    bg->AddCircle(head, std::clamp(std::abs(base.y - top.y) * 0.14f, 4.0f, 16.0f),
                                  col, 16, 1.5f);
            } else {
                ImVec2 c0, c1, c2, c3;
                if (proj(x - r, y - r, z, c0) && proj(x + r, y - r, z, c1) &&
                    proj(x + r, y + r, z, c2) && proj(x - r, y + r, z, c3)) {
                    ImVec2 pts[4]{c0, c1, c2, c3};
                    bg->AddPolyline(pts, 4, col, ImDrawFlags_Closed, sel ? 1.8f : 1.2f);
                }
            }
            if (it.name[0])
                bg->AddText(ImVec2(top.x + 8.0f, top.y - 8.0f),
                            sel ? IM_COL32(255, 255, 255, 210) : IM_COL32(180, 185, 195, 140),
                            it.name);
        }
    }
}

static int kara_overlay_preview_window() {
    using namespace preview_app;
    SetProcessDPIAware();

    wchar_t exe_path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    std::filesystem::path ini_path =
        std::filesystem::path(exe_path).parent_path() / L"preview-layout.ini";
    SetEnvironmentVariableW(L"DOLLY_UI_LAYOUT_FILE", ini_path.c_str());

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = preview_wndproc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = L"DollyOverlayPreviewClass";
    RegisterClassExW(&wc);

    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int avail_w = std::max(1024, int(work.right - work.left) - 40);
    const int avail_h = std::max(640, int(work.bottom - work.top) - 40);
    const int win_w = std::min(1680, avail_w);
    const int win_h = std::min(945, avail_h);

    HWND hwnd = CreateWindowW(
        wc.lpszClassName,
        L"Deadlock Dolly - Overlay Preview (F2: Reset Replay/Stage | F4: Reduced Motion | F5: Reset Layout)",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, win_w, win_h, nullptr, nullptr,
        wc.hInstance, nullptr);
    if (!hwnd)
        return 1;

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL fl{};
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd, &g_swap,
        &g_dev, &fl, &g_ctx);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
                                           D3D11_SDK_VERSION, &sd, &g_swap, &g_dev, &fl, &g_ctx);
    }
    if (FAILED(hr)) {
        DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }
    create_rtv();
    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    dolly::OverlayPanel panel;
    panel.style_panel();
    panel.initialize_layout();
    const float preview_dpi = std::clamp(ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd), 1.0f, 2.5f);
    panel.load_panel_fonts(preview_dpi);
    panel.set_display_dpi_scale(preview_dpi);
    io.Fonts->Build();

    ImTextureID background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(g_dev));
    bool sample_stage = false;
    bool reduced_motion = false;
    populate_kara_sample_data(sample_stage);
    install_kara_preview_handlers(panel);

    MSG msg{};
    bool running = true;
    while (running) {
        while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT)
                running = false;
        }
        if (!running)
            break;

        if (g_resize_w != 0 && g_resize_h != 0) {
            cleanup_rtv();
            g_swap->ResizeBuffers(0, g_resize_w, g_resize_h, DXGI_FORMAT_UNKNOWN, 0);
            g_resize_w = g_resize_h = 0;
            create_rtv();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        const double dt = std::clamp(double(io.DeltaTime), 0.0, 0.05);
        snapshot.view_width = unsigned(std::max(1.0f, io.DisplaySize.x));
        snapshot.view_height = unsigned(std::max(1.0f, io.DisplaySize.y));
        snapshot.stage = (panel.rail_mode() == 1);

        // Live simulated Replay playback & In..Out loop wrap.
        if (!snapshot.paused) {
            g_state.tick_accum += snapshot.playback_speed * 64.0 * dt;
            const auto step = std::int64_t(g_state.tick_accum);
            if (step > 0) {
                g_state.tick_accum -= double(step);
                snapshot.tick += step;
                if (const auto ws = dolly::editor_demo_workspace_snapshot();
                    ws && ws->complete() && ws->loop_on() && snapshot.tick >= ws->out_tick) {
                    snapshot.tick = ws->in_tick;
                } else if (snapshot.tick > 146926) {
                    snapshot.tick = 3389;
                }
            }
        }
        // Live simulated Cinematic playback along the curve.
        if (snapshot.playing && snapshot.duration > 0.05) {
            snapshot.playhead += dt * snapshot.playback_speed;
            if (snapshot.playhead >= snapshot.duration) {
                snapshot.playhead = 0.0;
                snapshot.playing = false;
                snapshot.paused = true;
            }
        }
        // Live simulated Anim playhead clock (syncs both anim_clock_stub and timeline->playhead).
        {
            auto& clk = dolly::scene_sandbox_runtime::anim_clock_stub;
            clk.running = clk.playing || clk.scrubbing;
            if (clk.playing && clk.duration > 0.0f) {
                clk.time += dt * snapshot.playback_speed;
                if (clk.time >= double(clk.duration)) {
                    if (clk.loop)
                        clk.time = std::fmod(clk.time, double(clk.duration));
                    else {
                        clk.time = double(clk.duration);
                        clk.playing = false;
                        clk.running = false;
                    }
                }
                if (dolly::anim_timeline_stub) {
                    auto next =
                        std::make_shared<dolly::anim::Timeline>(*dolly::anim_timeline_stub);
                    next->playhead = float(clk.time);
                    dolly::anim_timeline_stub = next;
                }
            }
        }

        // Preview-only convenience hotkeys.
        if (!io.WantTextInput) {
            if (ImGui::IsKeyPressed(ImGuiKey_F2)) {
                sample_stage = !sample_stage;
                populate_kara_sample_data(sample_stage);
                panel.set_rail_mode(sample_stage ? 1 : 0, true);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_F4)) {
                reduced_motion = !reduced_motion;
                const char* ini = reduced_motion ? "[DollyUI][Preferences]\nReducedMotion=1\n"
                                                 : "[DollyUI][Preferences]\nReducedMotion=0\n";
                ImGui::LoadIniSettingsFromMemory(ini);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_F5)) {
                ImGui::LoadIniSettingsFromMemory(
                    "[DollyUI][RailLayout]\n"
                    "ReplayLeft=0,1,2,3,11,15,5\n"
                    "ReplayRight=12,14,4\n"
                    "StageLeft=6,10,11,8,7\n"
                    "StageRight=13,14,15,4\n");
                ImGui::MarkIniSettingsDirty();
                panel.flush_layout(true);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Escape))
                panel.escape_rail_drawers();
        }

        draw_preview_3d_backdrop(snapshot, io.DisplaySize, panel.stage_floor_grid());

        panel.draw_sandbox_scene(snapshot);
        panel.draw_rail(snapshot, background);
        panel.draw_camera_pip(snapshot);
        panel.flush_layout(false);

        ImGui::Render();
        const float clear[] = {0.07f, 0.08f, 0.11f, 1.0f};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0);
    }

    // Clear hooks before shutdown so nothing references stack-local panel.
    dolly::preview_action_hook = nullptr;
    dolly::preview_pip_jump_hook = nullptr;
    dolly::preview_framing_hook = nullptr;
    dolly::preview_replay_events_hook = nullptr;
    dolly::preview_lite_info_hook = nullptr;
    dolly::preview_roster_hook = nullptr;

    panel.flush_layout(true);
    if (background)
        reinterpret_cast<ID3D11ShaderResourceView*>(background)->Release();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext(ctx);
    cleanup_rtv();
    if (g_swap)
        g_swap->Release();
    if (g_ctx)
        g_ctx->Release();
    if (g_dev)
        g_dev->Release();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}
