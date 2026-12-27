# Scene sandbox wire contract (Stage 1: Python)

Stage 1 ships the Python editor, cache and desktop page. Stage 2 binds the C++
helper to the byte-for-byte contract below. No native file is changed by Stage 1.

Everything is little-endian and tightly packed (`struct` `<`): no compiler
alignment padding exists in the block, unlike a C++ struct with natural
alignment. If Stage 2 defines C++ structs, use `#pragma pack(push, 1)` or
`alignas(1)` and `static_assert` the sizes.

## Shared mapping

All existing offsets are unchanged. The sandbox appends one 32 KiB page after
the replay-event page:

| region | offset | bytes |
| --- | --- | --- |
| camera control | 0 | 2,097,152 |
| legacy tail (camera list, framing grid, level view, weather, lens, trails, cinematic, debug view) | 2,097,152 | 24,576 |
| Object Picker page (`DLYOBJ01` + status + prop probe) | 2,121,728 | 4,096 |
| replay event sideband | 2,125,824 | 32,768 |
| **Scene sandbox v2** (`DLYSCN01`) | **2,158,592** | **32,768** |
| **Character poses** (`DLYRIG01` ABI 2) | **2,191,360** | **12,288** |
| **Anim timeline** (`DLYANM01` ABI 4, `DLYCUT01` at +56,640, then `DLYFX001` at +57,344) | **2,203,648** | **65,536** |
| **Anim waveform** (`DLYWAV01` ABI 1) | **2,269,184** | **8,192** |
| **Stage Collab presence** (`DLYPER01` ABI 2) | **2,277,376** | **4,096** |
| **Live FX filter** (`DLYFXF01` ABI 1; `DLYDWS01` ABI 1 at +13,312) | **2,281,472** | **16,384** |
| total | | **2,297,856** |

`native_bridge.MAPPING_BYTES` and `object_wire.SCENE_FX_FILTER_MAPPING_BYTES`
are both 2,297,856 (`kMappingBytes = kEditorFxFilterOffset +
kEditorFxFilterPageBytes`, `kEditorFxFilterOffset = 2,281,472`,
`kEditorFxFilterPageBytes = 16384`). The replay loop block (`DLYDWS01`,
1,360 bytes) sits in the unused tail of the FX filter page at
`kEditorDemoWorkspaceOffset = kEditorFxFilterOffset + 13,312 = 2,294,784`
(`DLYFXF01` uses 13,104 bytes), so the mapping did not grow for it. The Collab page still ends at 2,281,472
(`object_wire.SCENE_COLLAB_MAPPING_BYTES`, `kEditorCollabOffset = 2,277,376`,
`kEditorCollabPageBytes = 4096`) where the FX filter page starts; the waveform page still ends at 2,277,376 (`object_wire.SCENE_ANIM_MAPPING_BYTES`),
and the Anim page still ends at 2,269,184
(`object_wire.SCENE_ANIM_WAVE_OFFSET`) where the waveform page starts (`kEditorAnimWaveOffset = kEditorSceneAnimOffset +
kEditorSceneAnimPageBytes`, `kEditorAnimWavePageBytes = 8192`). The rig page still ends at 2,203,648
(`object_wire.SCENE_RIG_MAPPING_BYTES`) where the Anim page starts
(`kEditorSceneAnimOffset = kEditorSceneRigOffset + kEditorSceneRigPageBytes`,
`kEditorSceneAnimPageBytes = 65536`). The sandbox page ends at 2,191,360
(`object_wire.SCENE_SANDBOX_MAPPING_BYTES`, `kEditorSceneSandboxOffset =
2 * 1024 * 1024 + 61440`) and the rig page starts right there
(`kEditorSceneRigOffset = kEditorSceneSandboxOffset +
kEditorSceneSandboxPageBytes`, `kEditorSceneRigPageBytes = 12288`).

An older native helper that still maps 2,158,592 bytes keeps working: the new
pages simply lie outside its view and it ignores the blocks.

## Sandbox config block (editor -> native)

Seqlocked like every other block: `sequence` is published odd while the block is
being written and even when complete. Read the header, check magic/ABI/parity,
then copy rows.

### Header: `<8s7I260s>` — 296 bytes

| byte | field | type | meaning |
| --- | --- | --- | --- |
| 0 | `magic` | `char[8]` | `"DLYSCN01"` |
| 8 | `sequence` | `uint32` | seqlock sequence |
| 12 | `abi` | `uint32` | `2` (ABI 2 appends `softness` to each row) |
| 16 | `flags` | `uint32` | bit0 sandbox open/active, bit1 favorite thumbnails pre-warmed |
| 20 | `count` | `uint32` | rows in use, `0..64` |
| 24 | `selected` | `uint32` | selected placed index, `0xFFFFFFFF` = none |
| 28 | `capacity` | `uint32` | `64` (forward-compat check) |
| 32 | `reserved` | `uint32` | `0` |
| 36 | `cache_dir` | `char[260]` | UTF-8 NUL-terminated `%LOCALAPPDATA%\DeadlockDolly\cache\scene_sandbox` |

### Row: `<4I14f256s64sf>` — 396 bytes

| byte | field | type | meaning |
| --- | --- | --- | --- |
| 0 | `uid` | `uint32` | stable non-zero identity; reconcile transforms/params by uid |
| 4 | `flags` | `uint32` | bit0 visible, bit1 cast_shadows, bit2 include_in_players, bit3 is_light, bit4 rig (character model; never with bit3); bits 5..6 are retired (a former directional / ortho light mode): never written, accepted and dropped when read; bit7 plume (`kRowPlume`, a volumetric plume; never with bits 3 / 4); bit8 volumetric fog (`kRowVolumetricFog`, lights only: the light also shines into the weather pass's fog) |
| 8 | `library_index` | `uint32` | index in `object_library.OBJECT_IDS` |
| 12 | `light_type` | `uint32` | 0 omni, 1 spot, 2 directional, 3 ortho, 4 barn |
| 16 | `position[0]` | `float` | world X |
| 20 | `position[1]` | `float` | world Y |
| 24 | `position[2]` | `float` | world Z |
| 28 | `angles[0]` | `float` | pitch |
| 32 | `angles[1]` | `float` | yaw |
| 36 | `angles[2]` | `float` | roll |
| 40 | `scale` | `float` | 0.05 .. 20 |
| 44 | `color[0]` | `float` | red, 0 .. 1 |
| 48 | `color[1]` | `float` | green, 0 .. 1 |
| 52 | `color[2]` | `float` | blue, 0 .. 1 |
| 56 | `intensity` | `float` | 0 .. 100 |
| 60 | `radius` | `float` | 16 .. 16384 world units |
| 64 | `inner_cone` | `float` | 0 .. 89 degrees |
| 68 | `outer_cone` | `float` | 1 .. 89.5 degrees, >= inner_cone |
| 72 | `model` | `char[256]` | UTF-8 NUL-terminated stock `models/.../*.vmdl_c`; empty for lights |
| 328 | `name` | `char[64]` | UTF-8 NUL-terminated display label |
| 392 | `softness` | `float` | light softness 0 .. 1 (0 on props; ABI 2) |

Row block: `296 + 64 * 396 = 25,640` bytes, inside the 32,768-byte page and
before the status tail at page + 28,672. ABI 1 (392-byte rows, 25,384 bytes)
is rejected whole by an ABI 2 reader.

Spot, omni and barn lights offer a one-click Soft reflection look in the
inspector (softness 0.85, intensity capped at 1.5), committed in one Undo
step.

`softness` works like Blender's light radius and spot blend
(`dolly_scene_sandbox.cpp`): a barn light's range fade skirt grows from 10 %
to 90 %, a spot or omni light gets a luminaire radius of
`softness * min(range * 0.12, 32)` units, barn doors feather (`+0xA0`/`+0xA4`
become `clamp(1 - softness, 0.02, 0.9999999)`), a spot's inner cone narrows to
`inner * (1 - 0.85 * softness)`, and a directional / ortho light's falloff
becomes `1 + 2 * softness`. `0` reproduces every earlier descriptor bit for bit.

#### Volumetric plumes (`kRowPlume`, bit 7)

A plume is a scene object, not a light: catalog id `plume` (category
Atmosphere, the last `OBJECT_IDS` entry), at most 16 per scene
(`MAX_PLUMES`), placed by `scene_sandbox_place_light` with value `5`
(`kPlacePlume`). Its row reuses the light fields with plume meanings and
ranges: `color` the tint, `intensity` the density (0 .. 4), `radius` the reach
(32 .. 2048 units), `outer_cone` the spread (5 .. 89.5 degrees; 89.5 is Omni),
`softness` the jet speed / 2000 u/s, the angles the jet direction (default
pitch -90, straight up), `model` empty, `light_type` 0. Native never spawns an
engine light for it: the sandbox runtime publishes each visible plume as an
`env::DirectionalEmitter` through `weather_runtime::set_emitters`, and the
weather pass draws them analytically in its fog march, also with Weather Off
(the Effects plates skip them). Each emitter's height band is rebased on the
ground under it. The existing Set color / intensity / radius / cone /
softness / flags actions edit it; Set model rejects it, and bit 7 is derived
like bit 3 (a flags word that sets it on a non-plume is refused). JSON keeps
`"kind": "plume"`; older readers never see one unless a plume is placed.

#### Light extension: `DLYLGT01` at sandbox page + 25,664 — 1,040 bytes

Barn lights' independent vertical softness and every light's luminaire scale
live in a separate seqlocked block in the sandbox page's free tail
(`SCENE_LIGHT_EXT_OFFSET`), so the `DLYSCN01` ABI 2 row stays 396 bytes:

```
char     magic[8]   "DLYLGT01"
uint32   sequence   seqlock, odd while writing
uint16   abi        1
uint16   count      0..64
struct { uint32 uid; float soft_y; float luminaire_scale; float reserved; } rows[64]
```

Only lights that differ from the default get a row. `soft_y` is `-1`
(linked: Softness drives both axes) or 0 .. 1; `luminaire_scale` is 0.1 .. 10
(1 default) and multiplies the luminaire radius. An all-zero block means no
rows; a torn or foreign block is ignored whole. JSON adds `soft_y` and
`luminaire_scale` only when set; a prop or plume carrying them is rejected.

### Character poses: `DLYRIG01` in the rig page — 10,264 bytes

Riggable characters (stage 3) publish one more seqlocked block. Since ABI 2
(limb IK) it lives at the start of its own 12 KiB rig page right after the
sandbox page (offset 2,191,360). The ABI 1 slot inside the sandbox page
(page + 25,600, between the rows and the status tail) is no longer written and
stays zero; the `SCENE_SANDBOX` and `SCENE_SANDBOX_STATUS` offsets did not
move. Python publishes the block with every sandbox publication; `pack_rig`
and `unpack_rig` in `object_wire.py`, `rig::decode` in `dolly_rig_pose.cpp`.
A block with another ABI (1 included) is ignored whole.

| part | format | meaning |
| --- | --- | --- |
| header | `<8s4I>` | magic `DLYRIG01`, sequence, abi `2`, row count, reserved `0` |
| row | `<2I3f>` | uid, key, value[3] |

`24 + 512 * 20 = 10,264` bytes; at most 512 rows across every placed
character (152 under ABI 1), so a crowd of fully posed, pinned characters
fits.
A key below 14 is a quick control (`rig_pose.CONTROL_IDS` order) with degrees
in value[0]. A key with bit 31 set is a bone override (pitch, yaw, roll in
degrees, within +/-180) keyed by FNV-1a 32 of the lowercased bone name OR
`0x80000000` (`"head"` is `0xb2694bc3`). Key `0x100` is the base preset with
the preset id in value[0] (`1` idle; the other values `0`); it is written only
when the base is not bind, so a whole idle pose costs one row per character.
The idle table itself is compiled in (`dolly_rig_presets_generated.hpp`,
generated from `assets/rig_presets/idle_poses.json`) and matched by model path
once at spawn; a model with no preset stays on bind. A row whose uid has no
rig-flagged object is ignored; a bad row is skipped and counted, never fatal.

Key `0x101` is the character's animation clip, at most one row per uid and
only while a clip is set (`rig_pose.CLIP_KEY`, `rig::kClipKey`). Every value
is an exact small integer or a bounded time, so no bit pattern of the 32-bit
clip id can become a NaN on the wire:

| value | contents |
| --- | --- |
| `value[0]` | `(id >> 16) \| flags << 16` (below 2^19) |
| `value[1]` | `(id & 0xFFFF) \| centi << 16`, `centi` = speed x 100 in 25..200 |
| `value[2]` | clip time in seconds, 0..3600 |

`id` is FNV-1a 32 of the lowercased stock `.vnmclip_c` path
(`vnmclip::clip_id`, `rig_pose.clip_id`); flags are `1` loop, `2` in place,
`4` paused. A duplicate clip row, an out-of-range field or a non-integer
rejects the row. The JSON `rig_pose["clip"]` record (`path` or `clip_id`,
`time`, `speed`, `loop`, `in_place`, `paused`) is omitted when no clip is set,
so older projects load unchanged. The clip row shares the 512-row budget.

Key `0x102` is the character's secondary-motion (cloth) settings, at most one
row per uid and only while they differ from the defaults (`rig_pose.CLOTH_KEY`,
`rig::kClothKey`). Every value is an exact integer below 2^16:

| value | contents |
| --- | --- |
| `value[0]` | flags: `1` simulate, `2` freeze drape (0..3) |
| `value[1]` | `stiffness_centi \| damping_centi << 8` (each 0..100) |
| `value[2]` | `gravity_centi \| wind_centi << 8` (each 0..200) |

Defaults: simulate on, freeze off, stiffness 0.45, damping 0.65, gravity 0.55,
wind 0.50. The JSON `rig_pose["cloth"]` record (`enabled`, `freeze`,
`stiffness`, `damping`, `gravity`, `wind`, rounded to hundredths) is omitted
when it equals the defaults, so older projects load unchanged and a default
character costs no row. A duplicate cloth row, a non-integer, an out-of-range
field or a row equal to the defaults rejects the row. Reset pose and Freeze to
pose keep the cloth settings.

Key `0x103` is one group of eight hands / face / extras / face expression controls, at most one
row per group per uid and only while some control in the group is non-zero
(`rig_pose.DETAIL_KEY`, `rig::kDetailKey`). Each control is a whole number
biased by 128 into a byte; every value is an exact integer below 2^24:

| value | contents |
| --- | --- |
| `value[0]` | `group \| (d0 + 128) << 8 \| (d1 + 128) << 16` |
| `value[1]` | `(d2 + 128) \| (d3 + 128) << 8 \| (d4 + 128) << 16` |
| `value[2]` | `(d5 + 128) \| (d6 + 128) << 8 \| (d7 + 128) << 16` |

| group | d0..d7 (range) |
| --- | --- |
| 0 hands | preset_l (0..5), curl_l (-30..100), spread_l (-30..100), thumb_l (-50..100), then the same four for the right hand |
| 1 face | look_at (0..1), head_follow (0..60), eye_yaw (+/-40 deg), eye_pitch (+/-30 deg), blink (0..100), smile (+/-100), brows (+/-100), jaw (0..100) |
| 2 extras | krill_yaw (+/-60 deg), krill_pitch (+/-45 deg), krill_arms, krill_bend, wing_flap (each +/-100), wing_fold (0..100), tail_curl, tail_sway (each +/-100) |
| 3 face_expr | preset (0..8), strength (0..100), squint (+/-100), sneer (0..100), pucker (+/-100), brow_tilt (+/-100), jaw_side (+/-100), tongue (0..100) |

Groups 0..2 keep their order, ranges and bytes; group 3 only adds. Face
presets are 0 none, 1 happy, 2 angry, 3 sad, 4 surprised, 5 smirk, 6 focused,
7 shout, 8 wink (`rig::FacePreset`, `rig_pose.FACE_PRESETS`): a recipe of
facial action channels scaled by strength, with the face and expression
sliders added on top (`rig::face_channels`). A preset pill writes strength
100; clicking the lit pill writes 0 / 0.

Hand presets are 0 none, 1 relax, 2 fist, 3 grip, 4 point, 5 open; a preset
sets the absolute finger shape and curl / spread / thumb fine-tune it (the
drawer writes the preset's own values, `rig::hand_preset_shape`). The JSON
`rig_pose["hands"]`, `["face"]`, `["extras"]` and `["face_expr"]` blocks hold only the non-zero
controls by name (a preset by name, `look_at` as a boolean) and are omitted at
rest, so older projects load unchanged. A bad group, an out-of-range control,
a non-integer, a group at rest or a second row for the same group rejects the
row. Reset pose clears them; Freeze to pose keeps them.

Key `0x105` is a character's bodygroups (`rig_pose.MESH_KEY`,
`rig::kMeshGroupKey`), one row per uid, written only while the user picked a
mask (the model default writes nothing). Bit `i` of the 64-bit mask shows the
model's mesh group `i` (`m_meshGroups` order in the `.vmdl_c` `DATA` block).
The mask travels as three exact integers below 2^24, so no mask is ever a NaN
pattern and `0` (everything hidden) is still a row:

| value | meaning |
| --- | --- |
| `value[0]` | mask bits 0..23 |
| `value[1]` | mask bits 24..47 |
| `value[2]` | mask bits 48..63, OR `0x10000` (`kMeshGroupValid`) |

A row without the valid flag, a bit above it, a non-integer or a second row
for the same uid rejects the row. The JSON `rig_pose["mesh_group_mask"]` is
the integer mask (0..2^64-1), omitted at the default, so older projects load
unchanged. Reset pose and Freeze to pose keep it (it is the character's look,
not its pose); a new model on the row clears it.

Key `0x106` puts a placed prop on a character's bone (`rig_pose.ATTACH_KEY`,
`rig::kAttachKey`). It sits on the **prop's own** uid, one row per prop:

