### Deadlock Dolly v0.9.27-beta

**0.9.27-beta**

- **Faster Multi-Pass OpenEXR, 8-Thread Native EXR Writing & Wind Fluid Rewinds.**
  **Before:** assembling multi-pass OpenEXR sequences decompressed and recompressed every frame in Python, native EXR encoding ran single-threaded, and scrubbing backward or looping weather wind shots replayed up to 7,200 fluid steps from scratch.
  **After:** matching multi-pass OpenEXR assembly streams validated compressed chunks directly (hundreds of times faster with byte-identical output), native EXR writing parallelizes scanline chunks across up to 8 threads with SSE2 ZIP16 encoding, and `WindFluidSolverDX11` restores backward scrubs from a 16-slot GPU checkpoint ring.

- **Lower DX11 Viewport Overhead Across HDR Tap, Optical DOF & Hero Isolation.**
  **Before:** per-draw COM queries, repeated pixel-shader SRV scans, and linear `ProducerTable` lookups added CPU/DX11 overhead whenever Optical DOF, HDR/AOV taps, or Hero-Only Isolation Lights were active.
  **After:** DX11 hooks use lock-free atomics, a 64-bit SRV bitmask, SSE2 float16 HDR proof analysis, and open-addressed hash tables for player/producer tracking, cutting hook and scene-tracker overhead 4x–10x while keeping bit-exact output.

- **Faster Replay Track Extraction, Fast Replay Seeks, Demo Startup & VPK Browsing.**
  **Before:** extracting replay hero tracks scanned `.dem` files single-threaded across all 8,192 entity slots, reading demo metadata scanned full files, multi-CVAR startup/profile queries ran serially, and VPK catalogs rebuilt paths on every open.
  **After:** `DollyReplayTracks` decodes DEM segments in parallel (~65x faster), `DollyReplayServer` cuts `Live.Seek` allocations 4x and speeds `Live.Snapshot` 10x, demo tick metadata reads in O(1), console queries batch into single roundtrips, and VPK model/sound browsers plus particle thumbnails load and search in milliseconds.

- **Smoother 50 Hz Stage Editing, Faster USD Exports & Snappier Stage Collab.**
  **Before:** idle 50 Hz editor ticks re-validated full projects and probed disk repeatedly, dragging objects triggered uncoalesced SHM/Undo churn, dense multi-hero Stage USD exports ran quadratic keyframe lookups, and Stage Collab edits sent extra socket writes and full-state deepcopies.
  **After:** idle ticks skip unchanged SHM blocks, drag bursts coalesce cleanly, Stage USD export sweeps keyframes in linear time with precomputed quaternion slerps (~9x faster), and Stage Collab adds `TCP_NODELAY`, coalesced frames, dead-socket heartbeat abort, and O(1) Undo rebase checks.
