#pragma once
#include <cstdint>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include "dolly_path.hpp"
#include "dolly_flight.hpp"
#include "dolly_video.hpp"
#include "dolly_protocol.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_anim_timeline.hpp"
#include "dolly_cinema.hpp"
#include "dolly_stage_fx.hpp"
#include "dolly_stage_constraints.hpp"
#include "dolly_camera_cuts.hpp"
#include "dolly_collab_wire.hpp"
#include "dolly_fx_filter_wire.hpp"
#include "dolly_demo_workspace_wire.hpp"
#include "dolly_shot_timing.hpp"
#include "dolly_wave2_wire.hpp"
#include "dolly_hero_portrait.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
namespace dolly {
constexpr std::size_t kEditorConfigOffset = 576;
constexpr std::size_t kEditorStatusOffset = 2 * 1024 * 1024 + 2048;
constexpr std::size_t kEditorInputDiagnosticsOffset = 2 * 1024 * 1024 + 3584;
constexpr std::uint32_t kEditorAbi = 2;
constexpr std::uint32_t kEditorPlaybackStateMask = 3;
constexpr std::uint32_t kEditorPauseAfterCapture = 4;
constexpr std::uint32_t kEditorHeroTakeRecording = 8;
constexpr std::uint32_t kEditorLiftStateShift = 4;
constexpr std::uint32_t kEditorLiftStateMask = 0x70u;
constexpr std::uint32_t kEditorLiftIdle = 0;
constexpr std::uint32_t kEditorLiftSampling = 1;
constexpr std::uint32_t kEditorLiftReady = 2;
constexpr std::uint32_t kEditorLiftOpeningStage = 3;
constexpr std::uint32_t kEditorLiftError = 4;
constexpr std::uint32_t kReplayLiftOpOpenInStage = 10;
constexpr std::uint32_t kReplayLiftOpDismiss = 11;
constexpr std::size_t kEditorBindingCount = 26, kEditorEventCount = 16;
enum class EditorOwner : std::uint32_t {
    Disabled = 0,
    Flight = 1,
    Panel = 2,
    GameUI = 3,
    Console = 4,
    Unfocused = 5,
    ReShade = 6
};
enum class EditorAction : std::uint32_t {
    Capture = 0,
    Replace,
    PlayPause,
    PlayPath,
    Stop,
    PreviousView,
    NextView,
    SeekBack,
    SeekForward,
    Panel,
    GameUI,
    Flight,
    MoveForward,
    MoveBack,
    MoveLeft,
    MoveRight,
    MoveUp,
    MoveDown,
    MoveFast,
    MoveSlow,
    LookLeft,
    LookRight,
    LookUp,
    LookDown,
    RollLeft,
    RollRight,
    Console,
    SetSpeed,
    SelectView,
    SetPlaybackSpeed,
    SetPlaybackRate,
    ReShade,
    StartVideo,
    StopVideo,
    SetVideoFps,
    SetVideoBitrate,
    SetVideoEncoder,
    SetVideoFixedStep,
    SetVideoSpeed,
    DestroyRagdolls,
    SetFraming,
    SetDofEnabled,
    SetDofOverride,
    SetDofRangeNearBlurry,
    SetDofRangeNearCrisp,
    SetDofRangeFarCrisp,
    SetDofRangeFarBlurry,
    SetDofNearBlurry,
    SetDofNearCrisp,
    SetDofFarCrisp,
    SetDofFarBlurry,
    SetDofTilt,
    SetVideoDepth,
    SetVideoDepthExr,
    SetVideoLayerWorld,
    SetVideoLayerPlayers,
    SetVideoLayerEffects,
    ToggleCitadelGlow,
    ToggleHealthbars,
    NearPlayerOpacityFix,
    SetCitadelDofEnabled,
    SetCitadelDofSensorSize,
    SetCitadelDofFocusDistance,
    SetAttachTarget,
    SetAttachPoint,
    SetAttachOffsets,
    SetAttachSmoothing,
    SetAttachHide,
    AttachCycleTarget,
    AttachCyclePoint,
    AttachReset,
    AttachPreview,
    AttachSnap,
    SetAttachBone,
    SetSourceBlend,
    SeekShot,
    StepReplayTicks,
    ResetCameraPath,
    SetVideoSource,
    SetPovDuration,
    SetConfettiEnabled,
    SetConfettiSpawnHeight,
    SetConfettiDespawnOnGround,
    OpenBonePicker,
    CancelBonePicker,
    FinishBonePicker,
    StartGameFollow,
    StopGameFollow,
    SetReplayHud,
    SelectCamera,
    ViewCamera,
    DeleteCamera,
    UndoShot,
    RedoShot,
    CameraPage,
    SetCameraTime,
    SetCameraRoll,
    FramingGrid,
    TakeScreenshot,
    // Object Picker (its own feature/mode). Appended so every existing action ID
    // is unchanged; 99+ are reserved for this feature.
    ObjectPickerOpen,
    ObjectPickerCancel,
    ObjectPlace,
    ObjectSelect,
    ObjectDelete,
    ObjectTransform,
    SaveShot,
    SeekReplayTick,
    ClearCameraPath,
    FocusReplayPlayer,
    PrepareCinematic,
    SetPauseAfterCapture,
    SetCameraPosition,
    SetCameraCurveValue,
    SelectCurveCamera,
    SetCameraPositionTangents,
    PreviewCameraCurveValue,
    PreviewCameraPositionTangents,
    ClearCameraCurvePreview,
    // Live level-view reset. Appended so every existing action ID is unchanged.
    LevelView,
    // Selected authored camera seek; existing replay/shot seek IDs stay fixed.
    SeekCamera,
    SetVideoAeCamera,
    SetVideoUsdCamera,
    SetAttachVerticalAimLock,
    // Blender scene (.blend) export from the in-game Export drawer.
    ExportBlenderScene,
    CancelBlenderScene,
    // Scene drawer: the shot's weather (values follow dolly/weather.py ranges).
    SetWeatherPreset,
    SetWeatherIntensity,
    SetWeatherBuildUp,
    SetWindDirection,
    SetWindSpeed,
    SetWindGusts,
    SetWeatherHeroWakes,
    SetFlakeSize,
    SetPrecipitationDensity,
    SetWeatherCoating,
    SetWeatherHeightCeiling,
    SetWeatherIncludeEffects,
    // Look drawer particles: preset id (dolly/particles.py order) and intensity.
    SetParticlePreset,
    SetParticleIntensity,
    // Scene drawer lens rain: the switch, then amount, drop size, slide, trails, refraction
    // and softness (values follow dolly/weather.py LENS_RANGES).
    SetLensRain,
    SetLensAmount,
    SetLensSize,
    SetLensSlide,
    SetLensTrails,
    SetLensRefraction,
    SetLensSoftness,
    // Scene drawer: footprint tracks in snow, sand, dust and ash (0 or 1).
    SetWeatherHeroTracks,
    // Look drawer: live session-only rendering debug view (index into DEBUG_VIEW_OPTIONS).
    SetDebugView,
    // Scene drawer: live preview weather quality (0 = Standard, 1 = High).
    SetWeatherQuality,
    // Scene sandbox v2 (its own mode and page). Appended after SetWeatherQuality
    // so every existing action ID and binding stays fixed; the names and IDs
    // match docs/internal/SCENE_SANDBOX_WIRE.md and dolly/editor_wire.py.
    SceneSandboxActive,
    SceneSandboxPlaceProp,
    SceneSandboxPlaceLight,
    SceneSandboxSelect,
    SceneSandboxDelete,
    SceneSandboxTransform,
    SceneSandboxSetLightType,
    SceneSandboxSetColor,
    SceneSandboxSetIntensity,
    SceneSandboxSetRadius,
    SceneSandboxSetCone,
    SceneSandboxSetFlags,
    SceneSandboxSetModel,
    SceneSandboxRequestThumbnail,
    SceneSandboxPrewarm,
    // Workflow and polish actions, appended strictly after Prewarm (163) so no
    // earlier id moves. Python owns duplicate/clear/favorite/focus/aim.
    SceneSandboxDuplicate,
    SceneSandboxClearAll,
    SceneSandboxToggleFavorite,
    SceneSandboxFocusCamera,
    SceneSandboxAimFromCamera,
    // Riggable characters (Pose / Rig drawer), appended strictly after 168.
    // Python owns the pose record; see dolly/rig_pose.py.
    SceneSandboxRigControl,
    SceneSandboxRigBone,
    SceneSandboxRigReset,
    // Base pose preset (0 bind, 1 idle), appended strictly after 171.
    SceneSandboxRigPreset,
    // Animation clips (Rig drawer Clips page), appended strictly after 172:
    // set / scrub / clear a character's clip, and Freeze to pose streamed one
    // bone per event and committed by Python as one undo step.
    SceneSandboxRigClip,
    SceneSandboxRigFreeze,
    // Secondary motion settings (Rig drawer Cloth page), appended strictly
    // after 174: enabled / freeze flags and the four amounts.
    SceneSandboxRigCloth,
    // Hands, face and extras (Rig drawer Pose page), appended strictly after
    // 175: one whole group of eight controls (rig::DetailGroup), packed four
    // biased bytes per value, plus a merge flag for slider drags.
    SceneSandboxRigDetail,
    // Limb IK (Rig drawer Pose page and the viewport IK handles), appended
    // strictly after 176: one limb's target, roll and on / off, the pelvis
    // offset, a section reset or one baked bone, plus a merge flag.
    SceneSandboxRigIk,
    // Appearance (Rig drawer Pose page), appended strictly after 177: a
    // character's bodygroups (the 64-bit mesh group mask, or back to the
    // model default) and one hero extra prop spawned onto its bone or
    // removed again, each one undo step.
    SceneSandboxRigMeshGroups,
    SceneSandboxRigProp,
    // Animation timeline (the bottom dock's Anim mode): `value` is a placed
    // index for an add / capture, else the strip or key index; pose[0] is the
    // op (editor_wire.SANDBOX_ANIM_ACTIONS).
    SceneAnimTimeline,
    SceneAnimClip,
    SceneAnimPoseKey,
    SceneAnimMoveKey,
    // Light softness (Scene drawer Light inspector), appended strictly after
    // 183: value = placed index, pose[0] = softness 0..1, keyed like radius;
    // pose[1] = 0 keeps the intensity, else the Soft reflection preset's
    // intensity (0..100) lands in the same Undo step.
    SceneSandboxSetSoftness,
    // Filmmaker pack, appended strictly after 184 (editor_wire.
    // SANDBOX_FILMMAKER_ACTIONS): a one-click Key / Fill / Rim light rig around
    // a character (pose[0] mood 0..2), a left / right pose mirror, and the
    // Pose Library (pose[0] op 0 apply / 1 save / 2 delete, pose[1] pose id).
    SceneSandboxAddThreePointRig,
    SceneSandboxRigMirror,
    SceneSandboxRigPoseLib,
    // Cinematography pack, appended strictly after 187 (editor_wire.
    // CINEMA_ACTIONS). SetFramingGuide: pose[0] aspect matte 0..7, pose[1]
    // opacity 0..100, pose[2] guide bits 0..7 (session state). SetCameraLookAt:
    // value uid (0 off), pose[0] anchor 0..3, pose[1] blend 0..1, pose[2..4]
    // offset. SetDofFocusTarget: value uid (0 manual), pose[0] anchor, pose[1]
    // offset -500..500 in, pose[2] smoothing 0..2 s. SetCameraShake: value
    // preset 0..4, pose[0] intensity 0..3, pose[1] speed 0.25..4, pose[2] seed.
    SetFramingGuide,
    SetCameraLookAt,
    SetDofFocusTarget,
    SetCameraShake,
    // Stage FX, appended strictly after 191 (editor_wire.STAGE_FX_ACTIONS,
    // stage_fx::valid_action). SceneAnimFxAdd: value the vpk_particles.idx row
    // id, pose[0] attach uid (0 world), pose[1] anchor 0..5, pose[2] start,
    // pose[3] length, pose[4..6] the world point or offset. SceneAnimFxEdit:
    // value the cue index, pose[0] op (0 move / trim, 1 delete, 2 retarget).
    SceneAnimFxAdd,
    SceneAnimFxEdit,
    // Prop attachment, appended strictly after 193 (editor_wire.
    // SANDBOX_ATTACH_ACTIONS): `value` packs the prop index, op, parent index
    // and socket / bone target (rig::encode_attach_request); the pose is the
    // prop's new position, angles and scale (bone-local on attach, world on
    // detach). One Undo step either way.
    SceneSandboxAttach,
    // Multi-camera cut switcher, appended strictly after 194 (editor_wire.
    // CAMERA_CUT_ACTIONS, camera_cuts::valid_action). SceneAnimCamera: value
    // the camera id, pose[0] op (0 edit it, 1 add the next camera, 2 delete
    // it). SceneAnimCut: pose[0] op (0 add a cut of camera `value` at pose[1]
    // for pose[2] s, 1 move / trim cut `value`, 2 switch it to camera pose[1],
    // 3 split it at pose[1], 4 delete it, 5 blend it in over pose[1] s with
    // ease pose[2]). Each one Undo step.
    SceneAnimCamera,
    SceneAnimCut,
    // Stage settings, appended strictly after 196 (editor_wire.
    // STAGE_SETTING_ACTIONS). SetStageMapEvents: value 1 pauses the live
    // map's events (the default), 0 resumes them; no pose. Stage sessions
    // only: a Replay session never sends or applies it.
    SetStageMapEvents,
    // Stage export, appended strictly after 197 (editor_wire.
    // STAGE_EXPORT_ACTIONS). SetVideoSfxRef: value 1 writes the reference
    // SFX .wav (and its cue sheet) beside a Stage take, 0 skips it; no pose.
    // Published back as camera_export_flags bit 2.
    SetVideoSfxRef,
    // Sky and fog (Scene drawer Weather page), appended strictly after 198
    // (editor_wire.ATMOSPHERE_ACTIONS, atmosphere::valid_panel_value). SetFogColor:
    // value 0, pose[0..2] the colour (0..1), pose[3] 1 merges a picker drag.
    // SetFogOpacity / SetFogStart / SetFogEnd / SetSkyYaw / SetSkyExposure: value the
    // new value. SetSky: value the sky choice (dolly/skybox.py SKY_IDS order).
    // ResetAtmosphere: value 0 resets the fog layer, 1 the sky. Each one Undo step;
    // a slider drag merges into one.
    SetFogColor,
    SetFogOpacity,
    SetFogStart,
    SetFogEnd,
    SetSky,
    SetSkyYaw,
    SetSkyExposure,
    ResetAtmosphere,
    // Camera key ease (the Curves dock's Camera Ease bar, F9 and gold Bezier
    // handles), appended strictly after 206 (editor_wire.CAMERA_EASE_ACTIONS):
    // value the full-shot key index (a key with an outgoing segment), pose[0]
    // the list revision, pose[1] 0, pose[2] the ease word (dolly_path.hpp
    // kCameraEase*: 0 clears, 0x40000000 | preset, or a Bezier word), pose[3]
    // the key's time, pose[4..5] the shot session. One Undo step.
    SetCameraEase,
    // Anim timeline clipboard (Ctrl+C / Ctrl+V / Ctrl+D in the Anim dock),
    // appended strictly after 207 (editor_wire.ANIM_CLIPBOARD_ACTIONS): value
    // the op (kAnimClipBegin .. kAnimClipDuplicate); stage: pose[0] kind (1
    // clip, 2 pose, 3 move, 5 FX, 8 cut), pose[1] first index (a multiple of
    // kAnimClipChunk), pose[2..6] 48-bit index masks; paste / duplicate:
    // pose[0] the playhead. Paste and duplicate are each one Undo step.
    SceneAnimClipboard,
    // Weather surface extras (the Scene drawer's Lens and Weather sections),
    // appended strictly after 208 (editor_wire.SURFACE_ACTIONS): value 0..1, no
    // pose. The lens Motion reaction and the env pass's Wet ground; both ride in
    // the lens rain block's ABI 2 extras.
    SetLensMotionReaction,
    SetWetGround,
    // Browse FX favorites, appended strictly after 210 (editor_wire.
    // STAGE_FX_FAVORITE_ACTIONS): value the vpk_particles.idx row id, no pose.
    // The desktop toggles the effect's star in user_fx_favorites.json and
    // rewrites the index (a user setting, not an Undo step).
    SceneAnimFxFavorite,
    // Placed object rename, appended strictly after 211 (editor_wire.
    // SANDBOX_RENAME_ACTIONS): value = placed object index (0..63),
    // pose[0..5] = six uint32 words from camera_cuts::encode_name (up to 23
    // UTF-8 bytes), pose[6] = 0. One Undo step; persisted in Project.objects.
    SceneSandboxRename,
    // Anim timeline audio (the Anim dock's M menu, M / Shift+M keys and the
    // transport), appended strictly after 212 (editor_wire.ANIM_AUDIO_ACTIONS):
    // value 0, pose[0] the op (kAnimAudioImport .. kAnimAudioPlayback):
    // import (the desktop file picker), add a marker at pose[1] s, remove
    // marker int(pose[1]), toggle Snap to beats, auto-detect beats, set gain
    // pose[1] dB, toggle Mute, toggle Include in MP4 export, clear the audio,
    // and live playback sync (pose[1] playing 0 / 1, pose[2] the playhead,
    // pose[3..4] the loop start / end), move marker int(pose[1]) to pose[2] s
    // and rename marker int(pose[1]) (pose[2..5] four exact 48-bit chunks of
    // six UTF-8 bytes each, little-endian, NUL-padded). Ops 1..8, 10 and 11
    // are each one Undo step.
    SceneAnimAudio,
    // The Rig drawer's Face Cap button: value 0, no pose. The desktop opens
    // (or lifts) its Face Capture window.
    SceneOpenFaceCapture,
    // Scene appearance extra (Scene drawer), appended strictly after 214:
    // value 0, no pose; published back as bit 4 of scene_appearance_flags.
    ToggleNoPopIn,
    // Atmosphere extras (Scene drawer Weather page), appended strictly after 215
    // (editor_wire.ATMOSPHERE_EXTRA_ACTIONS): SetFogClearIndoors (value 0/1, no pose)
    // and SetSkyTint (value 0, pose[0..2] RGB 0..1, pose[3] merge flag).
    SetFogClearIndoors,
    SetSkyTint,
    // Stage Collab (the Collab modal, tool strip pill, viewport soft-lock
    // drags), appended strictly after 217 (editor_wire.COLLAB_ACTIONS):
    // pose[0] the op (kCollabOpOpenDesktop .. kCollabOpDragLock), `value` and
    // pose[1..3] its arguments (editor_wire.COLLAB_OPS).
    CollabCommand,
    // Wave 1 closeout actions, appended strictly after 218
    // (editor_wire.EXPOSURE_AND_PLATE_ACTIONS):
    //   219 ToggleAutoExposureLock: value 0, no pose (scene_appearance_flags bit 5).
    //   220 SetExposurePin: value 0 (auto) or 0.1..4.0 (scene_appearance_flags bit 6).
    //   221 SetVideoCleanWorldPlate: value 0|1 (camera_export_flags bit 3).
    //   222 SetVideoLayerSky: value 0|1 (camera_export_flags bit 4).
    ToggleAutoExposureLock,
    SetExposurePin,
    SetVideoCleanWorldPlate,
    SetVideoLayerSky,
    // Post-FX (B-14, the Look drawer), appended strictly after 222
    // (editor_wire.POST_FX_ACTIONS); each edit is one Undo step:
    //   223 SetPostFxToggle: value effect (0 LUT, 1 halation, 2 flare, 3 grain,
    //       4 vignette, 5 warp auto-zoom), pose[0] 0 | 1.
    //   224 SetPostFxScalar: value parameter 0..14 (post_fx::Param), pose[0]
    //       the value inside post_fx::kRanges.
    //   225 SetPostFxWarpMode: value 0 off | 1 fisheye | 2 panini, no pose.
    //   226 SetPostFxLutPreset: value 0..4 built-in | 5 custom, no pose.
    //   227 BrowsePostFxLut: value 0, no pose; the desktop opens a .cube picker.
    //   228 ResetPostFx: value 0, no pose; every Post-FX setting to its default.
    SetPostFxToggle,
    SetPostFxScalar,
    SetPostFxWarpMode,
    SetPostFxLutPreset,
    BrowsePostFxLut,
    ResetPostFx,
    // Live FX filter (B-11, the Replay FX drawer and the Stage FX filter card),
    // appended strictly after 228 (editor_wire.FX_FILTER_ACTIONS). A system is
    // named by its 64-bit resource id in two exact 32-bit halves, so a row that
    // moved between frames never mutes the wrong one:
    //   229 SetFxHidden: value the row index, pose[0] 0 | 1, pose[1] hash_lo,
    //       pose[2] hash_hi.
    //   230 SetFxSolo: value 0 clear | 1 set, pose[0] hash_lo, pose[1] hash_hi
    //       (no pose to clear).
    //   231 SetFxHideAll: value 0 | 1, no pose; also journals r_drawparticles.
    //   232 ResetFxFilter: value 0, no pose; every hide, the solo and Hide all off.
    SetFxHidden,
    SetFxSolo,
    SetFxHideAll,
    ResetFxFilter,
    // Replay loop region and bookmarks (B-12, the Kara transport, Quick Search
    // and the Export drawer), appended strictly after 232
    // (editor_wire.EXTRA_ACTIONS). Replay only; a Stage refuses all nine.
    //   233 SetLoopIn / 234 SetLoopOut: value the tick, or -1 to clear the point.
    //   235 ToggleLoopRegion: value 0 off | 1 on | 2 toggle.
    //   236 ClearLoopRegion: value 0 (In, Out and the toggle).
    //   237 SetLoopRange: value 0, pose[0] in, pose[1] out (one bracket-drag
    //       commit, at least 16 ticks apart).
    //   238 SetDemoMarker: value the tick, pose[0] colour 0..7, pose[1..6] the
    //       label (demo_workspace_wire::pack_label_pose; all zero = auto label).
    //   239 RemoveDemoMarker: value the tick.
    //   240 SetExportLoopRange: value 0 | 1 ("Use In/Out range", session only).
    //   241 DismissDemoResume: value 0 (drops the Resume offer).
    // Jumping to a bookmark or taking the Resume offer is SeekReplayTick
    // (followed by DismissDemoResume for the chip).
    SetLoopIn,
    SetLoopOut,
    ToggleLoopRegion,
    ClearLoopRegion,
    SetLoopRange,
    SetDemoMarker,
    RemoveDemoMarker,
    SetExportLoopRange,
    DismissDemoResume,
    // Speed curve keys (dolly/speed_curve.py), appended strictly after 241
    // (editor_wire.SPEED_ACTIONS). pose[0] = op: 0 add a key at pose[1] s
    // (pose[2] = speed, or 0 for the curve's value there; pose[3] = ease 0
    // linear / 1 smooth / 2 step); 1 move key `value` to pose[1] s, pose[2] x
    // (pose[6] = 1 merges a drag); 2 set key `value`'s ease to pose[1]; 3
    // delete key `value`; 4 reset to a constant 1.0x. Each one Undo step.
    SceneAnimSpeed,
    // Export motion blur (B-18), appended strictly after 242
    // (editor_wire.SHUTTER_ACTIONS). No pose; neither changes Fixed-step export.
    //   243 SetVideoShutterSamples: value 1 (Off), 4, 8, 16 or 32.
    //   244 SetVideoShutterAngle: value 90, 180 or 360.
    SetVideoShutterSamples,
    SetVideoShutterAngle,
    // Camera-preview PiP (B-16), appended strictly after 244
    // (editor_wire.PIP_ACTIONS). One undoable in-PiP aim / FOV edit of camera
    // `value` (0..7): pose[0] op 0 edit key pose[1] (pose[6] its time), op 1
    // insert a key at pose[1] s first (pose[6] 0); pose[2] dpitch, pose[3]
    // dyaw (degrees), pose[4] framing factor (0 unchanged, else 0.25..4),
    // pose[5] merge token (0 one step; a wheel burst shares one token).
    // camera_pip::valid_pip_camera_edit checks the payload.
    PipCameraEdit,
    // Animated Replay-to-Stage span lift (L2-02 + L4-08), appended strictly
    // after 245 (editor_wire.REPLAY_LIFT_ACTIONS). Replay only:
    //   246 ReplayLiftToStage: value = hero filter (0 Near camera, 1 Selected,
    //       2 All); pose[0] start_tick (0 = auto), pose[1] end_tick (0 = auto),
    //       pose[2] selected_handle (0 = auto).
    ReplayLiftToStage,
    // Parametric physical camera rig compilation (L3-19), appended strictly
    // after 246 (editor_wire.CAMERA_RIG_ACTIONS): value 0 (current view or
    // active Look-At target); pose[0] rig type (1 Rail, 2 Crane, 3 Orbit,
    // 4 Tripod), pose[1] ease (0 Linear, 1 Ease in-out, 2 Ease in, 3 Ease out),
    // pose[2] duration (s), pose[3] radius/length/boom, pose[4] sweep (deg),
    // pose[5] lift Z, pose[6] samples (0 = auto).
    ApplyCameraRig,
    // Keyframable Stage constraints & 1-click prop hand-off (L2-07 / DLYCON01),
    // appended strictly after 247 (editor_wire.STAGE_CONSTRAINT_ACTIONS):
    // value = slave object index (0..63) for Add/Handoff/Bake, or constraint id
    // (>=1) for SetInfluence/ToggleMute/Remove; pose[0] op (kConstraintOp*).
    SceneStageConstraint,
    // Live Play-Hero take recorder (L2-13), appended strictly after 248
    // (editor_wire.HERO_TAKE_ACTIONS). Stage only: value = actor index (0..63),
    // pose[0] op (0 start, 1 stop & bake, 2 cancel).
    SceneHeroTake,
    // Deterministic ragdoll pose settle capture (L2-14), appended strictly
    // after 249 (editor_wire.RAGDOLL_SETTLE_ACTIONS). Stage only: value = actor
    // index (0..63), pose[0] preset (0 drop, 1 forward, 2 back, 3 left, 4 right),
    // pose[1] impulse strength (0..1200 u/s).
    SceneRagdollSettle,
    // Wave 2 Post-FX & Viewfinder controls (L3-16 God Rays + L3-04 Focus Peaking
    // & Zebras), appended strictly after 250 (editor_wire.WAVE2_ACTIONS).
    SetWave2PostFx,
    // Wave 2 Camera Guard, Near/Far Clip, Time Domain & Modifier Stack (XG-L3-04,
    // XG-L1-01, XG-L3-01), appended strictly after 251.
    SetWave2Camera,
    // Direct 3D viewport camera spline node drag commit (XG-L1-02): value =
    // keyframe index, pose[0..6] = x, y, z, pitch, yaw, roll, fov.
    MoveSplineNode,
    // Keyframable ReShade Uniform Curves (XG-L3-03): pin/key/remove uniform.
    SetShaderCurve,
    // Attach-Camera config on a multi-cam ShotCamera slot (L1-08 / DLYCUT02).
    SetCutAttach,
    // Pose Library v2 partial-mask apply & thumbnail save (L2-09).
    ScenePoseLibraryV2
};
static_assert(static_cast<std::uint32_t>(EditorAction::SetCameraEase) == 207 &&
                  static_cast<std::uint32_t>(EditorAction::SceneAnimClipboard) == 208,
              "Stable camera ease and Anim clipboard action IDs");
constexpr std::uint32_t kAnimClipBegin = 0, kAnimClipStage = 1, kAnimClipCopy = 2,
                        kAnimClipPaste = 3, kAnimClipDuplicate = 4, kAnimClipBatchEasing = 5,
                        kAnimClipReverse = 6, kAnimClipSpaceEven = 7, kAnimClipScale = 8,
                        kAnimClipPasteToTarget = 9;
constexpr std::uint32_t kAnimClipMaskBits = 48, kAnimClipChunk = 5 * kAnimClipMaskBits;
static_assert(static_cast<std::uint32_t>(EditorAction::SeekCamera) == 119,
              "Stable selected-camera seek action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::LevelView)==118,
              "Stable level-view action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::PreviewCameraCurveValue)==115 &&
              static_cast<std::uint32_t>(EditorAction::PreviewCameraPositionTangents)==116 &&
              static_cast<std::uint32_t>(EditorAction::ClearCameraCurvePreview)==117,
              "Stable render-only curve preview action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SetCameraPositionTangents) == 114,
              "Stable XYZ arrival/departure action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetCameraCurveValue) == 112 &&
              static_cast<std::uint32_t>(EditorAction::SelectCurveCamera) == 113,
              "Stable unified curve action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SetCameraPosition) == 111,
              "Stable XYZ value-graph action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetPauseAfterCapture) == 110,
              "Stable pause-after-capture preference action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetVideoAeCamera) == 120,
              "Stable After Effects camera export action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetVideoUsdCamera) == 121,
              "Stable USD camera export action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetAttachVerticalAimLock) == 122,
              "Stable per-camera vertical aim lock action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::ExportBlenderScene) == 123 &&
                  static_cast<std::uint32_t>(EditorAction::CancelBlenderScene) == 124,
              "Stable Blender scene export action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SetWeatherPreset) == 125 &&
                  static_cast<std::uint32_t>(EditorAction::SetWeatherIncludeEffects) == 136,
              "Stable Scene weather action IDs");
// The newest appended action; editor_enqueue rejects any ID above it.
static_assert(static_cast<std::uint32_t>(EditorAction::SetParticlePreset) == 137 &&
                  static_cast<std::uint32_t>(EditorAction::SetParticleIntensity) == 138,
              "Stable particle preset action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SetLensRain) == 139 &&
                  static_cast<std::uint32_t>(EditorAction::SetLensSoftness) == 145,
              "Stable Scene lens rain action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SetWeatherHeroTracks) == 146,
              "Stable Scene hero tracks action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetDebugView) == 147,
              "Stable Look debug view action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetWeatherQuality) == 148,
              "Stable Scene weather quality action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneSandboxActive) == 149 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxPlaceProp) == 150 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxPlaceLight) == 151 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxDelete) == 153 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxTransform) == 154 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxSetModel) == 161,
              "Stable Scene sandbox action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneSandboxPrewarm) == 163 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxDuplicate) == 164 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxClearAll) == 165 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxToggleFavorite) == 166 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxFocusCamera) == 167 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxAimFromCamera) == 168,
              "Stable Scene sandbox workflow action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneSandboxRigControl) == 169 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxRigBone) == 170 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxRigReset) == 171,
              "Stable Scene sandbox rig action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneSandboxRigPreset) == 172,
              "Stable Scene sandbox rig preset action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneSandboxRigClip) == 173 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxRigFreeze) == 174,
              "Stable Scene sandbox clip action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneSandboxRigCloth) == 175,
              "Stable Scene sandbox cloth action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneSandboxRigDetail) == 176,
              "Stable Scene sandbox hands / face / extras action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneSandboxRigIk) == 177,
              "Stable Scene sandbox limb IK action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneSandboxRigMeshGroups) == 178 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxRigProp) == 179,
              "Stable Scene sandbox appearance action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneAnimTimeline) == 180 &&
                  static_cast<std::uint32_t>(EditorAction::SceneAnimClip) == 181 &&
                  static_cast<std::uint32_t>(EditorAction::SceneAnimPoseKey) == 182 &&
                  static_cast<std::uint32_t>(EditorAction::SceneAnimMoveKey) == 183,
              "Stable animation timeline action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneSandboxSetSoftness) == 184,
              "Stable light softness action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneSandboxAddThreePointRig) == 185 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxRigMirror) == 186 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxRigPoseLib) == 187,
              "Stable filmmaker pack action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SetFramingGuide) == 188 &&
                  static_cast<std::uint32_t>(EditorAction::SetCameraLookAt) == 189 &&
                  static_cast<std::uint32_t>(EditorAction::SetDofFocusTarget) == 190 &&
                  static_cast<std::uint32_t>(EditorAction::SetCameraShake) == 191,
              "Stable cinematography action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneAnimFxAdd) == 192 &&
                  static_cast<std::uint32_t>(EditorAction::SceneAnimFxEdit) == 193,
              "Stable Stage FX action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneSandboxAttach) == 194,
              "Stable prop attachment action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneAnimCamera) == 195 &&
                  static_cast<std::uint32_t>(EditorAction::SceneAnimCut) == 196,
              "Stable camera cut switcher action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SetStageMapEvents) == 197,
              "Stable Stage settings action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetVideoSfxRef) == 198,
              "Stable Stage export action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetFogColor) == 199 &&
                  static_cast<std::uint32_t>(EditorAction::SetFogOpacity) == 200 &&
                  static_cast<std::uint32_t>(EditorAction::SetFogStart) == 201 &&
                  static_cast<std::uint32_t>(EditorAction::SetFogEnd) == 202 &&
                  static_cast<std::uint32_t>(EditorAction::SetSky) == 203 &&
                  static_cast<std::uint32_t>(EditorAction::SetSkyYaw) == 204 &&
                  static_cast<std::uint32_t>(EditorAction::SetSkyExposure) == 205 &&
                  static_cast<std::uint32_t>(EditorAction::ResetAtmosphere) == 206,
              "Stable sky and fog action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SetLensMotionReaction) == 209 &&
                  static_cast<std::uint32_t>(EditorAction::SetWetGround) == 210,
              "Stable weather surface extras action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneAnimFxFavorite) == 211,
              "Stable Browse FX favorite action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneSandboxRename) == 212,
              "Stable Scene sandbox rename action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneAnimAudio) == 213 &&
                  static_cast<std::uint32_t>(EditorAction::SceneOpenFaceCapture) == 214 &&
                  static_cast<std::uint32_t>(EditorAction::ToggleNoPopIn) == 215 &&
                  static_cast<std::uint32_t>(EditorAction::SetFogClearIndoors) == 216 &&
                  static_cast<std::uint32_t>(EditorAction::SetSkyTint) == 217,
              "Stable Anim audio, Face Capture, no-pop-in and atmosphere extra action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::CollabCommand) == 218,
              "Stable Stage Collab command action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetPostFxToggle) == 223 &&
                  static_cast<std::uint32_t>(EditorAction::ResetPostFx) == 228,
              "Stable Post-FX action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SetFxHidden) == 229 &&
                  static_cast<std::uint32_t>(EditorAction::ResetFxFilter) == 232,
              "Stable FX filter action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SetLoopIn) == 233 &&
                  static_cast<std::uint32_t>(EditorAction::SetLoopOut) == 234 &&
                  static_cast<std::uint32_t>(EditorAction::ToggleLoopRegion) == 235 &&
                  static_cast<std::uint32_t>(EditorAction::ClearLoopRegion) == 236 &&
                  static_cast<std::uint32_t>(EditorAction::SetLoopRange) == 237 &&
                  static_cast<std::uint32_t>(EditorAction::SetDemoMarker) == 238 &&
                  static_cast<std::uint32_t>(EditorAction::RemoveDemoMarker) == 239 &&
                  static_cast<std::uint32_t>(EditorAction::SetExportLoopRange) == 240 &&
                  static_cast<std::uint32_t>(EditorAction::DismissDemoResume) == 241,
              "Stable demo loop action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SceneAnimSpeed) == 242,
              "Speed curve action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetVideoShutterSamples) == 243 &&
                  static_cast<std::uint32_t>(EditorAction::SetVideoShutterAngle) == 244,
              "Stable motion blur action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::PipCameraEdit) == 245,
              "Camera PiP edit action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::ReplayLiftToStage) == 246,
              "Stable replay-to-stage span lift action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::ApplyCameraRig) == 247 &&
                  static_cast<std::uint32_t>(EditorAction::SceneStageConstraint) == 248 &&
                  static_cast<std::uint32_t>(EditorAction::SceneHeroTake) == 249 &&
                  static_cast<std::uint32_t>(EditorAction::SceneRagdollSettle) == 250 &&
                  static_cast<std::uint32_t>(EditorAction::SetWave2PostFx) == 251 &&
                  static_cast<std::uint32_t>(EditorAction::SetWave2Camera) == 252 &&
                  static_cast<std::uint32_t>(EditorAction::MoveSplineNode) == 253 &&
                  static_cast<std::uint32_t>(EditorAction::SetShaderCurve) == 254 &&
                  static_cast<std::uint32_t>(EditorAction::SetCutAttach) == 255 &&
                  static_cast<std::uint32_t>(EditorAction::ScenePoseLibraryV2) == 256,
              "Stable Wave 1 and Wave 2 editor action IDs");
constexpr EditorAction kEditorActionLast = EditorAction::ScenePoseLibraryV2;
static_assert(static_cast<std::uint32_t>(kEditorActionLast) == 256, "Last editor action ID");
// SceneStageConstraint ops (pose[0]); editor_wire.STAGE_CONSTRAINT_OPS.
constexpr std::uint32_t kConstraintOpAdd = 0, kConstraintOpHandoff = 1,
                        kConstraintOpSetInfluence = 2, kConstraintOpToggleMute = 3,
                        kConstraintOpRemove = 4, kConstraintOpBake = 5,
                        kConstraintOpCount = 6;
// SceneHeroTake ops (pose[0]); editor_wire.HERO_TAKE_OPS.
constexpr std::uint32_t kHeroTakeOpStart = 0, kHeroTakeOpStopBake = 1,
                        kHeroTakeOpCancel = 2, kHeroTakeOpCount = 3;
// SceneRagdollSettle presets (pose[0]); editor_wire.RAGDOLL_PRESETS.
constexpr std::uint32_t kRagdollPresetCount = 5;
// CollabCommand ops (pose[0]); editor_wire.COLLAB_OPS:
//   kCollabOpOpenDesktop  the desktop Collab dialog (relay URL, name, passcode)
//   kCollabOpHost         value 0 Relay | 1 LAN, pose[1] default role 0 Viewer | 1 Editor
//   kCollabOpJoin         value 0 Relay | 1 LAN, pose[1..4] encode_room_code_chunks
//   kCollabOpLeave, kCollabOpCopyCode, kCollabOpSummonAll: no arguments
//   kCollabOpJumpPeer     value peer id
//   kCollabOpFollowPeer   value peer id (0 stops following)
//   kCollabOpSetRole      value peer id, pose[1] 0 Viewer | 1 Editor (Host only)
//   kCollabOpWorkshop     value default role 0 | 1, pose[1] apply to existing 0 | 1
//   kCollabOpKickPeer     value peer id (Host only)
//   kCollabOpDragLock     value uid, pose[1] 1 acquire | 0 release
//   kCollabOpCopyPeerTimeline  value peer id (its Anim timeline replaces mine)
//   kCollabOpPushTimelineAll   no arguments (Host: my timeline to every peer)
//   kCollabOpSetDisplayName    value 0 custom | 1 Steam name, pose[1..4]
//                              encode_collab_code_chunks (custom: 1..24 bytes)
//   kCollabOpSetPasscode       pose[1..4] encode_collab_code_chunks (empty clears)
//   kCollabOpSetTimelineMirror value 0 | 1 (mirror the followed peer's timeline)
//   kCollabOpSetLocalPlayback  value 0 paused | 1 playing, pose[1] playhead s,
//                              pose[2] loop 0 | 1, pose[3] duration s (0 .. 86400)
// Every argument slot an op does not use stays 0.
constexpr unsigned kCollabOpOpenDesktop = 0, kCollabOpHost = 1, kCollabOpJoin = 2,
                   kCollabOpLeave = 3, kCollabOpCopyCode = 4, kCollabOpJumpPeer = 5,
                   kCollabOpFollowPeer = 6, kCollabOpSetRole = 7, kCollabOpWorkshop = 8,
                   kCollabOpKickPeer = 9, kCollabOpSummonAll = 10, kCollabOpDragLock = 11,
                   kCollabOpCopyPeerTimeline = 12, kCollabOpPushTimelineAll = 13,
                   kCollabOpSetDisplayName = 14, kCollabOpSetPasscode = 15,
                   kCollabOpSetTimelineMirror = 16, kCollabOpSetLocalPlayback = 17;
constexpr unsigned kCollabOpLast = kCollabOpSetLocalPlayback;
constexpr unsigned kCollabOpCount = kCollabOpLast + 1;
static_assert(kCollabOpLast == 17, "Locked with dolly/editor_wire.py COLLAB_OPS");
// A CollabCommand the bridge forwards: a known op, an integral 32-bit value
// and finite, op-shaped arguments.
inline bool valid_collab_command(double value, const CameraPose& pose) noexcept {
    for (double v : pose)
        if (!std::isfinite(v))
            return false;
    if (!std::isfinite(value) || value < 0 || value > 4294967295.0 || value != std::floor(value))
        return false;
    const double op = pose[0];
    if (op < 0 || op >= double(kCollabOpCount) || op != std::floor(op))
        return false;
    auto flag = [](double v) { return v == 0 || v == 1; };
    // pose[first..6] all zero.
    auto zero_from = [&](std::size_t first) {
        for (std::size_t i = first; i < pose.size(); ++i)
            if (pose[i] != 0)
                return false;
        return true;
    };
    auto seconds = [](double v) { return v >= 0 && v <= double(kCollabTimelineMaxSeconds); };
    switch (unsigned(op)) {
    case kCollabOpHost:
        return flag(value) && flag(pose[1]);
    case kCollabOpJoin: {
        if (!flag(value))
            return false;
        char code[kCollabCodeMaxBytes + 1]{};
        return pose[5] == 0 && pose[6] == 0 &&
               decode_room_code_chunks(&pose[1], code, sizeof(code)) && code[0] != 0;
    }
    case kCollabOpFollowPeer:
        return true;
    case kCollabOpSetRole:
        return value != 0 && flag(pose[1]);
    case kCollabOpWorkshop:
        return flag(value) && flag(pose[1]);
    case kCollabOpJumpPeer:
    case kCollabOpKickPeer:
        return value != 0;
    case kCollabOpDragLock:
        return value != 0 && flag(pose[1]);
    case kCollabOpCopyPeerTimeline:
        return value != 0 && zero_from(1);
    case kCollabOpPushTimelineAll:
        return value == 0 && zero_from(1);
    case kCollabOpSetDisplayName:
    case kCollabOpSetPasscode: {
        const bool name = unsigned(op) == kCollabOpSetDisplayName;
        if (name ? !flag(value) : value != 0)
            return false;
        char text[kCollabCodeMaxBytes + 1]{};
        if (!zero_from(5) || !decode_collab_code_chunks(&pose[1], text, sizeof(text)))
            return false;
        // A custom name needs text; Use Steam name and a cleared passcode carry none.
        return !name || (value == 0 ? text[0] != 0 : text[0] == 0);
    }
    case kCollabOpSetTimelineMirror:
        return flag(value) && zero_from(1);
    case kCollabOpSetLocalPlayback:
        return flag(value) && seconds(pose[1]) && flag(pose[2]) && seconds(pose[3]) &&
               flag(pose[4]) && zero_from(5);
    default:
        return value == 0;
    }
}
// SceneAnimAudio ops (pose[0]); editor_wire.ANIM_AUDIO_OPS.
constexpr unsigned kAnimAudioImport = 0, kAnimAudioAddMarker = 1, kAnimAudioRemoveMarker = 2,
                   kAnimAudioToggleSnap = 3, kAnimAudioDetectBeats = 4, kAnimAudioSetGain = 5,
                   kAnimAudioToggleMute = 6, kAnimAudioToggleExport = 7, kAnimAudioClear = 8,
                   kAnimAudioPlayback = 9, kAnimAudioMoveMarker = 10,
                   kAnimAudioRenameMarker = 11, kAnimAudioToggleBusMute = 12,
                   kAnimAudioToggleBusSolo = 13, kAnimAudioCycleDuck = 14,
                   kAnimAudioToggleStems = 15, kAnimAudioScanSounds = 16,
                   kAnimAudioDropSound = 17, kAnimAudioDropConvo = 18,
                   kAnimAudioAuditionSound = 19, kAnimAudioRemoveClip = 20,
                   kAnimAudioMoveClip = 21;
// kAnimAudioRenameMarker: the label as four 48-bit chunks (6 bytes each, 24
// bytes NUL-padded; DLYAUD01 keeps at most 23 so the label stays terminated).
constexpr unsigned kAnimAudioRenameChunks = 4, kAnimAudioRenameChunkBytes = 6;
constexpr double kAnimAudioRenameChunkLimit = 281474976710656.0;  // 2^48
// Packs a marker label for kAnimAudioRenameMarker: leading / trailing spaces
// trimmed, 1..23 UTF-8 bytes (no control bytes, no cut sequence), each 6-byte
// slot as an exact little-endian 48-bit integer. False leaves `chunks` zero.
inline bool anim_marker_label_chunks(const char* label, double* chunks) noexcept {
    constexpr std::size_t kMax = kAnimAudioRenameChunks * kAnimAudioRenameChunkBytes - 1;
    for (unsigned k = 0; k < kAnimAudioRenameChunks; ++k)
        chunks[k] = 0.0;
    if (!label)
        return false;
    std::size_t length = std::strlen(label);
    while (length && *label == ' ') {
        ++label;
        --length;
    }
    while (length && label[length - 1] == ' ')
        --length;
    if (!length || length > kMax)
        return false;
    unsigned char bytes[kAnimAudioRenameChunks * kAnimAudioRenameChunkBytes]{};
    for (std::size_t i = 0; i < length; ++i) {
        bytes[i] = static_cast<unsigned char>(label[i]);
        if (bytes[i] < 0x20 || bytes[i] == 0x7F)
            return false;
    }
    // The last character must be complete (a UTF-8 lead byte announces its
    // continuation bytes).
    for (std::size_t i = 0; i < length;) {
        const unsigned char c = bytes[i];
        const std::size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3
                              : (c >> 3) == 0x1E ? 4 : 0;
        if (!n || i + n > length)
            return false;
        for (std::size_t j = 1; j < n; ++j)
            if ((bytes[i + j] & 0xC0) != 0x80)
                return false;
        i += n;
    }
    for (unsigned k = 0; k < kAnimAudioRenameChunks; ++k) {
        std::uint64_t chunk = 0;
        for (unsigned b = 0; b < kAnimAudioRenameChunkBytes; ++b)
            chunk |= std::uint64_t(bytes[k * kAnimAudioRenameChunkBytes + b]) << (8 * b);
        chunks[k] = double(chunk);
    }
    return true;
}
constexpr double kAnimAudioGainMin = -36.0, kAnimAudioGainMax = 12.0;
constexpr double kAnimAudioTimeLimit = 4200.0;
// The SceneAnimAudio request's pose (finite values, an integer op in range,
// times inside the shot limit, the gain inside its range).
inline bool anim_audio_valid_request(double value, const double* pose) noexcept {
    if (value != 0.0 || !pose)
        return false;
    const bool rename = pose[0] == double(kAnimAudioRenameMarker);
    for (int i = 0; i < 7; ++i) {
        if (!(pose[i] == pose[i]))
            return false;
        // The rename chunks are exact integers below 2^48, checked below.
        if (rename && i >= 2 && i < 2 + int(kAnimAudioRenameChunks))
            continue;
        if (pose[i] > 1.0e9 || pose[i] < -1.0e9)
            return false;
    }
    const double op = pose[0];
    if (op < 0 || op > kAnimAudioMoveClip || op != double(unsigned(op)))
        return false;
    switch (unsigned(op)) {
    case kAnimAudioMoveMarker:
        return pose[1] >= 0 && pose[1] < 64 && pose[1] == double(unsigned(pose[1])) &&
               pose[2] >= 0 && pose[2] <= kAnimAudioTimeLimit;
    case kAnimAudioRenameMarker:
        if (!(pose[1] >= 0 && pose[1] < 64 && pose[1] == double(unsigned(pose[1]))))
            return false;
        for (unsigned k = 0; k < kAnimAudioRenameChunks; ++k) {
            const double chunk = pose[2 + k];
            if (!(chunk >= 0 && chunk < kAnimAudioRenameChunkLimit) ||
                chunk != double(std::uint64_t(chunk)))
                return false;
        }
        return true;
    case kAnimAudioAddMarker:
        return pose[1] >= 0 && pose[1] <= kAnimAudioTimeLimit;
    case kAnimAudioRemoveMarker:
        return pose[1] >= 0 && pose[1] < 64 && pose[1] == double(unsigned(pose[1]));
    case kAnimAudioSetGain:
        return pose[1] >= kAnimAudioGainMin && pose[1] <= kAnimAudioGainMax;
    case kAnimAudioPlayback:
        return (pose[1] == 0 || pose[1] == 1) && pose[2] >= 0 && pose[2] <= kAnimAudioTimeLimit &&
               pose[3] >= 0 && pose[3] <= kAnimAudioTimeLimit && pose[4] >= 0 &&
               pose[4] <= kAnimAudioTimeLimit;
    case kAnimAudioToggleBusMute:
    case kAnimAudioToggleBusSolo:
        return (pose[1] == 0 || pose[1] == 1 || pose[1] == 2);
    case kAnimAudioCycleDuck:
        return (pose[1] == 0 || pose[1] == 1);
    case kAnimAudioDropSound:
        return pose[1] >= 0 && pose[1] < 1000000 && pose[1] == double(unsigned(pose[1])) &&
               pose[2] >= 0 && pose[2] <= kAnimAudioTimeLimit &&
               (pose[3] == 0 || pose[3] == 1 || pose[3] == 2);
    case kAnimAudioDropConvo:
        return pose[1] >= 0 && pose[1] < 100000 && pose[1] == double(unsigned(pose[1])) &&
               pose[2] >= 0 && pose[2] <= kAnimAudioTimeLimit &&
               pose[3] >= 0 && pose[3] <= 5.0;
    case kAnimAudioAuditionSound:
        return pose[1] >= -1 && pose[1] < 1000000 && pose[1] == double(int(pose[1])) &&
               pose[2] >= -1 && pose[2] < 100000 && pose[2] == double(int(pose[2]));
    case kAnimAudioRemoveClip:
        return pose[1] >= 1 && pose[1] <= 65535 && pose[1] == double(unsigned(pose[1]));
    case kAnimAudioMoveClip:
        return pose[1] >= 1 && pose[1] <= 65535 && pose[1] == double(unsigned(pose[1])) &&
               pose[2] >= 0 && pose[2] <= kAnimAudioTimeLimit;
    default:
        return true;
    }
}
// Actions whose request may carry a pose payload. editor_enqueue() rejects a
// pose on any other action before its per-action checks run, so a new
// pose-carrying action must be listed here or every send of it is dropped.
constexpr bool editor_action_accepts_pose(EditorAction a) noexcept {
    using A = EditorAction;
    if ((a >= A::SelectCamera && a <= A::SetCameraRoll) || a == A::SeekCamera)
        return true;
    if (a >= A::SceneAnimTimeline && a <= A::SceneAnimMoveKey)
        return true;
    switch (a) {
    case A::SetFraming:
    case A::SetAttachOffsets:
    case A::SetAttachBone:
    case A::SetAttachVerticalAimLock:
    case A::FinishBonePicker:
    case A::StartGameFollow:
    case A::ObjectPlace:
    case A::ObjectTransform:
    case A::SceneSandboxPlaceProp:
    case A::SceneSandboxPlaceLight:
    case A::SceneSandboxTransform:
    case A::SceneSandboxSetLightType:
    case A::SceneSandboxSetColor:
    case A::SceneSandboxSetIntensity:
    case A::SceneSandboxSetRadius:
    case A::SceneSandboxSetSoftness:
    case A::SceneSandboxSetCone:
    case A::SceneSandboxSetFlags:
    case A::SceneSandboxSetModel:
    case A::SceneSandboxRename:
    case A::SceneAnimAudio:
    case A::SceneSandboxAimFromCamera:
    case A::SceneSandboxRigControl:
    case A::SceneSandboxRigBone:
    case A::SceneSandboxRigReset:
    case A::SceneSandboxRigPreset:
    case A::SceneSandboxRigClip:
    case A::SceneSandboxRigFreeze:
    case A::SceneSandboxRigCloth:
    case A::SceneSandboxRigDetail:
    case A::SceneSandboxRigIk:
    case A::SceneSandboxRigMeshGroups:
    case A::SceneSandboxRigProp:
    case A::SceneSandboxAddThreePointRig:
    case A::SceneSandboxRigMirror:
    case A::SceneSandboxRigPoseLib:
    case A::SetFramingGuide:
    case A::SetCameraLookAt:
    case A::SetDofFocusTarget:
    case A::SetCameraShake:
    case A::SceneAnimFxAdd:
    case A::SceneAnimFxEdit:
    case A::SceneSandboxAttach:
    case A::SceneAnimCamera:
    case A::SceneAnimCut:
    case A::SetFogColor:
    case A::SetSkyTint:
    case A::CollabCommand:
    case A::SetCameraEase:
    case A::SceneAnimClipboard:
    case A::ClearCameraPath:
    case A::PrepareCinematic:
    case A::SetCameraPosition:
    case A::SetCameraCurveValue:
    case A::SelectCurveCamera:
    case A::SetCameraPositionTangents:
    case A::PreviewCameraCurveValue:
    case A::PreviewCameraPositionTangents:
    case A::ClearCameraCurvePreview:
    case A::SetPostFxToggle:
    case A::SetPostFxScalar:
    case A::SetFxHidden:
    case A::SetFxSolo:
    case A::SetLoopRange:
    case A::SetDemoMarker:
    case A::SceneAnimSpeed:
    case A::PipCameraEdit:
    case A::ReplayLiftToStage:
    case A::ApplyCameraRig:
    case A::SceneStageConstraint:
    case A::SceneHeroTake:
    case A::SceneRagdollSettle:
    case A::SetWave2PostFx:
    case A::SetWave2Camera:
    case A::MoveSplineNode:
    case A::SetShaderCurve:
    case A::SetCutAttach:
    case A::ScenePoseLibraryV2:
        return true;
    default:
        return false;
    }
}
static_assert(editor_action_accepts_pose(EditorAction::SetCameraEase) &&
                  editor_action_accepts_pose(EditorAction::SceneAnimClipboard),
              "Camera ease and the Anim clipboard carry a pose");
// Mood presets of SceneSandboxAddThreePointRig (pose[0]) and the Pose Library
// op / id bounds of SceneSandboxRigPoseLib.
constexpr std::uint32_t kThreePointRigPresets = 3;
constexpr std::uint32_t kPoseLibOps = 3;
constexpr std::uint32_t kPoseLibMaxId = 65535;
static_assert(static_cast<std::uint32_t>(EditorAction::TakeScreenshot) == 98,
              "Stable screenshot action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::ObjectPickerOpen) == 99 &&
                  static_cast<std::uint32_t>(EditorAction::ObjectDelete) == 103 &&
                  static_cast<std::uint32_t>(EditorAction::ObjectTransform) == 104,
              "Stable Object Picker action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::ResetCameraPath) == 77,
              "Stable camera reset action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::ReShade) == 31, "Stable editor action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::StopVideo) == 33, "Stable media action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SetVideoSpeed) == 38,
              "Stable video action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::DestroyRagdolls) == 39,
              "Stable replay cleanup action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetVideoDepth) == 52,
              "Stable depth master action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetVideoDepthExr) == 53,
              "Stable depth EXR action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::ToggleCitadelGlow) == 57 &&
                  static_cast<std::uint32_t>(EditorAction::SetCitadelDofFocusDistance) == 62,
              "Stable Citadel action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SetAttachTarget) == 63 &&
                  static_cast<std::uint32_t>(EditorAction::AttachSnap) == 72,
              "Stable attach action IDs");
