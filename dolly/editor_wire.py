"""Versioned native-editor messages, separate from the camera path payload.

The editor owns configuration and acknowledgements. The game owns its status
and bounded event ring. No console command strings cross this interface.
"""
from __future__ import annotations

import math
import re
import struct

# Preserve positional wire action IDs after legacy r_dof_override* removal.
DOF_ACTIONS = tuple(f"reserved_dof_{index}" for index in range(11))

_BONE_NAME_RE = re.compile(r"(?:[A-Za-z_][A-Za-z0-9_.]{0,63}|\$cloth_m[0-9]+p[0-9]+)")


def _decode_cstr(raw: bytes, *, encoding: str = "utf-8", errors: str = "replace") -> str:
    return raw.split(b"\0", 1)[0].decode(encoding, errors=errors)


def _pack_bits(source, specs) -> int:
    flags = 0
    for key, bit in specs:
        if source.get(key):
            flags |= bit
    return flags


def _pack_binding_slot(binding, label: str) -> int:
    if binding is None:
        return 0
    from .editor_actions import EditorBinding
    if not isinstance(binding, EditorBinding):
        raise ValueError(f"{label} binding must be an EditorBinding or None")
    return binding.vk | (binding.modifiers << 16)

CONFIG_OFFSET = 576
STATUS_OFFSET = 2 * 1024 * 1024 + 2048
EDITOR_ABI = 2
CONFIG_MAGIC = b"DLYEDIT1"
STATUS_MAGIC = b"DLYEDS01"
CONFIG = struct.Struct("<8s10I2d52H96s128s2diIdI2H2H2Bf4sBB")
VIDEO_FPS = (30, 60, 120, 300, 600)
VIDEO_BITRATE_MBPS = (10, 20, 40)
VIDEO_CODEC_MAX = 10
HEADER = struct.Struct("<8s8Id7d128sdiIQ")
EVENT = struct.Struct("<IId7diI")
EVENT_COUNT = 16
STATUS_BYTES = HEADER.size + EVENT.size * EVENT_COUNT
OWNERS = ("disabled", "flight", "panel", "game_ui", "console", "unfocused", "reshade")
EXTRA_ACTIONS = ("console", "set_speed", "select_view", "set_playback_speed", "set_playback_rate",
                 "reshade", "start_video", "stop_video", "set_video_fps", "set_video_bitrate",
                 "set_video_encoder", "set_video_fixed_step", "set_video_speed", "destroy_ragdolls",
                 "set_framing") + DOF_ACTIONS + ("set_video_depth", "set_video_depth_exr",
                 "set_video_layer_world", "set_video_layer_players", "set_video_layer_effects",
                 "toggle_citadel_glow", "toggle_healthbars", "near_player_opacity_fix",
                 "set_citadel_dof_enabled", "set_citadel_dof_sensor_size",
                 "set_citadel_dof_focus_distance",
                 "set_attach_target", "set_attach_point", "set_attach_offsets",
                 "set_attach_smoothing", "set_attach_hide", "attach_cycle_target",
                 "attach_cycle_point", "attach_reset",
                 "attach_preview", "attach_snap", "set_attach_bone", "set_source_blend", "seek_shot", "step_replay_ticks",
                 "reset_camera_path", "set_video_source", "set_pov_duration")
EXTRA_ACTIONS += ("set_confetti_enabled", "set_confetti_spawn_height",
                  "set_confetti_despawn_on_ground")
EXTRA_ACTIONS += ("open_bone_picker", "cancel_bone_picker", "finish_bone_picker")
EXTRA_ACTIONS += ("start_game_follow", "stop_game_follow")
EXTRA_ACTIONS += ("set_replay_hud",)
EXTRA_ACTIONS += ("select_camera", "view_camera", "delete_camera", "undo_shot", "redo_shot", "camera_page")
EXTRA_ACTIONS += ("set_camera_time", "set_camera_roll")
EXTRA_ACTIONS += ("framing_grid",)
EXTRA_ACTIONS += ("take_screenshot",)
# Object Picker actions are appended after every existing action, so the stable
# action-ID ABI is unchanged. Ids 99+ are reserved for this feature.
EXTRA_ACTIONS += ("object_picker_open", "object_picker_cancel", "object_place",
                  "object_select", "object_delete", "object_transform")
EXTRA_ACTIONS += ("save_shot", "seek_replay_tick", "clear_camera_path")
EXTRA_ACTIONS += ("focus_replay_player",)
EXTRA_ACTIONS += ("prepare_cinematic",)
EXTRA_ACTIONS += ("set_pause_after_capture",)
EXTRA_ACTIONS += ("set_camera_position",)
EXTRA_ACTIONS += ("set_camera_curve_value", "select_curve_camera")
# Action 114: value = camera * 12 + XYZ axis * 4 + Auto/Flat/Linked/Broken.
# pose = revision, incoming, outgoing, key time, session low/high uint32, zero.
# One completed gesture carries both derivatives, so Undo remains atomic.
EXTRA_ACTIONS += ("set_camera_position_tangents",)
EXTRA_ACTIONS += ("preview_camera_curve_value", "preview_camera_position_tangents",
                  "clear_camera_curve_preview")
EXTRA_ACTIONS += ("level_view",)
EXTRA_ACTIONS += ("seek_camera",)
EXTRA_ACTIONS += ("set_video_ae_camera",)
EXTRA_ACTIONS += ("set_video_usd_camera",)
EXTRA_ACTIONS += ("set_attach_vertical_aim_lock",)
EXTRA_ACTIONS += ("export_blender", "cancel_blender")
WEATHER_ACTIONS = ("set_weather_preset", "set_weather_intensity", "set_weather_build_up",
                   "set_wind_direction", "set_wind_speed", "set_wind_gusts",
                   "set_weather_hero_wakes", "set_flake_size", "set_precipitation_density",
                   "set_weather_coating", "set_weather_height_ceiling",
                   "set_weather_include_effects")
EXTRA_ACTIONS += WEATHER_ACTIONS
EXTRA_ACTIONS += ("set_particle_preset", "set_particle_intensity")
LENS_ACTIONS = ("set_lens_rain", "set_lens_amount", "set_lens_size", "set_lens_slide",
                "set_lens_trails", "set_lens_refraction", "set_lens_softness")
EXTRA_ACTIONS += LENS_ACTIONS
EXTRA_ACTIONS += ("set_weather_hero_tracks",)
EXTRA_ACTIONS += ("set_debug_view",)
EXTRA_ACTIONS += ("set_weather_quality",)
# Scene sandbox (custom lights + stock VPK props), IDs 149-163. Appended after
# every existing action, so all earlier action IDs stay stable. The native
# drawer emits these; the editor publishes the placed list in the seqlocked
# object_wire.SCENE_SANDBOX block. Value/pose conventions:
#   active: value 0|1
#   place_prop: value = catalog id, pose[0..2] = world position
#   place_light: value = light type index, pose[0..2] = world position
#   select/delete: value = placed index
#   transform: value = placed index, pose = position[3], angles[3], scale
#   set_light_type: value = index, pose[0] = light type index
#   set_color: value = index, pose[0..2] = red, green, blue (0..1)
#   set_intensity/set_radius: value = index, pose[0] = new value
#   set_cone: value = index, pose[0] = inner, pose[1] = outer
#   set_flags: value = index, pose[0] = row flags (1 visible, 2 shadows,
#              4 players, 8 light; the light bit is derived and ignored here)
#   set_model: value = index, pose[0] = catalog id
#   request_thumbnail: value = catalog id
#   prewarm: value = 0 (queue the favorites' thumbnails)
# Exact ids: 149 active, 150 place_prop, 151 place_light, 152 select,
# 153 delete, 154 transform, 155 set_light_type, 156 set_color,
# 157 set_intensity, 158 set_radius, 159 set_cone, 160 set_flags,
# 161 set_model, 162 request_thumbnail, 163 prewarm.
SANDBOX_ACTIONS = ("scene_sandbox_active", "scene_sandbox_place_prop",
                   "scene_sandbox_place_light", "scene_sandbox_select",
                   "scene_sandbox_delete", "scene_sandbox_transform",
                   "scene_sandbox_set_light_type", "scene_sandbox_set_color",
                   "scene_sandbox_set_intensity", "scene_sandbox_set_radius",
                   "scene_sandbox_set_cone", "scene_sandbox_set_flags",
                   "scene_sandbox_set_model", "scene_sandbox_request_thumbnail",
                   "scene_sandbox_prewarm")
# Workflow actions appended after 163, so every earlier action ID stays stable:
#   duplicate: value = placed index (clone offset +24 X, new uid, new name)
#   clear_all: value = 0 (one undoable ShotHistory step)
#   toggle_favorite: value = catalog id (rewrites vpk_models.idx)
#   focus_camera: value = placed index (paused camera only)
#   aim_from_camera: value = placed index, pose = x, y, z, pitch, yaw, roll
# Exact ids: 164 duplicate, 165 clear_all, 166 toggle_favorite,
# 167 focus_camera, 168 aim_from_camera.
SANDBOX_WORKFLOW_ACTIONS = ("scene_sandbox_duplicate", "scene_sandbox_clear_all",
                            "scene_sandbox_toggle_favorite", "scene_sandbox_focus_camera",
                            "scene_sandbox_aim_from_camera")
SANDBOX_RIG_ACTIONS = ("scene_sandbox_rig_control", "scene_sandbox_rig_bone",
                       "scene_sandbox_rig_reset", "scene_sandbox_rig_preset")
SANDBOX_CLIP_ACTIONS = ("scene_sandbox_rig_clip", "scene_sandbox_rig_freeze")
SANDBOX_CLOTH_ACTIONS = ("scene_sandbox_rig_cloth",)
SANDBOX_DETAIL_ACTIONS = ("scene_sandbox_rig_detail",)
# Limb IK (Rig drawer Pose page and the viewport IK handles), appended strictly
# after 176:
#   rig_ik: value = placed index, pose[0] = op, pose[6] the undo mode: 0 its
#           own step, 1 merges a drag or a slider with the previous drag step
#           of the same character, a whole number 2..0x7FFFFFFF a batch token
#           (every event of one Pin feet or Off click shares it: one step)
#     op 0..3  one limb (arm_l, arm_r, leg_l, leg_r): pose[1..3] model-space
#              target, pose[4] roll degrees, pose[5] 1 on / 0 off
#     op 4     the pelvis offset in pose[1] (-40..40 u), pose[2..5] = 0
#     op 5     every limb off and the pelvis back to 0, pose[1..5] = 0
#     op 6     one baked bone override: pose[1] bone key, pose[2..4] pitch,
#              yaw, roll, pose[5] = 0 (Off keeps the solved pose this way)
#     op 7     legs Limit (pose[1] = 0) or Stretch (1), pose[2..5] = 0
# Exact id: 177 rig_ik.
SANDBOX_IK_ACTIONS = ("scene_sandbox_rig_ik",)
SANDBOX_APPEARANCE_ACTIONS = ("scene_sandbox_rig_mesh_groups", "scene_sandbox_rig_prop")
SANDBOX_ANIM_ACTIONS = ("scene_anim_timeline", "scene_anim_clip", "scene_anim_pose_key",
                        "scene_anim_move_key")
