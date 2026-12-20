"""Versioned native-editor messages, separate from the camera path payload.

The editor owns configuration and acknowledgements. The game owns its status
and bounded event ring. No console command strings cross this interface.
"""
from __future__ import annotations

import math
import struct
from .editor_dof import ACTIONS as DOF_ACTIONS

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
# Appended actions preserve all earlier IDs and existing shared-memory layouts.
EXTRA_ACTIONS += ("level_view",)
# Selected authored camera: value = camera index; pose[0] = list revision (119).
EXTRA_ACTIONS += ("seek_camera",)
EXTRA_ACTIONS += ("set_video_ae_camera",)
EXTRA_ACTIONS += ("set_video_usd_camera",)
EXTRA_ACTIONS += ("set_attach_vertical_aim_lock",)
EXTRA_ACTIONS += ("export_blender", "cancel_blender")  # IDs 123, 124
# Scene drawer weather controls, IDs 125-136 (dolly_editor.hpp SetWeatherPreset..).
WEATHER_ACTIONS = ("set_weather_preset", "set_weather_intensity", "set_weather_build_up",
                   "set_wind_direction", "set_wind_speed", "set_wind_gusts",
                   "set_weather_hero_wakes", "set_flake_size", "set_precipitation_density",
                   "set_weather_coating", "set_weather_height_ceiling",
                   "set_weather_include_effects")
EXTRA_ACTIONS += WEATHER_ACTIONS
EXTRA_ACTIONS += ("set_particle_preset", "set_particle_intensity")  # IDs 137, 138
# Scene drawer lens rain controls, IDs 139-145 (dolly_editor.hpp SetLensRain..).
LENS_ACTIONS = ("set_lens_rain", "set_lens_amount", "set_lens_size", "set_lens_slide",
                "set_lens_trails", "set_lens_refraction", "set_lens_softness")
EXTRA_ACTIONS += LENS_ACTIONS
EXTRA_ACTIONS += ("set_weather_hero_tracks",)  # ID 146 (dolly_editor.hpp SetWeatherHeroTracks)
EXTRA_ACTIONS += ("set_debug_view",)  # ID 147 (dolly_editor.hpp SetDebugView)
EXTRA_ACTIONS += ("set_weather_quality",)  # ID 148 (dolly_editor.hpp SetWeatherQuality)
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
# Riggable characters, appended strictly after 168:
#   rig_control: value = placed index, pose[0] = control id (rig_pose.CONTROL_IDS
#                order), pose[1] = degrees (clamped to the control's range)
#   rig_bone: value = placed index, pose[0] = bone key (bit 31 set),
#             pose[1..3] = pitch, yaw, roll degrees (all zero removes it)
#   rig_reset: value = placed index, pose[0] = 0 resets every quick control
#              and bone override (the base preset stays), otherwise a bone key
#              whose override is removed
#   rig_preset: value = placed index, pose[0] = base preset (0 bind, 1 idle)
# Exact ids: 169 rig_control, 170 rig_bone, 171 rig_reset, 172 rig_preset.
SANDBOX_RIG_ACTIONS = ("scene_sandbox_rig_control", "scene_sandbox_rig_bone",
                       "scene_sandbox_rig_reset", "scene_sandbox_rig_preset")
# Animation clips, appended strictly after 172:
#   rig_clip: value = placed index, pose[0] = clip id (vnmclip FNV-1a of the
#             lowercase path; 0 stops the clip), pose[1] = time (s),
#             pose[2] = speed (0.25..2), pose[3] = flags (1 loop, 2 in place,
#             4 paused), pose[4] = 1 merges a scrub / speed gesture into the
#             previous step of the same character
#   rig_freeze: value = placed index, pose[0] = token, pose[1] = slot,
#               pose[2] = total bones (0..64), pose[3] = bone key,
#               pose[4..6] = pitch, yaw, roll. One event per frozen bone; the
#               last slot commits the whole freeze as one undo step.
# Exact ids: 173 rig_clip, 174 rig_freeze.
SANDBOX_CLIP_ACTIONS = ("scene_sandbox_rig_clip", "scene_sandbox_rig_freeze")
# Secondary motion (Rig drawer Cloth page), appended strictly after 174:
#   rig_cloth: value = placed index, pose[0] = flags (1 enabled, 2 freeze),
#              pose[1..4] = stiffness, damping (0..1), gravity, wind (0..2),
#              pose[5] = 1 merges a slider drag into the previous step of the
#              same character
# Exact id: 175 rig_cloth.
SANDBOX_CLOTH_ACTIONS = ("scene_sandbox_rig_cloth",)
# Hands, face and extras (Rig drawer Pose page), appended strictly after 175:
#   rig_detail: value = placed index, pose[0] = group (0 hands, 1 face,
#               2 extras), pose[1] / pose[2] = controls 0..3 / 4..7 of the
#               group as bytes biased by 128, low byte first (exact
#               integers), pose[3] = 1 merges a slider drag into the previous
#               step of the same character and group, pose[4..6] = 0;
#               pose[0] = 5 (6 merges a drag) is the animator's Root instead:
#               pose[1..3] = x, y, z model units, pose[4..6] = pitch, yaw,
#               roll degrees
# Exact id: 176 rig_detail.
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
# Appearance (Rig drawer Pose page), appended strictly after 177:
#   rig_mesh_groups: value = placed index, pose[0] = op (0 set, 1 back to the
#                    model default), pose[1] = mask bits 0..31, pose[2] = bits
#                    32..63 (both 0 for a reset), pose[3..6] = 0
#   rig_prop: value = placed character index, pose[0] = hero prop id
#             (hero_props.HERO_PROPS index), pose[1..6] = 0; spawns the prop
#             onto the character's bone, or removes it when already held
# Exact ids: 178 rig_mesh_groups, 179 rig_prop.
SANDBOX_APPEARANCE_ACTIONS = ("scene_sandbox_rig_mesh_groups", "scene_sandbox_rig_prop")
# Animation timeline (the bottom dock's Anim mode), appended strictly after
# 179. `value` is the target: a placed index for an add / capture, else the
# strip or key index (0..255). pose[0] is the op:
#   anim_timeline: op 0 duration pose[1] (1..300 s); op 1 playhead pose[1]
#                  (0..duration, session only, no Undo step); op 2 loop
#                  pose[1] (0 / 1); pose[2..6] = 0
#   anim_clip: op 0 add a strip on the character at `value`: pose[1] clip id
#              (exact integer), pose[2] start, pose[3] length (>= 0.05 s),
#              pose[4] speed (0.25..2), pose[5] flags (1 loop, 2 in place),
#              pose[6] = 0; op 1 edit strip `value`: pose[1] start,
#              pose[2] length, pose[3] trim in, pose[4] speed, pose[5] flags,
#              pose[6] = 1 merges a drag into the previous step; op 2 delete
#              strip `value`, pose[1..6] = 0
#   anim_pose_key / anim_move_key: op 0 key the object at `value` at
#              pose[1] seconds (a character's pose layers / any object's
#              transform and a light's look); op 1 retime key `value` to
#              pose[1], pose[6] = 1 merges a drag; op 2 set key `value`'s
#              easing to pose[1] (0 linear, 1 smooth, 2 step); op 3 delete
#              key `value`; op 4 (the Curves dock) set graph channel pose[1]
#              of key `value` to pose[2] (anim_timeline.MOVE_CHANNELS, or a
#              face detail index), pose[6] = 1 merges a drag. Unused values
#              are 0.
# Exact ids: 180 anim_timeline, 181 anim_clip, 182 anim_pose_key,
# 183 anim_move_key.
SANDBOX_ANIM_ACTIONS = ("scene_anim_timeline", "scene_anim_clip", "scene_anim_pose_key",
                        "scene_anim_move_key")
