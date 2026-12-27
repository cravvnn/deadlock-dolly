# Replay Mode

[Documentation](README.md) · [Getting started](GETTING_STARTED.md) · [Bone Picker](BONE_PICKER.md) · [Exporting](EXPORTING.md)

**Replay Mode** lets you direct smooth multi-camera cinematics, follow heroes or
projectiles, capture True POV gameplay, layer custom lighting and weather, and
lift match moments straight into Stage — all from any local `.dem` replay.

## Opening a Replay

1. Select a local, extracted `.dem` file on the desktop **Replay** page (sort or
   filter by name/date, or refresh your replay folder) and click **Open replay
   in Dolly**.
2. Dolly uses its clean editing graphics profile and fast replay streaming so
   seeking across the match stays responsive. Local `tv_record` demos work too;
   if a shot starts between recorded packets, Dolly snaps cleanly to the next
   verified packet.
3. **Skip game mods (vanilla assets)** lets you launch without mounted mod
   addons when you want stock game visuals.
4. **Try replay repair...** creates a separate repaired copy if a locally
   recorded replay hits a specific incomplete resource-loading issue, leaving
   the original `.dem` untouched.

## Camera Paths, Track Curves & Editing

### Capture and timing
- Fly to a framing and press **`K`** (default) to capture a camera keyframe.
- **Replay timing** (default): advance or scrub the replay between captures so
  each keyframe records its exact match arrival time.
- **Timed shot**: capture multiple angles at a single paused tick and space them
  by duration.
- **Pause after capture** (on the **Replay** dock): unchecked by default so
  capturing while playing keeps the match rolling; check it to pause on every
  capture or replace.

### Path curve selector (`Track` default)
New shots default to **Track** — a loop-free centripetal rail with monotone
motion that eliminates accidental spline loops or overshoot between unevenly
spaced keyframes. You can switch **Path curve** anytime in the in-game **Camera**
drawer or on the desktop **Camera** page (synced live with Undo support):

| Path curve | Best for |
| --- | --- |
| **Track** *(default)* | Clean, loop-free camera travel without overshooting tight corners or uneven timing |
| **Spline** | Classic Catmull-Rom smooth curves (existing saved shots keep their saved mode) |
| **Smooth** | Eased smooth interpolation between views |
| **Linear** | Straight segments and mechanical moves |

### Replace vs Move here
Dolly separates reframing a camera from changing when it happens:

- **Replace** (`Ctrl+Alt+R` / **Replace selected**): updates **only the camera
  pose** (position, rotation, lens) while keeping that keyframe's original
  timestamp untouched — safe to reframe even when parked at another moment on
  the timeline.
- **Move here** (in-game **Campaths** footer) / **Move & replace** (desktop
  **Camera** page) / **Replace & move here** (Anim diamond right-click menu):
  updates the pose **and** moves the keyframe to the current timeline moment
  while preserving tangents, ease, and attachment settings. Moving earlier than
  the first key automatically shifts the shot's start tick cleanly so no other
  key drifts in the replay.

### Multi-camera cuts & cinematography
- Add multiple independent camera tracks (`Cam A`, `Cam B`, ...) and place
  reusable cut strips on the **Anim** dock to cut cleanly between angles.
- Use **Framing guides** (`Alt+G`), **Look At** target tracking, **Rack Focus**,
  and procedural **Camera Shake** (`Handheld`, `Breath`, `Walk`, `Impact`) from
  the **Camera** drawer.
- **Frozen preview** plays your camera path while keeping the match paused on
  one frame — ideal for bullet-time orbits.
- **Playback speed** (`0.05×`–`4×`) applies immediately to live replay playback
  and your next shot. Use the **Replay** dock's kill/death markers (blue kills,
  red deaths) to jump straight to match highlights, and use **Loop** /
  **Bookmarks** to iterate on a span.

## Follow, True POV HUD, Clean Kill-Feed & Projectile Follow

### Game Follow & True POV
- Open **F8 → Follow** and pick any hero from the **Select a hero** roster to
  follow their aim with adjustable distance, shoulder, height, and **Steady
  crouch / slide** smoothing.
- Press **`F9`** to toggle **True POV** with your remembered hero, and press
  **`F9`** again to return cleanly to Free cam.
- **Per-camera HUD rules** let you choose `No HUD`, `Killfeed only`,
  `Spectator HUD`, or `Full HUD` independently per camera mode, and **True POV
  HUD** offers individual toggles for clean gameplay captures.
- **Clean Kill-Feed** renders Dolly's clean, readable kill-feed overlay and
  bakes it directly into video exports when enabled.
- When you are actively following a hero and open **Export → Capture**, Dolly
  displays a one-click **Switch to Player POV** notice if **Camera source** is
  still set to `Camera path`, so you never accidentally discard your Follow view
  on record.

### Bone Picker & Projectile Follow
- Open **F8 → Bone Picker** to attach a camera to any hero's eyes, bone, or
  weapon with clickable joint markers, **Lock vertical aim**, **Free aim**, and
  **Dead Eyes** (`Hold` or `Ragdoll` with respawn-teleport protection). See the
  [Bone Picker guide](BONE_PICKER.md).
- **Projectile Follow** locks the camera onto live replay projectiles for
  dramatic ability and bullet-follow shots.

## Weather, Lights, Props & Live FX Filter in Replays

Replay Mode shares the same **Scene**, **Weather**, and **Look** tools as Stage
Mode:

- Open **Weather** on the top rail to dial rain, snow, wind, puddles, fog,
  custom skyboxes/HDRIs, and lens rain directly inside a match replay.
- Open **Scene** on the left edge to layer custom props, heroes, volumetric
  plumes, and dynamic or **Hero-Only** lights onto a match.
- Open **Look → Live FX filter** to filter active match ability effects with
  **Ability 1–4** badges and hover-to-blink highlighting.

## Replay → Stage Lift

Want to freeze a teamfight, re-light it, tweak hero poses, or add custom 3D
props and camera choreography? Use **Replay → Stage Lift** (in-game or desktop)
to lift a replay span directly into an editable Stage scene:

- Captures hero transforms, poses, and **death-to-ragdoll handoffs** with full
  angles.
- Captures mid-span **NPCs and ragdolls** across the full entity range.
- Lifts **1:1 stock game ability FX and gunfire tracers** pinned to Stage hero
  bones and muzzles onto the **Anim** timeline (up to 96 Stage FX cues).

Once lifted, continue editing with every tool in [Stage & rigging](STAGE_AND_RIGGING.md),
or chain your Replay and Stage shots together inside a [`.dlyfilm` sequence](EXPORTING.md#multi-shot-dlyfilm-sequences--stitching).
