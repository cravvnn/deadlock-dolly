### Deadlock Dolly v0.7.71-beta

**0.7.71-beta**

- **Locally compiled launcher bootloader, trimmed runtime modules, and clearer antivirus update guidance.** *Before:* `Dolly.exe` and `DollyApp.exe` used PyInstaller's stock prebuilt bootloader, bundled unused stdlib/packaging modules, and showed a raw `[Errno 22] Invalid argument` error when Windows Security blocked an executable during self-update. *After:* Windows builds use a locally compiled MSVC bootloader with `--noupx`, exclude unused stdlib/packaging modules, and explain how to recover when antivirus blocks an update file.

- **Updated `github.com/klauspost/compress` to v1.18.7 in `DollyReplayTracks.exe` (CVE-2026-63209).** *Before:* the replay-tracks helper pulled in `klauspost/compress` v1.18.6 indirectly through `s2replay` (flagged by Dependabot alert #2, though the vulnerable S2 dictionary encoder path was not called). *After:* `DollyReplayTracks.exe` is built against v1.18.7 with updated module checksums and third-party notices.