# Light softness (Scene drawer Light inspector), appended strictly after 183:
#   set_softness: value = placed index, pose[0] = softness 0..1 (Blender's
#                 light radius / spot blend); keyed like radius and cones.
# Exact id: 184 set_softness.
SANDBOX_LIGHT_ACTIONS = ("scene_sandbox_set_softness",)
# Filmmaker pack (Scene drawer character inspector and Rig drawer Pose page),
# appended strictly after 184:
#   add_three_point_rig: value = placed character index, pose[0] = mood
#                        (0 studio neutral, 1 warm noir, 2 cool rim),
#                        pose[1..6] = 0; adds Key, Fill and Rim in one step
#   rig_mirror: value = placed character index, pose[0..6] = 0; mirrors the
#               pose left to right in one step
#   rig_pose_lib: value = placed character index, pose[0] = op (0 apply,
#                 1 save the current pose, 2 delete a saved pose), pose[1] =
#                 library pose id (0..65535; 0 for a save), pose[2..6] = 0
# Exact ids: 185 add_three_point_rig, 186 rig_mirror, 187 rig_pose_lib.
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
# Prop attachment (the Scene drawer's Attachment section on a placed prop),
# appended strictly after 193:
#   scene_sandbox_attach: value = rig_pose.encode_attach_request(index, op,
#                         parent, target): the prop's placed index, op 0
#                         detach / 1 attach, the character's placed index and
#                         the socket (0..4, rig_pose.ATTACH_POINTS) or bone key
#                         (bit 31 set); pose[0..5] = position and angles,
#                         pose[6] = scale: bone-local on attach (Snap to bone
#                         zeroes them, Keep world pose keeps the prop in
#                         place), world on detach (baked so nothing jumps).
#                         One Undo step either way.
# Exact id: 194 scene_sandbox_attach.
SANDBOX_ATTACH_ACTIONS = ("scene_sandbox_attach",)
# Multi-camera cut switcher (the Anim dock's Camera lane, dolly.camera_cuts),
# appended strictly after 194:
#   scene_anim_camera: value = camera id 0..7, pose[0] = op: 0 edit that
#                      camera (its keys become the edited path), 1 add the
#                      next camera and edit it (value 0), 2 delete that camera
#                      (never Cam A) with its cut strips; pose[1..6] = 0
#   scene_anim_cut: pose[0] = op: 0 add a cut of camera `value` at pose[1] s
#                   for pose[2] s; 1 move / trim cut `value` (0..31) to
#                   pose[1] start, pose[2] length, pose[6] = 1 merges a drag;
#                   2 switch cut `value` to camera pose[1]; 3 split cut
#                   `value` at pose[1] s; 4 delete cut `value`; 5 blend cut
#                   `value` in over pose[1] s (0..5, 0 = a hard cut) with ease
#                   pose[2] (0 linear, 1 smooth, 2 ease in, 3 ease out),
#                   pose[6] = 1 merges a drag. Unused 0.
# Every edit is one Undo step (a merged drag included).
# Exact ids: 195 scene_anim_camera, 196 scene_anim_cut.
CAMERA_CUT_ACTIONS = ("scene_anim_camera", "scene_anim_cut")
# Stage settings (the Scene drawer, Stage sessions only), appended strictly
# after 196:
#   set_stage_map_events: value 1 pauses the live map's events (the default:
#                         passive soul payouts and soul crates stay off), 0
#                         resumes them; no pose. Published back as bit 3 of
#                         scene_appearance_flags.
# Exact id: 197 set_stage_map_events.
STAGE_SETTING_ACTIONS = ("set_stage_map_events",)
EXTRA_ACTIONS += (SANDBOX_ACTIONS + SANDBOX_WORKFLOW_ACTIONS + SANDBOX_RIG_ACTIONS
                  + SANDBOX_CLIP_ACTIONS + SANDBOX_CLOTH_ACTIONS + SANDBOX_DETAIL_ACTIONS
                  + SANDBOX_IK_ACTIONS + SANDBOX_APPEARANCE_ACTIONS + SANDBOX_ANIM_ACTIONS
                  + SANDBOX_LIGHT_ACTIONS + SANDBOX_FILMMAKER_ACTIONS
                  + CINEMA_ACTIONS + STAGE_FX_ACTIONS + SANDBOX_ATTACH_ACTIONS
                  + CAMERA_CUT_ACTIONS + STAGE_SETTING_ACTIONS)