SANDBOX_LIGHT_ACTIONS = ("scene_sandbox_set_softness",)
SANDBOX_FILMMAKER_ACTIONS = ("scene_sandbox_add_three_point_rig", "scene_sandbox_rig_mirror",
                             "scene_sandbox_rig_pose_lib")
# Cinematography pack (Camera drawer and the Effects drawer's Citadel DOF),
# appended strictly after 187:
#   set_framing_guide: value = 0, pose[0] = aspect matte preset 0..7 (Off,
#                      2.39, 2.00, 1.85, 16:9, 9:16, 4:3, 1:1), pose[1] = matte opacity
#                      0..100 %, pose[2] = guide bits 0..7 (1 thirds, 2 centre
#                      cross, 4 safe frames), pose[3..6] = 0; session state
#   set_camera_look_at: value = PlacedObject.uid (0 off), pose[0] = anchor 0..3
#                       (origin, pelvis, chest, head), pose[1] = blend 0..1,
#                       pose[2..4] = world offset, pose[5..6] = 0; one Undo step
#   set_camera_focus_target: value = PlacedObject.uid (0 manual), pose[0] = anchor
#                         0..3, pose[1] = focus offset -500..500 in, pose[2] =
#                         pull smoothing 0..2 s, pose[3..6] = 0; one Undo step
#   set_camera_shake: value = preset 0..4 (off, handheld, breath, walk,
#                     impact), pose[0] = intensity 0..3, pose[1] = speed
#                     0.25..4, pose[2] = seed 1..9999, pose[3..6] = 0
# Exact ids: 188 set_framing_guide, 189 set_camera_look_at,
# 190 set_camera_focus_target, 191 set_camera_shake.
CINEMA_ACTIONS = ("set_framing_guide", "set_camera_look_at", "set_camera_focus_target",
                  "set_camera_shake")
# Stage FX (the Anim dock's FX lanes and Browse FX), appended strictly after
# 191 (dolly.stage_fx):
#   scene_anim_fx_add: value = row id in vpk_particles.idx (0xFFFFFFFF is
#                      reserved and refused), pose[0] = attach uid (0 world),
#                      pose[1] = anchor 0..5 (origin, pelvis, chest, head,
#                      hand R, hand L), pose[2] = start s, pose[3] = length s
#                      (0.1..300), pose[4..6] = world spawn point (uid 0) or
#                      offset (|v| <= 1000); one Undo step
#   scene_anim_fx_edit: value = cue index 0..31, pose[0] = op: 0 move / trim
#                       (pose[1] start, pose[2] length), 1 delete, 2 retarget /
#                       tune (pose[1] uid, pose[2] anchor, pose[3] scale
#                       0.1..10, pose[4] CP1 radius 0..2000); unused values 0
# Exact ids: 192 scene_anim_fx_add, 193 scene_anim_fx_edit.
STAGE_FX_ACTIONS = ("scene_anim_fx_add", "scene_anim_fx_edit")
SANDBOX_ATTACH_ACTIONS = ("scene_sandbox_attach",)
CAMERA_CUT_ACTIONS = ("scene_anim_camera", "scene_anim_cut")
STAGE_SETTING_ACTIONS = ("set_stage_map_events",)
EXTRA_ACTIONS += (SANDBOX_ACTIONS + SANDBOX_WORKFLOW_ACTIONS + SANDBOX_RIG_ACTIONS
                  + SANDBOX_CLIP_ACTIONS + SANDBOX_CLOTH_ACTIONS + SANDBOX_DETAIL_ACTIONS
                  + SANDBOX_IK_ACTIONS + SANDBOX_APPEARANCE_ACTIONS + SANDBOX_ANIM_ACTIONS
                  + SANDBOX_LIGHT_ACTIONS + SANDBOX_FILMMAKER_ACTIONS
                  + CINEMA_ACTIONS + STAGE_FX_ACTIONS + SANDBOX_ATTACH_ACTIONS
                  + CAMERA_CUT_ACTIONS + STAGE_SETTING_ACTIONS)
STAGE_EXPORT_ACTIONS = ("set_video_sfx_ref",)
EXTRA_ACTIONS += STAGE_EXPORT_ACTIONS
ATMOSPHERE_ACTIONS = ("set_fog_color", "set_fog_opacity", "set_fog_start", "set_fog_end",
                      "set_sky", "set_sky_yaw", "set_sky_exposure", "reset_atmosphere")
EXTRA_ACTIONS += ATMOSPHERE_ACTIONS
# Camera key ease (the Curves dock's Camera Ease bar, F9 and gold Bezier
# handles), appended strictly after 206 (dolly_editor.hpp SetCameraEase):
#   set_camera_ease: value = the full-shot camera key index (a key with an
#                    outgoing segment), pose[0] = camera list revision,
#                    pose[1] = 0, pose[2] = the ease word (path.camera_ease_word:
#                    0 clears, 0x40000000 | preset 0 linear / 1 smooth / 2 step,
#                    or a DLYANM01 Bezier word), pose[3] = the key's time,
#                    pose[4..5] = the shot session (low, high), pose[6] = 0.
#                    One Undo step.
# Exact id: 207 set_camera_ease.
CAMERA_EASE_ACTIONS = ("set_camera_ease",)
EXTRA_ACTIONS += CAMERA_EASE_ACTIONS
ANIM_CLIPBOARD_ACTIONS = ("scene_anim_clipboard",)
EXTRA_ACTIONS += ANIM_CLIPBOARD_ACTIONS
# Weather surface extras (the Scene drawer's Lens and Weather sections), appended
# strictly after 208 (dolly_editor.hpp SetLensMotionReaction, SetWetGround):
#   set_lens_motion_reaction: value 0..1, how much camera speed and turns move
#                             the lens drops (0 = the legacy lens); no pose
#   set_wet_ground: value 0..1, wet ground, puddles and hero footstep ripples
#                   (0 = off); no pose
# Both ride in the lens rain block's ABI 2 extras (weather.LENS_WIRE_FORMAT_EXTRAS).
# Exact ids: 209 set_lens_motion_reaction, 210 set_wet_ground.
SURFACE_ACTIONS = ("set_lens_motion_reaction", "set_wet_ground")
EXTRA_ACTIONS += SURFACE_ACTIONS
STAGE_FX_FAVORITE_ACTIONS = ("scene_anim_fx_favorite",)
EXTRA_ACTIONS += STAGE_FX_FAVORITE_ACTIONS
# Placed object rename, appended strictly after 211 (dolly_editor.hpp
# SceneSandboxRename):
#   scene_sandbox_rename: value = placed object index (0..63), pose[0..5] = six
#                         little-endian uint32 words from camera_cuts.encode_name
#                         (up to 23 UTF-8 bytes), pose[6] = 0. One Undo step.
# Exact id: 212 scene_sandbox_rename.
SANDBOX_RENAME_ACTIONS = ("scene_sandbox_rename",)
EXTRA_ACTIONS += SANDBOX_RENAME_ACTIONS
ANIM_AUDIO_ACTIONS = ("scene_anim_audio", "scene_open_face_capture")
ANIM_AUDIO_OPS = ("import", "add_marker", "remove_marker", "toggle_snap", "detect_beats",
                  "set_gain", "toggle_mute", "toggle_export", "clear", "playback",
                  "move_marker", "rename_marker",
                  "toggle_bus_mute", "toggle_bus_solo", "cycle_duck", "toggle_stems",
                  "scan_sounds", "drop_sound", "drop_convo", "audition_sound",
                  "remove_clip", "move_clip")
EXTRA_ACTIONS += ANIM_AUDIO_ACTIONS
SCENE_APPEARANCE_EXTRA_ACTIONS = ("toggle_no_pop_in",)
EXTRA_ACTIONS += SCENE_APPEARANCE_EXTRA_ACTIONS
ATMOSPHERE_EXTRA_ACTIONS = ("set_fog_clear_indoors", "set_sky_tint")
EXTRA_ACTIONS += ATMOSPHERE_EXTRA_ACTIONS
COLLAB_ACTIONS = ("collab_command",)
COLLAB_OPS = ("open_desktop_dialog", "host_room", "join_room", "leave_room", "copy_code",
              "jump_to_peer", "follow_peer", "set_role", "workshop_mode", "kick_peer",
              "summon_all", "drag_lock", "copy_peer_timeline", "push_timeline_all", "set_display_name",
              "set_passcode", "set_timeline_mirror", "set_local_playback")
