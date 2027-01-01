### Deadlock Dolly v0.9.43-beta

**0.9.43-beta**

- **Stable Custom Fog & Depth Effects Under Scaled / Upscaled Rendering and Bridges.**
  **Before:** playing with render scale below 100%, FSR1, FSR2, DLSS, or dynamic resolution caused Source 2's depth-upscale pass to trip Dolly's depth validator and flash or drop custom fog, especially near bridges and dynamic props whose late constant buffers could replace the frame's camera projection.
  **After:** Dolly now recognizes Source 2's depth-only fullscreen upscale pass cleanly while matching camera calibration against the world render viewport, preserves verified `PerView` camera constants across late draws, interleaved depth targets, and deferred command lists, and keeps custom fog, weather, Optical DOF, hero relighting, and depth passes rock-solid across native and upscaled rendering.

- **Working Mouse Input & Clear Diagnostics in the ReShade Overlay.**
  **Before:** opening the managed ReShade menu locked ImGui navigation to keyboard-only while Deadlock could keep re-centering or clipping the cursor, and inherited `RESHADE_DISABLE_INPUT_HOOK` environment variables or late SDL3 raw-mouse registration could trigger `"No keyboard or mouse input available."`
  **After:** opening ReShade now hands off mouse input cleanly, blocks Deadlock cursor warps and clips while the ReShade overlay is open, releases boundless look cleanly on switch, strips inherited `RESHADE_DISABLE_INPUT_HOOK` automatically, validates swapchain window ownership, resyncs raw input registrations before opening the menu, and reports ReShade input capture warnings directly in Settings and the Activity Log.

- **In-Game & Desktop Audio Export Controls + Companion Desk Wiring Fixes.**
  **Before:** the in-game Export drawer had no toggles for Replay game audio or reconstructed audio, the desktop Export tab kept both audio checkboxes tucked inside a collapsed disclosure without syncing immediately to the overlay, and several Companion Desk actions (Copy Crash ZIP, Import Mocap, Live Hero Take, Ragdoll Pose Settle, and Camera Rigs) referenced stale internal helper names.
  **After:** **Include game audio** and **Include reconstructed audio** are now front-and-center in both the in-game Export drawer (right above **Record video**) and the desktop Export tab, sync live in both directions, and all Companion Desk actions (including Copy Crash ZIP and Stage Workflows tools) are fully wired end-to-end.
