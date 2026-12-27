### Deadlock Dolly v0.7.75-beta

**0.7.75-beta**

- **Support for Deadlock build 6894 (Dec 1 2026 update).** *Before:* opening a replay after the build 6894 Deadlock update stopped with an unsupported game build message. *After:* Dolly launches, follows heroes, and exports color, depth, EXR and player layers on build 6894.

- **Updated cvar unlocker for build 6894.** *Before:* the previous cvar unlocker rejected build 6894's updated server binary at startup. *After:* Dolly ships an updated cvar unlocker matched to build 6894 while keeping support for earlier reviewed builds.