EXTRA_ACTIONS += COLLAB_ACTIONS
COLLAB_COMMAND_ACTION_ID = 218
EXPOSURE_AND_PLATE_ACTIONS = (
    "toggle_auto_exposure_lock",
    "set_exposure_pin",
    "set_video_clean_world_plate",
    "set_video_layer_sky",
)
EXTRA_ACTIONS += EXPOSURE_AND_PLATE_ACTIONS
POST_FX_ACTIONS = (
    "set_post_fx_toggle",
    "set_post_fx_scalar",
    "set_post_fx_warp_mode",
    "set_post_fx_lut_preset",
    "browse_post_fx_lut",
    "reset_post_fx",
)
EXTRA_ACTIONS += POST_FX_ACTIONS
FX_FILTER_ACTIONS = (
    "set_fx_hidden",
    "set_fx_solo",
    "set_fx_hide_all",
    "reset_fx_filter",
)
EXTRA_ACTIONS += FX_FILTER_ACTIONS
DEMO_WORKSPACE_ACTIONS = (
    "set_loop_in",
    "set_loop_out",
    "toggle_loop_region",
    "clear_loop_region",
    "set_loop_range",
    "set_demo_marker",
    "remove_demo_marker",
    "set_export_loop_range",
    "dismiss_demo_resume",
)
EXTRA_ACTIONS += DEMO_WORKSPACE_ACTIONS
SPEED_ACTIONS = ("scene_anim_speed",)
EXTRA_ACTIONS += SPEED_ACTIONS
SHUTTER_ACTIONS = ("set_video_shutter_samples", "set_video_shutter_angle")
EXTRA_ACTIONS += SHUTTER_ACTIONS
PIP_ACTIONS = ("pip_camera_edit",)
EXTRA_ACTIONS += PIP_ACTIONS
PIP_OP_EDIT_KEY = 0
PIP_OP_INSERT_AND_EDIT = 1
REPLAY_LIFT_ACTIONS = ("replay_lift_to_stage",)
EXTRA_ACTIONS += REPLAY_LIFT_ACTIONS
CAMERA_RIG_ACTIONS = ("apply_camera_rig",)
EXTRA_ACTIONS += CAMERA_RIG_ACTIONS
STAGE_CONSTRAINT_ACTIONS = ("scene_stage_constraint",)
EXTRA_ACTIONS += STAGE_CONSTRAINT_ACTIONS
CONSTRAINT_OP_ADD = 0
CONSTRAINT_OP_HANDOFF = 1
CONSTRAINT_OP_SET_INFLUENCE = 2
CONSTRAINT_OP_TOGGLE_MUTE = 3
CONSTRAINT_OP_REMOVE = 4
CONSTRAINT_OP_BAKE = 5
STAGE_CONSTRAINT_OPS = ("add", "handoff", "set_influence", "toggle_mute", "remove", "bake")
HERO_TAKE_ACTIONS = ("scene_hero_take",)
EXTRA_ACTIONS += HERO_TAKE_ACTIONS
HERO_TAKE_OP_START = 0
HERO_TAKE_OP_STOP_BAKE = 1
HERO_TAKE_OP_CANCEL = 2
HERO_TAKE_OPS = ("start", "stop_bake", "cancel")
RAGDOLL_SETTLE_ACTIONS = ("scene_ragdoll_settle",)
EXTRA_ACTIONS += RAGDOLL_SETTLE_ACTIONS
RAGDOLL_PRESETS = ("drop", "forward", "back", "left", "right")
# Wave 2 actions (strictly after 250):
#   251 set_wave2_post_fx: L3-16 God Rays + L3-04 Focus Peaking & Zebras
#   252 set_wave2_camera: XG-L3-04 Collision/Clip + XG-L1-01 Time Domain + XG-L3-01 Modifiers
#   253 move_spline_node: XG-L1-02 Direct 3D viewport camera spline node drag commit
#   254 set_shader_curve: XG-L3-03 Keyframable ReShade Uniform Curves
#   255 set_cut_attach: L1-08 Attach-Camera config per ShotCamera slot (DLYCUT02)
#   256 scene_pose_library_v2: L2-09 Pose Library v2 partial-mask apply & save
WAVE2_ACTIONS = (
    "set_wave2_post_fx",
    "set_wave2_camera",
    "move_spline_node",
    "set_shader_curve",
    "set_cut_attach",
    "scene_pose_library_v2",
)
EXTRA_ACTIONS += WAVE2_ACTIONS
AOV_ACTIONS = ("set_video_aov",)
EXTRA_ACTIONS += AOV_ACTIONS
# Cinema Craft actions (strictly after 257):
#   258 set_post_fx_optics: W1-7b Moustache k1/k2 + Glass-Edge optics + high-res still warp
#   259 set_hud_preset: W1-8 Per-camera-kind HUD presets toggle & per-kind preset select
#   260 set_attach_dead_eyes: W1-8 Dual Dead-Eyes Follow + Free-Aim attach toggle
#   261 viewport_pick_commit: W1-10 Universal Click-Hero / World-Surface viewport pick commit
CINEMA_CRAFT_ACTIONS = (
    "set_post_fx_optics",
    "set_hud_preset",
    "set_attach_dead_eyes",
    "viewport_pick_commit",
)
EXTRA_ACTIONS += CINEMA_CRAFT_ACTIONS
# Tier 1 Drop 2 actions (strictly after 261):
#   262 scene_sandbox_light_mount: C3-1/C3-3 Mount, Lock-On, Hero-Only Isolation, Beam Haze
#   263 set_kill_feed_config: C3-4 Clean Kill-Feed filters, Follow Projectile Follow, True POV
TIER1_DROP2_ACTIONS = (
    "scene_sandbox_light_mount",
    "set_kill_feed_config",
)
EXTRA_ACTIONS += TIER1_DROP2_ACTIONS
# Tier 1 Drop 3 actions (strictly after 263):
#   264 render_queue_add_current: C4-4 Add current shot + export settings to Render Queue
#   265 render_queue_pause_resume: C4-4 Start / Pause / Resume queue (value: 0=toggle,1=start/resume,2=pause)
#   266 render_queue_skip_job: C4-4 Skip active or selected queue item (pose[0]=item_hash)
#   267 render_queue_retry_job: C4-4 Retry failed/interrupted item or all failed (pose[0]=item_hash)
#   268 render_queue_cancel_all: C4-4 Cancel active take and halt queue cleanly
#   269 set_optical_still_config: C2-1/C2-2 True-Lens optical still samples, tiled 4K-16K preset & SSAA
TIER1_DROP3_ACTIONS = (
    "render_queue_add_current",
    "render_queue_pause_resume",
    "render_queue_skip_job",
    "render_queue_retry_job",
    "render_queue_cancel_all",
    "set_optical_still_config",
)
EXTRA_ACTIONS += TIER1_DROP3_ACTIONS
# Tier 1 Drop 4 actions (strictly after 269):
#   270 scene_sandbox_rig_face_pins: C5-5 14-Pin 3D Viewport Face Controls atomic commit
#   271 scene_sandbox_rig_ik_space: C5-6 Visible IK Pole Diamonds (+-180 deg) & Zero-Pop Space Switching
TIER1_DROP4_ACTIONS = (
    "scene_sandbox_rig_face_pins",
    "scene_sandbox_rig_ik_space",
)
EXTRA_ACTIONS += TIER1_DROP4_ACTIONS
# Tier 1 Drop 6 Track A actions (strictly after 271):
#   272 scene_sandbox_place_mesh: C6-2/C6-3 place custom .glb/.obj mesh or 3D Text
#   273 scene_sandbox_set_mesh_look: C6-2/C6-3 update shader/unlit/emissive/pbr/text3d look
DROP6_CUSTOM_MESH_ACTIONS = (
    "scene_sandbox_place_mesh",
    "scene_sandbox_set_mesh_look",
)
EXTRA_ACTIONS += DROP6_CUSTOM_MESH_ACTIONS
# Tier 2 Drop 5 actions (strictly after 273):
#   274 film_strip_action: C4-5/C4-6 Multi-Shot .dlyfilm Strip & 4-Way Hot Switcher
DROP5_FILM_ACTIONS = (
    "film_strip_action",
)
EXTRA_ACTIONS += DROP5_FILM_ACTIONS
FILM_OP_ADD_CURRENT = 0
FILM_OP_JUMP_SHOT = 1
FILM_OP_MOVE_SHOT = 2
FILM_OP_CYCLE_TRANSITION = 3
FILM_OP_REMOVE_SHOT = 4
FILM_OP_QUEUE_STITCH = 5
FILM_OP_EXPORT_NLE = 6
FILM_OP_TOGGLE_ENABLED = 7
# Quick-fix camera edit actions (strictly after 274):
#   275 replace_time: replace selected camera's pose AND move it to the current timeline moment
#   276 set_camera_interpolation: set shot path curve mode (0 track, 1 spline, 2 smooth, 3 linear)
CAMERA_REPLACE_TIME_ACTIONS = (
    "replace_time",
    "set_camera_interpolation",
)
EXTRA_ACTIONS += CAMERA_REPLACE_TIME_ACTIONS
REPLACE_TIME_ACTION_ID = 275
SET_CAMERA_INTERPOLATION_ACTION_ID = 276
CAMERA_INTERP_ORDER = ("track", "spline", "smooth", "linear")
CAMERA_INTERP_SHIFT = 7
# Drop 7A (C5-1..C5-4): Animation Layers & S2FM Feathered SO(3) Curve Sculpting:
#   277 scene_anim_layer: layer stack CRUD, mode/mask/weight/mute/solo/lock,
#       weight keys, pose keys, bake down, merge all to base.
#   278 scene_curve_sculpt: feathered [t0,t1,t2,t3] SO(3) / scalar filter commit.
DROP7A_ANIM_LAYER_ACTIONS = (
    "scene_anim_layer",
    "scene_curve_sculpt",
)
EXTRA_ACTIONS += DROP7A_ANIM_LAYER_ACTIONS
ANIM_LAYER_OP_ADD = 0
ANIM_LAYER_OP_DELETE = 1
ANIM_LAYER_OP_SELECT = 2
ANIM_LAYER_OP_SET_MODE = 3
ANIM_LAYER_OP_SET_MASK = 4
ANIM_LAYER_OP_SET_WEIGHT = 5
ANIM_LAYER_OP_TOGGLE_MUTE = 6
ANIM_LAYER_OP_TOGGLE_SOLO = 7
ANIM_LAYER_OP_TOGGLE_LOCK = 8
ANIM_LAYER_OP_MOVE_ORDER = 9
ANIM_LAYER_OP_SET_WEIGHT_KEY = 10
ANIM_LAYER_OP_DELETE_WEIGHT_KEY = 11
ANIM_LAYER_OP_BAKE_DOWN = 12
ANIM_LAYER_OP_MERGE_ALL = 13
ANIM_LAYER_OP_DUPLICATE = 14
ANIM_LAYER_OP_RESET_KEYS = 15
ANIM_LAYER_OP_KEY_POSE = 16
ANIM_LAYER_OP_DELETE_POSE_KEY = 17
ANIM_LAYER_OP_RETIME_POSE_KEY = 18
ANIM_LAYER_OP_SET_POSE_KEY_EASING = 19
ANIM_LAYER_OP_SET_POSE_KEY_FACE = 20
ANIM_LAYER_OP_SET_POSE_KEY_BONE = 21
CURVE_SCULPT_TARGET_CAMERA = 0
CURVE_SCULPT_TARGET_MOVE = 1
CURVE_SCULPT_TARGET_BONE = 2
CURVE_SCULPT_TARGET_FACE = 3
# Wave D1 + C8-1 + Interactive Map Editing actions (279..284):
#   279 set_pov_smoothing: D1-1 zero-phase lookahead POV smoothing
#   280 set_physical_shake: D1-2 unified physical shake + timeline knocks
#   281 set_projectile_follow_v2: D1-4 ability slots 1-4, blend/hold, particle fallback, ADS, invert_map
#   282 map_edit_action: D1-4 + interactive map pieces & map lamp mute/transform/restore
#   283 export_vnmclip_mod: C8-1 Stage hero .vnmclip_c override .vpk export
#   284 unified_timeline_history: D1-5 EditOrder::Clock cross-dock undo/redo/group
WAVE_D1_C81_ACTIONS = (
    "set_pov_smoothing",
    "set_physical_shake",
    "set_projectile_follow_v2",
    "map_edit_action",
    "export_vnmclip_mod",
    "unified_timeline_history",
)
EXTRA_ACTIONS += WAVE_D1_C81_ACTIONS
# Frontier D2 (C8-2 Actor Look, reserved slot 286, C8-3 DXR 1.1 Sun Shadows):
#   285 set_actor_look: C8-2 Per-Instance Native Actor Look (DLYMAT01)
#   286 reserved_vdb_volume: parked slot keeping Action 287 stable
#   287 set_dxr_sun: C8-3 DXR 1.1 Differential Sun Visibility & Sun Shadows (DLYDXR01)
FRONTIER_D2_ACTIONS = (
    "set_actor_look",
    "reserved_vdb_volume",
    "set_dxr_sun",
)
EXTRA_ACTIONS += FRONTIER_D2_ACTIONS
LAST_ACTION = 287
CONFIG_VIDEO_GAME_AUDIO = 1 << 1
CONFIG_VIDEO_RECONSTRUCTED_AUDIO = 1 << 2
CONFIG_SHUTTER_SAMPLES_SHIFT = 8
CONFIG_SHUTTER_ANGLE_SHIFT = 11
CONFIG_SHUTTER_PROFILE_SHIFT = 13
CONFIG_SHUTTER_CENTERED_SHIFT = 15
CONFIG_AOV_SHIFT = 16
AOV_NORMAL_TO_CODE = {"off": 0, "normal_ws": 1, "depth_geometric": 2}
AOV_COMPRESSION_TO_CODE = {"zip": 0, "zips": 1, "none": 2}
ODT_MODE_TO_CODE = {"deadlock": 0, "agx": 1, "aces": 2, "custom_lut": 3}

