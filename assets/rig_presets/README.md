# Rig presets

`idle_poses.json` holds the Scene sandbox's **Idle pose** presets: one entry per
hero or NPC body, each listing the bones its stand-idle clip moves.

## Source

Every pose is frame 0 of the character's own stand-idle animation clip, read
directly from Deadlock's `game/citadel/pak01_dir.vpk`. Nothing else goes into
it: `tools/rig_presets.py extract` runs Dolly's own native helper
(`native/tests/idle_preset_extract.cpp`, built with the native tests), which
uses Dolly's VPK, KV3 and AnimGraph2 readers to load:

- the model's `.vmdl_c` bind skeleton (`rig::load_model_resource`), and
- the stand-idle `.vnmclip_c` among the clips that animate the model's own
  skeleton, sampled at 0 s, in place, onto that skeleton by the same
  `vnmclip::sample_clip` the Scene sandbox clip player uses.

`clip` names the clip each preset uses (its file stem), `game_build` the
Deadlock build (`steam.inf` `ClientVersion`) the presets were extracted from.

## Format

Each bone is `[qx, qy, qz, qw, px, py, pz]`: its absolute bone-local transform
(unit rotation with `qw >= 0`, then position in Source units, relative to its
parent), rounded to 5 and 3 decimals. Bones that are not listed keep the
model's bind pose:

- Every bone the clip drives is listed, except `$` (cloth) bones. On heroes,
  the head's descendants (the face, which the Rig drawer's face controls own)
  are not listed either. NPC models have no face rig and keep their whole head
  subtree from the clip.
- Values follow the clip player's conventions: a model root takes its track
  in the clip's model space, so `root_motion` (the clip's own root, identity at
  frame 0) and the bones hung off it are posed in that space, exactly as when
  the clip plays.

### Held accessories (`attach`)

Many heroes keep their weapon on a root-parented chain (`root_motion` ->
`weaponPivot` -> `weapon`). In the bind pose it sits at the model origin, and
only the idle clip keys it into the hand. An optional `"attach": {bone: carrier}`
map names those accessories and the bone that carries them: `hand_R` or
`hand_L` (the gripping hand), or `pelvis` for a weapon resting on the body.
`tools/rig_presets.py extract` derives the map from the model's skeleton and
the extracted idle pose alone. Rule (a): `weapon` under a root-parented
`weaponPivot`, with its posed siblings, rides the hand named by a
`weapon_hand_[LR]` socket inside it, else the nearest hand; a weapon out of
both hands' reach (or one the idle leaves unposed away from the origin) rides
the pelvis. Rule (b): other posed root props within grip reach of a hand ride
that hand. IK, aim, target and `$` helper bones are never attached.

In Idle, the runtime keeps each accessory's idle offset from its carrier:
`model[acc] = model[carrier] * offset * edit`. A weapon therefore follows any
arm the user poses. Bind pose stays Valve's raw bind. Hand-parented props
(Abrams' book, Graves' jar) already follow their hand and need no entry.

`native/tests/rig_pose_tests.cpp` checks the compiled presets for Haze and
Lash against their real bind skeletons and clip frames, and Abrams' held
revolver against his real skeleton (`native/tests/rig_preset_reference.inc`,
written by `tools/rig_presets.py fixture`).

## Regenerating

These steps read the local game files offline. Deadlock never starts. Build
the native tests first (`py -3.12 tools/build_native.py`) so
`build/native-msvc/Release/idle_preset_extract.exe` exists.

```
py -3.12 tools/rig_presets.py extract [--pak <Deadlock>/game/citadel/pak01_dir.vpk]
py -3.12 tools/rig_presets.py header
py -3.12 tools/rig_presets.py fixture [--pak <Deadlock>/game/citadel/pak01_dir.vpk]
```

`--pak` defaults to `DOLLY_DEADLOCK_PAK`, then the default Steam library path.
`extract` reads the slug, model and clip of every preset in `idle_poses.json`;
a clip a newer build has renamed falls back to the model's `weapon_stand_idle`
(then `weapon_idle`, `stand_idle`, `alert_stand`, `ui_hero_select`), and an
additive clip is skipped. `header` writes
`native/src/dolly_rig_presets_generated.hpp`, the compiled table the runtime
reads, and the model list in `dolly/rig_pose.py`. `header --check` (run by the
Python tests) fails when either no longer matches this file.
