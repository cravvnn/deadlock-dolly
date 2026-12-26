### Deadlock Dolly v0.9.26-beta

**0.9.26-beta**

- **Zero-Dependency Clean Screenshots, 4K–16K Tiled Stills & True-Lens Optical Stills.**
  **Before:** clicking **Screenshot** or capturing **4K / 8K / 16K Tiled Stills** and **True-Lens Optical Stills** crashed in the packaged Windows app with `ModuleNotFoundError: No module named 'PIL'` (leaving empty output folders behind) and could abort mid-tile on high-FPS paused scenes if FFmpeg cold-start triggered real-time frame-drop protection.
  **After:** tile and clean screenshot decoding runs directly on NumPy + FFmpeg PPM pipes with zero Pillow dependency, uses deterministic fixed-step backpressure so tiles never drop frames, and cleans up empty output folders if a capture is cancelled or fails.

- **Render Queue Playable-Shot Validation & Startup Race Fix.**
  **Before:** **+ Add current shot** allowed queuing shots without a valid playable camera path (failing immediately after 0 frames), and `RecordingSession` could misread the initial `"recording"` state as finished playback before the replay began rolling.
  **After:** **+ Add current shot** validates that the active shot has at least 2 keyframes and a non-zero duration with a clear error message, and `RecordingSession` waits for actual playback start (`playing_now=True`) and verifies the final encoder state before marking a queued item complete.