CINEMATIC_OFFSET = 2 * 1024 * 1024 + 60000
CINEMATIC_STATUS = struct.Struct("<8s5I")

DEBUG_VIEW_OFFSET = 2 * 1024 * 1024 + 60032
DEBUG_VIEW_ABI = 1
DEBUG_VIEW_MAGIC = b"DLYDBGV1"
DEBUG_VIEW_CONFIG = struct.Struct("<8s4I")

SCENE_KEYS_OFFSET = 2 * 1024 * 1024 + 60064
SCENE_KEYS_ABI = 1
SCENE_KEYS_MAGIC = b"DLYSCNK1"
SCENE_KEYS = struct.Struct("<8s2I24H")

# Anim timeline audio (DLYAUD01): the Anim dock's waveform, beat ticks,
# markers, the Face activity bar and the Face Capture status / remote Play
# request. Seqlocked, in the unused tail of the Scene sandbox page after the
# DLYSNS01 status (sandbox page + 29,184 .. + 32,496 of 32,768).
ANIM_AUDIO_OFFSET = 2 * 1024 * 1024 + 61440 + 29184
ANIM_AUDIO_ABI = 1
ANIM_AUDIO_MAGIC = b"DLYAUD01"
ANIM_AUDIO_PEAKS = 256
ANIM_AUDIO_BEATS = 256
ANIM_AUDIO_MARKERS = 64
ANIM_AUDIO_FACE_PEAKS = 128
ANIM_AUDIO_NAME_BYTES = 64
ANIM_AUDIO_LABEL_BYTES = 24
ANIM_AUDIO_HEADER = struct.Struct("<8s4I4f4H64s")
ANIM_AUDIO_MARKER = struct.Struct("<f24s")
ANIM_AUDIO = struct.Struct("<8s4I4f4H64s256s128s256f" + "f24s" * ANIM_AUDIO_MARKERS)
ANIM_AUDIO_HAS_AUDIO = 1
ANIM_AUDIO_MUTED = 2
ANIM_AUDIO_SNAP_BEATS = 4
ANIM_AUDIO_INCLUDE_EXPORT = 8
ANIM_AUDIO_HAS_FACE_BAR = 16
ANIM_AUDIO_FACE_CAP_ACTIVE = 32
ANIM_AUDIO_FACE_CAP_RECORDING = 64
ANIM_AUDIO_REMOTE_PLAY_WANT = 128
assert ANIM_AUDIO.size == 3312
assert ANIM_AUDIO_OFFSET + ANIM_AUDIO.size <= 2 * 1024 * 1024 + 61440 + 32768

# High-resolution Anim timeline waveform (DLYWAV01): 2048 peak + 2048 RMS bins
# in its own 8 KiB page right after the Anim page (2,269,184 .. 2,277,376).
ANIM_WAVE_OFFSET = 2269184
ANIM_WAVE_PAGE_BYTES = 8192
ANIM_WAVE_ABI = 1
ANIM_WAVE_MAGIC = b"DLYWAV01"
ANIM_WAVE_BINS = 2048
ANIM_WAVE_HAS_RMS = 1
ANIM_WAVE = struct.Struct("<8s4I2048s2048s")
assert ANIM_WAVE.size == 4120
assert ANIM_WAVE.size <= ANIM_WAVE_PAGE_BYTES

# Multi-bus Anim audio stems (DLYBUS01): Voice/SFX clip pills, bus mute/solo,
# auto-duck settings, and in-game Library audition state. Sits in the unused tail
# of the 8 KiB Anim wave page after DLYTME01 (page + 5,824 .. + 8,056 <= 8,192),
# so the shared-memory mapping size does not change.
ANIM_BUS_PAGE_OFFSET = 5824
ANIM_BUS_OFFSET = ANIM_WAVE_OFFSET + ANIM_BUS_PAGE_OFFSET
ANIM_BUS_ABI = 1
ANIM_BUS_MAGIC = b"DLYBUS01"
ANIM_BUS_MAX_CLIPS = 36
ANIM_BUS_LABEL_BYTES = 28
ANIM_BUS_PEAKS = 16
ANIM_BUS_AUDITION_LABEL_BYTES = 32
ANIM_BUS_FLAG_AUTO_DUCK = 1
ANIM_BUS_FLAG_EXPORT_STEMS = 2
ANIM_BUS_FLAG_MUSIC_MUTED = 4
ANIM_BUS_FLAG_VOICE_MUTED = 8
ANIM_BUS_FLAG_SFX_MUTED = 16
ANIM_BUS_FLAG_MUSIC_SOLO = 32
ANIM_BUS_FLAG_VOICE_SOLO = 64
ANIM_BUS_FLAG_SFX_SOLO = 128
ANIM_BUS_FLAG_AUDITION_PLAYING = 256
ANIM_BUS_HEADER = struct.Struct("<8s4I3fI32s")
ANIM_BUS_CLIP = struct.Struct("<3fBBH28s16s")
ANIM_BUS_BYTES = ANIM_BUS_HEADER.size + ANIM_BUS_MAX_CLIPS * ANIM_BUS_CLIP.size
assert ANIM_BUS_HEADER.size == 72 and ANIM_BUS_CLIP.size == 60
assert ANIM_BUS_OFFSET == 2275008 and ANIM_BUS_BYTES == 2232
assert ANIM_BUS_PAGE_OFFSET >= 4608 + 1200
assert ANIM_BUS_PAGE_OFFSET + ANIM_BUS_BYTES <= ANIM_WAVE_PAGE_BYTES


def _utf8_bytes(text, limit):
    """UTF-8 bytes of ``text`` cut to ``limit - 1`` bytes on a character boundary."""
    raw = str(text or "").encode("utf-8", errors="replace")
    if len(raw) < limit:
        return raw
    raw = raw[:limit - 1]
    return raw.decode("utf-8", errors="ignore").encode("utf-8")


def _quantized(values, count):
    out = bytearray(count)
    for index, value in enumerate(list(values or ())[:count]):
        try:
            v = float(value)
        except (TypeError, ValueError):
            continue
        if math.isfinite(v):
            out[index] = max(0, min(255, int(round(v * 255.0))))
    return bytes(out)


def pack_anim_audio(sequence, values=None):
    """The DLYAUD01 block for ``values`` (``anim_audio_values`` output).

    ``values`` keys: ``track`` (a validated anim_audio track or None),
    ``face_peaks`` (0..1 floats), ``face_cap_active``, ``face_cap_recording``,
    ``remote_play_seq`` and ``remote_play_want``. Beats are timeline seconds
    (``offset_s`` already applied) and only those inside 0..4200 s travel.
    """
    values = dict(values or {})
    track = values.get("track") or None
    face = list(values.get("face_peaks") or ())[:ANIM_AUDIO_FACE_PEAKS]
    flags = 0
    name = b""
    duration = offset = gain = bpm = 0.0
    peaks = b""
    beats: list[float] = []
    markers: list[tuple[float, bytes]] = []
    if track:
        offset = float(track.get("offset_s", 0.0))
        if track.get("path"):
            flags |= ANIM_AUDIO_HAS_AUDIO
            duration = float(track.get("duration_s", 0.0))
            gain = float(track.get("gain_db", 0.0))
            bpm = float(track.get("bpm", 0.0))
            name = _utf8_bytes(track.get("name") or "", ANIM_AUDIO_NAME_BYTES)
            peaks = _quantized(track.get("waveform_peaks"), ANIM_AUDIO_PEAKS)
            beats = [round(float(b) + offset, 4) for b in track.get("beats", ())]
            beats = [b for b in beats if 0.0 <= b <= 4200.0][:ANIM_AUDIO_BEATS]
        flags |= _pack_bits(track, (
            ("muted", ANIM_AUDIO_MUTED),
            ("snap_beats", ANIM_AUDIO_SNAP_BEATS),
            ("include_in_export", ANIM_AUDIO_INCLUDE_EXPORT),
        ))
        markers = [(float(m["time_s"]), _utf8_bytes(m.get("label", ""), ANIM_AUDIO_LABEL_BYTES))
                   for m in track.get("markers", ())][:ANIM_AUDIO_MARKERS]
    if any(float(v or 0.0) > 0.02 for v in face):
        flags |= ANIM_AUDIO_HAS_FACE_BAR
    flags |= _pack_bits(values, (
        ("face_cap_active", ANIM_AUDIO_FACE_CAP_ACTIVE),
        ("face_cap_recording", ANIM_AUDIO_FACE_CAP_RECORDING),
        ("remote_play_want", ANIM_AUDIO_REMOTE_PLAY_WANT),
    ))
    peak_count = min(ANIM_AUDIO_PEAKS, len(track.get("waveform_peaks", ()))) if peaks else 0
    face_bytes = _quantized(face, ANIM_AUDIO_FACE_PEAKS) if flags & ANIM_AUDIO_HAS_FACE_BAR else b""
    beat_words = beats + [0.0] * (ANIM_AUDIO_BEATS - len(beats))
    marker_words = []
    for time_s, label in markers + [(0.0, b"")] * (ANIM_AUDIO_MARKERS - len(markers)):
        marker_words += [time_s, label]
    return ANIM_AUDIO.pack(
        ANIM_AUDIO_MAGIC, int(sequence) & 0xFFFFFFFF, ANIM_AUDIO_ABI, flags,
        int(values.get("remote_play_seq", 0) or 0) & 0xFFFFFFFF,
        duration, offset, gain, bpm,
        peak_count, len(beats), len(markers),
        min(ANIM_AUDIO_FACE_PEAKS, len(face)) if face_bytes else 0,
        name, peaks, face_bytes, *beat_words, *marker_words)


def unpack_anim_audio(data):
    """The DLYAUD01 block as a dict (tests and diagnostics)."""
    fields = ANIM_AUDIO.unpack(bytes(data[:ANIM_AUDIO.size]))
    (magic, sequence, abi, flags, remote_seq, duration, offset, gain, bpm,
     peak_count, beat_count, marker_count, face_count, name, peaks, face) = fields[:16]
    beats = list(fields[16:16 + ANIM_AUDIO_BEATS])
    tail = fields[16 + ANIM_AUDIO_BEATS:]
    markers = [{"time_s": tail[2 * i], "label": _decode_cstr(tail[2 * i + 1], errors="strict")}
               for i in range(min(marker_count, ANIM_AUDIO_MARKERS))]
    return {"magic": magic, "sequence": sequence, "abi": abi, "flags": flags,
            "remote_play_seq": remote_seq, "duration_s": duration, "offset_s": offset,
            "gain_db": gain, "bpm": bpm,
            "name": _decode_cstr(name, errors="strict"),
            "peaks": list(peaks[:peak_count]), "beats": beats[:beat_count], "markers": markers,
            "face_peaks": list(face[:face_count])}


