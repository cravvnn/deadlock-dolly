### Deadlock Dolly v0.9.33-beta

**0.9.33-beta**

- **Instant Native Shader-Loading Notice on Startup.**
  **Before:** the Hideout shader-loading card waited on Deadlock's Panorama prewarm timer before appearing, leaving the screen without status feedback for several seconds after clicking past the welcome screen.
  **After:** the card now renders directly in the native DX11 overlay (`420 × 112` dark card with the familiar icon, `Loading shaders`, replay/stage subtitle, and subtle chalk watermark) the moment Deadlock clears the welcome screen, while collapsing the delayed Panorama duplicate so it never appears twice.

- **Players & NPCs Layer Recording Status (`Finish recording`) Fix.**
  **Before:** during a Players or NPCs isolated matte capture pass, the in-game Export drawer still showed `Record POV` / `Record cinematic` instead of `Finish recording`, `F4` did not trigger stop, and manually stopping mid-pass could leave remaining queued passes running.
  **After:** active player/NPC capture is now reported through native recording status so the Export drawer flips immediately to `Finish recording` with live progress, `F4` stops the capture cleanly, and early manual finish clears remaining queued passes and restores the scene without wedging.

- **Smoother Matched Replay-to-Stage README Demo GIF & Repository Cleanup.**
  **Before:** `assets/dolly-demo.gif` had a slight camera jump entering the Replay orbit, and local development notes were tracked in the repository.
  **After:** `assets/dolly-demo.gif` is recaptured at 18 FPS with pixel-matched Replay and Stage transitions (8.72 MB), and stray local notes are removed from the source tree.
