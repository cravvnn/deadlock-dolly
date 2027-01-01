### Deadlock Dolly v0.9.45-beta

**0.9.45-beta**

- **Deadlock Build 6968 Support (December 30, 2026 Patch).**
  **Before:** updating Deadlock to Build `6968` (`client.dll`, `server.dll`, and updated Steam depot manifests) blocked launch admission and left Dolly unable to attach its native camera, Follow, replay, confetti, gameplay effects, and volumetric fog hooks on the new patch.
  **After:** updated Dolly's Build `6968` compatibility definitions, Steam depot provenance, volumetric fog profile, and native fast-path pins for both Replay and Stage modes, verified live with Dolly's built-in `tier0.dll` ConVar unhide in direct server mode.

- **Offline-Ready Build Definitions Inside Portable Releases.**
  **Before:** fresh installs or offline launches without a cached `DOLLY_DEFINITIONS.json` beside `Dolly.exe` could not read newly published build definitions until an online refresh completed.
  **After:** Dolly now bundles the latest `definitions.json` inside the portable app as an offline fallback whenever no cached `DOLLY_DEFINITIONS.json` is present yet, while continuing to honor cached refreshes and fail-closed validation.