def pack_anim_wave(sequence, peaks=None, rms=None):
    """The DLYWAV01 high-resolution waveform block (up to 2048 peak + RMS bins)."""
    peak_list = list(peaks or ())[:ANIM_WAVE_BINS]
    rms_list = list(rms or ())[:ANIM_WAVE_BINS]
    bin_count = len(peak_list)
    flags = ANIM_WAVE_HAS_RMS if (bin_count > 0 and len(rms_list) >= bin_count) else 0
    return ANIM_WAVE.pack(
        ANIM_WAVE_MAGIC, int(sequence) & 0xFFFFFFFF, ANIM_WAVE_ABI, flags, bin_count,
        _quantized(peak_list, ANIM_WAVE_BINS),
        _quantized(rms_list, ANIM_WAVE_BINS) if flags else bytes(ANIM_WAVE_BINS))


def unpack_anim_wave(data):
    """The DLYWAV01 block as a dict (tests and diagnostics)."""
    magic, sequence, abi, flags, bin_count, peaks, rms = ANIM_WAVE.unpack(bytes(data[:ANIM_WAVE.size]))
    count = min(bin_count, ANIM_WAVE_BINS)
    has_rms = bool(flags & ANIM_WAVE_HAS_RMS)
    return {
        "magic": magic, "sequence": sequence, "abi": abi, "flags": flags,
        "bin_count": count,
        "peaks": list(peaks[:count]),
        "rms": list(rms[:count]) if has_rms else [],
    }


def pack_anim_bus(sequence, values=None):
    """The DLYBUS01 multi-bus audio block (Voice/SFX clips, mute/solo, duck, audition)."""
    values = dict(values or {})
    track = values.get("track") or None
    clip_peaks = dict(values.get("clip_peaks") or {})
    flags = 0
    duck_db = -12.0
    clips_out: list[tuple] = []
    if track:
        flags |= _pack_bits(track, (("auto_duck", ANIM_BUS_FLAG_AUTO_DUCK), ("export_stems", ANIM_BUS_FLAG_EXPORT_STEMS)))
        duck_db = float(track.get("duck_amount_db", -12.0))
        muted_set = set(track.get("bus_muted") or ())
        if track.get("muted") and track.get("bus", "music") == "music":
            muted_set.add("music")
        for bname, bit in (("music", ANIM_BUS_FLAG_MUSIC_MUTED), ("voice", ANIM_BUS_FLAG_VOICE_MUTED), ("sfx", ANIM_BUS_FLAG_SFX_MUTED)):
            if bname in muted_set:
                flags |= bit
        solo = str(track.get("bus_solo") or "").strip().casefold()
        flags |= {"music": ANIM_BUS_FLAG_MUSIC_SOLO, "voice": ANIM_BUS_FLAG_VOICE_SOLO, "sfx": ANIM_BUS_FLAG_SFX_SOLO}.get(solo, 0)
        for clip in (track.get("clips") or ()):
            bus_name = str(clip.get("bus") or "voice").casefold()
            if bus_name not in ("voice", "sfx"):
                continue
            bus_id = 0 if bus_name == "voice" else 1
            c_flags = 1 if clip.get("muted") else 0
            cid = max(1, min(65535, int(clip.get("id", 0) or 0)))
            label = _utf8_bytes(clip.get("name") or "", ANIM_BUS_LABEL_BYTES)
            raw_peaks = clip_peaks.get(clip.get("path") or "") or ()
            peaks_bytes = _quantized(raw_peaks, ANIM_BUS_PEAKS) if raw_peaks else bytes(ANIM_BUS_PEAKS)
            clips_out.append((
                float(clip.get("start_s", 0.0)),
                float(clip.get("duration_s", 0.0)),
                float(clip.get("gain_db", 0.0)),
                bus_id,
                c_flags,
                cid,
                label,
                peaks_bytes,
            ))
            if len(clips_out) >= ANIM_BUS_MAX_CLIPS:
                break
    audition = values.get("audition") or {}
    if audition.get("playing"):
        flags |= ANIM_BUS_FLAG_AUDITION_PLAYING
    aud_pos = float(audition.get("pos_s", 0.0) or 0.0)
    aud_dur = float(audition.get("dur_s", 0.0) or 0.0)
    aud_seq = int(audition.get("seq", 0) or 0) & 0xFFFFFFFF
    aud_label = _utf8_bytes(audition.get("label") or "", ANIM_BUS_AUDITION_LABEL_BYTES)
    buf = bytearray(ANIM_BUS_BYTES)
    ANIM_BUS_HEADER.pack_into(
        buf, 0,
        ANIM_BUS_MAGIC, int(sequence) & 0xFFFFFFFF, ANIM_BUS_ABI, flags, len(clips_out),
        duck_db, aud_pos, aud_dur, aud_seq, aud_label,
    )
    offset = ANIM_BUS_HEADER.size
    for item in clips_out:
        ANIM_BUS_CLIP.pack_into(buf, offset, *item)
        offset += ANIM_BUS_CLIP.size
    return bytes(buf)


def unpack_anim_bus(data):
    """The DLYBUS01 multi-bus block as a dict (tests and diagnostics)."""
    raw = bytes(data[:ANIM_BUS_BYTES])
    (magic, sequence, abi, flags, clip_count,
     duck_db, aud_pos, aud_dur, aud_seq, aud_label) = ANIM_BUS_HEADER.unpack_from(raw, 0)
    count = min(clip_count, ANIM_BUS_MAX_CLIPS)
    clips = []
    offset = ANIM_BUS_HEADER.size
    for _ in range(count):
        start_s, duration_s, gain_db, bus_id, c_flags, cid, label, peaks = ANIM_BUS_CLIP.unpack_from(raw, offset)
        offset += ANIM_BUS_CLIP.size
        clips.append({
            "id": cid,
            "bus": "voice" if bus_id == 0 else "sfx",
            "start_s": start_s,
            "duration_s": duration_s,
            "gain_db": gain_db,
            "muted": bool(c_flags & 1),
            "label": _decode_cstr(label),
            "peaks": list(peaks),
        })
    return {
        "magic": magic, "sequence": sequence, "abi": abi, "flags": flags,
        "duck_amount_db": duck_db,
        "audition_playing": bool(flags & ANIM_BUS_FLAG_AUDITION_PLAYING),
        "audition_pos_s": aud_pos, "audition_dur_s": aud_dur, "audition_seq": aud_seq,
        "audition_label": _decode_cstr(aud_label),
        "clips": clips,
    }


CAMERA_LIST_OFFSET = 2 * 1024 * 1024 + 23360
CAMERA_LIST_COUNT = 32
CAMERA_LIST_HEADER = struct.Struct("<8s8I")
CAMERA_LIST_ROW = struct.Struct("<3d2I")
CAMERA_LIST_BYTES = CAMERA_LIST_HEADER.size + CAMERA_LIST_COUNT * CAMERA_LIST_ROW.size

FRAMING_GRID_OFFSET = 2 * 1024 * 1024 + 24424
FRAMING_GRID_ABI = 1
FRAMING_GRID_MAGIC = b"DLYGRID1"
FRAMING_GRID = struct.Struct("<8s4I")

LEVEL_VIEW_OFFSET = 2 * 1024 * 1024 + 24448
LEVEL_VIEW_ABI = 1
LEVEL_VIEW_MAGIC = b"DLYLEVL1"
LEVEL_VIEW = struct.Struct("<8s4Id")

# Optional extra shortcut bindings (Record video, Clear all cameras) placed in
# the unused tail after DLYATMX1 (2 MiB + 61008 + 28 = 61036) and before the
# scene sandbox page (2 MiB + 61440). Each slot packs vk | (modifiers << 16).
EXTRA_KEYS_OFFSET = 2 * 1024 * 1024 + 61040
EXTRA_KEYS_ABI = 1
EXTRA_KEYS_MAGIC = b"DLYXKEY1"
EXTRA_KEYS = struct.Struct("<8s6I")
assert EXTRA_KEYS_OFFSET + EXTRA_KEYS.size <= 2 * 1024 * 1024 + 61440

# Reserved SHM byte range after object status (ABI-stable gap matching dolly_editor.hpp).
OBJECT_CONFIG_BYTES = 32 + 8 + 64 * 40
OBJECT_STATUS_BYTES = 32


def pack_debug_view(sequence, view_index, *, available=False, exposure_pin=0.0):
    """Session-only debug view index (0..len-1), in-game editable flag, and optional exposure pin."""
    from .debug_view import DEBUG_VIEW_OPTIONS
    if type(available) is not bool:
        raise ValueError("Debug view availability must be a boolean")
    index = _uint(view_index, "debug view")
    if index >= len(DEBUG_VIEW_OPTIONS):
        raise ValueError("Unknown native editor debug view")
    pin = _finite(exposure_pin, 0.0, 4.0, "exposure pin")
    if 0.0 < pin < 0.1:
        raise ValueError("Exposure pin must be 0 (auto) or between 0.1 and 4.0")
    pin_centi = int(round(pin * 100.0))
    flags = int(available) | ((pin_centi & 0xFFF) << 8)
    return DEBUG_VIEW_CONFIG.pack(DEBUG_VIEW_MAGIC, _uint(sequence, "sequence"),
                                  DEBUG_VIEW_ABI, index, flags)


def pack_scene_keys(sequence, bindings):
    """The Scene Builder viewport chords; a cleared action publishes vk 0."""
    from .editor_actions import SCENE_KEYS_WIRE_ACTIONS, EditorBinding
    if not isinstance(bindings, dict):
        raise ValueError("Scene Builder bindings must be a mapping")
    values = []
    for name in SCENE_KEYS_WIRE_ACTIONS:
        binding = bindings.get(name)
        if binding is None:
            values += [0, 0]
            continue
        if not isinstance(binding, EditorBinding):
            raise ValueError("Scene Builder bindings must be EditorBinding values or None")
        values += [binding.vk, binding.modifiers]
    return SCENE_KEYS.pack(SCENE_KEYS_MAGIC, _uint(sequence, "sequence"), SCENE_KEYS_ABI,
                           *values)


def pack_framing_grid(sequence, enabled, binding=None, guide=None):
    """Guide flags plus the binding in the reserved field (vk | mods << 16).

    ``guide`` is a ``cinema.FramingGuide``; the untouched default (thirds and
    centre cross, no matte) publishes the legacy flags ``1``, any other
    choice the extended word (``cinema.framing_flags``).
    """
    if type(enabled) is not bool:
        raise ValueError("Framing guide switch must be a boolean")
    from . import cinema
    if guide is None:
        guide = cinema.FramingGuide()
    if not isinstance(guide, cinema.FramingGuide):
        raise ValueError("Framing guide must be a FramingGuide")
    flags = cinema.framing_flags(enabled, guide)
    if not cinema.valid_framing_flags(flags):
        raise ValueError("Framing guide settings are out of range")
    reserved = _pack_binding_slot(binding, "Framing guide")
    return FRAMING_GRID.pack(FRAMING_GRID_MAGIC, _uint(sequence, "sequence"), FRAMING_GRID_ABI,
                             flags, reserved)