static_assert(static_cast<std::uint32_t>(EditorAction::SeekShot) == 75,
              "Stable shot seek action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::StepReplayTicks) == 76,
              "Stable tick-step action ID");
static_assert(static_cast<std::uint32_t>(EditorAction::SetConfettiDespawnOnGround) == 82,
              "Stable confetti action IDs");
#pragma pack(push, 1)
struct EditorBinding {
    std::uint16_t vk, modifiers;
};
struct EditorConfig {
    char magic[8];
    std::uint32_t sequence, abi, enabled, owner, owner_sequence, selected_camera, camera_count,
        ack_event, flags, reserved;
    double speed, sensitivity;
    EditorBinding bindings[kEditorBindingCount];
    char shot_name[96], message[128];
    double duration, playhead;
    std::int32_t replay_tick;
    std::uint32_t playback_flags; // playing, busy, pause-after-capture preference
    double playback_speed;
    std::uint32_t playback_rate;
    EditorBinding reshade_binding;
    // Export (recording) settings, published by the desktop Export tab so the
    // in-game Export page can display and change them. These reuse the previous
    // 16 reserved bytes, so the editor ABI and struct size are unchanged.
    std::uint16_t video_fps, video_bitrate_mbps;
    std::uint8_t video_encoder, video_flags; // flags bit 0: fixed-step export
    float video_speed;
    float pov_duration;
    // Camera export formats beyond the full video_flags byte. Bit 0: USD (.usda).
    std::uint8_t camera_export_flags;
    // bit 0: glow hidden, 1: bars hidden, 2: opacity fix, 3: Stage map events
    // paused (only ever set in a Stage session)
    std::uint8_t scene_appearance_flags;
};
// EditorConfig.reserved carries the particle controls in bits 0..27 (height,
// switches, preset, intensity). Bit 28 marks a Stage session: a live local map
// with no replay. Older DLLs mask the particle fields and ignore it.
constexpr std::uint32_t kEditorConfigStage = 1u << 28;
// Bits 29..31: the Stage fixed-step FPS while an export runs without the native
// video recorder (a standalone Players pass). 0 off, 1 30, 2 60, 3 120, 4 300,
// 5 600; 6 and 7 decode as off. The ABI and mapping size are unchanged.
constexpr unsigned kEditorConfigStageStepShift = 29;
constexpr std::uint32_t kEditorConfigStageStepMask = 7u << kEditorConfigStageStepShift;
constexpr std::uint32_t editor_stage_step_fps(std::uint32_t reserved) noexcept {
    switch ((reserved & kEditorConfigStageStepMask) >> kEditorConfigStageStepShift) {
    case 1: return 30;
    case 2: return 60;
    case 3: return 120;
    case 4: return 300;
    case 5: return 600;
    default: return 0;
    }
}
constexpr std::uint32_t editor_stage_step_bits(std::uint32_t fps) noexcept {
    const std::uint32_t code = fps == 30    ? 1
                               : fps == 60  ? 2
                               : fps == 120 ? 3
                               : fps == 300 ? 4
                               : fps == 600 ? 5
                                            : 0;
    return code << kEditorConfigStageStepShift;
}
// EditorConfig.flags: bit 0 the flight mode; bits 8..10 the Export motion-blur
// samples code and 11..12 its shutter angle code (B-18, dolly_shutter.hpp:
// samples 0 Off, 1 4x, 2 8x, 3 16x, 4 32x; angle 0 180, 1 90, 2 360). Zero
// bits are Off / 180, so an older desktop needs nothing; codes above the
// presets decode to the defaults.
constexpr unsigned kEditorConfigShutterSamplesShift = 8;
constexpr unsigned kEditorConfigShutterAngleShift = 11;
constexpr std::uint32_t kEditorConfigShutterMask = 31u << kEditorConfigShutterSamplesShift;
constexpr bool editor_config_flags_valid(std::uint32_t flags) noexcept {
    return (flags & ~(1u | kEditorConfigShutterMask)) == 0;
}
constexpr std::uint32_t editor_shutter_samples(std::uint32_t flags) noexcept {
    switch ((flags >> kEditorConfigShutterSamplesShift) & 7u) {
    case 1: return 4;
    case 2: return 8;
    case 3: return 16;
    case 4: return 32;
    default: return 1;
    }
}
constexpr std::uint32_t editor_shutter_angle(std::uint32_t flags) noexcept {
    switch ((flags >> kEditorConfigShutterAngleShift) & 3u) {
    case 1: return 90;
    case 2: return 360;
    default: return 180;
    }
}
static_assert(editor_shutter_samples(0) == 1 && editor_shutter_angle(0) == 180 &&
                  editor_shutter_samples(2u << 8) == 8 && editor_shutter_angle(2u << 11) == 360 &&
                  editor_shutter_samples(7u << 8) == 1 && editor_shutter_angle(3u << 11) == 180 &&
                  editor_config_flags_valid(1u | kEditorConfigShutterMask) &&
                  !editor_config_flags_valid(2u) && !editor_config_flags_valid(1u << 13),
              "EditorConfig.flags motion-blur bits");
