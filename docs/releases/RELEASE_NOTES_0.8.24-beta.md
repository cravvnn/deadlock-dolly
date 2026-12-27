### Deadlock Dolly v0.8.24-beta

**0.8.24-beta**

- **In-Game & Desktop VPK Voice, Conversation & SFX Studio with Multi-Bus Audio.** *Before:* adding hero dialogue, banter, or ability SFX to a Stage shot meant manually extracting VPK files outside Dolly and mixing them into a single audio track with no ducking or separate stems. *After:* `+ Library → Audio` (and the desktop Voice & Sound Studio) indexes Deadlock's stock VPK voicelines, abilities, weapons, and official offline VO scripts with Character › Partner › Convo browsing and spoken-quote search, while the Anim timeline adds auto-collapsing **Music**, **Voice**, **SFX**, and **Face** lanes with unified smooth waveforms, Solo/Mute controls, FFmpeg sidechain auto-ducking, and separate stem export.

- **Opt-In Rhubarb Phoneme Lip-Sync & 6-DoF Webcam Head/Spine Tracking.** *Before:* audio lip-sync relied on simple amplitude jaw motion, and webcam face capture did not drive head roll, 6-DoF head translation, or spine lean. *After:* Face Capture adds an opt-in local MIT Rhubarb phoneme lip-sync backend with optional transcript guidance alongside 6-DoF head roll/XYZ tracking, spine lean, and a live webcam preview.

- **Portable `.dlypack` Shot Bundler, Tokenized Output Paths & Categorized Saves.** *Before:* sharing a Stage shot with custom audio or assets meant zipping files by hand, exports used fixed output names, and timing sidecars were written by default beside rendered clips. *After:* Dolly adds one-click `.dlypack` shot export/import with SHA-256 verification, allowlisted output path templates (`{demo}`, `{match}`, `{shot}`, `{hero}`, `{tick}`, `{pass}`, `{res}`, `{fps}`, `{date}`, `{take}`), categorized shot saves, and opt-in export timing sidecars (off by default).

- **Debounced Shadow-Light Move Refresh.** *Before:* dragging shadow-casting lights in Stage Mode could repeatedly trigger heavy shadow refreshes on every mouse frame. *After:* shadow-light move refreshes debounce smoothly during drags and run decal-shadow sanity checks so lighting adjustments stay responsive.
