### Deadlock Dolly v0.8.17-beta

**0.8.17-beta**

- **Support for Deadlock build 6905 (Dec 10 2026 seasonal snow update).** *Before:* opening a replay or stage after the build 6905 Deadlock update stopped with an unsupported game build message and disabled Fast Replay Stream, movie audio, gameplay effects filtering, particles, and Scene Builder light normalization, drop shadows, bodygroups, and face morphs. *After:* Dolly launches, seeks via Fast Replay Stream, follows heroes, runs Scene Builder with morphs, bodygroups, and drop shadows, and exports color, depth, EXR, audio, and player layers on build 6905.

- **Updated cvar unlocker and stock editing config for build 6905.** *Before:* the previous cvar unlocker rejected build 6905's updated `server.dll`, and the bundled editing `gameinfo.gi` and video-default provenance predated build 6905. *After:* Dolly ships an updated cvar unlocker matched to build 6905's `server.dll` and unchanged `tier0.dll`, plus updated `gameinfo.gi` and stock provenance while preserving support for earlier reviewed builds.
