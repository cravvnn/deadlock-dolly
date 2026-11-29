# Security Policy

## Reporting a Vulnerability

Please report security vulnerabilities privately through GitHub's
[Private Vulnerability Reporting](https://github.com/cravvnn/deadlock-dolly/security/advisories/new)
form instead of opening a public issue.

When reporting, please include:

- The Deadlock Dolly version and Windows build.
- Steps to reproduce or a minimal proof of concept.
- The affected component (desktop editor, updater, native bridge, or CI/packaging).

We aim to acknowledge reports within 72 hours and coordinate a fix before public disclosure.

## Supported Versions

Security fixes are released on the latest version published on
[GitHub Releases](https://github.com/cravvnn/deadlock-dolly/releases).

## Security Model & Build Integrity

- **Offline replay scope:** Deadlock Dolly is a camera, scene, and video-export tool
  for offline Deadlock replay playback only. Its native camera bridge (`DollyNative.dll`)
  is loaded only into a replay session launched locally with `-insecure` and is never
  intended for live matches or online servers.
- **Reversible game configuration:** Temporary session mounts in `gameinfo.gi` are
  journaled and backed up before launch so the original game configuration is restored
  automatically on exit or through **File > Recover** / `Recover_Game_Config.bat`.
- **No telemetry:** Deadlock Dolly runs locally and collects no analytics or personal
  data. Network access is limited to checking GitHub Releases and the published
  build-definitions file when you check for updates or enable automatic update checks.
- **Source-built releases & signing scope:** Official Windows builds are compiled from
  public source in [`.github/workflows/windows.yml`](.github/workflows/windows.yml)
  with SHA-256 verification (`SHA256SUMS.txt`). Code signing applies strictly to
  first-party Deadlock Dolly binaries built from this repository (see
  [Code Signing Policy](README.md#code-signing-policy)); third-party components under
  `third_party/` (such as LGPL FFmpeg and `cvar_unlocker`) are verified against pinned
  SHA-256 digests and excluded from first-party signing.