// EditorStatus.flags bit 7: the native editor runs a Stage session.
constexpr std::uint32_t kEditorStatusStage = 128u;
struct EditorEvent {
    std::uint32_t sequence, action;
    double value;
    double pose[7];
    std::int32_t tick;
    std::uint32_t paused;
};
struct EditorStatus {
    char magic[8];
    std::uint32_t sequence, abi, owner, flags, selected_camera, camera_count, last_event,
        dropped_events;
    double speed;
    double applied_pose[7];
    char message[128];
    double phase;
    std::int32_t tick;
    std::uint32_t reserved;
    std::uint64_t frame_count;
    EditorEvent events[kEditorEventCount];
};
// Optional observational block. Existing editor/camera ABI and offsets stay
// unchanged; older editors ignore these bytes.
struct EditorInputDiagnostics {
    char magic[8];
    std::uint32_t sequence, abi, flags, registration_flags;
    std::uint64_t raw_mouse_packets, relative_mouse_packets, accepted_motion_packets;
    std::uint64_t legacy_mouse_moves, consumed_motion_frames, cursor_syncs, cursor_failures;
    std::uint64_t registration_target;
    std::uint32_t last_cursor_error;
    unsigned char padding[36];
};
constexpr std::size_t kEditorDofOffset = 2 * 1024 * 1024 + 3712;
struct EditorDofConfig {
    char magic[8];
    std::uint32_t sequence, abi, enabled, reserved;
    double values[11];
};
// Citadel DOF follows the native DOF block. `available` means a camera exists
// to author against; `enabled` is the authored game switch itself.
constexpr std::size_t kEditorCitadelDofOffset = kEditorDofOffset + sizeof(EditorDofConfig);
struct EditorCitadelDofConfig {
    char magic[8];
    std::uint32_t sequence, abi, available, enabled;
    double sensor_size, focus_distance;
};
// Attach-camera runtime offsets follow the Citadel DOF block. The desktop
// editor queries the live schema once per session and republishes it; the
// native attach provider refuses attach keys while this block is absent.
constexpr std::size_t kEditorAttachOffset =
    kEditorCitadelDofOffset + sizeof(EditorCitadelDofConfig);