# Stage Export drawer:
#   set_video_sfx_ref: value 1 writes the reference SFX track
#                      (<stem>_sfx_ref.wav + <stem>_sfx_cues.json, stage_sfx)
#                      after a Stage take, 0 skips it; no pose. Stage only.
#                      Published back as bit 2 of camera_export_flags.
# Exact id: 198 set_video_sfx_ref.
STAGE_EXPORT_ACTIONS = ("set_video_sfx_ref",)
EXTRA_ACTIONS += STAGE_EXPORT_ACTIONS
# Scene drawer Sky and fog (weather.WeatherSettings fog_* and sky_* fields), appended
# strictly after 198 (dolly_editor.hpp SetFogColor..ResetAtmosphere):
#   set_fog_color: value 0, pose[0..2] the colour (0..1), pose[3] 1 merges a
#                  picker drag into one Undo step
#   set_fog_opacity: value 0..100 (percent)
#   set_fog_start / set_fog_end: value in world units
#   set_sky: value the sky choice (skybox.SKY_IDS order)
#   set_sky_yaw: value 0..360 degrees; set_sky_exposure: value 0.1..4
#   reset_atmosphere: value 0 resets the fog layer, 1 the sky
# Exact ids: 199 set_fog_color, 200 set_fog_opacity, 201 set_fog_start,
# 202 set_fog_end, 203 set_sky, 204 set_sky_yaw, 205 set_sky_exposure,
# 206 reset_atmosphere.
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
# Anim timeline clipboard (the Anim dock's Ctrl+C / Ctrl+V / Ctrl+D),
# appended strictly after 207 (dolly_editor.hpp SceneAnimClipboard):
#   scene_anim_clipboard: value = op: 0 begin (clears the staged selection),
#                         1 stage items: pose[0] = kind (1 clip strip, 2 pose
#                         key, 3 move key, 5 FX cue, 8 cut strip), pose[1] =
#                         the first index (a multiple of 240), pose[2..6] =
#                         48-bit index masks (bit b of pose[2 + j] stages index
#                         pose[1] + 48 j + b); 2 copy the staged items into
#                         the editor clipboard; 3 paste the clipboard at
#                         pose[0] seconds; 4 duplicate the staged items
#                         (FX cues at their own times on new FX tracks, strips
#                         right after the selection end, keys at the playhead
#                         pose[0] or 0.25 s later); 5 batch-set easing pose[0]
#                         (0..2) on staged keys; 6 reverse staged key times;
#                         7 space 3+ staged keys evenly per track; 8 scale
#                         staged key times by pose[0] (0.25..4.0, != 1.0);
#                         9 paste single-object clipboard onto target uid
#                         pose[1] at pose[0] seconds. Unused values 0.
#                         Each mutating op is one Undo step.
# Exact id: 208 scene_anim_clipboard.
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
# Browse FX favorites, appended strictly after 210 (dolly_editor.hpp
# SceneAnimFxFavorite):
#   scene_anim_fx_favorite: value = row id in vpk_particles.idx; no pose.
#                           Toggles the effect's star (vpk_particles.
#                           toggle_favorite rewrites user_fx_favorites.json and
#                           the index, which the popup reloads). Not an Undo
#                           step: favorites are user settings, not the shot.
# Exact id: 211 scene_anim_fx_favorite.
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
# Anim timeline audio and Face Capture (the Anim dock's M menu and the Rig
# drawer's Face Cap button), appended strictly after 212 (dolly_editor.hpp
# SceneAnimAudio, SceneOpenFaceCapture):
#   scene_anim_audio: value 0, pose[0] = op (ANIM_AUDIO_OPS):
#                     0 import audio (the desktop file picker), 1 add a marker
#                     at pose[1] s, 2 remove marker int(pose[1]), 3 toggle Snap
#                     to beats, 4 auto-detect beats, 5 set gain pose[1] dB
#                     (-36..12, a drag merges into one Undo step), 6 toggle
#                     Mute, 7 toggle Include in MP4 export, 8 clear the audio,
#                     9 live playback sync: pose[1] playing 0 / 1, pose[2] the
#                     playhead s, pose[3..4] the loop start / end (end <= start:
#                     no loop). Ops 1..8 are each one Undo step; 0 commits when
#                     a file is chosen; 9 never touches the shot.
#   scene_open_face_capture: value 0, no pose. Opens (or lifts) the desktop
#                            Face Capture window.
# Exact ids: 213 scene_anim_audio, 214 scene_open_face_capture.
ANIM_AUDIO_ACTIONS = ("scene_anim_audio", "scene_open_face_capture")
ANIM_AUDIO_OPS = ("import", "add_marker", "remove_marker", "toggle_snap", "detect_beats",
                  "set_gain", "toggle_mute", "toggle_export", "clear", "playback",
                  "move_marker", "rename_marker",
                  "toggle_bus_mute", "toggle_bus_solo", "cycle_duck", "toggle_stems",
                  "scan_sounds", "drop_sound", "drop_convo", "audition_sound",
                  "remove_clip", "move_clip")
