#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "dolly_confetti.hpp"
#include "dolly_weather_state.hpp"
#include "dolly_weather_runtime.hpp"
#include "dolly_lens_rain_runtime.hpp"
#include "dolly_lens_rain_wire.hpp"
#include "dolly_post_fx_runtime.hpp"
#include "dolly_post_fx_wire.hpp"
#include "dolly_fx_filter_wire.hpp"
#include "dolly_demo_workspace_wire.hpp"
#include "dolly_light_mount.hpp"
#include "dolly_killfeed_wire.hpp"
#include <windows.h>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include "MinHook.h"
#include "dolly_editor.hpp"
#include "dolly_sandbox_catalog.hpp"
#include "dolly_rig_appearance.hpp"
#include "dolly_lite.hpp"
#include "dolly_replay_events.hpp"
#include "dolly_bone_picker.hpp"
#include "dolly_flight.hpp"
#include "dolly_overlay.hpp"
#include "dolly_reshade.hpp"
#include "dolly_visualization_runtime.hpp"
#include "dolly_seqlock_win.hpp"
#include "dolly_boundless_look.hpp"
#include "dolly_camera_pip.hpp"
#include "dolly_player_capture.hpp"
#include "dolly_actor_look_dx11.hpp"
#include "dolly_dxr_sun_dx11.hpp"
namespace dolly {
// dolly_anim_panel.cpp (dolly_anim_keys.hpp): commit the Anim clock as the
// editor playhead before a keyable edit or a Stage capture.
void anim_sync_playhead(EditorAction action) noexcept;
namespace {
std::atomic<HWND> gWindow{nullptr};
std::atomic<bool> gConnected{false}, gOverlay{false}, gInput{false}, gFocused{false};
std::atomic<std::uint32_t> gStageStepFps{0};
std::atomic<EditorOwner> gOwner{EditorOwner::Disabled};
std::atomic<bool> gAnimCameraLock{false};
std::atomic<bool> gAnimCameraSolo{false};
std::atomic<EditorOwner> gReShadePriorOwner{EditorOwner::Unfocused};
std::atomic<unsigned> gReShadeDeferred{0};
std::shared_ptr<const EditorConfig> gConfig;
std::shared_ptr<const EditorDofConfig> gDofConfig;
std::shared_ptr<const EditorCitadelDofConfig> gCitadelDofConfig;
std::shared_ptr<const EditorFollowConfig> gFollowConfig;
std::shared_ptr<const EditorFramingGridConfig> gFramingGridConfig;
std::shared_ptr<const EditorLevelViewConfig> gLevelViewConfig;
std::shared_ptr<const EditorExtraKeysConfig> gExtraKeysConfig;
std::shared_ptr<const EditorCinemaConfig> gCinemaConfig;
std::shared_ptr<const cinema::ShakeKeysWire> gShakeKeysConfig;
std::atomic<bool> gLevelViewRequest{false};
std::mutex gOrbitMutex;
OrbitStep gOrbitPending{};
bool gOrbitHas = false;
double gPanelDollyFactor = 1.0;
double gPanelDollyDistance = 300.0;
bool gPanelDollyHas = false;
std::mutex gPipJumpMutex;
CameraPose gPipJumpPose{};
double gPipJumpLens = 0.0;
bool gPipJumpHas = false;
boundless_look::Controller gBoundlessLook;
std::shared_ptr<const EditorObjectConfig> gObjectConfig;
std::shared_ptr<const EditorCameraList> gCameraList;
// Scene sandbox v2: the raw wire block keeps the seqlock discipline and the
// decoded snapshot is what the UI and the runtime read.
std::shared_ptr<const SceneSandboxWireBlock> gSceneSandboxWire;
std::shared_ptr<const SceneSandboxConfig> gSceneSandboxConfig;
std::uint32_t gLightMountSequence = 0;
std::shared_ptr<const killfeed_wire::Config> gKillFeedConfig;
std::uint32_t gKillFeedSequence = 0;
std::shared_ptr<const render_queue_wire::Snapshot> gRenderQueueSnapshot;
std::uint32_t gRenderQueueSequence = 0;
std::shared_ptr<const custom_mesh_wire::Config> gCustomMeshConfig;
std::uint32_t gCustomMeshSequence = 0;
std::shared_ptr<const film_wire::Snapshot> gFilmStripSnapshot;
std::uint32_t gFilmStripSequence = 0;
std::shared_ptr<const phys_shake_wire::Config> gPhysShakeConfig;
std::uint32_t gPhysShakeSequence = 0;
std::shared_ptr<const pov_smooth_wire::Config> gPovSmoothConfig;
std::uint32_t gPovSmoothSequence = 0;
std::shared_ptr<const proj_follow_wire::Config> gProjFollowV2Config;
std::mutex gProjFollowTelemetryMutex;
proj_follow_runtime::LiveTelemetry gProjFollowTelemetry{};
std::uint32_t gProjFollowV2Sequence = 0;
std::shared_ptr<const map_edit_wire::Config> gMapEditConfig;
std::uint32_t gMapEditSequence = 0;
std::shared_ptr<const actor_look_wire::Config> gActorLookConfig;
std::uint32_t gActorLookSequence = 0;
std::shared_ptr<const dxr_sun_wire::Config> gDxrSunConfig;
std::uint32_t gDxrSunSequence = 0;
std::shared_ptr<const rig::PoseConfig> gSceneRigConfig;
std::uint32_t gSceneRigSequence = 0;
// DLYLAY01: additive 128 KiB Animation Layers page (polled strictly BEFORE DLYANM01).
std::shared_ptr<const anim_layers::LayerStack> gAnimLayersConfig;
std::uint32_t gAnimLayersSequence = 0;
// DLYDNS01: optional lossless dense animation sidecar bundle.
std::shared_ptr<const dense_anim::DenseBundle> gDenseAnimConfig;
// DLYANM01: the decoded animation timeline (the dock draws it, the runtime
// evaluates it every game tick).
std::shared_ptr<const anim::Timeline> gSceneAnimConfig;
std::uint32_t gSceneAnimSequence = 0;
// The DLYANM01 timeline as decoded; gSceneAnimConfig is this copy with
// fx_end set from the Stage FX cues, so an FX-only timeline still plays.
std::shared_ptr<const anim::Timeline> gSceneAnimDecoded;
// DLYFX001: the Stage FX cues in the Anim page's tail.
std::shared_ptr<const stage_fx::Config> gStageFxConfig;
std::uint32_t gStageFxSequence = 0;
// DLYFX003: additive Stage FX overflow cue page (cues 32..95).
std::shared_ptr<const stage_fx::ExtConfig> gStageFxExtConfig;
std::uint32_t gStageFxExtSequence = 0;
// DLYFX002: additive multi-CP animation tracks (CP0-CP3) after FX filter page.
std::shared_ptr<const stage_fx::CpConfig> gStageFxCpConfig;
std::uint32_t gStageFxCpSequence = 0;
// DLYCON01: additive Stage constraints page strictly after DLYFX002.
std::shared_ptr<const stage_constraints::Config> gStageConstraintsConfig;
std::uint32_t gStageConstraintsSequence = 0;
std::shared_ptr<const wave2::PostFxExt> gWave2PostFx;
std::uint32_t gWave2PostFxSeq = 0;
std::shared_ptr<const wave2::CameraExt> gWave2Camera;
std::uint32_t gWave2CameraSeq = 0;
std::shared_ptr<const wave2::ShaderCurvesWire> gWave2ShaderCurves;
std::uint32_t gWave2ShaderCurvesSeq = 0;
std::shared_ptr<const wave2::CutAttachBlockWire> gWave2CutAttach;
std::uint32_t gWave2CutAttachSeq = 0;
// DLYCUT01: the shot's cameras and cut strips, between DLYANM01 and DLYFX001.
std::shared_ptr<const camera_cuts::Config> gCameraCutsConfig;
std::shared_ptr<const EditorAnimAudioConfig> gAnimAudioConfig;
std::uint32_t gAnimAudioSequence = 0;
std::shared_ptr<const EditorAnimWaveConfig> gAnimWaveConfig;
std::uint32_t gAnimWaveSequence = 0;
std::shared_ptr<const EditorAnimBusConfig> gAnimBusConfig;
std::uint32_t gAnimBusSequence = 0;
// DLYPER01: the Stage Collab room and peer presence page.
std::shared_ptr<const CollabSnapshot> gCollabSnapshot;
std::uint32_t gCollabSequence = 0;
std::shared_ptr<const fx_filter::Snapshot> gFxFilterSnapshot;
std::uint32_t gFxFilterSequence = 0;
// DLYDWS01: the replay loop region and bookmarks (the FX filter page's tail).
std::shared_ptr<const demo_workspace_wire::Snapshot> gDemoWorkspaceSnapshot;
std::uint32_t gDemoWorkspaceSequence = 0;
std::uint32_t gCameraCutsSequence = 0;
// DLYTME01: cut blends and the speed curve (the Anim waveform page's tail).
std::shared_ptr<const shot_timing::Config> gShotTimingConfig;
std::uint32_t gShotTimingSequence = 0;
bool gSceneSandboxCleared = true;
std::shared_ptr<const EditorLiteReplayInfo> gLiteReplay;
std::mutex gCapturePromptMutex;
CaptureReplacePrompt gCapturePrompt{};
std::shared_ptr<const EditorReplayEvents> gReplayEvents;
std::shared_ptr<const EditorCinematicStatus> gCinematicStatus;
std::shared_ptr<const EditorDebugViewConfig> gDebugViewConfig;
std::shared_ptr<const EditorSceneKeysConfig> gSceneKeysConfig;
std::atomic<std::uint64_t> gCinematicRequest{0}, gCinematicCanceled{0};
std::shared_ptr<const EditorAttachConfig> gAttachConfig;
std::shared_ptr<const EditorRoster> gRoster;
std::shared_ptr<const EditorBones> gBones;
std::atomic<bool> gEnginePausedKnown{false}, gEnginePaused{false};
std::mutex gPlayerHeroMutex;
std::unordered_map<std::uint32_t, std::string> gPlayerHeroModels;
std::unordered_map<std::string, std::shared_ptr<const HeroPortrait>> gHeroPortraits;
std::uint32_t gReplayEventsTotalTicks = 0;
std::atomic<double> gSpeed{400};
std::atomic<double> gLiteFramingFactor{1.0};
std::atomic<double> gFollowFovOverride{0.0};
std::atomic<bool> gDollyZoomEnabled{false};
std::atomic<double> gDollyZoomDistance{300.0};
std::atomic<double> gDollyZoomPendingFactor{1.0};
std::atomic<double> gDollyZoomTargetZoom{0.0};
void clear_dolly_zoom_requests() noexcept {
    gDollyZoomPendingFactor.store(1.0, std::memory_order_release);
    gDollyZoomTargetZoom.store(0.0, std::memory_order_release);
}
std::atomic<long> gMouseX{0}, gMouseY{0}, gFramingWheel{0};
struct FramingWheelState {
    int camera = -2;
    double value = 0;
    double stored = 0;
};
FramingWheelState gFramingWheelState;
std::atomic<bool> gKeys[256]{}, gBlocked[256]{}, gFocusBlocked[256]{};
std::atomic<std::uint64_t> gKeyReleasedSince[256]{};
std::atomic<std::uint64_t> gStaleKeysHealed{0};
constexpr std::uint64_t kStaleKeyMs = 400;
std::atomic<bool> gNoLegacyMouse{false}, gTextInput{false};
std::atomic<std::uint64_t> gRawMousePackets{0}, gRelativeMousePackets{0}, gAcceptedMotionPackets{0};
std::atomic<std::uint64_t> gLegacyMouseMoves{0}, gConsumedMotionFrames{0};
std::atomic<std::uint64_t> gCursorSyncs{0}, gCursorFailures{0}, gCursorRefresh{1};
std::atomic<DWORD> gLastCursorError{0};
std::atomic<bool> gCursorClipped{false};
// Deadlock's own Escape menu, opened from the no-UI camera. While it is open
// the game owns input and the cursor; the camera holds still. gEscapePass
// marks the current Escape press as handed to the game (down and up).
std::atomic<bool> gGameMenu{false}, gEscapePass{false};
std::atomic<bool> gGameMenuCursorShowing{false}, gGameMenuCursorSeen{false}, gGameMenuGameClip{false};
std::atomic<std::uint64_t> gGameMenuAutoReturns{0};
bool gRawRegistrationKnown = false, gRawMouseRegistered = false;
DWORD gRawRegistrationFlags = 0;
HWND gRawRegistrationTarget = nullptr;
// Until this tick the worker re-reads the raw mouse registration every pass.
// SDL / Source 2 re-register Raw Input (with or without RIDEV_NOLEGACY) from
// their own focus handlers, which run after Dolly's hook; a slow periodic poll
// left wheel routing on the stale mode for up to a second after Alt+Tab.
std::atomic<std::uint64_t> gRawRegistrationRecheckUntil{0};
constexpr std::uint64_t kRawRegistrationRecheckMs = 3000;
struct RawMouseRegistration {
    bool known = false, registered = false, no_legacy = false;
    DWORD flags = 0;
    HWND target = nullptr;
};
RawMouseRegistration query_raw_mouse_registration() noexcept {
    RawMouseRegistration out;
    RAWINPUTDEVICE devices[64]{};
    UINT count = 64;
    const UINT found = GetRegisteredRawInputDevices(devices, &count, sizeof(RAWINPUTDEVICE));
    out.known = found != UINT(-1);
    if (out.known)
        for (UINT i = 0; i < found; ++i)
            if (devices[i].usUsagePage == 1 && devices[i].usUsage == 2) {
                out.registered = true;
                out.flags = devices[i].dwFlags;
                out.target = devices[i].hwndTarget;
                out.no_legacy = (devices[i].dwFlags & RIDEV_NOLEGACY) == RIDEV_NOLEGACY;
                break;
            }
    return out;
}
bool refresh_no_legacy_mouse() noexcept {
    const bool no_legacy = query_raw_mouse_registration().no_legacy;
    gNoLegacyMouse = no_legacy;
    return no_legacy;
}
std::atomic_flag gEventLock = ATOMIC_FLAG_INIT;
EditorEvent gEvents[kEditorEventCount]{};
std::uint32_t gLastEvent = 0, gAcknowledged = 0;
std::atomic<std::uint32_t> gDropped{0};
std::atomic<std::uint32_t> gViewSequence{0}, gViewFlags{0};
std::atomic<double> gPose[7]{}, gPhase{0};
std::atomic<double> gHorizontalFov{0};
std::atomic<std::uint32_t> gViewWidth{0}, gViewHeight{0};
std::atomic<std::int32_t> gTick{0};
std::atomic<std::uint64_t> gFrame{0};
using RawDataFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using RawBufferFn = UINT(WINAPI*)(PRAWINPUT, PUINT, UINT);
using SetCursorPosFn = BOOL(WINAPI*)(int, int);
using ClipCursorFn = BOOL(WINAPI*)(const RECT*);
RawDataFn gRawData = nullptr;
RawBufferFn gRawBuffer = nullptr;
SetCursorPosFn gSetCursorPos = nullptr;
ClipCursorFn gClipCursor = nullptr;
std::atomic_flag gCursorLock = ATOMIC_FLAG_INIT;
bool key_down(unsigned vk) noexcept {
    return vk < 256 && gKeys[vk].load(std::memory_order_relaxed) &&
           !gBlocked[vk].load(std::memory_order_relaxed);
}
bool focused() noexcept {
    auto window = gWindow.load();
    return window && GetForegroundWindow() == window;
}
bool configured() noexcept {
    auto c = std::atomic_load(&gConfig);
    return c && c->enabled && gConnected.load() && gOverlay.load() && gInput.load();
}
bool owns_input() noexcept {
    if (!configured() || !focused() || reshade_overlay_open())
        return false;
    if (gGameMenu.load())
        return false;
    auto owner = gOwner.load();
    return (owner == EditorOwner::Flight || owner == EditorOwner::Panel) && (gViewFlags.load() & 1);
}
void reset_keys(bool lost_input = false) noexcept {
    gFramingWheel = 0;
    gLiteFramingFactor = 1.0;
    clear_dolly_zoom_requests();
    for (unsigned i = 0; i < 256; ++i) {
        const bool held = (GetAsyncKeyState(int(i)) & 0x8000) != 0;
        if (lost_input) {
            gKeys[i] = false;
            gBlocked[i] = held;
            gFocusBlocked[i] = held;
        } else if (gKeys[i].load() || held) {
            gBlocked[i] = true;
        }
    }
    gMouseX = 0;
    gMouseY = 0;
}
bool mouse_button_vk(unsigned vk) noexcept {
    return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 ||
           vk == VK_XBUTTON2;
}
template <class Held>
unsigned heal_stale_keys(std::uint64_t now, Held&& held) noexcept {
    unsigned healed = 0;
    for (unsigned i = 1; i < 256; ++i) {
        if (mouse_button_vk(i) || (!gKeys[i].load() && !gBlocked[i].load()) || held(i)) {
            gKeyReleasedSince[i] = 0;
            continue;
        }
        const auto since = gKeyReleasedSince[i].load();
        if (!since) {
            gKeyReleasedSince[i] = now ? now : 1;
            continue;
        }
        if (now - since < kStaleKeyMs)
            continue;
        gKeys[i] = false;
        gBlocked[i] = false;
        gFocusBlocked[i] = false;
        gKeyReleasedSince[i] = 0;
        ++healed;
    }
    if (healed)
        gStaleKeysHealed.fetch_add(healed, std::memory_order_relaxed);
    return healed;
}
void unblock_released() noexcept {
    for (unsigned i = 1; i < 256; ++i)
        if (gFocusBlocked[i].load() && !(GetAsyncKeyState(int(i)) & 0x8000)) {
            gBlocked[i] = false;
            gFocusBlocked[i] = false;
        }
    if (focused() && configured())
        heal_stale_keys(GetTickCount64(),
                        [](unsigned vk) { return (GetAsyncKeyState(int(vk)) & 0x8000) != 0; });
}
bool cursor_mode(EditorOwner owner) noexcept {
    if (gCursorLock.test_and_set(std::memory_order_acquire))
        return false;
    HWND window = gWindow.load();
    bool applied = true;
    if (gClipCursor) {
        ++gCursorSyncs;
        if (window && focused() && configured() && owner == EditorOwner::Flight &&
            !gGameMenu.load() && (gViewFlags.load() & 1)) {
            RECT r{};
            POINT origin{};
            applied = GetClientRect(window, &r) && ClientToScreen(window, &origin);
            if (applied) {
                OffsetRect(&r, origin.x, origin.y);
                applied = gClipCursor(&r) != FALSE;
            }
            if (applied)
                gCursorClipped = true;
        } else if (gBoundlessLook.engaged() && owner == EditorOwner::Panel) {
            applied = true;
        } else {
            applied = gClipCursor(nullptr) != FALSE;
            if (applied)
                gCursorClipped = false;
        }
        if (!applied) {
            gLastCursorError = GetLastError();
            ++gCursorFailures;
        } else
            gLastCursorError = 0;
    }
    gCursorLock.clear(std::memory_order_release);
    return applied;
}
void reconcile_cursor_mode() noexcept {
    static std::uint64_t applied_refresh = 0;
    const auto refresh = gCursorRefresh.load();
    if (refresh != applied_refresh && cursor_mode(gOwner.load()))
        applied_refresh = refresh;
}
unsigned modifiers() noexcept {
    return ((key_down(VK_CONTROL) || key_down(VK_LCONTROL) || key_down(VK_RCONTROL)) ? 1 : 0) |
           ((key_down(VK_MENU) || key_down(VK_LMENU) || key_down(VK_RMENU)) ? 2 : 0) |
           ((key_down(VK_SHIFT) || key_down(VK_LSHIFT) || key_down(VK_RSHIFT)) ? 4 : 0);
}
bool binding_down(const EditorBinding& b, bool movement = false) noexcept {
    if (!b.vk || !key_down(b.vk))
        return false;
    auto actual = modifiers();
    if (movement && b.modifiers == 0)
        return true;
    return actual == b.modifiers;
}
bool function_key(unsigned vk) noexcept {
    return vk >= VK_F1 && vk <= VK_F24;
}
// Optional blocks pack a binding as vk in the low 16 bits, modifiers in the high 16.
EditorBinding packed_binding(std::uint32_t reserved) noexcept {
    return EditorBinding{std::uint16_t(reserved & 0xffffu), std::uint16_t(reserved >> 16)};
}
bool speed_key(EditorOwner owner, unsigned vk) noexcept {
    return (owner == EditorOwner::Flight || owner == EditorOwner::Panel) && !gTextInput.load() &&
           !(modifiers() & 3u) && !key_down(VK_LWIN) && !key_down(VK_RWIN) &&
           (vk == VK_OEM_PLUS || vk == VK_ADD || vk == VK_OEM_MINUS || vk == VK_SUBTRACT);
}
bool reserved_input_configured(unsigned vk) noexcept {
    if (vk == VK_F7)
        return true;
    auto owner = gOwner.load();
    if (owner == EditorOwner::Console && vk == VK_ESCAPE)
        return true;
    if (owner == EditorOwner::Panel && vk == VK_ESCAPE && !gTextInput.load())
        return true;
    auto c = std::atomic_load(&gConfig);
    if (!c)
        return false;
    if (speed_key(owner, vk))
        return true;
    if (owner != EditorOwner::Console && c->reshade_binding.vk == vk &&
        c->reshade_binding.modifiers == modifiers())
        return true;
    if (owner != EditorOwner::Console) {
        auto grid = std::atomic_load(&gFramingGridConfig);
        const auto b = grid ? packed_binding(grid->reserved) : EditorBinding{};
        if (b.vk && b.vk == vk && b.modifiers == modifiers())
            return true;
    }
    if (owner == EditorOwner::Panel || owner == EditorOwner::Flight) {
        auto level = std::atomic_load(&gLevelViewConfig);
        const auto b = level ? packed_binding(level->reserved) : EditorBinding{};
        if (b.vk && b.vk == vk && b.modifiers == modifiers())
            return true;
    }
    if (auto extra = std::atomic_load(&gExtraKeysConfig)) {
        const auto rec = packed_binding(extra->record_video);
        const bool rec_owner =
            owner != EditorOwner::Console && owner != EditorOwner::ReShade &&
            !reshade_overlay_open() &&
            (owner != EditorOwner::Panel || !gTextInput.load() || function_key(vk));
        if (rec_owner && rec.vk && rec.vk == vk && rec.modifiers == modifiers())
            return true;
        if ((owner == EditorOwner::Panel || owner == EditorOwner::Flight) && !gTextInput.load()) {
            const auto clr = packed_binding(extra->clear_camera_path);
            if (clr.vk && clr.vk == vk && clr.modifiers == modifiers())
                return true;
        }
    }
    for (unsigned i : {9u, 10u, 11u}) {
        if (i == 11u && !gGameMenu.load() && owner != EditorOwner::GameUI &&
            owner != EditorOwner::Disabled && owner != EditorOwner::Console)
            continue;
        if ((owner != EditorOwner::Console || function_key(vk)) &&
            c->bindings[i].vk == vk && c->bindings[i].modifiers == modifiers())
            return true;
    }
    if (owner == EditorOwner::GameUI && !gGameMenu.load() && !editor_snapshot().stage) {
        for (unsigned i : {2u, 7u, 8u}) {
            if (c->bindings[i].vk == vk && c->bindings[i].modifiers == modifiers())
                return true;
        }
    }
    return false;
}
bool reserved_input(unsigned vk) noexcept {
    if (!configured() || !focused())
        return false;
    return reserved_input_configured(vk);
}
bool reshade_owner_tracked() noexcept {
    return gReShadePriorOwner.load() != EditorOwner::Unfocused;
}
void track_reshade_owner() noexcept {
    auto owner = gOwner.load();
    auto expected = EditorOwner::Unfocused;
    gReShadePriorOwner.compare_exchange_strong(
        expected, owner == EditorOwner::ReShade ? EditorOwner::Panel : owner);
    editor_set_owner(EditorOwner::ReShade);
}
bool close_reshade_for(unsigned transition) noexcept {
    if (gOwner.load() != EditorOwner::ReShade && !reshade_overlay_open() &&
        !reshade_overlay_pending())
        return false;
    if (reshade_request_overlay(false))
        gReShadeDeferred = transition;
    return true;
}
void toggle_reshade() noexcept {
    if (gReShadeDeferred.load())
        return;
    const bool opening = gOwner.load() != EditorOwner::ReShade && !reshade_overlay_open();
    if (reshade_request_overlay(opening) && opening)
        track_reshade_owner();
}
void dispatch(EditorAction action) noexcept {
    auto owner = gOwner.load();
    if (action == EditorAction::ReShade) {
        toggle_reshade();
        return;
    }
    if (action == EditorAction::Panel) {
        if (close_reshade_for(2))
            return;
        if (owner == EditorOwner::Console) {
            editor_enqueue(EditorAction::Panel, 1);
            return;
        }
        if (owner == EditorOwner::GameUI) {
            editor_enqueue(EditorAction::Panel, 1);
            return;
        }
        if (owner == EditorOwner::Panel) {
            const auto state = editor_snapshot();
            if (state.busy || (!state.ready && !state.playing))
                return;
            if (state.ready && (state.paused || state.stage) && !state.manual_active &&
                !state.follow_active && !state.playing) {
                editor_enqueue(EditorAction::Flight);
                return;
            }
            // Active manual flight, active Follow/POV, or running playback hides
            // Dolly's overlay cleanly without kicking out of the current camera.
            editor_set_owner(EditorOwner::Flight);
        } else {
            const auto state = editor_snapshot();
            if (state.ready && !state.manual_active && !state.follow_active && !state.playing) {
                editor_enqueue(EditorAction::Panel, 1);
                return;
            }
            editor_set_owner(EditorOwner::Panel);
        }
        return;
    }
    if (action == EditorAction::GameUI) {
        if (close_reshade_for(3))
            return;
        const auto snap = editor_snapshot();
        if (!snap.stage) {
            // Replay HUD is controlled solely by the Follow drawer's per-mode
            // Game HUD choice boxes, and F8 hides/shows Dolly's overlay cleanly.
            // Stage F9 ("Play hero") and Curves F9 ("Easy Ease") remain active.
            return;
        }
        bool open = owner != EditorOwner::GameUI;
        if (editor_enqueue(action, open ? 1 : 0) && open)
            editor_set_owner(EditorOwner::GameUI);
        return;
    }
    editor_enqueue(action);
}
void editor_request_level_view() noexcept {
    // Level view is a free-camera gesture: it always ends the camera lock.
    gAnimCameraLock.store(false, std::memory_order_release);
    const auto state = editor_snapshot();
    if (!state.enabled || !state.ready || !(state.paused || state.stage) || !state.manual_active ||
        state.playing || state.busy || state.attach_preview ||
        editor_recording_locks_cameras(editor_recording_status().state))
        return;
    gLevelViewRequest.store(true, std::memory_order_release);
}
// Escape from the no-UI camera opens Deadlock's own menu: the press itself
// reaches the game, which then owns input and the cursor until Escape again
// (or the menu releasing the cursor) returns to the same camera.
// Deadlock shows a free cursor while its menu is open and hides it again when
// the menu closes, including a mouse click on Resume. Once the cursor has been
// seen showing, a quarter second of hidden cursor returns to the camera.
void watch_game_menu() noexcept {
    static ULONGLONG hidden_since = 0;
    if (!gGameMenu.load() || !focused()) {
        hidden_since = 0;
        return;
    }
    CURSORINFO info{};
    info.cbSize = sizeof(info);
    const bool showing = GetCursorInfo(&info) && (info.flags & CURSOR_SHOWING);
    gGameMenuCursorShowing = showing;
    if (showing) {
        gGameMenuCursorSeen = true;
        hidden_since = 0;
        return;
    }
    if (!gGameMenuCursorSeen.load())
        return;
    const auto now = GetTickCount64();
    if (!hidden_since) {
        hidden_since = now;
    } else if (now - hidden_since >= 250) {
        hidden_since = 0;
        if (gGameMenu.exchange(false)) {
            ++gGameMenuAutoReturns;
            editor_reset_motion();
            ++gCursorRefresh;
            cursor_mode(gOwner.load());
        }
    }
}
bool game_menu_allowed() noexcept {
    if (gOwner.load() != EditorOwner::Flight || gTextInput.load() || reshade_overlay_open())
        return false;
    const auto state = editor_snapshot();
    return state.ready && !state.playing && !state.busy &&
           !editor_recording_locks_cameras(editor_recording_status().state);
}
void enter_game_menu() noexcept {
    gGameMenuCursorSeen = false;
    gGameMenuCursorShowing = false;
    gGameMenuGameClip = false;
    gGameMenu = true;
    editor_reset_motion();
    ++gCursorRefresh;
    cursor_mode(gOwner.load());
}
void leave_game_menu() noexcept {
    if (!gGameMenu.exchange(false))
        return;
    editor_reset_motion();
    ++gCursorRefresh;
    cursor_mode(gOwner.load());
}
constexpr bool in_game_shortcut(unsigned action) noexcept {
    return action == unsigned(EditorAction::Panel) || action == unsigned(EditorAction::GameUI) ||
           action == unsigned(EditorAction::Flight);
}
constexpr bool game_ui_replay_shortcut(unsigned action) noexcept {
    return action == unsigned(EditorAction::PlayPause) ||
           action == unsigned(EditorAction::SeekBack) ||
           action == unsigned(EditorAction::SeekForward);
}
void dispatch_key_press(unsigned vk) noexcept {
    if (!configured())
        return;
    if (vk == VK_F7) {
        if (close_reshade_for(1))
            return;
        auto owner = gOwner.load();
        bool open = owner != EditorOwner::Console;
        if (editor_enqueue(EditorAction::Console, open ? 1 : 0)) {
            if (open)
                editor_set_owner(EditorOwner::Console);
        }
        return;
    }
    // Deadlock's menu is open: this Escape closes it in the game and returns to
    // the camera. Only F8/F9/F10 remain Dolly shortcuts while the menu is up
    // (F10 was missing, so a menu the cursor watcher never saw close left
    // Flight dead).
    if (gGameMenu.load()) {
        if (vk == VK_ESCAPE) {
            leave_game_menu();
            return;
        }
        auto c = std::atomic_load(&gConfig);
        if (!c)
            return;
        for (unsigned i : {9u, 10u, 11u})
            if (c->bindings[i].vk == vk && binding_down(c->bindings[i])) {
                leave_game_menu();
                dispatch(static_cast<EditorAction>(i));
                return;
            }
        return;
    }
    if (vk == VK_ESCAPE && game_menu_allowed()) {
        enter_game_menu();
        return;
    }
    if (vk == VK_ESCAPE && gOwner.load() == EditorOwner::Panel && !gTextInput.load()) {
        if (overlay_request_sandbox_cancel())
            return;
        const auto state = editor_snapshot();
        if (state.bone_picker || state.object_picker) {
            editor_enqueue(state.bone_picker ? EditorAction::CancelBonePicker
                                             : EditorAction::ObjectPickerCancel);
            return;
        }
        if (overlay_close_drawers_on_escape()) return;
        dispatch(EditorAction::Panel);
        return;
    }
    auto owner = gOwner.load();
    auto c = std::atomic_load(&gConfig);
    if (!c)
        return;
    if (speed_key(owner, vk)) {
        editor_enqueue(EditorAction::SetSpeed,
                       stepped_camera_speed(gSpeed.load(), vk == VK_OEM_PLUS || vk == VK_ADD));
        return;
    }
    if (owner != EditorOwner::Console && c->reshade_binding.vk == vk &&
        binding_down(c->reshade_binding)) {
        toggle_reshade();
        return;
    }
    const bool sandbox_busy = owner == EditorOwner::Panel && overlay_sandbox_interaction_active();
    // Scene Builder chords (G / R / S / X / Y / Z by default) belong to the
    // Scene viewport while it publishes them as live: an object is selected
    // and the pointer is over the stage (or a modal transform runs). There
    // the overlay starts the transform, so the same key must not also level
    // the view or fire a Replay shortcut. Elsewhere they act as usual.
    const std::uint32_t scene_mask =
        owner == EditorOwner::Panel && !gTextInput.load() ? overlay_scene_transform_keys_mask() : 0;
    const bool scene_key = scene_mask && editor_scene_key_matches(vk, modifiers(), scene_mask) &&
                           std::none_of(std::begin(c->bindings) + 9, std::begin(c->bindings) + 12,
                                        [&](const EditorBinding& core) {
                                            return core.vk == vk &&
                                                   core.modifiers == modifiers();
                                        });
    if (scene_key)
        return;
    if (vk == VK_F9 && owner == EditorOwner::Panel && !gTextInput.load() && !modifiers() &&
        overlay_curve_ease_key_live())
        return;
    if (auto grid = std::atomic_load(&gFramingGridConfig)) {
        const auto grid_binding = packed_binding(grid->reserved);
        if (grid_binding.vk && binding_down(grid_binding) && !gTextInput.load() &&
            !sandbox_busy && (owner == EditorOwner::Panel || owner == EditorOwner::Flight)) {
            editor_enqueue(EditorAction::FramingGrid);
            return;
        }
    }
    if (auto objects = std::atomic_load(&gObjectConfig)) {
        const auto object_binding = packed_binding(objects->reserved);
        if (object_binding.vk && binding_down(object_binding) && !gTextInput.load() &&
            !sandbox_busy && (owner == EditorOwner::Panel || owner == EditorOwner::Flight)) {
            const bool open = (objects->flags & 1u) != 0;
            editor_enqueue(open ? EditorAction::ObjectPickerCancel : EditorAction::ObjectPickerOpen);
            return;
        }
    }
    // Level view is a live-only reset of the paused camera; it never enqueues a
    // project action, so the key simply arms the next manual frame. A plain
    // letter must not fire while a Dolly text field is collecting typing or
    // while a scene tile/gizmo gesture owns letter keys (e.g. R/Q/E to turn).
    if (auto level = std::atomic_load(&gLevelViewConfig)) {
        const auto level_binding = packed_binding(level->reserved);
        if (level_binding.vk && binding_down(level_binding) && !gTextInput.load() &&
            !sandbox_busy && (owner == EditorOwner::Panel || owner == EditorOwner::Flight)) {
            editor_request_level_view();
            return;
        }
    }
    if (auto extra = std::atomic_load(&gExtraKeysConfig)) {
        const auto rec_binding = packed_binding(extra->record_video);
        const bool rec_text_ok =
            owner != EditorOwner::Panel || (!gTextInput.load() && !sandbox_busy) ||
            function_key(vk);
        if (rec_binding.vk && binding_down(rec_binding) && owner != EditorOwner::Console &&
            owner != EditorOwner::ReShade && !reshade_overlay_open() && rec_text_ok) {
            const auto rec_state = editor_recording_status().state;
            if (editor_recording_locks_cameras(rec_state)) {
                editor_enqueue(EditorAction::StopVideo);
                return;
            }
            if (owner == EditorOwner::Panel || owner == EditorOwner::Flight ||
                owner == EditorOwner::GameUI) {
                editor_enqueue(EditorAction::StartVideo);
                return;
            }
        }
        const auto clear_binding = packed_binding(extra->clear_camera_path);
        if (clear_binding.vk && binding_down(clear_binding) && !gTextInput.load() &&
            !sandbox_busy && (owner == EditorOwner::Panel || owner == EditorOwner::Flight)) {
            EditorCameraList list{};
            if (editor_camera_list(list)) {
                CameraPose request{};
                request[0] = double(list.revision);
                editor_enqueue(EditorAction::ClearCameraPath, 0.0, &request);
            }
            return;
        }
    }
    for (unsigned i = 0; i < 12; ++i) {
        if ((owner == EditorOwner::ReShade || reshade_overlay_open()) && i != 9 && i != 10)
            continue;
        if (owner == EditorOwner::Console && (!in_game_shortcut(i) || !function_key(vk)))
            continue;
        if (owner == EditorOwner::Panel && (gTextInput.load() || sandbox_busy) &&
            (!in_game_shortcut(i) || !function_key(vk)))
            continue;
        if (owner == EditorOwner::GameUI && !in_game_shortcut(i) &&
            !(game_ui_replay_shortcut(i) && !editor_snapshot().stage))
            continue;
        if (owner == EditorOwner::Disabled && !in_game_shortcut(i))
            continue;
        // Capture and replay pause must remain usable with flight's Shift/Ctrl movement modifiers.
        const bool while_moving = owner == EditorOwner::Flight && (i == 0 || i == 2) &&
                                  !c->bindings[i].modifiers;
        if (c->bindings[i].vk == vk && binding_down(c->bindings[i], while_moving)) {
            // Backspace as Stop / restore never fires from the Panel while the
            // Anim timeline is open (there it deletes the selected clip or
            // key, or does nothing), nor in an idle Stage, where it would hand
            // the paused Stage camera back to the map spawn and lock orbit.
            // Playing cinematics, attach previews, Replay and the footer's
            // Stop / restore button are unchanged.
            if (i == static_cast<unsigned>(EditorAction::Stop) && vk == VK_BACK &&
                owner == EditorOwner::Panel) {
                const auto state = editor_snapshot();
                if (!state.playing && !state.attach_preview &&
                    (overlay_anim_dock_open() || state.stage))
                    return;
            }
            gMouseX = 0;
            gMouseY = 0;
            dispatch(static_cast<EditorAction>(i));
            return;
        }
    }
    // Direct keyframe jump: 1-9, 0 (keys 1-10) and Shift+1-9, Shift+0 (keys 11-20)
    // when no custom shortcut claimed the digit chord.
    if ((owner == EditorOwner::Panel || owner == EditorOwner::Flight) && !gTextInput.load() &&
        !sandbox_busy && !reshade_overlay_open() && !gGameMenu.load() && vk >= '0' && vk <= '9' &&
        (modifiers() & 3u) == 0u && !key_down(VK_LWIN) && !key_down(VK_RWIN) &&
        (c->playback_flags & kEditorPlaybackStateMask) == 0u &&
        !editor_recording_locks_cameras(editor_recording_status().state)) {
        const std::uint32_t base_slot = (vk == '0') ? 9u : std::uint32_t(vk - '1');
        const std::uint32_t slot = base_slot + ((modifiers() & 4u) != 0u ? 10u : 0u);
        if (slot < c->camera_count) {
            editor_enqueue(EditorAction::SelectView, double(slot));
            return;
        }
    }
}
void key_event(unsigned vk, bool down) noexcept {
    if (vk >= 256)
        return;
    bool was_down = gKeys[vk].exchange(down);
    if (vk == VK_ESCAPE && down && !was_down && !gBlocked[vk].load()) {
        CaptureReplacePrompt active_prompt{};
        if (editor_capture_replace_prompt(active_prompt) && active_prompt.active) {
            editor_clear_capture_replace_prompt();
            gEscapePass = false;
            return;
        }
    }
    if (vk == VK_RETURN && down && !was_down && !gBlocked[vk].load()) {
        CaptureReplacePrompt active_prompt{};
        if (editor_capture_replace_prompt(active_prompt) && active_prompt.active) {
            editor_confirm_capture_replace_prompt();
            return;
        }
    }
    if (vk == VK_ESCAPE && down && !was_down && !gBlocked[vk].load() &&
        gOwner.load() == EditorOwner::Console) {
        editor_enqueue(EditorAction::Console, 0);
    }
    if (!down) {
        gBlocked[vk] = false;
        gFocusBlocked[vk] = false;
    }
    if (vk == VK_LCONTROL || vk == VK_RCONTROL)
        gKeys[VK_CONTROL] = down || gKeys[vk == VK_LCONTROL ? VK_RCONTROL : VK_LCONTROL].load();
    if (vk == VK_LMENU || vk == VK_RMENU)
        gKeys[VK_MENU] = down || gKeys[vk == VK_LMENU ? VK_RMENU : VK_LMENU].load();
    if (vk == VK_LSHIFT || vk == VK_RSHIFT)
        gKeys[VK_SHIFT] = down || gKeys[vk == VK_LSHIFT ? VK_RSHIFT : VK_LSHIFT].load();
    if (!down) {
        const unsigned pairs[][3] = {{VK_MENU, VK_LMENU, VK_RMENU},
                                     {VK_CONTROL, VK_LCONTROL, VK_RCONTROL},
                                     {VK_SHIFT, VK_LSHIFT, VK_RSHIFT}};
        for (const auto& pair : pairs) {
            if (vk == pair[0]) {
                for (unsigned side : {pair[1], pair[2]}) {
                    gKeys[side] = false;
                    gBlocked[side] = false;
                    gFocusBlocked[side] = false;
                }
            } else if ((vk == pair[1] || vk == pair[2]) &&
                       !gKeys[vk == pair[1] ? pair[2] : pair[1]].load()) {
                gBlocked[pair[0]] = false;
                gFocusBlocked[pair[0]] = false;
            }
        }
    }
    if (vk == VK_ESCAPE && down && !was_down)
        gEscapePass = false;
    if (down && !was_down && !gBlocked[vk].load()) {
        const bool menu_before = gGameMenu.load();
        dispatch_key_press(vk);
        // A press that opens or closes Deadlock's menu belongs to the game:
        // its down and up messages (raw and legacy copies) pass through.
        if (vk == VK_ESCAPE)
            gEscapePass = menu_before || gGameMenu.load();
    }
}
// True for every message of an Escape press handed to Deadlock's own menu.
bool escape_for_game(unsigned vk) noexcept {
    return vk == VK_ESCAPE && gEscapePass.load();
}
void framing_wheel(long units) noexcept {
    auto c = std::atomic_load(&gConfig);
    if (!owns_input() || gOwner.load() != EditorOwner::Flight || (gViewFlags.load() & 6) != 6 ||
        !c || (c->playback_flags & kEditorPlaybackStateMask))
        return;
    auto previous = gFramingWheel.load();
    while (!gFramingWheel.compare_exchange_weak(
        previous, std::clamp<long>(previous + units, -12000, 12000))) {
    }
}
bool on_game_window_thread() noexcept {
    HWND window = gWindow.load();
    return window && GetWindowThreadProcessId(window, nullptr) == GetCurrentThreadId();
}
void note_boundless_press(HWND window, LPARAM lparam, bool from_message) noexcept {
    POINT at{};
    if (from_message) {
        at.x = static_cast<short>(LOWORD(lparam));
        at.y = static_cast<short>(HIWORD(lparam));
        if (!ClientToScreen(window, &at))
            return;
    } else if (!GetCursorPos(&at)) {
        return;
    }
    gBoundlessLook.note_press({long(at.x), long(at.y)});
}
void process_raw(RAWINPUT* raw, bool suppress) noexcept {
    if (!raw)
        return;
    if (raw->header.dwType == RIM_TYPEMOUSE &&
        raw->header.dwSize >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)) {
        auto& m = raw->data.mouse;
        if (configured() && focused()) {
            ++gRawMousePackets;
            if (!(m.usFlags & MOUSE_MOVE_ABSOLUTE))
                ++gRelativeMousePackets;
            if (gOwner.load() == EditorOwner::Flight && !gGameMenu.load() && !reshade_overlay_open() &&
                !(m.usFlags & MOUSE_MOVE_ABSOLUTE) && (gViewFlags.load() & 4)) {
                auto clamp = [](LONG value) { return std::clamp<LONG>(value, -2000, 2000); };
                gMouseX.fetch_add(clamp(m.lLastX));
                gMouseY.fetch_add(clamp(m.lLastY));
                if (m.lLastX || m.lLastY)
                    ++gAcceptedMotionPackets;
            }
            if (gOwner.load() == EditorOwner::Panel && !gGameMenu.load() &&
                !reshade_overlay_open() && !(m.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                if ((m.usButtonFlags & RI_MOUSE_RIGHT_BUTTON_DOWN) && !gBoundlessLook.engaged())
                    note_boundless_press(gWindow.load(), 0, false);
                if ((m.usButtonFlags & RI_MOUSE_RIGHT_BUTTON_UP) && !gBoundlessLook.engaged())
                    gBoundlessLook.note_button_up();
                if (gBoundlessLook.wanted() && !gBoundlessLook.engaged() && on_game_window_thread())
                    editor_boundless_look_window_tick(WM_INPUT);
                gBoundlessLook.add_raw(m.lLastX, m.lLastY);
            }
            const USHORT downs[] = {RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_DOWN,
                                    RI_MOUSE_MIDDLE_BUTTON_DOWN, RI_MOUSE_BUTTON_4_DOWN,
                                    RI_MOUSE_BUTTON_5_DOWN};
            const USHORT ups[] = {RI_MOUSE_LEFT_BUTTON_UP, RI_MOUSE_RIGHT_BUTTON_UP,
                                  RI_MOUSE_MIDDLE_BUTTON_UP, RI_MOUSE_BUTTON_4_UP,
                                  RI_MOUSE_BUTTON_5_UP};
            const unsigned keys[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
            for (int i = 0; i < 5; ++i) {
                if (m.usButtonFlags & downs[i]) {
                    bool reserved = reserved_input(keys[i]);
                    if (gOwner.load() == EditorOwner::Panel)
                        overlay_raw_mouse_button(i, true);
                    key_event(keys[i], true);
                    if (reserved)
                        m.usButtonFlags &= ~downs[i];
                }
                if (m.usButtonFlags & ups[i]) {
                    bool reserved = reserved_input(keys[i]);
                    if (gOwner.load() == EditorOwner::Panel)
                        overlay_raw_mouse_button(i, false);
                    key_event(keys[i], false);
                    if (reserved)
                        m.usButtonFlags &= ~ups[i];
                }
            }
            const bool any_wheel = (m.usButtonFlags & (RI_MOUSE_WHEEL | RI_MOUSE_HWHEEL)) != 0;
            const bool raw_wheel = any_wheel && refresh_no_legacy_mouse();
            if (raw_wheel && (m.usButtonFlags & RI_MOUSE_WHEEL))
                framing_wheel(static_cast<SHORT>(m.usButtonData));
            if (gOwner.load() == EditorOwner::Panel && raw_wheel) {
                float wheel = float(static_cast<SHORT>(m.usButtonData)) / WHEEL_DELTA;
                if (m.usButtonFlags & RI_MOUSE_WHEEL)
                    overlay_raw_mouse_wheel(wheel, 0);
                if (m.usButtonFlags & RI_MOUSE_HWHEEL)
                    overlay_raw_mouse_wheel(0, wheel);
            }
        }
        if (suppress) {
            m.lLastX = 0;
            m.lLastY = 0;
            m.usButtonFlags = 0;
            m.usButtonData = 0;
            m.ulRawButtons = 0;
        }
    } else if (raw->header.dwType == RIM_TYPEKEYBOARD &&
               raw->header.dwSize >= sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD)) {
        auto& k = raw->data.keyboard;
        bool reserved = reserved_input(k.VKey);
        if (configured() && focused()) {
            if (gOwner.load() == EditorOwner::Panel)
                overlay_raw_key(k.VKey, k.MakeCode, !(k.Flags & RI_KEY_BREAK),
                                (k.Flags & RI_KEY_E0) != 0);
            key_event(k.VKey, !(k.Flags & RI_KEY_BREAK));
        }
        if ((suppress || reserved) && !escape_for_game(k.VKey)) {
            k.MakeCode = 0;
            k.VKey = 0;
            k.Flags = RI_KEY_BREAK;
            k.Message = WM_KEYUP;
        }
    }
}
UINT WINAPI raw_data_hook(HRAWINPUT handle, UINT command, LPVOID data, PUINT size, UINT header) {
    UINT result = gRawData(handle, command, data, size, header);
    if (command == RID_INPUT && data && header == sizeof(RAWINPUTHEADER) && result != UINT(-1) &&
        result >= sizeof(RAWINPUTHEADER)) {
        auto raw = static_cast<RAWINPUT*>(data);
        if (raw->header.dwSize <= result)
            process_raw(raw, owns_input());
    }
    return result;
}
UINT WINAPI raw_buffer_hook(PRAWINPUT data, PUINT size, UINT header) {
    UINT capacity = size ? *size : 0;
    UINT result = gRawBuffer(data, size, header);
    if (data && header == sizeof(RAWINPUTHEADER) && result != UINT(-1)) {
        auto begin = reinterpret_cast<unsigned char*>(data);
        auto end = begin + capacity;
        for (UINT i = 0; i < result; ++i) {
            if (begin + sizeof(RAWINPUTHEADER) > end)
                break;
            auto raw = reinterpret_cast<RAWINPUT*>(begin);
            if (raw->header.dwSize < sizeof(RAWINPUTHEADER) ||
                raw->header.dwSize > std::size_t(end - begin))
                break;
            process_raw(raw, owns_input());
            auto next = reinterpret_cast<std::uintptr_t>(begin) + raw->header.dwSize;
            begin = reinterpret_cast<unsigned char*>((next + sizeof(std::uintptr_t) - 1) &
                                                     ~(sizeof(std::uintptr_t) - 1));
        }
    }
    return result;
}
bool reshade_owns_cursor() noexcept {
    return configured() && focused() &&
           (gOwner.load() == EditorOwner::ReShade || reshade_overlay_open() ||
            reshade_overlay_pending());
}
BOOL WINAPI set_cursor_pos_hook(int x, int y) {
    if ((owns_input() && gOwner.load() == EditorOwner::Panel) || reshade_owns_cursor())
        return TRUE;
    return gSetCursorPos(x, y);
}
BOOL WINAPI clip_cursor_hook(const RECT* rect) {
    // The game must not unclip a held boundless look (its rect stays). The
    // rect is read under the controller's lock and is never empty.
    boundless_look::Rect held{};
    if (gOwner.load() == EditorOwner::Panel && gBoundlessLook.active_clip(held)) {
        const RECT keep{LONG(held.left), LONG(held.top), LONG(held.right), LONG(held.bottom)};
        return gClipCursor(&keep);
    }
    if ((owns_input() && gOwner.load() == EditorOwner::Panel) || reshade_owns_cursor())
        return gClipCursor(nullptr);
    if (rect && gGameMenu.load())
        gGameMenuGameClip = true;
    return gClipCursor(rect);
}
void apply_boundless_actions(const boundless_look::WindowActions& actions,
                             bool warp = true) noexcept {
    if (actions.clip && gClipCursor && !actions.clip_rect.empty()) {
        const RECT clip{LONG(actions.clip_rect.left), LONG(actions.clip_rect.top),
                        LONG(actions.clip_rect.right), LONG(actions.clip_rect.bottom)};
        gClipCursor(&clip);
        if (!gBoundlessLook.engaged())
            gClipCursor(nullptr);
    }
    if (actions.unclip && gClipCursor)
        gClipCursor(nullptr);
    if (warp && actions.warp && gSetCursorPos)
        gSetCursorPos(int(actions.warp_to.x), int(actions.warp_to.y));
    if (actions.released_now)
        ++gCursorRefresh;
}
void release_boundless_look() noexcept {
    apply_boundless_actions(gBoundlessLook.release());
}
}
bool editor_stage_mode() noexcept {
    auto c = std::atomic_load(&gConfig);
    return c && gConnected.load() && (c->reserved & kEditorConfigStage) != 0;
}
std::uint32_t editor_stage_fixed_step_fps() noexcept {
    return gConnected.load() ? gStageStepFps.load(std::memory_order_acquire) : 0;
}
std::uint32_t editor_stage_shutter_sub_steps() noexcept {
    auto c = std::atomic_load(&gConfig);
    if (!c || !gConnected.load() || (c->reserved & kEditorConfigStage) == 0 ||
        (c->video_flags & 1u) == 0)
        return 1u;
    const std::uint32_t samples = editor_shutter_samples(c->flags);
    if (samples <= 1u)
        return 1u;
    const std::uint32_t angle = editor_shutter_angle(c->flags);
    return angle == 360u ? samples : (angle == 90u ? samples * 4u : samples * 2u);
}
double editor_stage_playback_speed() noexcept {
    auto c = std::atomic_load(&gConfig);
    if (!c || !gConnected.load() || (c->reserved & kEditorConfigStage) == 0 ||
        !std::isfinite(c->playback_speed) || c->playback_speed < .05 || c->playback_speed > 4.0)
        return 1.0;
    return c->playback_speed;
}
EditorSnapshot editor_snapshot() noexcept {
    EditorSnapshot result{};
    auto c = std::atomic_load(&gConfig);
    if (c) {
        result.enabled = c->enabled && gConnected.load();
        result.selected_camera = c->selected_camera;
        result.camera_count = c->camera_count;
        result.sensitivity = c->sensitivity;
        result.duration = c->duration;
        result.playhead = c->playhead;
        result.playing = (c->playback_flags & 1) != 0;
        result.busy = (c->playback_flags & 2) != 0;
        result.pause_after_capture = (c->playback_flags & kEditorPauseAfterCapture) != 0;
        result.hero_take_recording = (c->playback_flags & kEditorHeroTakeRecording) != 0;
        result.replay_lift_state = (c->playback_flags & kEditorLiftStateMask) >> kEditorLiftStateShift;
        result.camera_interpolation =
            (c->playback_flags & kEditorCameraInterpMask) >> kEditorCameraInterpShift;
        result.scene_appearance_flags = c->scene_appearance_flags;
        std::memcpy(result.shot_name, c->shot_name, sizeof(result.shot_name));
        std::memcpy(result.message, c->message, sizeof(result.message));
    }
    if (c) {
        if (std::isfinite(c->playback_speed) && c->playback_speed >= .05 && c->playback_speed <= 4)
            result.playback_speed = c->playback_speed;
        if (c->playback_rate == 30 || c->playback_rate == 60 || c->playback_rate == 120)
            result.playback_rate = c->playback_rate;
        if (c->video_fps == 30 || c->video_fps == 60 || c->video_fps == 120 ||
            c->video_fps == 300 || c->video_fps == 600)
            result.video_fps = c->video_fps;
        if (c->video_bitrate_mbps == 10 || c->video_bitrate_mbps == 20 ||
            c->video_bitrate_mbps == 40)
            result.video_bitrate_mbps = c->video_bitrate_mbps;
        if (c->video_encoder <= 10)
            result.video_codec = c->video_encoder;
        result.video_fixed_step = (c->video_flags & 1) != 0;
        result.video_depth = (c->video_flags & 2) != 0;
        result.video_pov = (c->video_flags & 64) != 0;
        if (std::isfinite(c->pov_duration) && c->pov_duration >= .1f && c->pov_duration <= 120)
            result.pov_duration = c->pov_duration;
        result.video_depth_exr = (c->video_flags & 4) != 0;
        result.video_layer_world = (c->video_flags & 8) != 0;
        result.video_layer_players = (c->video_flags & 16) != 0;
        result.video_layer_effects = (c->video_flags & 32) != 0;
        result.video_ae_camera = (c->video_flags & 128) != 0;
        result.video_usd_camera = (c->camera_export_flags & 1) != 0;
        result.blender_exporting = (c->camera_export_flags & 2) != 0;
        result.video_sfx_ref = (c->camera_export_flags & 4) != 0;
        result.video_game_audio = (c->flags & kEditorConfigVideoGameAudio) != 0;
        result.video_reconstructed_audio = (c->flags & kEditorConfigVideoReconstructedAudio) != 0;
        result.video_clean_world_plate = (c->camera_export_flags & 8) != 0;
        result.video_layer_sky = (c->camera_export_flags & 16) != 0;
        result.video_world_hide_shadows = (c->camera_export_flags & 32) != 0;
        result.video_layer_npcs = (c->camera_export_flags & 64) != 0;
        result.video_players_edge_aa = (c->camera_export_flags & 128) != 0;
        result.video_aov_beauty_hdr = (c->flags & (1u << 16)) != 0;
        result.video_aov_players_hdr = (c->flags & (1u << 17)) != 0;
        result.video_aov_emission = (c->flags & (1u << 18)) != 0;
        result.video_aov_shadows = (c->flags & (1u << 19)) != 0;
        result.video_aov_shadow_ao = (c->flags & (1u << 20)) != 0;
        result.video_aov_multipart = (c->flags & (1u << 21)) != 0;
        result.video_aov_normal_mode = (c->flags >> 22) & 3u;
        result.video_aov_compression = (c->flags >> 24) & 3u;
        result.video_aov_crypto_hero = (c->flags & (1u << 26)) != 0;
        result.video_aov_crypto_object = (c->flags & (1u << 27)) != 0;
        result.video_aov_crypto_material = (c->flags & (1u << 28)) != 0;
        result.video_shutter_linear = (c->flags & (1u << 29)) != 0;
        result.video_odt_mode = (c->flags >> 30) & 3u;
        result.video_shutter_samples = editor_shutter_samples(c->flags);
        result.video_shutter_angle = editor_shutter_angle(c->flags);
        result.video_shutter_profile = editor_shutter_profile(c->flags);
        result.video_shutter_centered = editor_shutter_centered(c->flags);
        const auto confetti = c->reserved;
        result.stage = (confetti & kEditorConfigStage) != 0 && gConnected.load();
        const auto confetti_height = confetti & 0xffffu;
        result.confetti_enabled = (confetti & (1u << 16)) != 0;
        result.confetti_despawn_on_ground = (confetti & (1u << 17)) != 0;
        if (confetti_height >= 100 && confetti_height <= 1500)
            result.confetti_spawn_height = double(confetti_height);
        result.confetti_preset = int((confetti >> 18) & 0xfu);
        const auto intensity = (confetti >> 22) & 0x3fu;
        if (intensity >= 2)
            result.confetti_intensity = intensity / 20.0;
        if (std::isfinite(c->video_speed) && c->video_speed >= .05f && c->video_speed <= 4.0f)
            result.video_speed = c->video_speed;
    }
    // Focus and ownership are separate facts. A desktop error dialog must not
    // erase which UI owns input, or recovery can steal the game's mouse/console.
    result.focused = focused();
    result.owner = gOwner.load();
    result.speed = gSpeed.load();
    result.overlay_available = gOverlay.load();
    result.input_available = gInput.load();
    result.dropped_events = gDropped.load();
    auto dof = std::atomic_load(&gDofConfig);
    if (dof && dof->enabled && gConnected.load()) {
        result.dof_available = true;
        std::copy(std::begin(dof->values), std::end(dof->values), result.dof.begin());
    }
    auto citadel = std::atomic_load(&gCitadelDofConfig);
    if (citadel && citadel->available && gConnected.load()) {
        result.citadel_dof_available = true;
        result.citadel_dof_enabled = citadel->enabled != 0;
        result.citadel_dof_sensor = citadel->sensor_size;
        result.citadel_dof_focus = citadel->focus_distance;
    }
    auto follow = std::atomic_load(&gFollowConfig);
    if (follow) {
        result.follow_available = (follow->flags & 1) != 0;
        result.follow_active = (follow->flags & 2) != 0;
        result.follow_pending = (follow->flags & 4) != 0;
        result.replay_show_hud = (follow->flags & 8) != 0;
        result.follow_custom_offsets = (follow->reserved & 1u) != 0;
        result.follow_hero_chase = (follow->reserved & 2u) != 0;
        result.follow_steady_crouch = (follow->reserved & 8u) != 0;
        result.hud_follows_camera_kind = (follow->reserved & 4u) != 0;
        if (result.hud_follows_camera_kind || (follow->reserved & 0xFF0u) != 0) {
            for (int k = 0; k < 4; ++k)
                result.hud_presets[k] = static_cast<std::uint8_t>((follow->reserved >> (4 + k * 2)) & 3u);
        }
        result.follow_distance = follow->distance;
        result.follow_shoulder = follow->shoulder;
        result.follow_height = follow->height;
    }
    auto attach = std::atomic_load(&gAttachConfig);
    if (attach && (attach->flags & 1) && gConnected.load()) {
        result.attach_available = true;
        result.attach_selected = (attach->flags & 2) != 0;
        result.attach_preview = (attach->flags & 4) != 0;
        result.bone_picker = (attach->flags & 8) != 0;
        result.attach_hide = (attach->hide & 1) != 0;
        result.attach_auto_clearance = (attach->hide & 2) != 0;
        result.attach_lock_vertical_aim = (attach->hide & 8) != 0;
        result.attach_dead_eyes_hold = (attach->hide & 16) != 0;
        result.attach_dead_eyes_ragdoll = (attach->hide & 32) != 0;
        result.attach_free_aim = (attach->hide & 64) != 0;
        result.attach_point = attach->point;
        std::memcpy(result.attach_bone, attach->bone_name, 64);
        result.attach_target_index = attach->target_index;
        std::copy(std::begin(attach->offset), std::end(attach->offset), result.attach_offsets);
        result.attach_smoothing = attach->smoothing;
        result.source_blend = attach->reserved2 / 1000.0;
        result.attach_keys = attach->attached_keys;
        result.shot_keys = attach->key_count;
    }
    auto roster = std::atomic_load(&gRoster);
    if (roster && gConnected.load())
        result.roster_count = roster->count;
    auto objects = std::atomic_load(&gObjectConfig);
    if (objects && gConnected.load()) {
        result.object_picker = (objects->flags & 1) != 0;
        result.object_count = objects->count;
        result.object_selected = objects->selected;
        result.object_distance = objects->distance;
        std::memcpy(result.object_items, objects->items,
                    sizeof(EditorObjectItem) * kEditorObjectCount);
    }
    auto debug_view = std::atomic_load(&gDebugViewConfig);
    if (debug_view && gConnected.load()) {
        result.debug_view = debug_view->view;
        result.debug_view_available = (debug_view->flags & 1u) != 0;
        const std::uint32_t pin_centi = (debug_view->flags >> 8) & 0xFFFu;
        result.exposure_pin = (pin_centi >= 10u && pin_centi <= 400u) ? (double(pin_centi) / 100.0) : 0.0;
    }
    // Atomic field seqlock gives an internally coherent capture pose and tick.
    // Bounded retries never wait for the render callback.
    for (int attempt = 0; attempt < 4; ++attempt) {
        auto before = gViewSequence.load(std::memory_order_acquire);
        if (before & 1)
            continue;
        auto flags = gViewFlags.load();
        result.ready = (flags & 1) != 0;
        result.paused = (flags & 2) != 0;
        result.manual_active = (flags & 4) != 0;
        for (unsigned i = 0; i < 7; ++i)
            result.pose[i] = gPose[i].load();
        result.phase = gPhase.load();
        result.tick = gTick.load();
        result.horizontal_fov = gHorizontalFov.load();
        result.view_width = gViewWidth.load();
        result.view_height = gViewHeight.load();
        if (before == gViewSequence.load(std::memory_order_acquire))
            return result;
    }
    result.ready = false;
    return result;
}
EditorBinding editor_binding_snapshot(EditorAction action) noexcept {
    EditorBinding result{};
    auto c = std::atomic_load(&gConfig);
    if (!c)
        return result;
    const auto index = static_cast<std::size_t>(action);
    if (index < kEditorBindingCount) {
        result = c->bindings[index];
    } else if (action == EditorAction::FramingGrid) {
        if (auto grid = std::atomic_load(&gFramingGridConfig)) {
            result = packed_binding(grid->reserved);
        }
    } else if (action == EditorAction::ObjectPickerOpen) {
        if (auto objects = std::atomic_load(&gObjectConfig)) {
            result = packed_binding(objects->reserved);
        }
    } else if (action == EditorAction::LevelView) {
        if (auto level = std::atomic_load(&gLevelViewConfig)) {
            result = packed_binding(level->reserved);
        }
    } else if (action == EditorAction::StartVideo || action == EditorAction::StopVideo) {
        if (auto extra = std::atomic_load(&gExtraKeysConfig)) {
            result = packed_binding(extra->record_video);
        } else {
            result = EditorBinding{VK_F4, 0};
        }
    } else if (action == EditorAction::ClearCameraPath) {
        if (auto extra = std::atomic_load(&gExtraKeysConfig)) {
            result = packed_binding(extra->clear_camera_path);
        } else {
            result = EditorBinding{VK_BACK, 3};
        }
    }
    return result;
}
EditorBinding editor_scene_key(SceneKey key) noexcept {
    const unsigned index = unsigned(key);
    if (index >= kSceneKeyCount)
        return EditorBinding{};
    if (key == SceneKey::FxFilter) {
        // Its chord rides in the DLYFXF01 header (vk | modifiers << 16).
        if (auto fx = std::atomic_load(&gFxFilterSnapshot))
            return EditorBinding{std::uint16_t(fx->key & 0xFFFFu), std::uint16_t(fx->key >> 16)};
        return EditorBinding{'V', 0};
    }
    if (auto keys = std::atomic_load(&gSceneKeysConfig))
        return EditorBinding{keys->keys[index][0], keys->keys[index][1]};
    constexpr std::uint16_t kDefaults[kSceneKeyWireCount][2]{
        {'G', 0}, {'R', 0}, {'S', 0}, {'X', 0}, {'Y', 0}, {'Z', 0},
        {'O', 0}, {'T', 0}, {'K', 3}, {'D', 4}, {'U', 0}, {0xBC, 1},
    };
    return EditorBinding{kDefaults[index][0], kDefaults[index][1]};
}
bool editor_scene_key_matches(unsigned vk, unsigned modifiers, std::uint32_t mask) noexcept {
    for (unsigned index = 0; index < kReplayKeyCount; ++index) {
        if (!(mask & replay_key_mask_bit(ReplayKey(index))))
            continue;
        const EditorBinding binding = editor_replay_key(ReplayKey(index));
        if (binding.vk && binding.vk == vk && binding.modifiers == modifiers)
            return true;
    }
    for (unsigned index = 0; index < kSceneKeyCount; ++index) {
        if (!(mask & (1u << index)))
            continue;
        const EditorBinding binding = editor_scene_key(SceneKey(index));
        if (!binding.vk || binding.vk != vk)
            continue;
        if (binding.modifiers == modifiers ||
            (index >= 3 && index <= 5 && binding.modifiers == 0))
            return true;
    }
    return false;
}
bool editor_level_view_config(EditorLevelViewConfig& out) noexcept {
    auto level = std::atomic_load(&gLevelViewConfig);
    if (!level || !gConnected.load())
        return false;
    out = *level;
    return true;
}
bool editor_level_view_request() noexcept {
    return gLevelViewRequest.exchange(false, std::memory_order_acq_rel);
}
bool editor_apply_level_view(CameraPose& pose) noexcept {
    if (!editor_level_view_request())
        return false;
    auto level = std::atomic_load(&gLevelViewConfig);
    if (!level || !gConnected.load())
        return false;
    pose[5] = 0.0;
    if (std::isfinite(level->standard_aspect) && level->standard_aspect >= .5 &&
        level->standard_aspect <= 4.0)
        pose[6] = level->standard_aspect;
    return true;
}
bool editor_request_orbit(const OrbitStep& step) noexcept {
    if (step.empty())
        return false;
    const auto state = editor_snapshot();
    if (!state.enabled || !state.ready || !state.paused || !state.manual_active ||
        state.playing || state.busy || state.attach_preview || state.bone_picker ||
        state.object_picker || state.owner != EditorOwner::Panel ||
        editor_recording_locks_cameras(editor_recording_status().state))
        return false;
    // Orbiting, panning or dollying the viewport takes the camera back from
    // the Anim camera lock before the step lands.
    gAnimCameraLock.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(gOrbitMutex);
    if (!gOrbitHas)
        gOrbitPending = OrbitStep{};
    orbit_merge(gOrbitPending, step);
    gOrbitHas = true;
    return true;
}
bool editor_request_dolly_zoom_step(double factor, double distance) noexcept {
    if (!std::isfinite(factor) || factor <= 0.0 || factor == 1.0 || !std::isfinite(distance))
        return false;
    const auto state = editor_snapshot();
    if (!state.enabled || !state.ready || !state.paused || !state.manual_active ||
        state.playing || state.busy || state.attach_preview || state.bone_picker ||
        state.object_picker || state.owner != EditorOwner::Panel ||
        editor_recording_locks_cameras(editor_recording_status().state))
        return false;
    gAnimCameraLock.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(gOrbitMutex);
    if (!gPanelDollyHas) {
        gPanelDollyFactor = 1.0;
        gPanelDollyDistance = std::clamp(distance, 20.0, 20000.0);
    }
    gPanelDollyFactor = std::clamp(gPanelDollyFactor * factor, 0.1, 10.0);
    gPanelDollyHas = true;
    return true;
}
bool editor_apply_orbit_view(CameraPose& pose) noexcept {
    OrbitStep step{};
    bool orbit = false, dolly = false;
    double dolly_factor = 1.0, dolly_distance = 300.0;
    {
        std::lock_guard<std::mutex> lock(gOrbitMutex);
        if (!gOrbitHas && !gPanelDollyHas)
            return false;
        orbit = gOrbitHas;
        step = gOrbitPending;
        gOrbitPending = OrbitStep{};
        gOrbitHas = false;
        dolly = gPanelDollyHas;
        dolly_factor = gPanelDollyFactor;
        dolly_distance = gPanelDollyDistance;
        gPanelDollyHas = false;
        gPanelDollyFactor = 1.0;
    }
    if (!gConnected.load() || gOwner.load() != EditorOwner::Panel)
        return false;
    bool moved = orbit && orbit_apply(pose, step);
    if (dolly) {
        const CameraPose before = pose;
        editor_apply_dolly_zoom_step(pose, dolly_factor, dolly_distance);
        moved |= before != pose;
    }
    return moved;
}
bool editor_request_pip_jump(const CameraPose& pose, double lens_scale) noexcept {
    for (double value : pose)
        if (!std::isfinite(value))
            return false;
    if (std::abs(pose[0]) > 1e8 || std::abs(pose[1]) > 1e8 || std::abs(pose[2]) > 1e8 ||
        pose[6] < camera_pip::kMinFraming || pose[6] > camera_pip::kMaxFraming ||
        !std::isfinite(lens_scale) || lens_scale < 0 || lens_scale > 100)
        return false;
    const auto state = editor_snapshot();
    if (!state.enabled || !state.ready || !state.manual_active || state.playing || state.busy ||
        state.attach_preview || state.bone_picker || state.object_picker ||
        state.owner != EditorOwner::Panel ||
        editor_recording_locks_cameras(editor_recording_status().state))
        return false;
    // The main viewport takes the preview camera: it is no longer the Anim lock.
    gAnimCameraLock.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(gPipJumpMutex);
    gPipJumpPose = pose;
    gPipJumpLens = lens_scale;
    gPipJumpHas = true;
    return true;
}
bool editor_apply_pip_jump(CameraPose& pose, double& lens_scale) noexcept {
    CameraPose target{};
    double lens = 0.0;
    {
        std::lock_guard<std::mutex> lock(gPipJumpMutex);
        if (!gPipJumpHas)
            return false;
        target = gPipJumpPose;
        lens = gPipJumpLens;
        gPipJumpHas = false;
    }
    if (!gConnected.load() || gOwner.load() != EditorOwner::Panel)
        return false;
    pose = target;
    lens_scale = lens;
    return true;
}
void editor_set_boundless_rmb_look(bool on) noexcept {
    if (gBoundlessLook.request(on)) {
        HWND window = gWindow.load();
        if (window)
            PostMessageW(window, WM_NULL, 0, 0);
    }
}
bool editor_force_release_boundless_rmb_look() noexcept {
    const auto actions = gBoundlessLook.force_release();
    if (actions.unclip && gClipCursor)
        gClipCursor(nullptr);
    boundless_look::WindowActions rest = actions;
    rest.unclip = false;
    apply_boundless_actions(rest, on_game_window_thread());
    return actions.released_now;
}
bool editor_consume_boundless_look_delta(double& dx, double& dy) noexcept {
    return gBoundlessLook.consume(dx, dy);
}
bool editor_boundless_look_engaged() noexcept {
    return gBoundlessLook.engaged();
}
bool editor_boundless_look_window_tick(unsigned message) noexcept {
    HWND window = gWindow.load();
    if (!window)
        return false;
    if (!gBoundlessLook.wanted() && !gBoundlessLook.engaged())
        return false;
    const bool allowed = configured() && focused() && gOwner.load() == EditorOwner::Panel &&
                         !gGameMenu.load() && !reshade_overlay_open() && (gViewFlags.load() & 1);
    POINT cursor{};
    RECT client{};
    POINT origin{};
    boundless_look::Rect area{};
    if (GetCursorPos(&cursor) && GetClientRect(window, &client) && ClientToScreen(window, &origin))
        area = {long(client.left + origin.x), long(client.top + origin.y),
                long(client.right + origin.x), long(client.bottom + origin.y)};
    const bool rmb = gKeys[VK_RBUTTON].load(std::memory_order_relaxed);
    const auto actions = gBoundlessLook.tick(rmb, allowed, {long(cursor.x), long(cursor.y)}, area);
    apply_boundless_actions(actions);
    return message == WM_MOUSEMOVE && gBoundlessLook.drop_mouse_move();
}
void editor_set_anim_camera_lock(bool locked) noexcept {
    gAnimCameraLock.store(locked && gOwner.load() == EditorOwner::Panel,
                          std::memory_order_release);
}
bool editor_anim_camera_lock() noexcept {
    return gAnimCameraLock.load(std::memory_order_acquire);
}
void editor_set_anim_camera_solo(bool solo) noexcept {
    gAnimCameraSolo.store(solo, std::memory_order_release);
}
bool editor_anim_camera_solo() noexcept {
    return gAnimCameraSolo.load(std::memory_order_acquire);
}
bool editor_framing_grid_enabled() noexcept {
    return cinema::decode_framing_flags(editor_framing_grid_flags()).active();
}
std::uint32_t editor_framing_grid_flags() noexcept {
    auto grid = std::atomic_load(&gFramingGridConfig);
    return grid && gConnected.load() ? grid->flags : 0u;
}
bool editor_cinema_config(cinema::Settings& out) noexcept {
    auto config = std::atomic_load(&gCinemaConfig);
    if (!config || !gConnected.load() || !cinema::decode(*config, out))
        return false;
    if (auto keys = std::atomic_load(&gShakeKeysConfig))
        cinema::decode_shake_keys(*keys, out);
    return true;
}
bool editor_object_config(EditorObjectConfig& out) noexcept {
    auto objects = std::atomic_load(&gObjectConfig);
    if (!objects || !gConnected.load())
        return false;
    out = *objects;
    return true;
}
bool editor_scene_sandbox(SceneSandboxConfig& out) noexcept {
    auto config = std::atomic_load(&gSceneSandboxConfig);
    if (!config || !gConnected.load())
        return false;
    out = *config;
    return true;
}
std::shared_ptr<const SceneSandboxConfig> editor_scene_sandbox_snapshot() noexcept {
    auto config = std::atomic_load(&gSceneSandboxConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
std::shared_ptr<const rig::PoseConfig> editor_scene_rig_snapshot() noexcept {
    auto config = std::atomic_load(&gSceneRigConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
std::shared_ptr<const anim::Timeline> editor_scene_anim_snapshot() noexcept {
    auto config = std::atomic_load(&gSceneAnimConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
std::shared_ptr<const anim_layers::LayerStack> editor_anim_layers_snapshot() noexcept {
    auto config = std::atomic_load(&gAnimLayersConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
void editor_set_anim_layers_snapshot_for_test(
    std::shared_ptr<const anim_layers::LayerStack> snapshot) noexcept {
    std::atomic_store(&gAnimLayersConfig, std::move(snapshot));
}
std::shared_ptr<const dense_anim::DenseBundle> editor_dense_anim_snapshot() noexcept {
    auto config = std::atomic_load(&gDenseAnimConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
void editor_set_dense_anim_snapshot_for_test(
    std::shared_ptr<const dense_anim::DenseBundle> snapshot) noexcept {
    std::atomic_store(&gDenseAnimConfig, std::move(snapshot));
}
std::shared_ptr<const stage_fx::Config> editor_stage_fx_snapshot() noexcept {
    auto config = std::atomic_load(&gStageFxConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
std::shared_ptr<const stage_fx::ExtConfig> editor_stage_fx_ext_snapshot() noexcept {
    auto config = std::atomic_load(&gStageFxExtConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
std::shared_ptr<const stage_fx::CpConfig> editor_stage_fx_cp_snapshot() noexcept {
    auto config = std::atomic_load(&gStageFxCpConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
std::shared_ptr<const stage_constraints::Config> editor_stage_constraints_snapshot() noexcept {
    auto config = std::atomic_load(&gStageConstraintsConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
std::shared_ptr<const wave2::PostFxExt> editor_wave2_post_fx() noexcept {
    auto s = std::atomic_load(&gWave2PostFx);
    return (s && gConnected.load()) ? s : std::shared_ptr<const wave2::PostFxExt>{};
}
std::shared_ptr<const wave2::CameraExt> editor_wave2_camera() noexcept {
    auto s = std::atomic_load(&gWave2Camera);
    return (s && gConnected.load()) ? s : std::shared_ptr<const wave2::CameraExt>{};
}
std::shared_ptr<const wave2::ShaderCurvesWire> editor_wave2_shader_curves() noexcept {
    auto s = std::atomic_load(&gWave2ShaderCurves);
    return (s && gConnected.load()) ? s : std::shared_ptr<const wave2::ShaderCurvesWire>{};
}
std::shared_ptr<const wave2::CutAttachBlockWire> editor_wave2_cut_attach() noexcept {
    auto s = std::atomic_load(&gWave2CutAttach);
    return (s && gConnected.load()) ? s : std::shared_ptr<const wave2::CutAttachBlockWire>{};
}
std::shared_ptr<const camera_cuts::Config> editor_camera_cuts_snapshot() noexcept {
    auto config = std::atomic_load(&gCameraCutsConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
std::shared_ptr<const shot_timing::Config> editor_shot_timing_snapshot() noexcept {
    auto config = std::atomic_load(&gShotTimingConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
void editor_set_shot_timing_snapshot_for_test(
    std::shared_ptr<const shot_timing::Config> snapshot) noexcept {
    std::atomic_store(&gShotTimingConfig, std::move(snapshot));
}
std::shared_ptr<const EditorAnimAudioConfig> editor_anim_audio_snapshot() noexcept {
    auto config = std::atomic_load(&gAnimAudioConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
std::shared_ptr<const EditorAnimWaveConfig> editor_anim_wave_snapshot() noexcept {
    auto config = std::atomic_load(&gAnimWaveConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
std::shared_ptr<const EditorAnimBusConfig> editor_anim_bus_snapshot() noexcept {
    auto config = std::atomic_load(&gAnimBusConfig);
    if (!config || !gConnected.load())
        return {};
    return config;
}
std::shared_ptr<const CollabSnapshot> editor_collab_snapshot() noexcept {
    auto config = std::atomic_load(&gCollabSnapshot);
    if (!config || !gConnected.load())
        return {};
    return config;
}
void editor_set_collab_snapshot_for_test(std::shared_ptr<const CollabSnapshot> snapshot) noexcept {
    std::atomic_store(&gCollabSnapshot, std::move(snapshot));
}
std::shared_ptr<const fx_filter::Snapshot> editor_fx_filter_snapshot() noexcept {
    auto snapshot = std::atomic_load(&gFxFilterSnapshot);
    if (!snapshot || !gConnected.load())
        return {};
    return snapshot;
}
void editor_set_fx_filter_snapshot_for_test(
    std::shared_ptr<const fx_filter::Snapshot> snapshot) noexcept {
    std::atomic_store(&gFxFilterSnapshot, std::move(snapshot));
}
namespace {
std::mutex gFxHoverBlinkMutex;
std::atomic<std::uint64_t> gFxHoverBlinkHash{0};
std::atomic<ULONGLONG> gFxHoverBlinkStartMs{0};
char gFxHoverBlinkPath[fx_filter::kPathBytes]{};
}
void editor_set_fx_hover_blink(std::uint64_t hash, const char* path) noexcept {
    const std::uint64_t prev = gFxHoverBlinkHash.load(std::memory_order_acquire);
    if (hash == 0 || !path || !path[0]) {
        if (prev != 0) {
            std::lock_guard<std::mutex> lock(gFxHoverBlinkMutex);
            gFxHoverBlinkPath[0] = '\0';
            gFxHoverBlinkHash.store(0, std::memory_order_release);
        }
        return;
    }
    if (prev == hash)
        return;
    std::lock_guard<std::mutex> lock(gFxHoverBlinkMutex);
    fx_filter::copy_text(gFxHoverBlinkPath, path);
    gFxHoverBlinkStartMs.store(GetTickCount64(), std::memory_order_relaxed);
    gFxHoverBlinkHash.store(hash, std::memory_order_release);
}
bool editor_fx_hover_blink_active() noexcept {
    return gFxHoverBlinkHash.load(std::memory_order_acquire) != 0;
}
bool editor_game_menu_open() noexcept {
    return gGameMenu.load(std::memory_order_acquire);
}
bool editor_fx_hover_suppressed(const char* path) noexcept {
    if (!path || !path[0] || gFxHoverBlinkHash.load(std::memory_order_acquire) == 0)
        return false;
    const ULONGLONG elapsed = GetTickCount64() - gFxHoverBlinkStartMs.load(std::memory_order_relaxed);
    if (((elapsed / 180ULL) & 1ULL) != 0ULL)
        return false;
    std::lock_guard<std::mutex> lock(gFxHoverBlinkMutex);
    return gFxHoverBlinkPath[0] != '\0' && fx_filter::same_path(gFxHoverBlinkPath, path);
}
std::shared_ptr<const demo_workspace_wire::Snapshot> editor_demo_workspace_snapshot() noexcept {
    auto snapshot = std::atomic_load(&gDemoWorkspaceSnapshot);
    if (!snapshot || !gConnected.load())
        return {};
    return snapshot;
}
void editor_set_demo_workspace_snapshot_for_test(
    std::shared_ptr<const demo_workspace_wire::Snapshot> snapshot) noexcept {
    std::atomic_store(&gDemoWorkspaceSnapshot, std::move(snapshot));
}
killfeed_wire::Config editor_killfeed_config() noexcept {
    auto cfg = std::atomic_load(&gKillFeedConfig);
    if (!cfg || !gConnected.load())
        return killfeed_wire::Config{};
    return *cfg;
}
void editor_set_killfeed_config_for_test(const killfeed_wire::Config* cfg) noexcept {
    if (!cfg)
        std::atomic_store(&gKillFeedConfig, std::shared_ptr<const killfeed_wire::Config>{});
    else
        std::atomic_store(&gKillFeedConfig, std::make_shared<const killfeed_wire::Config>(*cfg));
}
render_queue_wire::Snapshot editor_render_queue_snapshot() noexcept {
    auto snap = std::atomic_load(&gRenderQueueSnapshot);
    if (!snap || !gConnected.load())
        return render_queue_wire::Snapshot{};
    return *snap;
}
void editor_set_render_queue_snapshot_for_test(const render_queue_wire::Snapshot* snap) noexcept {
    if (!snap)
        std::atomic_store(&gRenderQueueSnapshot,
                          std::shared_ptr<const render_queue_wire::Snapshot>{});
    else
        std::atomic_store(&gRenderQueueSnapshot,
                          std::make_shared<const render_queue_wire::Snapshot>(*snap));
}
std::shared_ptr<const custom_mesh_wire::Config> editor_custom_mesh_snapshot() noexcept {
    if (!gConnected.load())
        return {};
    return std::atomic_load(&gCustomMeshConfig);
}
void editor_set_custom_mesh_snapshot_for_test(
    std::shared_ptr<const custom_mesh_wire::Config> snap) noexcept {
    std::atomic_store(&gCustomMeshConfig, std::move(snap));
}
film_wire::Snapshot editor_film_strip_snapshot() noexcept {
    auto snap = std::atomic_load(&gFilmStripSnapshot);
    if (!snap || !gConnected.load())
        return film_wire::Snapshot{};
    return *snap;
}
void editor_set_film_strip_snapshot_for_test(const film_wire::Snapshot* snap) noexcept {
    if (!snap)
        std::atomic_store(&gFilmStripSnapshot,
                          std::shared_ptr<const film_wire::Snapshot>{});
    else
        std::atomic_store(&gFilmStripSnapshot,
                          std::make_shared<const film_wire::Snapshot>(*snap));
}
phys_shake_wire::Config editor_phys_shake_config() noexcept {
    auto cfg = std::atomic_load(&gPhysShakeConfig);
    if (!cfg || !gConnected.load())
        return phys_shake_wire::Config{};
    return *cfg;
}
void editor_set_phys_shake_config_for_test(const phys_shake_wire::Config* cfg) noexcept {
    if (!cfg)
        std::atomic_store(&gPhysShakeConfig, std::shared_ptr<const phys_shake_wire::Config>{});
    else
        std::atomic_store(&gPhysShakeConfig,
                          std::make_shared<const phys_shake_wire::Config>(*cfg));
}
pov_smooth_wire::Config editor_pov_smooth_config() noexcept {
    auto cfg = std::atomic_load(&gPovSmoothConfig);
    if (!cfg || !gConnected.load())
        return pov_smooth_wire::Config{};
    return *cfg;
}
void editor_set_pov_smooth_config_for_test(const pov_smooth_wire::Config* cfg) noexcept {
    if (!cfg)
        std::atomic_store(&gPovSmoothConfig, std::shared_ptr<const pov_smooth_wire::Config>{});
    else
        std::atomic_store(&gPovSmoothConfig,
                          std::make_shared<const pov_smooth_wire::Config>(*cfg));
}
proj_follow_wire::Config editor_proj_follow_v2_config() noexcept {
    auto cfg = std::atomic_load(&gProjFollowV2Config);
    if (!cfg || !gConnected.load())
        return proj_follow_wire::Config{};
    return *cfg;
}
void editor_set_proj_follow_v2_config_for_test(const proj_follow_wire::Config* cfg) noexcept {
    if (!cfg)
        std::atomic_store(&gProjFollowV2Config,
                          std::shared_ptr<const proj_follow_wire::Config>{});
    else
        std::atomic_store(&gProjFollowV2Config,
                          std::make_shared<const proj_follow_wire::Config>(*cfg));
}
void editor_publish_proj_follow_telemetry(const proj_follow_runtime::LiveTelemetry& status) noexcept {
    std::unique_lock<std::mutex> lock(gProjFollowTelemetryMutex, std::try_to_lock);
    if (lock.owns_lock())
        gProjFollowTelemetry = status;
}
proj_follow_runtime::LiveTelemetry editor_proj_follow_telemetry() noexcept {
    std::lock_guard<std::mutex> lock(gProjFollowTelemetryMutex);
    return gProjFollowTelemetry;
}
std::shared_ptr<const map_edit_wire::Config> editor_map_edit_snapshot() noexcept {
    if (!gConnected.load())
        return {};
    return std::atomic_load(&gMapEditConfig);
}
void editor_set_map_edit_snapshot_for_test(
    std::shared_ptr<const map_edit_wire::Config> snap) noexcept {
    std::atomic_store(&gMapEditConfig, std::move(snap));
}
std::shared_ptr<const actor_look_wire::Config> editor_actor_look_snapshot() noexcept {
    if (!gConnected.load())
        return {};
    return std::atomic_load(&gActorLookConfig);
}
void editor_set_actor_look_for_test(
    std::shared_ptr<const actor_look_wire::Config> snap) noexcept {
    if (snap)
        actor_look_dx11::update_config(*snap);
    else
        actor_look_dx11::clear();
    std::atomic_store(&gActorLookConfig, std::move(snap));
}
std::shared_ptr<const dxr_sun_wire::Config> editor_dxr_sun_snapshot() noexcept {
    if (!gConnected.load())
        return {};
    return std::atomic_load(&gDxrSunConfig);
}
void editor_set_dxr_sun_for_test(
    std::shared_ptr<const dxr_sun_wire::Config> snap) noexcept {
    if (snap)
        dxr_sun_dx11::update_config(*snap);
    else
        dxr_sun_dx11::clear();
    std::atomic_store(&gDxrSunConfig, std::move(snap));
}
EditorBinding editor_replay_key(ReplayKey key) noexcept {
    const unsigned index = unsigned(key);
    if (index >= kReplayKeyCount)
        return EditorBinding{};
    std::uint32_t packed = demo_workspace_wire::kDefaultKeys[index];
    if (auto ws = std::atomic_load(&gDemoWorkspaceSnapshot))
        packed = ws->keys[index];
    if ((packed >> 16) > 7u)
        return EditorBinding{};
    return EditorBinding{std::uint16_t(packed & 0xFFFFu), std::uint16_t(packed >> 16)};
}
SceneSandboxRuntimeStatus editor_scene_sandbox_status() noexcept {
    return scene_sandbox_runtime::status();
}
bool editor_attach_config(EditorAttachConfig& out) noexcept {
    auto attach = std::atomic_load(&gAttachConfig);
    if (!attach || !gConnected.load())
        return false;
    out = *attach;
    return true;
}
bool editor_follow_config(EditorFollowConfig& out) noexcept {
    auto follow = std::atomic_load(&gFollowConfig);
    if (!follow || !gConnected.load())
        return false;
    out = *follow;
    return true;
}
bool editor_request_framing_factor(double factor) noexcept {
    const auto state = editor_snapshot();
    if (!std::isfinite(factor) || factor <= 0 || !state.ready || !state.paused ||
        state.busy || state.playing || state.attach_preview || !state.manual_active ||
        editor_recording_locks_cameras(editor_recording_status().state))
        return false;
    gLiteFramingFactor.store(factor);
    return true;
}
double editor_follow_fov_override() noexcept {
    if (!gConnected.load(std::memory_order_acquire))
        return 0.0;
    const auto follow = std::atomic_load(&gFollowConfig);
    if (!follow || !(follow->flags & 2))
        return 0.0;
    const double fov = gFollowFovOverride.load(std::memory_order_acquire);
    return (std::isfinite(fov) && fov >= 10.0 && fov <= 170.0) ? fov : 0.0;
}
bool editor_set_follow_fov_override(double fov_deg) noexcept {
    if (fov_deg == 0.0) {
        gFollowFovOverride.store(0.0, std::memory_order_release);
        return true;
    }
    const auto state = editor_snapshot();
    if (!std::isfinite(fov_deg) || !state.ready || state.stage || state.attach_preview ||
        !state.follow_active || state.manual_active ||
        editor_recording_locks_cameras(editor_recording_status().state))
        return false;
    gFollowFovOverride.store(std::clamp(fov_deg, 10.0, 170.0), std::memory_order_release);
    return true;
}
bool editor_camera_list(EditorCameraList& out) noexcept {
    auto list = std::atomic_load(&gCameraList);
    if (!list || !gConnected.load())
        return false;
    out = *list;
    return true;
}
bool editor_lite_replay_info(EditorLiteReplayInfo& out) noexcept {
    auto info=std::atomic_load(&gLiteReplay);
    if(!info||!gConnected.load())return false;
    out=*info;return true;
}
bool editor_capture_replace_prompt(CaptureReplacePrompt& out) noexcept {
    std::lock_guard<std::mutex> lock(gCapturePromptMutex);
    if (!gCapturePrompt.active) {
        out = {};
        return false;
    }
    out = gCapturePrompt;
    return true;
}
void editor_clear_capture_replace_prompt() noexcept {
    std::lock_guard<std::mutex> lock(gCapturePromptMutex);
    gCapturePrompt = {};
}
void editor_set_capture_replace_prompt_for_test(const CaptureReplacePrompt& prompt) noexcept {
    std::lock_guard<std::mutex> lock(gCapturePromptMutex);
    gCapturePrompt = prompt;
}
bool editor_confirm_capture_replace_prompt() noexcept {
    CaptureReplacePrompt prompt{};
    {
        std::lock_guard<std::mutex> lock(gCapturePromptMutex);
        if (!gCapturePrompt.active)
            return false;
        prompt = gCapturePrompt;
        gCapturePrompt = {};
    }
    const auto state = editor_snapshot();
    if (!state.ready || state.busy || state.playing || state.stage ||
        prompt.camera_index < 0 || prompt.revision == 0)
        return false;
    const auto lock_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(10);
    while (gEventLock.test_and_set(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() >= lock_deadline) {
            ++gDropped;
            return false;
        }
        std::this_thread::yield();
    }
    if (gLastEvent - gAcknowledged + 2 > kEditorEventCount) {
        gEventLock.clear(std::memory_order_release);
        ++gDropped;
        return false;
    }
    // Emit paired full-shot SelectCamera + Replace using the exact view framed
    // when Capture was pressed.
    {
        const auto seq = ++gLastEvent;
        EditorEvent& sel = gEvents[(seq - 1) % kEditorEventCount];
        sel = {};
        sel.sequence = seq;
        sel.action = std::uint32_t(EditorAction::SelectCamera);
        sel.value = double(prompt.camera_index);
        sel.pose[0] = double(prompt.revision);
        sel.pose[1] = 0.0;
        sel.pose[2] = 1.0; // paired_replace = 1
        sel.pose[3] = prompt.camera_time;
        sel.pose[4] = kEditorFullShotCameraTarget;
        sel.tick = state.tick;
        sel.paused = state.paused;
    }
    {
        const auto seq = ++gLastEvent;
        EditorEvent& rep = gEvents[(seq - 1) % kEditorEventCount];
        rep = {};
        rep.sequence = seq;
        rep.action = std::uint32_t(EditorAction::Replace);
        rep.value = prompt.horizontal_fov;
        for (unsigned i = 0; i < 7; ++i)
            rep.pose[i] = prompt.pose[i];
        rep.tick = state.tick;
        rep.paused = state.paused;
    }
    gEventLock.clear(std::memory_order_release);
    return true;
}
bool editor_replay_events(EditorReplayEvents& out) noexcept {
    auto events = std::atomic_load(&gReplayEvents);
    if (!events || !gConnected.load()) return false;
    out = *events; return true;
}
bool editor_cinematic_status(EditorCinematicStatus& out) noexcept {
    const auto canceled = gCinematicCanceled.load();
    if (canceled && gConnected.load()) {
        out = {}; out.token = std::uint32_t(canceled); out.revision = std::uint32_t(canceled >> 32); out.state = 3;
        return true;
    }
    auto status = std::atomic_load(&gCinematicStatus);
    if (!status || !gConnected.load()) return false;
    out = *status; return true;
}
bool editor_roster_snapshot(EditorRoster& out) noexcept {
    auto roster = std::atomic_load(&gRoster);
    if (!roster || !gConnected.load())
        return false;
    out = *roster;
    return true;
}
void editor_record_player_hero(std::uint32_t controller_index, const char* model_path) noexcept {
    if (!controller_index || controller_index > 64 || !model_path || !*model_path)
        return;
    try {
        std::lock_guard<std::mutex> lock(gPlayerHeroMutex);
        auto& slot = gPlayerHeroModels[controller_index];
        if (slot != model_path)
            slot = model_path;
    } catch (...) {
    }
}
void editor_clear_player_heroes() noexcept {
    try {
        std::lock_guard<std::mutex> lock(gPlayerHeroMutex);
        gPlayerHeroModels.clear();
    } catch (...) {
    }
}
bool editor_player_hero_model(std::uint32_t controller_index, char* out,
                              std::size_t capacity) noexcept {
    if (!out || !capacity)
        return false;
    out[0] = '\0';
    if (!controller_index || controller_index > 64)
        return false;
    try {
        std::lock_guard<std::mutex> lock(gPlayerHeroMutex);
        const auto it = gPlayerHeroModels.find(controller_index);
        if (it == gPlayerHeroModels.end() || it->second.empty())
            return false;
        std::snprintf(out, capacity, "%s", it->second.c_str());
        return true;
    } catch (...) {
        return false;
    }
}
bool editor_has_hero_portrait(const char* model_path) noexcept {
    const auto key = hero_portrait_key(model_path);
    if (key.empty())
        return true;
    try {
        std::lock_guard<std::mutex> lock(gPlayerHeroMutex);
        return gHeroPortraits.find(key) != gHeroPortraits.end();
    } catch (...) {
        return true;
    }
}
void editor_store_hero_portrait(const char* model_path,
                                std::shared_ptr<const HeroPortrait> portrait) noexcept {
    const auto key = hero_portrait_key(model_path);
    if (key.empty())
        return;
    try {
        std::lock_guard<std::mutex> lock(gPlayerHeroMutex);
        if (gHeroPortraits.size() >= 128 && gHeroPortraits.find(key) == gHeroPortraits.end())
            return;
        gHeroPortraits[key] = std::move(portrait);
    } catch (...) {
    }
}
std::shared_ptr<const HeroPortrait> editor_hero_portrait(const char* model_path) noexcept {
    const auto key = hero_portrait_key(model_path);
    if (key.empty())
        return {};
    try {
        std::lock_guard<std::mutex> lock(gPlayerHeroMutex);
        const auto it = gHeroPortraits.find(key);
        return it == gHeroPortraits.end() ? std::shared_ptr<const HeroPortrait>{} : it->second;
    } catch (...) {
        return {};
    }
}
void editor_set_engine_paused(bool known, bool paused) noexcept {
    gEnginePaused.store(paused, std::memory_order_release);
    gEnginePausedKnown.store(known, std::memory_order_release);
}
bool editor_bones_snapshot(EditorBones& out) noexcept {
    auto bones = std::atomic_load(&gBones);
    if (!bones || !gConnected.load())
        return false;
    out = *bones;
    return true;
}
video::Status editor_recording_status() noexcept {
    auto st = video::status();
    if (!editor_recording_locks_cameras(st.state)) {
        std::uint64_t frames = 0, first_qpc = 0, qpc_freq = 0;
        if (player_capture::active_capture_progress(frames, first_qpc, qpc_freq)) {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            st = editor_merge_player_capture_status(st, true, frames, first_qpc, qpc_freq,
                                                    std::uint64_t(now.QuadPart));
        }
    }
    return st;
}
bool editor_enqueue(EditorAction action, double value, const CameraPose* pose_override) noexcept {
    if (action == EditorAction::ReShade)
        return configured() && !gReShadeDeferred.load() &&
               reshade_request_overlay(!reshade_overlay_open());
    // Shot playback, Stop, Flight and explicit camera jumps take the camera
    // from the Anim lock. (PlayPause preserves the lock so Anim's synced Play
    // keeps Cam A live; overlay_win drops the lock if the replay runs outside
    // Anim Replay Sync.)
    if (action == EditorAction::Stop ||
        action == EditorAction::Flight || action == EditorAction::SelectView ||
        action == EditorAction::ViewCamera || action == EditorAction::PreviousView ||
        action == EditorAction::NextView || action == EditorAction::SceneSandboxFocusCamera)
        gAnimCameraLock.store(false, std::memory_order_release);
    if (!std::isfinite(value) ||
        std::uint32_t(action) > std::uint32_t(kEditorActionLast))
        return false;
    if ((action == EditorAction::ExportBlenderScene || action == EditorAction::CancelBlenderScene) &&
        (value != 0 || pose_override))
        return false;
    const bool preview_action=action==EditorAction::PreviewCameraCurveValue || action==EditorAction::PreviewCameraPositionTangents;
    const bool clear_preview=action==EditorAction::ClearCameraCurvePreview;
    auto state = editor_snapshot();
    if (!state.enabled && !clear_preview)
        return false;
    if (state.stage &&
        (action == EditorAction::PlayPause || action == EditorAction::SeekBack ||
         action == EditorAction::SeekForward || action == EditorAction::StepReplayTicks ||
         action == EditorAction::SeekReplayTick || action == EditorAction::FocusReplayPlayer ||
         (action >= EditorAction::SetLoopIn && action <= EditorAction::DismissDemoResume)))
        return false;
    if (state.stage &&
        (action == EditorAction::StartGameFollow || action == EditorAction::StopGameFollow ||
         action == EditorAction::SetReplayHud ||
         (action >= EditorAction::SetAttachTarget && action <= EditorAction::SetSourceBlend) ||
         action == EditorAction::SetAttachVerticalAimLock ||
         action == EditorAction::OpenBonePicker || action == EditorAction::SetPovDuration ||
         (action == EditorAction::SetVideoSource && value != 0)))
        return false;
    if ((action == EditorAction::SetVideoAeCamera || action == EditorAction::SetVideoUsdCamera) &&
        (state.busy || pose_override || (value != 0 && value != 1)))
        return false;
    if (action == EditorAction::SetVideoSfxRef &&
        (!state.stage || state.busy || pose_override || (value != 0 && value != 1)))
        return false;
    if (std::uint32_t(action) >= std::uint32_t(EditorAction::SetFogColor) &&
        std::uint32_t(action) <= std::uint32_t(EditorAction::ResetAtmosphere) &&
        (!atmosphere::valid_panel_value(unsigned(action) - unsigned(EditorAction::SetFogColor),
                                        value) ||
         (action == EditorAction::SetFogColor) != bool(pose_override) ||
         (pose_override && !atmosphere::valid_fog_color(pose_override->data()))))
        return false;
    if (action == EditorAction::SetFogClearIndoors &&
        (pose_override || (value != 0 && value != 1)))
        return false;
    if (action == EditorAction::SetSkyTint &&
        (value != 0 || !pose_override || !atmosphere::valid_fog_color(pose_override->data())))
        return false;
    if (action == EditorAction::CollabCommand &&
        (!pose_override || !valid_collab_command(value, *pose_override)))
        return false;
    if (action == EditorAction::PipCameraEdit &&
        (!pose_override || !camera_pip::valid_pip_camera_edit(value, *pose_override) ||
         !state.ready || state.playing || state.busy || state.bone_picker ||
         state.object_picker || state.owner != EditorOwner::Panel))
        return false;
    if (action == EditorAction::ApplyCameraRig) {
        if (!pose_override || !state.ready || state.playing || state.busy)
            return false;
        const auto& p = *pose_override;
        for (double v : p)
            if (!std::isfinite(v))
                return false;
        if (p[0] == 10.0) {
            if (!state.stage || !std::isfinite(value) || value < 0.0 || value != std::floor(value))
                return false;
            for (std::size_t i = 1; i <= 6; ++i)
                if (std::abs(p[i]) > 100000.0)
                    return false;
        } else if (p[0] == 11.0) {
            if (!state.stage || !std::isfinite(value) || value <= 0.0 || value != std::floor(value) ||
                p[1] < 0.0 || p[1] > 86400.0 || p[2] < 0.25 || p[2] > 60.0 ||
                p[3] < 0.0 || p[3] > 4294967295.0 || p[3] != std::floor(p[3]) ||
                (p[4] != 0.0 && p[4] != 1.0) || p[5] < 0.0 || p[5] > 240.0 ||
                std::abs(p[6]) > 10000.0)
                return false;
        } else if (p[0] < 1.0 || p[0] > 4.0 || p[0] != std::floor(p[0]) ||
                   p[1] < 0.0 || p[1] > 3.0 || p[1] != std::floor(p[1]) ||
                   p[2] < 0.05 || p[2] > 3600.0 || p[3] < 1.0 || p[3] > 100000.0 ||
                   std::abs(p[4]) > 3600.0 || std::abs(p[5]) > 100000.0 ||
                   p[6] < 0.0 || p[6] > 1000.0 || p[6] != std::floor(p[6])) {
            return false;
        }
    }
    if (action == EditorAction::SceneStageConstraint) {
        if (!pose_override || !std::isfinite(value) || value < 0.0 || value != std::floor(value))
            return false;
        const auto& p = *pose_override;
        for (double v : p)
            if (!std::isfinite(v))
                return false;
        if (p[0] < 0.0 || p[0] >= double(kConstraintOpCount) || p[0] != std::floor(p[0]))
            return false;
    }
    if (action == EditorAction::SceneHeroTake) {
        if (!state.stage || !pose_override || !std::isfinite(value) || value < 0.0 ||
            value >= 64.0 || value != std::floor(value))
            return false;
        const auto& p = *pose_override;
        if (!std::isfinite(p[0]) || p[0] < 0.0 || p[0] >= double(kHeroTakeOpCount) ||
            p[0] != std::floor(p[0]))
            return false;
        if (!std::isfinite(p[1]) || p[1] < 0.0 || p[1] > 3.0 || p[1] != std::floor(p[1]))
            return false;
    }
    if (action == EditorAction::SceneRagdollSettle) {
        if (!state.stage || !pose_override || !std::isfinite(value) || value < 0.0 ||
            value >= 64.0 || value != std::floor(value))
            return false;
        const auto& p = *pose_override;
        if (!std::isfinite(p[0]) || p[0] < 0.0 || p[0] >= double(kRagdollPresetCount) ||
            p[0] != std::floor(p[0]) || !std::isfinite(p[1]) || p[1] < 0.0 || p[1] > 1200.0)
            return false;
    }
    if (action == EditorAction::SetWave2PostFx || action == EditorAction::SetWave2Camera ||
        action == EditorAction::MoveSplineNode || action == EditorAction::SetShaderCurve ||
        action == EditorAction::SetCutAttach || action == EditorAction::ScenePoseLibraryV2) {
        if (!pose_override || !std::isfinite(value))
            return false;
        for (double v : *pose_override)
            if (!std::isfinite(v))
                return false;
    }
    // Never steal ownership into Game UI while Python is busy (it defers
    // events while busy, so an optimistic owner flip would hide the panel
    // while the game HUD stays off) or while a recording locks cameras.
    if (action == EditorAction::GameUI &&
        (state.busy || editor_recording_locks_cameras(editor_recording_status().state)))
        return false;
    const bool camera_mutation =
        action == EditorAction::Capture || action == EditorAction::Replace ||
        action == EditorAction::ReplaceTime ||
        action == EditorAction::ResetCameraPath || action == EditorAction::ClearCameraPath ||
        action == EditorAction::DeleteCamera || action == EditorAction::UndoShot ||
        action == EditorAction::RedoShot || action == EditorAction::SetCameraTime ||
        action == EditorAction::SetCameraRoll || action == EditorAction::SetCameraPosition ||
        action == EditorAction::SetCameraCurveValue || action == EditorAction::SetCameraEase ||
        action == EditorAction::SetCameraInterpolation ||
        action == EditorAction::SetCameraPositionTangents || action == EditorAction::SetFraming ||
        action == EditorAction::SeekCamera ||
        (action >= EditorAction::SetAttachTarget && action <= EditorAction::AttachReset) ||
        action == EditorAction::AttachSnap || action == EditorAction::SetAttachBone ||
        action == EditorAction::SetSourceBlend || action == EditorAction::SetAttachVerticalAimLock ||
        action == EditorAction::PipCameraEdit || action == EditorAction::ApplyCameraRig ||
        action == EditorAction::MoveSplineNode || action == EditorAction::SetCutAttach;
    if ((camera_mutation || preview_action) && editor_recording_locks_cameras(editor_recording_status().state))
        return false;
    if(clear_preview && (!pose_override || (*pose_override)[1]!=0 || (*pose_override)[2]!=0 ||
       !visualization_native_preview_request_matches(value,*pose_override))) return false;
    if (action == EditorAction::SetPauseAfterCapture &&
        (!state.ready || state.busy || state.owner != EditorOwner::Panel || pose_override ||
         (value != 0 && value != 1)))
        return false;
    if (action == EditorAction::SetCameraInterpolation &&
        (!state.ready || state.busy || state.playing || pose_override ||
         !std::isfinite(value) || value < 0.0 || value > 3.0 || value != std::floor(value)))
        return false;
    if (action == EditorAction::SetStageMapEvents &&
        (!state.stage || !state.ready || pose_override || (value != 0 && value != 1)))
        return false;
    if (action == EditorAction::PrepareCinematic) {
        EditorCameraList list{};
        if (!state.ready || !state.paused || state.busy || state.playing || state.attach_preview ||
            state.owner != EditorOwner::Panel || !pose_override || value != std::floor(value) ||
            value <= 0 || value > UINT32_MAX || !editor_camera_list(list) ||
            list.total < 2 || list.total != state.camera_count || (*pose_override)[0] != list.revision)
            return false;
        for (double component : *pose_override) if (!std::isfinite(component)) return false;
    }
    if (action == EditorAction::FocusReplayPlayer) {
        EditorReplayEvents events{};
        if (!state.ready || state.busy || state.playing || state.attach_preview ||
            state.owner != EditorOwner::Panel || pose_override ||
            value != std::floor(value) || value <= 0 || value >= 0x7fff ||
            !editor_replay_events(events) || events.status != 2)
            return false;
        bool found = false;
        for (unsigned i = 0; i < events.player_count; ++i) found |= events.players[i].id == unsigned(value);
        if (!found) return false;
    }
    if (action == EditorAction::ClearCameraPath) {
        EditorCameraList list{};
        if (!state.ready || !state.paused || state.busy || state.playing || state.attach_preview ||
            (state.owner != EditorOwner::Panel && state.owner != EditorOwner::Flight) ||
            !pose_override || value != 0 ||
            !editor_camera_list(list) || list.total != state.camera_count || (*pose_override)[0] != list.revision)
            return false;
        for (double component : *pose_override) if (!std::isfinite(component)) return false;
    }
    const bool camera_action =
        (action >= EditorAction::SelectCamera && action <= EditorAction::SetCameraRoll) ||
        action == EditorAction::SeekCamera;
    const bool curve_action = action == EditorAction::SetCameraCurveValue ||
                              action == EditorAction::SelectCurveCamera ||
                              action == EditorAction::SetCameraPositionTangents || preview_action;
    if (curve_action) {
        EditorCameraList list{};
        const auto path = visualization_snapshot();
        CameraPose curve_request=pose_override ? *pose_override : CameraPose{};
        const bool tangent_action=action==EditorAction::SetCameraPositionTangents || action==EditorAction::PreviewCameraPositionTangents;
        if(preview_action) {
            if(!pose_override || value<0 || value!=std::floor(value) || value>=NativePath::max_camera_keys*12 ||
               (!tangent_action && (!std::isfinite(curve_request[1]) || curve_request[1]<0 || curve_request[1]>6 || curve_request[1]!=std::floor(curve_request[1])))) return false;
            const auto channel=tangent_action ? (std::uint32_t(value)%12)/4 : unsigned(curve_request[1]);
            if(!visualization_native_preview_request_matches(tangent_action ? std::floor(value/12) : value,*pose_override,channel)) return false;
            curve_request[6]=0;
        }
        if (!pose_override || !state.ready || !state.focused || !state.paused || state.busy ||
            state.playing || state.attach_preview || state.owner != EditorOwner::Panel ||
            !editor_camera_list(list) || list.total != state.camera_count || !path ||
            path->camera_count() != list.total || path->project_revision() != list.revision ||
            ((tangent_action || preview_action) && (state.bone_picker || state.object_picker ||
                path->selected_camera() != state.selected_camera)) ||
            (tangent_action ?
                !valid_visualization_tangent_action(*path, value, curve_request) :
                !valid_visualization_curve_action(*path, value, curve_request,
                                                 action == EditorAction::SelectCurveCamera)))
            return false;
    }
    if (action == EditorAction::SetCameraEase) {
        EditorCameraList list{};
        const auto path = visualization_snapshot();
        if (!pose_override || !state.ready || !state.focused || !state.paused || state.busy ||
            state.playing || state.attach_preview || state.owner != EditorOwner::Panel ||
            !editor_camera_list(list) || list.total != state.camera_count || !path ||
            path->camera_count() != list.total || path->project_revision() != list.revision ||
            !valid_visualization_ease_action(*path, value, *pose_override))
            return false;
    }
    if (action == EditorAction::SetCameraPosition) {
        EditorCameraList list{};
        if (!pose_override || !state.ready || !state.focused || !state.paused || state.busy || state.playing ||
            state.attach_preview || state.owner != EditorOwner::Panel ||
            !editor_camera_list(list) || list.total != state.camera_count ||
            !valid_editor_position_action(list, value, *pose_override))
            return false;
    }
    if (camera_action) {
        EditorCameraList list{};
        const bool full_shot =
            pose_override && (*pose_override)[4] == kEditorFullShotCameraTarget &&
            (action == EditorAction::SelectCamera || action == EditorAction::DeleteCamera ||
             action == EditorAction::SetCameraTime);
        if (!pose_override || !state.ready || !state.paused || state.busy || state.playing ||
            state.attach_preview || state.owner != EditorOwner::Panel ||
            !editor_camera_list(list) || list.total != state.camera_count)
            return false;
        if (full_shot) {
            const auto path = visualization_snapshot();
            if (!path || !std::isfinite(value) || value < 0 || value != std::floor(value) ||
                value >= list.total || (*pose_override)[0] != list.revision ||
                path->camera_count() != list.total ||
                path->project_revision() != list.revision ||
                value >= double(path->graph_keys().size()) ||
                path->graph_keys()[std::size_t(value)].time != (*pose_override)[3])
                return false;
        } else if (!valid_editor_camera_action(list, action, value, (*pose_override)[0]))
            return false;
        if (action == EditorAction::SeekCamera && value != state.selected_camera)
            return false;
        for (double component : *pose_override)
            if (!std::isfinite(component))
                return false;
        if (action == EditorAction::SetCameraTime && (*pose_override)[1] < 0 &&
            (*pose_override)[2] != 1)
            return false;
    }
    if (state.bone_picker && !clear_preview && action != EditorAction::CancelBonePicker &&
        action != EditorAction::FinishBonePicker && action != EditorAction::GameUI &&
        action != EditorAction::Console && action != EditorAction::Panel &&
        action != EditorAction::Stop)
        return false;
    if (action == EditorAction::OpenBonePicker &&
        (!state.attach_selected || !state.ready || (!state.manual_active && !state.follow_active) ||
         !state.paused || state.busy || state.playing || state.owner != EditorOwner::Panel ||
         value != 0))
        return false;
    if (action == EditorAction::CancelBonePicker && (!state.bone_picker || value != 0))
        return false;
    if (action == EditorAction::ObjectPickerOpen &&
        (state.object_picker || !state.ready || !state.paused || state.busy ||
         state.playing || state.bone_picker || state.owner != EditorOwner::Panel ||
         (!state.manual_active && !state.follow_active) || value != 0))
        return false;
    if (action == EditorAction::ObjectPickerCancel && (!state.object_picker || value != 0))
        return false;
    if ((action == EditorAction::ObjectPlace || action == EditorAction::ObjectSelect ||
         action == EditorAction::ObjectDelete) && !state.object_picker)
        return false;
    if (action == EditorAction::ObjectPlace &&
        (!pose_override || !std::isfinite((*pose_override)[0]) ||
         !std::isfinite((*pose_override)[1]) || !std::isfinite((*pose_override)[2]) ||
         value < 0 || value >= 9 || value != std::floor(value)))
        return false;
    if (action == EditorAction::ObjectSelect &&
        (value < 0 || value >= 64 || value != std::floor(value)))
        return false;
    if (action == EditorAction::ObjectDelete &&
        (value < 0 || value >= 64 || value != std::floor(value)))
        return false;
    if (action == EditorAction::ObjectTransform &&
        (!state.object_picker || !pose_override || value < 0 || value >= 64 ||
         value != std::floor(value)))
        return false;
    if (action == EditorAction::ObjectTransform) {
        for (unsigned i = 0; i < 7; ++i)
            if (!std::isfinite((*pose_override)[i]))
                return false;
        if ((*pose_override)[6] < 0.05 || (*pose_override)[6] > 20.0)
            return false;
    }
    // Scene sandbox v2 actions (149..163). Actions that carry a world point or
    // parameter payload pass it in `pose_override`; validate index and finite
    // ranges here so every real drawer gesture reaches the editor cleanly.
    const bool sandbox_pose_action =
        action == EditorAction::SceneSandboxPlaceProp ||
        action == EditorAction::SceneSandboxPlaceLight ||
        action == EditorAction::SceneSandboxTransform ||
        action == EditorAction::SceneSandboxSetLightType ||
        action == EditorAction::SceneSandboxSetColor ||
        action == EditorAction::SceneSandboxSetIntensity ||
        action == EditorAction::SceneSandboxSetRadius ||
        action == EditorAction::SceneSandboxSetSoftness ||
        action == EditorAction::SceneSandboxSetCone ||
        action == EditorAction::SceneSandboxSetFlags ||
        action == EditorAction::SceneSandboxSetModel ||
        action == EditorAction::SceneSandboxRename ||
        action == EditorAction::SceneSandboxAimFromCamera ||
        action == EditorAction::SceneSandboxRigControl ||
        action == EditorAction::SceneSandboxRigBone ||
        action == EditorAction::SceneSandboxRigReset ||
        action == EditorAction::SceneSandboxRigPreset ||
        action == EditorAction::SceneSandboxRigClip ||
        action == EditorAction::SceneSandboxRigFreeze ||
        action == EditorAction::SceneSandboxRigCloth ||
        action == EditorAction::SceneSandboxRigDetail ||
        action == EditorAction::SceneSandboxRigIk ||
        action == EditorAction::SceneSandboxRigMeshGroups ||
        action == EditorAction::SceneSandboxRigProp ||
        action == EditorAction::SceneSandboxAddThreePointRig ||
        action == EditorAction::SceneSandboxRigMirror ||
        action == EditorAction::SceneSandboxRigPoseLib ||
        action == EditorAction::SceneSandboxPlaceMesh ||
        action == EditorAction::SceneSandboxSetMeshLook;
    const bool anim_action = action == EditorAction::SceneAnimTimeline ||
                             action == EditorAction::SceneAnimClip ||
                             action == EditorAction::SceneAnimPoseKey ||
                             action == EditorAction::SceneAnimMoveKey;
    if (anim_action &&
        (!pose_override ||
         !anim::valid_action(unsigned(action) - unsigned(EditorAction::SceneAnimTimeline), value,
                             pose_override->data())))
        return false;
    const bool stage_fx_action =
        action == EditorAction::SceneAnimFxAdd || action == EditorAction::SceneAnimFxEdit;
    if (stage_fx_action &&
        (!state.ready || state.busy || !state.paused || state.playing || state.attach_preview ||
         state.blender_exporting ||
         editor_recording_locks_cameras(editor_recording_status().state) || !pose_override ||
         !stage_fx::valid_action(unsigned(action) - unsigned(EditorAction::SceneAnimFxAdd), value,
                                 pose_override->data())))
        return false;
    const bool camera_cut_action =
        action == EditorAction::SceneAnimCamera || action == EditorAction::SceneAnimCut;
    if (camera_cut_action &&
        (!state.ready || state.busy || state.playing || state.attach_preview ||
         state.blender_exporting ||
         editor_recording_locks_cameras(editor_recording_status().state) || !pose_override ||
         !camera_cuts::valid_action(unsigned(action) - unsigned(EditorAction::SceneAnimCamera),
                                    value, pose_override->data())))
        return false;
    const bool speed_action = action == EditorAction::SceneAnimSpeed;
    if (speed_action &&
        (!state.ready || state.busy || state.playing || state.attach_preview ||
         state.blender_exporting ||
         editor_recording_locks_cameras(editor_recording_status().state) || !pose_override ||
         !speed_curve::valid_action(value, pose_override->data())))
        return false;
    if (action == EditorAction::SceneAnimClipboard) {
        if (!pose_override || !state.ready || state.busy || state.playing ||
            state.attach_preview || state.blender_exporting ||
            editor_recording_locks_cameras(editor_recording_status().state) ||
            !std::isfinite(value) || value != std::floor(value) || value < kAnimClipBegin ||
            value > kAnimClipPasteToTarget)
            return false;
        const auto& p = *pose_override;
        for (unsigned i = 0; i < 7; ++i)
            if (!std::isfinite(p[i]))
                return false;
        const unsigned op = unsigned(value);
        unsigned used = 0;
        if (op == kAnimClipStage) {
            used = 7;
            const double kind = p[0];
            if (kind != 1 && kind != 2 && kind != 3 && kind != 5 && kind != 8)
                return false;
            if (p[1] < 0 || p[1] > 1.0e6 || p[1] != std::floor(p[1]) ||
                std::fmod(p[1], double(kAnimClipChunk)) != 0)
                return false;
            constexpr double kMaskLimit = double(std::uint64_t(1) << kAnimClipMaskBits);
            for (unsigned i = 2; i < 7; ++i)
                if (p[i] < 0 || p[i] >= kMaskLimit || p[i] != std::floor(p[i]))
                    return false;
        } else if (op == kAnimClipPaste) {
            used = 1;
            if (p[0] < 0 || p[0] > double(anim::kDurationMax))
                return false;
        } else if (op == kAnimClipDuplicate) {
            used = 2;
            if (p[0] < 0 || p[0] > double(anim::kDurationMax) || p[1] < 0 ||
                p[1] > double(anim::kChainBlendMax))
                return false;
        } else if (op == kAnimClipBatchEasing) {
            used = 1;
            if (p[0] != std::floor(p[0]) || p[0] < 0 || p[0] > 2)
                return false;
        } else if (op == kAnimClipScale) {
            used = 1;
            if (p[0] < 0.25 || p[0] > 4.0 || std::abs(p[0] - 1.0) < 1e-4)
                return false;
        } else if (op == kAnimClipPasteToTarget) {
            used = 2;
            if (p[0] < 0 || p[0] > double(anim::kDurationMax) || p[1] < 1 ||
                p[1] > double(0xffffffffu) || p[1] != std::floor(p[1]))
                return false;
        }
        for (unsigned i = used; i < 7; ++i)
            if (p[i] != 0.0)
                return false;
    }
    if (action == EditorAction::SceneSandboxAttach) {
        rig::AttachRequest request;
        if (!pose_override || !rig::decode_attach_request(value, request) ||
            !state.ready || state.busy || state.playing ||
            editor_recording_locks_cameras(editor_recording_status().state))
            return false;
        const auto& p = *pose_override;
        for (unsigned i = 0; i < 7; ++i)
            if (!std::isfinite(p[i]) || (i < 6 && std::abs(p[i]) > 1.0e6))
                return false;
        if (p[6] < 0.05 || p[6] > 20.0)
            return false;
    }
    if (action == EditorAction::SetFramingGuide || action == EditorAction::SetCameraLookAt ||
        action == EditorAction::SetDofFocusTarget || action == EditorAction::SetCameraShake) {
        if (!pose_override || value < 0 || value != std::floor(value) || value > 4294967295.0)
            return false;
        const auto& p = *pose_override;
        for (unsigned i = 0; i < 7; ++i)
            if (!std::isfinite(p[i]))
                return false;
        auto whole = [](double v, double high) { return v >= 0 && v <= high && v == std::floor(v); };
        unsigned used = 3;
        if (action == EditorAction::SetFramingGuide) {
            used = 4;
            if (value != 0 || !whole(p[0], cinema::kAspectPresetCount - 1) || !whole(p[1], 100) ||
                !whole(p[2], cinema::kGuideBits) || !whole(p[3], cinema::kSocialPresetCount - 1))
                return false;
        } else if (action == EditorAction::SetCameraLookAt) {
            used = 5;
            if (!whole(p[0], cinema::kAnchorCount - 1) || p[1] < 0 || p[1] > cinema::kWeightMax ||
                std::abs(p[2]) > cinema::kOffsetLimit || std::abs(p[3]) > cinema::kOffsetLimit ||
                std::abs(p[4]) > cinema::kOffsetLimit)
                return false;
        } else if (action == EditorAction::SetDofFocusTarget) {
            if (!whole(p[0], cinema::kAnchorCount - 1) ||
                std::abs(p[1]) > cinema::kFocusOffsetLimit || p[2] < 0 ||
                p[2] > cinema::kSmoothingMax)
                return false;
        } else {
            if (value == cinema::kShakeKeyOpAdd) {
                if (p[0] < 0.0 || p[0] > cinema::kShakeKeyTimeMax || p[1] < 0.0 ||
                    p[1] > cinema::kIntensityMax || p[2] < cinema::kSpeedMin ||
                    p[2] > cinema::kSpeedMax)
                    return false;
            } else if (value == cinema::kShakeKeyOpDelete) {
                used = 1;
                if (p[0] < 0.0 || p[0] >= double(cinema::kMaxShakeKeys) ||
                    p[0] != std::floor(p[0]))
                    return false;
            } else if (value == cinema::kShakeKeyOpClear) {
                used = 0;
            } else if (value >= cinema::kShakeCount || p[0] < 0 || p[0] > cinema::kIntensityMax ||
                       p[1] < cinema::kSpeedMin || p[1] > cinema::kSpeedMax ||
                       p[2] != std::floor(p[2]) || p[2] < cinema::kSeedMin ||
                       p[2] > cinema::kSeedMax) {
                return false;
            }
        }
        for (unsigned i = used; i < 7; ++i)
            if (p[i] != 0.0)
                return false;
    }
    if (sandbox_pose_action) {
        if (!pose_override || !std::isfinite(value) || value < 0 || value != std::floor(value))
            return false;
        const bool index_action = action != EditorAction::SceneSandboxPlaceProp &&
                                  action != EditorAction::SceneSandboxPlaceLight &&
                                  action != EditorAction::SceneSandboxPlaceMesh;
        if (index_action && value >= 64)
            return false;
        for (unsigned i = 0; i < 7; ++i)
            if (!std::isfinite((*pose_override)[i]))
                return false;
        if (action == EditorAction::SceneSandboxTransform) {
            for (unsigned i = 0; i < 6; ++i)
                if (std::abs((*pose_override)[i]) > 1.0e6)
                    return false;
            if ((*pose_override)[6] < 0.05 || (*pose_override)[6] > 20.0)
                return false;
        } else if (action == EditorAction::SceneSandboxSetSoftness) {
            const auto& p = *pose_override;
            if (p[0] < 0.0 || p[0] > 1.0 || p[1] < 0.0 || p[1] > 100.0 ||
                !(p[2] == double(scene_sandbox::kSoftYLinked) || (p[2] >= 0.0 && p[2] <= 1.0)) ||
                !(p[3] == 0.0 || (p[3] >= double(scene_sandbox::kLuminaireScaleMin) - 1e-6 &&
                                  p[3] <= double(scene_sandbox::kLuminaireScaleMax) + 1e-6)))
                return false;
            if (p[4] < 0.0 || p[4] > double(scene_sandbox::kPlumePresetCount) ||
                p[4] != std::floor(p[4]))
                return false;
            for (unsigned i = 5; i < 7; ++i)
                if (p[i] != 0.0)
                    return false;
        } else if (action == EditorAction::SceneSandboxSetFlags) {
            const double raw = (*pose_override)[0];
            constexpr unsigned kAllowed =
                (scene_sandbox::kRowFlagMask & ~scene_sandbox::kRowRig) |
                scene_sandbox::kRowRetiredLightMode;
            if (raw < 0 || raw > double(kAllowed) || raw != std::floor(raw))
                return false;
            const unsigned bits = unsigned(raw);
            if ((bits & ~kAllowed) != 0)
                return false;
            for (unsigned i = 1; i < 7; ++i)
                if ((*pose_override)[i] != 0.0)
                    return false;
        } else if (action == EditorAction::SceneSandboxAddThreePointRig) {
            const auto& p = *pose_override;
            if (p[0] < 0 || p[0] >= double(kThreePointRigPresets) || p[0] != std::floor(p[0]))
                return false;
            for (unsigned i = 1; i < 7; ++i)
                if (p[i] != 0.0)
                    return false;
        } else if (action == EditorAction::SceneSandboxRigMirror) {
            for (unsigned i = 0; i < 7; ++i)
                if ((*pose_override)[i] != 0.0)
                    return false;
        } else if (action == EditorAction::SceneSandboxRigPoseLib) {
            const auto& p = *pose_override;
            if (p[0] < 0 || p[0] >= double(kPoseLibOps) || p[0] != std::floor(p[0]) ||
                p[1] < 0 || p[1] > double(kPoseLibMaxId) || p[1] != std::floor(p[1]) ||
                (p[0] == 1 && p[1] != 0))
                return false;
            for (unsigned i = 2; i < 7; ++i)
                if (p[i] != 0.0)
                    return false;
        } else if (action == EditorAction::SceneSandboxPlaceProp ||
                   action == EditorAction::SceneSandboxPlaceLight ||
                   action == EditorAction::SceneSandboxPlaceMesh) {
            if (action == EditorAction::SceneSandboxPlaceLight &&
                value > double(scene_sandbox::kPlaceFogVolume))
                return false;
            for (unsigned i = 0; i < 3; ++i)
                if (std::abs((*pose_override)[i]) > 1.0e6)
                    return false;
        } else if (action == EditorAction::SceneSandboxSetMeshLook) {
            const auto& p = *pose_override;
            if (p[0] < 0.0 || p[0] > 5.0 || p[0] != std::floor(p[0]))
                return false;
        } else if (action == EditorAction::SceneSandboxAimFromCamera) {
            for (unsigned i = 0; i < 6; ++i)
                if (std::abs((*pose_override)[i]) > 1.0e6)
                    return false;
        } else if (action == EditorAction::SceneSandboxRigControl) {
            const double control = (*pose_override)[0];
            if (control < 0 || control >= double(rig::kControlCount) ||
                control != std::floor(control) || std::abs((*pose_override)[1]) > 360.0)
                return false;
        } else if (action == EditorAction::SceneSandboxRigPreset) {
            const double preset = (*pose_override)[0];
            if (preset < 0 || preset >= double(rig::Preset::Count) ||
                preset != std::floor(preset))
                return false;
        } else if (action == EditorAction::SceneSandboxRigClip) {
            const auto& p = *pose_override;
            const bool clearing = p[0] == 0.0;
            const bool speed_ok =
                (clearing && p[2] == 0.0) ||
                (p[2] >= double(rig::kClipSpeedMin) - 1e-6 &&
                 p[2] <= double(rig::kClipSpeedMax) + 1e-6);
            if (p[0] < 0 || p[0] > 4294967295.0 || p[0] != std::floor(p[0]) || p[1] < 0 ||
                p[1] > double(rig::kClipMaxTime) || !speed_ok || p[3] < 0 || p[3] > 7 ||
                p[3] != std::floor(p[3]) || (p[4] != 0 && p[4] != 1))
                return false;
        } else if (action == EditorAction::SceneSandboxRigCloth) {
            const auto& p = *pose_override;
            if (p[0] < 0 || p[0] > 7 || p[0] != std::floor(p[0]) || p[1] < 0 || p[1] > 1 ||
                p[2] < 0 || p[2] > 1 || p[3] < 0 || p[3] > double(rig::kClothStrengthMax) ||
                p[4] < 0 || p[4] > double(rig::kClothStrengthMax) || (p[5] != 0 && p[5] != 1))
                return false;
        } else if (action == EditorAction::SceneSandboxRigIk) {
            // pose[0] op: 0..3 one limb (rig::Limb) with [1..3] its model-space
            // target, [4] roll degrees, [5] 1 on / 0 off; 4 the pelvis offset
            // in [1]; 5 every limb off and the pelvis back to 0; 6 one baked
            // bone override ([1] bone key, [2..4] pitch, yaw, roll); 7 legs
            // Limit (0) / Stretch (1) in [1]. [6] the undo mode, a whole
            // number: 0 its own step, 1 a drag / slider merge, 2..0x7FFFFFFF a
            // batch token every event of one Pin feet or Off click shares.
            const auto& p = *pose_override;
            if (p[0] < 0 || p[0] > 7 || p[0] != std::floor(p[0]) || !(p[6] >= 0) ||
                p[6] > double(0x7FFFFFFFu) || p[6] != std::floor(p[6]))
                return false;
            const int op = int(p[0]);
            if (op < int(rig::kLimbCount)) {
                for (unsigned i = 1; i < 4; ++i)
                    if (std::abs(p[i]) > double(rig::kIkTargetLimit))
                        return false;
                if (std::abs(p[4]) > double(rig::kIkRollMax) || (p[5] != 0 && p[5] != 1))
                    return false;
            } else if (op == int(rig::kIkPelvisPart)) {
                if (std::abs(p[1]) > double(rig::kPelvisMax) || p[2] != 0 || p[3] != 0 ||
                    p[4] != 0 || p[5] != 0)
                    return false;
            } else if (op == 5) {
                for (unsigned i = 1; i < 6; ++i)
                    if (p[i] != 0)
                        return false;
            } else if (op == 7) {
                if ((p[1] != 0 && p[1] != 1) || p[2] != 0 || p[3] != 0 || p[4] != 0 || p[5] != 0)
                    return false;
            } else {
                if (p[1] < double(rig::kBoneKeyBit) || p[1] > 4294967295.0 ||
                    p[1] != std::floor(p[1]) || p[5] != 0)
                    return false;
                for (unsigned i = 2; i < 5; ++i)
                    if (std::abs(p[i]) > double(rig::kBoneAngleLimit))
                        return false;
            }
        } else if (action == EditorAction::SceneSandboxRigMeshGroups) {
            const auto& p = *pose_override;
            if ((p[0] != 0 && p[0] != 1) || p[3] != 0 || p[4] != 0 || p[5] != 0 || p[6] != 0)
                return false;
            for (unsigned i = 1; i < 3; ++i)
                if (p[i] < 0 || p[i] > 4294967295.0 || p[i] != std::floor(p[i]) ||
                    (p[0] == 1 && p[i] != 0))
                    return false;
        } else if (action == EditorAction::SceneSandboxRigProp) {
            const auto& p = *pose_override;
            std::size_t props = 0;
            rig::hero_props(props);
            if (p[0] < 0 || p[0] >= double(props) || p[0] != std::floor(p[0]))
                return false;
            for (unsigned i = 1; i < 7; ++i)
                if (p[i] != 0)
                    return false;
        } else if (action == EditorAction::SceneSandboxRigDetail &&
                   (*pose_override)[0] == double(rig::kDetailLookTarget)) {
            if (!rig::valid_look_target_request(pose_override->data()))
                return false;
        } else if (action == EditorAction::SceneSandboxRigDetail &&
                   ((*pose_override)[0] == double(rig::kDetailRoot) ||
                    (*pose_override)[0] == double(rig::kDetailRootMerge))) {
            const auto& p = *pose_override;
            for (unsigned i = 1; i < 7; ++i) {
                const double limit =
                    i < 4 ? double(rig::kRootPositionLimit) : double(rig::kRootAngleLimit);
                if (!std::isfinite(p[i]) || std::abs(p[i]) > limit)
                    return false;
            }
        } else if (action == EditorAction::SceneSandboxRigDetail) {
            const auto& p = *pose_override;
            rig::DetailGroup group{};
            if (!rig::wire_op_to_detail_group(p[0], group))
                return false;
            const bool pair_reset =
                p[3] == 2 && (group == rig::DetailGroup::Face ||
                              group == rig::DetailGroup::FaceExpr ||
                              group == rig::DetailGroup::FaceLR);
            if ((p[3] != 0 && p[3] != 1 && !pair_reset) || p[4] != 0 || p[5] != 0 || p[6] != 0)
                return false;
            const std::size_t first = std::size_t(group) * rig::kDetailGroupSize;
            for (unsigned half = 0; half < 2; ++half) {
                const double packed = p[1 + half];
                if (packed < 0 || packed > 4294967295.0 || packed != std::floor(packed))
                    return false;
                const auto bits = std::uint32_t(packed);
                for (unsigned at = 0; at < 4; ++at) {
                    const int value = int((bits >> (8 * at)) & 0xFFu) - rig::kDetailBias;
                    const auto& info = rig::detail_info(rig::Detail(first + half * 4 + at));
                    if (value < info.min || value > info.max)
                        return false;
                }
            }
        } else if (action == EditorAction::SceneSandboxRigFreeze) {
            const auto& p = *pose_override;
            const bool empty = p[2] == 0;
            if (p[0] < 1 || p[0] > 4294967295.0 || p[0] != std::floor(p[0]) || p[1] < 0 ||
                p[1] != std::floor(p[1]) || p[2] < 0 || p[2] > double(rig::kFreezeCap) ||
                p[2] != std::floor(p[2]) || (empty ? p[1] != 0 || p[3] != 0 : p[1] >= p[2]))
                return false;
            if (!empty && (p[3] < double(rig::kBoneKeyBit) || p[3] > 4294967295.0 ||
                           p[3] != std::floor(p[3])))
                return false;
            for (unsigned i = 4; i < 7; ++i)
                if (std::abs(p[i]) > double(rig::kBoneAngleLimit))
                    return false;
        } else if (action == EditorAction::SceneSandboxRigBone ||
                   action == EditorAction::SceneSandboxRigReset) {
            const double key = (*pose_override)[0];
            const bool whole = action == EditorAction::SceneSandboxRigReset && key == 0;
            if (!whole && (key < double(rig::kBoneKeyBit) || key > 4294967295.0 ||
                           key != std::floor(key)))
                return false;
            if (action == EditorAction::SceneSandboxRigBone)
                for (unsigned i = 1; i < 4; ++i)
                    if (std::abs((*pose_override)[i]) > 360.0)
                        return false;
        }
    }
    if (action == EditorAction::FinishBonePicker &&
        (!state.bone_picker || !pose_override || !std::isfinite((*pose_override)[0]) ||
         (*pose_override)[0] < 0 || (*pose_override)[0] > 4294967295.0 ||
         (*pose_override)[0] != std::floor((*pose_override)[0]) || value < 0 ||
         value >= kPickerMaxBones || value != std::floor(value)))
        return false;
    if (action == EditorAction::ResetCameraPath &&
        (!state.ready || state.playing || state.busy || !state.camera_count ||
         state.owner != EditorOwner::Panel || value != 0))
        return false;
    if (action == EditorAction::StartGameFollow) {
        if (!state.follow_available || !state.ready || state.busy ||
            state.playing || state.attach_preview || state.owner != EditorOwner::Panel ||
            !pose_override || value < 0 || value > 400)
            return false;
        for (double component : *pose_override)
            if (!std::isfinite(component))
                return false;
        if (std::abs((*pose_override)[0]) > 150 || std::abs((*pose_override)[1]) > 150)
            return false;
        if ((*pose_override)[2] == -1) {
            const double mode = (*pose_override)[3];
            const double custom = (*pose_override)[4];
            const double steady = (*pose_override)[5];
            if ((mode != 2 && mode != 3) || (custom != 0 && custom != 1) ||
                (steady != 0 && steady != 1) || (*pose_override)[6] != 0)
                return false;
        } else {
            EditorRoster roster{};
            if (!editor_roster_snapshot(roster) || (*pose_override)[2] < 0 ||
                (*pose_override)[2] != std::floor((*pose_override)[2]) ||
                (*pose_override)[2] >= roster.count)
                return false;
            const auto& player = roster.players[std::size_t((*pose_override)[2])];
            if ((*pose_override)[3] != player.handle || (*pose_override)[4] != player.entity_index ||
                (*pose_override)[5] != std::uint32_t(player.model) ||
                (*pose_override)[6] != std::uint32_t(player.model >> 32))
                return false;
        }
    }
    if (action == EditorAction::SetReplayHud &&
        (!state.ready || state.busy || state.playing || state.owner != EditorOwner::Panel ||
         (value != 0 && value != 1) || pose_override))
        return false;
    if (action == EditorAction::StopGameFollow &&
        (!state.follow_pending || state.busy || value != 0 || pose_override))
        return false;
    if (action >= EditorAction::SetDofEnabled && action <= EditorAction::SetDofTilt)
        return false;
    if (action >= EditorAction::SetCitadelDofEnabled &&
        action <= EditorAction::SetCitadelDofFocusDistance &&
        (!state.citadel_dof_available || !state.ready || !state.paused || state.playing ||
         state.busy || !state.camera_count || state.owner != EditorOwner::Panel ||
         (action == EditorAction::SetCitadelDofEnabled && value != 0 && value != 1) ||
         (action == EditorAction::SetCitadelDofSensorSize && (value < .5 || value > 3)) ||
         (action == EditorAction::SetCitadelDofFocusDistance && (value < 0 || value > 10000))))
        return false;
    if (action >= EditorAction::SetAttachTarget && action <= EditorAction::SetSourceBlend &&
        (!state.attach_available || !state.ready || state.playing || state.busy ||
         (!state.camera_count && action != EditorAction::SetAttachTarget &&
          action != EditorAction::AttachCycleTarget) ||
         state.owner != EditorOwner::Panel))
        return false;
    if (action == EditorAction::SetAttachVerticalAimLock) {
        EditorCameraList list{};
        if (!state.attach_available || !state.attach_selected || state.attach_point == 0 ||
            !state.ready || !state.paused || state.playing || state.busy || state.attach_preview ||
            state.bone_picker || state.owner != EditorOwner::Panel ||
            (value != 0 && value != 1) || !pose_override || !editor_camera_list(list) ||
            list.total != state.camera_count || state.selected_camera >= list.total ||
            (*pose_override)[0] != list.revision || (*pose_override)[1] != state.selected_camera)
            return false;
        for (double component : *pose_override)
            if (!std::isfinite(component)) return false;
    }
    if (action == EditorAction::SetAttachTarget &&
        (value != std::floor(value) || value < 0 || value >= state.roster_count))
        return false;
    if (action == EditorAction::SetAttachPoint && value != 0 && value != 1 && value != 2)
        return false;
    if (action == EditorAction::SetAttachSmoothing && (value < 0 || value > 5))
        return false;
    if (action == EditorAction::SetAttachHide &&
        (value < 0 || value > 3 || value != std::floor(value)))
        return false;
    if (action == EditorAction::AttachPreview && value != 0 && value != 1)
        return false;
    if (action == EditorAction::AttachPreview &&
        (!state.attach_selected ||
         (!state.manual_active && !(state.follow_active && state.paused))))
        return false;
    if (action == EditorAction::AttachSnap && value != 0)
        return false;
    if (action == EditorAction::AttachSnap &&
        (!state.attach_selected || !state.manual_active || !state.paused || state.playing ||
         state.attach_preview))
        return false;
    if (action == EditorAction::StepReplayTicks &&
        (!state.ready || state.playing || state.busy || state.attach_preview ||
         state.owner != EditorOwner::Panel ||
         (std::abs(value) != 1 && std::abs(value) != 2 && std::abs(value) != 5 &&
          std::abs(value) != 10 && std::abs(value) != 25)))
        return false;
    if (action == EditorAction::SeekShot && value > state.duration &&
        float(value) <= float(state.duration))
        value = state.duration;
    if (action == EditorAction::SeekShot &&
        (!state.ready || state.playing || state.busy || !state.camera_count ||
         state.owner != EditorOwner::Panel || value < 0 || value > state.duration))
        return false;
    if (action == EditorAction::SetSourceBlend && (value < 0 || value > 10))
        return false;
    if ((action == EditorAction::SetConfettiEnabled ||
         action == EditorAction::SetConfettiDespawnOnGround) &&
        value != 0 && value != 1)
        return false;
    if (action == EditorAction::SetConfettiSpawnHeight && (value < 100 || value > 1500))
        return false;
    if (action == EditorAction::SetParticlePreset &&
        (value != std::floor(value) || value < 0 || value >= confetti::kPresetCount))
        return false;
    if (action == EditorAction::SetParticleIntensity && (value < .25 || value > 3))
        return false;
    if (std::uint32_t(action) >= std::uint32_t(EditorAction::SetWeatherPreset) &&
        std::uint32_t(action) <= std::uint32_t(EditorAction::SetWeatherIncludeEffects) &&
        !weather::valid_panel_value(unsigned(action) - unsigned(EditorAction::SetWeatherPreset),
                                    value))
        return false;
    if (action == EditorAction::SetWeatherHeroTracks && value != 0.0 && value != 1.0)
        return false;
    if (action == EditorAction::SetWeatherQuality && value != 0.0 && value != 1.0)
        return false;
    if (action == EditorAction::ToggleAutoExposureLock && (pose_override || value != 0))
        return false;
    if (action == EditorAction::SetExposurePin &&
        (pose_override || !std::isfinite(value) || (value != 0.0 && (value < 0.1 || value > 4.0))))
        return false;
    if ((action == EditorAction::SetVideoCleanWorldPlate || action == EditorAction::SetVideoLayerSky) &&
        (pose_override || (value != 0.0 && value != 1.0)))
        return false;
    if (action == EditorAction::SetVideoAov && (pose_override || !editor_aov_action_valid(value)))
        return false;
    if (action == EditorAction::SetPostFxOptics) {
        if (!pose_override || !std::isfinite(value) || value != std::floor(value) || value < 0.0 ||
            value > 4.0)
            return false;
        for (int i = 0; i < 4; ++i)
            if (!std::isfinite((*pose_override)[i]))
                return false;
    }
    if (action == EditorAction::SetHudPreset) {
        if (pose_override || !std::isfinite(value) || value != std::floor(value) || value < 0.0)
            return false;
        const auto code = static_cast<std::uint32_t>(value);
        const bool is_toggle = (code == 256u || code == 257u);
        const bool is_preset = ((code / 16u) < 4u && (code % 16u) < 4u);
        if (!is_toggle && !is_preset)
            return false;
    }
    if (action == EditorAction::SetAttachDeadEyes) {
        if (!pose_override || !std::isfinite(value) || value != std::floor(value) || value < 0.0 ||
            value > 2.0)
            return false;
        const double v = (*pose_override)[0];
        const double max_v = value == 0.0 ? 2.0 : 1.0;
        if (!std::isfinite(v) || v != std::floor(v) || v < 0.0 || v > max_v)
            return false;
    }
    if (action == EditorAction::ViewportPickCommit) {
        if (!pose_override || !std::isfinite(value) || value != std::floor(value) || value < 1.0)
            return false;
        for (int i = 0; i < 7; ++i)
            if (!std::isfinite((*pose_override)[i]))
                return false;
    }
    if (action == EditorAction::SceneSandboxLightMount) {
        if (!pose_override || !state.ready || state.busy || state.playing ||
            editor_recording_locks_cameras(editor_recording_status().state) ||
            !std::isfinite(value) || value != std::floor(value) || value < 1.0 ||
            value > 16777215.0)
            return false;
        for (int i = 0; i < 7; ++i)
            if (!std::isfinite((*pose_override)[i]))
                return false;
        const double op = (*pose_override)[0];
        if (op != std::floor(op) || op < 0.0 || op > 5.0)
            return false;
    }
    if (action == EditorAction::SetKillFeedConfig) {
        if (!pose_override || !std::isfinite(value) || value != std::floor(value) || value < 0.0 ||
            value > 13.0)
            return false;
        if (value == 12.0 &&
            (state.busy || editor_recording_locks_cameras(editor_recording_status().state)))
            return false;
        for (int i = 0; i < 7; ++i)
            if (!std::isfinite((*pose_override)[i]))
                return false;
    }
    if (action == EditorAction::RenderQueueAddCurrent ||
        action == EditorAction::RenderQueuePauseResume ||
        action == EditorAction::RenderQueueCancelAll) {
        if (pose_override || !std::isfinite(value))
            return false;
        if (action == EditorAction::RenderQueuePauseResume &&
            (value != std::floor(value) || value < 0.0 || value > 2.0))
            return false;
    }
    if (action == EditorAction::RenderQueueSkipJob ||
        action == EditorAction::RenderQueueRetryJob) {
        if (!std::isfinite(value))
            return false;
        if (pose_override) {
            for (int i = 0; i < 7; ++i)
                if (!std::isfinite((*pose_override)[i]))
                    return false;
        }
    }
    if (action == EditorAction::FilmStripAction) {
        if (!std::isfinite(value) || value != std::floor(value) || value < 0.0 || value > 7.0)
            return false;
        if (pose_override) {
            for (int i = 0; i < 7; ++i)
                if (!std::isfinite((*pose_override)[i]))
                    return false;
        }
    }
    if (action == EditorAction::SceneSandboxRigFacePins) {
        if (!pose_override || !std::isfinite(value) || value != std::floor(value) || value < 0.0 ||
            value >= double(scene_sandbox::kMaxItems))
            return false;
        const auto& p = *pose_override;
        for (int i = 0; i < 7; ++i)
            if (!std::isfinite(p[i]) || p[i] != std::floor(p[i]))
                return false;
        if (p[4] < 1.0 || p[4] > 8.0 || p[5] != 0.0 || (p[6] != 0.0 && p[6] != 1.0 && p[6] != 2.0))
            return false;
        for (int i = 0; i < 4; ++i)
            if (p[i] < 0.0 || p[i] > 4294967295.0)
                return false;
    }
    if (action == EditorAction::SceneSandboxRigIkSpace) {
        if (!pose_override || !std::isfinite(value) || value != std::floor(value) || value < 0.0 ||
            value >= double(scene_sandbox::kMaxItems))
            return false;
        const auto& p = *pose_override;
        for (int i = 0; i < 7; ++i)
            if (!std::isfinite(p[i]))
                return false;
        if (p[0] < 0.0 || p[0] > 4294967295.0 || p[0] != std::floor(p[0]) || p[6] != 0.0)
            return false;
        const std::uint32_t bits = static_cast<std::uint32_t>(p[0]);
        if ((bits & 0xFu) > 3u || ((bits >> 4) & 0xFu) >= std::uint32_t(rig::kLimbCount) ||
            ((bits >> 8) & 0xFu) >= std::uint32_t(rig::kIkSpaceCount))
            return false;
    }
    if (action == EditorAction::SceneAnimLayer) {
        if (!pose_override || !std::isfinite(value) || value != std::floor(value) || value < 1.0 ||
            value > 4294967295.0)
            return false;
        for (int i = 0; i < 7; ++i)
            if (!std::isfinite((*pose_override)[i]))
                return false;
        const double op = (*pose_override)[0];
        if (op != std::floor(op) || op < 0.0 || op >= double(kAnimLayerOpCount))
            return false;
    }
    if (action == EditorAction::SceneCurveSculpt) {
        if (!pose_override || !std::isfinite(value) || value != std::floor(value) || value < 0.0 ||
            value > 4294967295.0)
            return false;
        for (int i = 0; i < 7; ++i)
            if (!std::isfinite((*pose_override)[i]))
                return false;
        const double packed = (*pose_override)[0];
        if (packed != std::floor(packed) || packed < 0.0 || packed > 4294967295.0)
            return false;
        const std::uint32_t target = static_cast<std::uint32_t>(packed) & 0xFu;
        if (target >= kCurveSculptTargetCount)
            return false;
    }
    if (action == EditorAction::SetOpticalStillConfig) {
        if (!pose_override || !std::isfinite(value) || value != std::floor(value) || value < 0.0 ||
            value > 5.0)
            return false;
        for (int i = 0; i < 7; ++i)
            if (!std::isfinite((*pose_override)[i]))
                return false;
    }
    if (action == EditorAction::SetPovSmoothing || action == EditorAction::SetPhysicalShake ||
        action == EditorAction::SetProjectileFollowV2 || action == EditorAction::MapEditAction ||
        action == EditorAction::ExportVnmClipMod ||
        action == EditorAction::UnifiedTimelineHistory) {
        if (!pose_override || !std::isfinite(value) || value != std::floor(value) || value < 0.0)
            return false;
        for (int i = 0; i < 7; ++i)
            if (!std::isfinite((*pose_override)[i]))
                return false;
        if (action == EditorAction::SetPovSmoothing && value > 3.0)
            return false;
        if (action == EditorAction::SetPhysicalShake && value > 6.0)
            return false;
        if (action == EditorAction::SetProjectileFollowV2 && value > 3.0)
            return false;
        if (action == EditorAction::MapEditAction && value > 10.0)
            return false;
        if (action == EditorAction::ExportVnmClipMod && value > 4294967295.0)
            return false;
        if (action == EditorAction::UnifiedTimelineHistory && value > 1.0)
            return false;
    }
    if (action == EditorAction::ReservedVdbVolume)
        return false;
    if (action == EditorAction::SetActorLook || action == EditorAction::SetDxrSun) {
        if (!pose_override || !std::isfinite(value) || value != std::floor(value) || value < 0.0 ||
            value > 4294967295.0)
            return false;
        for (int i = 0; i < 7; ++i)
            if (!std::isfinite((*pose_override)[i]))
                return false;
        if (action == EditorAction::SetActorLook && value >= double(actor_look_wire::kOpCount))
            return false;
        if (action == EditorAction::SetDxrSun && value >= double(dxr_sun_wire::kOpCount))
            return false;
    }
    if (action == EditorAction::SetDebugView &&
        (!state.ready || !state.debug_view_available || state.busy || state.playing ||
         state.blender_exporting ||
         editor_recording_locks_cameras(editor_recording_status().state) ||
         state.owner != EditorOwner::Panel || pose_override || value != std::floor(value) ||
         value < 0 || value >= kEditorDebugViewCount))
        return false;
    if (std::uint32_t(action) >= std::uint32_t(EditorAction::SetLensRain) &&
        std::uint32_t(action) <= std::uint32_t(EditorAction::SetLensSoftness) &&
        !lens_rain::valid_panel_value(unsigned(action) - unsigned(EditorAction::SetLensRain),
                                      value))
        return false;
    if ((action == EditorAction::SetLensMotionReaction || action == EditorAction::SetWetGround) &&
        (pose_override || !lens_rain::valid_extra_value(value)))
        return false;
    if (action == EditorAction::SetPostFxToggle &&
        (!pose_override || !post_fx::valid_toggle(value, (*pose_override)[0])))
        return false;
    if (action == EditorAction::SetPostFxScalar &&
        (!pose_override || !post_fx::valid_scalar(value, (*pose_override)[0])))
        return false;
    if (action == EditorAction::SetPostFxWarpMode &&
        (pose_override || !post_fx::valid_warp_mode(value)))
        return false;
    if (action == EditorAction::SetPostFxLutPreset && (pose_override || !post_fx::valid_preset(value)))
        return false;
    if ((action == EditorAction::BrowsePostFxLut || action == EditorAction::ResetPostFx) &&
        (pose_override || value != 0))
        return false;
    if (action == EditorAction::SetFxHidden &&
        (!pose_override || !fx_filter::valid_hidden(value, (*pose_override)[0], (*pose_override)[1],
                                                    (*pose_override)[2])))
        return false;
    if (action == EditorAction::SetFxSolo &&
        (pose_override ? !fx_filter::valid_solo(value, (*pose_override)[0], (*pose_override)[1],
                                                (*pose_override)[2])
                       : value != 0))
        return false;
    if (action == EditorAction::SetFxHideAll && (pose_override || !fx_filter::valid_hide_all(value)))
        return false;
    if (action == EditorAction::ResetFxFilter && (pose_override || value != 0))
        return false;
    if ((action == EditorAction::SetLoopIn || action == EditorAction::SetLoopOut) &&
        (pose_override || !demo_workspace_wire::valid_loop_point(value)))
        return false;
    if (action == EditorAction::ToggleLoopRegion &&
        (pose_override || !demo_workspace_wire::valid_toggle(value)))
        return false;
    if ((action == EditorAction::ClearLoopRegion || action == EditorAction::DismissDemoResume) &&
        (pose_override || value != 0))
        return false;
    if (action == EditorAction::SetLoopRange &&
        (value != 0 || !pose_override ||
         !demo_workspace_wire::valid_range((*pose_override)[0], (*pose_override)[1])))
        return false;
    if (action == EditorAction::SetDemoMarker &&
        (!pose_override || !demo_workspace_wire::valid_marker(value, pose_override->data())))
        return false;
    if (action == EditorAction::RemoveDemoMarker &&
        (pose_override || !demo_workspace_wire::valid_tick(value)))
        return false;
    if (action == EditorAction::SetExportLoopRange &&
        (pose_override || (value != 0 && value != 1)))
        return false;
    if (action == EditorAction::SceneAnimFxFavorite &&
        (pose_override || value != std::floor(value) || value < 0 ||
         value >= double(sandbox_catalog::particles::kMaxRows)))
        return false;
    if (action == EditorAction::SceneAnimAudio &&
        (!pose_override || !state.ready ||
         !anim_audio_valid_request(value, pose_override->data())))
        return false;
    if (action == EditorAction::SceneOpenFaceCapture && (pose_override || value != 0))
        return false;
    if (action == EditorAction::SceneSandboxRename) {
        if (!pose_override || value != std::floor(value) || value < 0 ||
            value >= double(scene_sandbox::kMaxItems) || (*pose_override)[6] != 0.0)
            return false;
        char decoded[camera_cuts::kNameBytes]{};
        if (!camera_cuts::decode_name(pose_override->data(), decoded))
            return false;
    }
    if (action == EditorAction::SetAttachBone) {
        EditorBones bones{};
        if (!pose_override || !editor_bones_snapshot(bones) || value != std::floor(value) ||
            value < 0 || value >= bones.count || (*pose_override)[0] != bones.sequence)
            return false;
    } else if (action == EditorAction::SetAttachOffsets) {
        if (!pose_override)
            return false;
        for (int index = 0; index < 6; ++index)
            if (!std::isfinite((*pose_override)[index]) ||
                std::abs((*pose_override)[index]) > 10000)
                return false;
    } else if (action >= EditorAction::SetAttachTarget && action <= EditorAction::SetSourceBlend &&
               pose_override) {
        return false;
    }
    if (action == EditorAction::SeekReplayTick && (!state.ready || state.busy || state.playing || state.attach_preview || !valid_lite_seek_tick(value)))return false;
    if (action == EditorAction::SaveShot && (value != 0 || state.busy || state.playing))return false;
    if (action == EditorAction::SetFraming) {
        if (!pose_override || !state.ready || !state.paused || !state.manual_active ||
            state.playing || state.busy || value != std::floor(value) || value < -1 ||
            (value >= 0 && value >= state.camera_count) || (*pose_override)[6] <= 0)
            return false;
        for (double component : *pose_override)
            if (!std::isfinite(component))
                return false;
    } else if (pose_override && !editor_action_accepts_pose(action))
        return false;
    if (action == EditorAction::SetSpeed) {
        if (value < 1 || value > 10000)
            return false;
    }
    if (action == EditorAction::SetPlaybackSpeed && (value < .05 || value > 4 || state.busy))
        return false;
    if (action == EditorAction::SetPlaybackRate &&
        ((value != 30 && value != 60 && value != 120) || state.playing || state.busy))
        return false;
    if ((action == EditorAction::Capture || action == EditorAction::Replace ||
         action == EditorAction::ReplaceTime) && !state.ready)
        return false;
    // Replay timing: pressing Capture (K) at the exact tick of an existing
    // camera opens an in-game Kara confirmation prompt instead of throwing a
    // duplicate-tick error. Pressing Capture (K) again while open confirms.
    if (action == EditorAction::Capture && !state.stage && !state.busy && !state.playing &&
        !pose_override && state.camera_count > 0) {
        CaptureReplacePrompt existing_prompt{};
        if (editor_capture_replace_prompt(existing_prompt) && existing_prompt.active)
            return editor_confirm_capture_replace_prompt();
        EditorLiteReplayInfo lite{};
        if (editor_lite_replay_info(lite) && (lite.flags & kLiteFlagStartTick) &&
            !(lite.flags & kLiteFlagTimedShot) && lite.tick_rate > 0.0 && lite.revision != 0) {
            int hit_idx = -1;
            double hit_time = 0.0;
            const auto path = visualization_snapshot();
            if (path && path->project_revision() == lite.revision &&
                !path->graph_keys().empty()) {
                const auto& keys = path->graph_keys();
                for (std::size_t i = 0; i < keys.size(); ++i) {
                    const double cam_tick = double(lite.start_tick) + keys[i].time * lite.tick_rate;
                    if (std::abs(double(state.tick) - cam_tick) <= 0.5) {
                        hit_idx = int(i);
                        hit_time = keys[i].time;
                        break;
                    }
                }
            } else {
                for (unsigned i = 0; i < lite.count; ++i) {
                    if (lite.ticks[i] >= 0 &&
                        std::abs(double(state.tick) - double(lite.ticks[i])) <= 0.5) {
                        hit_idx = int(lite.first + i);
                        hit_time = double(lite.ticks[i] - lite.start_tick) / lite.tick_rate;
                        break;
                    }
                }
            }
            if (hit_idx >= 0) {
                CaptureReplacePrompt next{};
                next.active = true;
                next.camera_index = hit_idx;
                next.camera_time = hit_time;
                next.tick = state.tick;
                next.revision = lite.revision;
                next.horizontal_fov = state.horizontal_fov;
                for (unsigned i = 0; i < 7; ++i)
                    next.pose[i] = state.pose[i];
                std::lock_guard<std::mutex> lock(gCapturePromptMutex);
                gCapturePrompt = next;
                return true;
            }
        }
    }
    // Stage + Anim: a capture or replace-time lands at the Anim playhead, so commit the clock
    // (Space play or a replay moved it) as the editor's playhead first. The
    // ring keeps the order, so Python reads the synced playhead.
    if ((action == EditorAction::Capture || action == EditorAction::ReplaceTime) && state.stage)
        anim_sync_playhead(action);
    const auto lock_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(10);
    while (gEventLock.test_and_set(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() >= lock_deadline) {
            ++gDropped;
            return false;
        }
        std::this_thread::yield();
    }
    if (gLastEvent - gAcknowledged >= kEditorEventCount) {
        gEventLock.clear(std::memory_order_release);
        ++gDropped;
        return false;
    }
    if (action == EditorAction::FinishBonePicker &&
        !picker_finish(std::uint32_t((*pose_override)[0]), int(value))) {
        gEventLock.clear(std::memory_order_release);
        return false;
    }
    if (action == EditorAction::SetSpeed)
        gSpeed = value;
    auto sequence = ++gLastEvent;
    EditorEvent& event = gEvents[(sequence - 1) % kEditorEventCount];
    event = {};
    event.sequence = sequence;
    event.action = std::uint32_t(action);
    event.value = value;
    if (action == EditorAction::Capture || action == EditorAction::Replace ||
        action == EditorAction::ReplaceTime)
        event.value = state.horizontal_fov;
    const bool zero_pose = action == EditorAction::SceneSandboxFocusCamera ||
                           action == EditorAction::SceneOpenFaceCapture;
    for (unsigned i = 0; i < 7; ++i)
        event.pose[i] = pose_override ? (*pose_override)[i] : (zero_pose ? 0.0 : state.pose[i]);
    event.tick = state.tick;
    event.paused = state.paused;
    if (action == EditorAction::PrepareCinematic) {
        gCinematicRequest = (std::uint64_t(std::uint32_t((*pose_override)[0])) << 32) | std::uint32_t(value);
        gCinematicCanceled = 0;
    } else if (action == EditorAction::Stop) {
        gCinematicCanceled = gCinematicRequest.load();
    }
    gEventLock.clear(std::memory_order_release);
    return true;
}
std::size_t editor_event_ring_free() noexcept {
    const auto lock_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(10);
    while (gEventLock.test_and_set(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() >= lock_deadline)
            return 0;
        std::this_thread::yield();
    }
    const std::uint32_t used = gLastEvent - gAcknowledged;
    gEventLock.clear(std::memory_order_release);
    return used >= kEditorEventCount ? 0 : kEditorEventCount - used;
}
bool editor_panel_visible() noexcept {
    return configured() && focused() && gOwner.load() == EditorOwner::Panel;
}
EditorOwner editor_owner() noexcept {
    return gOwner.load();
}

void editor_set_owner(EditorOwner owner) noexcept {
    if (owner > EditorOwner::ReShade || owner == EditorOwner::Unfocused)
        return;
    if (owner != EditorOwner::ReShade && (reshade_overlay_open() || reshade_overlay_pending()))
        reshade_request_overlay(false);
    if (owner == EditorOwner::ReShade && !reshade_overlay_open() && !reshade_overlay_pending())
        return;
    if (owner != EditorOwner::Panel) {
        gAnimCameraLock.store(false, std::memory_order_release);
        if (gBoundlessLook.engaged() || gBoundlessLook.wanted())
            editor_force_release_boundless_rmb_look();
    }
    if (owner == EditorOwner::Disabled)
        gAnimCameraSolo.store(false, std::memory_order_release);
    if (owner != EditorOwner::Panel)
        gTextInput = false;
    if (gOwner.exchange(owner) == owner)
        return;
    gTextInput = false;
    gGameMenu = false;
    ++gCursorRefresh;
    editor_reset_motion();
    cursor_mode(owner);
}
void editor_overlay_available(bool available) noexcept {
    gOverlay = available;
    ++gCursorRefresh;
    if (!available) {
        reset_keys(true);
        cursor_mode(EditorOwner::Disabled);
    } else
        cursor_mode(gOwner.load());
}
void editor_text_input_active(bool active) noexcept {
    gTextInput = active;
}
void editor_attach_window(HWND window) noexcept {
    gWindow = window;
    gFocused = focused();
    ++gCursorRefresh;
    reset_keys(true);
}
void editor_reset_motion() noexcept {
    reset_keys();
}
bool editor_install_input_hooks() noexcept {
    HMODULE user = GetModuleHandleW(L"user32.dll");
    if (!user)
        return false;
    struct Target {
        const char* name;
        void* hook;
        void** original;
    };
    Target targets[] = {{"GetRawInputData", reinterpret_cast<void*>(raw_data_hook),
                         reinterpret_cast<void**>(&gRawData)},
                        {"GetRawInputBuffer", reinterpret_cast<void*>(raw_buffer_hook),
                         reinterpret_cast<void**>(&gRawBuffer)},
                        {"SetCursorPos", reinterpret_cast<void*>(set_cursor_pos_hook),
                         reinterpret_cast<void**>(&gSetCursorPos)},
                        {"ClipCursor", reinterpret_cast<void*>(clip_cursor_hook),
                         reinterpret_cast<void**>(&gClipCursor)}};
    void* addresses[4]{};
    int created = 0, enabled = 0;
    for (auto& t : targets) {
        auto address = reinterpret_cast<void*>(GetProcAddress(user, t.name));
        if (!address || MH_CreateHook(address, t.hook, t.original) != MH_OK)
            break;
        addresses[created++] = address;
    }
    if (created == 4)
        for (; enabled < created; ++enabled)
            if (MH_EnableHook(addresses[enabled]) != MH_OK)
                break;
    if (enabled != 4) {
        for (int i = 0; i < enabled; ++i)
            MH_DisableHook(addresses[i]);
        for (int i = 0; i < created; ++i)
            MH_RemoveHook(addresses[i]);
        return false;
    }
    gInput = true;
    ++gCursorRefresh;
    return true;
}
void editor_update_view(bool ready, bool paused, bool manual, const CameraPose& pose, double phase,
                        std::int32_t tick, double horizontal_fov, std::uint32_t width,
                        std::uint32_t height) noexcept {
    gViewSequence.fetch_add(1, std::memory_order_acq_rel);
    const auto flags = (ready ? 1u : 0u) | (paused ? 2u : 0u) | (manual ? 4u : 0u);
    const auto previous_flags = gViewFlags.exchange(flags);
    if ((previous_flags ^ flags) & 1u)
        ++gCursorRefresh;
    for (unsigned i = 0; i < 7; ++i)
        gPose[i] = pose[i];
    gPhase = phase;
    gTick = tick;
    ++gFrame;
    gHorizontalFov = horizontal_fov;
    gViewWidth = width;
    gViewHeight = height;
    gViewSequence.fetch_add(1, std::memory_order_release);
}
double framing_wheel_step(double live, double stored, int camera, double factor) noexcept {
    double base = stored;
    if (gFramingWheelState.camera == camera && std::abs(live - gFramingWheelState.value) <= 1e-6) {
        // A parked commit lands as the value this wheel just produced; keep
        // compounding on it instead of rebasing to the outgoing curve value.
        if (std::abs(stored - gFramingWheelState.stored) <= 1e-6 ||
            std::abs(stored - gFramingWheelState.value) <= 1e-4)
            base = gFramingWheelState.value;
    }
    const double next = std::clamp(base * factor, .5, 4.0);
    gFramingWheelState = {camera, next, stored};
    return next;
}

bool editor_dolly_zoom_enabled() noexcept {
    return gDollyZoomEnabled.load(std::memory_order_acquire);
}
double editor_dolly_zoom_distance() noexcept {
    return gDollyZoomDistance.load(std::memory_order_acquire);
}
void editor_set_dolly_zoom(bool enabled, double distance) noexcept {
    gDollyZoomEnabled.store(enabled, std::memory_order_release);
    if (std::isfinite(distance))
        gDollyZoomDistance.store(std::clamp(distance, 20.0, 20000.0), std::memory_order_release);
}
void editor_request_dolly_zoom_factor(double factor) noexcept {
    if (!std::isfinite(factor) || factor <= 0.0)
        return;
    double cur = gDollyZoomPendingFactor.load(std::memory_order_relaxed);
    while (!gDollyZoomPendingFactor.compare_exchange_weak(
        cur, std::clamp(cur * factor, 0.1, 10.0), std::memory_order_release,
        std::memory_order_relaxed)) {}
}
void editor_request_dolly_zoom_target(double target_zoom) noexcept {
    if (!std::isfinite(target_zoom) || target_zoom <= 0.0)
        return;
    gDollyZoomTargetZoom.store(std::clamp(target_zoom, 0.5, 4.0), std::memory_order_release);
}
void apply_framing_wheel(CameraPose& pose, const EditorConfig& config, long wheel) noexcept {
    const double dz_factor = gDollyZoomPendingFactor.exchange(1.0, std::memory_order_acq_rel);
    const double dz_target = gDollyZoomTargetZoom.exchange(0.0, std::memory_order_acq_rel);
    const bool dz_on = gDollyZoomEnabled.load(std::memory_order_acquire);
    if (dz_on && (wheel != 0 || dz_factor != 1.0 || dz_target > 0.0) &&
        !(config.playback_flags & kEditorPlaybackStateMask) && (gViewFlags.load() & 6) == 6 &&
        !editor_recording_locks_cameras(editor_recording_status().state)) {
        double factor = dz_factor * std::pow(.9, double(wheel) / WHEEL_DELTA);
        if (dz_target > 0.0 && std::isfinite(pose[6]) && pose[6] > 0.0)
            factor *= dz_target / std::clamp(pose[6], 0.5, 4.0);
        double dist = gDollyZoomDistance.load(std::memory_order_acquire);
        editor_apply_dolly_zoom_step(pose, factor, dist);
        gDollyZoomDistance.store(dist, std::memory_order_release);
        return;
    }
    const double pending = gLiteFramingFactor.exchange(1.0);
    if ((!wheel && pending == 1.0) || (config.playback_flags & kEditorPlaybackStateMask) ||
        (gViewFlags.load() & 6) != 6 ||
        editor_recording_locks_cameras(editor_recording_status().state))
        return;
    const int selected = config.camera_count ? int(config.selected_camera) : -1;
    double stored = pose[6];
    if (auto path = visualization_snapshot()) {
        if (selected >= 0 && selected < int(path->cameras().size()) &&
            std::isfinite(path->cameras()[selected].pose[6]))
            stored = path->cameras()[selected].pose[6];
    }
    const double base = pose[6];
    const double factor = pending * std::pow(.9, double(wheel) / WHEEL_DELTA);
    const double next = pending != 1.0 ? std::clamp(base * factor, .5, 4.0) : framing_wheel_step(base, stored, selected, factor);
    CameraPose edit = pose;
    edit[6] = factor;
    if (next != base && factor != 1.0 &&
        editor_enqueue(EditorAction::SetFraming,
                       config.camera_count ? double(config.selected_camera) : -1.0, &edit))
        pose[6] = next;
}
bool flight_movement_active(unsigned view_flags, EditorOwner owner, bool input_owned) noexcept {
    return input_owned && owner == EditorOwner::Flight && (view_flags & 5) == 5;
}
void apply_panel_framing(CameraPose& pose, double dt, bool input_owned) noexcept {
    if (gOwner.load() == EditorOwner::Panel && input_owned &&
        (gViewFlags.load() & 7) == 7 && std::isfinite(dt) && dt >= 0 && dt <= .1) {
        if (auto config = std::atomic_load(&gConfig))
            apply_framing_wheel(pose, *config, 0);
    }
}
void editor_integrate_flight(CameraPose& pose, double dt) noexcept {
    apply_panel_framing(pose, dt, owns_input());
    if (!flight_movement_active(gViewFlags.load(), gOwner.load(), owns_input()) ||
        !std::isfinite(dt) || dt < 0 || dt > .1) {
        gMouseX = 0;
        gMouseY = 0;
        gFramingWheel = 0;
        gLiteFramingFactor = 1.0;
        clear_dolly_zoom_requests();
        return;
    }
    auto c = std::atomic_load(&gConfig);
    if (!c)
        return;
    bool command_held = false;
    for (unsigned i = 0; i < 12; ++i)
        command_held |= binding_down(c->bindings[i]);
    FlightInput in{};
    if (!command_held) {
        auto on = [&](unsigned n) { return binding_down(c->bindings[n], true) ? 1.0 : 0.0; };
        in.forward = on(12) - on(13);
        in.right = on(15) - on(14);
        in.up = on(16) - on(17);
        in.yaw = on(20) - on(21);
        in.pitch = on(23) - on(22);
        in.roll = on(25) - on(24);
    }
    in.mouse_x = std::clamp<long>(gMouseX.exchange(0), -2000, 2000);
    in.mouse_y = std::clamp<long>(gMouseY.exchange(0), -2000, 2000);
    if (in.mouse_x || in.mouse_y)
        ++gConsumedMotionFrames;
    double speed = gSpeed.load();
    if (binding_down(c->bindings[18], true))
        speed *= 4;
    if (binding_down(c->bindings[19], true))
        speed *= .2;
    integrate_flight(pose, in, dt, speed, c->sensitivity, (c->flags & 1) != 0);
    const auto wheel = gFramingWheel.exchange(0);
    apply_framing_wheel(pose, *c, wheel);
}
int focus_message_state(UINT message, WPARAM wparam) noexcept {
    switch (message) {
    case WM_KILLFOCUS:
        return 0;
    case WM_SETFOCUS:
        return 1;
    case WM_ACTIVATEAPP:
        return wparam ? 1 : 0;
    case WM_ACTIVATE:
        return LOWORD(wparam) == WA_INACTIVE || HIWORD(wparam) != 0 ? 0 : 1;
    default:
        return -1;
    }
}
bool editor_window_message(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                           LRESULT& result) noexcept {
    result = 0;
    if (window != gWindow.load())
        return false;
    if ((message == WM_CAPTURECHANGED && lparam != 0 &&
         reinterpret_cast<HWND>(lparam) != window) ||
        message == WM_ENTERSIZEMOVE || message == WM_ENTERMENULOOP) {
        key_event(VK_RBUTTON, false);
        editor_force_release_boundless_rmb_look();
        return false;
    }
    const int focus = focus_message_state(message, wparam);
    if (focus == 0) {
        release_boundless_look();
        gFocused = false;
        ++gCursorRefresh;
        reset_keys(true);
        cursor_mode(EditorOwner::Unfocused);
        return false;
    }
    if (focus == 1) {
        if (!gFocused.exchange(true)) {
            ++gCursorRefresh;
            reset_keys(true);
            cursor_mode(gOwner.load());
        }
        refresh_no_legacy_mouse();
        gRawRegistrationRecheckUntil = GetTickCount64() + kRawRegistrationRecheckMs;
        return false;
    }
    if (!configured() || !focused())
        return false;
    if (message == WM_MOUSEMOVE)
        ++gLegacyMouseMoves;
    bool before = owns_input();
    if (message == WM_MOUSEWHEEL) {
        if (gNoLegacyMouse.load())
            gNoLegacyMouse = false;
        framing_wheel(static_cast<SHORT>(HIWORD(wparam)));
    }
    if (message == WM_INPUT && before) {
        RAWINPUT raw{};
        UINT bytes = sizeof(raw);
        UINT got = gRawData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &raw, &bytes,
                            sizeof(RAWINPUTHEADER));
        if (got != UINT(-1) && got >= sizeof(RAWINPUTHEADER) && raw.header.dwSize <= got)
            process_raw(&raw, false);
        result = DefWindowProcW(window, message, wparam, lparam);
        return true;
    }
    if ((message == WM_SYSKEYDOWN || message == WM_SYSKEYUP) &&
        (wparam == VK_F4 || wparam == VK_TAB))
        return false;
    if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN || message == WM_KEYUP ||
        message == WM_SYSKEYUP) {
        bool reserved = reserved_input(unsigned(wparam));
        bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        key_event(unsigned(wparam), down);
        if (escape_for_game(unsigned(wparam)))
            return false;
        if (reserved)
            return true;
        if (before)
            return true;
    }
    unsigned mousekey = 0;
    bool down = false;
    switch (message) {
    case WM_LBUTTONDOWN:
        mousekey = VK_LBUTTON;
        down = true;
        break;
    case WM_LBUTTONUP:
        mousekey = VK_LBUTTON;
        break;
    case WM_RBUTTONDOWN:
        mousekey = VK_RBUTTON;
        down = true;
        if (!gBoundlessLook.engaged())
            note_boundless_press(window, lparam, true);
        break;
    case WM_RBUTTONUP:
        mousekey = VK_RBUTTON;
        if (!gBoundlessLook.engaged())
            gBoundlessLook.note_button_up();
        break;
    case WM_MBUTTONDOWN:
        mousekey = VK_MBUTTON;
        down = true;
        break;
    case WM_MBUTTONUP:
        mousekey = VK_MBUTTON;
        break;
    case WM_XBUTTONDOWN:
        mousekey = HIWORD(wparam) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2;
        down = true;
        break;
    case WM_XBUTTONUP:
        mousekey = HIWORD(wparam) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2;
        break;
    }
    if (mousekey) {
        bool reserved = reserved_input(mousekey);
        key_event(mousekey, down);
        if (reserved) {
            result = (message == WM_XBUTTONDOWN || message == WM_XBUTTONUP) ? TRUE : 0;
            return true;
        }
    }
    if (before && (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST)) {
        result = (message == WM_XBUTTONDOWN || message == WM_XBUTTONUP) ? TRUE : 0;
        return true;
    }
    if (before && (message == WM_CHAR || message == WM_SYSCHAR || message == WM_UNICHAR))
        return true;
    // Hide the OS pointer on its owning window thread while Dolly's panel or
    // ReShade's overlay draws its own software pointer; Present must not
    // change OS cursor/capture ownership.
    if ((before || (reshade_owns_cursor() && LOWORD(lparam) == HTCLIENT)) &&
        message == WM_SETCURSOR) {
        SetCursor(nullptr);
        result = TRUE;
        return true;
    }
    return false;
}
void editor_worker_tick(unsigned char* memory, bool connected) noexcept {
    static std::uint32_t accepted = ~0u, owner_sequence = ~0u;
    const bool was_connected = gConnected.exchange(connected);
    if (was_connected != connected)
        ++gCursorRefresh;
    if (connected && !was_connected)
        accepted = owner_sequence = ~0u;
    static double configured_speed = -1;
    if (memory && connected) {
        weather_runtime::poll_editor_block(memory);
        lens_rain_runtime::poll_editor_block(memory);
        post_fx_runtime::poll_editor_block(memory);
        accept_seqlocked(memory + kEditorDofOffset, gDofConfig, [](const EditorDofConfig& dof) {
            bool valid = std::memcmp(dof.magic, "DLYDOF01", 8) == 0 && dof.abi == 1 &&
                         dof.enabled <= 1 && dof.reserved == 0;
            for (double value : dof.values)
                valid = valid && std::isfinite(value) && std::abs(value) <= 3.4028234663852886e38;
            for (unsigned i = 0; i < 2; ++i)
                valid = valid && (dof.values[i] == 0 || dof.values[i] == 1);
            return valid;
        });
        accept_seqlocked(memory + kEditorCitadelDofOffset, gCitadelDofConfig,
                         [](const EditorCitadelDofConfig& citadel) {
                             return std::memcmp(citadel.magic, "DLYCDOF1", 8) == 0 &&
                                    citadel.abi == 1 && citadel.available <= 1 &&
                                    citadel.enabled <= 1 && std::isfinite(citadel.sensor_size) &&
                                    citadel.sensor_size >= .5 && citadel.sensor_size <= 3 &&
                                    std::isfinite(citadel.focus_distance) &&
                                    citadel.focus_distance >= 0 &&
                                    citadel.focus_distance <= 10000;
                         });
        accept_seqlocked(memory + kEditorCameraListOffset, gCameraList,
                         [](const EditorCameraList& list) { return valid_editor_camera_list(list); });
        accept_seqlocked(memory + kEditorLiteReplayOffset, gLiteReplay,
                         [](const EditorLiteReplayInfo& info) { return valid_lite_replay_info(info); });
        accept_seqlocked(memory + kReplayEventsOffset, gReplayEvents,
                         [](const EditorReplayEvents& events) { return valid_replay_events(events); });
        if (auto ev = std::atomic_load(&gReplayEvents)) {
            if (ev->status == 2 && ev->total_ticks != gReplayEventsTotalTicks) {
                gReplayEventsTotalTicks = ev->total_ticks;
                editor_clear_player_heroes();
            }
        }
        accept_seqlocked(memory + kEditorCinematicOffset, gCinematicStatus,
                         [](const EditorCinematicStatus& status) {
                             return std::memcmp(status.magic, "DLYCIN01", 8) == 0 &&
                                    status.abi == 1 && status.token && status.state >= 1 &&
                                    status.state <= 3;
                         });
        accept_seqlocked(memory + kEditorDebugViewOffset, gDebugViewConfig,
                         [](const EditorDebugViewConfig& cfg) {
                             const std::uint32_t pin = (cfg.flags >> 8) & 0xFFFu;
                             return std::memcmp(cfg.magic, "DLYDBGV1", 8) == 0 &&
                                    cfg.abi == kEditorDebugViewAbi &&
                                    cfg.view < kEditorDebugViewCount &&
                                    (cfg.flags & ~0x000FFF01u) == 0 && pin <= 400u;
                         });
        accept_seqlocked(memory + kEditorSceneKeysOffset, gSceneKeysConfig,
                         [](const EditorSceneKeysConfig& keys) {
                             if (std::memcmp(keys.magic, "DLYSCNK1", 8) != 0 ||
                                 keys.abi != kEditorSceneKeysAbi)
                                 return false;
                             for (const auto& key : keys.keys)
                                 if (key[0] > 0xff || key[1] > 7)
                                     return false;
                             return true;
                         });
        accept_seqlocked(memory + kEditorFollowOffset, gFollowConfig,
                         [](const EditorFollowConfig& follow) {
                             return std::memcmp(follow.magic, "DLYFOLL1", 8) == 0 &&
                                    follow.abi == 1 && !(follow.flags & ~15u) &&
                                    !(follow.reserved & ~0x0FFFu) &&
                                    std::isfinite(follow.distance) &&
                                    follow.distance >= 0 && follow.distance <= 400 &&
                                    std::isfinite(follow.shoulder) &&
                                    std::abs(follow.shoulder) <= 150 &&
                                    std::isfinite(follow.height) && std::abs(follow.height) <= 150;
                         });
        if (const auto follow_now = std::atomic_load(&gFollowConfig);
            !follow_now || !(follow_now->flags & 2))
            gFollowFovOverride.store(0.0, std::memory_order_release);
        accept_seqlocked(memory + kEditorFramingGridOffset, gFramingGridConfig,
                         [](const EditorFramingGridConfig& grid) {
                             const auto binding = packed_binding(grid.reserved);
                             return std::memcmp(grid.magic, "DLYGRID1", 8) == 0 &&
                                    grid.abi == 1 && cinema::valid_framing_flags(grid.flags) &&
                                    binding.vk <= 0xff && binding.modifiers <= 7;
                         });
        accept_seqlocked(memory + kEditorCinemaOffset, gCinemaConfig,
                         [](const EditorCinemaConfig& config) {
                             cinema::Settings settings;
                             return cinema::decode(config, settings);
                         });
        accept_seqlocked(memory + cinema::kEditorShakeKeysOffset, gShakeKeysConfig,
                         [](const cinema::ShakeKeysWire& keys) {
                             cinema::Settings dummy;
                             return cinema::decode_shake_keys(keys, dummy);
                         });
        accept_seqlocked(memory + kEditorLevelViewOffset, gLevelViewConfig,
                         [](const EditorLevelViewConfig& level) {
                             const auto binding = packed_binding(level.reserved);
                             return std::memcmp(level.magic, "DLYLEVL1", 8) == 0 &&
                                    level.abi == 1 && !(level.flags & ~1u) &&
                                    binding.vk <= 0xff && binding.modifiers <= 7 &&
                                    (!std::isfinite(level.standard_aspect) ||
                                     (level.standard_aspect >= .5 &&
                                      level.standard_aspect <= 4.0));
                         });
        accept_seqlocked(memory + kEditorExtraKeysOffset, gExtraKeysConfig,
                         [](const EditorExtraKeysConfig& extra) {
                             const auto rec = packed_binding(extra.record_video);
                             const auto clr = packed_binding(extra.clear_camera_path);
                             return std::memcmp(extra.magic, "DLYXKEY1", 8) == 0 &&
                                    extra.abi == kEditorExtraKeysAbi &&
                                    rec.vk <= 0xff && rec.modifiers <= 7 &&
                                    clr.vk <= 0xff && clr.modifiers <= 7 &&
                                    extra.reserved[0] == 0 && extra.reserved[1] == 0;
                         });
        EditorObjectConfig objects{};
        if (accept_seqlocked(memory + kEditorObjectOffset, gObjectConfig,
                             [](const EditorObjectConfig& value) {
                                 return valid_editor_object_config(value);
                             },
                             objects)) {
            EditorObjectStatus status{};
            std::memcpy(status.magic, "DLYOBS01", 8);
            status.sequence = objects.sequence;
            status.abi = 1;
            status.flags = 1u;
            if (objects.flags & 1u)
                status.flags |= 2u;
            if (objects.flags & 2u)
                status.flags |= 4u;
            status.active_count = objects.count;
            status.selected = std::uint32_t(objects.selected);
            status.error = 0;
            publish_seqlocked(memory + kEditorObjectStatusOffset, status);
        }
        // Scene sandbox v2: header + up to 64 rows in its own 32 KiB page. The
        // seqlock lives in the header, so this block has its own reader instead
        // of accept_seqlocked (which requires a top-level `sequence` member).
        // The decoded snapshot carries normalized model source paths; the
        // runtime reconciles engine objects from it on the game/render thread.
        {
            auto* source = memory + kEditorSceneSandboxOffset;
            auto* sequence = reinterpret_cast<volatile LONG*>(source + 8);
            const LONG first = InterlockedCompareExchange(sequence, 0, 0);
            auto previous = std::atomic_load(&gSceneSandboxWire);
            if (!(first & 1) && first &&
                (!previous || previous->header.sequence != std::uint32_t(first))) {
                SceneSandboxWireBlock block{};
                std::memcpy(&block, source, sizeof(block));
                MemoryBarrier();
                if (first == InterlockedCompareExchange(sequence, 0, 0)) {
                    SceneSandboxConfig decoded{};
                    if (scene_sandbox::decode(block, decoded)) {
                        // DLYLGT01 (barn light extension) is published just
                        // before this block, so it is settled by now. A zero
                        // sequence means the block was never published (keep
                        // legacy light values); an odd or torn read skips
                        // committing this poll so the next tick reads cleanly
                        // without a 1-frame flash to defaults.
                        auto* ext_source = source + scene_sandbox::kLightExtPageOffset;
                        auto* ext_sequence = reinterpret_cast<volatile LONG*>(ext_source + 8);
                        bool ext_settled = false;
                        for (int attempt = 0; attempt < 4; ++attempt) {
                            const LONG ext_first = InterlockedCompareExchange(ext_sequence, 0, 0);
                            if (!ext_first) {
                                ext_settled = true;
                                break;
                            }
                            if (ext_first & 1)
                                continue;
                            scene_sandbox::LightExtBlock ext{};
                            std::memcpy(&ext, ext_source, sizeof(ext));
                            MemoryBarrier();
                            if (ext_first == InterlockedCompareExchange(ext_sequence, 0, 0)) {
                                scene_sandbox::apply_light_ext(ext, decoded);
                                ext_settled = true;
                                break;
                            }
                        }
                        if (ext_settled) {
                            auto* lm_source = memory + light_mount_wire::kOffset;
                            auto* lm_sequence = reinterpret_cast<volatile LONG*>(lm_source + 8);
                            for (int attempt = 0; attempt < 4; ++attempt) {
                                const LONG lm_first = InterlockedCompareExchange(lm_sequence, 0, 0);
                                if (!lm_first)
                                    break;
                                if (lm_first & 1)
                                    continue;
                                light_mount_wire::Block lm_block{};
                                std::memcpy(&lm_block, lm_source, sizeof(lm_block));
                                MemoryBarrier();
                                if (lm_first == InterlockedCompareExchange(lm_sequence, 0, 0)) {
                                    light_mount::apply_wire_block(lm_block, decoded);
                                    gLightMountSequence = std::uint32_t(lm_first);
                                    break;
                                }
                            }
                            try {
                                std::atomic_store(
                                    &gSceneSandboxWire,
                                    std::make_shared<const SceneSandboxWireBlock>(block));
                                std::atomic_store(
                                    &gSceneSandboxConfig,
                                    std::make_shared<const SceneSandboxConfig>(decoded));
                            } catch (...) {
                            }
                            scene_sandbox_runtime::submit_desired(decoded);
                            custom_mesh_dx11::submit_scene(decoded);
                            gSceneSandboxCleared = false;
                        }
                    }
                }
            }
            // DLYLGT02: independent poll if mount/isolation/haze changed without DLYSCN01 bump.
            {
                auto* lm_source = memory + light_mount_wire::kOffset;
                auto* lm_sequence = reinterpret_cast<volatile LONG*>(lm_source + 8);
                const LONG lm_first = InterlockedCompareExchange(lm_sequence, 0, 0);
                if (!(lm_first & 1) && lm_first &&
                    std::uint32_t(lm_first) != gLightMountSequence) {
                    light_mount_wire::Block lm_block{};
                    std::memcpy(&lm_block, lm_source, sizeof(lm_block));
                    MemoryBarrier();
                    if (lm_first == InterlockedCompareExchange(lm_sequence, 0, 0)) {
                        gLightMountSequence = std::uint32_t(lm_first);
                        if (auto cur_cfg = std::atomic_load(&gSceneSandboxConfig)) {
                            SceneSandboxConfig updated = *cur_cfg;
                            if (light_mount::apply_wire_block(lm_block, updated)) {
                                try {
                                    std::atomic_store(
                                        &gSceneSandboxConfig,
                                        std::make_shared<const SceneSandboxConfig>(updated));
                                } catch (...) {
                                }
                                scene_sandbox_runtime::submit_desired(updated);
                                custom_mesh_dx11::submit_scene(updated);
                                gSceneSandboxCleared = false;
                            }
                        }
                    }
                }
            }
            // DLYKFD01: Clean Kill-Feed filter & Replay Follow-only Projectile config.
            {
                auto* kf_source = memory + killfeed_wire::kOffset;
                auto* kf_sequence = reinterpret_cast<volatile LONG*>(kf_source + 8);
                const LONG kf_first = InterlockedCompareExchange(kf_sequence, 0, 0);
                if (!(kf_first & 1) && kf_first && std::uint32_t(kf_first) != gKillFeedSequence) {
                    killfeed_wire::Wire kf_wire{};
                    std::memcpy(&kf_wire, kf_source, sizeof(kf_wire));
                    MemoryBarrier();
                    if (kf_first == InterlockedCompareExchange(kf_sequence, 0, 0)) {
                        gKillFeedSequence = std::uint32_t(kf_first);
                        if (auto dec = killfeed_wire::decode(kf_wire)) {
                            try {
                                std::atomic_store(
                                    &gKillFeedConfig,
                                    std::make_shared<const killfeed_wire::Config>(*dec));
                            } catch (...) {
                            }
                        } else {
                            std::atomic_store(&gKillFeedConfig,
                                              std::shared_ptr<const killfeed_wire::Config>{});
                        }
                    }
                }
            }
            // DLYQUE01: Kara In-Game Export Queue Drawer read-only snapshot.
            {
                auto* rq_source = memory + render_queue_wire::kOffset;
                auto* rq_sequence = reinterpret_cast<volatile LONG*>(rq_source + 8);
                const LONG rq_first = InterlockedCompareExchange(rq_sequence, 0, 0);
                if (!(rq_first & 1) && rq_first &&
                    std::uint32_t(rq_first) != gRenderQueueSequence) {
                    render_queue_wire::Wire rq_wire{};
                    std::memcpy(&rq_wire, rq_source, sizeof(rq_wire));
                    MemoryBarrier();
                    if (rq_first == InterlockedCompareExchange(rq_sequence, 0, 0)) {
                        gRenderQueueSequence = std::uint32_t(rq_first);
                        if (auto dec = render_queue_wire::decode(rq_wire)) {
                            try {
                                std::atomic_store(
                                    &gRenderQueueSnapshot,
                                    std::make_shared<const render_queue_wire::Snapshot>(*dec));
                            } catch (...) {
                            }
                        } else {
                            std::atomic_store(
                                &gRenderQueueSnapshot,
                                std::shared_ptr<const render_queue_wire::Snapshot>{});
                        }
                    }
                }
            }
            // DLYMSH01: Custom .glb/.obj meshes & 3D Text wire block (Drop 6 Track A).
            {
                auto* cm_source = memory + custom_mesh_wire::kOffset;
                auto* cm_sequence = reinterpret_cast<volatile LONG*>(cm_source + 8);
                const LONG cm_first = InterlockedCompareExchange(cm_sequence, 0, 0);
                if (!(cm_first & 1) && cm_first &&
                    std::uint32_t(cm_first) != gCustomMeshSequence) {
                    try {
                        auto cm_wire = std::make_unique<custom_mesh_wire::WireBlock>();
                        std::memcpy(cm_wire.get(), cm_source, sizeof(custom_mesh_wire::WireBlock));
                        MemoryBarrier();
                        if (cm_first == InterlockedCompareExchange(cm_sequence, 0, 0)) {
                            gCustomMeshSequence = std::uint32_t(cm_first);
                            custom_mesh_wire::Config dec{};
                            if (custom_mesh_wire::decode(*cm_wire, dec)) {
                                std::atomic_store(
                                    &gCustomMeshConfig,
                                    std::make_shared<const custom_mesh_wire::Config>(dec));
                                custom_mesh_dx11::update_config(dec);
                                gSceneSandboxCleared = false;
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYFLM01: Multi-Shot Film Strip snapshot (Drop 5 C4-5/C4-6).
            {
                auto* flm_source = memory + film_wire::kOffset;
                auto* flm_sequence = reinterpret_cast<volatile LONG*>(flm_source + 8);
                const LONG flm_first = InterlockedCompareExchange(flm_sequence, 0, 0);
                if (!(flm_first & 1) && flm_first &&
                    std::uint32_t(flm_first) != gFilmStripSequence) {
                    film_wire::WireBlock flm_wire{};
                    std::memcpy(&flm_wire, flm_source, sizeof(flm_wire));
                    MemoryBarrier();
                    if (flm_first == InterlockedCompareExchange(flm_sequence, 0, 0)) {
                        gFilmStripSequence = std::uint32_t(flm_first);
                        film_wire::Snapshot dec{};
                        if (film_wire::decode(flm_wire, dec)) {
                            try {
                                std::atomic_store(
                                    &gFilmStripSnapshot,
                                    std::make_shared<const film_wire::Snapshot>(dec));
                            } catch (...) {
                            }
                        } else {
                            std::atomic_store(
                                &gFilmStripSnapshot,
                                std::shared_ptr<const film_wire::Snapshot>{});
                        }
                    }
                }
            }
            // DLYPSHK1: Unified Physical Camera Shake & Timeline Knocks (Wave D1-2).
            {
                auto* pshk_source = memory + phys_shake_wire::kOffset;
                auto* pshk_sequence = reinterpret_cast<volatile LONG*>(pshk_source + 8);
                const LONG pshk_first = InterlockedCompareExchange(pshk_sequence, 0, 0);
                if (!(pshk_first & 1) && pshk_first &&
                    std::uint32_t(pshk_first) != gPhysShakeSequence) {
                    phys_shake_wire::Wire pshk_wire{};
                    std::memcpy(&pshk_wire, pshk_source, sizeof(pshk_wire));
                    MemoryBarrier();
                    if (pshk_first == InterlockedCompareExchange(pshk_sequence, 0, 0)) {
                        gPhysShakeSequence = std::uint32_t(pshk_first);
                        phys_shake_wire::Config dec{};
                        if (phys_shake_wire::decode(pshk_wire, dec)) {
                            try {
                                std::atomic_store(
                                    &gPhysShakeConfig,
                                    std::make_shared<const phys_shake_wire::Config>(dec));
                            } catch (...) {
                            }
                        } else {
                            std::atomic_store(&gPhysShakeConfig,
                                              std::shared_ptr<const phys_shake_wire::Config>{});
                        }
                    }
                }
            }
            // DLYPOVS1: Zero-Phase Lookahead POV Smoothing config (Wave D1-1).
            {
                auto* pov_source = memory + pov_smooth_wire::kOffset;
                auto* pov_sequence = reinterpret_cast<volatile LONG*>(pov_source + 8);
                const LONG pov_first = InterlockedCompareExchange(pov_sequence, 0, 0);
                if (!(pov_first & 1) && pov_first &&
                    std::uint32_t(pov_first) != gPovSmoothSequence) {
                    pov_smooth_wire::Wire pov_wire{};
                    std::memcpy(&pov_wire, pov_source, sizeof(pov_wire));
                    MemoryBarrier();
                    if (pov_first == InterlockedCompareExchange(pov_sequence, 0, 0)) {
                        gPovSmoothSequence = std::uint32_t(pov_first);
                        pov_smooth_wire::Config dec{};
                        if (pov_smooth_wire::decode(pov_wire, dec)) {
                            try {
                                std::atomic_store(
                                    &gPovSmoothConfig,
                                    std::make_shared<const pov_smooth_wire::Config>(dec));
                            } catch (...) {
                            }
                        } else {
                            std::atomic_store(&gPovSmoothConfig,
                                              std::shared_ptr<const pov_smooth_wire::Config>{});
                        }
                    }
                }
            }
            // DLYPRJ02: Projectile-Follow v2 & Attach ADS Sub-Framing (Wave D1-4).
            {
                auto* prj_source = memory + proj_follow_wire::kOffset;
                auto* prj_sequence = reinterpret_cast<volatile LONG*>(prj_source + 8);
                const LONG prj_first = InterlockedCompareExchange(prj_sequence, 0, 0);
                if (!(prj_first & 1) && prj_first &&
                    std::uint32_t(prj_first) != gProjFollowV2Sequence) {
                    proj_follow_wire::Wire prj_wire{};
                    std::memcpy(&prj_wire, prj_source, sizeof(prj_wire));
                    MemoryBarrier();
                    if (prj_first == InterlockedCompareExchange(prj_sequence, 0, 0)) {
                        gProjFollowV2Sequence = std::uint32_t(prj_first);
                        proj_follow_wire::Config dec{};
                        if (proj_follow_wire::decode(prj_wire, dec)) {
                            try {
                                std::atomic_store(
                                    &gProjFollowV2Config,
                                    std::make_shared<const proj_follow_wire::Config>(dec));
                            } catch (...) {
                            }
                        } else {
                            std::atomic_store(&gProjFollowV2Config,
                                              std::shared_ptr<const proj_follow_wire::Config>{});
                        }
                    }
                }
            }
            // DLYMAP01: Interactive Map Pieces & Map Lamp Overrides (Wave D1-4 + Map Edit).
            {
                auto* map_source = memory + map_edit_wire::kOffset;
                auto* map_sequence = reinterpret_cast<volatile LONG*>(map_source + 8);
                const LONG map_first = InterlockedCompareExchange(map_sequence, 0, 0);
                if (!(map_first & 1) && map_first &&
                    std::uint32_t(map_first) != gMapEditSequence) {
                    try {
                        auto map_wire = std::make_unique<map_edit_wire::Wire>();
                        std::memcpy(map_wire.get(), map_source, sizeof(map_edit_wire::Wire));
                        MemoryBarrier();
                        if (map_first == InterlockedCompareExchange(map_sequence, 0, 0)) {
                            gMapEditSequence = std::uint32_t(map_first);
                            auto dec = std::make_shared<map_edit_wire::Config>();
                            if (map_edit_wire::decode(*map_wire, *dec)) {
                                std::atomic_store(
                                    &gMapEditConfig,
                                    std::shared_ptr<const map_edit_wire::Config>(std::move(dec)));
                            } else {
                                std::atomic_store(&gMapEditConfig,
                                                  std::shared_ptr<const map_edit_wire::Config>{});
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYMAT01: C8-2 Per-Instance Native Actor Look overrides (DLYMSH01 page tail).
            {
                auto* al_source = memory + actor_look_wire::kOffset;
                auto* al_sequence = reinterpret_cast<volatile LONG*>(al_source + 8);
                const LONG al_first = InterlockedCompareExchange(al_sequence, 0, 0);
                if (!(al_first & 1) && al_first &&
                    std::uint32_t(al_first) != gActorLookSequence) {
                    try {
                        auto al_wire = std::make_unique<actor_look_wire::WireBlock>();
                        std::memcpy(al_wire.get(), al_source, sizeof(actor_look_wire::WireBlock));
                        MemoryBarrier();
                        if (al_first == InterlockedCompareExchange(al_sequence, 0, 0)) {
                            gActorLookSequence = std::uint32_t(al_first);
                            auto dec = std::make_shared<actor_look_wire::Config>();
                            if (actor_look_wire::decode(*al_wire, *dec)) {
                                actor_look_dx11::update_config(*dec);
                                std::atomic_store(
                                    &gActorLookConfig,
                                    std::shared_ptr<const actor_look_wire::Config>(std::move(dec)));
                            } else {
                                actor_look_dx11::clear();
                                std::atomic_store(
                                    &gActorLookConfig,
                                    std::shared_ptr<const actor_look_wire::Config>{});
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYDXR01: C8-3 DXR 1.1 Differential Sun Visibility & Sun Shadows (DLYCON01 tail).
            {
                auto* sun_source = memory + dxr_sun_wire::kOffset;
                auto* sun_sequence = reinterpret_cast<volatile LONG*>(sun_source + 8);
                const LONG sun_first = InterlockedCompareExchange(sun_sequence, 0, 0);
                if (!(sun_first & 1) && sun_first &&
                    std::uint32_t(sun_first) != gDxrSunSequence) {
                    dxr_sun_wire::Wire sun_wire{};
                    std::memcpy(&sun_wire, sun_source, sizeof(sun_wire));
                    MemoryBarrier();
                    if (sun_first == InterlockedCompareExchange(sun_sequence, 0, 0)) {
                        gDxrSunSequence = std::uint32_t(sun_first);
                        dxr_sun_wire::Config dec{};
                        if (dxr_sun_wire::decode(sun_wire, dec)) {
                            try {
                                dxr_sun_dx11::update_config(dec);
                                std::atomic_store(
                                    &gDxrSunConfig,
                                    std::make_shared<const dxr_sun_wire::Config>(dec));
                            } catch (...) {
                            }
                        } else {
                            dxr_sun_dx11::clear();
                            std::atomic_store(&gDxrSunConfig,
                                              std::shared_ptr<const dxr_sun_wire::Config>{});
                        }
                    }
                }
            }
            // DLYFX003: Stage FX Extended Cue Overflow (cues 32..95, Drop 5 C4-2).
            {
                auto* fxe_source = memory + stage_fx::kExtOffset;
                auto* fxe_sequence = reinterpret_cast<volatile LONG*>(fxe_source + 8);
                const LONG fxe_first = InterlockedCompareExchange(fxe_sequence, 0, 0);
                if (!(fxe_first & 1) && fxe_first &&
                    std::uint32_t(fxe_first) != gStageFxExtSequence) {
                    try {
                        auto fxe_wire = std::make_unique<stage_fx::ExtWireBlock>();
                        std::memcpy(fxe_wire.get(), fxe_source, sizeof(stage_fx::ExtWireBlock));
                        MemoryBarrier();
                        if (fxe_first == InterlockedCompareExchange(fxe_sequence, 0, 0)) {
                            gStageFxExtSequence = std::uint32_t(fxe_first);
                            stage_fx::ExtConfig dec{};
                            if (stage_fx::decode_ext(*fxe_wire, dec)) {
                                std::atomic_store(
                                    &gStageFxExtConfig,
                                    std::make_shared<const stage_fx::ExtConfig>(dec));
                            } else {
                                std::atomic_store(
                                    &gStageFxExtConfig,
                                    std::shared_ptr<const stage_fx::ExtConfig>{});
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYRIG01: sparse character pose overrides, keyed by row uid.
            {
                auto* rig_source = memory + kEditorSceneRigOffset;
                auto* rig_sequence = reinterpret_cast<volatile LONG*>(rig_source + 8);
                const LONG rig_first = InterlockedCompareExchange(rig_sequence, 0, 0);
                if (!(rig_first & 1) && rig_first &&
                    std::uint32_t(rig_first) != gSceneRigSequence) {
                    rig::RigWireBlock rig_block{};
                    std::memcpy(&rig_block, rig_source, sizeof(rig_block));
                    MemoryBarrier();
                    if (rig_first == InterlockedCompareExchange(rig_sequence, 0, 0)) {
                        gSceneRigSequence = std::uint32_t(rig_first);
                        try {
                            rig::PoseConfig pose{};
                            if (rig::decode(rig_block, pose)) {
                                std::atomic_store(
                                    &gSceneRigConfig,
                                    std::make_shared<const rig::PoseConfig>(pose));
                                scene_sandbox_runtime::submit_pose(pose);
                                gSceneSandboxCleared = false;
                            }
                        } catch (...) {
                        }
                    }
                }
            }
            // DLYLAY01: Animation Layers (128 KiB), polled strictly BEFORE DLYANM01 so
            // the runtime never evaluates a new timeline against stale layer state.
            bool anim_changed = false;
            {
                auto* lay_source = memory + kEditorAnimLayersOffset;
                auto* lay_sequence = reinterpret_cast<volatile LONG*>(lay_source + 8);
                const LONG lay_first = InterlockedCompareExchange(lay_sequence, 0, 0);
                if (!(lay_first & 1) && lay_first &&
                    std::uint32_t(lay_first) != gAnimLayersSequence) {
                    try {
                        auto lay_block = std::make_unique<anim_layers::WireBlock>();
                        std::memcpy(lay_block.get(), lay_source, sizeof(anim_layers::WireBlock));
                        MemoryBarrier();
                        if (lay_first == InterlockedCompareExchange(lay_sequence, 0, 0)) {
                            gAnimLayersSequence = std::uint32_t(lay_first);
                            if (std::memcmp(lay_block->header.magic, anim_layers::kWireMagic,
                                            sizeof(anim_layers::kWireMagic)) == 0 &&
                                lay_block->header.abi == anim_layers::kWireAbi) {
                                auto stack = std::make_shared<anim_layers::LayerStack>();
                                if (anim_layers::decode(*lay_block, *stack)) {
                                    std::atomic_store(
                                        &gAnimLayersConfig,
                                        std::shared_ptr<const anim_layers::LayerStack>(
                                            std::move(stack)));
                                    anim_changed = true;
                                }
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYANM01: the animation timeline in its own 64 KiB Anim page.
            {
                auto* anim_source = memory + kEditorSceneAnimOffset;
                auto* anim_sequence = reinterpret_cast<volatile LONG*>(anim_source + 8);
                const LONG anim_first = InterlockedCompareExchange(anim_sequence, 0, 0);
                if (!(anim_first & 1) && anim_first &&
                    std::uint32_t(anim_first) != gSceneAnimSequence) {
                    try {
                        auto anim_block = std::make_unique<anim::WireBlock>();
                        std::memcpy(anim_block.get(), anim_source, sizeof(anim::WireBlock));
                        MemoryBarrier();
                        if (anim_first == InterlockedCompareExchange(anim_sequence, 0, 0)) {
                            gSceneAnimSequence = std::uint32_t(anim_first);
                            anim::Timeline timeline;
                            if (anim::decode(*anim_block, timeline)) {
                                gSceneAnimDecoded = std::make_shared<const anim::Timeline>(
                                    std::move(timeline));
                                anim_changed = true;
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYFX001: the Stage FX cues behind DLYANM01 in the same page.
            {
                auto* fx_source = memory + kEditorStageFxOffset;
                auto* fx_sequence = reinterpret_cast<volatile LONG*>(fx_source + 8);
                const LONG fx_first = InterlockedCompareExchange(fx_sequence, 0, 0);
                if (!(fx_first & 1) && fx_first && std::uint32_t(fx_first) != gStageFxSequence) {
                    try {
                        auto fx_block = std::make_unique<EditorStageFxConfig>();
                        std::memcpy(fx_block.get(), fx_source, sizeof(EditorStageFxConfig));
                        MemoryBarrier();
                        if (fx_first == InterlockedCompareExchange(fx_sequence, 0, 0)) {
                            gStageFxSequence = std::uint32_t(fx_first);
                            auto fx = std::make_shared<stage_fx::Config>();
                            if (stage_fx::decode(*fx_block, *fx)) {
                                std::atomic_store(&gStageFxConfig,
                                                  std::shared_ptr<const stage_fx::Config>(fx));
                                anim_changed = true;
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYFX002: additive Stage FX multi-CP tracks (CP0-CP3) page.
            {
                auto* cp_source = memory + kEditorStageFxCpOffset;
                auto* cp_sequence = reinterpret_cast<volatile LONG*>(cp_source + 8);
                const LONG cp_first = InterlockedCompareExchange(cp_sequence, 0, 0);
                if (!(cp_first & 1) && cp_first && std::uint32_t(cp_first) != gStageFxCpSequence) {
                    try {
                        auto cp_block = std::make_unique<EditorStageFxCpConfig>();
                        std::memcpy(cp_block.get(), cp_source, sizeof(EditorStageFxCpConfig));
                        MemoryBarrier();
                        if (cp_first == InterlockedCompareExchange(cp_sequence, 0, 0)) {
                            gStageFxCpSequence = std::uint32_t(cp_first);
                            auto cp = std::make_shared<stage_fx::CpConfig>();
                            if (stage_fx::decode_cp(*cp_block, *cp)) {
                                std::atomic_store(&gStageFxCpConfig,
                                                  std::shared_ptr<const stage_fx::CpConfig>(cp));
                                anim_changed = true;
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYCON01: additive Stage constraints page strictly after DLYFX002.
            {
                auto* con_source = memory + kEditorStageConstraintsOffset;
                auto* con_sequence = reinterpret_cast<volatile LONG*>(con_source + 8);
                const LONG con_first = InterlockedCompareExchange(con_sequence, 0, 0);
                if (!(con_first & 1) && con_first &&
                    std::uint32_t(con_first) != gStageConstraintsSequence) {
                    try {
                        auto con_block = std::make_unique<EditorStageConstraintsConfig>();
                        std::memcpy(con_block.get(), con_source,
                                    sizeof(EditorStageConstraintsConfig));
                        MemoryBarrier();
                        if (con_first == InterlockedCompareExchange(con_sequence, 0, 0)) {
                            gStageConstraintsSequence = std::uint32_t(con_first);
                            auto con = std::make_shared<stage_constraints::Config>();
                            if (stage_constraints::decode(*con_block, *con)) {
                                std::shared_ptr<const stage_constraints::Config> shared(con);
                                std::atomic_store(&gStageConstraintsConfig, shared);
                                scene_sandbox_runtime::submit_constraints(shared);
                                anim_changed = true;
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // Wave 2 additive blocks in unused FX filter tail (DLYPFX02, DLYCAM02, DLYSHC01, DLYCUT02).
            {
                auto* src = memory + wave2::kPostFxExtOffset;
                auto* seqp = reinterpret_cast<volatile LONG*>(src + 8);
                const LONG s0 = InterlockedCompareExchange(seqp, 0, 0);
                if (!(s0 & 1) && s0 && std::uint32_t(s0) != gWave2PostFxSeq) {
                    wave2::PostFxExtWire w{};
                    std::memcpy(&w, src, sizeof(w));
                    MemoryBarrier();
                    if (s0 == InterlockedCompareExchange(seqp, 0, 0)) {
                        gWave2PostFxSeq = std::uint32_t(s0);
                        auto dec = std::make_shared<wave2::PostFxExt>();
                        if (wave2::decode_post_fx_ext(w, *dec))
                            std::atomic_store(&gWave2PostFx, std::shared_ptr<const wave2::PostFxExt>(dec));
                    }
                }
            }
            {
                auto* src = memory + wave2::kCameraExtOffset;
                auto* seqp = reinterpret_cast<volatile LONG*>(src + 8);
                const LONG s0 = InterlockedCompareExchange(seqp, 0, 0);
                if (!(s0 & 1) && s0 && std::uint32_t(s0) != gWave2CameraSeq) {
                    wave2::CameraExtWire w{};
                    std::memcpy(&w, src, sizeof(w));
                    MemoryBarrier();
                    if (s0 == InterlockedCompareExchange(seqp, 0, 0)) {
                        gWave2CameraSeq = std::uint32_t(s0);
                        auto dec = std::make_shared<wave2::CameraExt>();
                        if (wave2::decode_camera_ext(w, *dec))
                            std::atomic_store(&gWave2Camera, std::shared_ptr<const wave2::CameraExt>(dec));
                    }
                }
            }
            {
                auto* src = memory + wave2::kShaderCurvesOffset;
                auto* seqp = reinterpret_cast<volatile LONG*>(src + 8);
                const LONG s0 = InterlockedCompareExchange(seqp, 0, 0);
                if (!(s0 & 1) && s0 && std::uint32_t(s0) != gWave2ShaderCurvesSeq) {
                    auto w = std::make_shared<wave2::ShaderCurvesWire>();
                    std::memcpy(w.get(), src, sizeof(*w));
                    MemoryBarrier();
                    if (s0 == InterlockedCompareExchange(seqp, 0, 0)) {
                        gWave2ShaderCurvesSeq = std::uint32_t(s0);
                        if (std::memcmp(w->magic, wave2::kShaderCurvesMagic, 8) == 0 &&
                            w->abi == wave2::kShaderCurvesAbi && w->count <= wave2::kMaxShaderCurves)
                            std::atomic_store(&gWave2ShaderCurves,
                                              std::shared_ptr<const wave2::ShaderCurvesWire>(w));
                    }
                }
            }
            {
                auto* src = memory + wave2::kCutAttachOffset;
                auto* seqp = reinterpret_cast<volatile LONG*>(src + 8);
                const LONG s0 = InterlockedCompareExchange(seqp, 0, 0);
                if (!(s0 & 1) && s0 && std::uint32_t(s0) != gWave2CutAttachSeq) {
                    auto w = std::make_shared<wave2::CutAttachBlockWire>();
                    std::memcpy(w.get(), src, sizeof(*w));
                    MemoryBarrier();
                    if (s0 == InterlockedCompareExchange(seqp, 0, 0)) {
                        gWave2CutAttachSeq = std::uint32_t(s0);
                        if (std::memcmp(w->magic, wave2::kCutAttachMagic, 8) == 0 &&
                            w->abi == wave2::kCutAttachAbi)
                            std::atomic_store(&gWave2CutAttach,
                                              std::shared_ptr<const wave2::CutAttachBlockWire>(w));
                    }
                }
            }
            // DLYCUT01: the shot's cameras and cut strips (dock only).
            {
                auto* cut_source = memory + kEditorCameraCutsOffset;
                auto* cut_sequence = reinterpret_cast<volatile LONG*>(cut_source + 8);
                const LONG cut_first = InterlockedCompareExchange(cut_sequence, 0, 0);
                if (!(cut_first & 1) && cut_first &&
                    std::uint32_t(cut_first) != gCameraCutsSequence) {
                    try {
                        auto cut_block = std::make_unique<EditorCameraCutsConfig>();
                        std::memcpy(cut_block.get(), cut_source, sizeof(EditorCameraCutsConfig));
                        MemoryBarrier();
                        if (cut_first == InterlockedCompareExchange(cut_sequence, 0, 0)) {
                            gCameraCutsSequence = std::uint32_t(cut_first);
                            auto cuts = std::make_shared<camera_cuts::Config>();
                            if (camera_cuts::decode(*cut_block, *cuts)) {
                                std::atomic_store(&gCameraCutsConfig,
                                                  std::shared_ptr<const camera_cuts::Config>(cuts));
                                anim_changed = true;
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYTME01: cut blends and the speed curve keys (Cuts lane wedges,
            // the Curves dock's Speed group and the Stage Anim dock clock).
            {
                auto* timing_source = memory + shot_timing::kWireOffset;
                auto* timing_sequence = reinterpret_cast<volatile LONG*>(timing_source + 8);
                const LONG timing_first = InterlockedCompareExchange(timing_sequence, 0, 0);
                if (!(timing_first & 1) && timing_first &&
                    std::uint32_t(timing_first) != gShotTimingSequence) {
                    try {
                        auto raw = std::make_unique<shot_timing::WireBlock>();
                        std::memcpy(raw.get(), timing_source, sizeof(shot_timing::WireBlock));
                        MemoryBarrier();
                        if (timing_first == InterlockedCompareExchange(timing_sequence, 0, 0)) {
                            gShotTimingSequence = std::uint32_t(timing_first);
                            auto timing = std::make_shared<shot_timing::Config>();
                            if (shot_timing::decode(*raw, *timing)) {
                                std::atomic_store(&gShotTimingConfig,
                                                  std::shared_ptr<const shot_timing::Config>(timing));
                                scene_sandbox_runtime::submit_speed_curve(
                                    timing->keys.empty()
                                        ? std::shared_ptr<const speed_curve::Map>{}
                                        : std::make_shared<const speed_curve::Map>(timing->map()));
                                anim_changed = true;
                            } else {
                                std::atomic_store(&gShotTimingConfig,
                                                  std::shared_ptr<const shot_timing::Config>{});
                                scene_sandbox_runtime::submit_speed_curve({});
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYAUD01: the Anim audio track, markers and Face bar (dock only)
            // in the sandbox page's tail.
            {
                auto* audio_source = memory + kEditorAnimAudioOffset;
                auto* audio_sequence = reinterpret_cast<volatile LONG*>(audio_source + 8);
                const LONG audio_first = InterlockedCompareExchange(audio_sequence, 0, 0);
                if (!(audio_first & 1) && audio_first &&
                    std::uint32_t(audio_first) != gAnimAudioSequence) {
                    try {
                        auto audio_block = std::make_shared<EditorAnimAudioConfig>();
                        std::memcpy(audio_block.get(), audio_source, sizeof(EditorAnimAudioConfig));
                        MemoryBarrier();
                        if (audio_first == InterlockedCompareExchange(audio_sequence, 0, 0)) {
                            gAnimAudioSequence = std::uint32_t(audio_first);
                            if (std::memcmp(audio_block->magic, "DLYAUD01", 8) == 0 &&
                                audio_block->abi == kEditorAnimAudioAbi) {
                                audio_block->clamp_counts();
                                std::atomic_store(
                                    &gAnimAudioConfig,
                                    std::shared_ptr<const EditorAnimAudioConfig>(audio_block));
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYWAV01: the high-resolution Anim waveform (2048 peak + RMS
            // bins) in its own appended page. A block with the wrong magic or
            // ABI clears the copy, so the dock falls back to DLYAUD01's peaks.
            {
                auto* wave_source = memory + kEditorAnimWaveOffset;
                auto* wave_sequence = reinterpret_cast<volatile LONG*>(wave_source + 8);
                const LONG wave_first = InterlockedCompareExchange(wave_sequence, 0, 0);
                if (!(wave_first & 1) && wave_first &&
                    std::uint32_t(wave_first) != gAnimWaveSequence) {
                    try {
                        auto wave_block = std::make_shared<EditorAnimWaveConfig>();
                        std::memcpy(wave_block.get(), wave_source, sizeof(EditorAnimWaveConfig));
                        MemoryBarrier();
                        if (wave_first == InterlockedCompareExchange(wave_sequence, 0, 0)) {
                            gAnimWaveSequence = std::uint32_t(wave_first);
                            if (std::memcmp(wave_block->magic, "DLYWAV01", 8) == 0 &&
                                wave_block->abi == kEditorAnimWaveAbi) {
                                wave_block->clamp_counts();
                                std::atomic_store(
                                    &gAnimWaveConfig,
                                    std::shared_ptr<const EditorAnimWaveConfig>(wave_block));
                            } else {
                                std::atomic_store(&gAnimWaveConfig,
                                                  std::shared_ptr<const EditorAnimWaveConfig>{});
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYBUS01: multi-bus Anim audio stems (Voice/SFX clip pills,
            // mute/solo, auto-duck, and audition status) in the wave page tail.
            {
                auto* bus_source = memory + kEditorAnimBusOffset;
                auto* bus_sequence = reinterpret_cast<volatile LONG*>(bus_source + 8);
                const LONG bus_first = InterlockedCompareExchange(bus_sequence, 0, 0);
                if (!(bus_first & 1) && bus_first &&
                    std::uint32_t(bus_first) != gAnimBusSequence) {
                    try {
                        auto bus_block = std::make_shared<EditorAnimBusConfig>();
                        std::memcpy(bus_block.get(), bus_source, sizeof(EditorAnimBusConfig));
                        MemoryBarrier();
                        if (bus_first == InterlockedCompareExchange(bus_sequence, 0, 0)) {
                            gAnimBusSequence = std::uint32_t(bus_first);
                            if (std::memcmp(bus_block->magic, "DLYBUS01", 8) == 0 &&
                                bus_block->abi == kEditorAnimBusAbi) {
                                bus_block->clamp_counts();
                                std::atomic_store(
                                    &gAnimBusConfig,
                                    std::shared_ptr<const EditorAnimBusConfig>(bus_block));
                            } else {
                                std::atomic_store(&gAnimBusConfig,
                                                  std::shared_ptr<const EditorAnimBusConfig>{});
                            }
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYPER01: Stage Collab room state and up to eight peers in the
            // last appended page. A block that fails decode (wrong magic or
            // ABI, a bad row) clears the copy, so presence never shows stale.
            {
                auto* collab_source = memory + kEditorCollabOffset;
                auto* collab_sequence = reinterpret_cast<volatile LONG*>(collab_source + 8);
                const LONG collab_first = InterlockedCompareExchange(collab_sequence, 0, 0);
                if (!(collab_first & 1) && collab_first &&
                    std::uint32_t(collab_first) != gCollabSequence) {
                    try {
                        CollabWireBlock raw;
                        std::memcpy(&raw, collab_source, sizeof(raw));
                        MemoryBarrier();
                        if (collab_first == InterlockedCompareExchange(collab_sequence, 0, 0)) {
                            gCollabSequence = std::uint32_t(collab_first);
                            auto decoded = std::make_shared<CollabSnapshot>();
                            if (decode_collab_block(&raw, sizeof(raw), *decoded))
                                std::atomic_store(
                                    &gCollabSnapshot,
                                    std::shared_ptr<const CollabSnapshot>(decoded));
                            else
                                std::atomic_store(&gCollabSnapshot,
                                                  std::shared_ptr<const CollabSnapshot>{});
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYFXF01: the live FX filter page (Replay FX drawer, Stage card
            // and the Stage FX spawner's filter).
            {
                auto* fx_source = memory + kEditorFxFilterOffset;
                auto* fx_sequence = reinterpret_cast<volatile LONG*>(fx_source + 8);
                const LONG fx_first = InterlockedCompareExchange(fx_sequence, 0, 0);
                if (!(fx_first & 1) && fx_first &&
                    std::uint32_t(fx_first) != gFxFilterSequence) {
                    try {
                        auto raw = std::make_unique<fx_filter::Wire>();
                        std::memcpy(raw.get(), fx_source, sizeof(fx_filter::Wire));
                        MemoryBarrier();
                        if (fx_first == InterlockedCompareExchange(fx_sequence, 0, 0)) {
                            gFxFilterSequence = std::uint32_t(fx_first);
                            if (auto decoded = fx_filter::decode(*raw))
                                std::atomic_store(&gFxFilterSnapshot,
                                                  std::shared_ptr<const fx_filter::Snapshot>(
                                                      std::make_shared<fx_filter::Snapshot>(
                                                          *decoded)));
                            else
                                std::atomic_store(&gFxFilterSnapshot,
                                                  std::shared_ptr<const fx_filter::Snapshot>{});
                        }
                    } catch (...) {
                    }
                }
            }
            // DLYDWS01: the replay loop region and bookmarks (Kara transport,
            // Quick Search, Export drawer and the loop chords).
            {
                auto* ws_source = memory + kEditorDemoWorkspaceOffset;
                auto* ws_sequence = reinterpret_cast<volatile LONG*>(ws_source + 8);
                const LONG ws_first = InterlockedCompareExchange(ws_sequence, 0, 0);
                if (!(ws_first & 1) && ws_first &&
                    std::uint32_t(ws_first) != gDemoWorkspaceSequence) {
                    try {
                        auto raw = std::make_unique<demo_workspace_wire::Wire>();
                        std::memcpy(raw.get(), ws_source, sizeof(demo_workspace_wire::Wire));
                        MemoryBarrier();
                        if (ws_first == InterlockedCompareExchange(ws_sequence, 0, 0)) {
                            gDemoWorkspaceSequence = std::uint32_t(ws_first);
                            if (auto decoded = demo_workspace_wire::decode(*raw))
                                std::atomic_store(
                                    &gDemoWorkspaceSnapshot,
                                    std::shared_ptr<const demo_workspace_wire::Snapshot>(
                                        std::make_shared<demo_workspace_wire::Snapshot>(
                                            *decoded)));
                            else
                                std::atomic_store(
                                    &gDemoWorkspaceSnapshot,
                                    std::shared_ptr<const demo_workspace_wire::Snapshot>{});
                        }
                    } catch (...) {
                    }
                }
            }
            if (anim_changed) {
                try {
                    anim::Timeline timeline =
                        gSceneAnimDecoded ? *gSceneAnimDecoded : anim::Timeline{};
                    const auto fx = std::atomic_load(&gStageFxConfig);
                    timeline.fx_end = fx ? float(stage_fx::content_end(*fx)) : 0.0f;
                    const auto cuts = std::atomic_load(&gCameraCutsConfig);
                    timeline.cuts_end = cuts ? float(camera_cuts::content_end(*cuts)) : 0.0f;
                    auto shared = std::make_shared<const anim::Timeline>(std::move(timeline));
                    std::atomic_store(&gSceneAnimConfig, shared);
                    scene_sandbox_runtime::submit_timeline(shared);
                    gSceneSandboxCleared = false;
                } catch (...) {
                }
            }
            {
                static std::uint32_t gSandboxStatusSeq = 0;
                const auto st = scene_sandbox_runtime::status();
                EditorSceneSandboxStatus wire{};
                std::memcpy(wire.magic, "DLYSNS01", 8);
                wire.sequence = (gSandboxStatusSeq += 2);
                wire.abi = kEditorSceneSandboxStatusAbi;
                wire.available = st.available;
                wire.world_ready = st.world_ready;
                wire.spawned_props = st.spawned_props;
                wire.spawned_lights = st.spawned_lights;
                wire.loading_models = st.loading_models;
                wire.failed_models = st.failed_models;
                wire.pending_items = st.pending_items;
                wire.rejected_rows = st.rejected_rows;
                wire.world_generation = st.world_generation;
                wire.last_error = st.last_error;
                wire.ticks = st.ticks;
                wire.model_cache_entries = st.model_cache_entries;
                wire.last_owner_handle = st.last_owner_handle;
                wire.rigged_characters = st.rigged_characters;
                wire.world_ptr = st.world_ptr;
                scene_sandbox_runtime::copy_last_error(wire.last_error_text,
                                                       sizeof(wire.last_error_text));
                publish_seqlocked(memory + kEditorSceneSandboxStatusOffset, wire);
            }
        }
        accept_seqlocked(memory + kEditorAttachOffset, gAttachConfig, [](const EditorAttachConfig& attach) {
            bool valid =
                std::memcmp(attach.magic, "DLYATTC1", 8) == 0 &&
                (attach.abi == 2 || attach.abi == 3 || attach.abi == 4 || attach.abi == 5 ||
                 attach.abi == 6 || attach.abi == 7) &&
                attach.flags <= (attach.abi >= 4 ? 15u : 7u) &&
                (attach.reserved == 0 ||
                 (attach.abi >= 7 && attach.reserved >= 8 && attach.reserved <= 0x8000)) &&
                (!(attach.flags & 8) || (attach.flags & 3) == 3) &&
                (attach.reserved2 == 0 || (attach.abi >= 3 && attach.reserved2 <= 10000)) &&
                attach.point <= 2 &&
                attach.hide <= (attach.abi >= 7 ? 127u : attach.abi == 6 ? 15u : attach.abi == 5 ? 3u : 1u) &&
                (attach.point == 2 ? attach.bone_hash != 0 : attach.bone_hash == 0);
            for (std::uint32_t offset : attach.offsets)
                valid = valid && offset >= 8 && offset <= 0x8000;
            std::uint64_t bone_token = 14695981039346656037ull;
            bool ended = false;
            for (std::size_t index = 0; index < sizeof(attach.bone_name); ++index) {
                const unsigned char ch = static_cast<unsigned char>(attach.bone_name[index]);
                if (!ch) {
                    ended = true;
                    continue;
                }
                const bool letter = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                                    ch == '_' || (index == 0 && ch == '$');
                valid = valid && !ended &&
                        (letter || (index > 0 && ((ch >= '0' && ch <= '9') || ch == '.')));
                bone_token = (bone_token ^ ch) * 1099511628211ull;
            }
            valid =
                valid && (attach.point == 2 ? attach.bone_name[0] && bone_token == attach.bone_hash
                                            : attach.bone_name[0] == 0);
            for (double value : attach.offset)
                valid = valid && std::isfinite(value) && std::abs(value) <= 10000;
            return valid && std::isfinite(attach.smoothing) && attach.smoothing >= 0 &&
                   attach.smoothing <= 5 && attach.attached_keys <= attach.key_count &&
                   attach.key_count <= 100000;
        });
        accept_seqlocked(memory + kEditorBonesOffset, gBones, [](const EditorBones& bones) {
            return std::memcmp(bones.magic, "DLYBONE1", 8) == 0 && bones.abi == 1 &&
                   bones.count <= kEditorBoneCount && bones.count <= bones.total &&
                   bones.total <= 4096;
        });
        accept_seqlocked(memory + kEditorRosterOffset, gRoster, [](const EditorRoster& roster) {
            bool valid = std::memcmp(roster.magic, "DLYROS01", 8) == 0 &&
                         roster.abi == kEditorRosterAbi && roster.count <= kEditorRosterPlayers &&
                         (roster.flags & ~1u) == 0;
            for (std::uint32_t index = 0; index < roster.count && valid; ++index)
                valid = std::memchr(roster.players[index].model_path, 0,
                                    sizeof(roster.players[index].model_path)) != nullptr;
            return valid;
        });
        auto src = memory + kEditorConfigOffset;
        auto seq = reinterpret_cast<volatile LONG*>(src + 8);
        LONG before = InterlockedCompareExchange(seq, 0, 0);
        if (!(before & 1) && std::uint32_t(before) != accepted) {
            EditorConfig c{};
            std::memcpy(&c, src, sizeof(c));
            MemoryBarrier();
            LONG after = InterlockedCompareExchange(seq, 0, 0);
            bool okay =
                before == after && !(after & 1) && std::memcmp(c.magic, "DLYEDIT1", 8) == 0 &&
                c.abi == kEditorAbi && c.enabled <= 1 && (c.owner <= 4 || c.owner == 6) &&
                editor_config_flags_valid(c.flags) && std::isfinite(c.speed) && c.speed >= 1 && c.speed <= 10000 &&
                std::isfinite(c.sensitivity) && c.sensitivity >= .001 && c.sensitivity <= 10 &&
                std::isfinite(c.duration) && c.duration >= 0 && std::isfinite(c.playhead) &&
                c.playhead >= 0 && c.camera_count <= 4096 &&
                (c.playback_flags & ~(kEditorPlaybackStateMask | kEditorPauseAfterCapture |
                                      kEditorHeroTakeRecording | kEditorLiftStateMask |
                                      kEditorCameraInterpMask)) == 0 &&
                ((c.playback_flags & kEditorLiftStateMask) >> kEditorLiftStateShift) <=
                    kEditorLiftError &&
                (c.video_fps == 0 || c.video_fps == 30 || c.video_fps == 60 || c.video_fps == 120 ||
                 c.video_fps == 300 || c.video_fps == 600) &&
                (c.video_bitrate_mbps == 0 || c.video_bitrate_mbps == 10 ||
                 c.video_bitrate_mbps == 20 || c.video_bitrate_mbps == 40) &&
                c.video_encoder <= 10 && (c.scene_appearance_flags & ~127u) == 0 && c.video_speed >= 0 &&
                c.video_speed <= 4 && std::memchr(c.shot_name, 0, sizeof(c.shot_name)) &&
                std::memchr(c.message, 0, sizeof(c.message));
            for (auto& b : c.bindings)
                okay = okay && b.vk < 256 && b.modifiers < 8 && b.vk != VK_F7;
            const auto& rb = c.reshade_binding;
            okay = okay && rb.vk < 256 && rb.modifiers < 8 && rb.vk != VK_F7 &&
                   rb.vk != VK_CONTROL && rb.vk != VK_MENU && rb.vk != VK_SHIFT;
            for (const auto& b : c.bindings)
                okay = okay && (!rb.vk || b.vk != rb.vk || b.modifiers != rb.modifiers);
            if (okay) {
                std::shared_ptr<const EditorConfig> next;
                try {
                    next = std::make_shared<const EditorConfig>(c);
                } catch (...) {
                    gConnected = false;
                    gOwner = EditorOwner::Disabled;
                    cursor_mode(EditorOwner::Disabled);
                    return;
                }
                std::atomic_store(&gConfig, next);
                gStageStepFps.store((c.reserved & kEditorConfigStage) && c.enabled
                                        ? editor_stage_step_fps(c.reserved)
                                        : 0,
                                    std::memory_order_release);
                accepted = std::uint32_t(after);
                if (c.speed != configured_speed) {
                    gSpeed = c.speed;
                    configured_speed = c.speed;
                }
                if (c.owner_sequence != owner_sequence) {
                    owner_sequence = c.owner_sequence;
                    editor_set_owner(EditorOwner(c.owner));
                }
                if (!c.enabled)
                    editor_set_owner(EditorOwner::Disabled);
            }
        }
    }
    // Configuration publication and action acknowledgements are independent.
    // A busy input producer must not lose an ack merely because the config
    // sequence was already accepted; retry the cached ack every worker pass.
    auto latest = std::atomic_load(&gConfig);
    if (connected) {
        // Any connected session (Replay or Stage) may publish wire blocks that
        // live inside the disconnect teardown block below; mark dirty so a
        // subsequent disconnect always resets every native global cleanly.
        gSceneSandboxCleared = false;
    }
    if (connected && latest && !gEventLock.test_and_set(std::memory_order_acquire)) {
        if (latest->ack_event >= gAcknowledged && latest->ack_event <= gLastEvent)
            gAcknowledged = latest->ack_event;
        gEventLock.clear(std::memory_order_release);
    }
    bool current_focus = focused();
    if (gFocused.exchange(current_focus) != current_focus) {
        ++gCursorRefresh;
        reset_keys(true);
        cursor_mode(current_focus ? gOwner.load() : EditorOwner::Unfocused);
        gRawRegistrationRecheckUntil = GetTickCount64() + kRawRegistrationRecheckMs;
    }
    if (!connected) {
        gStageStepFps.store(0, std::memory_order_release);
        gDollyZoomEnabled.store(false, std::memory_order_release);
        gFollowFovOverride.store(0.0, std::memory_order_release);
        clear_dolly_zoom_requests();
        std::atomic_store(&gDofConfig, std::shared_ptr<const EditorDofConfig>{});
        std::atomic_store(&gCitadelDofConfig, std::shared_ptr<const EditorCitadelDofConfig>{});
        std::atomic_store(&gFollowConfig, std::shared_ptr<const EditorFollowConfig>{});
        std::atomic_store(&gFramingGridConfig, std::shared_ptr<const EditorFramingGridConfig>{});
        std::atomic_store(&gLevelViewConfig, std::shared_ptr<const EditorLevelViewConfig>{});
        std::atomic_store(&gExtraKeysConfig, std::shared_ptr<const EditorExtraKeysConfig>{});
        std::atomic_store(&gCinemaConfig, std::shared_ptr<const EditorCinemaConfig>{});
        std::atomic_store(&gShakeKeysConfig, std::shared_ptr<const cinema::ShakeKeysWire>{});
        gLevelViewRequest.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(gOrbitMutex);
            gOrbitPending = OrbitStep{};
            gOrbitHas = false;
            gPanelDollyHas = false;
            gPanelDollyFactor = 1.0;
        }
        {
            std::lock_guard<std::mutex> lock(gPipJumpMutex);
            gPipJumpHas = false;
        }
        // A lost editor connection must never leave the cursor clipped.
        editor_force_release_boundless_rmb_look();
        editor_clear_capture_replace_prompt();
        std::atomic_store(&gObjectConfig, std::shared_ptr<const EditorObjectConfig>{});
        std::atomic_store(&gCameraList, std::shared_ptr<const EditorCameraList>{});
        // Unconditionally clear Frontier D2 snapshots & DX11 render state on disconnect
        // so neither Replay nor Stage ever leaks native globals across sessions.
        std::atomic_store(&gActorLookConfig, std::shared_ptr<const actor_look_wire::Config>{});
        gActorLookSequence = 0;
        actor_look_dx11::clear();
        std::atomic_store(&gDxrSunConfig, std::shared_ptr<const dxr_sun_wire::Config>{});
        gDxrSunSequence = 0;
        dxr_sun_dx11::clear();
        if (!gSceneSandboxCleared) {
            std::atomic_store(&gSceneSandboxWire,
                              std::shared_ptr<const SceneSandboxWireBlock>{});
            std::atomic_store(&gSceneSandboxConfig,
                              std::shared_ptr<const SceneSandboxConfig>{});
            gLightMountSequence = 0;
            std::atomic_store(&gKillFeedConfig,
                              std::shared_ptr<const killfeed_wire::Config>{});
            gKillFeedSequence = 0;
            std::atomic_store(&gRenderQueueSnapshot,
                              std::shared_ptr<const render_queue_wire::Snapshot>{});
            gRenderQueueSequence = 0;
            std::atomic_store(&gCustomMeshConfig,
                              std::shared_ptr<const custom_mesh_wire::Config>{});
            gCustomMeshSequence = 0;
            custom_mesh_dx11::clear();
            std::atomic_store(&gFilmStripSnapshot,
                              std::shared_ptr<const film_wire::Snapshot>{});
            gFilmStripSequence = 0;
            std::atomic_store(&gPhysShakeConfig, std::shared_ptr<const phys_shake_wire::Config>{});
            gPhysShakeSequence = 0;
            std::atomic_store(&gPovSmoothConfig, std::shared_ptr<const pov_smooth_wire::Config>{});
            gPovSmoothSequence = 0;
            std::atomic_store(&gProjFollowV2Config,
                              std::shared_ptr<const proj_follow_wire::Config>{});
            gProjFollowV2Sequence = 0;
            std::atomic_store(&gMapEditConfig, std::shared_ptr<const map_edit_wire::Config>{});
            gMapEditSequence = 0;
            scene_sandbox_runtime::submit_desired(SceneSandboxConfig{});
            std::atomic_store(&gSceneRigConfig, std::shared_ptr<const rig::PoseConfig>{});
            scene_sandbox_runtime::submit_pose(rig::PoseConfig{});
            gSceneRigSequence = 0;
            std::atomic_store(&gSceneAnimConfig, std::shared_ptr<const anim::Timeline>{});
            scene_sandbox_runtime::submit_timeline({});
            gSceneAnimSequence = 0;
            gSceneAnimDecoded.reset();
            std::atomic_store(&gAnimLayersConfig, std::shared_ptr<const anim_layers::LayerStack>{});
            gAnimLayersSequence = 0;
            std::atomic_store(&gDenseAnimConfig, std::shared_ptr<const dense_anim::DenseBundle>{});
            std::atomic_store(&gStageFxConfig, std::shared_ptr<const stage_fx::Config>{});
            gStageFxSequence = 0;
            std::atomic_store(&gStageFxExtConfig, std::shared_ptr<const stage_fx::ExtConfig>{});
            gStageFxExtSequence = 0;
            std::atomic_store(&gStageFxCpConfig, std::shared_ptr<const stage_fx::CpConfig>{});
            gStageFxCpSequence = 0;
            std::atomic_store(&gStageConstraintsConfig,
                              std::shared_ptr<const stage_constraints::Config>{});
            scene_sandbox_runtime::submit_constraints({});
            gStageConstraintsSequence = 0;
            std::atomic_store(&gWave2PostFx, std::shared_ptr<const wave2::PostFxExt>{});
            gWave2PostFxSeq = 0;
            std::atomic_store(&gWave2Camera, std::shared_ptr<const wave2::CameraExt>{});
            gWave2CameraSeq = 0;
            std::atomic_store(&gWave2ShaderCurves, std::shared_ptr<const wave2::ShaderCurvesWire>{});
            gWave2ShaderCurvesSeq = 0;
            std::atomic_store(&gWave2CutAttach, std::shared_ptr<const wave2::CutAttachBlockWire>{});
            gWave2CutAttachSeq = 0;
            std::atomic_store(&gCameraCutsConfig, std::shared_ptr<const camera_cuts::Config>{});
            std::atomic_store(&gShotTimingConfig, std::shared_ptr<const shot_timing::Config>{});
            scene_sandbox_runtime::submit_speed_curve({});
            gShotTimingSequence = 0;
            std::atomic_store(&gAnimAudioConfig, std::shared_ptr<const EditorAnimAudioConfig>{});
            gAnimAudioSequence = 0;
            std::atomic_store(&gAnimWaveConfig, std::shared_ptr<const EditorAnimWaveConfig>{});
            gAnimWaveSequence = 0;
            std::atomic_store(&gAnimBusConfig, std::shared_ptr<const EditorAnimBusConfig>{});
            gAnimBusSequence = 0;
            std::atomic_store(&gCollabSnapshot, std::shared_ptr<const CollabSnapshot>{});
            gCollabSequence = 0;
            std::atomic_store(&gFxFilterSnapshot, std::shared_ptr<const fx_filter::Snapshot>{});
            gFxFilterSequence = 0;
            editor_set_fx_hover_blink(0, nullptr);
            std::atomic_store(&gDemoWorkspaceSnapshot,
                              std::shared_ptr<const demo_workspace_wire::Snapshot>{});
            gDemoWorkspaceSequence = 0;
            gCameraCutsSequence = 0;
            stage_fx_runtime::disable();
            gSceneSandboxCleared = true;
        }
    std::atomic_store(&gLiteReplay, std::shared_ptr<const EditorLiteReplayInfo>{});
    std::atomic_store(&gReplayEvents, std::shared_ptr<const EditorReplayEvents>{});
    gReplayEventsTotalTicks = 0;
    editor_clear_player_heroes();
    editor_set_engine_paused(false, false);
    std::atomic_store(&gCinematicStatus, std::shared_ptr<const EditorCinematicStatus>{});
    std::atomic_store(&gDebugViewConfig, std::shared_ptr<const EditorDebugViewConfig>{});
    std::atomic_store(&gSceneKeysConfig, std::shared_ptr<const EditorSceneKeysConfig>{});
    gCinematicRequest = gCinematicCanceled = 0;
        std::atomic_store(&gAttachConfig, std::shared_ptr<const EditorAttachConfig>{});
        std::atomic_store(&gRoster, std::shared_ptr<const EditorRoster>{});
        std::atomic_store(&gBones, std::shared_ptr<const EditorBones>{});
        gOwner = EditorOwner::Disabled;
        reset_keys(true);
        cursor_mode(EditorOwner::Disabled);
    }
    ReShadeInputEvent menu_input{};
    for (unsigned index = 0; index < 128 && reshade_pop_input(menu_input); ++index) {
        if (!configured() || !focused() ||
            (!reshade_owner_tracked() && !reshade_overlay_open() && !reshade_overlay_pending()))
            continue;
        key_event(VK_CONTROL, (menu_input.modifiers & 1) != 0);
        key_event(VK_MENU, (menu_input.modifiers & 2) != 0);
        key_event(VK_SHIFT, (menu_input.modifiers & 4) != 0);
        key_event(menu_input.vk, menu_input.down);
    }
    if (connected && configured()) {
        const bool open = reshade_overlay_open(), pending = reshade_overlay_pending();
        if ((open || pending) && !reshade_owner_tracked())
            track_reshade_owner();
        if (!open && !pending && reshade_owner_tracked()) {
            const auto previous = gReShadePriorOwner.exchange(EditorOwner::Unfocused);
            reset_keys(true);
            if (gOwner.load() == EditorOwner::ReShade) {
                editor_set_owner(previous == EditorOwner::Unfocused ||
                                         previous == EditorOwner::ReShade
                                     ? EditorOwner::Panel
                                     : previous);
            }
            switch (gReShadeDeferred.exchange(0)) {
            case 1:
                if (editor_enqueue(EditorAction::Console, 1))
                    editor_set_owner(EditorOwner::Console);
                break;
            case 2:
                if (editor_enqueue(EditorAction::Panel, 1))
                    editor_set_owner(EditorOwner::Panel);
                break;
            case 3:
                dispatch(EditorAction::GameUI);
                break;
            }
        }
    } else {
        if (gReShadePriorOwner.exchange(EditorOwner::Unfocused) != EditorOwner::Unfocused ||
            reshade_overlay_open())
            reshade_request_overlay(false);
        gReShadeDeferred = 0;
    }
    watch_game_menu();
    reconcile_cursor_mode();
    unblock_released();
    static ULONGLONG last_registration_check = 0;
    auto tick_now = GetTickCount64();
    const bool recheck = tick_now < gRawRegistrationRecheckUntil.load();
    if (!last_registration_check || recheck || tick_now - last_registration_check > 1000) {
        const auto registration = query_raw_mouse_registration();
        gRawRegistrationKnown = registration.known;
        gRawMouseRegistered = registration.registered;
        gRawRegistrationFlags = registration.flags;
        gRawRegistrationTarget = registration.target;
        gNoLegacyMouse = registration.no_legacy;
        last_registration_check = tick_now;
    }
    if (!memory)
        return;
    auto state = editor_snapshot();
    EditorStatus status{};
    std::memcpy(status.magic, "DLYEDS01", 8);
    status.abi = kEditorAbi;
    status.owner = std::uint32_t(state.owner);
    EditorInputDiagnostics input{};
    std::memcpy(input.magic, "DLYINP01", 8);
    input.abi = 1;
    input.flags = (gRawRegistrationKnown ? 1u : 0u) | (gRawMouseRegistered ? 2u : 0u) |
                  (gRawMouseRegistered && gRawRegistrationTarget == gWindow.load() ? 4u : 0u) |
                  (state.ready ? 8u : 0u) | (state.manual_active ? 16u : 0u) |
                  (state.focused ? 32u : 0u) | (state.owner == EditorOwner::Flight ? 64u : 0u) |
                  (gCursorClipped.load() ? 128u : 0u) | (gNoLegacyMouse.load() ? 256u : 0u) |
                  (gGameMenu.load() ? 512u : 0u) | (gGameMenuCursorShowing.load() ? 1024u : 0u) |
                  (gGameMenuCursorSeen.load() ? 2048u : 0u) | (gGameMenuGameClip.load() ? 4096u : 0u) |
                  (gGameMenuAutoReturns.load() ? 8192u : 0u);
    input.registration_flags = gRawRegistrationFlags;
    input.raw_mouse_packets = gRawMousePackets.load();
    input.relative_mouse_packets = gRelativeMousePackets.load();
    input.accepted_motion_packets = gAcceptedMotionPackets.load();
    input.legacy_mouse_moves = gLegacyMouseMoves.load();
    input.consumed_motion_frames = gConsumedMotionFrames.load();
    input.cursor_syncs = gCursorSyncs.load();
    input.cursor_failures = gCursorFailures.load();
    input.registration_target = reinterpret_cast<std::uintptr_t>(gRawRegistrationTarget);
    input.last_cursor_error = gLastCursorError.load();
    publish_seqlocked(memory + kEditorInputDiagnosticsOffset, input);
    status.flags = (state.enabled ? 1u : 0u) | (state.focused ? 2u : 0u) |
                   (state.paused ? 4u : 0u) | (state.manual_active ? 8u : 0u) |
                   (state.ready ? 16u : 0u) | (state.overlay_available ? 32u : 0u) |
                   (state.input_available ? 64u : 0u) |
                   (state.stage ? kEditorStatusStage : 0u);
    status.selected_camera = state.selected_camera;
    status.camera_count = state.camera_count;
    status.speed = state.speed;
    status.phase = state.phase;
    status.tick = state.tick;
    status.frame_count = gFrame.load();
    status.dropped_events = gDropped.load();
    status.reserved =
        (static_cast<std::uint32_t>(visualization_runtime_state()) & kEditorReservedVisMask) |
        (gEnginePausedKnown.load(std::memory_order_acquire) ? kEditorReservedEnginePausedKnown : 0u) |
        (gEnginePaused.load(std::memory_order_acquire) ? kEditorReservedEnginePaused : 0u);
    std::memcpy(status.message, state.message, sizeof(status.message));
    if (state.enabled && !state.input_available)
        std::snprintf(
            status.message, sizeof(status.message),
            "Native raw-input interception could not be installed; original game controls remain available.");
    else if (state.enabled && !state.overlay_available)
        std::snprintf(status.message, sizeof(status.message), "%s", overlay_last_error());
    else if (state.dropped_events)
        std::snprintf(
            status.message, sizeof(status.message),
            "An editor action could not be queued. Wait for the current operation, then retry (%u dropped).",
            state.dropped_events);
    for (unsigned i = 0; i < 7; ++i)
        status.applied_pose[i] = state.pose[i];
    static std::uint32_t cached_last_event = 0;
    static EditorEvent cached_events[kEditorEventCount]{};
    bool locked = false;
    for (unsigned attempt = 0; attempt < 16; ++attempt) {
        if (!gEventLock.test_and_set(std::memory_order_acquire)) {
            locked = true;
            break;
        }
        YieldProcessor();
    }
    if (locked) {
        status.last_event = gLastEvent;
        std::memcpy(status.events, gEvents, sizeof(gEvents));
        gEventLock.clear(std::memory_order_release);
        cached_last_event = status.last_event;
        std::memcpy(cached_events, status.events, sizeof(cached_events));
    } else {
        status.last_event = cached_last_event;
        std::memcpy(status.events, cached_events, sizeof(cached_events));
    }
    publish_seqlocked(memory + kEditorStatusOffset, status);
}
}
