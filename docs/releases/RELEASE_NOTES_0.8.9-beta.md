### Deadlock Dolly v0.8.9-beta

**0.8.9-beta**

- **Hotfix: Native Replay & Stage Startup Crash (`_editor_anim_wave_sequence`).** *Before:* launching a replay or stage session in `0.8.8-beta` failed during startup with `'NativeBridge' object has no attribute '_editor_anim_wave_sequence'` when publishing the high-resolution waveform block. *After:* `NativeBridge` initializes `_editor_anim_wave_sequence` alongside all other seqlocked wire counters so replay and stage sessions start cleanly.

- **Defensive Wire Block Publication & End-to-End Waveform Bridge Coverage.** *Before:* `_publish_block` raised `AttributeError` if any optional wire sequence counter was uninitialized, and waveform tests only verified raw `DLYWAV01` packet packing without exercising `NativeBridge.configure_anim_audio`. *After:* `_publish_block` safely defaults missing sequence counters to `0`, and the test suite verifies full `NativeBridge.configure_anim_audio` publication of both `DLYAUD01` and `DLYWAV01` into the shared mapping.