EXTRA_ACTIONS += ANIM_AUDIO_ACTIONS
# Scene appearance extras, appended strictly after 214 (dolly_editor.hpp
# ToggleNoPopIn):
#   toggle_no_pop_in: value 0, no pose. Toggles journaled draw-distance pop-in
#                     suppression; published back as bit 4 of scene_appearance_flags.
# Exact id: 215 toggle_no_pop_in.
SCENE_APPEARANCE_EXTRA_ACTIONS = ("toggle_no_pop_in",)
EXTRA_ACTIONS += SCENE_APPEARANCE_EXTRA_ACTIONS
# Atmosphere extras (B-09), appended strictly after 215:
#   set_fog_clear_indoors: value 0|1, no pose.
#   set_sky_tint: value 0, pose[0..2] RGB 0..1, pose[3] merge flag 0|1.
# Exact ids: 216 set_fog_clear_indoors, 217 set_sky_tint.
ATMOSPHERE_EXTRA_ACTIONS = ("set_fog_clear_indoors", "set_sky_tint")
EXTRA_ACTIONS += ATMOSPHERE_EXTRA_ACTIONS
# Stage Collab (dolly_editor.hpp CollabCommand), appended strictly after 217:
#   collab_command: pose[0] is the op (COLLAB_OPS), ``value`` and pose[1..4] its
#   arguments:
#     0 open_desktop_dialog
#     1 host_room      value 0 Relay | 1 LAN, pose[1] default role 0 Viewer | 1 Editor
#     2 join_room      value 0 Relay | 1 LAN, pose[1..4] the room code: up to 24
#                      ASCII bytes as four little-endian 48-bit integers
#                      (collab_wire.encode_room_code_chunks); pose[5..6] are 0
#     3 leave_room     4 copy_code
#     5 jump_to_peer   value peer id
#     6 follow_peer    value peer id (0 stops following)
#     7 set_role       value peer id, pose[1] 0 Viewer | 1 Editor
#     8 workshop_mode  value default role 0 | 1, pose[1] apply to existing 0 | 1
#     9 kick_peer      value peer id
#     10 summon_all
#     11 drag_lock     value uid, pose[1] 1 acquire | 0 release
#     12 copy_peer_timeline   value peer id: copy tl:<peer>:* into this user's
#                             own timeline (one Undo step)
#     13 push_timeline_all    value 0, host only: every peer copies the host's
#                             timeline (stage:timeline_push)
#     14 set_display_name     value 0: pose[1..4] the name (24 ASCII bytes, the
#                             room-code chunks); value 1: back to the Steam name
#     15 set_passcode         value 0, pose[1..4] the passcode (24 ASCII bytes;
#                             empty clears it) for the next host / join
#     16 set_timeline_mirror  value 1 on | 0 off (mirror the followed peer's timeline)
#     17 set_local_playback   value playing 0|1, pose[1] playhead_s, pose[2] loop
#                             0|1, pose[3] duration_s (broadcast in presence)
# Exact id: 218 collab_command.
COLLAB_ACTIONS = ("collab_command",)
COLLAB_OPS = ("open_desktop_dialog", "host_room", "join_room", "leave_room", "copy_code",
              "jump_to_peer", "follow_peer", "set_role", "workshop_mode", "kick_peer",
              "summon_all", "drag_lock", "copy_peer_timeline", "push_timeline_all", "set_display_name",
              "set_passcode", "set_timeline_mirror", "set_local_playback")
