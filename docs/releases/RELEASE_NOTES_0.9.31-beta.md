### Deadlock Dolly v0.9.31-beta

**0.9.31-beta**

- **Multi-Version ReShade 6.x Support (v6.0–v6.9.1+) & Persistent Custom Effects Folder.**
  **Before:** Dolly hardcoded ReShade API 20 (rejecting older 6.x add-on DLLs like 6.5–6.7 and capping newer 6.9+ builds), rejected custom shader packs with `.fx` files inside subfolders, wrote non-recursive `EffectSearchPaths` / `TextureSearchPaths`, and offered no persistent drop-in folder for user shaders.
  **After:** Dolly updates its vendored ReShade headers to `v6.9.1` (API 21), negotiates `ReShadeRegisterAddon` across API 10–21 so any 64-bit ReShade 6.x full add-on runtime (`v6.0` through `v6.9.1+`) loads and reports its version cleanly, validates DLL architecture/exports before launch, auto-creates a persistent `%APPDATA%\DeadlockDolly\ReShade\Custom\` (`Shaders\` and `Textures\`) folder preserved across updates, wires recursive `\**` search paths so nested shader packs (iMMERSE, AstrayFX, qUINT, Prod80, SweetFX, etc.) compile cleanly on ReShade Reload, and adds **Add FX folder...** and **Custom FX folder** buttons in Settings → ReShade.

- **Faster Out-of-Game Desktop UI Startup & Panel Switching.**
  **Before:** desktop startup built rounded control PNGs pixel-by-pixel in Python (~3.8 s) and switching tabs through `ttk.Notebook` unmapped and remapped whole pages with synchronous backdrop catch-ups and retained-surface repaints (~104 ms per switch).
  **After:** vectorized and cached `rounded_image` PNG generation cuts launch time roughly 2.5–3×, and replacing the tabless `ttk.Notebook` with a lazy offscreen `StackedNotebook` cuts warm tab switches to ~3 ms while keeping DWM surfaces warm and gating backdrop/fade updates to the active tab.

- **Default Capture Keybind (`K`) & Quick Search (`Ctrl+Alt+K`) Swap.**
  **Before:** capturing a camera keyframe defaulted to `Ctrl+Alt+K` while the Scene Quick Search palette defaulted to `K`.
  **After:** new installs and reset defaults bind **Capture camera** to `K` and **Quick search palette** to `Ctrl+Alt+K`; existing users' saved `settings.json` keybinds (including older settings files) are preserved untouched.
