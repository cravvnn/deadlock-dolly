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
#include "dolly_light_mount_wire.hpp"
#include "dolly_killfeed_wire.hpp"
#include "dolly_render_queue_wire.hpp"
#include "dolly_custom_mesh_dx11.hpp"
#include "dolly_film_wire.hpp"
#include "dolly_map_edit_wire.hpp"
#include "dolly_phys_shake_wire.hpp"
#include "dolly_pov_smooth_wire.hpp"
#include "dolly_proj_follow_wire.hpp"
#include "dolly_proj_follow_runtime.hpp"
#include "dolly_anim_layers.hpp"
#include "dolly_dense_anim.hpp"
#include "dolly_curve_sculpt.hpp"
#include "dolly_hero_portrait.hpp"
#include "dolly_actor_look_wire.hpp"
#include "dolly_dxr_sun_wire.hpp"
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
constexpr std::uint32_t kEditorCameraInterpShift = 7;
constexpr std::uint32_t kEditorCameraInterpMask = 3u << kEditorCameraInterpShift;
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
    LevelView,
    SeekCamera,
    SetVideoAeCamera,
    SetVideoUsdCamera,
    SetAttachVerticalAimLock,
    ExportBlenderScene,
    CancelBlenderScene,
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
    SetParticlePreset,
    SetParticleIntensity,
    SetLensRain,
    SetLensAmount,
    SetLensSize,
    SetLensSlide,
    SetLensTrails,
    SetLensRefraction,
    SetLensSoftness,
    SetWeatherHeroTracks,
    SetDebugView,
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
    SceneSandboxDuplicate,
    SceneSandboxClearAll,
    SceneSandboxToggleFavorite,
    SceneSandboxFocusCamera,
    SceneSandboxAimFromCamera,
    SceneSandboxRigControl,
    SceneSandboxRigBone,
    SceneSandboxRigReset,
    SceneSandboxRigPreset,
    SceneSandboxRigClip,
    SceneSandboxRigFreeze,
    SceneSandboxRigCloth,
    SceneSandboxRigDetail,
    // Limb IK (Rig drawer Pose page and the viewport IK handles), appended
    // strictly after 176: one limb's target, roll and on / off, the pelvis
    // offset, a section reset or one baked bone, plus a merge flag.
    SceneSandboxRigIk,
    SceneSandboxRigMeshGroups,
    SceneSandboxRigProp,
    SceneAnimTimeline,
    SceneAnimClip,
    SceneAnimPoseKey,
    SceneAnimMoveKey,
    SceneSandboxSetSoftness,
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
    SceneSandboxAttach,
    SceneAnimCamera,
    SceneAnimCut,
    SetStageMapEvents,
    SetVideoSfxRef,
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
    SceneAnimClipboard,
    // Weather surface extras (the Scene drawer's Lens and Weather sections),
    // appended strictly after 208 (editor_wire.SURFACE_ACTIONS): value 0..1, no
    // pose. The lens Motion reaction and the env pass's Wet ground; both ride in
    // the lens rain block's ABI 2 extras.
    SetLensMotionReaction,
    SetWetGround,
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
    SceneOpenFaceCapture,
    ToggleNoPopIn,
    SetFogClearIndoors,
    SetSkyTint,
    // Stage Collab (the Collab modal, tool strip pill, viewport soft-lock
    // drags), appended strictly after 217 (editor_wire.COLLAB_ACTIONS):
    // pose[0] the op (kCollabOpOpenDesktop .. kCollabOpDragLock), `value` and
    // pose[1..3] its arguments (editor_wire.COLLAB_OPS).
    CollabCommand,
    ToggleAutoExposureLock,
    SetExposurePin,
    SetVideoCleanWorldPlate,
    SetVideoLayerSky,
    SetPostFxToggle,
    SetPostFxScalar,
    SetPostFxWarpMode,
    SetPostFxLutPreset,
    BrowsePostFxLut,
    ResetPostFx,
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
    SceneAnimSpeed,
    SetVideoShutterSamples,
    SetVideoShutterAngle,
    PipCameraEdit,
    ReplayLiftToStage,
    ApplyCameraRig,
    // Keyframable Stage constraints & 1-click prop hand-off (L2-07 / DLYCON01),
    // appended strictly after 247 (editor_wire.STAGE_CONSTRAINT_ACTIONS):
    // value = slave object index (0..63) for Add/Handoff/Bake, or constraint id
    // (>=1) for SetInfluence/ToggleMute/Remove; pose[0] op (kConstraintOp*).
    SceneStageConstraint,
    SceneHeroTake,
    // Deterministic ragdoll pose settle capture (L2-14), appended strictly
    // after 249 (editor_wire.RAGDOLL_SETTLE_ACTIONS). Stage only: value = actor
    // index (0..63), pose[0] preset (0 drop, 1 forward, 2 back, 3 left, 4 right),
    // pose[1] impulse strength (0..1200 u/s).
    SceneRagdollSettle,
    SetWave2PostFx,
    SetWave2Camera,
    // Direct 3D viewport camera spline node drag commit (XG-L1-02): value =
    // keyframe index, pose[0..6] = x, y, z, pitch, yaw, roll, fov.
    MoveSplineNode,
    SetShaderCurve,
    // Attach-Camera config on a multi-cam ShotCamera slot (L1-08 / DLYCUT02).
    SetCutAttach,
    // Pose Library v2 partial-mask apply & thumbnail save (L2-09).
    ScenePoseLibraryV2,
    // Cinema HDR EXR & AOVs toggle/mode change from the in-game Export drawer:
    // value = field * 256 + val (0..5 booleans, 6 normal_mode 0..2, 7 compression 0..2).
    SetVideoAov,
    // Post-FX Optics (DLYPFX03: Moustache k1/k2, Glass-Edge CA/softness/rim/ring,
    // high-res still warp): value = op (0..4), pose[0..3] = parameters.
    SetPostFxOptics,
    // Per-camera-kind HUD preset toggle & assignment: value = kind * 16 + preset
    // (kind 0..3 free/path/follow/pov, preset 0..3 clean/clean_killfeed/broadcast/pov_full;
    // value = 256 / 257 toggles follows_camera_kind off/on).
    SetHudPreset,
    // Dead-Eyes Follow & Free-Aim settings on Bone/Eyes attach:
    // value = op (0 dead_eyes_mode 0..2, 1 free_aim 0..1, 2 respawn_mode 0..1), pose[0] = val.
    SetAttachDeadEyes,
    // Universal Click-Hero / World-Surface viewport pick commit (W1-10):
    // value packs (intent | kind<<8 | anchor<<12 | context_uid<<16); pose[0..6] target/hit data.
    ViewportPickCommit,
    // Stage + Replay Light Mount / Lock-On / Per-Light Hero-Only Isolation / Beam Haze (C3-1/C3-3):
    // value = object index (0..63), pose[0] = op (0..10), pose[1..5] = op parameters.
    SceneSandboxLightMount,
    // Native Clean Kill-Feed filters, Follow-only Projectile Follow, and Replay True POV (C3-4):
    // value = op (0..14), pose[0..3] = op parameters.
    SetKillFeedConfig,
    // Kara In-Game Export Queue Drawer actions (Drop 3: C4-4):
    RenderQueueAddCurrent,
    RenderQueuePauseResume,
    RenderQueueSkipJob,
    RenderQueueRetryJob,
    RenderQueueCancelAll,
    // Optical Sub-Frame Still & 4K-16K Tiled Still settings (Drop 3: C2-1/C2-2):
    SetOpticalStillConfig,
    // 14-Pin 3D Viewport Face Controls atomic commit (Drop 4: C5-5):
    // value = object index (0..63), pose[0..3] packed (detail_id+1, val+128) pairs,
    // pose[4] = pair count (1..8), pose[5] = 0, pose[6] = undo_merge_mode (0..2).
    SceneSandboxRigFacePins,
    // Visible IK Pole Diamonds (+-180 deg) & Zero-Pop Space Switching (Drop 4: C5-6):
    // value = object index (0..63), pose[0] = op | (limb << 4) | (space << 8) | (merge << 12)
    // (op 0: set pole pos, op 1: clear pole to roll, op 2: switch target space,
    // op 3: switch pole space), pose[1..3] = xyz (or roll in pose[1] for op 1),
    // pose[4] = target uid (Object space), pose[5] = bone_key (Object space), pose[6] = 0.
    SceneSandboxRigIkSpace,
    // Drop 6 Track A: Custom .glb/.obj meshes & procedural 3D Text (C6-2/C6-3):
    //   272 SceneSandboxPlaceMesh: value 0 = open desktop import, 1 = place 3D Text,
    //       >=2 = place custom catalog index (value - 2); pose[0..2] = world pos, pose[3] = yaw.
    //   273 SceneSandboxSetMeshLook: value = placed index (0..63), pose[0] = op (0 shader/unlit,
    //       1 emissive rgb+intensity, 2 roughness/metallic/outline, 3 text3d geom/font,
    //       4 text3d content replace chunks, 5 text3d content append chunks).
    SceneSandboxPlaceMesh,
    SceneSandboxSetMeshLook,
    // Drop 5 (C4-5/C4-6): Multi-Shot .dlyfilm Strip & 4-Way Hot Switcher:
    //   274 FilmStripAction: value = op (0 add_current, 1 jump_shot, 2 move_shot,
    //       3 cycle_transition, 4 remove_shot, 5 queue_stitch, 6 export_nle, 7 toggle_enabled),
    //       pose[0] = shot_hash (or nle kind for op 6), pose[1..2] = delta / transition params.
    FilmStripAction,
    // Replace selected camera's view AND move it to the current timeline moment:
    //   275 ReplaceTime: value = rendered horizontal FOV (0 legacy), pose = current camera pose.
    ReplaceTime,
    // Set shot path curve interpolation mode from the in-game Camera drawer:
    //   276 SetCameraInterpolation,: value = 0 Track | 1 Spline | 2 Smooth | 3 Linear.
    SetCameraInterpolation,
    // Drop 7A (C5-1..C5-4): Animation Layers & S2FM Feathered SO(3) Curve Sculpting:
    //   277 SceneAnimLayer: value = uid (character PlacedObject.uid), pose[0] = op
    //       (kAnimLayerOpAdd..kAnimLayerOpResetKeys), pose[1] = layer_id (0 = Base),
    //       pose[2..6] = op parameters (mode/mask/weight/time/easing/order/key_id).
    //   278 SceneCurveSculpt: value = uid (0 = active camera), pose[0] = packed
    //       (target_kind | filter_kind<<4 | falloff_kind<<8 | channel_idx<<12),
    //       pose[1] = layer_id (0 = Base), pose[2] = bone_key_or_detail,
    //       pose[3..6] = t0, t1, t2, t3 (strength encoded via pose[0] bits 20..31 as 0..2000).
    SceneAnimLayer,
    SceneCurveSculpt,
    // Wave D1 + C8-1 + Interactive Map Editing (Actions 279..284):
    //   279 SetPovSmoothing: D1-1 zero-phase lookahead POV smoothing params.
    //   280 SetPhysicalShake: D1-2 unified physical shake rig + timeline knocks.
    //   281 SetProjectileFollowV2: D1-4 ability slots 1-4, blend/hold, particle-CP fallback, ADS aiming, invert_map.
    //   282 MapEditAction: D1-4 + interactive map pieces & map lamp mute/transform/restore.
    //   283 ExportVnmClipMod: C8-1 Stage hero .vnmclip_c override .vpk export request.
    //   284 UnifiedTimelineHistory: D1-5 EditOrder::Clock cross-dock undo/redo/group op.
    SetPovSmoothing,
    SetPhysicalShake,
    SetProjectileFollowV2,
    MapEditAction,
    ExportVnmClipMod,
    UnifiedTimelineHistory,
    // Frontier D2 (Actions 285..287):
    //   285 SetActorLook: C8-2 per-instance actor shader look (DLYMAT01).
    //   286 ReservedVdbVolume: parked slot keeping Action 287 stable.
    //   287 SetDxrSun: C8-3 DXR 1.1 / depth-raymarch adjustable sun shadows (DLYDXR01).
    SetActorLook,
    ReservedVdbVolume,
    SetDxrSun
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
                  static_cast<std::uint32_t>(EditorAction::ScenePoseLibraryV2) == 256 &&
                  static_cast<std::uint32_t>(EditorAction::SetVideoAov) == 257 &&
                  static_cast<std::uint32_t>(EditorAction::SetPostFxOptics) == 258 &&
                  static_cast<std::uint32_t>(EditorAction::SetHudPreset) == 259 &&
                  static_cast<std::uint32_t>(EditorAction::SetAttachDeadEyes) == 260 &&
                  static_cast<std::uint32_t>(EditorAction::ViewportPickCommit) == 261 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxLightMount) == 262 &&
                  static_cast<std::uint32_t>(EditorAction::SetKillFeedConfig) == 263 &&
                  static_cast<std::uint32_t>(EditorAction::RenderQueueAddCurrent) == 264 &&
                  static_cast<std::uint32_t>(EditorAction::RenderQueuePauseResume) == 265 &&
                  static_cast<std::uint32_t>(EditorAction::RenderQueueSkipJob) == 266 &&
                  static_cast<std::uint32_t>(EditorAction::RenderQueueRetryJob) == 267 &&
                  static_cast<std::uint32_t>(EditorAction::RenderQueueCancelAll) == 268 &&
                  static_cast<std::uint32_t>(EditorAction::SetOpticalStillConfig) == 269 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxRigFacePins) == 270 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxRigIkSpace) == 271 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxPlaceMesh) == 272 &&
                  static_cast<std::uint32_t>(EditorAction::SceneSandboxSetMeshLook) == 273 &&
                  static_cast<std::uint32_t>(EditorAction::FilmStripAction) == 274 &&
                  static_cast<std::uint32_t>(EditorAction::ReplaceTime) == 275 &&
                  static_cast<std::uint32_t>(EditorAction::SetCameraInterpolation) == 276 &&
                  static_cast<std::uint32_t>(EditorAction::SceneAnimLayer) == 277 &&
                  static_cast<std::uint32_t>(EditorAction::SceneCurveSculpt) == 278 &&
                  static_cast<std::uint32_t>(EditorAction::SetPovSmoothing) == 279 &&
                  static_cast<std::uint32_t>(EditorAction::SetPhysicalShake) == 280 &&
                  static_cast<std::uint32_t>(EditorAction::SetProjectileFollowV2) == 281 &&
                  static_cast<std::uint32_t>(EditorAction::MapEditAction) == 282 &&
                  static_cast<std::uint32_t>(EditorAction::ExportVnmClipMod) == 283 &&
                  static_cast<std::uint32_t>(EditorAction::UnifiedTimelineHistory) == 284 &&
                  static_cast<std::uint32_t>(EditorAction::SetActorLook) == 285 &&
                  static_cast<std::uint32_t>(EditorAction::ReservedVdbVolume) == 286 &&
                  static_cast<std::uint32_t>(EditorAction::SetDxrSun) == 287,
              "Stable Wave 1..Drop 7A, Wave D1, C8-1, and Frontier D2 editor action IDs");