EXTRA_ACTIONS += COLLAB_ACTIONS
COLLAB_COMMAND_ACTION_ID = 218
# Wave 1 closeout actions, appended strictly after 218:
#   219 toggle_auto_exposure_lock: value 0, no pose (scene_appearance_flags bit 5).
#   220 set_exposure_pin: value 0 (auto/restore) or 0.1..4.0 (scene_appearance_flags bit 6).
#   221 set_video_clean_world_plate: value 0|1 (camera_export_flags bit 3).
#   222 set_video_layer_sky: value 0|1 (camera_export_flags bit 4).
EXPOSURE_AND_PLATE_ACTIONS = (
    "toggle_auto_exposure_lock",
    "set_exposure_pin",
    "set_video_clean_world_plate",
    "set_video_layer_sky",
)
EXTRA_ACTIONS += EXPOSURE_AND_PLATE_ACTIONS
# B-14 Post-FX drawer (dolly.post_fx), appended strictly after 222:
#   223 set_post_fx_toggle:     value effect (post_fx.TOGGLES index), pose[0] 0|1.
#   224 set_post_fx_scalar:     value control (post_fx.PARAMS index), pose[0] the new value.
#   225 set_post_fx_warp_mode:  value 0 off | 1 fisheye | 2 panini.
#   226 set_post_fx_lut_preset: value preset (post_fx.PRESETS index; 5 custom).
#   227 browse_post_fx_lut:     value 0: pick a .cube on the desktop and import it.
#   228 reset_post_fx:          value 0: every effect back to the defaults (off).
POST_FX_ACTIONS = (
    "set_post_fx_toggle",
    "set_post_fx_scalar",
    "set_post_fx_warp_mode",
    "set_post_fx_lut_preset",
    "browse_post_fx_lut",
    "reset_post_fx",
)
EXTRA_ACTIONS += POST_FX_ACTIONS
# B-11 live FX filter (dolly.fx_filter), appended strictly after 228. A system
# travels as its 64-bit resource id in two exact 32-bit halves (fx_filter.split_hash):
#   229 set_fx_hidden:    value the row index, pose[0] 0|1, pose[1] hash_lo, pose[2] hash_hi.
#   230 set_fx_solo:      value 0 clear | 1 set, pose[0] hash_lo, pose[1] hash_hi.
#   231 set_fx_hide_all:  value 0|1 (also journals r_drawparticles).
#   232 reset_fx_filter:  value 0: every hide, the solo and Hide all off.
FX_FILTER_ACTIONS = (
    "set_fx_hidden",
    "set_fx_solo",
    "set_fx_hide_all",
    "reset_fx_filter",
)
EXTRA_ACTIONS += FX_FILTER_ACTIONS
# B-12 replay loop region and bookmarks (dolly.demo_loop), appended strictly
# after 232. None touches the shot or Undo:
#   233 set_loop_in:           value the tick, or -1 to clear In.
#   234 set_loop_out:          value the tick, or -1 to clear Out.
#   235 toggle_loop_region:    value 0 off | 1 on | 2 toggle.
#   236 clear_loop_region:     value 0.
#   237 set_loop_range:        value 0, pose[0] In, pose[1] Out (one bracket drag).
#   238 set_demo_marker:       value the tick, pose[0] colour 0..7, pose[1..6] the
#                              label (demo_workspace_wire.pack_label_pose; all
#                              zero = an automatic "Mark N").
#   239 remove_demo_marker:    value the tick.
#   240 set_export_loop_range: value 0 | 1 ("Use In/Out range", session only).
#   241 dismiss_demo_resume:   value 0.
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
# Speed curve (the Curves dock's Speed group, dolly.speed_curve), appended
# strictly after 241:
#   242 scene_anim_speed: pose[0] = op: 0 add a key at pose[1] s (pose[2] =
#                         speed 0.05..4, or 0 for the curve's value there;
#                         pose[3] = ease 0 linear / 1 smooth / 2 step); 1 move
#                         key `value` to pose[1] s, pose[2] x (pose[6] = 1
#                         merges a drag); 2 set key `value`'s ease to pose[1];
#                         3 delete key `value`; 4 reset to a constant 1.0x.
#                         Unused 0; each one Undo step.
SPEED_ACTIONS = ("scene_anim_speed",)
EXTRA_ACTIONS += SPEED_ACTIONS
# Sub-frame motion blur (the Export drawer's Motion blur row, dolly.shutter),
# appended strictly after 242:
#   243 set_video_shutter_samples: value = 1 (Off) / 4 / 8 / 16 / 32
#   244 set_video_shutter_angle:   value = 90 / 180 / 360
# Neither one changes Fixed-step; the row is inert without it.
SHUTTER_ACTIONS = ("set_video_shutter_samples", "set_video_shutter_angle")
EXTRA_ACTIONS += SHUTTER_ACTIONS
# The camera-preview PiP's in-PiP aim / FOV edit (B-16), appended strictly
# after 244:
#   245 pip_camera_edit: value = camera id 0..7; pose[0] op
#       0 edit key pose[1] (pose[6] its expected time), 1 insert a key at
#       pose[1] s (pose[6] 0) then nudge it; pose[2] dpitch, pose[3] dyaw
#       (degrees), pose[4] framing factor (0 unchanged, else 0.25..4),
#       pose[5] merge token (0 one Undo step; a wheel burst shares a token).
PIP_ACTIONS = ("pip_camera_edit",)
EXTRA_ACTIONS += PIP_ACTIONS
PIP_OP_EDIT_KEY = 0
PIP_OP_INSERT_AND_EDIT = 1
# Replay-to-Stage animated span lift (L2-02 + L4-08), appended strictly after 245:
#   246 replay_lift_to_stage: value = filter_mode (0 Near camera, 1 Selected, 2 All);
#       pose[0] start_tick (0 = auto from Replay In/Out or 3.0s window),
#       pose[1] end_tick (0 = auto), pose[2] selected_handle (0 = auto).
REPLAY_LIFT_ACTIONS = ("replay_lift_to_stage",)
EXTRA_ACTIONS += REPLAY_LIFT_ACTIONS
# Parametric physical camera rigs (L3-19), appended strictly after 246:
#   247 apply_camera_rig: value 0; pose[0] rig type (1 Rail, 2 Crane, 3 Orbit,
#       4 Tripod), pose[1] ease (0 Linear, 1 Ease in-out, 2 Ease in, 3 Ease out),
#       pose[2] duration, pose[3] radius/length/boom, pose[4] sweep, pose[5] lift Z,
#       pose[6] samples (0 = auto).
CAMERA_RIG_ACTIONS = ("apply_camera_rig",)
EXTRA_ACTIONS += CAMERA_RIG_ACTIONS
# Keyframable Stage constraints & 1-click prop hand-off (L2-07), strictly after 247:
#   248 scene_stage_constraint: value = slave index (0..63) or constraint id;
#       pose[0] op (0 add, 1 handoff, 2 set influence, 3 toggle mute, 4 remove, 5 bake).
STAGE_CONSTRAINT_ACTIONS = ("scene_stage_constraint",)
EXTRA_ACTIONS += STAGE_CONSTRAINT_ACTIONS
CONSTRAINT_OP_ADD = 0
CONSTRAINT_OP_HANDOFF = 1
CONSTRAINT_OP_SET_INFLUENCE = 2
CONSTRAINT_OP_TOGGLE_MUTE = 3
CONSTRAINT_OP_REMOVE = 4
CONSTRAINT_OP_BAKE = 5
STAGE_CONSTRAINT_OPS = ("add", "handoff", "set_influence", "toggle_mute", "remove", "bake")
# Live Play-Hero take recorder (L2-13), strictly after 248 (Stage only):
#   249 scene_hero_take: value = actor index (0..63), pose[0] op (0 start, 1 stop & bake, 2 cancel).
HERO_TAKE_ACTIONS = ("scene_hero_take",)
EXTRA_ACTIONS += HERO_TAKE_ACTIONS
HERO_TAKE_OP_START = 0
HERO_TAKE_OP_STOP_BAKE = 1
HERO_TAKE_OP_CANCEL = 2
HERO_TAKE_OPS = ("start", "stop_bake", "cancel")
# Deterministic ragdoll pose settle (L2-14), strictly after 249 (Stage only):
#   250 scene_ragdoll_settle: value = actor index (0..63), pose[0] preset (0..4), pose[1] strength.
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
# The last native action id (dolly_editor.hpp kEditorActionLast);
# tests check ``(editor_actions.ACTION_ORDER + EXTRA_ACTIONS)[LAST_ACTION]``.
LAST_ACTION = 256
# EditorConfig.flags: bit 0 invert Y, bits 8..10 the motion-blur samples code,
# bits 11..12 the shutter angle code (dolly.shutter; dolly_editor.hpp
# kEditorConfigShutterSamplesShift / kEditorConfigShutterAngleShift).
CONFIG_SHUTTER_SAMPLES_SHIFT = 8
CONFIG_SHUTTER_ANGLE_SHIFT = 11

