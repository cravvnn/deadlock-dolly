### Deadlock Dolly v0.7.76-beta

**0.7.76-beta**

- **Support for Deadlock build 6895 (Dec 1 2026 update).** *Before:* opening a replay after the build 6895 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6895.

- **Updated cvar unlocker for build 6895.** *Before:* the previous cvar unlocker rejected build 6895's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6895 while keeping support for earlier reviewed builds.