constexpr EditorAction kEditorActionLast = EditorAction::SetDxrSun;
static_assert(static_cast<std::uint32_t>(kEditorActionLast) == 287, "Last editor action ID");
constexpr std::uint32_t kAnimLayerOpAdd = 0, kAnimLayerOpDelete = 1,
                        kAnimLayerOpSelect = 2, kAnimLayerOpSetMode = 3,
                        kAnimLayerOpSetMask = 4, kAnimLayerOpSetWeight = 5,
                        kAnimLayerOpToggleMute = 6, kAnimLayerOpToggleSolo = 7,
                        kAnimLayerOpToggleLock = 8, kAnimLayerOpMoveOrder = 9,
                        kAnimLayerOpSetWeightKey = 10, kAnimLayerOpDeleteWeightKey = 11,
                        kAnimLayerOpBakeDown = 12, kAnimLayerOpMergeAll = 13,
                        kAnimLayerOpDuplicate = 14, kAnimLayerOpResetKeys = 15,
                        kAnimLayerOpKeyPose = 16, kAnimLayerOpDeletePoseKey = 17,
                        kAnimLayerOpRetimePoseKey = 18, kAnimLayerOpSetPoseKeyEasing = 19,
                        kAnimLayerOpSetPoseKeyFace = 20, kAnimLayerOpSetPoseKeyBone = 21,
                        kAnimLayerOpCount = 22;