def pack_level_view(sequence, binding=None, standard_aspect=None):
    """Level-view binding plus the project's normal framing."""
    reserved = _pack_binding_slot(binding, "Level view")
    aspect = 0.0 if standard_aspect is None else float(standard_aspect)
    if aspect and (not math.isfinite(aspect) or not .5 <= aspect <= 4):
        raise ValueError("Level view framing must be between 0.5 and 4")
    return LEVEL_VIEW.pack(LEVEL_VIEW_MAGIC, _uint(sequence, "sequence"), LEVEL_VIEW_ABI,
                           int(binding is not None), reserved, aspect)


def pack_extra_keys(sequence, record_binding=None, clear_binding=None):
    """Extra camera/export shortcuts (Record video, Clear all cameras)."""
    return EXTRA_KEYS.pack(
        EXTRA_KEYS_MAGIC, _uint(sequence, "sequence"), EXTRA_KEYS_ABI,
        _pack_binding_slot(record_binding, "Record video"),
        _pack_binding_slot(clear_binding, "Clear all cameras"),
        0, 0,
    )


def pack_camera_list(sequence, project, revision, first=0, *, can_undo=False, can_redo=False):
    revision = _uint(revision, 'camera list revision')
    first = _uint(first, 'camera list page')
    total = len(project.keyframes)
    if (not revision or first > max(0, total - 1)
            or first % CAMERA_LIST_COUNT and first != max(0, total - CAMERA_LIST_COUNT)):
        raise ValueError('Invalid camera list page or revision')
    keys = project.keyframes[first:first + CAMERA_LIST_COUNT]
    flags = int(bool(can_undo)) | int(bool(can_redo)) << 1
    data = bytearray(CAMERA_LIST_BYTES)
    CAMERA_LIST_HEADER.pack_into(data, 0, b'DLYCAMS1', _uint(sequence, 'sequence'),
                                 1, revision, total, first, len(keys), flags, 0)
    from .path import channel_value
    for index, key in enumerate(keys):
        roll = channel_value(key, 'roll')
        if (not all(math.isfinite(v) for v in (key.time, key.aspect_ratio, roll))
                or key.time < 0 or not .5 <= key.aspect_ratio <= 4
                or key.source not in ('free', 'attach')
                or index and key.time <= keys[index - 1].time):
            raise ValueError('Invalid camera list row')
        CAMERA_LIST_ROW.pack_into(data, CAMERA_LIST_HEADER.size + index * CAMERA_LIST_ROW.size,
                                  key.time, key.aspect_ratio, roll, int(key.source == 'attach'), 0)
    return bytes(data)

DOF_OFFSET = 2 * 1024 * 1024 + 3712
DOF_CONFIG = struct.Struct("<8s4I11d")
CITADEL_DOF_OFFSET = DOF_OFFSET + DOF_CONFIG.size
CITADEL_DOF = struct.Struct("<8s4I2d")
ATTACH_OFFSET = CITADEL_DOF_OFFSET + CITADEL_DOF.size
ATTACH_CONFIG = struct.Struct("<8s4IQ8I6I7d3IQ64s")
from ._runtime_generated import ATTACH_WIRE_FIELDS as ATTACH_FIELDS
ATTACH_NO_TARGET = 0xFFFFFFFF
ATTACH_OFFSET_LIMIT = 10000.0
ROSTER_OFFSET = 2 * 1024 * 1024 + 4096
ROSTER_ABI = 1
ROSTER_PLAYERS = 16
ROSTER_HEADER = struct.Struct("<8s4I")
ROSTER_ENTRY = struct.Struct("<2IQ96s")
ROSTER_BYTES = ROSTER_HEADER.size + ROSTER_ENTRY.size * ROSTER_PLAYERS
ATTACH_RESULT_OFFSET = ROSTER_OFFSET + ROSTER_BYTES
ATTACH_RESULT_ABI = 1
ATTACH_RESULT = struct.Struct("<8s4I4IQ6dd")
BONES_OFFSET = ATTACH_RESULT_OFFSET + ATTACH_RESULT.size
BONES_HEADER = struct.Struct("<8s4IQ2I")
BONES_COUNT = 256
BONES_BYTES = BONES_HEADER.size + BONES_COUNT * 64
PICKER_OFFSET = 2 * 1024 * 1024 + 22528
PICKER_RESULT = struct.Struct("<8s6IQiI64s7d")
FOLLOW_OFFSET = 2 * 1024 * 1024 + 23040
FOLLOW_CONFIG = struct.Struct("<8s4I3d")


def pack_follow(sequence, settings, *, available=False, active=False, pending=False, show_hud=False,
                hud_presets=None):
    from .follow_camera import FollowSettings, MODE_HERO_CHASE
    from .hud_presets import HUD_PRESETS_DEFAULT, HudPresets
    if not isinstance(settings, FollowSettings):
        raise ValueError("Invalid Game Follow settings")
    settings.values()
    if any(type(value) is not bool for value in (available, active, pending, show_hud)):
        raise ValueError("Game Follow switches must be booleans")
    flags = int(available) | int(active) << 1 | int(pending) << 2 | int(show_hud) << 3
    options = (int(bool(settings.custom_offsets))
               | (int(settings.mode == MODE_HERO_CHASE) << 1)
               | (int(bool(settings.steady_crouch)) << 3))
    if isinstance(hud_presets, HudPresets):
        options = hud_presets.pack_follow_reserved(options)
    return FOLLOW_CONFIG.pack(b'DLYFOLL1', _uint(sequence, 'sequence'), 1, flags, options,
                              settings.distance, settings.shoulder, settings.height)


def unpack_picker(data):
    if len(data) != PICKER_RESULT.size:
        raise ValueError("Invalid Bone Picker result size")
    if not any(data):
        return None
    (magic, sequence, abi, flags, request, handle, entity, model, selected, total,
     raw, *original) = PICKER_RESULT.unpack(data)
    name = _decode_cstr(raw, encoding="ascii", errors="strict")
    if (magic != b"DLYPICK1" or abi != 1 or sequence & 1 or flags & ~15 or
            not -1 <= selected < 4096 or not 0 <= total <= 4096 or
            any(not math.isfinite(value) for value in original) or
            (name and not _BONE_NAME_RE.fullmatch(name))):
        raise ValueError("Invalid Bone Picker result")
    return dict(sequence=sequence, request=request, active=bool(flags & 1),
                ready=bool(flags & 2), preview=bool(flags & 4), finishing=bool(flags & 8),
                handle=handle, entity_id=entity, model=model, selected=selected,
                total=total, name=name, original_pose=tuple(original))


def unpack_bones(data):
    if len(data) != BONES_BYTES:
        raise ValueError("Native bone picker returned the wrong size")
    magic, sequence, abi, handle, entity_id, model, count, total = BONES_HEADER.unpack_from(data)
    if magic != b"DLYBONE1" or abi != 1 or sequence & 1 or not count <= BONES_COUNT or not count <= total <= 4096:
        raise ValueError("Native bone picker protocol does not match this build")
    names = []
    for index in range(count):
        raw = data[BONES_HEADER.size + index * 64:BONES_HEADER.size + (index + 1) * 64]
        name = _decode_cstr(raw, encoding="ascii", errors="strict")
        if not _BONE_NAME_RE.fullmatch(name):
            raise ValueError("Native bone picker returned an invalid name")
        names.append(name)
    return {"sequence": sequence, "handle": handle, "entity_id": entity_id,
            "model": model, "names": names, "total": total}


def unpack_attach_result(data):
    """Parse the native attach result (snap / attached-fly offsets)."""
    if len(data) != ATTACH_RESULT.size:
        raise ValueError("Native attach result returned the wrong size")
    (magic, sequence, abi, flags, _reserved, handle, entity_index, point, _reserved2, model,
     *numbers) = ATTACH_RESULT.unpack(data)
    if magic != b"DLYATR01" or abi != ATTACH_RESULT_ABI or flags & ~3 or flags == 3:
        raise ValueError("Native attach result protocol does not match this build")
    if point > 2 or any(not math.isfinite(value) for value in numbers) or any(abs(value) > ATTACH_OFFSET_LIMIT for value in numbers[:6]) or not 0 <= numbers[6] <= 5:
        raise ValueError("Native attach result contains an invalid pose")
    return {"sequence": sequence, "valid": bool(flags & 1), "handle": handle,
            "snap_failure": _reserved2 if flags & 2 else 0,
            "config_sequence": _reserved,
            "entity_index": entity_index, "point": point, "model": model,
            "offset": tuple(numbers[:6]), "smoothing": numbers[6]}