struct EditorAttachConfig {
    char magic[8];
    std::uint32_t sequence, abi, flags, reserved;
    std::uint64_t model;
    // scene_node, owner, origin, angles, view_offset, eye_angles, child, sibling
    std::uint32_t offsets[8];
    // ABI 3 uses reserved2 for source blend milliseconds (0..10000).
    std::uint32_t handle, entity_id, target_index, point, hide, reserved2;
    // ABI 5: hide bit 0 hides the model; bit 1 enables approximate clearance.
    // ABI 6: bit 2 uses composed orientation; bit 3 locks vertical aim.
    double offset[6];
    double smoothing;
    std::uint32_t attached_keys, key_count;
    // Monotonic snap requests from the editor; the preview callback consumes
    // changes while the free camera is active.
    std::uint32_t snap_request;
    std::uint64_t bone_hash;
    char bone_name[64]; // ASCII, full-width names need not have a terminator.
};
// Native -> editor live player roster for the attach target picker. The bridge
// worker writes it with the same seqlock discipline as the status block; the
// mapping is 4 KiB larger than the editor blocks it follows.
constexpr std::size_t kEditorRosterOffset = 2 * 1024 * 1024 + 4096;
constexpr std::uint32_t kEditorRosterAbi = 1;
constexpr std::size_t kEditorRosterPlayers = 16;
struct EditorRosterEntry {
    std::uint32_t handle, entity_index;
    std::uint64_t model;
    char model_path[96];
};
struct EditorRoster {
    char magic[8];
    std::uint32_t sequence, abi, count, flags; // flags bit 0: offsets available
    EditorRosterEntry players[kEditorRosterPlayers];
};
// Native -> editor attach result: authored offsets computed by the snap action
// or edited by attached fly. Written by the bridge with the status seqlock.
constexpr std::size_t kEditorAttachResultOffset = kEditorRosterOffset + sizeof(EditorRoster);
constexpr std::uint32_t kEditorAttachResultAbi = 1;
struct EditorAttachResult {
    char magic[8];
    std::uint32_t sequence, abi, flags, reserved; // flags bit 0: valid offsets, 1: snap failed
    std::uint32_t handle, entity_index, point, reserved2; // reserved2: snap failure reason
    std::uint64_t model;
    double offset[6];
    double smoothing;
};
// Why Attach here could not store the free camera's view.
inline constexpr std::uint32_t kAttachSnapTooFar = 1, kAttachSnapUnreadable = 2;
constexpr std::size_t kEditorBonesOffset = kEditorAttachResultOffset + sizeof(EditorAttachResult);
constexpr std::size_t kEditorBoneCount = 256;
struct EditorBones {
    char magic[8];
    std::uint32_t sequence, abi, handle, entity_index;
    std::uint64_t model;
    std::uint32_t count, total;
    char names[kEditorBoneCount][64];
};
constexpr std::size_t kEditorFollowOffset = 2 * 1024 * 1024 + 23040;
struct EditorFollowConfig {
    char magic[8];
    std::uint32_t sequence, abi, flags, reserved;
    double distance, shoulder, height;
};
constexpr std::size_t kEditorCameraListOffset = 2 * 1024 * 1024 + 23360;
constexpr std::size_t kEditorCinematicOffset = 2 * 1024 * 1024 + 60000;
struct EditorCinematicStatus {
    char magic[8];
    std::uint32_t sequence, abi, token, revision, state;
};
static_assert(sizeof(EditorCinematicStatus) == 28, "Python cinematic completion layout");
static_assert(kEditorCinematicOffset + sizeof(EditorCinematicStatus) <= 2 * 1024 * 1024 + 61440,
              "Cinematic completion fits the existing mapping");
