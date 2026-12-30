### Deadlock Dolly v0.9.36-beta

**0.9.36-beta**

- **Fixed Missing & Silent Audio in Fixed-Step Replays, 4× Motion Blur, Reconstructed Audio & Render Queue.**
  **Before:** recording a slow fixed-step Replay take while unfocused could mute Deadlock (`snd_mute_losefocus 1`) and capture silence, `4×` motion blur at `960 Hz` could drop audio on quantized sub-frame timestamps, checking **Include reconstructed audio** could abort MP4 audio muxing if any single sound failed extraction (with error popups hidden while the in-game overlay was active), and **Render Queue** exports dropped audio completely.
  **After:** Replay fixed-step exports now keep audio unmuted while unfocused and restore your setting afterward, `4×` motion-blur sub-frames stay locked to `movie_frame`, game audio always muxes into the MP4 before optional reconstruction runs (with failed assets skipped cleanly and recording errors surfaced), and **Render Queue** exports capture and mux audio with container-matched `.mp4`/`.mkv` outputs.

- **Higher In-Game FPS & Lower Native GPU/CPU Overhead.**
  **Before:** the overlay's 1-slot frame fence drained the GPU pipeline on every Present, Hero Isolation Lights ran up to 14 blocking GPU readbacks per frame, EXR exports spawned fresh OS threads and compressors per frame, `player_capture` reserved 71 MB of static memory even when unused, idle heroes re-solved full rigs every cloth tick, and background workers re-copied unchanged shared-memory payloads at 200 Hz.
  **After:** pipelined 2-slot `DONOTFLUSH` fencing, GPU `BuildViewCS` Hero Relight, GPU cut-thumbnail downsampling, persistent EXR worker/compressor pooling, lazy event allocation, bulk entity chunk reads, cached DLL hashes, and decoupled idle cloth ticks cut GPU stalls, CPU spin, and memory footprint substantially across Replay and Stage sessions.

- **Faster Camera Evaluation, Timeline Editing, Undo History & Desktop UI.**
  **Before:** live playback and slider drags repeatedly validated and deep-copied the entire project, timeline batch operations scaled quadratically, desktop polling re-checked ReShade files on every tick and rebuilt all 200 Scene catalog tiles on hover, and desktop Scene sandbox edits silently dropped camera state.
  **After:** compiled camera/cvar evaluators, copy-on-write edits and structural-sharing undo history, `O(K log K)` batch timeline capture, header-only playhead writes, TTL-cached ReShade checks, in-place Scene tile hover updates, and version-cached Collab digests make editing, scrubbing, and playback dramatically lighter and more responsive.

- **Faster Blender, EXR, Matting, Audio DSP, VPK & Fast Replay Streaming.**
  **Before:** Blender bake parsing, world frustum culling, Players edge anti-aliasing, Stage SFX mixing, beat/lip-sync analysis, VPK lookups, and Fast Replay indexing/seeking spent heavy CPU and memory in scalar loops and per-packet allocations.
  **After:** zero-copy NumPy bake views, vectorized glTF culling and audio DSP, bit-exact sparse binary16 edge anti-aliasing, persistent EXR codec workers, VPK extension-span indexing, and 128-bit inline Go replay decoding with deduplicated baselines cut export times, seek spikes, and replay memory across the board.
