### Deadlock Dolly v0.7.74-beta

**0.7.74-beta**

- **Support for Deadlock build 6891 (Nov 30 2026 update).** *Before:* opening a replay after the build 6891 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6891.

- **Updated cvar unlocker for build 6891.** *Before:* the previous cvar unlocker rejected build 6891's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6891 while keeping support for earlier reviewed builds.
