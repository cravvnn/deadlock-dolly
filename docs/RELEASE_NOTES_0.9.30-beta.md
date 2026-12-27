### Deadlock Dolly v0.9.30-beta

**0.9.30-beta**

- **Remove Legacy Valve Range DOF (`r_dof_override*` / `slang.dll`) & Rebalance In-Game Look Panel.**
  **Before:** the in-game Look drawer opened with a crowded 4×5 grid led by Valve's legacy **Depth of field** (`r_dof_override*`) section—which relied on Deadlock's unshipped `slang.dll` shader compiler—and desktop Look and Settings carried `+ Range DOF` and `Check Native DOF support`.
  **After:** legacy range DOF and its `slang.dll` preflight are removed across native, Python runtime, and desktop UI while keeping **Citadel DOF** and **Optical DOF (HDR)** intact (and silently stripping legacy `r_dof_override*` entries when opening older `.dolly.json` files). The Replay Look drawer now opens in a compact, balanced 4×4 layout (`Citadel DOF`, `Optical DOF (HDR)`, `Lens & grain`, `Debug view` on the left; `Particles`, `Scene appearance`, `Live FX filter`, `Color & film` on the right), trimming 65 px collapsed and 114 px expanded above the timeline while keeping `Optical DOF (HDR)`, `Lens & grain`, and `Color & film` visible side by side.

- **Live Hero & Target Focus Tracking Directly Inside Optical DOF (HDR).**
  **Before:** Optical DOF's `Link Rack Focus` had no focus-target picker of its own (forcing users into Citadel DOF, which stayed greyed out while Optical DOF suppressed engine DOF) and only updated rack focus during Play cinematic rather than live editing.
  **After:** **Optical DOF (HDR)** now includes the Kara **Focus target** dropdown (all Replay heroes and Stage characters/props), 3D viewport **Pick** button, `Head / Chest / Pelvis / Origin` anchor pills, **Focus offset**, **Pull smoothing**, and live tracked distance readout (`in (track)` / `f/X.X · Track` badge), tracking the selected target live every frame across free-cam, Follow, Bone, Spectator, Stage editing, and Play cinematic / export.
