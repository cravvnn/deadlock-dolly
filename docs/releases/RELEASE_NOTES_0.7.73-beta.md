### Deadlock Dolly v0.7.73-beta

**0.7.73-beta**

- **Support for Deadlock build 6890 (Nov 30 2026 update).** *Before:* opening a replay after the build 6890 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6890.

- **Updated cvar unlocker for build 6890.** *Before:* the previous cvar unlocker rejected build 6890's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6890 while keeping support for earlier reviewed builds.