# Optional completion signal in the unused mapping tail; existing offsets stay fixed.
CINEMATIC_OFFSET = 2 * 1024 * 1024 + 60000
CINEMATIC_STATUS = struct.Struct("<8s5I")

# Optional session-only debug view block in the unused mapping tail after
# cinematic status; existing offsets and layouts stay fixed.
DEBUG_VIEW_OFFSET = 2 * 1024 * 1024 + 60032
DEBUG_VIEW_ABI = 1
DEBUG_VIEW_MAGIC = b"DLYDBGV1"
DEBUG_VIEW_CONFIG = struct.Struct("<8s4I")

# Optional Scene Builder viewport & studio keys after the debug view block:
# the 6 Move / Rotate / Scale / X / Y / Z chords + 6 Scene Studio chords
# (Outliner / Whisper / Search / Drop / Layout / Settings) as (vk, modifiers) pairs.
# Unpublished, native falls back to G / R / S / X / Y / Z / O / T / K / Shift+D / U / Ctrl+Comma.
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
        for flag, bit in (("muted", ANIM_AUDIO_MUTED), ("snap_beats", ANIM_AUDIO_SNAP_BEATS),
                          ("include_in_export", ANIM_AUDIO_INCLUDE_EXPORT)):
            if track.get(flag):
                flags |= bit
        markers = [(float(m["time_s"]), _utf8_bytes(m.get("label", ""), ANIM_AUDIO_LABEL_BYTES))
                   for m in track.get("markers", ())][:ANIM_AUDIO_MARKERS]
    if any(float(v or 0.0) > 0.02 for v in face):
        flags |= ANIM_AUDIO_HAS_FACE_BAR
    if values.get("face_cap_active"):
        flags |= ANIM_AUDIO_FACE_CAP_ACTIVE
    if values.get("face_cap_recording"):
        flags |= ANIM_AUDIO_FACE_CAP_RECORDING
    if values.get("remote_play_want"):
        flags |= ANIM_AUDIO_REMOTE_PLAY_WANT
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
    markers = [{"time_s": tail[2 * i], "label": tail[2 * i + 1].split(b"\0", 1)[0].decode("utf-8")}
               for i in range(min(marker_count, ANIM_AUDIO_MARKERS))]
    return {"magic": magic, "sequence": sequence, "abi": abi, "flags": flags,
            "remote_play_seq": remote_seq, "duration_s": duration, "offset_s": offset,
            "gain_db": gain, "bpm": bpm,
            "name": name.split(b"\0", 1)[0].decode("utf-8"),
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
        if track.get("auto_duck"):
            flags |= ANIM_BUS_FLAG_AUTO_DUCK
        if track.get("export_stems"):
            flags |= ANIM_BUS_FLAG_EXPORT_STEMS
        duck_db = float(track.get("duck_amount_db", -12.0))
        muted_set = set(track.get("bus_muted") or ())
        if track.get("muted") and track.get("bus", "music") == "music":
            muted_set.add("music")
        if "music" in muted_set:
            flags |= ANIM_BUS_FLAG_MUSIC_MUTED
        if "voice" in muted_set:
            flags |= ANIM_BUS_FLAG_VOICE_MUTED
        if "sfx" in muted_set:
            flags |= ANIM_BUS_FLAG_SFX_MUTED
        solo = str(track.get("bus_solo") or "").strip().casefold()
        if solo == "music":
            flags |= ANIM_BUS_FLAG_MUSIC_SOLO
        elif solo == "voice":
            flags |= ANIM_BUS_FLAG_VOICE_SOLO
        elif solo == "sfx":
            flags |= ANIM_BUS_FLAG_SFX_SOLO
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
            "label": label.split(b"\0", 1)[0].decode("utf-8", errors="replace"),
            "peaks": list(peaks),
        })
    return {
        "magic": magic, "sequence": sequence, "abi": abi, "flags": flags,
        "duck_amount_db": duck_db,
        "audition_playing": bool(flags & ANIM_BUS_FLAG_AUDITION_PLAYING),
        "audition_pos_s": aud_pos, "audition_dur_s": aud_dur, "audition_seq": aud_seq,
        "audition_label": aud_label.split(b"\0", 1)[0].decode("utf-8", errors="replace"),
        "clips": clips,
    }


CAMERA_LIST_OFFSET = 2 * 1024 * 1024 + 23360
CAMERA_LIST_COUNT = 32
CAMERA_LIST_HEADER = struct.Struct("<8s8I")
CAMERA_LIST_ROW = struct.Struct("<3d2I")
CAMERA_LIST_BYTES = CAMERA_LIST_HEADER.size + CAMERA_LIST_COUNT * CAMERA_LIST_ROW.size

# Optional framing-guide block after the camera list; enabled state only.
FRAMING_GRID_OFFSET = 2 * 1024 * 1024 + 24424
FRAMING_GRID_ABI = 1
FRAMING_GRID_MAGIC = b"DLYGRID1"
FRAMING_GRID = struct.Struct("<8s4I")

# Optional live level-view block after the framing guide. Carries the binding
# plus the project's normal framing, so the native side can level the live
# paused camera without a round trip through Python.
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