def pack_attach(sequence, offsets, attach=None, preview=False, snap_request=0, picker=False):
    """Attach-camera block: schema offsets plus the selected key's attach state.

    Every offset comes from the live schema query, so the provider never
    hardcodes a layout. ``attach`` is the selected camera key's AttachKey data
    (or None for a free key) and drives the in-game card display.
    """
    values = []
    for name in ATTACH_FIELDS:
        if name not in offsets:
            raise ValueError("Missing attach camera field: " + name)
        value = _uint(offsets[name], "attach " + name)
        if not 8 <= value <= 0x8000:
            raise ValueError("Attach camera field is outside the reviewed range: " + name)
        values.append(value)
    flags = 1
    model = 0
    bone_hash = 0
    bone_name = b""
    handle = entity_id = target_index = point = hide = 0
    attached_keys = key_count = blend_ms = 0
    numbers = [0.0] * 7
    if attach is not None:
        if attach.get("selected", True):
            flags |= 2
        if preview and flags & 2:
            flags |= 4
        if picker and flags & 2:
            flags |= 8
        blend_ms = round(_finite(attach.get("source_blend", 0), 0, 10, "source blend") * 1000)
        handle = _uint(attach.get("handle", 0), "attach handle")
        entity_id = _uint(attach.get("entity_id", 0), "attach entity id")
        target_index = _uint(attach.get("target_index", ATTACH_NO_TARGET), "attach target index")
        if target_index != ATTACH_NO_TARGET and target_index >= ROSTER_PLAYERS:
            raise ValueError("Attach target index is out of range")
        point = _uint(attach.get("point", 0), "attach point")
        if point > 2:
            raise ValueError("Unknown attach point")
        bone = attach.get("bone", "")
        if point == 2:
            from .native_effects import model_token
            if not isinstance(bone, str) or len(bone) > 64 or not _BONE_NAME_RE.fullmatch(bone):
                raise ValueError("Choose a valid bone name")
            bone_name = bone.encode("ascii")
            bone_hash = model_token(bone)
        elif bone:
            raise ValueError("A bone name requires the Bone attach point")
        hide = 1 if attach.get("hide_body", True) else 0
        mode = attach.get("clearance_mode", "exact")
        if mode not in ("exact", "auto"):
            raise ValueError("Unknown attach clearance mode")
        hide |= 2 if mode == "auto" else 0
        orientation_mode = attach.get("orientation_mode", "legacy")
        if orientation_mode not in ("legacy", "rigid", "free"):
            raise ValueError("Unknown attach orientation mode")
        hide |= 4 if orientation_mode == "rigid" else 0
        lock_vertical_aim = attach.get("lock_vertical_aim", False)
        if type(lock_vertical_aim) is not bool:
            raise ValueError("Vertical aim lock must be true or false")
        hide |= 8 if lock_vertical_aim else 0
        dead_eyes_mode = attach.get("dead_eyes_mode", "off")
        if dead_eyes_mode not in ("off", "hold", "ragdoll"):
            raise ValueError("Unknown dead-eyes mode")
        if dead_eyes_mode == "hold":
            hide |= 16
        elif dead_eyes_mode == "ragdoll":
            hide |= 32
        if orientation_mode == "free":
            hide |= 64
        model = attach.get("model", 0)
        if (isinstance(model, bool) or not isinstance(model, int)
                or not 0 <= model <= 0xFFFFFFFFFFFFFFFF):
            raise ValueError("Invalid native editor attach model")
        offsets_value = attach.get("offset") or (0.0,) * 6
        if len(offsets_value) != 6:
            raise ValueError("Attach offsets need six numbers")
        for index, value in enumerate(offsets_value):
            numbers[index] = _finite(value, -ATTACH_OFFSET_LIMIT, ATTACH_OFFSET_LIMIT,
                                     "attach offset")
        numbers[6] = _finite(attach.get("smoothing", 0.0), 0, 5, "attach smoothing")
        attached_keys = _uint(attach.get("attached_keys", 0), "attach key count")
        key_count = _uint(attach.get("key_count", 0), "shot key count")
        if attached_keys > key_count or key_count > 100000:
            raise ValueError("Attach key counts are inconsistent")
    life_state_offset = 0
    raw_ls = offsets.get("life_state") if isinstance(offsets, dict) else None
    if isinstance(raw_ls, int) and not isinstance(raw_ls, bool) and 8 <= raw_ls <= 0x8000:
        life_state_offset = raw_ls
    abi = (7 if (hide & 112 or life_state_offset)
           else 6 if hide & 12
           else 5 if hide & 2
           else 4 if picker
           else (3 if blend_ms else 2))
    return ATTACH_CONFIG.pack(b"DLYATTC1", _uint(sequence, "sequence"), abi, flags, life_state_offset, model,
                              *values, handle, entity_id, target_index, point, hide, blend_ms,
                              *numbers, attached_keys, key_count,
                              _uint(snap_request, "snap request"), bone_hash, bone_name)


def unpack_roster(data):
    """Parse the native live player roster for the attach target picker."""
    if len(data) != ROSTER_BYTES:
        raise ValueError("Native attach roster returned the wrong size")
    magic, _sequence, abi, count, flags = ROSTER_HEADER.unpack_from(data)
    if magic != b"DLYROS01" or abi != ROSTER_ABI or count > ROSTER_PLAYERS or flags & ~1:
        raise ValueError("Native attach roster protocol does not match this build")
    players = []
    for index in range(count):
        handle, entity_index, model, path = ROSTER_ENTRY.unpack_from(
            data, ROSTER_HEADER.size + index * ROSTER_ENTRY.size)
        players.append({"handle": handle, "entity_index": entity_index, "model": model,
                        "model_path": _decode_cstr(path)})
    return {"available": bool(flags & 1), "players": players}


def pack_dof(sequence, enabled, values):
    if len(values) != 11 or not isinstance(enabled, bool):
        raise ValueError("Invalid native DOF settings")
    checked = [_finite(value, -3.4028234663852886e38, 3.4028234663852886e38, "DOF value")
               for value in values]
    if any(value not in (0, 1) for value in checked[:2]):
        raise ValueError("Invalid native DOF switch")
    return DOF_CONFIG.pack(b"DLYDOF01", _uint(sequence, "sequence"), 1, int(enabled), 0, *checked)


def pack_citadel_dof(sequence, available, enabled, sensor_size, focus_distance):
    """Optional Citadel DOF block; appended after the native DOF block."""
    if not isinstance(available, bool) or not isinstance(enabled, bool):
        raise ValueError("Invalid Citadel DOF switch")
    return CITADEL_DOF.pack(b"DLYCDOF1", _uint(sequence, "sequence"), 1, int(available),
                            int(enabled), _finite(sensor_size, .5, 3, "sensor size"),
                            _finite(focus_distance, 0, 10000, "focus distance"))


def _text(value, capacity):
    # The in-game fonts carry only Latin-1 glyphs; fold common Unicode punctuation to ASCII.
    text = (str(value).replace("\0", "").replace("\u2026", "...").replace("\u2014", "--")
            .replace("\u2013", "-").replace("\u2192", "->").replace("\u2019", "'"))
    return text.encode("utf-8")[:capacity - 1].decode("utf-8", errors="ignore").encode("utf-8")


def _finite(value, low, high, name):
    if isinstance(value, bool) or not isinstance(value, (float, int)) or not math.isfinite(value) or not low <= value <= high:
        raise ValueError(f"Invalid native editor {name}")
    return float(value)


def _uint(value, name):
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 0xffffffff:
        raise ValueError(f"Invalid native editor {name}")
    return value


# Stage mode rides in spare bits; the editor ABI and mapping size are unchanged.
# EditorConfig.reserved bit 28 asks for the Stage UI; EditorStatus.flags bit 7
# echoes it while the game is connected.
STAGE_CONFIG_SHIFT = 28
STAGE_STATUS_FLAG = 128
STAGE_STEP_SHIFT = 29
STAGE_STEP_FPS = (0, 30, 60, 120, 300, 600)


def stage_step_bits(fps) -> int:
    """EditorConfig.reserved bits 29..31 for a Stage fixed-step FPS (0 = off)."""
    if isinstance(fps, bool) or not isinstance(fps, int) or fps not in STAGE_STEP_FPS:
        raise ValueError("Stage fixed-step FPS must be 0, 30, 60, 120, 300, or 600")
    return STAGE_STEP_FPS.index(fps) << STAGE_STEP_SHIFT


def stage_step_fps(reserved) -> int:
    """The Stage fixed-step FPS in EditorConfig.reserved (codes 6 and 7 are off)."""
    code = (int(reserved) >> STAGE_STEP_SHIFT) & 7
    return STAGE_STEP_FPS[code] if code < len(STAGE_STEP_FPS) else 0