constexpr std::uint32_t kCurveSculptTargetCamera = 0, kCurveSculptTargetMove = 1,
                        kCurveSculptTargetBone = 2, kCurveSculptTargetFace = 3,
                        kCurveSculptTargetCount = 4;
constexpr unsigned kEditorAovFieldBeautyHdr = 0, kEditorAovFieldPlayersHdr = 1,
                   kEditorAovFieldEmission = 2, kEditorAovFieldShadows = 3,
                   kEditorAovFieldShadowAo = 4, kEditorAovFieldMultipart = 5,
                   kEditorAovFieldNormalMode = 6, kEditorAovFieldCompression = 7,
                   kEditorAovFieldCryptoHero = 8, kEditorAovFieldCryptoObject = 9,
                   kEditorAovFieldCryptoMaterial = 10,
                   kEditorAovFieldShutterProfile = 11, kEditorAovFieldShutterCentered = 12,
                   kEditorAovFieldShutterLinear = 13, kEditorAovFieldOdtMode = 14,
                   kEditorAovFieldLutShaper = 15,
                   kEditorAovFieldWorldHideShadows = 16, kEditorAovFieldLayerNpcs = 17,
                   kEditorAovFieldPlayersEdgeAa = 18,
                   kEditorAovFieldGameAudio = 19, kEditorAovFieldReconstructedAudio = 20,
                   kEditorAovFieldCount = 21;