# Experimental prop-persistence probe, appended after the object status block in
# the object page. Offsets must match dolly_editor.hpp exactly.
OBJECT_CONFIG_BYTES = 32 + 8 + 64 * 40          # EditorObjectConfig
OBJECT_STATUS_BYTES = 32                          # EditorObjectStatus
PROP_PROBE_OFFSET = 2 * 1024 * 1024 + 24576 + OBJECT_CONFIG_BYTES + OBJECT_STATUS_BYTES
PROP_PROBE_ABI = 1
PROP_PROBE_MAGIC = b"DLYPRP01"
PROP_PROBE_STATUS_MAGIC = b"DLYPRS01"
PROP_PROBE_CONFIG = struct.Struct("<8s4I")
PROP_PROBE_STATUS = struct.Struct("<8s4I" + "I" * 5 + "I" * 3 + "Q" + "Q" + "32s" + "I" * 6)
# request values
PROP_PROBE_CREATE = 1
PROP_PROBE_RECOUNT = 2


def pack_prop_probe(sequence, request):
    if request not in (PROP_PROBE_CREATE, PROP_PROBE_RECOUNT):
        raise ValueError("Prop probe request must be create or recount")
    return PROP_PROBE_CONFIG.pack(PROP_PROBE_MAGIC, _uint(sequence, "sequence"),
                                  PROP_PROBE_ABI, int(request), 0)


def unpack_prop_probe_status(data):
    if len(data) != PROP_PROBE_STATUS.size:
        raise ValueError("Prop probe status returned the wrong size")
    if not any(data):
        return None
    fields = PROP_PROBE_STATUS.unpack(data)
    magic, sequence, abi, state, resolved = fields[:5]
    if magic != PROP_PROBE_STATUS_MAGIC or abi != PROP_PROBE_ABI or sequence & 1:
        raise ValueError("Prop probe status does not match this build")
    return {"sequence": sequence, "state": state, "resolved": resolved,
            "before_count": fields[5], "after_count": fields[6],
            "entity_handle": fields[7], "calls": fields[8], "error": fields[9],
            "alive_after_create": fields[10], "alive_after_seek": fields[11],
            "entity_index": fields[12],
            "entity_ptr": fields[13], "identity_ptr": fields[14],
            "entity_class": fields[15].split(b"\0", 1)[0].decode("ascii", "replace")}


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
    if binding is None:
        reserved = 0
    else:
        from .editor_actions import EditorBinding
        if not isinstance(binding, EditorBinding):
            raise ValueError("Framing guide binding must be an EditorBinding or None")
        reserved = binding.vk | binding.modifiers << 16
    return FRAMING_GRID.pack(FRAMING_GRID_MAGIC, _uint(sequence, "sequence"), FRAMING_GRID_ABI,
                             flags, reserved)


def pack_level_view(sequence, binding=None, standard_aspect=None):
    """Level-view binding plus the project's normal framing.

    ``standard_aspect`` is the project's normal aspect ratio; native level view
    returns the live paused camera to it. ``binding`` travels in the reserved
    field (vk | mods << 16) exactly like the framing guide.
    """
    if binding is None:
        reserved = 0
    else:
        from .editor_actions import EditorBinding
        if not isinstance(binding, EditorBinding):
            raise ValueError("Level view binding must be an EditorBinding or None")
        reserved = binding.vk | binding.modifiers << 16
    aspect = 0.0 if standard_aspect is None else float(standard_aspect)
    if aspect and (not math.isfinite(aspect) or not .5 <= aspect <= 4):
        raise ValueError("Level view framing must be between 0.5 and 4")
    return LEVEL_VIEW.pack(LEVEL_VIEW_MAGIC, _uint(sequence, "sequence"), LEVEL_VIEW_ABI,
                           int(binding is not None), reserved, aspect)


