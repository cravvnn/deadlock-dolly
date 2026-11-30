### Deadlock Dolly v0.7.72-beta

**0.7.72-beta**

- **Support for Deadlock build 6889 (Nov 29 2026 update).** *Before:* opening a replay after the build 6889 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6889.

- **Updated cvar unlocker for build 6889.** *Before:* the previous cvar unlocker rejected build 6889's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6889 while keeping support for earlier reviewed builds.