constexpr bool editor_aov_action_valid(double value) noexcept {
    if (!(value >= 0.0 && value < double(kEditorAovFieldCount * 256u)))
        return false;
    const auto code = static_cast<std::uint32_t>(value);
    if (static_cast<double>(code) != value)
        return false;
    const std::uint32_t field = code / 256u;
    const std::uint32_t val = code % 256u;
    if (field <= kEditorAovFieldMultipart ||
        (field >= kEditorAovFieldCryptoHero && field <= kEditorAovFieldCryptoMaterial) ||
        field == kEditorAovFieldShutterCentered || field == kEditorAovFieldShutterLinear ||
        field >= kEditorAovFieldWorldHideShadows)
        return val <= 1u;
    if (field == kEditorAovFieldOdtMode)
        return val <= 3u;
    return val <= 2u;
}
static_assert(editor_aov_action_valid(0.0) && editor_aov_action_valid(1.0) &&
                  !editor_aov_action_valid(2.0) &&
                  editor_aov_action_valid(double(kEditorAovFieldNormalMode * 256u + 2u)) &&
                  !editor_aov_action_valid(double(kEditorAovFieldNormalMode * 256u + 3u)) &&
                  editor_aov_action_valid(double(kEditorAovFieldCompression * 256u + 2u)) &&
                  editor_aov_action_valid(double(kEditorAovFieldCryptoHero * 256u + 1u)) &&
                  !editor_aov_action_valid(double(kEditorAovFieldCryptoHero * 256u + 2u)) &&
                  editor_aov_action_valid(double(kEditorAovFieldCryptoMaterial * 256u + 1u)) &&
                  editor_aov_action_valid(double(kEditorAovFieldShutterProfile * 256u + 2u)) &&
                  !editor_aov_action_valid(double(kEditorAovFieldShutterProfile * 256u + 3u)) &&
                  editor_aov_action_valid(double(kEditorAovFieldShutterCentered * 256u + 1u)) &&
                  editor_aov_action_valid(double(kEditorAovFieldShutterLinear * 256u + 1u)) &&
                  editor_aov_action_valid(double(kEditorAovFieldOdtMode * 256u + 3u)) &&
                  !editor_aov_action_valid(double(kEditorAovFieldOdtMode * 256u + 4u)) &&
                  editor_aov_action_valid(double(kEditorAovFieldLutShaper * 256u + 2u)) &&
                  editor_aov_action_valid(double(kEditorAovFieldWorldHideShadows * 256u + 1u)) &&
                  !editor_aov_action_valid(double(kEditorAovFieldWorldHideShadows * 256u + 2u)) &&
                  editor_aov_action_valid(double(kEditorAovFieldLayerNpcs * 256u + 1u)) &&
                  editor_aov_action_valid(double(kEditorAovFieldPlayersEdgeAa * 256u + 1u)) &&
                  editor_aov_action_valid(double(kEditorAovFieldGameAudio * 256u + 1u)) &&
                  !editor_aov_action_valid(double(kEditorAovFieldGameAudio * 256u + 2u)) &&
                  editor_aov_action_valid(double(kEditorAovFieldReconstructedAudio * 256u + 1u)) &&
                  !editor_aov_action_valid(double(kEditorAovFieldReconstructedAudio * 256u + 2u)) &&
                  !editor_aov_action_valid(double(kEditorAovFieldCount * 256u)),
              "EditorAction::SetVideoAov encoding");
constexpr std::uint32_t kConstraintOpAdd = 0, kConstraintOpHandoff = 1,
                        kConstraintOpSetInfluence = 2, kConstraintOpToggleMute = 3,
                        kConstraintOpRemove = 4, kConstraintOpBake = 5,
                        kConstraintOpCount = 6;
constexpr std::uint32_t kHeroTakeOpStart = 0, kHeroTakeOpStopBake = 1,
                        kHeroTakeOpCancel = 2, kHeroTakeOpCount = 3;