def pack_config(sequence, owner_sequence, ack_event, values):
    from .editor_actions import ACTION_ORDER, default_action_bindings, validate_action_bindings
    from .settings import DEFAULT_RESHADE_BINDING, validate_reshade_binding
    enabled = values.get("enabled", False)
    if not isinstance(enabled, bool):
        raise ValueError("Editor enabled must be a boolean")
    pause_after_capture = values.get("pause_after_capture", False)
    if type(pause_after_capture) is not bool:
        raise ValueError("Pause after capture must be a boolean")
    hero_take_recording = values.get("hero_take_recording", False)
    if type(hero_take_recording) is not bool:
        raise ValueError("Hero take recording flag must be a boolean")
    replay_lift_state = _uint(values.get("replay_lift_state", 0), "replay lift state")
    if replay_lift_state > 4:
        raise ValueError("Unknown replay lift state")
    camera_interp = values.get("camera_interpolation", "track")
    if isinstance(camera_interp, str) and camera_interp in CAMERA_INTERP_ORDER:
        camera_interp_code = CAMERA_INTERP_ORDER.index(camera_interp)
    elif type(camera_interp) is int and 0 <= camera_interp < len(CAMERA_INTERP_ORDER):
        camera_interp_code = camera_interp
    else:
        raise ValueError("Invalid native editor camera interpolation")
    scene_appearance_flags = _uint(values.get("scene_appearance_flags", 0), "scene appearance flags")
    if scene_appearance_flags > 127:
        raise ValueError("Unknown scene appearance flags")
    owner = values.get("owner", "disabled")
    if owner not in OWNERS or owner == "unfocused":
        raise ValueError("Unknown native editor input owner")
    bindings = validate_action_bindings(values.get("bindings") or default_action_bindings())
    reshade = validate_reshade_binding(values.get("reshade_binding", DEFAULT_RESHADE_BINDING), bindings)
    wire = []
    for name in ACTION_ORDER:
        binding = bindings[name]
        wire.extend((0, 0) if binding is None else (binding.vk, int(binding.ctrl) | int(binding.alt) << 1 | int(binding.shift) << 2))
    if len(wire) != 52:
        raise ValueError("Editor action table does not match the native build")
    count = _uint(values.get("camera_count", 0), "camera count")
    selected = _uint(values.get("selected_camera", 0), "selected camera")
    if selected >= max(1, count):
        raise ValueError("Selected native camera is out of range")
    tick = values.get("replay_tick", 0)
    if isinstance(tick, bool) or not isinstance(tick, int) or not -0x80000000 <= tick <= 0x7fffffff:
        raise ValueError("Invalid replay tick")
    playback_rate = _uint(values.get("playback_rate", 120), "playback update rate")
    if playback_rate not in (30, 60, 120):
        raise ValueError("Native editor playback update rate must be 30, 60, or 120")
    video_fps = _uint(values.get("video_fps", 60), "video fps")
    if video_fps not in VIDEO_FPS:
        raise ValueError("Native editor video FPS must be 30, 60, 120, 300, or 600")
    video_bitrate = _uint(values.get("video_bitrate_mbps", 20), "video bitrate")
    if video_bitrate not in VIDEO_BITRATE_MBPS:
        raise ValueError("Native editor video bitrate must be 10, 20, or 40 Mbps")
    video_encoder = _uint(values.get("video_encoder", 0), "video encoder")
    if video_encoder > VIDEO_CODEC_MAX:
        raise ValueError("Unknown native editor video encoder")
    for key, msg in (
        ("video_depth", "Depth master must be a boolean"),
        ("video_depth_exr", "Depth EXR sequence must be a boolean"),
    ):
        if type(values.get(key, False)) is not bool:
            raise ValueError(msg)
    if values.get("video_depth_exr") and not values.get("video_depth"):
        raise ValueError("The depth EXR sequence requires the depth master")
    for key, msg in (
        ("video_layer_world", "Video layer must be a boolean"),
        ("video_layer_players", "Video layer must be a boolean"),
        ("video_layer_effects", "Video layer must be a boolean"),
        ("video_ae_camera", "After Effects camera export must be a boolean"),
        ("video_usd_camera", "USD camera export must be a boolean"),
        ("video_sfx_ref", "Reference SFX export must be a boolean"),
        ("video_game_audio", "Game audio export must be a boolean"),
        ("video_reconstructed_audio", "Reconstructed audio export must be a boolean"),
        ("blender_exporting", "Blender export state must be a boolean"),
        ("video_clean_world_plate", "Clean World plate must be a boolean"),
        ("video_layer_sky", "Sky layer must be a boolean"),
        ("video_world_hide_shadows", "World shadow suppression must be a boolean"),
        ("video_layer_npcs", "NPCs layer must be a boolean"),
        ("video_players_edge_aa", "Players edge anti-aliasing must be a boolean"),
    ):
        if type(values.get(key, False)) is not bool:
            raise ValueError(msg)
    camera_export_flags = _pack_bits(values, (
        ("video_usd_camera", 1), ("blender_exporting", 2), ("video_sfx_ref", 4),
        ("video_clean_world_plate", 8), ("video_layer_sky", 16),
        ("video_world_hide_shadows", 32), ("video_layer_npcs", 64),
        ("video_players_edge_aa", 128),
    ))
    video_flags = _pack_bits(values, (
        ("video_fixed_step", 1), ("video_depth", 2), ("video_depth_exr", 4),
        ("video_layer_world", 8), ("video_layer_players", 16), ("video_layer_effects", 32),
        ("video_pov", 64), ("video_ae_camera", 128),
    ))
    video_speed = _finite(values.get("video_speed", 1.0), .05, 4, "video export speed")
    from . import shutter
    shutter_samples = values.get("video_shutter_samples", 1)
    if not shutter.valid_samples(shutter_samples):
        raise ValueError("Motion blur samples must be 1, 4, 8, 16 or 32")
    shutter_angle = values.get("video_shutter_angle", shutter.DEFAULT_ANGLE)
    if not shutter.valid_angle(shutter_angle):
        raise ValueError("Shutter angle must be 90, 180 or 360 degrees")
    shutter_profile = values.get("video_shutter_profile", shutter.DEFAULT_PROFILE)
    if isinstance(shutter_profile, str) and shutter.valid_profile(shutter_profile):
        shutter_profile_code = shutter.profile_code(shutter_profile)
    elif type(shutter_profile) is int and 0 <= shutter_profile <= 2:
        shutter_profile_code = shutter_profile
    else:
        raise ValueError("Invalid shutter profile")
    shutter_centered = values.get("video_shutter_centered", False)
    if type(shutter_centered) is not bool:
        raise ValueError("Centered shutter must be a boolean")
    aov_bools = (
        ("video_aov_beauty_hdr", 0),
        ("video_aov_players_hdr", 1),
        ("video_aov_emission", 2),
        ("video_aov_shadows", 3),
        ("video_aov_shadow_ao", 4),
        ("video_aov_multipart", 5),
        ("video_aov_crypto_hero", 10),
        ("video_aov_crypto_object", 11),
        ("video_aov_crypto_material", 12),
        ("video_shutter_linear", 13),
    )
    aov_bits = 0
    for key, bit in aov_bools:
        val = values.get(key, False)
        if type(val) is not bool:
            raise ValueError(f"AOV option {key} must be a boolean")
        if val:
            aov_bits |= 1 << (CONFIG_AOV_SHIFT + bit)
    aov_norm = values.get("video_aov_normal_mode", "off")
    if isinstance(aov_norm, str) and aov_norm in AOV_NORMAL_TO_CODE:
        aov_norm_code = AOV_NORMAL_TO_CODE[aov_norm]
    elif type(aov_norm) is int and 0 <= aov_norm <= 2:
        aov_norm_code = aov_norm
    else:
        raise ValueError("Invalid AOV normal mode")
    aov_comp = values.get("video_aov_compression", "zip")
    if isinstance(aov_comp, str) and aov_comp in AOV_COMPRESSION_TO_CODE:
        aov_comp_code = AOV_COMPRESSION_TO_CODE[aov_comp]
    elif type(aov_comp) is int and 0 <= aov_comp <= 2:
        aov_comp_code = aov_comp
    else:
        raise ValueError("Invalid AOV EXR compression")
    odt_raw = values.get("video_odt_mode", "deadlock")
    if isinstance(odt_raw, str) and odt_raw in ODT_MODE_TO_CODE:
        odt_code = ODT_MODE_TO_CODE[odt_raw]
    elif type(odt_raw) is int and 0 <= odt_raw <= 3:
        odt_code = odt_raw
    else:
        raise ValueError("Invalid ODT mode")
    aov_bits |= ((aov_norm_code << (CONFIG_AOV_SHIFT + 6))
                 | (aov_comp_code << (CONFIG_AOV_SHIFT + 8))
                 | (odt_code << (CONFIG_AOV_SHIFT + 14)))
    config_flags = (int(bool(values.get("invert_y", False)))
                    | (CONFIG_VIDEO_GAME_AUDIO if values.get("video_game_audio", False) else 0)
                    | (CONFIG_VIDEO_RECONSTRUCTED_AUDIO if values.get("video_reconstructed_audio", False) else 0)
                    | shutter.samples_code(shutter_samples) << CONFIG_SHUTTER_SAMPLES_SHIFT
                    | shutter.angle_code(shutter_angle) << CONFIG_SHUTTER_ANGLE_SHIFT
                    | shutter_profile_code << CONFIG_SHUTTER_PROFILE_SHIFT
                    | int(shutter_centered) << CONFIG_SHUTTER_CENTERED_SHIFT
                    | aov_bits)
    confetti_enabled = values.get("confetti_enabled", False)
    confetti_despawn = values.get("confetti_despawn_on_ground", False)
    if type(confetti_enabled) is not bool or type(confetti_despawn) is not bool:
        raise ValueError("Confetti switches must be booleans")
    confetti_height = round(_finite(values.get("confetti_spawn_height", 250.0),
                                    100, 1500, "confetti spawn height"))
    preset = values.get("confetti_preset", 0)
    if isinstance(preset, bool) or not isinstance(preset, int) or not 0 <= preset <= 15:
        raise ValueError("Particle preset must be a preset index")
    intensity = round(_finite(values.get("confetti_intensity", 1.0), .25, 3, "particle intensity") * 20)
    stage = values.get("stage", False)
    if type(stage) is not bool:
        raise ValueError("The Stage switch must be a boolean")
    step = stage_step_bits(values.get("stage_fixed_step_fps", 0))
    confetti = (confetti_height | int(confetti_enabled) << 16 |
                int(confetti_despawn) << 17 | preset << 18 | min(intensity, 63) << 22
                | int(stage) << STAGE_CONFIG_SHIFT | (step if stage else 0))
    return CONFIG.pack(
        CONFIG_MAGIC, _uint(sequence, "sequence"), EDITOR_ABI, int(enabled), OWNERS.index(owner),
        _uint(owner_sequence, "owner sequence"), selected, count, _uint(ack_event, "event acknowledgement"),
        config_flags, confetti,
        _finite(values.get("speed", 320.0), 1, 10000, "movement speed"),
        _finite(values.get("sensitivity", .12), .001, 10, "mouse sensitivity"),
        *wire, _text(values.get("shot_name", "Untitled shot"), 96), _text(values.get("message", ""), 128),
        _finite(values.get("duration", 0), 0, 1e9, "duration"),
        _finite(values.get("playhead", 0), 0, 1e9, "playhead"), tick,
        int(bool(values.get("playing", False))) | int(bool(values.get("busy", False))) << 1
        | int(pause_after_capture) << 2 | int(hero_take_recording) << 3
        | (replay_lift_state & 0x7) << 4
        | (camera_interp_code & 0x3) << CAMERA_INTERP_SHIFT,
        _finite(values.get("playback_speed", 1.0), .05, 4, "playback speed"),
        playback_rate, 0 if reshade is None else reshade.vk,
        0 if reshade is None else reshade.modifiers,
        video_fps, video_bitrate, video_encoder, video_flags, video_speed,
        struct.pack("<f", _finite(values.get("pov_duration", 10), .1, 120, "POV duration"))
        if values.get("video_pov") else b"\0" * 4, camera_export_flags,
        scene_appearance_flags)


def unpack_status(data, ack_event=0):
    from .editor_actions import ACTION_ORDER
    if len(data) != STATUS_BYTES:
        raise ValueError("Native editor returned the wrong status size")
    if data == b"\0" * STATUS_BYTES:
        return {"ready": False, "enabled": False, "input_mode": "disabled", "events": [], "last_event": 0}
    h = HEADER.unpack_from(data)
    magic, seq, abi, owner, flags, selected, count, latest, dropped = h[:9]
    if magic != STATUS_MAGIC or abi != EDITOR_ABI or seq & 1 or owner >= len(OWNERS) or flags & ~255:
        raise ValueError("Native editor protocol or input state does not match this build")
    speed, pose, message, phase, tick, reserved, frames = h[9], list(h[10:17]), h[17], *h[18:]
    if not all(math.isfinite(x) for x in [speed, phase, *pose]) or not 0 <= speed <= 10000:
        raise ValueError("Native editor returned invalid camera data")
    events = []
    action_names = ACTION_ORDER + EXTRA_ACTIONS
    for index in range(EVENT_COUNT):
        fields = EVENT.unpack_from(data, HEADER.size + EVENT.size * index)
        serial, action, value, *tail = fields
        if not serial or serial <= ack_event:
            continue
        event_pose, event_tick, paused = tail[:7], tail[7], tail[8]
        if serial > latest or action >= len(action_names) or paused not in (0, 1) or not all(math.isfinite(x) for x in [value, *event_pose]):
            raise ValueError("Native editor returned an invalid action")
        if action in (0, 1, REPLACE_TIME_ACTION_ID) and not .25 <= event_pose[6] <= 8:
            raise ValueError("Native capture returned an invalid framing value")
        events.append({"sequence": serial, "action": action_names[action], "action_id": action,
                       "value": value, "pose": event_pose, "tick": event_tick, "paused": bool(paused)})
    events.sort(key=lambda event: event["sequence"])
    serials = [e["sequence"] for e in events]
    if len(set(serials)) != len(serials) or (serials and serials != list(range(ack_event + 1, serials[-1] + 1))):
        raise ValueError("Native editor action queue lost synchronization; stop and reconnect the editor")
    vis_code = reserved & 0xFF
    engine_paused = bool(reserved & 0x200) if (reserved & 0x100) else None
    return {"ready": bool(flags & 16), "enabled": bool(flags & 1), "focused": bool(flags & 2),
            "paused": bool(flags & 4), "flight_active": bool(flags & 8), "overlay_available": bool(flags & 32),
            "input_available": bool(flags & 64), "stage": bool(flags & STAGE_STATUS_FLAG),
            "engine_paused": engine_paused,
            "input_mode": OWNERS[owner],
            "console_open": owner == 4, "game_ui": owner == 3, "reshade_open": owner == 6,
            "selected_camera": selected, "camera_count": count, "last_event": latest, "dropped_events": dropped,
            "speed": speed, "applied_pose": pose, "message": _decode_cstr(message),
            "visualization_state": ({0: "disconnected", 1: "waiting", 2: "ready", 3: "disabled",
                                     4: "invalid", 5: "updating", 6: "unavailable"}.get(vis_code, "unknown")),
            "phase": phase, "tick": tick, "frame_count": frames, "events": events}