bool editor_cinematic_status(EditorCinematicStatus& out) noexcept;
// Optional session-only debug view block in the unused mapping tail after
// cinematic status. Existing offsets and layouts stay fixed.
constexpr std::size_t kEditorDebugViewOffset = 2 * 1024 * 1024 + 60032;
constexpr std::uint32_t kEditorDebugViewAbi = 1;
constexpr std::uint32_t kEditorDebugViewCount = 12;
struct EditorDebugViewConfig {
    char magic[8];
    std::uint32_t sequence, abi, view, flags; // flags bit 0: editable in-game
};
static_assert(sizeof(EditorDebugViewConfig) == 24, "Python debug view config layout");
static_assert(offsetof(EditorDebugViewConfig, sequence) == 8, "Seqlocked block layout");
static_assert(kEditorDebugViewOffset >= kEditorCinematicOffset + sizeof(EditorCinematicStatus),
              "Debug view config follows cinematic status");
static_assert(kEditorDebugViewOffset + sizeof(EditorDebugViewConfig) <= 2 * 1024 * 1024 + 61440,
              "Debug view config fits the existing mapping");
// Optional Scene Builder viewport & studio keys after the debug view block:
// the 6 Move / Rotate / Scale / X / Y / Z chords + 5 Scene Studio chords
// (Outliner / Whisper / Search / Drop / Layout), each as (vk, modifiers) with
// Ctrl 1, Alt 2, Shift 4; vk 0 is a cleared action.
// Unpublished (tests, standalone), defaults are G/R/S/X/Y/Z and O/T/K/Shift+D/U.
constexpr std::size_t kEditorSceneKeysOffset = 2 * 1024 * 1024 + 60064;
constexpr std::uint32_t kEditorSceneKeysAbi = 1;
enum class SceneKey : unsigned {
    Move = 0,
    Rotate,
    Scale,
    AxisX,
    AxisY,
    AxisZ,
    Outliner,
    Whisper,
    Search,
    Drop,
    StudioLayout,
    Settings,
    // The live FX filter (B-11; default plain V). DLYSCNK1 is full, so its
    // chord rides in the DLYFXF01 header (fx_filter::Wire::key).
    FxFilter,
    Count
};
constexpr unsigned kSceneKeyCount = unsigned(SceneKey::Count);
// The replay loop chords (B-12; editor_actions.REPLAY_LOOP_ACTIONS). They ride
// in DLYDWS01 keys[0..4] and are yielded through the same scene-keys mask as
// SceneKey, at bit kReplayKeyMaskShift + ReplayKey.
enum class ReplayKey : unsigned { LoopIn = 0, LoopOut, LoopToggle, LoopClear, AddMarker, Count };
constexpr unsigned kReplayKeyCount = unsigned(ReplayKey::Count);
constexpr unsigned kReplayKeyMaskShift = 24;
static_assert(kReplayKeyCount == demo_workspace_wire::kKeyActions, "DLYDWS01 carries five chords");
static_assert(kSceneKeyCount <= kReplayKeyMaskShift && kReplayKeyMaskShift + kReplayKeyCount <= 32,
              "Scene and replay chord bits share one 32-bit yield mask");
constexpr std::uint32_t replay_key_mask_bit(ReplayKey key) noexcept {
    return 1u << (kReplayKeyMaskShift + unsigned(key));
}
// The chords the DLYSCNK1 block carries (editor_actions.SCENE_KEYS_WIRE_ACTIONS).
constexpr unsigned kSceneKeyWireCount = unsigned(SceneKey::FxFilter);
static_assert(kSceneKeyWireCount == 12, "DLYSCNK1 carries twelve chords");
struct EditorSceneKeysConfig {
    char magic[8];
    std::uint32_t sequence, abi;
    std::uint16_t keys[kSceneKeyWireCount][2];
};
static_assert(sizeof(EditorSceneKeysConfig) == 64, "Python scene keys layout");
static_assert(offsetof(EditorSceneKeysConfig, sequence) == 8, "Seqlocked block layout");
static_assert(kEditorSceneKeysOffset >= kEditorDebugViewOffset + sizeof(EditorDebugViewConfig),
              "Scene keys follow the debug view config");
static_assert(kEditorSceneKeysOffset + sizeof(EditorSceneKeysConfig) <= 2 * 1024 * 1024 + 61440,
              "Scene keys fit the existing mapping");
constexpr std::size_t kEditorCameraListCount = 32;
struct EditorCameraRow {
    double time, aspect, roll;
    std::uint32_t source, reserved;
};
struct EditorCameraList {
    char magic[8];
    std::uint32_t sequence, abi, revision, total, first, count, flags, reserved;
    EditorCameraRow rows[kEditorCameraListCount];
};
static_assert(sizeof(EditorCameraList) == 1064, "Python camera list layout");
static_assert(kEditorCameraListOffset + sizeof(EditorCameraList) <= 2 * 1024 * 1024 + 24576,
              "Camera list fits existing shared mapping");
static_assert(static_cast<std::uint32_t>(EditorAction::SelectCamera) == 89,
              "Stable camera list action ID");
// Optional framing-guide block after the camera list. The reserved field
// carries the bindable action that is not part of the 26-entry wire table:
// vk in the low 16 bits, modifier bits in the high 16 bits (0 = unbound).
constexpr std::size_t kEditorFramingGridOffset = 2 * 1024 * 1024 + 24424;
struct EditorFramingGridConfig {
    char magic[8];
    std::uint32_t sequence, abi, flags, reserved;
};
static_assert(sizeof(EditorFramingGridConfig) == 24, "Framing guide config layout");
static_assert(kEditorFramingGridOffset + sizeof(EditorFramingGridConfig) <=
                  2 * 1024 * 1024 + 24576,
              "Framing guide config fits the mapping");
static_assert(static_cast<std::uint32_t>(EditorAction::SetCameraTime) == 95 &&
                  static_cast<std::uint32_t>(EditorAction::SetCameraRoll) == 96,
              "Stable inline camera edit action IDs");
// Optional level-view block after the framing guide. Carries the bindable
// action (same packed vk/modifier convention) and the project's normal aspect
// ratio. The reset itself is live-only: it levels the paused camera's roll and
// restores this framing without touching a saved camera, the project or Undo.
constexpr std::size_t kEditorLevelViewOffset = 2 * 1024 * 1024 + 24448;
struct EditorLevelViewConfig {
    char magic[8];
    std::uint32_t sequence, abi, flags, reserved;
    double standard_aspect;
};
static_assert(sizeof(EditorLevelViewConfig) == 32, "Level view config layout");
static_assert(kEditorLevelViewOffset + sizeof(EditorLevelViewConfig) <=
                  2 * 1024 * 1024 + 24576,
              "Level view config fits the mapping");
static_assert(static_cast<std::uint32_t>(EditorAction::FramingGrid) == 97,
              "Stable framing guide action ID");
// Optional cinematography block (DLYCINE1, cinema::Wire) in the unused tail
// after the Scene Builder keys: the shot's Look-At, rack-focus and shake
// settings for the drawers. Playback prefers the shot's own DLYSHOT4 copy.
using EditorCinemaConfig = cinema::Wire;
constexpr std::size_t kEditorCinemaOffset = cinema::kEditorCinemaOffset;
static_assert(sizeof(EditorCinemaConfig) == 76, "Python cinema config layout");
static_assert(kEditorCinemaOffset >= kEditorSceneKeysOffset + sizeof(EditorSceneKeysConfig),
              "Cinema config follows the Scene Builder keys");
static_assert(kEditorCinemaOffset + sizeof(EditorCinemaConfig) <= 2 * 1024 * 1024 + 61440,
              "Cinema config fits the existing mapping");
// Optional extra shortcut bindings (Record video, Clear all cameras) placed in
// the unused tail after DLYATMX1 (2 MiB + 61008 + 28 = 61036) and before the
// scene sandbox page (2 MiB + 61440). Each slot packs vk | (modifiers << 16).
constexpr std::size_t kEditorExtraKeysOffset = 2 * 1024 * 1024 + 61040;
constexpr std::uint32_t kEditorExtraKeysAbi = 1;
struct EditorExtraKeysConfig {
    char magic[8];
    std::uint32_t sequence, abi;
    std::uint32_t record_video;
    std::uint32_t clear_camera_path;
    std::uint32_t reserved[2];
};
static_assert(sizeof(EditorExtraKeysConfig) == 32, "Extra keys config layout");
static_assert(kEditorExtraKeysOffset >= 2 * 1024 * 1024 + 61008 + 28,
              "Extra keys config follows the atmosphere ext block");
static_assert(kEditorExtraKeysOffset + sizeof(EditorExtraKeysConfig) <= 2 * 1024 * 1024 + 61440,
              "Extra keys config fits before the scene sandbox page");
// Object Picker config: its own 4 KiB page appended after the legacy tail
// (2 MiB + 24576), so every existing offset is unchanged. This block owns the
// wire layout and validation, exactly like the other editor blocks; the desktop
// publishes the placed-object list and the native Object Picker window reads it.
// Proxy geometry for each item is generated by dolly_object_runtime.
constexpr std::size_t kEditorObjectOffset = 2 * 1024 * 1024 + 24576;
constexpr std::size_t kEditorObjectCount = 64;
constexpr std::uint32_t kEditorObjectAbi = 1;
#pragma pack(push, 1)
struct EditorObjectItem {
    std::uint32_t shape;      // library index 0..8
    std::uint64_t model;      // FNV token, 0 while proxy-only
    float position[3];
    float angles[3];
    float scale;
};
struct EditorObjectConfig {
    char magic[8];
    std::uint32_t sequence, abi, flags, count;
    std::int32_t selected;
    // Bindable action, like the framing guide: vk low 16, modifiers high 16.
    std::uint32_t reserved;
    double distance;
    EditorObjectItem items[kEditorObjectCount];
};
#pragma pack(pop)
static_assert(sizeof(EditorObjectItem) == 40, "Object item layout must match Python");
static_assert(sizeof(EditorObjectConfig) == 32 + 8 + 64 * 40, "Object config layout");
// Native -> editor Scene sandbox runtime status in the unused tail of the
// 32 KiB sandbox page (2 MiB + 61440 + 28672). Lets desktop diagnostics and
// live verification inspect module readiness, captured world, spawned counts,
// loader state and owner handle without growing the shared mapping.
constexpr std::size_t kEditorSceneSandboxStatusOffset = kEditorSceneSandboxOffset + 28672;
// Editor -> native DLYRIG01 sparse character poses (dolly_rig_pose.hpp) live in
// their own 12 KiB rig page after the sandbox page (kEditorSceneRigOffset,
// dolly_protocol.hpp). The former slot at sandbox page + 25,600 (ABI 1, 152
// rows) stays zero and unused.
static_assert(kEditorSceneRigOffset + sizeof(rig::RigWireBlock) <= kMappingBytes,
              "DLYRIG01 fits its rig page");
// Editor -> native DLYANM01 animation timeline (dolly_anim_timeline.hpp) in its
// own 64 KiB Anim page after the rig page (kEditorSceneAnimOffset).
static_assert(sizeof(anim::WireBlock) <= kEditorSceneAnimPageBytes &&
                  kEditorSceneAnimOffset + sizeof(anim::WireBlock) <= kMappingBytes,
              "DLYANM01 fits its Anim page");
// Editor -> native DLYFX001 Stage FX cues (dolly_stage_fx.hpp) in the unused
// tail of the Anim page: 56,624 <= 57,344 and 57,344 + 7,704 <= 65,536, so
// kMappingBytes does not change.
using EditorStageFxConfig = stage_fx::WireBlock;
constexpr std::size_t kEditorStageFxOffset = kEditorSceneAnimOffset + 57344;
static_assert(kEditorStageFxOffset == kEditorSceneAnimOffset + stage_fx::kPageOffset,
              "DLYFX001 offset matches dolly/stage_fx.py PAGE_OFFSET");
static_assert(kEditorStageFxOffset >= kEditorSceneAnimOffset + sizeof(anim::WireBlock),
              "DLYFX001 follows DLYANM01");
static_assert(sizeof(EditorStageFxConfig) == 7704 &&
                  kEditorStageFxOffset + sizeof(EditorStageFxConfig) <=
                      kEditorSceneAnimOffset + kEditorSceneAnimPageBytes &&
                  kEditorStageFxOffset + sizeof(EditorStageFxConfig) <= kMappingBytes,
              "DLYFX001 fits the Anim page's tail");