| part | meaning |
| --- | --- |
| key bits `0..15` | `0x106` |
| key bits `16..23` | attach point: `0` hand_R, `1` hand_L, `2` head, `3` pelvis, `4` chest, `5` any bone |
| key bits `24..30` | any bone: bone key bits `24..30` (else `0`) |
| `value[0]` | parent character uid & 0xFFFF |
| `value[1]` | parent character uid >> 16 |
| `value[2]` | `0`; any bone: bone key & 0xFFFFFF (an exact integer) |

A zero or self parent, a point above 5, stray key bits above 23 on a socket
row, a non-integer half or bone word, the bare bone bit (`0x80000000`) or a
second row for the same prop rejects the row. Socket rows keep their exact
original bytes, so every saved shot decodes unchanged. The JSON object holds
`"attach_uid"` (the character's uid) and `"attach_bone"` (the point id, or the
8-digit key text of any bone such as `"9a3c12ef"`, like `bones`), both
omitted while the prop stands alone; the prop's `position`, `angles` and
`scale` are then its offset in the bone's frame. An attached row never carries
the rig flag (a hero prop lives in a hero model folder but never poses), and
its attach row counts against the 512-row budget. Deleting the character
deletes the props riding on it in the same Undo step; a character whose model
stops being a character drops them too.

The runtime resolves the attach points (and keeps every bone's world frame
for props on any bone, `rig::resolve_attach_frame`) once per solve, after FK, the pelvis
offset and limb IK, the bone constraints and cloth (`rig::attach_bone`: the
right / left hand, else the forearm; the head, else the top neck bone; the
pelvis; the top spine bone), and composes each attached prop's world matrix
as `bone frame * local` every tick (`rig::attached_world`). Only a changed
matrix is written (obj+0x30, then the bounds refresh and the drop shadow). A
parent that is still loading, spawned as a static prop or lacks the bone falls
back to its row's own root; a parent row that is gone leaves the offset as
world space (Python never publishes that). World teardown drops every handle
with the rest of the sandbox. `RigInfo::attach_frames` (bit per valid point in
`attach_valid`) carries the frames to the viewport gizmo, which edits an
attached prop in world space and sends its offset back in the bone's frame.

Bodygroups are applied natively on the character's scene object only when
the reviewed build-6891 layout matches: scene vtable slot 127
(GetOrCreateAttributes, `0xD6EB0`), the draw loop's mask getter at `0x4E6E0`
(39 bytes pinned) and the CMDL `SetMeshGroupMask` tail at `0x17FD32` (128
bytes pinned). The mask lives in the byte at obj+0xAF when it is 1..0xFF,
else in the uint64 at attrs+0x420 (attrs = obj+0xC0, created on demand) with
the byte 0; all groups is byte 0 plus `~0` in an existing block. Every access
is SEH-guarded. The model's mesh groups and default mask are read once per
model path on the clip worker (`clip_service::mesh_groups`); the mask the
engine gave the object at spawn is the default a Reset restores. On any other
build the toggles stay off (`SceneSandboxRuntimeStatus::mesh_masks` 0,
`RigInfo::mesh_supported` false) and nothing is written.

Key `0x107` is the Look at target (`rig_pose.LOOK_TARGET_KEY`,
`rig::kLookTargetKey`), at most one row per uid and only when the target is
not the viewport camera (the default, omitted from JSON and the wire):
`value[0]` mode (`1` object, `2` point); for an object `value[1]` the target
uid's low 16 bits and `value[2]` its high bits; for a point both `0`. Key
`0x108` (`LOOK_POINT_KEY`, `kLookPointKey`) follows a point row with the world
point in `value[0..2]` (each within 1,000,000 units). An object target aims
the eyes and head at the target's head socket (a character) or its origin
(66 units up for a rig without a head socket); a deleted target falls back to
the camera. JSON: `rig_pose["look_target"] = {"mode": "object", "uid": n}` or
`{"mode": "point", "pos": [x, y, z]}`. Action 176 group `4` sets it
(`rig::kDetailLookTarget`); point drags merge into one Undo step.

Key `0x104` is limb IK (`rig_pose.IK_KEY`, `rig::kIkKey`), at most one row per
part per uid:

| key bits | meaning |
| --- | --- |
| `0..15` | `0x104` |
| `16..18` | part: `0` L Arm, `1` R Arm, `2` L Leg, `3` R Leg, `4` pelvis |
| `19..30` | limb roll in tenths of a degree biased by 120: `round((roll + 120) x 10)`, 0..2400 (`0` for the pelvis) |

A limb row carries its target in the character's model space (+X forward, +Y
left, +Z up, units at scale 1) in `value[0..2]`, each within +/-4096; it is
written only while the limb is on. The pelvis (meta) row carries `pelvis_z` in
`value[0]` (0.1 steps, within +/-40 u), `0` in `value[1]` and its flags in
`value[2]` (`rig::kIkFlagStretch` = `1`: the legs may stretch); it is written
while the pelvis is offset or a flag is on, and older rows (a non-zero pelvis,
flags `0`) decode unchanged. A repeated part, a part above 4, a roll above
2400 tenths, an off-grid or oversized pelvis, a meta row with neither a pelvis
nor a flag, an unknown flag, a stray `value[1]` and a non-finite or
out-of-range target reject the row.
The JSON `rig_pose["ik"]` block holds only the enabled limbs
(`{"leg_l": {"target": [x, y, z], "roll": r}}`, targets rounded to 0.0001), a
non-zero `pelvis_z` and `"stretch": true` (omitted while false); it is omitted
at rest, so older projects load unchanged. Reset pose clears it; Freeze to pose keeps it (the frozen rows hold
the clip frame, the limbs stay pinned on top).

The runtime (`dolly_rig_ik.cpp`) maps the four chains once at spawn from the
rig map (upper arm, forearm, hand; thigh, calf, ankle; three bones in one
parent line), with each limb's natural bend side: knees forward, elbows back
and a little out and down, or the bind skeleton's own bend when it is visibly
bent the same way. Per solve the order is base, quick controls, hands, face
and extras, bone overrides, then the pelvis offset and limb IK, then the bone
constraints, cloth and the palette, so twist bones, held weapons and fingers
follow the solved limbs. The pelvis offset moves the pelvis and everything
under it along model Z before the limbs solve. Each limb is an analytic
two-bone solve (law of cosines on the posed lengths, two passes): the target
is pulled into a soft reach band (exact below 99% of full reach, easing
smoothly to a 99.6% ceiling, never folding tighter than the bone lengths
allow; a limb the FK pose already holds straighter keeps that reach). With
Allow stretch (the Limb IK section's `Limit | Stretch`, action 177 op 7) a
leg whose target lies past the band lengthens its thigh and shin together,
up to 1.35x, so the ankle stays on the target; arms never stretch. the elbow or knee bends toward its natural side turned with the posed
torso or pelvis and then by the roll about the shoulder / hip -> target axis,
and the hand or ankle keeps its model-space orientation (pinned feet stay
flat, a held weapon keeps its aim). The runtime publishes each limb's FK end
effector and natural roll (`RigInfo::ik_fk_end`, `ik_natural_roll`), so the
drawer turns a limb on with its target exactly where the limb already is (zero
pop), and the bone overrides that reproduce each solved limb in plain FK
(`RigInfo::ik_bake`), so Off keeps the pose. Characters with fewer chains
(Midboss: arms only) offer only those limbs; one with none hides the section.

The runtime (`dolly_rig_expressions.cpp`) maps each character once at load:
finger chains per hand with a palm normal (index x outer finger, mirrored for
the left hand and voted against the bind curvature), eyes, lids, jaw, brows,
lip corners, Krill (`rider_` bones), wings and tails. Per solve it composes
base, quick controls, hands, face and extras, then bone overrides, the bone
constraints, cloth and the palette. Look at camera reads the main view's
camera (published by the view hook, `set_view_camera`, fresh for 30 ticks),
re-solves when it moves more than 0.05 u, clamps the eyes to 35 / 25 degrees
and fades to rest between 90 and 135 degrees behind the head; Head follow puts
70% of its share on the head and 30% on the neck.

The runtime (`dolly_rig_cloth.cpp`) runs after FK and the bone constraints and
before the skinning palette. At spawn it detects the chains from bone names
(hair, coat, cape, skirt, scarf, ribbon, strap, chain, tie, tail and similar;
fingers, twist / helper / IK bones, the face, role bones and constraint slaves
are excluded) and the parentless `$cloth_*` sheet (nodes near a body bone,
linked to the nearest node above). It is bounded to 256 chains and 768 nodes.
Every node rests on its FK result (a clip animates the sheet itself); sheet
nodes only move, never turn, so the shared coat triangles cannot fold. Each
tick an angular damped spring (short segments stiffen in proportion, so a sag
never compounds down a long chain) moves the free nodes with gravity, inertia
and the shot
weather's wind (a light breeze when weather is off), clamps every swing to 65
degrees, projects the bone lengths, keeps the nodes out of the torso and leg
capsules and holds dt to 1/30 s in 1/60 s steps. A cut (clip change, time jump,
base change), a root move over 64 u or the drawer's Reset snaps the drape to
rest and settles it. A bone the user posed by hand keeps its pose. Freeze
drape holds the last drape.

The runtime samples the clip at `time + (stage - anchor) x speed`
(just `time` when paused). Its stage clock follows the replay clock while the
replay plays (`set_session_clock`, published from `publish_weather_clock`)
and wall time otherwise. One clip worker thread (`dolly_clip_service.cpp`)
owns the VPK clip directory, a 32-clip decode LRU and the per-character
catalogs; the game thread only samples a ready bound clip into a preallocated
pose, so no decode or disk read ever runs in a frame. The evaluation order per
character is: hover / scrub preview, else the committed clip, else the Idle /
Bind base; quick controls, bone overrides and a live ring drag apply on top.
A character's own clip drives its weapon bones (the idle attachment of a bone
it animates is dropped); another skeleton's clip keeps every attachment in the
hand. Posed bounds and the drop shadow refresh on every new frame.

After each pose solve the runtime unions the posed bone box (padded 16 units,
scaled, finite-checked, capped at 8,192) with the mesh bounds and pushes it
through scene vtable slot 28 (`SetSceneObjectBounds`) only when the mesh box
does not already contain it, so posed limbs are never culled and the box never
shrinks below the mesh.

