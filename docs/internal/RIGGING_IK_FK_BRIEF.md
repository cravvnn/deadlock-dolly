# Rigging brief: today's FK, and where IK, foot lock, cloth and clips fit

This brief is for engineers who extend character posing in the Scene Sandbox:
2-bone IK, full-body IK with foot lock, spring and cloth secondary motion, or
playback of the game's own `.vanim_c` clips. It describes what ships on
Deadlock build 6891, the engine facts the posing relies on, the thread rules
that keep it crash-free, and the seams where each extension plugs in. Offsets
are build-specific. Re-check them on every game update; see
[UPDATING.md](UPDATING.md).

Related documents:

- [SCENE_SANDBOX_WIRE.md](SCENE_SANDBOX_WIRE.md): the `DLYRIG01` block,
  actions 169-172, and the ring drag and orbit paths, which use no wire.
- `analysis/scene-sandbox-6883/RIG_RE_NOTES.md`: local reverse-engineering
  notes for the object, skeleton and palette offsets. These notes are not
  shipped.
- `native/include/dolly_rig_pose.hpp`: the pure skeleton, pose and ring API.
  It is the main file to read.

## 1. Architecture today

```
 Rig drawer / viewport rings (ImGui overlay, render thread)
   | release: SceneSandboxRigBone (170) / RigControl (169) / Reset (171) / Preset (172)
   v
 Python editor (dolly/editor_dispatch.py, rig_pose.py) -- sole owner of rig_pose,
   | Undo, merge keys, saved with the shot
   | publication: DLYRIG01 seqlocked block (object_wire.pack_rig)
   v
 native runtime (dolly_scene_sandbox_runtime_win.cpp), game thread tick:
   decode -> Pose per uid -> rig::pose_deltas -> rig::solve_world
   -> write CSceneAnimatableObject bone palette -> grow cull bounds
   -> weapons (attachments) and drop shadow follow
```

### Layers

The pose of one character is built from these layers, from the bottom up:

1. **Bind pose.** The skeleton's `bind_local` CTransforms, read from the
   model.
2. **Base preset.** `Preset::Idle` swaps the bind locals for the first frame of
   the hero's own stand-idle clip. That frame is baked into
   `dolly_rig_presets_generated.hpp` from `assets/rig_presets/idle_poses.json`
   by `tools/rig_presets.py`, which extracts the JSON offline from the game's
   own `pak01_dir.vpk` (see `assets/rig_presets/README.md`). The swap also
   resolves `Attachment`s, which re-parent weapons and books onto the hand
   that carries them.
3. **Quick controls.** 14 named controls (head, spine, arms, elbows, legs,
   knees). `RigMap` spreads each one over the bones that `classify()` found.
4. **Bone overrides.** Sparse `(pitch, yaw, roll)` per bone, keyed by FNV-1a 32
   of the lowercased name OR `0x80000000`. They apply last.

### Main functions

All of these are pure and have no Windows or engine dependency, so CTest can
cover them (`native/tests/rig_pose_tests.cpp`).

- `pose_deltas(skeleton, map, pose)` returns one model-space rotation delta
  per bone.
- `solve_model(skeleton, deltas[, attach], out)` returns model-space
  CTransforms.
- `solve_world(...)` returns world `matrix3x4_t`s (`root * model`).
- `bone_frames(...)` returns the world frame each override turns about. The
  rings use it.
- `posed_bounds` and `contains` cover culling.
- `classify`, `handle_bones` and `pick_dot` serve the bone dots.
  `build_rings`, `pick_ring`, `ring_drag_*` and `ring_value` serve the rings.

### Live preview without the queue

A ring drag sends nothing over the wire until release. The overlay calls
`scene_sandbox_runtime::set_bone_drag_override(uid, key, angles)`. That call
takes `gDragMutex` and bumps a revision. The next game tick copies the
override, and `solve_rig` swaps that one bone's angles into a private copy of
the published pose. Use the same pattern for any interactive tool, such as an
IK target drag: preview natively, commit once.

## 2. Source 2 skeleton facts used

### Model space

Model space is +X forward, +Y left, +Z up. Hero bind poses face +X in an
A-pose.

### Skeleton layout

The skeleton is `ModelSkeletonData_t` at `model+0x130`. It holds `CUtlVector`s
0x18 bytes apart:

| offset | data |
| --- | --- |
| `+0x30` | names |
| `+0x48` | int16 parents |
| `+0x90` | bind positions |
| `+0xA8` | bind quaternions (x, y, z, w) |
| `+0xC0` | bind scales |

