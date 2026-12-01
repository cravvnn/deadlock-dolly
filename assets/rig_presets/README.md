# Rig presets

`idle_poses.json` holds the Scene sandbox's **Idle pose** presets: one entry per
hero or NPC body, each listing the bones its stand-idle clip moves.

## Source and permission

The poses come from the `idle_pose` block of
[DeadlockRigs](https://github.com/Sirsyorrz/deadlockrigs) `rigdata/*.json`, by
**Sirsyorzz**. Sirsyorzz gave explicit permission to reuse and adapt DeadlockRigs
material in Dolly, under terms equivalent to MIT. The `commit` field records the
DeadlockRigs revision the data was converted from.

## Format

Each bone is `[qx, qy, qz, qw, px, py, pz]`: its absolute bone-local transform
(rotation, then position in Source units, relative to its parent). Bones that
are not listed keep the model's bind pose. Face bones (the head's children) and
`$cloth` bones are never listed.

DeadlockRigs stores Blender pose channels relative to each bone's rest frame:
`[loc.xyz (metres), quat.wxyz, scale.xyz]`. `tools/rig_presets.py` converts them:

- The delta is already in Source bone-local axes. The quaternion is reordered
  to x, y, z, w and the location is divided by 0.0254.
- DeadlockRigs turned some right-side rest frames (`mirror.py`). Those bones
  are turned back with `D = C D' C^-1`, where
  `C = R_right^T * mirror(model Y) * R_left * mirror(local X)`.
- Each delta is then composed onto the current VPK bind local.

### Held accessories (`attach`)

Many heroes keep their weapon on a root-parented chain (`root_motion` ->
`weaponPivot` -> `weapon`). In the bind pose it sits at the model origin, and
only the idle clip keys it into the hand. An optional `"attach": {bone: carrier}`
map names those accessories and the bone that carries them: `hand_R` or
`hand_L` (the gripping hand), or `pelvis` for holsters and DeadlockRigs'
`hold_hand: false` heroes. `tools/rig_presets.py convert` derives the map from
the skeleton and the clip's frame-0 positions. Rule (a): `weapon` under a
root-parented `weaponPivot`, with its keyed siblings. Rule (b): other keyed
root props within grip reach of a hand. IK, aim, target and `$` helper bones
are never attached.

In Idle, the runtime keeps each accessory's idle offset from its carrier:
`model[acc] = model[carrier] * offset * edit`. A weapon therefore follows any
arm the user poses. Bind pose stays Valve's raw bind. Hand-parented props
(Abrams' book, Graves' jar) already follow their hand and need no entry.

`tools/rig_presets.py verify` compares the result with the game's own idle clip,
frame 0, from a Source2Viewer glTF export. Haze, Lash, Abrams, the Guardian and
the Amber trooper all match to under 1e-5 in rotation and 3e-4 units in
position. `native/tests/rig_pose_tests.cpp` repeats the check for Haze and Lash,
against their real skeletons and clips.

## Regenerating

These steps read the local game files offline. Deadlock never starts.

```
py -3.12 tools/rig_presets.py convert --rigdata <deadlockrigs>/rigdata \
    --heroes <deadlockrigs>/heroes.json --pak <Deadlock>/game/citadel/pak01_dir.vpk \
    --s2v <Source2Viewer-CLI.exe> --commit <deadlockrigs commit>
py -3.12 tools/rig_presets.py header
```

`header` writes `native/src/dolly_rig_presets_generated.hpp`, the compiled
table the runtime reads. `header --check` (run by the Python tests) fails when
that table no longer matches this file.