A row with bit4 set asks the runtime to spawn the model through
`AnimatableSceneObjectDesc` (a `CSceneAnimatableObject` with a bone palette).
When the skeleton is not a character, or the animatable path fails, the row
falls back to the static prop path. The status tail's former reserved field
(`fields[16]` in `unpack_sandbox_status`) is now `rigged_characters`, the count
of live posable characters.

#### Ring drag preview (native only, no wire)

A viewport rotate-ring drag in the left Rig drawer never writes DLYRIG01 or
the action queue while it moves. The overlay hands the live angles of one bone
to `scene_sandbox_runtime::set_bone_drag_override(uid, key, angles)`. The
override sits under the runtime's drag mutex with a revision counter. On the
next game tick the runtime re-solves that character alone with the bone's
published angles replaced by the live ones. That re-solve pushes the bone
palette, the attached weapons and the drop shadow (`sync_drop_shadow`), and
publishes the solved override frames (`RigInfo::frames`, world x, y, z, w per
bone; `rig::bone_frames`) so the rings turn with the bone. Releasing the drag
enqueues exactly one action 170 (`scene_sandbox_rig_bone`). The override is held
until the DLYRIG01 publication reflects the commit (all three angles within
0.05 degrees), a newer publication sequence supersedes it, or 0.35 s passes, so
the release never snaps back. Esc, a cancel, the world stopping or a dead world
clears it with no action. Ring geometry and drag math (`build_rings`,
`pick_ring`, `ring_drag_begin` / `update`, `ring_value`) are pure functions in
`dolly_rig_pose.cpp`.

#### Limb IK drag (native only, no wire)

A viewport diamond drag never writes DLYRIG01 or the action queue while it
moves either. Clicking an enabled limb's diamond (or one of its model X / Y / Z
arms on the selected limb) hands the live model-space target to
`scene_sandbox_runtime::set_ik_drag_override(uid, limb, target, roll)`; the
next game tick re-solves that character alone with the limb on at that target
(palette, weapons and drop shadow follow). The free handle moves in the view
plane, an arm along its model axis only; Ctrl is fine, Shift fast and Alt
snaps to 1 u, and a modifier change re-anchors without a jump. The release
enqueues exactly one action 177 (one Undo step) and holds the override until
the publication reflects the target (within 0.01 u), a newer sequence
supersedes it, or 0.35 s passes. Esc, a cancel, the world stopping, a dead
world or a runtime teardown clears it with no action. A diamond under the
pointer beats the rotate rings and bone dots.

#### Clip preview and freeze (native only, no wire)

Hovering a row of the Clips page for 80 ms, or walking it with Up / Down,
calls `scene_sandbox_runtime::set_clip_preview(uid, id)` under the same drag
mutex; a scrub drag passes the held time. The game tick plays it in place of
the committed clip and `clear_clip_preview()` (pointer leaves the list, page or
drawer closed, Esc) returns to the published pose. No editor action and no
DLYRIG01 write happens until a click (action 173). `clip_status(uid)` reports
what each character showed on the last tick (clip, preview, loading, failed,
retargeted, time, duration).

Freeze to pose asks the runtime with `request_clip_freeze(uid)`. On the next
tick it solves the frame on screen (clip plus controls and overrides) against
the base preset into at most 64 bone overrides (`rig::freeze_overrides`:
role bones first, then other non-helper bones, then helpers, each by angular
delta above 0.5 degrees; attached accessories skipped). The overlay takes the
result with `take_clip_freeze` and streams it as action 174 events.

#### F8 orbit (native only, no wire)

Middle-mouse orbit, Shift pan and the wheel dolly in the paused F8 panel camera
never touch the shared mapping either. The overlay queues an `OrbitStep`
(`dolly_flight.hpp`: pivot, yaw, pitch, pan, zoom, aim) through
`editor_request_orbit`. Requests are refused unless the editor is enabled,
ready, paused and in manual panel ownership, with no playback, busy state,
attach preview, picker or recording lock. Steps merge under a mutex. The bridge's
manual branch consumes them with `editor_apply_orbit_view(manual_pose)` right
after the level-view request, so the orbit edits the live manual pose like WASD
does and nothing snaps it back. Pitch stays inside +/-82 degrees and the
pivot distance inside 24-2048 u.

### Library indices

`0 marker, 1 arrow, 2 sphere, 3 crate, 4 barrel, 5 pillar, 6 poster,
7 flat_light, 8 point_light, 9 omni_light, 10 spot_light, 11 directional_light,
12 ortho_light, 13 barn_light, 14 stock_prop`.

A `stock_prop` row carries the real model path; the library index is only the
editor's fallback proxy shape. Legacy ids never move.

### Anim timeline: `DLYANM01` in the Anim page — 56,624 bytes

The bottom dock's Anim mode (`dolly/anim_timeline.py`,
`native/include/dolly_anim_timeline.hpp`). One seqlocked block at the start of
its own 64 KiB page, published with the scene (odd sequence while writing,
even when complete). Little-endian, packed. Time is shot seconds.

| part | struct | bytes | count | fields |
| --- | --- | --- | --- | --- |
| header | `<8s8I2f>` | 48 | 1 | magic `DLYANM01`, sequence, abi `4` (`3` still read), flags (bit 0 loop), strip count, pose key count, move key count, pose row count, reserved `0`, duration (1..300 s), playhead (0..duration) |
| strip | `<3I4f>` | 28 | 64 | uid, clip id, flags (1 loop, 2 in place), start, length (>= 0.05 s), trim in (clip seconds), speed |
| pose key | `<4If>` | 20 | 128 | uid, easing word (0 Linear, 1 Smooth, 2 Step, or Bezier handles, below), first payload row, row count, time |
| move key | `<3I16f>` | 76 | 256 | uid, easing word (as a pose key's), flags (1 light, 2 hidden), time, position xyz, angles pitch / yaw / roll, scale, intensity, color rgb, radius, inner cone, outer cone, softness (0..1, ABI 3) |
| pose row | `<I3f>` | 16 | 2,048 | a `DLYRIG01` row without its uid: key, value[3] |

A pose key's payload holds only the pose layers (quick controls, bone
overrides, hands / face / extras, limb IK and the pelvis); a preset, clip,
cloth, bodygroups or attachment row rejects the key. Native decodes the
payload through `rig::decode` on a scratch block. A bad header (magic, ABI,
odd sequence, counts past the arrays, duration out of range, a non-finite
playhead or one past the duration, stray flags, reserved non-zero) rejects
the block; a bad row (zero uid or clip id, a non-finite or out-of-range time,
length, trim, speed, position, angle, scale, intensity or color, an unknown
easing, stray flags, a payload out of range) is skipped and counted.

**Easing words (ABI 4).** A key's `u32` easing is a preset (`0..2`) or, with
bit 31 set and bit 30 clear, custom cubic Bezier handles for its segment to
the next key (the Curves dock's handles; `anim::pack_bezier` /
`anim_timeline.pack_bezier`):

| bits | field | grid |
| --- | --- | --- |
| 0..6 | x1 | `k / 127` (0..1) |
| 7..14 | y1 | `(k - 64) / 127`, `k` 1..254 (-0.496..1.496) |
| 15..21 | x2 | as x1 |
| 22..29 | y2 | as y1 |
| 30 | reserved `0` | |
| 31 | `1`: Bezier | |