// Optional flags packed in SceneHeroTake pose[1] (0 = Full-body 30 Hz + VFX):
constexpr std::uint32_t kHeroTakeOptPoseKeys = 1u << 0;
constexpr std::uint32_t kHeroTakeOptNoVfx = 1u << 1;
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
constexpr double kAnimAudioRenameChunkLimit = 281474976710656.0;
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
    case A::SceneSandboxFocusCamera:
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
    case A::SetPostFxOptics:
    case A::SetAttachDeadEyes:
    case A::ViewportPickCommit:
    case A::SceneSandboxLightMount:
    case A::SetKillFeedConfig:
    case A::RenderQueueSkipJob:
    case A::RenderQueueRetryJob:
    case A::SetOpticalStillConfig:
    case A::SceneSandboxPlaceMesh:
    case A::SceneSandboxSetMeshLook:
    case A::FilmStripAction:
    case A::SceneSandboxRigFacePins:
    case A::SceneSandboxRigIkSpace:
    case A::SceneAnimLayer:
    case A::SceneCurveSculpt:
    case A::SetPovSmoothing:
    case A::SetPhysicalShake:
    case A::SetProjectileFollowV2:
    case A::MapEditAction:
    case A::ExportVnmClipMod:
    case A::UnifiedTimelineHistory:
    case A::SetActorLook:
    case A::SetDxrSun:
        return true;
    default:
        return false;
    }
}
static_assert(editor_action_accepts_pose(EditorAction::SetCameraEase) &&
                  editor_action_accepts_pose(EditorAction::SceneAnimClipboard) &&
                  editor_action_accepts_pose(EditorAction::SetPostFxOptics) &&
                  editor_action_accepts_pose(EditorAction::SetAttachDeadEyes) &&
                  editor_action_accepts_pose(EditorAction::ViewportPickCommit) &&
                  editor_action_accepts_pose(EditorAction::SceneSandboxRigFacePins) &&
                  editor_action_accepts_pose(EditorAction::SceneSandboxRigIkSpace) &&
                  editor_action_accepts_pose(EditorAction::SceneAnimLayer) &&
                  editor_action_accepts_pose(EditorAction::SceneCurveSculpt) &&
                  editor_action_accepts_pose(EditorAction::SceneSandboxFocusCamera) &&
                  editor_action_accepts_pose(EditorAction::SetPovSmoothing) &&
                  editor_action_accepts_pose(EditorAction::SetPhysicalShake) &&
                  editor_action_accepts_pose(EditorAction::SetProjectileFollowV2) &&
                  editor_action_accepts_pose(EditorAction::MapEditAction) &&
                  editor_action_accepts_pose(EditorAction::ExportVnmClipMod) &&
                  editor_action_accepts_pose(EditorAction::UnifiedTimelineHistory) &&
                  editor_action_accepts_pose(EditorAction::SetActorLook) &&
                  editor_action_accepts_pose(EditorAction::SetDxrSun),
              "Pose-carrying editor actions must be accepted by editor_enqueue");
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
    std::uint32_t playback_flags;
    double playback_speed;
    std::uint32_t playback_rate;
    EditorBinding reshade_binding;
    // Export (recording) settings, published by the desktop Export tab so the
    // in-game Export page can display and change them. These reuse the previous
    // 16 reserved bytes, so the editor ABI and struct size are unchanged.
    std::uint16_t video_fps, video_bitrate_mbps;
    std::uint8_t video_encoder, video_flags;
    float video_speed;
    float pov_duration;
    std::uint8_t camera_export_flags;
    std::uint8_t scene_appearance_flags;
};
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
constexpr unsigned kEditorConfigShutterSamplesShift = 8;
constexpr unsigned kEditorConfigShutterAngleShift = 11;
constexpr unsigned kEditorConfigShutterProfileShift = 13;
constexpr unsigned kEditorConfigShutterCenteredShift = 15;
constexpr std::uint32_t kEditorConfigShutterMask = 0xFFu << kEditorConfigShutterSamplesShift;
// Bits 16..31 carry the Cinema HDR EXR, Cryptomatte, linear shutter, and ODT
// export toggles and modes without growing EditorConfig:
//   16 beauty_hdr, 17 players_hdr, 18 emission, 19 shadows, 20 shadow_ao,
//   21 multipart, 22..23 normal_mode (0..2), 24..25 compression (0..2),
//   26 crypto_hero, 27 crypto_object, 28 crypto_material,
//   29 shutter_linear, 30..31 odt_mode (0..3).
constexpr std::uint32_t kEditorConfigVideoGameAudio = 1u << 1;
constexpr std::uint32_t kEditorConfigVideoReconstructedAudio = 1u << 2;
constexpr unsigned kEditorConfigAovShift = 16;
constexpr std::uint32_t kEditorConfigAovMask = 0xFFFFu << kEditorConfigAovShift;
constexpr bool editor_config_flags_valid(std::uint32_t flags) noexcept {
    return (flags & ~(1u | kEditorConfigVideoGameAudio | kEditorConfigVideoReconstructedAudio |
                      kEditorConfigShutterMask | kEditorConfigAovMask)) == 0 &&
           ((flags >> kEditorConfigShutterProfileShift) & 3u) <= 2u &&
           ((flags >> 22) & 3u) <= 2u && ((flags >> 24) & 3u) <= 2u;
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
constexpr std::uint32_t editor_shutter_profile(std::uint32_t flags) noexcept {
    const auto p = (flags >> kEditorConfigShutterProfileShift) & 3u;
    return p <= 2u ? p : 0u;
}
constexpr bool editor_shutter_centered(std::uint32_t flags) noexcept {
    return ((flags >> kEditorConfigShutterCenteredShift) & 1u) != 0;
}
static_assert(editor_shutter_samples(0) == 1 && editor_shutter_angle(0) == 180 &&
                  editor_shutter_samples(2u << 8) == 8 && editor_shutter_angle(2u << 11) == 360 &&
                  editor_shutter_samples(7u << 8) == 1 && editor_shutter_angle(3u << 11) == 180 &&
                  editor_shutter_profile(1u << 13) == 1u && editor_shutter_centered(1u << 15) &&
                  editor_config_flags_valid(1u | kEditorConfigVideoGameAudio |
                                            kEditorConfigVideoReconstructedAudio |
                                            (0x1Fu << 8) | (2u << 13) | (1u << 15)) &&
                  editor_config_flags_valid((0x3Fu << 16) | (2u << 22) | (2u << 24) |
                                            (0x3Fu << 26)) &&
                  !editor_config_flags_valid(3u << 13) &&
                  !editor_config_flags_valid(3u << 22) && !editor_config_flags_valid(3u << 24) &&
                  !editor_config_flags_valid(8u),
              "EditorConfig.flags motion-blur, AOV, Cryptomatte, audio, and ODT bits");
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
constexpr std::size_t kEditorCitadelDofOffset = kEditorDofOffset + sizeof(EditorDofConfig);
struct EditorCitadelDofConfig {
    char magic[8];
    std::uint32_t sequence, abi, available, enabled;
    double sensor_size, focus_distance;
};
constexpr std::size_t kEditorAttachOffset =
    kEditorCitadelDofOffset + sizeof(EditorCitadelDofConfig);
struct EditorAttachConfig {
    char magic[8];
    std::uint32_t sequence, abi, flags, reserved;
    std::uint64_t model;
    std::uint32_t offsets[8];
    // ABI 3 uses reserved2 for source blend milliseconds (0..10000).
    std::uint32_t handle, entity_id, target_index, point, hide, reserved2;
    // ABI 5: hide bit 0 hides the model; bit 1 enables approximate clearance.
    // ABI 6: bit 2 uses composed orientation; bit 3 locks vertical aim.
    // ABI 7: bit 4 dead-eyes hold, bit 5 dead-eyes ragdoll, bit 6 free-aim;
    //        reserved carries optional C_BaseEntity.m_lifeState offset (0 or 8..0x8000).
    double offset[6];
    double smoothing;
    std::uint32_t attached_keys, key_count;
    std::uint32_t snap_request;
    std::uint64_t bone_hash;
    char bone_name[64];
};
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
    std::uint32_t sequence, abi, count, flags;
    EditorRosterEntry players[kEditorRosterPlayers];
};
constexpr std::size_t kEditorAttachResultOffset = kEditorRosterOffset + sizeof(EditorRoster);
constexpr std::uint32_t kEditorAttachResultAbi = 1;
struct EditorAttachResult {
    char magic[8];
    std::uint32_t sequence, abi, flags, reserved;
    std::uint32_t handle, entity_index, point, reserved2;
    std::uint64_t model;
    double offset[6];
    double smoothing;
};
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
// Optional live local-pawn feet telemetry for Stage Live Hero Take recording.
// Sits in the unused gap between follow-anchor diagnostics (ends +23144) and
// kEditorCameraListOffset (+23360) with zero ABI or offset changes.
constexpr std::size_t kLocalPawnPoseOffset = 2 * 1024 * 1024 + 23168;
constexpr std::uint32_t kLocalPawnPoseAbi = 1;
constexpr std::uint32_t kLocalPawnValid = 1u;
constexpr std::uint32_t kLocalPawnEyeZValid = 2u;
constexpr std::uint32_t kLocalPawnAnglesValid = 4u;
struct LocalPawnPose {
    char magic[8];
    std::uint32_t sequence, abi, flags, handle;
    double origin[3];
    float angles[3];
    float eye_z;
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
constexpr std::size_t kEditorDebugViewOffset = 2 * 1024 * 1024 + 60032;
constexpr std::uint32_t kEditorDebugViewAbi = 1;
constexpr std::uint32_t kEditorDebugViewCount = 12;
struct EditorDebugViewConfig {
    char magic[8];
    std::uint32_t sequence, abi, view, flags;
};
static_assert(sizeof(EditorDebugViewConfig) == 24, "Python debug view config layout");
static_assert(offsetof(EditorDebugViewConfig, sequence) == 8, "Seqlocked block layout");
static_assert(kEditorDebugViewOffset >= kEditorCinematicOffset + sizeof(EditorCinematicStatus),
              "Debug view config follows cinematic status");
static_assert(kEditorDebugViewOffset + sizeof(EditorDebugViewConfig) <= 2 * 1024 * 1024 + 61440,
              "Debug view config fits the existing mapping");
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
    std::uint32_t shape;
    std::uint64_t model;
    float position[3];
    float angles[3];
    float scale;
};
struct EditorObjectConfig {
    char magic[8];
    std::uint32_t sequence, abi, flags, count;
    std::int32_t selected;
    std::uint32_t reserved;
    double distance;
    EditorObjectItem items[kEditorObjectCount];
};
#pragma pack(pop)
static_assert(sizeof(EditorObjectItem) == 40, "Object item layout must match Python");
static_assert(sizeof(EditorObjectConfig) == 32 + 8 + 64 * 40, "Object config layout");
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
// Editor -> native DLYFLM01 Multi-Shot Film Strip page (8 KiB) strictly after DLYMSH01.
static_assert(kEditorFilmStripOffset == film_wire::kOffset &&
                  kEditorFilmStripOffset + film_wire::kPageBytes <= kMappingBytes,
              "DLYFLM01 offset matches dolly/film_wire.py and fits kMappingBytes");
