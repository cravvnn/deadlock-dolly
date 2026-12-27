### Deadlock Dolly v0.7.77-beta

**0.7.77-beta**

- **Support for Deadlock build 6897 (Dec 4 2026 update).** *Before:* opening a replay after the build 6897 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6897.

- **Updated cvar unlocker for build 6897.** *Before:* the previous cvar unlocker rejected build 6897's updated server and Tier0 binaries at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6897 while keeping support for earlier reviewed builds.