Both sides round half up onto the grid, so a handle re-quantizes to itself;
JSON keeps the grid value to 4 decimals in an optional `"bezier": [x1, y1,
x2, y2]` (x 0..1, y -0.5..1.5) and the key's `"easing"` reads `"smooth"`.
Progress at segment time `u` solves `x(t) = u` (8 Newton steps, then
bisection) and returns `y(t)`, in doubles on both sides. Easy Ease's handles
`(1/3, 0, 2/3, 1)` are exactly the smoothstep; Linear's draw as `(1/3, 1/3,
2/3, 2/3)`. An ABI 3 block decodes unchanged (presets only); a Bezier word in
one, a word with bit 30 set or a preset past `2` is an unknown easing.

Evaluation (every game tick, `anim::` mirrored by `anim_timeline.py`):

- **Clock.** While a campath plays or a capture runs, the shot clock drives
  the timeline; else the dock's scrub override, then a moving replay, then the
  dock's own Play (wall clock); a new publication adopts its playhead. Play
  and a moving replay run to the playback end: the latest strip end, pose
  key or move key (`anim::playback_end`, the whole duration while that is
  0 s). Loop wraps into [0, playback end), otherwise the clock stops there
  and Play at (or past) it starts again from 0 s. A shot and a scrub keep the
  whole duration, so the playhead still scrubs past the playback end; the
  dock marks the playback end on its ruler, and Shift + drag playhead snaps
  to strip edges, pose / move / camera keys, 0 s, the playback end and the
  duration within 10 px.
- **Clips.** Per character, the covering strips with the two latest starts:
  the later one fades in across the overlap (smoothstep of the overlap
  fraction), rotations slerp and positions lerp bone by bone. Clip time is
  `trim_in + (t - start) * speed`, then the clip's own loop or clamp. Where
  no strip covers `t`, the strip that ended last holds its final frame
  (hold forward: after the last strip and in a gap; clip time
  `end - 0.1 ms`, so a loop does not wrap to frame 0). Before a
  character's first strip nothing plays from the timeline.
- **Continuous root motion.** Strips of one character play in start order
  (ties: index). At each hand-off where either strip is not In place, the
  later strip's roots go under a ground offset (X, Y and the turn about +Z,
  `anim::chain_offset`) so it starts where the earlier strip is when it comes
  in: `offset(k) = offset(j) * motion(j, its clip time at k.start, or its
  held end after a gap) * inverse(motion(k, k's start))`. `motion` is the
  root motion the sampler shows (`vnmclip::root_motion`: carried over whole
  loops, the first frame's X / Y when In place). Two In place strips carry
  nothing, so an all In place chain plays exactly as before. A clip still
  decoding leaves the offset at identity and the frame resamples once it
  lands. A model root no clip track drives (Abrams' `$cloth` coat sheet
  roots) follows the first driven root rigidly in `vnmclip::sample_clip`, so
  a travelling clip carries the coat instead of leaving it at the origin.
- **Poses.** Between the keys around `t`, eased by the earlier key: quick
  controls, limb targets and the pelvis lerp, hands / face / extras / face
  expression amounts lerp and round (hand presets, the face preset and Look
  at camera step at the middle), bones slerp
  (a bone only one key moves turns from rest), a limb enabled in one key only
  steps at the middle. Before the first key and after the last, the nearest
  key holds.
- **Moves.** Position and scale lerp, angles take the short way round, a
  light's intensity and color lerp. A live gizmo drag of the same row wins.
- Then pelvis + two-bone IK, constraints, cloth, the palette, hero props and
  drop shadows run as before.

## Editor actions

Appended after `set_weather_quality` (148). C++ appends the same names to
`EditorAction` and sets `kEditorActionLast) == 276` (275 before `set_camera_interpolation`, 274 before `replace_time`, 273 before Drop 5 `film_strip_action`, 271 before Drop 6 Track A `scene_sandbox_place_mesh` and `scene_sandbox_set_mesh_look`, 269 before Drop 4 `scene_sandbox_rig_face_pins` and `scene_sandbox_rig_ik_space`, 263 before Drop 3 `render_queue_add_current`, `render_queue_pause_resume`, `render_queue_skip_job`, `render_queue_retry_job`, `render_queue_cancel_all`, and `set_optical_still_config`, 261 before Drop 2 `scene_sandbox_light_mount` and `set_kill_feed_config`, 257 before `set_post_fx_optics`, `set_hud_preset`, `set_attach_dead_eyes`, and `viewport_pick_commit`, 256 before `set_video_aov` for Cinema HDR EXR & AOVs, 246 before the camera rig, stage constraint, hero take, and ragdoll actions, 244 before the camera-preview PiP edit action, 242 before the motion blur actions, 241 before the speed curve action, 232 before the replay loop actions, 228 before the live FX filter actions, 222 before the Post-FX actions, 218 before exposure pin and clean plate / sky layer actions, 217 before Stage Collab, 214 before the no-pop-in and atmosphere extra actions, 212 before the Anim audio and Face Capture actions, 211 before the placed object rename action, 210 before the Browse FX favorite action, 208 before the weather surface extras actions, 206 before the camera ease and Anim clipboard actions, 198 before the sky and fog actions, 197 before the reference SFX export action, 196 before the Stage settings action, 194 before the camera cut actions, 193 before the prop attachment action, 191 before the Stage FX actions, 187 before the cinematography pack actions, 184 before the filmmaker pack actions, 183 before the light softness action, 179 before the Anim timeline actions, 177 before the appearance actions, 176 before the limb IK action, 175 before the hands / face / extras action, 174 before the cloth action, 172 before the clip actions, 171 before the idle
`EditorAction` and sets `kEditorActionLast) == 276` (274 before Drop 7A `scene_anim_layer` and `scene_curve_sculpt`, 273 before Drop 5 `film_strip_action`, 271 before Drop 6 Track A `scene_sandbox_place_mesh` and `scene_sandbox_set_mesh_look`, 269 before Drop 4 `scene_sandbox_rig_face_pins` and `scene_sandbox_rig_ik_space`, 263 before Drop 3 `render_queue_add_current`, `render_queue_pause_resume`, `render_queue_skip_job`, `render_queue_retry_job`, `render_queue_cancel_all`, and `set_optical_still_config`, 261 before Drop 2 `scene_sandbox_light_mount` and `set_kill_feed_config`, 257 before `set_post_fx_optics`, `set_hud_preset`, `set_attach_dead_eyes`, and `viewport_pick_commit`, 256 before `set_video_aov` for Cinema HDR EXR & AOVs, 246 before the camera rig, stage constraint, hero take, and ragdoll actions, 244 before the camera-preview PiP edit action, 242 before the motion blur actions, 241 before the speed curve action, 232 before the replay loop actions, 228 before the live FX filter actions, 222 before the Post-FX actions, 218 before exposure pin and clean plate / sky layer actions, 217 before Stage Collab, 214 before the no-pop-in and atmosphere extra actions, 212 before the Anim audio and Face Capture actions, 211 before the placed object rename action, 210 before the Browse FX favorite action, 208 before the weather surface extras actions, 206 before the camera ease and Anim clipboard actions, 198 before the sky and fog actions, 197 before the reference SFX export action, 196 before the Stage settings action, 194 before the camera cut actions, 193 before the prop attachment action, 191 before the Stage FX actions, 187 before the cinematography pack actions, 184 before the filmmaker pack actions, 183 before the light softness action, 179 before the Anim timeline actions, 177 before the appearance actions, 176 before the limb IK action, 175 before the hands / face / extras action, 174 before the cloth action, 172 before the clip actions, 171 before the idle
preset action, 168 before the stage 3 rig actions).

| id | action | value | pose |
| --- | --- | --- | --- |
| 149 | `scene_sandbox_active` | 0 or 1 | - |
| 150 | `scene_sandbox_place_prop` | catalog id | position x, y, z |
| 151 | `scene_sandbox_place_light` | light type index (`5` places a volumetric plume) | position x, y, z |
| 152 | `scene_sandbox_select` | placed index | - |
| 153 | `scene_sandbox_delete` | placed index | - |
| 154 | `scene_sandbox_transform` | placed index | position x, y, z, pitch, yaw, roll, scale |
| 155 | `scene_sandbox_set_light_type` | placed index | light type index in `pose[0]` |
| 156 | `scene_sandbox_set_color` | placed index | r, g, b in `pose[0..2]` |
| 157 | `scene_sandbox_set_intensity` | placed index | intensity in `pose[0]` |
| 158 | `scene_sandbox_set_radius` | placed index | radius in `pose[0]` |
| 159 | `scene_sandbox_set_cone` | placed index | inner in `pose[0]`, outer in `pose[1]` |
| 160 | `scene_sandbox_set_flags` | placed index | row flags in `pose[0]` (bits 0/1/2, bit 8 volumetric fog on a light; bits 3, 4 and 7 are derived; the retired light-mode bits 5/6 are tolerated and ignored, never sent) |
| 161 | `scene_sandbox_set_model` | placed index | catalog id in `pose[0]` (the inspector's Swap… button; never a character, a held prop or a plume) |
| 162 | `scene_sandbox_request_thumbnail` | catalog id | - |
| 163 | `scene_sandbox_prewarm` | 0 | - |
| 164 | `scene_sandbox_duplicate` | placed index | - |
| 165 | `scene_sandbox_clear_all` | 0 | - |
| 166 | `scene_sandbox_toggle_favorite` | catalog id | - |
| 167 | `scene_sandbox_focus_camera` | placed index | - |
| 168 | `scene_sandbox_aim_from_camera` | placed index | x, y, z, pitch, yaw, roll |
| 169 | `scene_sandbox_rig_control` | placed index | control id in `pose[0]`, degrees in `pose[1]` |
| 170 | `scene_sandbox_rig_bone` | placed index | bone key in `pose[0]`, pitch, yaw, roll in `pose[1..3]` |
| 171 | `scene_sandbox_rig_reset` | placed index | `0` (whole pose) or a bone key in `pose[0]` |
| 172 | `scene_sandbox_rig_preset` | placed index | preset id in `pose[0]` (`0` bind, `1` idle) |
| 173 | `scene_sandbox_rig_clip` | placed index | clip id (`0` clears), time, speed, flags, merge in `pose[0..4]` |
| 174 | `scene_sandbox_rig_freeze` | placed index | token, slot, total (0..64), bone key, pitch, yaw, roll |
| 175 | `scene_sandbox_rig_cloth` | placed index | flags (0..3), stiffness, damping (0..1), gravity, wind (0..2), merge in `pose[0..5]` |
| 176 | `scene_sandbox_rig_detail` | placed index | group (0..3), controls 0..3 and 4..7 as biased bytes (low byte first), merge, then zeros in `pose[0..6]`; group `4` is the Look at target: mode (`0` camera, `1` object, `2` point), target uid or point x, y, z, merge (below) |
| 177 | `scene_sandbox_rig_ik` | placed index | op (0..7), five values, merge in `pose[0..6]` (below; op 7 legs Limit `0` / Stretch `1` in `pose[1]`) |
| 178 | `scene_sandbox_rig_mesh_groups` | placed index | op (`0` set, `1` model default), mask bits 0..31, bits 32..63, then zeros |
| 179 | `scene_sandbox_rig_prop` | placed character index | hero prop id in `pose[0]`, then zeros |
| 180 | `scene_anim_timeline` | `0` | op (`0` duration 1..300 s, `1` playhead, `2` loop 0 / 1), the value, then zeros |
| 181 | `scene_anim_clip` | placed index (add, chain) or strip index | op `0` add: clip id, start, length, speed, flags; op `1` edit: start, length, trim, speed, flags, merge; op `2` delete: zeros; op `3` chain: clip id, length, blend (0..1 s), speed, flags, promote length (0 or >= 0.05 s); op `4` duplicate after: blend, zeros |
| 182 | `scene_anim_pose_key` | placed index (capture) or key index | op `0` capture at time; `1` retime (time, zeros, merge); `2` easing (0..2); `3` delete; `4` the Curves dock: face detail index in `pose[1]`, value in `pose[2]`, `pose[3]` `1` also retimes to `pose[4]`, `pose[6]` merge; `5` the Curves dock's Bezier handles on release: x1, y1, x2, y2 in `pose[1..4]` (x 0..1, y -0.5..1.5), zeros, one Undo step (`2` easing clears them) |
| 183 | `scene_anim_move_key` | placed index (capture) or key index | as 182, for a placed object's transform (and a light's intensity and color); op `4` channel `0..8` (`anim_timeline.MOVE_CHANNELS`: X, Y, Z, Pitch, Yaw, Roll, Scale, Intensity, Softness) |
| 184 | `scene_sandbox_set_softness` | placed index | light softness 0 .. 1 in `pose[0]` (auto-keys like radius); `pose[1]` `0` keeps the intensity, else the Soft reflection preset's intensity (0 .. 100) lands in the same Undo step; `pose[2]` barn Soft Y (`0` keeps it, `-1` links it, else 0 .. 1) and `pose[3]` luminaire scale (`0` keeps it, else 0.1 .. 10), both in `DLYLGT01`; `pose[4]` `1..4` applies a plume preset (Smoke, Steam, Mist, Ember: colour, density, jet and cone in one Undo step; plumes only); `pose[5..6]` zero |
| 185 | `scene_sandbox_add_three_point_rig` | placed character index | mood in `pose[0]` (`0` studio neutral, `1` warm noir, `2` cool rim), then zeros |
| 186 | `scene_sandbox_rig_mirror` | placed character index | zeros |
| 187 | `scene_sandbox_rig_pose_lib` | placed character index | op in `pose[0]` (`0` apply, `1` save current, `2` delete saved), pose id 0..65535 in `pose[1]` (`0` for a save), then zeros |
| 188 | `set_framing_guide` | 0 | aspect matte `0..5` in `pose[0]`, opacity `0..100` in `pose[1]`, guide bits `0..7` in `pose[2]`, social safe-zone preset `0..3` (`0` Off, `1` TikTok, `2` Reels, `3` Shorts) in `pose[3]`, then zeros |
| 189 | `set_camera_look_at` | `PlacedObject.uid` (`0` off) | anchor `0..3` in `pose[0]`, blend `0..1` in `pose[1]`, world offset in `pose[2..4]` (each within 1,000 units; the camera drawer's Offset X / Y / Z fields), then zeros |
| 190 | `set_camera_focus_target` | `PlacedObject.uid` (`0` manual) | anchor `0..3` in `pose[0]`, offset `-500..500` in in `pose[1]`, pull smoothing `0..2` s in `pose[2]`, then zeros |
| 191 | `set_camera_shake` | preset `0..4` | intensity `0..3` in `pose[0]`, speed `0.25..4` in `pose[1]`, seed `1..9999` in `pose[2]`, then zeros |
| 192 | `scene_anim_fx_add` | `vpk_particles.idx` row id | attach uid in `pose[0]` (`0` world), anchor `0..8` in `pose[1]`, start in `pose[2]`, length in `pose[3]`, world point or offset in `pose[4..6]` |
| 193 | `scene_anim_fx_edit` | cue index `0..31` (`0` for ops 4, 5) | op in `pose[0]` (`0` move / trim: start, length in `pose[1..2]`; `1` delete; `2` retarget: uid, anchor, scale, CP1 radius in `pose[1..4]`; `3` place: values in `pose[1..3]`, `pose[4]` `0` offset / `1` angles / `2` reset, `pose[6]` `1` merges a drag; `4` Add clip FX: strip index `0..63` in `pose[1]`; `5` + Muzzle flash: uid, start, muzzle anchor `6..8`, length in `pose[1..4]`), then zeros |
| 194 | `scene_sandbox_attach` | `index + 64 * op + 4096 * parent + 262144 * target` (`rig_pose.encode_attach_request`): prop index, op `0` detach / `1` attach, character index, socket `0..4` or bone key | position, angles, scale in `pose[0..6]`: bone-local on attach (Snap to bone zeroes the offset, Keep world pose keeps the prop in place), world on detach (baked so it never jumps) |
| 195 | `scene_anim_camera` | camera id `0..7` (Cam A..H) | op in `pose[0]` (`0` edit this camera, `1` + New Cam, `2` delete it; Cam A cannot be deleted; `3` rename: the UTF-8 name, 1..23 bytes with no control characters, as six little-endian 32-bit words in `pose[1..6]`, `camera_cuts::encode_name`), then zeros |
| 196 | `scene_anim_cut` | camera id `0..7` (add) or cut index `0..31` | op in `pose[0]` (`0` add: start, length in `pose[1..2]`; `1` move / trim: start, length in `pose[1..2]`, `pose[6]` `1` merges a drag into one Undo step; `2` switch camera in `pose[1]`; `3` split at the time in `pose[1]`, `pose[2]` the second half's camera + 1 (`0` keeps it); `4` delete; `5` blend: the incoming blend's seconds `0..5` in `pose[1]` (`0` is a hard cut), its ease `0..3` (linear, smooth, ease in, ease out) in `pose[2]`, `pose[6]` `1` merges a drag), then zeros |
| 197 | `set_stage_map_events` | `1` pause (the default) / `0` resume the live map's events | no pose; Stage sessions only (never sent or applied in Replay); published back as bit 3 of `scene_appearance_flags` |
| 198 | `set_video_sfx_ref` | `1` write / `0` skip the reference SFX track | no pose; Stage sessions only, refused while busy; published back as bit 2 (`4`) of `camera_export_flags` |
| 199 | `set_fog_color` | `0` | colour in `pose[0..2]` (`0..1`), `pose[3]` `1` merges a picker drag into one Undo step, then zeros |
| 200 | `set_fog_opacity` | opacity `0..100` (percent; `0` turns the fog layer off) | no pose |
| 201 | `set_fog_start` | fog start `0..20000` units | no pose; a start past the end moves the end |
| 202 | `set_fog_end` | fog end `100..40000` units | no pose; an end before the start moves the start |
| 203 | `set_sky` | sky choice `0..19` (`skybox.SKY_IDS` order) | no pose |
| 204 | `set_sky_yaw` | yaw `0..360` degrees | no pose |
| 205 | `set_sky_exposure` | exposure `0.1..4` | no pose |
| 206 | `reset_atmosphere` | `0` resets the fog layer / `1` the sky | no pose |
| 207 | `set_camera_ease` | camera key index | `[revision, 0, ease word, key time, session lo, session hi, 0]` |
| 208 | `scene_anim_clipboard` | op `0` begin / `1` stage / `2` copy / `3` paste / `4` duplicate | stage: `[kind, base, mask x5]`; paste / duplicate: `[playhead, 0 x6]`; begin / copy: zeros |
| 209 | `set_lens_motion_reaction` | lens Motion reaction `0..1` (`0` = the legacy lens) | no pose; published in the `DLYLENS1` ABI 2 extras |
| 210 | `set_wet_ground` | Wet ground `0..1` (`0` = off) | no pose; published in the `DLYLENS1` ABI 2 extras |
| 211 | `scene_anim_fx_favorite` | `vpk_particles.idx` row id | no pose; toggles the effect's Browse FX star (`user_fx_favorites.json` plus a rewritten index the popup reloads); a user setting, never an Undo step |
| 212 | `scene_sandbox_rename` | placed index (`0..63`) | `pose[0..5]` six little-endian uint32 words from `camera_cuts::encode_name` (up to 23 UTF-8 bytes), `pose[6] = 0`; one Undo step persisted in `Project.objects` |
| 213 | `scene_anim_audio` | `0` | `pose[0]` op: `0` import (desktop file picker), `1` add marker at `pose[1]` s, `2` remove marker `int(pose[1])`, `3` toggle Snap to beats, `4` auto-detect beats, `5` gain `pose[1]` dB (`-36..12`, a drag merges), `6` toggle Mute, `7` toggle Include in MP4 export, `8` clear audio, `9` playback sync (`pose[1]` playing, `pose[2]` playhead, `pose[3..4]` loop), `10` move marker `int(pose[1])` to `pose[2]` s (rounded to 4 decimals, `0..4200`), `11` rename marker `int(pose[1])` (`pose[2..5]` the UTF-8 label, see below); ops `1..8`, `10` and `11` are one Undo step each, `9` never edits the shot |
| 214 | `scene_open_face_capture` | `0` | no pose; opens or lifts the desktop Face Capture window |
| 215 | `set_no_pop_in` | `0` or `1` | no pose; toggles Stage no-pop-in LOD guard |
| 216 | `set_fog_height` | fog height falloff | no pose |
| 217 | `set_sky_tint` | `0` | RGB tint in `pose[0..2]` |
| 218 | `collab_command` | op-specific (`mode` 0=Relay/1=LAN for Host/Join, `peer_id` for Jump/Follow/Role/Kick/CopyTimeline, `default_role` for Workshop, `object_uid` for DragLock, `0`/`1` for MirrorToggle) | `pose[0]` op `0..17` (`0` open desktop dialog, `1` host room, `2` join room with up to 24-byte ASCII room code or `host:port` packed into 4 × 48-bit LE chunks in `pose[1..4]`, `3` leave, `4` copy code, `5` jump to peer, `6` follow peer (`0` stops), `7` set role (`pose[1]` role), `8` workshop mode, `9` kick peer, `10` summon all, `11` drag lock (`pose[1]` 1=acquire / 0=release), `12` copy peer's timeline to mine, `13` host push my timeline to room, `14` set display name (`pose[1..4]` UTF-8 chunks; empty resets to Steam name), `15` set room passcode (`pose[1..4]` ASCII chunks; empty clears), `16` set Follow timeline mirror preference (`value` 0/1), `17` report local Anim playback (`value` playing 0/1, `pose[1]` playhead s, `pose[2]` loop 0/1, `pose[3]` duration s, `pose[4]` clean view / guides hidden 0/1)) |
| 219 | `toggle_auto_exposure_lock` | `0` | no pose; toggles journaled `mat_tonemap_force_rate 0` lock; published back as bit 5 (`32`) of `scene_appearance_flags` |
| 220 | `set_exposure_pin` | `0` (Auto) or `0.1..4.0` | no pose; pins journaled `mat_tonemap_force_scale`; published back as bit 6 (`64`) of `scene_appearance_flags` and centi-value in `DLYDBGV1` `flags` bits `8..19` |
| 221 | `set_video_clean_world_plate` | `0` or `1` | no pose; excludes Lens Rain and ReShade on `Plate::World`; published back as bit 3 (`8`) of `camera_export_flags` |
| 222 | `set_video_layer_sky` | `0` or `1` | no pose; adds isolated Skybox layer pass (`clean_world_plate=True`); published back as bit 4 (`16`) of `camera_export_flags` |
| 223 | `set_post_fx_toggle` | effect index `0..5` (LUT, halation, flare, grain, vignette, warp auto-zoom) | `pose[0]` `0` or `1`; one Undo step on the shot's `post_fx`; published back in the DLYPFX01 block |
| 224 | `set_post_fx_scalar` | control index `0..14` (`post_fx.PARAMS` order) | `pose[0]` the new value inside that control's range; one Undo step per drag |
| 225 | `set_post_fx_warp_mode` | `0` off, `1` fisheye, `2` panini | no pose |
| 226 | `set_post_fx_lut_preset` | preset `0..5` (`5` custom `.cube`) | no pose; custom without an imported file opens the desktop `.cube` dialog |
| 227 | `browse_post_fx_lut` | `0` | no pose; the desktop picks a `.cube`, validates it and copies it into `%LOCALAPPDATA%\DeadlockDolly\luts` |
| 228 | `reset_post_fx` | `0` | no pose; every effect back to the defaults (off) |
| 229 | `set_fx_hidden` | the published row index `0..63` | `pose[0]` `0` show / `1` mute, `pose[1]` resource id low 32 bits, `pose[2]` high 32 bits (the desktop finds the row by id if the list moved); one Undo step on the shot's `fx_filter.hidden` |
| 230 | `set_fx_solo` | `1` set / `0` clear | set: `pose[0]` id low, `pose[1]` id high; clear: no pose. Session only (applies to exports while on), never saved |
| 231 | `set_fx_hide_all` | `0` or `1` | no pose; one Undo step on `fx_filter.hide_all`; also journals `r_drawparticles 0` and always restores the original |
| 232 | `reset_fx_filter` | `0` | no pose; every mute, the solo and Hide all off |
| 233 | `set_loop_in` | tick, or `-1` to clear In | no pose; Replay only (a Stage refuses 233..241) |
| 234 | `set_loop_out` | tick, or `-1` to clear Out | no pose |
| 235 | `toggle_loop_region` | `0` off, `1` on, `2` toggle | no pose; needs a complete region |
| 236 | `clear_loop_region` | `0` | no pose; In, Out and the toggle |
| 237 | `set_loop_range` | `0` | `pose[0]` In tick, `pose[1]` Out tick, `out - in >= 16` (one bracket-drag commit) |
| 238 | `set_demo_marker` | tick | `pose[0]` colour `0..7`; `pose[1..6]` the label, six exact integers `< 2^48`, each six little-endian UTF-8 bytes (36-byte capacity, 32 used); all zero = auto label `Mark N` |
| 239 | `remove_demo_marker` | tick | no pose |
| 240 | `set_export_loop_range` | `0` or `1` | no pose; "Use In/Out range", session only |
| 241 | `dismiss_demo_resume` | `0` | no pose; drops the Resume offer (taking it is `seek_replay_tick` then this) |
| 242 | `scene_anim_speed` | speed key index `0..63` (`0` for add / reset) | op in `pose[0]`: `0` add at the time in `pose[1]`, speed `0.05..4` in `pose[2]` (`0` keeps the curve's speed there), ease `0..2` (linear, smooth, step) in `pose[3]`; `1` move / set: time, speed in `pose[1..2]`, `pose[6]` `1` merges a drag; `2` ease in `pose[1]`; `3` delete; `4` reset to a constant 1.0x; then zeros. One Undo step each; published back in the DLYTME01 block |
| 245 | `pip_camera_edit` | camera id `0..7` | op in `pose[0]`: `0` nudge key `pose[1]` (expected time `pose[6]`, within 0.01 s), `1` insert a key at `pose[1]` s then nudge it (`pose[6]` 0); pitch / yaw deltas in `pose[2]` / `pose[3]` (degrees), framing factor `0.25..4` in `pose[4]` (`0` keeps it), merge token in `pose[5]` (`0` one Undo step, else one per wheel burst). Camera-preview PiP aim / wheel edit; Attach keys and segments are refused |

Actions 185-187 (the filmmaker pack) are appended strictly after 184:

- **185 add_three_point_rig**: `object_picker.add_three_point_rig` appends a
  `<Name> Key` barn light (softness 0.35, shadows on), a `<Name> Fill` spot
  (0.75, no shadows) and a `<Name> Rim` spot (0.25, no shadows) around the
  character, placed from its yaw and scale (clamped 0.25..4) and aimed at its
  head / chest height. Colours come from `object_model.kelvin_to_rgb` (the
  same Planckian fit as native `scene_sandbox::kelvin_to_rgb`). All three are
  one Undo step; the character stays selected. Refused for a light, a held
  prop, or when fewer than three object slots are free.
- **186 rig_mirror**: `rig_pose.mirror_pose` swaps left / right controls,
  hands, IK limbs (target Y and roll negated) and sided bones (a cached
  `_L` / `_R` / `left` / `right` token lookup over the bundled idle preset
  bones and the hero templates; angles become `[pitch, -yaw, -roll]`), and
  negates head yaw, spine twist, eye yaw, jaw side, Krill yaw and tail sway.
  Preset, clip, cloth and bodygroups are kept. One Undo step; a pose that
  mirrors onto itself is a no-op.
- **187 rig_pose_lib**: the Pose Library (`dolly/pose_library.py`). Op 0
  replaces the character's pose layers (`controls`, `bones`, `hands`, `face`,
  `face_expr`, `extras`, `ik`) with library pose `pose[1]` in one Undo step;
  op 1 saves the current layers as `<Hero> Pose N`; op 2 removes a saved
  pose (built-ins `0..5` are refused). Saved poses live in
  `%LOCALAPPDATA%\DeadlockDolly\pose_library\poses.json` (format 1, at most
  128, ids from 100). The Rig drawer lists `poses.idx` beside it:

  ```text
  DLYPLIB1<TAB>1<TAB><count>
  <id><TAB><builtin 0|1><TAB><name>
  ```

  UTF-8, LF, built-ins first. Native re-reads it on an mtime change (at most
  once a second) and shows the six built-in names when it does not exist
  yet. `DOLLY_POSE_LIBRARY_DIR` overrides the folder on both sides.

Actions 188-191 (the cinematography pack, `dolly/cinema.py` and
`native/include/dolly_cinema.hpp`) are appended strictly after 187:

- **188 set_framing_guide**: session state only (`app.framing_guide`, never a
  shot edit or an Undo step). The desktop republishes `DLYGRID1` and switches
  the guide on when anything is chosen. The Framing guide key (97) still
  toggles the guide on / off and keeps the chosen matte and opacity.
- **189 set_camera_look_at**, **190 set_camera_focus_target**, **191
  set_camera_shake**: one undoable `Project.cinema` edit each (a slider drag
  merges into one step). A target uid must name a placed object; deleting
  that object (`object_picker.remove` / `clear_objects`) resets the target to
  `0` in the same Undo step. Anchors are `0` origin, `1` pelvis, `2` chest,
  `3` head; presets are `0` off, `1` handheld, `2` breath, `3` walk,
  `4` impact.

### Framing guide flags (`DLYGRID1`, 2 MiB + 24424, unchanged 24-byte layout)

`flags` without bit 15 keeps its legacy meaning: `0` hidden, `1` rule of
thirds plus a centre cross with no matte and no safe frames. The untouched
default guide still publishes `1`, so older editors and helpers agree. With
bit 15 (`kFramingExtended`, `0x8000`) set:

| bits | meaning |
| --- | --- |
| 0 (`0x1`) | rule of thirds |
| 1 (`0x2`) | centre cross |
| 2 (`0x4`) | action safe (90 %) and title safe (80 %) |
| 4..6 | aspect matte: `0` off, `1` 2.39:1, `2` 2.00:1, `3` 1.85:1, `4` 16:9, `5` 9:16, `6` 4:3, `7` 1:1 square |
| 8..14 | matte opacity percent `0..100` |

Every other bit is zero. The guide shows while any guide bit or a matte is on.

### Cinematography block (`DLYCINE1`, 76 bytes)

Published at `kEditorCinemaOffset = 2 MiB + 60128` (the unused tail after the
Scene Builder keys block, which ends at 2 MiB + 60104; `2 MiB + 24480` is the
weather block), seqlocked like the other editor blocks, and embedded in a
`DLYSHOT4` native shot. Packed little-endian:

```text
char     magic[8]          "DLYCINE1"
uint32   sequence, abi (1), flags (0), look_at_uid, look_at_anchor
float32  look_at_weight, look_at_offset[3]
uint32   focus_uid, focus_anchor
float32  focus_offset, focus_smoothing
uint32   shake_preset
float32  shake_intensity, shake_speed
uint32   shake_seed
```

The magic differs from the cinematic completion block (`DLYCIN01`, 2 MiB +
60000).

### Sky and fog block (`DLYATMO1`, 580 bytes)

Published at `atmosphere::kWireOffset = 2 MiB + 60416` (`weather.ATMO_WIRE_OFFSET`,
after the cinematography block, which ends at 2 MiB + 60204, and before the
sandbox page at 2 MiB + 61440). The weather block (`DLYWTHR1`, 96 bytes at
2 MiB + 24480) fills its slot exactly, so the fog layer and the sky swap ride in
this separate block and `DLYWTHR1` keeps ABI 1. Seqlocked like the other editor
blocks; a block that fails validation is ignored whole. Packed little-endian:

```text
char     magic[8]          "DLYATMO1"
uint32   sequence, abi (1), flags (bit 0 fog, bit 1 sky; must match the values)
uint32   sky_kind (0 off, 1 procedural, 2 stock, 3 custom), sky_index
float32  fog_color[3], fog_alpha (0..1)
float32  fog_start, fog_end (end > start)
float32  sky_yaw (0..360), sky_exposure (0.1..4)
char     sky_path[520]     UTF-8, NUL-terminated: the stock sky cache file
                           (.dlysky) or the custom .png / .jpg / .hdr; empty for
                           off and procedural skies
```

The shot JSON writes the `fog_*` / `sky_*` keys under `weather` only when they
differ from the defaults (fog opacity `0`, sky `off`), so a shot without them
keeps its older bytes. `DLYSHOT4` (`<8s6I>`: magic, version 1, camera, effect, attach and
cinema byte counts, reserved) is written only while `Project.cinema` differs
from `CINEMA_DEFAULT`; the attach block may then be empty and the cinema
block is always 76 bytes. Every other shot keeps its `DLYSHOT2` / `DLYSHOT3`
bytes, and the project JSON keeps its older version (18 only with
cinematography).

Playback applies Look-At after the path and attach, then the shake (camera
local basis), and drives the Citadel focus distance from the smoothed camera
to target distance while Citadel DOF is on. A character target uses its live
posed head / top spine / pelvis bone when the runtime has one, else the
default anchor height (`0`, `36`, `52`, `66` units, times the scale) above its
animated position; the AE / USD exports use the default heights.

Actions 192-193 (Stage FX, `dolly/stage_fx.py` and
`native/include/dolly_stage_fx.hpp`) are appended strictly after 191:

- **192 scene_anim_fx_add**: Browse FX. `value` is a row id of
  `vpk_particles.idx` (its line order; `0xFFFFFFFF` is a reserved sentinel the
  native validation lets through and the desktop refuses). `pose[0]` attach
  uid (`0` world), `pose[1]` anchor `0..8`, `pose[2]` start `0..300` s,
  `pose[3]` length `0.1..300` s, `pose[4..6]` the world point for uid `0`
  (`|v| <= 1e6`) or an offset within `1000` units of the anchor. The desktop
  looks the row up, appends one cue to `Project.anim_timeline["fx"]` (one
  Undo step) and grows the duration to cover it. Body anchors apply only to
  characters; any other object rides its origin.
- **193 scene_anim_fx_edit**: an FX strip. `value` the cue index `0..31`;
  `pose[0]` op: `0` move / trim (`pose[1]` start, `pose[2]` length), `1`
  delete, `2` retarget / tune (`pose[1]` uid, `pose[2]` anchor, `pose[3]`
  scale `0.1..10`, `pose[4]` CP1 radius `0..2000`). Unused pose values are
  zero. Attaching zeroes the offset; detaching keeps the effect where it was
  (the object's shown position plus the offset). A scale / CP1 tune merges
  into one Undo step per cue.

  Op `3` places the cue: `pose[4]` `0` sets the offset (`pose[1..3]`, X Y Z
  within `1e6` here, `1000` once stored on an attached cue), `1` the angles
  (pitch, yaw, roll within `3600`), `2` resets both (`pose[1..3]` zero; a
  world cue keeps its point and resets its turn). `pose[5]` is zero and
  `pose[6]` `1` marks a drag that merges into one Undo step per cue and
  axis group. Op `4` (Add clip FX, `value` `0`) reads the `CNmParticleEvent`
  events of clip strip `pose[1]` from the stock VPK
  (`dolly/vpk_clip_events.py`) and adds one cue per event the strip plays,
  aligned to its start, trim, speed and loop, on the strip's character, in
  one Undo step (status `Added N FX cues from <clip>`, or `No stock FX
  events in this clip` with no change). Op `5` (+ Muzzle flash, `value` `0`)
  adds the hero's stock muzzle flash (`heroes.vdata` weapon ->
  `m_szMuzzleFlashEffectName`, else the generic flash) on character uid
  `pose[1]` at `pose[2]` s, on muzzle anchor `pose[3]` (`6..8`) for
  `pose[4]` s (the dock sends `0.25`).
- **207 set_camera_ease**: the Curves dock's Camera graph (every group) and
  the desktop Camera Curves card. It sets camera key `value`'s outgoing
  segment ease (to the next key) for position, rotation (shortest arc) and
  framing in one Undo step. `pose[2]` is the **ease word** (u32):
  `0` the shot's own interpolation (not authored), `0x40000000 | preset`
  (`0` Linear, `1` Easy Ease, `2` Step) or a DLYANM01 Bezier word (bit 31
  set, bit 30 clear: x1 bits 0..6 as `k / 127`, y1 bits 7..14 as
  `(k - 64) / 127`, x2 bits 15..21, y2 bits 22..29), the After Effects 2D
  cubic Bezier `(0, 0) (x1, y1) (x2, y2) (1, 1)`: Linear is
  `(1/3, 1/3, 2/3, 2/3)`, Easy Ease `(1/3, 0, 2/3, 1)`, Step holds the key
  until the next one. The request is bound to the shot revision (`pose[0]`),
  the visualization session (`pose[4..5]`) and the key's time (`pose[3]`);
  native also checks the word and that the key has a next key. Saved keys
  carry optional `ease` (`"linear" | "smooth" | "step"`) and `ease_bezier`
  (`[x1, y1, x2, y2]` on the same grid), both omitted when not authored; the
  project JSON is version 21 only while a camera key has one, so legacy
  shots save, compile and play byte for byte as before. The DLYVIS key
  metadata carries the word in its second u32 (after the attach flag,
  formerly reserved `0`), and the native path blob (`DLYPATH`, versions 1
  and 2 unchanged) gains channel **kind 3**: `flags` is the Bezier word,
  `left_derivative..right_derivative` the share `[u0, u1]` of the eased
  segment this piece covers (`0 <= u0 < u1 <= 1`), and the value is
  `left + (right - left) * (B(u0 + u (u1 - u0)) - B(u0)) / (B(u1) - B(u0))`
  (`left` when the B difference is at most `1e-12`). Linear compiles to a
  kind 1 channel, Step to kind 0. The After Effects `.jsx`, Blender `.usda`
  and Blender `.blend` exports sample the eased curve.
- **208 scene_anim_clipboard**: the Anim dock's After Effects keys. The
  editor queue holds 16 events, so a selection is staged as index masks:
  one begin (op 0), then per kind (`1` clips, `2` pose keys, `3` move keys,
  `5` Stage FX cues, `8` camera cuts) and 240-index chunk one stage (op 1,
  `pose[0]` kind, `pose[1]` the chunk base, a multiple of 240, `pose[2..6]`
  five 48-bit masks). Copy (op 2, Ctrl+C) keeps the staged items as the
  session clipboard; paste (op 3, Ctrl+V) puts it at the playhead
  `pose[0]`, clamped inside the timeline; duplicate (op 4, Ctrl+D) copies
  the staged items right after the selection's end (strips) or at the
  playhead (keys; 0.25 s later when a key already sits there). A paste or
  duplicate is one Undo step for the timeline, FX and cuts together; a key
  pasted onto a key of the same row replaces it. Ctrl+A, `[` / `]`,
  Alt+`[` / Alt+`]` and Home / End are native only: they select, or send
  the existing clip / FX / cut edits and playhead action. The Scene
  viewport's Ctrl+C / Ctrl+V (pointer off the dock, no timeline selection)
  remember the selected object and paste a duplicate of it beside it
  through `scene_sandbox_duplicate`.
- **199..206 sky and fog**: the Weather page's *Sky and fog* section
  (`weather.WeatherSettings` `fog_*` / `sky_*` fields). Each is one Undo step;
  a slider drag or a fog colour picker drag (`pose[3]` `1`) merges into one
  (`ShotHistory` merge key `weather:<field>`). Both layers work with the
  weather preset Off. Native refuses an out-of-range value, a pose on any
  action but `set_fog_color`, and a fog colour without one.
- **198 set_video_sfx_ref**: the Stage Export drawer's *Export reference SFX
  (.wav)* check. `value` `1` writes, after a Stage take with clips or FX,
  `<stem>_sfx_ref.wav` (48 kHz 16-bit stereo, peak-normalized to -1 dBFS)
  and `<stem>_sfx_cues.json` beside the video (`dolly/stage_sfx.py`); `0`
  skips them. No pose. Native refuses it outside a Stage session or while
  busy. The desktop publishes the choice as bit 2 (`4`) of
  `camera_export_flags` (bit 0 USD camera, bit 1 Blender scene exporting).
  A cue that cannot be found or decoded is skipped and counted; the track
  never fails a take.

Deleting an object drops the cues attached to it in the same Undo step; a
retime scales the cues with the timeline. The project JSON is version 19 only
while a cue exists.

### Camera cuts (`DLYCUT01`, 640 bytes)

The multi-camera cut switcher: up to eight named cameras (Cam A..H, ids
`0..7`) and up to 32 cut strips on the Anim dock's Cuts lane. Cam A is the
shot's own `keyframes`; the camera being edited (`active_camera`) swaps its
keys into `Project.keyframes`, so capture, Replace, Delete, the gold diamonds
and the path viewer edit it unchanged. Published at
`kEditorCameraCutsOffset = kEditorSceneAnimOffset + 56640`
(`camera_cuts.CUTS_OFFSET`, 2,260,288) in the gap between `DLYANM01` and
`DLYFX001`, so `kMappingBytes` does not change. Seqlocked like the other
editor blocks; a block that fails validation is ignored whole. Packed
little-endian:

```
char     magic[8]          "DLYCUT01"
uint32   sequence          seqlock, odd while writing
uint32   abi               1
uint32   active            the edited camera id (its bit is set in camera_mask)
uint32   camera_mask       bit per camera; bit 0 (Cam A) always set
uint32   cut_count         0..32
uint32   flags             0
uint32   keys[8]           key count per camera (0 for a missing one)
char     names[8][24]      NUL-terminated camera names
struct { uint32 cam_id; float start; float duration; } cuts[32]
```

Cuts are sorted and never overlap; each is at least 0.05 s. Playback rule:
with no cuts the edited camera plays; with cuts the cut owning the time
decides (a cut owns its end unless the next one starts there) and time no
cut covers plays Cam A; a camera without keys falls back to Cam A. Cuts are
instant: the path viewer carries the cut-assembled camera as an extra
`NativePath` (viewer ABI 5: header flag bit 2, its byte size in the header's
last word, appended after the edited camera's path), each cut a 1 us step
segment from the outgoing camera's exact last value to the incoming camera's
first, so playback, Camera Lock, the free-cam frustum and video export never
smear between cameras. A shot without cuts keeps viewer ABI 4 and is
byte-identical to before. The After Effects `.jsx` holds the key before
each cut (HOLD interpolation, plus a comp marker per cut) and the Blender
`.usda` writes a held sample 1/1000 frame before each cut (`cameraCuts` in
its `customLayerData`).

The project JSON is version 20 only while the shot has more than Cam A, a
renamed Cam A or a cut (`cameras`, `camera_cuts`, `active_camera`); a
single-camera shot saves exactly as before. Every camera and cut edit is one
Undo step; a cut drag merges into one. Rename (`kCameraRename`, op `3`) trims
the name and records nothing when it is unchanged.

### Stage FX block (`DLYFX001`, 7,704 bytes)

Published at `kEditorStageFxOffset = kEditorSceneAnimOffset + 57344`
(`stage_fx.FX_OFFSET`, 2,260,992): the unused tail of the 64 KiB Anim page
after `DLYANM01` (56,624 bytes), so `kMappingBytes` does not change. It is
written with the Anim block on every scene publication and seqlocked like
the other editor blocks (`accept_seqlocked`); a block that fails validation
is ignored whole, so the dock's cue index always matches the desktop's.
Packed little-endian:

```text
header (24 bytes, "<8s4I")
char     magic[8]          "DLYFX001"
uint32   sequence, abi (1), flags (0), count (0..32)
cue (240 bytes, "<4I10f184s"), 32 slots
uint32   id (1..0xFFFFFFFF, unique), uid (0 world), anchor (0..8), flags (0)
float32  start (0..300), duration (0.1..300), position[3], angles[3]
float32  scale (0.1..10), cp1_radius (0..2000)
char     path[184]          "particles/....vpcf", NUL padded
```

Anchors: `0` origin, `1` pelvis, `2` chest, `3` head, `4` right hand, `5`
left hand, `6` muzzle, `7` left muzzle, `8` right muzzle (a world cue is
always `0`). The muzzle anchors were appended, so the ABI stays `1` and a
block written before them still loads. A muzzle anchor rides the model's
authored muzzle attachment (`muzzle_flash` / `muzzle_fx`, `muzzle_flash_l`,
`muzzle_flash_r`; read from the model's `m_attachments`), its frame turning
with the weapon bone so +X runs down the barrel; without one it uses a
`weapon*` bone, then the hand. An attached cue's offset and angles are
local to the anchor frame (`stage_fx::place_on_frame`): the muzzle frame for
muzzle anchors, the object's facing (+X forward, +Y left, +Z up) for every
other anchor. A path is ASCII `[A-Za-z0-9_./-]`,
starts with `particles/`, ends with `.vpcf`, has no `..` or `//`, and is at
most 183 bytes. A world position is within `1e6`; an attached offset within
`1000` per axis; angles within `3600`.

The editor worker sets the published timeline's `fx_end` to the latest cue
end, so an FX-only timeline still plays, loops and scrubs. Once per rendered
frame, right after the sandbox tick, the bridge plays each live cue (start
inclusive, end exclusive) on the Anim clock while it plays, scrubs or follows
a shot: it creates the stock effect through the fingerprinted particle calls
the classic camera particles use, moves control point 0 to the cue's place
every frame (a character's body anchor or muzzle from its live bone frame,
position and rotation, so the cue turns with the bone; else a
default height) and, when CP1 Radius is above 0, sets control point 1 to
`{cp1_radius, scale, 0}`. A pause, a seek, a rewind of more than 0.05 s, a
removed or re-identified cue (path, id, uid or anchor) releases the effect;
a refused create is not retried until the cue leaves its span. A map change
forgets every handle, and a disconnect or session end releases them.

### Stage FX catalog (`vpk_particles.idx`, `DLYVPIDX`)

`dolly/vpk_particles.py` scans the stock `pak01_dir.vpk` once per VPK size
and mtime and writes, beside `vpk_models.idx`
(`%LOCALAPPDATA%\DeadlockDolly\cache\scene_sandbox`, or
`DOLLY_PARTICLE_CATALOG_DIR` on both sides):

```text
DLYVPIDX<TAB>1<TAB><vpk_bytes><TAB><vpk_mtime_ns><TAB><count><TAB><vpk_path>
<id><TAB><category><TAB><favorite 0|1><TAB><display_name><TAB><vpcf_path>
```

UTF-8, LF, ids `0..count-1` in line order. Categories are `Abilities`,
`Weapons`, `Environment`, `Items` and `NPC`; child effects of a parent system
are collapsed, so only standalone systems are listed. Native
(`sandbox_catalog::particles`) re-reads the index on a size or mtime change
at most once a second and rejects a malformed file whole.

The favorite bit is `(FAVORITES | added) - removed`: the curated list plus the
user's overrides in `user_fx_favorites.json` beside the index
(`{"format": 1, "added": [...], "removed": [...]}`, `.vpcf` paths, at most
4096 each). A Browse FX star click sends `scene_anim_fx_favorite` (211, the
row id); `vpk_particles.toggle_favorite` rewrites the JSON file and the index
with the same rows and ids, and a rebuilt index applies the overrides again.
The popup shows the clicked star at once and keeps it until the reload (or
5 s). A click on the star never adds the effect; the rest of the row does.


Actions 164-168 are appended strictly after 163; no earlier id moves. Stage 2's
`EditorAction` enum appends them in the same order and sets
`kEditorActionLast) == 168`.

- **164 duplicate**: Python clones the row with a fresh non-zero `uid`, the same
  model/light parameters, position shifted +24 units on X (clamped to the
  reviewed range) and a cleanly incremented name (`Key Spot` -> `Key Spot 2`,
  `Citi Crate 01` -> `Citi Crate 02`). The appended row is selected and the
  whole sandbox block is republished; native only needs to reconcile the new
  `uid`.
- **165 clear_all**: Python removes every row in one `ShotHistory` step and
  republishes an empty list. `value` must be `0`.
- **166 toggle_favorite**: Python flips the catalog model's favorite bit in
  `user_favorites.json` and rewrites `vpk_models.idx` with identical rows/ids,
  then bumps the sandbox block sequence. Native re-reads the index (throttled
  mtime check) and paints the updated star; nothing else in the row changes.
- **167 focus_camera**: Python moves only the paused camera (never the shot,
  camera list or Undo) to a 3/4 view framing the placed object at
  `180..240` units. Native needs no work beyond delivering the action; Python
  reuses its reviewed paused-camera handoff.
- **168 aim_from_camera**: `pose` carries the live camera
  `(x, y, z, pitch, yaw, roll)`. Python moves the placed object there with that
  pose; lights take `(pitch, yaw, 0)` so a spot/barn/directional light shines
  exactly along the current view, while props keep the camera roll too. The
  edit is recorded in `ShotHistory` and republished.

`scene_sandbox_transform` and the slider actions (`set_color`,
`set_intensity`, `set_radius`, `set_cone`) are recorded with one merge key per
object and control (`sandbox:<kind>:<uid>`), so a continuous native drag is a
single Undo step. Desktop slider releases already produce one edit each.

Actions 169-171 (stage 3) edit a placed character's `rig_pose` in Python, the
only owner of the pose. A control or bone edit merges per object and control
(`sandbox:rig:<control or key>:<uid>`); a reset is its own Undo step. A whole
reset keeps the base preset. Action 172 switches the base preset as its own
Undo step. Changing a character's model clears its pose. A viewport ring drag
commits through action 170 once, on release, so it is one Undo step as well.

Action 173 sets, scrubs or stops a character's clip. A new clip, Clear, Play /
Pause, Loop and In place are each one Undo step; `merge` = 1 (scrub release,
speed drag) merges into the previous step of the same character under
`sandbox:rig:clip:<uid>`. Python stores the stock path it resolves from the VPK
(`vpk_models.clip_paths`), or only the id when the path cannot be resolved.
Action 174 carries Freeze to pose one bone per event because the editor queue
holds 16 events of 7 values each: slot 0 starts a stream under a token, slots
must arrive in order, and the last slot replaces the character's controls,
bone overrides and clip with the frozen bones (`rig_pose.frozen`) as one Undo
step. `total` 0 (slot 0, key 0) freezes an unposed frame. Any gap or a
different token drops the stream with an error. Both actions republish
DLYRIG01.

Action 175 sets a character's cloth settings from the Rig drawer's Cloth
page. Simulate cloth, Freeze drape and Reset are each one Undo step; slider
drags stream with `merge` = 1 (about 20 Hz, and on release) and merge into the
previous step of the same character under `sandbox:rig:cloth:<uid>`. Settings
equal to the stored ones record nothing. Reset also asks the runtime to snap
the drape to rest (`scene_sandbox_runtime::reset_cloth`).

Action 176 replaces one whole hands / face / extras / face expression group of
a character from the Rig drawer's Pose page. A hand preset, a face preset, Look
at camera and a section Reset are each one Undo step (when both the face and
expression groups hold anything, the Face section's Reset pairs them with
`merge` = 2 under `sandbox:rig:detail:face_reset:<uid>` so they land as one
Undo step); slider drags stream with `merge` = 1 (about 20 Hz, and
on release) and merge into the previous step of the same character and group
under `sandbox:rig:detail:<group>:<uid>`. A group equal to the stored one
records nothing. Native rejects a bad group, a byte outside its control's
range, a merge other than 0 / 1 (or 2 on face / face_expr) or a non-zero
`pose[4..6]`.

Action 177 edits a character's limb IK from the Rig drawer's Limb IK section
and the viewport diamonds. `pose[0]` is the op and `pose[6]` the merge flag:

| op | `pose[1..5]` |
| --- | --- |
| 0..3 | one limb (L Arm, R Arm, L Leg, R Leg): target x, y, z (+/-4096), roll (+/-120), `1` on / `0` off |
| 4 | pelvis offset (+/-40 u), then zeros |
| 5 | zeros: every limb off and the pelvis back to 0 |
| 6 | one baked bone override: bone key, pitch, yaw, roll, `0` |

A pill click (a limb on at its FK end effector), Snap to pose, a diamond drag
release and the section Reset are each one Undo step. Field and slider drags
(target, roll, Pelvis height) stream with `merge` = 1 (about 20 Hz, and on
release) under `sandbox:rig:ik:<uid>`. Steps made of several events send
`merge` = 1 on every event so they land as one Undo step: Pin feet (one event
per leg it turns on or off) and Off, which first sends the solved limb as
op 6 bone overrides (`RigInfo::ik_bake`) and then the limb off, so turning IK
off keeps the pose exactly. An edit equal to the stored pose records nothing.
Native rejects an op outside 0..6, a merge other than 0 / 1, an on flag other
than 0 / 1, an out-of-range target, roll or pelvis and non-zero unused values.

Action 178 sets a character's bodygroups from the Pose page's Appearance
section. `pose[0]` `0` sets the mask from two exact 32-bit words (`pose[1]`
bits 0..31, `pose[2]` bits 32..63); `1` goes back to the model default with
both words `0`. Each click is one Undo step; a mask equal to the stored one
records nothing. Native rejects another op, a word that is not an integer in
0..2^32-1, mask words on a reset and non-zero `pose[3..6]`.

Action 179 is one hero extra prop (`hero_props.HERO_PROPS`, mirrored by
`rig::hero_props`; the id is the table index and the table only grows at the
end). If the character at `value` does not hold it yet, Python appends a
stock prop row with the curated model, the prop's attach point and offset and
`attach_uid` = the character's uid; if it does, the prop row is removed.
Either way it is one Undo step and the character stays selected. Native
rejects an id past the table and non-zero `pose[1..6]`; Python also rejects a
prop not offered for that hero (`hero_props.props_for`) and a full scene.

Actions 180-183 edit `project["anim_timeline"]` (omitted from the project
file when it holds no track; format version 17). Every add, delete, easing
change and drag release is one Undo step; a streamed edit with merge `1`
coalesces into one. The playhead (op 1 of 180) is session state: it is
published in the `DLYANM01` header but never recorded. A capture on a key
already at that time replaces it. Editing an object that already has move or
pose keys re-keys it at the playhead in the same Undo step (auto-key).
Deleting a placed object drops its tracks in the same step. Native
(`anim::valid_action`) rejects an unknown op, a target that is not an integer
below 256 (or a non-zero target for 180), a time outside 0..300 s, a length,
trim or speed out of range, stray strip flags, a merge other than 0 / 1 (or
on an op that cannot merge) and non-zero unused values.

**+ Chain** (181 op 3, from Browse clips, the Clips page and the dock's
Duplicate after as op 4) needs no new action id: `kEditorActionLast` stays
183. The strip goes after the character's strip that ends last, overlapping
it by `blend = min(default, 0.4 * previous length, 0.4 * new length)` (the
dock's Blend field, 0.15 s by default, 0..1 s); the first strip on a
character starts at 0 s. The duration grows to the next whole second past
the new end (at most 300 s; no room left is an error). When the character
has no strip yet and `promote` is non-zero, its playing DLYRIG01 clip first
becomes strip 0 at 0 s (`promote` seconds long, its speed, Loop and In
place) and stops, all in the same Undo step; chaining that same clip only
promotes it. Duplicate after (op 4) chains a copy of strip `value` (its
trim, speed and flags) the same way. Native also rejects a blend outside
0..1 s and a promote length below 0.05 s or above 300 s.

## Cache files

The header's `cache_dir` names the folder. The native helper reads it directly;
no JSON parser is needed.

```
vpk_models.idx   UTF-8, LF, tab separated
  line 1: DLYVMIDX <format=3> <vpk_bytes> <vpk_mtime_ns> <row_count> <vpk_path>
  line n: <id> <category> <favorite 0|1> <display_name> <vmdl_path> <thumb_relpath>
user_favorites.json   Python-only favorite overrides (native ignores it)
  {"format": 1, "added": [...], "removed": [...]}
thumbs/<sha1_16>.png        96x96 RGBA, sha1(model path)[:16]
thumbs/lights/<type>.png    96x96 RGBA light tiles (omni, spot, directional, ortho, barn)
vpk_models.json             the same catalog for Python (debug/rebuild aid)
```

The cache is invalidated when `pak01_dir.vpk` size or mtime changes; the
header carries both values so native code can compare them cheaply. Row `id`
is the catalog index (`0..row_count-1`) and is what `scene_sandbox_place_prop`,
`set_model`, `request_thumbnail`, `duplicate` (indirectly) and
`toggle_favorite` pass as `value`.

### Format 4: official hero names

`CACHE_FORMAT` is 4. Hero body models (current, legacy and their
`models/dolly_stock/` stock shadows) are labeled with their official Deadlock
names (`astro` -> `Holliday`, `gigawatt_prisoner` -> `Seven`, `archer_v2` ->
`Grey Talon (Legacy)`); every other model keeps its path-derived label. The row
layout is unchanged, so a format-3 index rebuilds once and the native reader
accepts formats 1..4. The internal codename stays searchable through the model
path, a few older codenames absent from the path (`orion`, `atlas`, `forge`,
`krill`, `ghost`, `synth`, `tengu`, `engineer`) are matched as search aliases on
both sides, and the Library tile tooltip adds `Internal name: <codename>` when
the label does not already spell it.

### Format 3: Characters category

`CACHE_FORMAT` is 3. Hero and NPC bodies (`models/heroes/`,
`models/heroes_wip/`, `models/heroes_staging/`, `models/npc/`,
`models/npc_units/`) moved from `Misc` to a new `Characters` category, so a
format-2 index rebuilds once. The native reader accepts formats up to 3.

### Format 2: junk filter, stable order and user favorites

`CACHE_FORMAT` is 2. A format-1 index is stale and rebuilds. The catalog now
excludes internal/dev/tool/FX/collision clutter (prefixes such as
`models/dev/`, `models/editor/`, `models/tools/`, `models/_internal/`,
`models/abilities/`, `models/effects/`, `models/fx/`, `models/vfx/`,
`models/particle/`, `models/projectiles/`, `models/ui/`, `models/hud/`,
`particles/`, plus path tokens such as `skybox`, `_brush`, `artist_`, `_fx`,
`_gib`, `_collision`, `_proxy`, `test_`, `dev_`, `debug_`). Real props, street
furniture, architecture, vehicles, foliage, items and hero bodies stay. The 15
curated favorites and all real vehicle/architecture/hero body paths survive.

Row order is deterministic for a VPK build: the curated favorites first (in
`FAVORITES` order), then every other row alphabetically. The order does not
change when a user toggles a favorite, so every `id` stays stable for the
session and for the whole cache lifetime.

`user_favorites.json` is written atomically in bounded batches
(`MAX_USER_FAVORITES` paths per list). Effective favorites are
`(FAVORITES | added) - removed`, intersected with the catalog rows. Corrupt or
missing JSON is treated as empty, never a crash. `toggle_favorite` rewrites
both `vpk_models.json` and `vpk_models.idx` with identical rows, ids and
thumbnails; only one `favorite` field changes to `0`/`1`. Native readers can
therefore use the same throttled mtime/staleness check as any other rebuild.

## Stage 2 checklist

1. `dolly_protocol.hpp`: `kMappingBytes = 2,191,360`, add
   `kEditorSceneSandboxOffset = 2,158,592` and block sizes.
2. `dolly_editor.hpp`: append the 20 sandbox action names after
   `SetWeatherQuality` (`SceneSandboxActive` .. `SceneSandboxAimFromCamera`)
   and update `kEditorActionLast` to 168.
3. Read `DLYSCN01` under the seqlock; reconcile by `uid` (create/update/delete),
   update light parameters in place, and ignore a row whose `model` cannot be
   resolved rather than dropping the whole list.
4. Read `vpk_models.idx` (format 2) + `thumbs/` from `cache_dir`. A missing
   thumbnail is a placeholder; request it with action 162 and it appears on a
   later frame. Re-read the index when its mtime changes (the favorite bit and
   a rebuilt catalog both land through that path); ignore
   `user_favorites.json`.
5. Emit actions 164-168 from the drawer. They are ordinary editor events:
   Python owns duplicate/clear/favorite/focus/aim, records Undo and republishes
   the sandbox block (new or updated rows, or a bumped sequence for a favorite
   change alone). No new native camera or object code is required.

## Anim audio block (DLYAUD01)

`EditorAnimAudioConfig` (3,312 bytes, ABI 1) sits in the unused tail of the
Scene sandbox page at `kEditorSceneSandboxOffset + 29184` (after the 272-byte
DLYSNS01 status at `+28672`, ending at `+32496` of the 32 KiB page, before the
rig page). It is seqlocked like every block (`sequence` at byte 8) and carries
the flags (`1` audio loaded, `2` muted, `4` Snap to beats, `8` include in MP4
export, `16` Face bar, `32` Face Capture live, `64` Face Capture recording,
`128` remote Play wanted), `remote_play_seq` (bumped by every desktop Face
Capture Play / Pause request), `duration_s`, `offset_s`, `gain_db`, `bpm`, the
UTF-8 file name (64 bytes), 256 quantized waveform peaks, 128 quantized Face
activity bars, 256 beat times (timeline seconds, `offset_s` applied) and 64
markers (`time_s` + 24-byte UTF-8 label). `editor_wire.pack_anim_audio` writes
it; `editor_anim_audio_snapshot()` is the dock's copy. Its layout and offset
are frozen: the high-resolution waveform rides the separate `DLYWAV01` page.

### Marker ops (SceneAnimAudio 10 and 11)

`10` MoveMarker: `pose[0] = 10.0`, `pose[1] = double(marker_index)` (`0..63`),
`pose[2] = new_time_s` rounded to 4 decimals and clamped to `0..4200`. The Anim
dock sends it once on the release of a marker pin drag whose time changed.

`11` RenameMarker: `pose[0] = 11.0`, `pose[1] = double(marker_index)`, and
`pose[2..5]` the label's UTF-8 bytes (up to 24, NUL-padded; the dock sends at
most 23 so the stored label stays terminated), six bytes per slot as an exact
little-endian 48-bit unsigned integer:

```
chunk_k = sum(bytes[k * 6 + b] << (8 * b) for b in 0..5)
pose[2 + k] = double(chunk_k)   # exact: chunk_k < 2^48 < 2^53
```

`anim_audio_valid_request` accepts each chunk as an integer in `[0, 2^48)`;
every other op keeps the `|pose[i]| <= 1e9` bound.

## Anim waveform block (DLYWAV01)

`EditorAnimWaveConfig` (4,120 bytes, ABI 1) owns the appended 8 KiB page at
`kEditorAnimWaveOffset = 2,269,184`:

| offset | field | type |
| --- | --- | --- |
| 0 | magic `DLYWAV01` | 8 bytes |
| 8 | sequence (seqlock) | u32 |
| 12 | abi (`1`) | u32 |
| 16 | flags (`1` RMS bins present) | u32 |
| 20 | bin_count (`<= 2048`) | u32 |
| 24 | peaks | 2048 x u8 |
| 2072 | rms | 2048 x u8 |

The bins cover the same audio span as `DLYAUD01` (`offset_s .. offset_s +
duration_s`, timeline seconds), quantized `0..255`. The native reader clamps
`bin_count`, publishes the copy through `editor_anim_wave_snapshot()` and
clears it on a wrong magic / ABI or when the session closes. The Anim dock's
waveform drawer prefers it (linear interpolation when zoomed past one bin per
pixel, max-pooled peaks and averaged RMS when zoomed out) and falls back to
`DLYAUD01`'s 256 peaks (with a `0.62 * peak` core) while it is absent.

## Shot timing block (DLYTME01)

`DLYTME01` (1,200 bytes, ABI 1) lives in the Anim waveform page's free tail
at `kEditorAnimWaveOffset + 4,608 = 2,273,792` (after `DLYWAV01` at +0 and
`DLYPFX01` at +4,352; `dolly/shot_timing.py`,
`native/include/dolly_shot_timing.hpp`), so the mapping size does not change.
It carries every cut strip's incoming blend and the shot's speed curve keys
for the Anim dock's Cuts lane, the Curves dock's Speed group and the Stage
Anim dock clock.

- **Header (`48` bytes, `<8s6I2d`):** magic `DLYTME01`, seqlock `sequence`,
  `abi = 1`, `cut_count` (equals `DLYCUT01`'s), `key_count` (`<= 64`),
  `flags` (`0`), `reserved` (`0`), `shot_duration` (`Project.duration`),
  `out_duration` (output seconds at 1x; `shot_duration` without keys).
- **Blends (`32 x 12` bytes at +48, `<2fI`):** `blend_s` (authored,
  `0..5`), `effective_s` (the seconds that play, `Project.master_blends`;
  `0` when the cut stays hard: an attach key, a span that does not start at
  the cut, or a strip too short), `ease` (`0..3`).
- **Keys (`64 x 12` bytes at +432, `<2fI`):** `time_s`, `speed`
  (`0.05..4`), `ease` (`0..2`), times at least `0.01` s apart.
- **Validation:** a wrong magic or ABI, an odd sequence, non-zero flags or
  reserved, more than 32 cuts or 64 keys, a blend above 5 s or with
  `effective_s > blend_s`, an unknown ease, keys out of order or out of
  range, or a negative duration reject the block whole.
- `DLYCUT01` and `DLYTME01` are published one after the other, not
  atomically: a dock uses the blends only while both cut counts agree.

The camera path itself receives the curve in the shot (`DLYSHOT5` with a
`DLYSPD01` block: `<8s2I2d>` header then `<5d>` pieces, gain baked in);
`DLYTME01` is only the docks' copy of the authored keys.

## Stage Collab presence block (DLYPER01)

`DLYPER01` (1,632 bytes, ABI 2) owns the appended 4 KiB page at
`kEditorCollabOffset = 2,277,376` (`collab_wire.py`, `dolly_collab_wire.hpp`).
A block carrying ABI 1 or any other ABI is refused whole.

- **Header (`160` bytes, `<8s10I16s96s`):** magic `DLYPER01`, seqlock
  `sequence`, `abi = 2`, `state` (`0..3`), `mode` (`0` Relay / `1` LAN),
  `self_peer_id`, `local_role` (`0` Viewer, `1` Editor, `2` Host),
  `default_role` (`0..1`), `flags` (`1` Follow active, `2` Has passcode,
  `4` Has warning, `8` Mirroring followed peer's timeline now, `16` Mirror
  timeline preference enabled), `follow_peer_id`, `peer_count` (`<= 8`),
  `room_code[16]`, `notice[96]`.
- **Peer rows (`8 x 184` bytes, `<7I7d32s48s4fI`):** `peer_id`, `role`,
  `color_rgba`, `selected_uid`, `dragging_uid`, `follow_peer_id`, `flags`
  (`1` self, `2` camera valid, `4` following me, `8` active), `camera[7]`
  (x, y, z, pitch, yaw, roll, fov), `name[32]`, `activity[48]`, `playhead_s`
  (`0..86400`), `duration_s` (`0..86400`), two reserved floats (`0`), and
  `timeline_flags` (`1` playing, `2` loop, `4` has timeline, `8` clean view /
  guides hidden). Unknown `timeline_flags` bits or non-finite / out-of-range
  times reject the block.

## Live FX filter block (DLYFXF01)

`DLYFXF01` (13,104 bytes, ABI 1) owns the appended 16 KiB page at
`kEditorFxFilterOffset = 2,281,472` (`dolly/fx_filter.py`,
`native/include/dolly_fx_filter_wire.hpp`). The desktop publishes it; the
Replay FX drawer's left column and the Stage FX filter card read it.

- **Header (`48` bytes, `<8s10I`):** magic `DLYFXF01`, seqlock `sequence`,
  `abi = 1`, `flags` (`1` available, `2` Hide all, `4` Stage rows, `8` a solo
  is on), `revision`, `count` (`<= 64`), `live` (rows emitting), `hidden`
  (rows the shot mutes, `<= 48`), `tick` (replay tick, or Stage time in ms),
  `key` (the FX filter chord `vk | modifiers << 16`, `0` cleared; DLYSCNK1 is
  full, so `SceneKey::FxFilter` rides here), `reserved` (`0`).
- **Rows (`64 x 204` bytes, `<IIBBH128s40s24s`):** resource id low / high,
  `category` (`0` Abilities, `1` Combat, `2` World), `flags` (`1` emitting,
  `2` hidden, `4` solo), `instances`, `path[128]`, `name[40]`, `owner[24]`,
  each NUL-terminated with zero padding. Every hidden row and the soloed row
  are always present so a mute can be undone.
- **Validation:** a wrong magic or ABI, an odd sequence, unknown flags, a
  non-zero `reserved`, key modifiers above `7`, an unknown category, an
  unterminated text, an empty path, two rows of one id, counts that disagree
  with the rows, more than one solo, a solo flag without its row (or the
  reverse), more than 48 hidden rows or rows on an unavailable block reject
  the block whole.

A resource id is the engine's `CreateParticle.particle_name_index`: MurmurHash64B
(seed `0xEDABCDEF`) over the lower-case `particles/.../x.vpcf` path.
DollyReplayServer names systems from `fx_names.txt` (built from the stock VPK
directory) and lists an unknown id as `fx_<16 hex>.vpcf`. Its `set_fx_filter`
request (`hide_all`, `hidden` ids, `solo` id) re-sends the handed tick: muted
systems are destroyed at once and never created during play, scrubs, seeks or
lock-step export; unmuting re-creates what is showing. `fx_list` returns the
systems emitting or seen within 256 ticks of the handed tick. On the Stage the
rows are the placed Stage FX cues and the native spawner withholds suppressed
cues (kept cues never restart).

## Demo workspace block (DLYDWS01)

`DLYDWS01` (1,360 bytes, ABI 1) lives in the FX filter page's tail at
`kEditorDemoWorkspaceOffset = 2,294,784` (`dolly/demo_workspace_wire.py`,
`native/include/dolly_demo_workspace_wire.hpp`). The desktop publishes the
open replay's loop region, bookmarks and Resume offer; the Kara transport,
Quick Search, the Export drawer and the five loop chords read it. A Stage or
a closed replay publishes `flags = 0` and nothing is drawn.

- **Header (`80` bytes, `<8s8I8I2I`):** magic `DLYDWS01`, seqlock
  `sequence`, `abi = 1`, `flags` (`1` available, `2` has In, `4` has Out,
  `8` loop on, `16` loop held for playback / recording / export, `32`
  seamless Fast Replay loop, `64` Resume offered, `128` Use In/Out range on,
  `256` range export allowed, `512` read-only workspace; mask `0x3FF`),
  `revision`, `in_tick`, `out_tick`, `resume_tick`, `marker_count`
  (`<= 32`), `keys[8]` (`vk | modifiers << 16`, Ctrl 1 / Alt 2 / Shift 4,
  `0` unbound: set loop In, set loop Out, toggle loop, clear loop, add
  bookmark, then three reserved zeros; defaults `[`, `]`, Shift+L, Alt+L, M),
  `range_ticks` (`out - in` when the range export is allowed, else `0`),
  `reserved` (`0`).
- **Rows (`32 x 40` bytes, `<IBBH32s`):** `tick`, `color` (`0..7`), `flags`
  (`0`), `reserved` (`0`), `label[32]` (UTF-8, NUL padded, not necessarily
  terminated: a 32-byte label fills the row).
- **Validation:** a wrong magic or ABI, an odd sequence, unknown flag bits,
  a non-zero header or row reserved field, non-zero row flags, more than 32
  bookmarks, a colour above 7, bookmark ticks that are not strictly
  ascending, or `out_tick <= in_tick` with both points set reject the block
  whole; native then behaves as if no workspace were open.
- **Chords:** they ride here (not in `DLYSCNK1`) and, while live, are yielded
  through the scene-keys mask at bits `24 + ReplayKey` so a replay shortcut
  on the same chord does not also fire.

## Render Queue & Optical Still blocks (DLYQUE01, DLYOPT01)

- **`DLYQUE01` (4,096 B page at `kEditorRenderQueueOffset = 2,338,816`,
  `kMappingBytes = 2,342,912`, ABI 1):** Seqlocked desktop-to-native render
  queue snapshot (`dolly/render_queue_wire.py`,
  `native/include/dolly_render_queue_wire.hpp`). Header (`200 B`) holds queue
  state, active/completed/failed/total counters, item progress, status line,
  and up to 16 visible rows (`128 B` each, total `2,248 B`). Consumed by
  `dolly_editor_win.cpp` and drawn in Kara `Sec::ExportQueue` (Actions
  `264..268`).
- **`DLYOPT01` (256 B at `+7,216` inside Media SHM `kMediaMappingBytes = 12,288`,
  0 B SHM growth, ABI 1):** Seqlocked True-Lens Optical DOF / 4x Halton SSAA /
  Zero-Relaunch Off-Axis Tiled Still projection override
  (`dolly/optical_still_wire.py`, `native/include/dolly_optical_still_wire.hpp`).
  Action `269` (`set_optical_still_config`) configures desktop/Kara preferences.

## Drop 4 Additions (C6-1 Custom Maps, C5-5 14-Pin Face Controls, C5-6 IK Poles & Space Switching)

- **`DLYRIG01` IK Pole & Space Row Kinds (`0x110..0x11B`, ABI 2 backward-compatible):**
  - `0x110 + limb` (`kIkPoleKeyBase`): 3D pole position in `pole_space` (`PoleMode::Position`, `+-180 deg` bend plane).
  - `0x114 + limb` (`kIkTargetSpaceKeyBase`): NaN-proof `(space << 16) | (((bone >> 24) & 0x7F) << 24)` with `value[0..2] = (uid & 0xFFFF, uid >> 16, bone & 0xFFFFFF)` (`IkSpace`: `0` Model, `1` World, `2` Pelvis, `3` Object+Bone).
  - `0x118 + limb` (`kIkPoleSpaceKeyBase`): matching NaN-proof encoding for `pole_space`.
  - World-space targets/poles accept `+-65536 u` (`kIkWorldTargetLimit`); Model/Pelvis/Object keep `+-4096 u`.
- **Action `270` (`scene_sandbox_rig_face_pins`):** atomic 14-pin facial edit packing up to 8 `(detail_id+1, val+128)` pairs across `pose[0..3]`, `pose[4]=count`, `pose[6]=merge_mode` (one Undo step across `face`, `face_expr`, and `face_lr`).
- **Action `271` (`scene_sandbox_rig_ik_space`):** `pose[0]` packs `op | (limb << 4) | (space << 8) | (merge << 12)` (`0` set pole position, `1` return to Roll, `2` zero-pop target space switch, `3` zero-pop pole space switch), `pose[1..3]` converted coordinate, `pose[4]` target UID, `pose[5]` target bone key.
  `dolly_media_win.cpp` clears `optical_sampler` automatically on disconnect or
  fault and publishes the local patched-CBV count in `DLYAOS01.reserved[3]`.

## Drop 5 Additions (Replay-Lift v2 & Multi-Shot Film)

- **`DLYFLM01` (8,192 B page at `kEditorFilmStripOffset = 2,375,680`, ABI 1):** Seqlocked desktop-to-native Multi-Shot `.dlyfilm` snapshot (`dolly/film_wire.py`, `native/include/dolly_film_wire.hpp`), drawn in Kara `Sec::ExportFilm` right above Render Queue.
- **`DLYFX003` (16,384 B page at `kEditorStageFxExtOffset = 2,383,872`, `kMappingBytes = 2,400,256`, ABI 1):** Additive Stage FX overflow cues `32..95` (`dolly/stage_fx.py`, `native/include/dolly_stage_fx.hpp`), raising total Stage stock `.vpcf` cue capacity to `96` without shifting `DLYFX001`.
- **Action `274` (`film_strip_action`):** Multi-shot `.dlyfilm` strip & 4-way hot switcher operations (`0` add current, `1` jump shot, `2` move, `3` transition, `4` remove, `5` queue & stitch, `6` export `.otio`/`.edl`, `7` toggle enabled).