// Editor -> native DLYFX003 Stage FX Extended Cue Overflow (16 KiB, cues 32..95).
static_assert(kEditorStageFxExtOffset == stage_fx::kExtOffset &&
                  sizeof(stage_fx::ExtWireBlock) <= stage_fx::kExtPageBytes &&
                  kEditorStageFxExtOffset + stage_fx::kExtPageBytes <= kMappingBytes,
              "DLYFX003 offset matches dolly/stage_fx.py and fits kMappingBytes");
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
    std::uint32_t last_owner_handle, rigged_characters;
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
    std::uint32_t remote_play_seq;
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
    std::uint8_t bus;
    std::uint8_t flags;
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
constexpr std::size_t kEditorPropProbeOffset = kEditorObjectStatusOffset + sizeof(EditorObjectStatus);
constexpr std::uint32_t kEditorPropProbeAbi = 1;
#pragma pack(push, 1)
struct EditorPropProbeConfig {
    char magic[8];                 // "DLYPRP01"
    std::uint32_t sequence, abi, request, reserved;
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
static_assert(sizeof(LocalPawnPose) == 64, "Python local pawn pose layout");
static_assert(offsetof(LocalPawnPose, sequence) == 8, "Seqlocked local pawn block");
static_assert(kLocalPawnPoseOffset >= kEditorFollowOffset + sizeof(EditorFollowConfig) + 64 &&
                  kLocalPawnPoseOffset + sizeof(LocalPawnPose) <= kEditorCameraListOffset,
              "Local pawn pose fits between follow diagnostics and camera list");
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
struct EditorSnapshot {
    EditorOwner owner = EditorOwner::Disabled;
    bool enabled = false, focused = false, manual_active = false, ready = false, paused = false,
         overlay_available = false, input_available = false;
    bool stage = false;
    std::uint32_t selected_camera = 0, camera_count = 0, dropped_events = 0;
    double speed = 400, sensitivity = .08, phase = 0, duration = 0, playhead = 0;
    std::int32_t tick = 0;
    bool playing = false, busy = false, pause_after_capture = false, hero_take_recording = false;
    std::uint32_t replay_lift_state = 0;
    std::uint32_t camera_interpolation = 0;
    std::uint8_t scene_appearance_flags = 0;
    double exposure_pin = 0.0;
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
    bool blender_exporting = false;
    bool video_sfx_ref = false;
    bool video_game_audio = false;
    bool video_reconstructed_audio = false;
    bool video_clean_world_plate = false;
    bool video_world_hide_shadows = false;
    bool video_layer_npcs = false;
    bool video_players_edge_aa = true;
    bool video_layer_sky = false;
    bool video_aov_beauty_hdr = false;
    bool video_aov_players_hdr = false;
    bool video_aov_emission = false;
    bool video_aov_shadows = false;
    bool video_aov_shadow_ao = false;
    bool video_aov_multipart = false;
    bool video_aov_crypto_hero = false;
    bool video_aov_crypto_object = false;
    bool video_aov_crypto_material = false;
    std::uint32_t video_aov_normal_mode = 0;
    std::uint32_t video_aov_compression = 0;
    std::uint32_t video_shutter_samples = 1;
    std::uint32_t video_shutter_angle = 180;
    std::uint32_t video_shutter_profile = 0;
    bool video_shutter_centered = false;
    bool video_shutter_linear = false;
    std::uint32_t video_odt_mode = 0;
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
    int confetti_preset = 0;
    double confetti_intensity = 1.0;
    bool follow_available = false, follow_active = false, follow_pending = false,
         replay_show_hud = false, follow_custom_offsets = false, follow_hero_chase = false,
         follow_steady_crouch = false;
    bool hud_follows_camera_kind = true;
    std::uint8_t hud_presets[4]{0, 0, 0, 3};
    double follow_distance = 135, follow_shoulder = 34, follow_height = 0;
    bool attach_available = false, attach_selected = false, attach_hide = true;
    bool attach_auto_clearance = false, attach_lock_vertical_aim = false;
    bool attach_dead_eyes_hold = false, attach_dead_eyes_ragdoll = false, attach_free_aim = false;
    bool attach_preview = false, bone_picker = false;
    std::uint32_t attach_point = 0, attach_target_index = 0, roster_count = 0;
    char attach_bone[65]{};
    double attach_offsets[6] = {}, attach_smoothing = 0, source_blend = 0;
    std::uint32_t attach_keys = 0, shot_keys = 0;
    bool object_picker = false;
    std::uint32_t object_count = 0;
    std::int32_t object_selected = -1;
    double object_distance = 600.0;
    EditorObjectItem object_items[kEditorObjectCount]{};
    char shot_name[96]{}, message[128]{};
};
EditorSnapshot editor_snapshot() noexcept;
bool editor_stage_mode() noexcept;
std::uint32_t editor_stage_fixed_step_fps() noexcept;
std::uint32_t editor_stage_shutter_sub_steps() noexcept;
double editor_stage_playback_speed() noexcept;
video::Status editor_recording_status() noexcept;
inline bool editor_recording_locks_cameras(video::State state) noexcept {
    return state == video::State::starting || state == video::State::recording ||
           state == video::State::finalizing;
}
inline video::Status editor_merge_player_capture_status(video::Status st, bool capture_active,
                                                        std::uint64_t frames,
                                                        std::uint64_t first_qpc,
                                                        std::uint64_t qpc_freq,
                                                        std::uint64_t now_qpc) noexcept {
    if (!editor_recording_locks_cameras(st.state) && capture_active) {
        st.state = video::State::recording;
        st.frames_written = frames;
        st.first_qpc = first_qpc;
        st.qpc_frequency = qpc_freq;
        if (first_qpc && qpc_freq && now_qpc >= first_qpc) {
            const std::uint64_t ticks = now_qpc - first_qpc;
            st.duration_100ns = (ticks / qpc_freq) * 10000000ULL +
                                ((ticks % qpc_freq) * 10000000ULL) / qpc_freq;
        }
    }
    return st;
}
EditorBinding editor_binding_snapshot(EditorAction action) noexcept;
bool editor_attach_config(EditorAttachConfig& out) noexcept;
bool editor_follow_config(EditorFollowConfig& out) noexcept;
bool editor_framing_grid_enabled() noexcept;
std::uint32_t editor_framing_grid_flags() noexcept;
bool editor_cinema_config(cinema::Settings& out) noexcept;
bool editor_apply_level_view(CameraPose& pose) noexcept;
bool editor_request_orbit(const OrbitStep& step) noexcept;
bool editor_apply_orbit_view(CameraPose& pose) noexcept;
bool editor_request_pip_jump(const CameraPose& pose, double lens_scale) noexcept;
bool editor_apply_pip_jump(CameraPose& pose, double& lens_scale) noexcept;
void editor_set_boundless_rmb_look(bool on) noexcept;
bool editor_consume_boundless_look_delta(double& dx, double& dy) noexcept;
bool editor_boundless_look_engaged() noexcept;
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
// Ephemeral hover-to-blink state for the Live FX filter (zero project mutation).
void editor_set_fx_hover_blink(std::uint64_t hash, const char* path) noexcept;
bool editor_fx_hover_blink_active() noexcept;
bool editor_fx_hover_suppressed(const char* path) noexcept;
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
EditorBinding editor_scene_key(SceneKey key) noexcept;
bool editor_scene_key_matches(unsigned vk, unsigned modifiers,
                              std::uint32_t mask = (1u << kSceneKeyCount) - 1u) noexcept;
bool editor_object_config(EditorObjectConfig& out) noexcept;
// Scene sandbox v2: the decoded and validated DLYSCN01 snapshot (normalized
// model source paths, per-row validation already applied). False while no valid
// block has arrived or the editor session is gone.
bool editor_scene_sandbox(SceneSandboxConfig& out) noexcept;
std::shared_ptr<const SceneSandboxConfig> editor_scene_sandbox_snapshot() noexcept;
// Last accepted DLYRIG01 pose block (null before the editor publishes one).
std::shared_ptr<const rig::PoseConfig> editor_scene_rig_snapshot() noexcept;
// The last accepted DLYANM01 animation timeline (null before the first one).
std::shared_ptr<const anim::Timeline> editor_scene_anim_snapshot() noexcept;
// The last accepted DLYLAY01 animation layer stack (null before the first one).
std::shared_ptr<const anim_layers::LayerStack> editor_anim_layers_snapshot() noexcept;
void editor_set_anim_layers_snapshot_for_test(
    std::shared_ptr<const anim_layers::LayerStack> snapshot) noexcept;
// The last accepted DLYDNS01 dense animation sidecar bundle (null if absent).
std::shared_ptr<const dense_anim::DenseBundle> editor_dense_anim_snapshot() noexcept;
void editor_set_dense_anim_snapshot_for_test(
    std::shared_ptr<const dense_anim::DenseBundle> snapshot) noexcept;
// The last accepted DLYFX001 Stage FX cues (null before the first block).
std::shared_ptr<const stage_fx::Config> editor_stage_fx_snapshot() noexcept;
std::shared_ptr<const stage_fx::ExtConfig> editor_stage_fx_ext_snapshot() noexcept;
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
killfeed_wire::Config editor_killfeed_config() noexcept;
void editor_set_killfeed_config_for_test(const killfeed_wire::Config* cfg) noexcept;
render_queue_wire::Snapshot editor_render_queue_snapshot() noexcept;
void editor_set_render_queue_snapshot_for_test(const render_queue_wire::Snapshot* snap) noexcept;
std::shared_ptr<const custom_mesh_wire::Config> editor_custom_mesh_snapshot() noexcept;
void editor_set_custom_mesh_snapshot_for_test(
    std::shared_ptr<const custom_mesh_wire::Config> snap) noexcept;
film_wire::Snapshot editor_film_strip_snapshot() noexcept;
void editor_set_film_strip_snapshot_for_test(const film_wire::Snapshot* snap) noexcept;
phys_shake_wire::Config editor_phys_shake_config() noexcept;
void editor_set_phys_shake_config_for_test(const phys_shake_wire::Config* cfg) noexcept;
pov_smooth_wire::Config editor_pov_smooth_config() noexcept;
void editor_set_pov_smooth_config_for_test(const pov_smooth_wire::Config* cfg) noexcept;
proj_follow_wire::Config editor_proj_follow_v2_config() noexcept;
void editor_set_proj_follow_v2_config_for_test(const proj_follow_wire::Config* cfg) noexcept;
void editor_publish_proj_follow_telemetry(const proj_follow_runtime::LiveTelemetry& status) noexcept;
proj_follow_runtime::LiveTelemetry editor_proj_follow_telemetry() noexcept;
std::shared_ptr<const map_edit_wire::Config> editor_map_edit_snapshot() noexcept;
void editor_set_map_edit_snapshot_for_test(
    std::shared_ptr<const map_edit_wire::Config> snap) noexcept;
std::shared_ptr<const actor_look_wire::Config> editor_actor_look_snapshot() noexcept;
void editor_set_actor_look_for_test(
    std::shared_ptr<const actor_look_wire::Config> snap) noexcept;
std::shared_ptr<const dxr_sun_wire::Config> editor_dxr_sun_snapshot() noexcept;
void editor_set_dxr_sun_for_test(
    std::shared_ptr<const dxr_sun_wire::Config> snap) noexcept;
SceneSandboxRuntimeStatus editor_scene_sandbox_status() noexcept;
bool editor_camera_list(EditorCameraList& out) noexcept;
bool editor_bones_snapshot(EditorBones& out) noexcept;
bool editor_roster_snapshot(EditorRoster& out) noexcept;
void editor_record_player_hero(std::uint32_t controller_index, const char* model_path) noexcept;
void editor_clear_player_heroes() noexcept;
bool editor_player_hero_model(std::uint32_t controller_index, char* out,
                              std::size_t capacity) noexcept;
bool editor_has_hero_portrait(const char* model_path) noexcept;
void editor_store_hero_portrait(const char* model_path,
                                std::shared_ptr<const HeroPortrait> portrait) noexcept;
std::shared_ptr<const HeroPortrait> editor_hero_portrait(const char* model_path) noexcept;
constexpr std::uint32_t kEditorReservedVisMask = 0xFFu;
constexpr std::uint32_t kEditorReservedEnginePausedKnown = 0x100u;
constexpr std::uint32_t kEditorReservedEnginePaused = 0x200u;
void editor_set_engine_paused(bool known, bool paused) noexcept;
bool editor_enqueue(EditorAction action, double value = 0,
                    const CameraPose* pose_override = nullptr) noexcept;
std::size_t editor_event_ring_free() noexcept;
bool editor_panel_visible() noexcept;
void editor_set_owner(EditorOwner owner) noexcept;
EditorOwner editor_owner() noexcept;
void editor_overlay_available(bool available) noexcept;
void editor_text_input_active(bool active) noexcept;
bool editor_install_input_hooks() noexcept;
void editor_worker_tick(unsigned char* mapping, bool connected) noexcept;
void editor_update_view(bool replay_ready, bool paused, bool manual, const CameraPose& pose,
                        double phase = 0, std::int32_t tick = 0, double horizontal_fov = 0,
                        std::uint32_t width = 0, std::uint32_t height = 0) noexcept;
bool flight_movement_active(unsigned view_flags, EditorOwner owner, bool input_owned) noexcept;
bool editor_dolly_zoom_enabled() noexcept;
double editor_dolly_zoom_distance() noexcept;
void editor_set_dolly_zoom(bool enabled, double distance) noexcept;
void editor_request_dolly_zoom_factor(double factor) noexcept;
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
bool editor_game_menu_open() noexcept;
#ifdef _WIN32
void editor_attach_window(HWND window) noexcept;
bool editor_window_message(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                           LRESULT& result) noexcept;
#endif
}
