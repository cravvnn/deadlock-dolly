# Supported camera cvars

[Documentation](README.md) · [Getting started](GETTING_STARTED.md) · [Exporting](EXPORTING.md)

These 7 native Citadel depth-of-field controls support fixed values and animated
tracks in Native mode. Framing (`r_aspectratio`) uses the separate camera
framing curve. The installed game must pass Dolly's module and type checks;
console-only camera variables are not promised to update with every rendered
frame.

| Command | Type | Input range | Curves |
| --- | --- | --- | --- |
| `r_citadel_depthoffield_enable` | boolean | `0` or `1` | Step |
| `r_citadel_depthoffield_focus_distance` | float32 | `0` – `10000` | Step, Linear, Smooth |
| `r_citadel_depthoffield_aperture_diameter` | float32 | `0` – `3` | Step, Linear, Smooth |
| `r_citadel_depthoffield_sensor_size` | float32 | `0.5` – `3` | Step, Linear, Smooth |
| `r_citadel_depthoffield_mode` | integer | `0`, `1`, or `2` | Step |
| `r_citadel_depthoffield_debug` | boolean | `0` or `1` | Step |
| `r_depth_of_field` | boolean | `0` or `1` | Step |

**Framing (`r_aspectratio`):** author it on the camera framing curve from `0.5`
to `4`. It is synchronized with the native camera; do not duplicate it as an
effect track or fixed shot variable.

## Behavior and restore

- All 7 controls are single-component, frame-synchronized native values checked
  against the launched session's exact native type and bounds.
- Stop / restore returns each control to its original value unless you entered
  an explicit restore value on that track.
- **Optical DOF (HDR):** for pre-tonemap cinematic bokeh and live **Hero /
  Target Focus Tracking** without engine DOF limitations, use **Optical DOF
  (HDR)** inside **F8 → Look** (see [Exporting](EXPORTING.md)).
- Legacy `r_dof_override*` range DOF controls were removed in `0.9.30-beta`
  because Deadlock does not ship `slang.dll`. Older `.dolly.json` files still
  open cleanly; legacy range DOF entries are stripped automatically on load.

The machine-readable companion [SUPPORTED_CAMERA_CVARS.json](SUPPORTED_CAMERA_CVARS.json)
lists exact types, component counts, interpolation modes, and native ranges.

## Credits

See [Dolly credits and contributors](https://github.com/cravvnn/deadlock-dolly/blob/main/CREDITS.md)
for the people, projects, and tools behind Dolly.
