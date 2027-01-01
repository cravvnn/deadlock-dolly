### Deadlock Dolly v0.9.44-beta

**0.9.44-beta**

- **Working Mouse & Keyboard Input on ReShade 6.9.0 and 6.9.1 (All ReShade 6.x Supported).**
  **Before:** ReShade `6.9.0` and `6.9.1` introduced an upstream regression where runtimes created through `ReShadeCreateEffectRuntime` were omitted from ReShade's internal runtime registry, leaving the in-game ReShade menu showing `"No keyboard or mouse input available."` with a frozen cursor even when installed cleanly.
  **After:** Dolly now includes a verified, fail-closed compatibility shim specifically for ReShade `6.9.0` and `6.9.1` that registers and cleans up the runtime cleanly across startup, swapchain resize, and exit while leaving ReShade `6.0` through `6.8.x` and fixed `6.9.2+` builds completely untouched.

- **Zero-Error Bundled Shader Compilation on ReShade 6.9.x.**
  **Before:** the bundled `kMirror.fx` shader failed to compile under ReShade `6.9.x` (`error X3003: redefinition of 'CMath_Med3_FLT1'`) because `shared/cMath.fxh` defined `CMath_Med3_FLT1` twice, triggering ReShade's red shader error banner on startup.
  **After:** removed the duplicate `CMath_Med3_FLT1` definition in `shared/cMath.fxh` so all bundled shaders compile cleanly across ReShade `6.0` through `6.9.1+`.