Parents always precede children, and `valid_skeleton` enforces that.

### CTransform

A CTransform is 32 bytes (`rig::BoneTransform`): position[3], one uniform
scale, then a quaternion (x, y, z, w). Concatenation follows meshsystem's FK
(`0x3A330`):

```
world.rot = parent.rot * local.rot
world.pos = parent.pos + parent.rot * (parent.scale * local.pos)
world.scale = parent.scale * local.scale
```

Source 2 has no non-uniform bone scale, so do not add one.

### Quaternions

- Quaternions are stored as x, y, z, w.
- Hamilton product. `quat_multiply(a, b)` applies `b` first.
- Always renormalise after composing (`quat_normalize`). The palette writer
  rejects non-finite values.
- Euler convention for overrides: `angles_quat = yaw(Z) * pitch(Y) * roll(X)`.
  Roll applies first, then pitch, then yaw, all about the bind model axes
  carried by the posed parent:

  ```
  local' = inv(bindParentRot) * delta * bindParentRot * local
  ```

  Positive pitch leans forward and positive yaw turns left.
- `bone_frames` gives the world frame of those axes:

  ```
  root * posed[parent] * conj(bind[parent])
  ```

  The ring axes are Yaw = `frame*Z`, Pitch = `frame*Rz(yaw)*Y` and Roll =
  `frame*Rz*Ry*X`, which is exactly what the override math turns about.

### Palette

The bone palette is a `CUtlVector<matrix3x4_t>` with its count at `obj+0xF0`
and data at `obj+0xF8`. Each entry is 0x30 bytes: columns 0-2 are the scaled
axes and column 3 is the translation.

- Write it only when the object vtable is `CSceneAnimatableObject`
  (scenesystem `0x6128F8` on 6889/6891) and the count equals the skeleton's
  bone count.
- After writing, push bounds through scene vtable slot 28
  (`SetSceneObjectBounds`), and only when the posed box escapes the mesh box.

### Bone-name roles

Bones have predictable names: `pelvis`, `spine_0..3`, `neck_0`, `head`,
`clavicle_L`, `arm_upper_L`, `arm_lower_L`, `hand_L`, `leg_upper_L`,
`leg_lower_L`, `ankle_L`, `ball_L`, and the `_R` mirrors.

- `classify_name` maps these names to `Region` and `Role`.
- Helper bones (twist, IK targets, cloth) are hidden except under "Other".
- **IK work should key off `Role`, never off raw names.** Some NPCs and
  staging heroes rename bones.

## 3. Thread rules

These rules are why the feature cannot crash the game. They are not
optional.

1. **Engine objects are touched only on the game thread.** That thread runs
   `scene_sandbox_runtime::tick_on_game_thread()`, which is called from the
   admitted main view in `bridge_win.cpp`. Creating objects, writing the
   palette, setting bounds and deleting objects all happen there. Every engine
   call is SEH-guarded in a helper that owns no C++ objects.
2. **The overlay never calls into the engine.** It runs on the render thread,
   inside Present. It only reads published snapshots
   (`scene_sandbox_runtime::rig_info(uid)`, a `shared_ptr<const RigInfo>`
   swapped atomically) and writes small override structs under `gDragMutex`.
3. **Python owns persistent state.** Native never edits `rig_pose`. A new
   persistent feature (an IK target, a clip time) must be a new action plus a
   DLYRIG01 row kind, or its own block, with Undo in Python.
4. **Never block the game thread.** Use a `try_lock` or `atomic_flag` guard
   (`gLock`), and never wait on the editor. Model loads and parsing run on the
   sandbox worker thread, and only ready handles cross to the game thread.
5. **Fail soft.** Validate sizes and finiteness before writing. On mismatch,
   fall back to the static spawn path or skip the frame. Never write a partial
   palette.
6. **Lifetimes.** Clear every override (`clear_bone_drag_override`) on stop,
   world death and shutdown. A world pointer can die between ticks; check it
   with `world_alive` before touching it.

## 4. Extension points

### 4.1 Two-bone IK (arm or leg reach)

- **Where it runs:** as a new pass between `pose_deltas` and `solve_world`.
  Solve FK once in model space (`solve_model`), run IK on the chain, and write
  the resulting deltas back into the delta vector. Then `solve_world` and every
  downstream consumer (attachments, bounds, shadow, rings) works unchanged.