// Editor -> native DLYFX002 Stage FX multi-CP animation tracks (CP0-CP3) in its
// own 16 KiB extension page strictly after the FX filter page.
using EditorStageFxCpConfig = stage_fx::CpWireBlock;
static_assert(sizeof(EditorStageFxCpConfig) == 12320 &&
                  kEditorStageFxCpOffset + sizeof(EditorStageFxCpConfig) <=
                      kEditorStageFxCpOffset + kEditorStageFxCpPageBytes &&
                  kEditorStageFxCpOffset + sizeof(EditorStageFxCpConfig) <= kMappingBytes,
              "DLYFX002 fits its appended 16 KiB extension page");
// Editor -> native DLYCON01 Stage constraints page strictly after DLYFX002.
using EditorStageConstraintsConfig = stage_constraints::WireBlock;
static_assert(sizeof(EditorStageConstraintsConfig) == 13088 &&
                  kEditorStageConstraintsOffset + sizeof(EditorStageConstraintsConfig) <=
                      kEditorStageConstraintsOffset + kEditorStageConstraintsPageBytes &&
                  kEditorStageConstraintsOffset + sizeof(EditorStageConstraintsConfig) <=
                      kMappingBytes,
              "DLYCON01 fits its appended 16 KiB extension page");
// DLYCUT01: the shot's cameras and cut strips, in the gap between DLYANM01
// (56,624) and DLYFX001 (57,344) of the Anim page.
using EditorCameraCutsConfig = camera_cuts::WireBlock;
constexpr std::size_t kEditorCameraCutsOffset = kEditorSceneAnimOffset + 56640;
static_assert(kEditorCameraCutsOffset == kEditorSceneAnimOffset + camera_cuts::kPageOffset,
              "DLYCUT01 offset matches dolly/camera_cuts.py PAGE_OFFSET");
static_assert(kEditorCameraCutsOffset >= kEditorSceneAnimOffset + sizeof(anim::WireBlock) &&
                  kEditorCameraCutsOffset + sizeof(EditorCameraCutsConfig) <= kEditorStageFxOffset,
              "DLYCUT01 sits between DLYANM01 and DLYFX001");
// ABI 2 rows (396 bytes) run over the retired ABI 1 rig slot at page + 25,600,
// which nothing reads; the block still ends before the status tail at 28,672.
static_assert(sizeof(SceneSandboxWireBlock) <= 28672, "DLYSCN01 ends before the status tail");
constexpr std::uint32_t kEditorSceneSandboxStatusAbi = 1;
#pragma pack(push, 1)
struct EditorSceneSandboxStatus {
    char magic[8];  // "DLYSNS01"
    std::uint32_t sequence, abi;
    std::uint32_t available, world_ready;
    std::uint32_t spawned_props, spawned_lights;
    std::uint32_t loading_models, failed_models;
    std::uint32_t pending_items, rejected_rows;
    std::uint32_t world_generation, last_error;
    std::uint32_t ticks, model_cache_entries;
    std::uint32_t last_owner_handle, rigged_characters;  // was reserved (always 0)
    std::uint64_t world_ptr;
    char last_error_text[192];
};
#pragma pack(pop)
static_assert(sizeof(EditorSceneSandboxStatus) == 272, "Scene sandbox status layout");
static_assert(kEditorSceneSandboxStatusOffset + sizeof(EditorSceneSandboxStatus) <=
                  kEditorSceneSandboxOffset + kEditorSceneSandboxPageBytes,
              "Scene sandbox status fits the 32 KiB sandbox page");
// Editor -> native Anim timeline audio (DLYAUD01, editor_wire.ANIM_AUDIO): the
// Anim dock's waveform peaks, beat ticks (timeline seconds, offset applied),
// named markers, the Face activity bar and the desktop Face Capture status /
// remote Play request. Seqlocked; it sits in the unused tail of the Scene
// sandbox page after the DLYSNS01 status.
constexpr std::size_t kEditorAnimAudioOffset = kEditorSceneSandboxOffset + 29184;
constexpr std::uint32_t kEditorAnimAudioAbi = 1;
constexpr std::size_t kAnimAudioPeaks = 256, kAnimAudioBeats = 256, kAnimAudioMarkers = 64,
                      kAnimAudioFacePeaks = 128, kAnimAudioNameBytes = 64,
                      kAnimAudioLabelBytes = 24;
constexpr std::uint32_t kAnimAudioHasAudio = 1u, kAnimAudioMuted = 2u, kAnimAudioSnapBeats = 4u,
                        kAnimAudioIncludeExport = 8u, kAnimAudioHasFaceBar = 16u,
                        kAnimAudioFaceCapActive = 32u, kAnimAudioFaceCapRecording = 64u,
                        kAnimAudioRemotePlayWant = 128u;
struct EditorAnimAudioMarker {
    float time_s;
    char label[kAnimAudioLabelBytes];  // UTF-8, NUL-terminated
};
struct EditorAnimAudioConfig {
    char magic[8];  // "DLYAUD01"
    std::uint32_t sequence, abi, flags;
    std::uint32_t remote_play_seq;  // bumps on every desktop Play / Pause request
    float duration_s, offset_s, gain_db, bpm;
    std::uint16_t peak_count, beat_count, marker_count, face_peak_count;
    char name[kAnimAudioNameBytes];  // UTF-8 basename, NUL-terminated
    std::uint8_t peaks[kAnimAudioPeaks];
    std::uint8_t face_peaks[kAnimAudioFacePeaks];
    float beats[kAnimAudioBeats];
    EditorAnimAudioMarker markers[kAnimAudioMarkers];
    bool has_audio() const noexcept { return (flags & kAnimAudioHasAudio) != 0; }
    bool muted() const noexcept { return (flags & kAnimAudioMuted) != 0; }
    bool snap_beats() const noexcept { return (flags & kAnimAudioSnapBeats) != 0; }
    bool include_in_export() const noexcept { return (flags & kAnimAudioIncludeExport) != 0; }
    bool has_face_bar() const noexcept {
        return (flags & kAnimAudioHasFaceBar) != 0 && face_peak_count != 0;
    }
    bool face_cap_active() const noexcept { return (flags & kAnimAudioFaceCapActive) != 0; }
    bool face_cap_recording() const noexcept {
        return (flags & kAnimAudioFaceCapRecording) != 0;
    }
    bool remote_play_want() const noexcept { return (flags & kAnimAudioRemotePlayWant) != 0; }
    // The counts clamped to their arrays (a block is trusted only after this).
    void clamp_counts() noexcept {
        if (peak_count > kAnimAudioPeaks)
            peak_count = std::uint16_t(kAnimAudioPeaks);
        if (beat_count > kAnimAudioBeats)
            beat_count = std::uint16_t(kAnimAudioBeats);
        if (marker_count > kAnimAudioMarkers)
            marker_count = std::uint16_t(kAnimAudioMarkers);
        if (face_peak_count > kAnimAudioFacePeaks)
            face_peak_count = std::uint16_t(kAnimAudioFacePeaks);
        name[kAnimAudioNameBytes - 1] = 0;
        for (auto& marker : markers)
            marker.label[kAnimAudioLabelBytes - 1] = 0;
    }
};
static_assert(sizeof(EditorAnimAudioMarker) == 28, "Python Anim audio marker layout");
static_assert(sizeof(EditorAnimAudioConfig) == 3312, "Python Anim audio block layout");
static_assert(offsetof(EditorAnimAudioConfig, sequence) == 8, "Seqlocked block layout");
static_assert(offsetof(EditorAnimAudioConfig, name) == 48 &&
                  offsetof(EditorAnimAudioConfig, peaks) == 112 &&
                  offsetof(EditorAnimAudioConfig, face_peaks) == 368 &&
                  offsetof(EditorAnimAudioConfig, beats) == 496 &&
                  offsetof(EditorAnimAudioConfig, markers) == 1520,
              "Python Anim audio field offsets");
static_assert(kEditorAnimAudioOffset >=
                  kEditorSceneSandboxStatusOffset + sizeof(EditorSceneSandboxStatus),
              "DLYAUD01 follows the sandbox status");
static_assert(kEditorAnimAudioOffset + sizeof(EditorAnimAudioConfig) <=
                  kEditorSceneSandboxOffset + kEditorSceneSandboxPageBytes &&
                  kEditorAnimAudioOffset + sizeof(EditorAnimAudioConfig) <= kEditorSceneRigOffset,
              "DLYAUD01 fits the sandbox page before the rig page");
// Editor -> native high-resolution Anim waveform (DLYWAV01, editor_wire.
// ANIM_WAVE): 2048 quantized peak bins and, with flag 1, 2048 RMS bins over
// the same audio span as DLYAUD01 (offset_s .. offset_s + duration_s). It owns
// the appended 8 KiB page after the Anim page; DLYAUD01's 256 peaks stay the
// fallback for an editor that never writes it. Seqlocked like every block.
constexpr std::uint32_t kEditorAnimWaveAbi = 1;
constexpr std::size_t kAnimWaveBins = 2048;
constexpr std::uint32_t kAnimWaveHasRms = 1u;
struct EditorAnimWaveConfig {
    char magic[8];  // "DLYWAV01"
    std::uint32_t sequence, abi, flags, bin_count;
    std::uint8_t peaks[kAnimWaveBins];
    std::uint8_t rms[kAnimWaveBins];
    bool has_rms() const noexcept { return (flags & kAnimWaveHasRms) != 0; }
    void clamp_counts() noexcept {
        if (bin_count > kAnimWaveBins)
            bin_count = std::uint32_t(kAnimWaveBins);
    }
};
static_assert(sizeof(EditorAnimWaveConfig) == 4120, "Python Anim wave block layout");
static_assert(offsetof(EditorAnimWaveConfig, sequence) == 8, "Seqlocked wave layout");
static_assert(offsetof(EditorAnimWaveConfig, peaks) == 24 &&
                  offsetof(EditorAnimWaveConfig, rms) == 2072,
              "Python Anim wave field offsets");
static_assert(kEditorAnimWaveOffset + sizeof(EditorAnimWaveConfig) <=
                  kEditorAnimWaveOffset + kEditorAnimWavePageBytes &&
                  kEditorAnimWaveOffset + sizeof(EditorAnimWaveConfig) <= kMappingBytes,
              "DLYWAV01 fits the Anim wave page");
// Editor -> native multi-bus Anim audio stems (DLYBUS01, editor_wire.ANIM_BUS):
// Voice and SFX clip pills, per-bus mute/solo flags, auto-ducking depth, and
// desktop waveOut audition state. Sits in the unused tail of the 8 KiB Anim
// waveform page after DLYTME01 (page + 5,824 .. + 8,056 <= 8,192), so
// kMappingBytes does not change.
constexpr std::size_t kEditorAnimBusPageOffset = 5824;
constexpr std::size_t kEditorAnimBusOffset = kEditorAnimWaveOffset + kEditorAnimBusPageOffset;
constexpr std::uint32_t kEditorAnimBusAbi = 1;
constexpr std::size_t kAnimBusMaxClips = 36;
constexpr std::size_t kAnimBusLabelBytes = 28;
constexpr std::size_t kAnimBusPeaks = 16;
constexpr std::size_t kAnimBusAuditionLabelBytes = 32;
constexpr std::uint32_t kAnimBusAutoDuck = 1u, kAnimBusExportStems = 2u,
                        kAnimBusMusicMuted = 4u, kAnimBusVoiceMuted = 8u,
                        kAnimBusSfxMuted = 16u, kAnimBusMusicSolo = 32u,
                        kAnimBusVoiceSolo = 64u, kAnimBusSfxSolo = 128u,
                        kAnimBusAuditionPlaying = 256u;
struct EditorAnimBusClip {
    float start_s, duration_s, gain_db;
    std::uint8_t bus;     // 0 = voice, 1 = sfx
    std::uint8_t flags;   // 1 = clip muted
    std::uint16_t clip_id;
    char label[kAnimBusLabelBytes];
    std::uint8_t peaks[kAnimBusPeaks];
    bool is_voice() const noexcept { return bus == 0; }
    bool is_sfx() const noexcept { return bus == 1; }
    bool muted() const noexcept { return (flags & 1u) != 0; }
};
struct EditorAnimBusConfig {
    char magic[8];  // "DLYBUS01"
    std::uint32_t sequence, abi, flags, clip_count;
    float duck_amount_db, audition_pos_s, audition_dur_s;
    std::uint32_t audition_seq;
    char audition_label[kAnimBusAuditionLabelBytes];
    EditorAnimBusClip clips[kAnimBusMaxClips];
    bool auto_duck() const noexcept { return (flags & kAnimBusAutoDuck) != 0; }
    bool export_stems() const noexcept { return (flags & kAnimBusExportStems) != 0; }
    bool music_muted() const noexcept { return (flags & kAnimBusMusicMuted) != 0; }
    bool voice_muted() const noexcept { return (flags & kAnimBusVoiceMuted) != 0; }
    bool sfx_muted() const noexcept { return (flags & kAnimBusSfxMuted) != 0; }
    bool music_solo() const noexcept { return (flags & kAnimBusMusicSolo) != 0; }
    bool voice_solo() const noexcept { return (flags & kAnimBusVoiceSolo) != 0; }
    bool sfx_solo() const noexcept { return (flags & kAnimBusSfxSolo) != 0; }
    bool any_solo() const noexcept {
        return (flags & (kAnimBusMusicSolo | kAnimBusVoiceSolo | kAnimBusSfxSolo)) != 0;
    }
    bool bus_effective_muted(unsigned bus_id) const noexcept {
        if (bus_id == 0)
            return music_muted() || (any_solo() && !music_solo());
        if (bus_id == 1)
            return voice_muted() || (any_solo() && !voice_solo());
        return sfx_muted() || (any_solo() && !sfx_solo());
    }
    bool audition_playing() const noexcept { return (flags & kAnimBusAuditionPlaying) != 0; }
    unsigned voice_count() const noexcept {
        unsigned n = 0;
        for (unsigned i = 0; i < clip_count && i < kAnimBusMaxClips; ++i)
            n += clips[i].is_voice() ? 1u : 0u;
        return n;
    }
    unsigned sfx_count() const noexcept {
        unsigned n = 0;
        for (unsigned i = 0; i < clip_count && i < kAnimBusMaxClips; ++i)
            n += clips[i].is_sfx() ? 1u : 0u;
        return n;
    }
    void clamp_counts() noexcept {
        if (clip_count > kAnimBusMaxClips)
            clip_count = std::uint32_t(kAnimBusMaxClips);
        audition_label[kAnimBusAuditionLabelBytes - 1] = 0;
        for (auto& clip : clips)
            clip.label[kAnimBusLabelBytes - 1] = 0;
    }
};
static_assert(sizeof(EditorAnimBusClip) == 60, "Python Anim bus clip layout");
static_assert(sizeof(EditorAnimBusConfig) == 2232, "Python Anim bus block layout");
static_assert(offsetof(EditorAnimBusConfig, sequence) == 8, "Seqlocked bus layout");
static_assert(kEditorAnimBusOffset == 2275008, "DLYBUS01 offset matches editor_wire.ANIM_BUS_OFFSET");
static_assert(kEditorAnimBusOffset + sizeof(EditorAnimBusConfig) <=
                  kEditorAnimWaveOffset + kEditorAnimWavePageBytes &&
                  kEditorAnimBusOffset + sizeof(EditorAnimBusConfig) <= kMappingBytes,
              "DLYBUS01 fits the Anim wave page tail");
// Native -> editor object status, written after the config in the same page.
// Reports that the runtime accepted the list and how many objects it holds.
constexpr std::size_t kEditorObjectStatusOffset = kEditorObjectOffset + sizeof(EditorObjectConfig);
struct EditorObjectStatus {
    char magic[8];
    std::uint32_t sequence, abi, flags, active_count;
    std::uint32_t selected;
    std::uint32_t error;
};
static_assert(sizeof(EditorObjectStatus) == 32, "Object status layout");
static_assert(kEditorObjectStatusOffset + sizeof(EditorObjectStatus) <=
                  2 * 1024 * 1024 + 24576 + 4096,
              "Object status fits the appended 4 KiB page");