def pack_extra_keys(sequence, record_binding=None, clear_binding=None):
    """Extra camera/export shortcuts (Record video, Clear all cameras)."""
    from .editor_actions import EditorBinding

    def _pack_slot(binding, label):
        if binding is None:
            return 0
        if not isinstance(binding, EditorBinding):
            raise ValueError(f"{label} binding must be an EditorBinding or None")
        return binding.vk | (binding.modifiers << 16)

    return EXTRA_KEYS.pack(
        EXTRA_KEYS_MAGIC, _uint(sequence, "sequence"), EXTRA_KEYS_ABI,
        _pack_slot(record_binding, "Record video"),
        _pack_slot(clear_binding, "Clear all cameras"),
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


def pack_follow(sequence, settings, *, available=False, active=False, pending=False, show_hud=False):
    from .follow_camera import FollowSettings, MODE_HERO_CHASE
    if not isinstance(settings, FollowSettings):
        raise ValueError("Invalid Game Follow settings")
    settings.values()
    if any(type(value) is not bool for value in (available, active, pending, show_hud)):
        raise ValueError("Game Follow switches must be booleans")
    flags = int(available) | int(active) << 1 | int(pending) << 2 | int(show_hud) << 3
    options = int(bool(settings.custom_offsets)) | (int(settings.mode == MODE_HERO_CHASE) << 1)
    return FOLLOW_CONFIG.pack(b'DLYFOLL1', _uint(sequence, 'sequence'), 1, flags, options,
                              settings.distance, settings.shoulder, settings.height)


def unpack_picker(data):
    if len(data) != PICKER_RESULT.size:
        raise ValueError("Invalid Bone Picker result size")
    if not any(data):
        return None
    (magic, sequence, abi, flags, request, handle, entity, model, selected, total,
     raw, *original) = PICKER_RESULT.unpack(data)
    import re
    name = raw.split(b"\0", 1)[0].decode("ascii")
    if (magic != b"DLYPICK1" or abi != 1 or sequence & 1 or flags & ~15 or
            not -1 <= selected < 4096 or not 0 <= total <= 4096 or
            any(not math.isfinite(value) for value in original) or
            (name and not re.fullmatch(r"(?:[A-Za-z_][A-Za-z0-9_.]{0,63}|\$cloth_m[0-9]+p[0-9]+)", name))):
        raise ValueError("Invalid Bone Picker result")
    return dict(sequence=sequence, request=request, active=bool(flags & 1),
                ready=bool(flags & 2), preview=bool(flags & 4), finishing=bool(flags & 8),
                handle=handle, entity_id=entity, model=model, selected=selected,
                total=total, name=name, original_pose=tuple(original))


def unpack_bones(data):
    import re
    if len(data) != BONES_BYTES:
        raise ValueError("Native bone picker returned the wrong size")
    magic, sequence, abi, handle, entity_id, model, count, total = BONES_HEADER.unpack_from(data)
    if magic != b"DLYBONE1" or abi != 1 or sequence & 1 or not count <= BONES_COUNT or not count <= total <= 4096:
        raise ValueError("Native bone picker protocol does not match this build")
    names = []
    for index in range(count):
        raw = data[BONES_HEADER.size + index * 64:BONES_HEADER.size + (index + 1) * 64]
        name = raw.split(b"\0", 1)[0].decode("ascii")
        if not re.fullmatch(r"(?:[A-Za-z_][A-Za-z0-9_.]{0,63}|\$cloth_m[0-9]+p[0-9]+)", name):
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
            import re
            from .native_effects import model_token
            if not isinstance(bone, str) or len(bone) > 64 or not re.fullmatch(r"(?:[A-Za-z_][A-Za-z0-9_.]{0,63}|\$cloth_m[0-9]+p[0-9]+)", bone):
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
        if orientation_mode not in ("legacy", "rigid"):
            raise ValueError("Unknown attach orientation mode")
        hide |= 4 if orientation_mode == "rigid" else 0
        lock_vertical_aim = attach.get("lock_vertical_aim", False)
        if type(lock_vertical_aim) is not bool:
            raise ValueError("Vertical aim lock must be true or false")
        hide |= 8 if lock_vertical_aim else 0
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
    return ATTACH_CONFIG.pack(b"DLYATTC1", _uint(sequence, "sequence"), 6 if hide & 12 else 5 if hide & 2 else 4 if picker else (3 if blend_ms else 2), flags, 0, model,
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
                        "model_path": path.split(b"\0", 1)[0].decode("utf-8", errors="replace")})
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
# Bits 29..31 carry the Stage fixed-step FPS for an export that runs without the
# native video recorder (a standalone Players pass): 0 off, 1..5 these rates.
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
    if type(values.get("video_depth", False)) is not bool:
        raise ValueError("Depth master must be a boolean")
    if type(values.get("video_depth_exr", False)) is not bool:
        raise ValueError("Depth EXR sequence must be a boolean")
    if values.get("video_depth_exr") and not values.get("video_depth"):
        raise ValueError("The depth EXR sequence requires the depth master")
    for layer in ("world", "players", "effects"):
        if type(values.get("video_layer_" + layer, False)) is not bool:
            raise ValueError("Video layer must be a boolean")
    if type(values.get("video_ae_camera", False)) is not bool:
        raise ValueError("After Effects camera export must be a boolean")
    if type(values.get("video_usd_camera", False)) is not bool:
        raise ValueError("USD camera export must be a boolean")
    if type(values.get("video_sfx_ref", False)) is not bool:
        raise ValueError("Reference SFX export must be a boolean")
    # The video flags byte is full; further camera formats use their own byte.
    if type(values.get("blender_exporting", False)) is not bool:
        raise ValueError("Blender export state must be a boolean")
    if type(values.get("video_clean_world_plate", False)) is not bool:
        raise ValueError("Clean World plate must be a boolean")
    if type(values.get("video_layer_sky", False)) is not bool:
        raise ValueError("Sky layer must be a boolean")
    camera_export_flags = ((1 if values.get("video_usd_camera") else 0)
                           | (2 if values.get("blender_exporting") else 0)
                           | (4 if values.get("video_sfx_ref") else 0)
                           | (8 if values.get("video_clean_world_plate") else 0)
                           | (16 if values.get("video_layer_sky") else 0))
    video_flags = ((1 if values.get("video_fixed_step") else 0)
                   | (2 if values.get("video_depth") else 0)
                   | (4 if values.get("video_depth_exr") else 0)
                   | (8 if values.get("video_layer_world") else 0)
                   | (16 if values.get("video_layer_players") else 0)
                   | (32 if values.get("video_layer_effects") else 0)
                   | (64 if values.get("video_pov") else 0)
                   | (128 if values.get("video_ae_camera") else 0))
    video_speed = _finite(values.get("video_speed", 1.0), .05, 4, "video export speed")
    from . import shutter
    shutter_samples = values.get("video_shutter_samples", 1)
    if not shutter.valid_samples(shutter_samples):
        raise ValueError("Motion blur samples must be 1, 4, 8, 16 or 32")
    shutter_angle = values.get("video_shutter_angle", shutter.DEFAULT_ANGLE)
    if not shutter.valid_angle(shutter_angle):
        raise ValueError("Shutter angle must be 90, 180 or 360 degrees")
    config_flags = (int(bool(values.get("invert_y", False)))
                    | shutter.samples_code(shutter_samples) << CONFIG_SHUTTER_SAMPLES_SHIFT
                    | shutter.angle_code(shutter_angle) << CONFIG_SHUTTER_ANGLE_SHIFT)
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
    # Bits 0..15 spawn height, 16 enabled, 17 despawn, 18..21 preset, 22..27
    # intensity x 20, 28 Stage session (no replay; Replay-only controls hidden),
    # 29..31 Stage fixed-step FPS code (only meaningful with bit 28).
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
        | (replay_lift_state & 0x7) << 4,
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
        if action in (0, 1) and not .25 <= event_pose[6] <= 8:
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
            "speed": speed, "applied_pose": pose, "message": message.split(b"\0", 1)[0].decode("utf-8", errors="replace"),
            "visualization_state": ({0: "disconnected", 1: "waiting", 2: "ready", 3: "disabled",
                                     4: "invalid", 5: "updating", 6: "unavailable"}.get(vis_code, "unknown")),
            "phase": phase, "tick": tick, "frame_count": frames, "events": events}
