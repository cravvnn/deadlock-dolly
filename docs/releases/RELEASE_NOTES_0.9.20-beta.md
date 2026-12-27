### Deadlock Dolly v0.9.20-beta

**0.9.20-beta**

- **Deadlock Build 6959 (`Dec 24 2026`) Support & Rebuilt Bundled CVar Unlocker.**
  **Before:** Deadlock's December 24 build `6959` (`SourceRevision` `11367892`, Steam `BuildID` `27660441`) updated `client.dll`, `server.dll` (`CCitadelGameConfiguration` secondary vtable `0x2d1ab68`), and Steam depots `1422451`/`1422452`/`1422456`, blocking editing launches and rejecting the previous `6954` unlocker binary.
  **After:** all reviewed build `6959` `client.dll` contracts, Follow anchors (`0x28df790`), gameplay effects, Scene Sandbox normalizers, confetti tables, fog volumes, and Steam depot provenance (`59/64` reviewed depots) are synced alongside a rebuilt static-CRT bundled cvar unlocker (`server.dll`), while unchanged `engine2.dll`, `tier0.dll`, `soundsystem.dll`, stock configs, and Panorama UI remain live-verified across Stage Midtown and Fast Replay.

- **Lighter Windows Bundle (~66 MiB Smaller ZIP), Smoother Optical DOF Bokeh & Escape/Console Visibility.**
  **Before:** the Windows package bundled a duplicate `imageio_ffmpeg` binary and the full `scipy`/OpenBLAS stack alongside Dolly's pinned FFmpeg, multi-pass Optical DOF showed circular dot-grid patterns on bright specular lights, and enabling Optical DOF blurred Deadlock's Escape Exit menu and F7 console.
  **After:** replacing two `scipy.signal` calls with pure NumPy and dropping `imageio_ffmpeg`/`scipy` from packaging trims ~66 MiB from the Windows ZIP (~167 MiB on disk) with zero feature loss, Optical DOF uses smooth jittered bokeh reconstruction (`5.264` down to `0.390` edge gradient), and Optical DOF/Post-FX automatically step aside whenever Deadlock's Escape menu or F7 console is open.

- **Players Edge Anti-Aliasing, Winter Snow Guard, Shadowless Clean World Plate & NPCs Isolation.**
  **Before:** isolated `Players` layer cutouts showed aliased silhouette stair-stepping and captured seasonal winter snow particles, `World` clean plates retained dynamic character shadows, and neutral creeps/troopers lacked their own isolation pass.
  **After:** `Players` adds linear RGBA16F morphological edge anti-aliasing and suppresses winter snow (`r_citadel_snow 0`) automatically during Players/NPCs passes, `World` adds **Hide dynamic shadows**, and Export adds a dedicated **NPCs** isolation layer.

- **Replay Weather Pill, Replay Live FX Filter, Follow Polish, Kara Drag Fixes & Compact First-Run Defaults.**
  **Before:** Replay hid the **Weather** pill and lacked native **Live FX filter** access, Follow's hero picker showed truncated `...` text and bobbed vertically on crouch/slide, dragging sections into lower Column 1 space or onto closed pills could fail, and fresh downloads opened every drawer section expanded.
  **After:** **Weather** returns to the Replay top rail (migrating existing layouts cleanly), **Live FX filter** moves into Replay -> **Look** with VPK **Ability 1-4** badges/filters and hover-to-blink, Follow adds **Steady crouch / slide** and a clean `Select a hero` picker, Kara section drag works cleanly across Column 1 empty space and closed pills, and fresh installs start with compact collapsed sections while preserving existing users' saved layouts across updates.