// Experimental prop-persistence probe. Appended after the object status in the
// same page. The editor writes a request sequence; the render thread consumes
// it to create ONE model-less client prop (or re-count). The result carries the
// entity counts before/after so a tick/seek can be tested. This is a probe, not
// a feature: it exists only to answer whether a client-created entity survives
// replay playback.
constexpr std::size_t kEditorPropProbeOffset = kEditorObjectStatusOffset + sizeof(EditorObjectStatus);
constexpr std::uint32_t kEditorPropProbeAbi = 1;
#pragma pack(push, 1)
struct EditorPropProbeConfig {
    char magic[8];                 // "DLYPRP01"
    std::uint32_t sequence, abi, request, reserved;  // request: 1 create, 2 recount
};
struct EditorPropProbeStatus {
    char magic[8];                 // "DLYPRS01"
    std::uint32_t sequence, abi, state, resolved;
    std::uint32_t before_count, after_count, entity_handle, calls;
    std::uint32_t error;
    std::uint32_t alive_after_create, alive_after_seek, entity_index;
    std::uint64_t entity_ptr;
    std::uint64_t identity_ptr;
    char entity_class[32];
    std::uint32_t reserved1[6];
};
#pragma pack(pop)
static_assert(sizeof(EditorPropProbeConfig) == 24, "Prop probe config layout");
static_assert(sizeof(EditorPropProbeStatus) == 128, "Prop probe status layout");
static_assert(kEditorPropProbeOffset + sizeof(EditorPropProbeConfig) + sizeof(EditorPropProbeStatus) <=
                  2 * 1024 * 1024 + 24576 + 4096,
              "Prop probe blocks fit the appended 4 KiB page");
inline bool valid_editor_object_config(const EditorObjectConfig& c) noexcept {
    if (std::memcmp(c.magic, "DLYOBJ01", 8) || c.abi != kEditorObjectAbi ||
        (c.flags & ~3u) || c.count > kEditorObjectCount ||
        c.selected < -1 || c.selected >= static_cast<std::int32_t>(std::max<std::uint32_t>(c.count, 1)) ||
        !std::isfinite(c.distance) || c.distance < 10 || c.distance > 20000)
        return false;
    for (std::uint32_t i = 0; i < c.count; ++i) {
        const auto& it = c.items[i];
        if (it.shape >= 9)
            return false;
        if (!std::isfinite(it.scale) || it.scale < 0.05f || it.scale > 20.0f)
            return false;
        for (float v : it.position)
            if (!std::isfinite(v) || std::abs(v) > 1.0e7f)
                return false;
        for (float v : it.angles)
            if (!std::isfinite(v) || std::abs(v) > 1.0e5f)
                return false;
    }
    return true;
}
inline bool valid_editor_camera_list(const EditorCameraList& list) noexcept {
    if (std::memcmp(list.magic, "DLYCAMS1", 8) || list.abi != 1 || !list.revision ||
        list.reserved || (list.flags & ~3u) || list.count > kEditorCameraListCount ||
        (list.first % kEditorCameraListCount && list.first !=
            (list.total > kEditorCameraListCount ? list.total - kEditorCameraListCount : 0)) || list.first > list.total ||
        (list.total && list.first == list.total) ||
        list.count != std::min<std::uint32_t>(list.total - list.first, kEditorCameraListCount))
        return false;
    for (std::uint32_t i = 0; i < list.count; ++i) {
        const auto& row = list.rows[i];
        if (!std::isfinite(row.time) || row.time < 0 || !std::isfinite(row.aspect) ||
            row.aspect < .5 || row.aspect > 4 || !std::isfinite(row.roll) || row.source > 1 ||
            row.reserved || (i && row.time <= list.rows[i - 1].time))
            return false;
    }
    return true;
}
// SelectCamera / DeleteCamera / SetCameraTime from the Anim dock's Camera lane:
// pose[4] carries this marker and pose[3] the camera's own time, so any camera
// of the shot (not only the 32-row page) is addressed without a race.
constexpr double kEditorFullShotCameraTarget = 1;
inline bool valid_editor_camera_action(const EditorCameraList& list, EditorAction action,
                                       double value, double revision) noexcept {
    if (!std::isfinite(value) || value != std::floor(value) || revision != list.revision)
        return false;
    if (action == EditorAction::UndoShot || action == EditorAction::RedoShot)
        return value == 0 && (list.flags & (action == EditorAction::UndoShot ? 1u : 2u));
    if (action == EditorAction::SeekCamera)
        return value >= 0 && value < list.total;
    if (action == EditorAction::CameraPage)
        return value >= 0 && value < list.total &&
               (std::fmod(value, double(kEditorCameraListCount)) == 0 ||
                value == (list.total > kEditorCameraListCount ? list.total - kEditorCameraListCount : 0));
    if (action == EditorAction::SetCameraTime || action == EditorAction::SetCameraRoll)
        return value >= list.first && value < list.first + list.count;
    return (action == EditorAction::SelectCamera || action == EditorAction::ViewCamera ||
            action == EditorAction::DeleteCamera) &&
           value >= list.first && value < list.first + list.count;
}
inline bool valid_editor_position_action(const EditorCameraList& list, double value,
                                         const CameraPose& pose) noexcept {
    if (!valid_editor_camera_action(list, EditorAction::SelectCamera, value, pose[0]))
        return false;
    for (double component : pose)
        if (!std::isfinite(component)) return false;
    const auto& row = list.rows[unsigned(value) - list.first];
    return !row.source && pose[1] >= 0 && pose[1] <= 2 && pose[1] == std::floor(pose[1]) &&
           std::abs(pose[2]) <= 1e8 && pose[3] == row.time;
}
#pragma pack(pop)
static_assert(sizeof(EditorFollowConfig) == 48, "Python Follow config layout");
static_assert(kEditorFollowOffset + sizeof(EditorFollowConfig) <= 2 * 1024 * 1024 + 24576,
              "Follow config fits the mapping");
static_assert(sizeof(EditorDofConfig) == 112, "Python optional DOF config layout");
static_assert(sizeof(EditorCitadelDofConfig) == 40, "Python optional Citadel DOF config layout");
static_assert(sizeof(EditorAttachConfig) == 228, "Python optional attach config layout");
static_assert(kEditorAttachOffset + sizeof(EditorAttachConfig) <= 2 * 1024 * 1024 + 4096,
              "Attach config fits the mapping");
static_assert(sizeof(EditorRosterEntry) == 112, "Python attach roster entry layout");
static_assert(sizeof(EditorRoster) == 1816, "Python attach roster layout");
static_assert(sizeof(EditorAttachResult) == 104, "Python attach result layout");
static_assert(sizeof(EditorBones) == 16424, "Python bone picker layout");
static_assert(kEditorBonesOffset + sizeof(EditorBones) <= 2 * 1024 * 1024 + 24576,
              "Bone picker fits the mapping");
static_assert(kEditorRosterOffset + sizeof(EditorRoster) <= 2 * 1024 * 1024 + 8192,
              "Attach roster fits the enlarged mapping");
static_assert(kEditorAttachResultOffset + sizeof(EditorAttachResult) <= 2 * 1024 * 1024 + 8192,
              "Attach result fits the enlarged mapping");
static_assert(kEditorCitadelDofOffset + sizeof(EditorCitadelDofConfig) <= 2 * 1024 * 1024 + 4096,
              "Citadel DOF config fits the mapping");
static_assert(kEditorInputDiagnosticsOffset + sizeof(EditorInputDiagnostics) == kEditorDofOffset,
              "DOF config follows diagnostics");
static_assert(kEditorDofOffset + sizeof(EditorDofConfig) <= 2 * 1024 * 1024 + 4096,
              "DOF config fits the mapping");
static_assert(static_cast<std::uint32_t>(EditorAction::SetFraming) == 40 &&
                  static_cast<std::uint32_t>(EditorAction::SetDofTilt) == 51,
              "Stable edit actions");
static_assert(sizeof(EditorConfig) == 448, "Python editor configuration layout");
static_assert(offsetof(EditorConfig, playback_speed) == 416, "Python playback speed offset");
static_assert(offsetof(EditorConfig, playback_rate) == 424, "Python playback rate offset");
static_assert(offsetof(EditorConfig, reshade_binding) == 428, "Python ReShade binding offset");
static_assert(offsetof(EditorStatus, events) == 256, "Python editor events offset");
static_assert(sizeof(EditorStatus) == 1536, "Python editor status layout");
static_assert(sizeof(EditorInputDiagnostics) == 128, "Optional input diagnostic layout");
static_assert(offsetof(EditorInputDiagnostics, raw_mouse_packets) == 24, "Input counter offset");
static_assert(offsetof(EditorInputDiagnostics, last_cursor_error) == 88, "Input error offset");
static_assert(kEditorStatusOffset + sizeof(EditorStatus) == kEditorInputDiagnosticsOffset,
              "Input diagnostics follow editor status");
static_assert(kEditorInputDiagnosticsOffset + sizeof(EditorInputDiagnostics) <=
                  2 * 1024 * 1024 + 4096,
              "Input diagnostics fit the existing mapping");
// Status flags: enabled1, focused2, paused4, manual8, ready16, overlay32,
// raw input interception64, stage128. Events are a bounded acknowledged ring. Python
// acknowledges only processed events; full queues reject actions visibly.
struct EditorSnapshot {
    EditorOwner owner = EditorOwner::Disabled;
    bool enabled = false, focused = false, manual_active = false, ready = false, paused = false,
         overlay_available = false, input_available = false;
    // Stage session (EditorConfig.reserved bit 28): a live map, no replay. The
    // bridge reports `paused` while no shot plays, so edits stay available.
    bool stage = false;
    std::uint32_t selected_camera = 0, camera_count = 0, dropped_events = 0;
    double speed = 400, sensitivity = .08, phase = 0, duration = 0, playhead = 0;
    std::int32_t tick = 0;
    bool playing = false, busy = false, pause_after_capture = false, hero_take_recording = false;
    std::uint32_t replay_lift_state = 0;
    std::uint8_t scene_appearance_flags = 0;
    double exposure_pin = 0.0; // 0 = auto, else 0.1..4.0 (from EditorDebugViewConfig::flags bits 8..19)
    std::uint32_t debug_view = 0;
    bool debug_view_available = false;
    double playback_speed = 1;
    std::uint32_t playback_rate = 120;
    std::uint32_t video_fps = 60, video_bitrate_mbps = 20, video_codec = 0;
    bool video_fixed_step = false;
    bool video_depth = false;
    bool video_pov = false;
    double pov_duration = 10;
    bool video_depth_exr = false;
    bool video_layer_world = false;
    bool video_layer_players = false;
    bool video_layer_effects = false;
    bool video_ae_camera = false;
    bool video_usd_camera = false;
    bool blender_exporting = false;    // camera_export_flags bit 1, published by Dolly
    bool video_sfx_ref = false;           // camera_export_flags bit 2: reference SFX .wav
    bool video_clean_world_plate = false; // camera_export_flags bit 3: World plate skips Lens Rain & ReShade
    bool video_layer_sky = false;         // camera_export_flags bit 4: Skybox matte pass
    // Export motion blur (B-18, EditorConfig.flags bits 8..12): 1 Off, 4..32.
    std::uint32_t video_shutter_samples = 1;
    std::uint32_t video_shutter_angle = 180;
    double video_speed = 1;
    double horizontal_fov = 0;
    std::uint32_t view_width = 0, view_height = 0;
    CameraPose pose{};
    bool dof_available = false;
    std::array<double, 11> dof{};
    bool citadel_dof_available = false, citadel_dof_enabled = false;
    double citadel_dof_sensor = 1.0, citadel_dof_focus = 200.0;
    bool confetti_enabled = false, confetti_despawn_on_ground = false;
    double confetti_spawn_height = 250.0;
    int confetti_preset = 0;        // dolly/particles.py order
    double confetti_intensity = 1.0;
    bool follow_available = false, follow_active = false, follow_pending = false,
         replay_show_hud = false, follow_custom_offsets = false, follow_hero_chase = false;
    double follow_distance = 135, follow_shoulder = 34, follow_height = 0;
    bool attach_available = false, attach_selected = false, attach_hide = true;
    bool attach_auto_clearance = false, attach_lock_vertical_aim = false;
    bool attach_preview = false, bone_picker = false;
    std::uint32_t attach_point = 0, attach_target_index = 0, roster_count = 0;
    char attach_bone[65]{};
    double attach_offsets[6] = {}, attach_smoothing = 0, source_blend = 0;
    std::uint32_t attach_keys = 0, shot_keys = 0;
    // Object Picker: its own mode. `object_picker` is the open flag; the placed
    // list (bounded) is copied here for the right-side window.
    bool object_picker = false;
    std::uint32_t object_count = 0;
    std::int32_t object_selected = -1;
    double object_distance = 600.0;
    EditorObjectItem object_items[kEditorObjectCount]{};
    char shot_name[96]{}, message[128]{};
};
EditorSnapshot editor_snapshot() noexcept;
// Cheap read of the published Stage bit for the view callback (no snapshot copy).
bool editor_stage_mode() noexcept;
// The Stage fixed-step FPS Dolly published (EditorConfig.reserved bits 29..31)
// for a Stage session, 0 when off or after the editor disconnects or closes.
std::uint32_t editor_stage_fixed_step_fps() noexcept;
// Stage timescale: the published playback speed (EditorConfig.playback_speed,
// clamped to 0.05..4) while a Stage session is live, else 1. It scales Stage
// Play shot, the Anim timeline, clips, cloth and weather; a fixed-step export
// slows the whole world through Export speed instead.
double editor_stage_playback_speed() noexcept;
// Native recorder state is separate from replay playback. Pausing a replay
// leaves its recorder open until Finish recording has drained it.
video::Status editor_recording_status() noexcept;
inline bool editor_recording_locks_cameras(video::State state) noexcept {
    return state == video::State::starting || state == video::State::recording ||
           state == video::State::finalizing;
}
// Current binding for one editor action (zeroed when unset/unavailable). Used
// by the overlay to render a key-cap hint without exposing the whole config.
EditorBinding editor_binding_snapshot(EditorAction action) noexcept;
// Published attach-camera schema offsets; false while no valid block arrived.
bool editor_attach_config(EditorAttachConfig& out) noexcept;
bool editor_follow_config(EditorFollowConfig& out) noexcept;
// Published framing-guide switch; false while no valid block has arrived.
// True whenever any guide (thirds, centre cross, safe frames) or a matte shows.
bool editor_framing_grid_enabled() noexcept;
// The published guide flags (cinema::decode_framing_flags), 0 while hidden.
std::uint32_t editor_framing_grid_flags() noexcept;
// Published cinematography settings; false while no valid block has arrived.
bool editor_cinema_config(cinema::Settings& out) noexcept;
// Live level-view request: levels the paused camera and restores the published
// normal framing. Consumed once per rendered manual frame; false when no
// request was pending or the editor does not own the live manual camera.
bool editor_apply_level_view(CameraPose& pose) noexcept;
// F8 viewport orbit (overlay thread): queue one middle-mouse orbit / pan /
// wheel-dolly step for the live paused manual camera. Refused unless the panel
// owns that camera (not playing, busy, recording or in a picker). Steps that
// arrive between two rendered frames merge.
bool editor_request_orbit(const OrbitStep& step) noexcept;
// Camera owner: apply and clear the pending orbit step on the live manual pose
// in the frame that renders it; false when none was pending.
bool editor_apply_orbit_view(CameraPose& pose) noexcept;
// Camera-preview PiP Jump / Swap (overlay thread): move the live paused
// manual camera to `pose` (a captured `lens_scale` > 0 is re-fit onto the
// pinned lens by the camera owner). Only the live pose changes: no saved
// camera, project state or Undo entry. Refused unless the panel owns that
// camera, like editor_request_orbit.
bool editor_request_pip_jump(const CameraPose& pose, double lens_scale) noexcept;
// Camera owner: apply and clear a pending jump in the frame that renders it.
bool editor_apply_pip_jump(CameraPose& pose, double& lens_scale) noexcept;
// Boundless RMB mouse-look (dolly_boundless_look.hpp). The overlay asks for
// the look while an RMB viewport fly or an in-PiP aim drag is held; the
// game's window thread clips and parks the hidden cursor and restores it to
// the press point on release. consume returns false (use io.MousePos deltas)
// unless relative raw-mouse counts drive the look.
void editor_set_boundless_rmb_look(bool on) noexcept;
bool editor_consume_boundless_look_delta(double& dx, double& dy) noexcept;
bool editor_boundless_look_engaged() noexcept;
// Any thread: withdraw the look and end it now, unclipping the cursor at once
// (overlay disable, device loss, shutdown, a lost editor connection and the
// window's destruction). The cursor returns to its anchor when called on the
// game window thread. True when a held look was released.
bool editor_force_release_boundless_rmb_look() noexcept;
// Window thread, once per game-window message (`message` a Win32 message
// id): engage, park or release the look. True when the message is a pointer
// move the overlay must not see (the parked cursor's warp or drift).
bool editor_boundless_look_window_tick(unsigned message) noexcept;
// Anim dock Camera Lock: while set, the camera owner replaces the live paused
// manual pose with the camera path evaluated at the Anim clock. Lock-free and
// default off. Flight, leaving the panel, an orbit/pan/dolly step, level view,
// Stop, playback, attach preview or leaving the Anim dock clear it; it never
// touches saved cameras, camera sessions, recording or Replay playback.
void editor_set_anim_camera_lock(bool locked) noexcept;
bool editor_anim_camera_lock() noexcept;
// Camera preview with cut strips: off (the default) follows the cut-assembled
// camera (VisualizationPath::evaluate_master); on previews only the camera
// being edited. Session state, lock-free.
void editor_set_anim_camera_solo(bool solo) noexcept;
bool editor_anim_camera_solo() noexcept;
// Published level-view config (binding and normal framing); false while no
// valid block has arrived.
bool editor_level_view_config(EditorLevelViewConfig& out) noexcept;
// The last accepted DLYAUD01 Anim audio block (null before the first one).
std::shared_ptr<const EditorAnimAudioConfig> editor_anim_audio_snapshot() noexcept;
// The last accepted DLYWAV01 high-resolution waveform (null before the first
// one, after an invalid block and once the session closes).
std::shared_ptr<const EditorAnimWaveConfig> editor_anim_wave_snapshot() noexcept;
// The last accepted DLYBUS01 multi-bus audio stems block (null before the first
// one, after an invalid block and once the session closes).
std::shared_ptr<const EditorAnimBusConfig> editor_anim_bus_snapshot() noexcept;
// The last accepted DLYFXF01 live FX filter block (null before the first one,
// after an invalid block and once the session closes).
std::shared_ptr<const fx_filter::Snapshot> editor_fx_filter_snapshot() noexcept;
// Test hook: replaces the published FX filter snapshot (null clears it).
void editor_set_fx_filter_snapshot_for_test(std::shared_ptr<const fx_filter::Snapshot> snapshot) noexcept;
// The last accepted DLYDWS01 replay loop / bookmark block (null before the
// first one, after an invalid block and once the session closes). Callers
// still check available(): a Stage or a closed replay publishes flags 0.
std::shared_ptr<const demo_workspace_wire::Snapshot> editor_demo_workspace_snapshot() noexcept;
// Wave 2 additive snapshots (DLYPFX02, DLYCAM02, DLYSHC01, DLYCUT02) decoded
// from the unused FX filter page tail with zero shared-memory mapping growth.
std::shared_ptr<const wave2::PostFxExt> editor_wave2_post_fx() noexcept;
std::shared_ptr<const wave2::CameraExt> editor_wave2_camera() noexcept;
std::shared_ptr<const wave2::ShaderCurvesWire> editor_wave2_shader_curves() noexcept;
std::shared_ptr<const wave2::CutAttachBlockWire> editor_wave2_cut_attach() noexcept;
// Test hook: replaces the published demo workspace snapshot (null clears it).
void editor_set_demo_workspace_snapshot_for_test(
    std::shared_ptr<const demo_workspace_wire::Snapshot> snapshot) noexcept;
