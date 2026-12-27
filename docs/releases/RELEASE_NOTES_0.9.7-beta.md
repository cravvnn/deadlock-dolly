### Deadlock Dolly v0.9.7-beta

**0.9.7-beta**

- **Retired Legacy Overlay & Disabled Picker Codepaths.** *Before:* Dolly still carried pre-Kara curve/bone-picker branches, a retired test-only legacy studio layout, and disabled object-picker, prop-probe, and depth-normal modules alongside the active Kara overlay and Stage sandbox. *After:* those dead legacy surfaces are removed while keeping every active Replay, Curves, Anim, Follow, Stage, Audio, Video/EXR, ReShade, and Blender feature intact (cutting 34,500+ lines across native C++, Python, HLSL, and Go).

- **Unified Overlay Drawers, Curve Canvas, Anim Timeline & Scene Sandbox Helpers.** *Before:* Kara rail drawers, curve canvases and lanes, Anim FX browsers, gizmo drag paths, VPK KV3/LZ4 thumbnail decoders, and Stage world teardown duplicated overlapping implementations across separate codepaths. *After:* each subsystem shares a single unified implementation with identical behavior, verified across all 87 native MSVC tests, 13 Go replay packages, 131 Python test modules, 118 TLA+ models, and live Deadlock build `6916` smoke and export testing.

- **Streamlined Desktop UI, Blender Export & Schema Version Dispatch.** *Before:* desktop dialogs, Win32 layering helpers, editor event dispatch, cached native publication, Blender shader/rig export passes, and saved shot schema loaders (v1–v26) repeated large per-case boilerplate blocks. *After:* schema loading, event dispatch, and shared UI/Blender helpers are consolidated into table-driven routines while preserving full compatibility with saved v2–v26 projects and existing wire ABIs.