- **Chain:** `RigMap` already knows the upper, lower and end bone of each limb
  (`arm_upper/arm_lower/hand`, `leg_upper/leg_lower/ankle`) and the measured
  hinge axis it uses for elbows and knees. Use that axis as the bend plane.
  Add a pole vector, a 2D screen-handle target, for the knee or elbow
  direction.
- **Math:** the law of cosines on the two segment lengths taken from bind
  positions. Clamp the reach to `0.999 * (a + b)` to avoid a singular straight
  limb. Express the result as rotation deltas about the carried bind axes, so
  it composes with quick controls and overrides.
- **Wire:** add a target row kind, for example key `0x200 + chain` carrying a
  world or model-space target in value[3]. Bump the abi only if the row
  format changes. Add a `rig::Pose` field and Python `rig_pose` keys with the
  same merge-key pattern (`sandbox:rig:ik:<chain>:<uid>`).
- **Viewport:** reuse the ring drag pattern. Add a target handle and a preview
  override struct like `BoneDragOverride`, and commit once on release.

### 4.2 Full-body IK and foot lock

- **Foot lock:** pin `ankle_L`/`ankle_R` (and `ball_*` for toe contact) to
  world positions captured when the lock is enabled. After the user turns the
  pelvis or bends the spine, re-solve the legs with 4.1 so the feet stay
  planted. The drop shadow already tracks the posed skeleton.
- **Pelvis height:** lower the root along -Z by the reach deficit so straight
  legs never pop. Apply it in the root `BoneTransform` passed to
  `solve_world`, not in `item.position`, so the saved transform stays clean.
- **Full body:** a FABRIK or CCD pass over spine plus limbs, constrained by
  per-joint limits. Seed it from the bone classes, which already carry
  `Side`. Keep it an opt-in pass that emits deltas, so a pose saved without it
  replays identically.

### 4.3 Spring and cloth secondary motion

- **Bones:** Deadlock skeletons carry cloth and jiggle helper bones (coats,
  hair, straps). They are classified as helpers under "Other".
- **Simulation:** run a damped spring per helper chain on the game thread,
  after the main solve. Use a fixed sub-step against `gTicks`, and treat the
  posed parent world frame as the anchor. Write the result as extra deltas and
  re-solve only the affected subtree (`solve_world` is O(bones); 439 bones is
  cheap).
- **Determinism:** a pose is a still, so settle the spring to rest for stills.
  A playing shot needs per-tick state stored natively, keyed by uid and
  cleared on every pose publication or reset.
- **Budget:** the tick is shared with reconcile. Bound the iterations, skip
  the pass when nothing moved, and never allocate per tick in steady state.

### 4.4 `.vanim_c` clip player

- **Existing use:** the idle preset already proves the frame format. It is one
  clip frame stored as absolute bone-local transforms, prepared offline by
  `tools/rig_presets.py`, and the runtime only swaps the bind locals for it.
  A clip player produces the same thing per frame.
- **Live playback:** load the clip's compressed segments on the sandbox worker
  thread, never on the game thread. Decode a frame at `t` into bind-local
  CTransforms and hand the frame to the game thread as a `shared_ptr` snapshot.
  Use it as the base layer in place of `state.idle`, so quick controls,
  overrides and IK still compose on top.
- **Time:** drive `t` from the replay tick (paused: a scrub value in
  `rig::Pose`; playing: `tick / tick_rate`). Keep it in Python so it saves with
  the shot. Add a new row kind (clip id + time) to DLYRIG01.
- **Attachments:** re-derive attachments from the clip frame
  (`resolve_attachments` on the decoded skeleton) so weapons stay in hand.
- **Licensing:** decode clips only from the user's own local `pak01_dir.vpk`
  at run time, and never ship game animation data. Any third-party pose data,
  like the idle table, needs recorded permission and a `CREDITS.md` entry.

## 5. Checklist for any rigging change

- Pure math goes in `dolly_rig_pose.{hpp,cpp}` with CTest coverage in
  `rig_pose_tests.cpp`, including a check against `solve_model` for every new
  frame or axis claim.
- UI flows go in `native/tests/rail_regressions.hpp` (`rig_tab_regressions`).
  Write WARP captures for review.
- Python owns the persistent state, with Undo and merge keys
  (`tests/test_rig_pose.py`).
- Do a live proof on the current build. Afterwards confirm that no Deadlock or
  Dolly process remains and that `gameinfo.gi` is byte-identical.
- Update `SCENE_SANDBOX_WIRE.md` for any wire change, and `FORMAL_COVERAGE.json`
  for new files and exports.
