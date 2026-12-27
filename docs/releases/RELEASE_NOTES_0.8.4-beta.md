### Deadlock Dolly v0.8.4-beta

**0.8.4-beta**

- **Support for Deadlock build 6899 (Dec 6 2026 update).** *Before:* opening a replay or stage after the build 6899 Deadlock update stopped with an unsupported game build message and disabled Scene Builder light normalization, drop shadows, and face morphs. *After:* Dolly launches, follows heroes, runs Scene Builder with morphs and drop shadows, and exports color, depth, EXR, and player layers on build 6899.

- **Updated cvar unlocker for build 6899.** *Before:* the previous cvar unlocker rejected build 6899's updated `server.dll` at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6899 while keeping support for earlier reviewed builds.