// The replay loop chord for `key` (DLYDWS01 keys[], else the [ / ] / Shift+L /
// Alt+L / M defaults). vk 0: the action is unbound.
EditorBinding editor_replay_key(ReplayKey key) noexcept;
// The last accepted DLYPER01 Stage Collab page (null before the first one,
// after an invalid block and once the session closes).
std::shared_ptr<const CollabSnapshot> editor_collab_snapshot() noexcept;
// Test hook: replaces the published Collab snapshot (null clears it).
void editor_set_collab_snapshot_for_test(std::shared_ptr<const CollabSnapshot> snapshot) noexcept;
// The Scene Builder viewport chord for `key` (the published block, else the
// G / R / S / X / Y / Z default). vk 0: the action is cleared.
EditorBinding editor_scene_key(SceneKey key) noexcept;
// True when `vk` with the held modifiers matches one of the active Scene
// Builder chords selected by `mask` (bit i = SceneKey(i)) or one of the replay
// loop chords (bit kReplayKeyMaskShift + ReplayKey).
bool editor_scene_key_matches(unsigned vk, unsigned modifiers,
                              std::uint32_t mask = (1u << kSceneKeyCount) - 1u) noexcept;
// Published Object Picker config; false while no valid block has arrived.
bool editor_object_config(EditorObjectConfig& out) noexcept;
// Scene sandbox v2: the decoded and validated DLYSCN01 snapshot (normalized
// model source paths, per-row validation already applied). False while no valid
// block has arrived or the editor session is gone.
bool editor_scene_sandbox(SceneSandboxConfig& out) noexcept;
// Same snapshot without the 25 KiB copy; null while none is available.
std::shared_ptr<const SceneSandboxConfig> editor_scene_sandbox_snapshot() noexcept;
// Last accepted DLYRIG01 pose block (null before the editor publishes one).
std::shared_ptr<const rig::PoseConfig> editor_scene_rig_snapshot() noexcept;
// The last accepted DLYANM01 animation timeline (null before the first one).
std::shared_ptr<const anim::Timeline> editor_scene_anim_snapshot() noexcept;
// The last accepted DLYFX001 Stage FX cues (null before the first block).
std::shared_ptr<const stage_fx::Config> editor_stage_fx_snapshot() noexcept;
std::shared_ptr<const stage_fx::CpConfig> editor_stage_fx_cp_snapshot() noexcept;
// The last accepted DLYCON01 Stage constraints (null before the first block).
std::shared_ptr<const stage_constraints::Config> editor_stage_constraints_snapshot() noexcept;
// The last accepted DLYCUT01 cameras and cut strips (null before the first).
std::shared_ptr<const camera_cuts::Config> editor_camera_cuts_snapshot() noexcept;
// The last accepted DLYTME01 cut blends and speed curve keys (null before the
// first one, after an invalid block and once the session closes).
std::shared_ptr<const shot_timing::Config> editor_shot_timing_snapshot() noexcept;
// Test hook: replaces the published shot timing snapshot (null clears it).
void editor_set_shot_timing_snapshot_for_test(
    std::shared_ptr<const shot_timing::Config> snapshot) noexcept;
// Live sandbox runtime diagnostics for the overlay: module availability, world,
// spawned props/lights, loading and failed models, and the last error.
SceneSandboxRuntimeStatus editor_scene_sandbox_status() noexcept;
bool editor_camera_list(EditorCameraList& out) noexcept;
bool editor_bones_snapshot(EditorBones& out) noexcept;
// Latest native player roster; false while no valid block arrived.
bool editor_roster_snapshot(EditorRoster& out) noexcept;
// Sticky in-process map from replay controller entity index (1..64) to hero
// model path, plus worker-decoded hero portraits shared with the DX11 overlay.
void editor_record_player_hero(std::uint32_t controller_index, const char* model_path) noexcept;
void editor_clear_player_heroes() noexcept;
bool editor_player_hero_model(std::uint32_t controller_index, char* out,
                              std::size_t capacity) noexcept;
bool editor_has_hero_portrait(const char* model_path) noexcept;
void editor_store_hero_portrait(const char* model_path,
                                std::shared_ptr<const HeroPortrait> portrait) noexcept;
std::shared_ptr<const HeroPortrait> editor_hero_portrait(const char* model_path) noexcept;
// Raw CDemoPlayer::IsPaused() reported before Fast Replay's stream pause OR,
// carried in EditorStatus.reserved bits 8..9 so Python can sync external
// console demo_resume / demo_pause with DollyReplayServer.
constexpr std::uint32_t kEditorReservedVisMask = 0xFFu;
constexpr std::uint32_t kEditorReservedEnginePausedKnown = 0x100u;
constexpr std::uint32_t kEditorReservedEnginePaused = 0x200u;
void editor_set_engine_paused(bool known, bool paused) noexcept;
bool editor_enqueue(EditorAction action, double value = 0,
                    const CameraPose* pose_override = nullptr) noexcept;
// Free slots in the event ring right now (0 when it is full or busy). A
// gesture that queues several events checks this first so it is sent whole
// or not at all.
std::size_t editor_event_ring_free() noexcept;
bool editor_panel_visible() noexcept;
void editor_set_owner(EditorOwner owner) noexcept;
// Who owns input and the camera now (F7 flight, panel, F9 game UI, console...).
EditorOwner editor_owner() noexcept;
void editor_overlay_available(bool available) noexcept;
void editor_text_input_active(bool active) noexcept;
bool editor_install_input_hooks() noexcept;
void editor_worker_tick(unsigned char* mapping, bool connected) noexcept;
void editor_update_view(bool replay_ready, bool paused, bool manual, const CameraPose& pose,
                        double phase = 0, std::int32_t tick = 0, double horizontal_fov = 0,
                        std::uint32_t width = 0, std::uint32_t height = 0) noexcept;
bool flight_movement_active(unsigned view_flags, EditorOwner owner, bool input_owned) noexcept;
// Live Dolly Zoom ("Vertigo") fly mode (B-04): adjusting FOV via scroll wheel
// or live slider counter-translates the camera along its forward axis so
// d * tan(FOV/2) stays constant (no keyframes created or modified).
bool editor_dolly_zoom_enabled() noexcept;
double editor_dolly_zoom_distance() noexcept;
void editor_set_dolly_zoom(bool enabled, double distance) noexcept;
void editor_request_dolly_zoom_factor(double factor) noexcept;
// Absolute Vertigo target (pose[6] zoom, clamped 0.5..4). The flight step
// resolves it once against the live pose, so repeated requests before a game
// tick replace each other instead of compounding.
void editor_request_dolly_zoom_target(double target_zoom) noexcept;
// One Vertigo step planned without a pose: the lens zoom (pose[6]) and the
// subject distance after scaling the zoom by `factor` from `distance`. False
// (outputs untouched) for an invalid or no-op step. Shared by the live step
// below and the viewport's Shift + Scroll tracking, so repeated notches stay
// locked on the same subject plane.
inline bool dolly_zoom_plan(double zoom, double factor, double distance, double& next_zoom,
                            double& next_distance) noexcept {
    if (!std::isfinite(factor) || factor <= 0.0 || factor == 1.0 || !std::isfinite(zoom) ||
        zoom <= 0.0 || !std::isfinite(distance))
        return false;
    const double d0 = std::clamp(distance, 20.0, 20000.0);
    const double base = std::clamp(zoom, 0.5, 4.0);
    const double want = std::clamp(base * factor, 0.5, 4.0);
    if (std::abs(want - base) <= 1e-12)
        return false;
    // Exact Vertigo invariant: d * tan(FOV/2) == const, and tan(FOV/2) scales linearly with pose[6].
    next_distance = std::clamp(d0 * (base / want), 20.0, 20000.0);
    next_zoom = std::clamp(base * (d0 / next_distance), 0.5, 4.0);
    return true;
}
// Shift + Scroll subject distance along the camera's forward axis: a valid
// center-screen depth hit first, then the selected object, then `fallback`
// (the Camera drawer's Dolly Zoom distance, 300 u by default). A point behind
// or nearer than 20 u is no subject; the result is clamped to 20..20000.
inline double dolly_zoom_focus_distance(const CameraPose& pose, const double* hit,
                                        const double* selected, double fallback) noexcept {
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    const double pitch = pose[3] * kRad, yaw = pose[4] * kRad;
    const double forward[3]{std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw),
                            -std::sin(pitch)};
    for (const double* point : {hit, selected}) {
        if (!point)
            continue;
        double along = 0.0;
        for (int axis = 0; axis < 3; ++axis)
            along += (point[axis] - pose[std::size_t(axis)]) * forward[axis];
        if (std::isfinite(along) && along >= 20.0)
            return std::min(along, 20000.0);
    }
    return std::isfinite(fallback) ? std::clamp(fallback, 20.0, 20000.0) : 300.0;
}
// Shift + Scroll's center depth sample: usable only when it answers a
// center-screen request this flight made. `since` is the probe serial of the
// flight's first center request (0: none yet), `serial` the current request
// serial, `frame` the serial the sample answers. A sample left by any earlier
// request (a placement drag's pointer probe, a Left Alt surface move, an older
// flight) is never used however recent it is, and a stale one (more than 3
// requests old) neither.
inline bool dolly_zoom_probe_fresh(bool valid, std::uint64_t frame, std::uint64_t since,
                                   std::uint64_t serial) noexcept {
    return valid && since != 0 && frame >= since && frame <= serial && frame + 3 >= serial;
}
// A center depth sample that lands after the first notch already locked on the
// selection or the fallback distance re-projects the tracked subject once: the
// hit's distance along the current forward axis. False (distance untouched) for
// a hit behind the camera, nearer than 20 u, or not finite.
inline bool dolly_zoom_refine(const CameraPose& pose, const double hit[3],
                              double& distance) noexcept {
    if (!hit)
        return false;
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    const double pitch = pose[3] * kRad, yaw = pose[4] * kRad;
    const double forward[3]{std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw),
                            -std::sin(pitch)};
    double along = 0.0;
    for (int axis = 0; axis < 3; ++axis)
        along += (hit[axis] - pose[std::size_t(axis)]) * forward[axis];
    if (!std::isfinite(along) || along < 20.0)
        return false;
    distance = std::min(along, 20000.0);
    return true;
}
// Frames a locked-on-fallback subject keeps waiting for its center sample
// before the flight stops probing (a view with no readable depth).
inline constexpr int kDollyZoomRefineFrames = 30;
// Shift + Scroll during right-mouse viewport flight: one live Dolly Zoom step
// of the Panel's manual pose (no keyframes, no Undo entry, fly speed kept),
// queued like an orbit step. `distance` is the locked subject distance before
// this step; notches queued before a game frame compound from the first.
bool editor_request_dolly_zoom_step(double factor, double distance) noexcept;
inline void editor_apply_dolly_zoom_step(CameraPose& pose, double factor,
                                         double& distance) noexcept {
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    double next = 0.0, d1 = 0.0;
    if (!dolly_zoom_plan(pose[6], factor, distance, next, d1))
        return;
    const double d0 = std::clamp(distance, 20.0, 20000.0);
    const double pitch = pose[3] * kRad;
    const double yaw = pose[4] * kRad;
    const double cp = std::cos(pitch);
    const double fx = cp * std::cos(yaw);
    const double fy = cp * std::sin(yaw);
    const double fz = -std::sin(pitch);
    const double move = d0 - d1;
    pose[0] += fx * move;
    pose[1] += fy * move;
    pose[2] += fz * move;
    pose[6] = next;
    distance = d1;
}

void editor_integrate_flight(CameraPose& pose, double delta_seconds) noexcept;
void editor_reset_motion() noexcept;
#ifdef _WIN32
void editor_attach_window(HWND window) noexcept;
bool editor_window_message(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                           LRESULT& result) noexcept;
#endif
}
