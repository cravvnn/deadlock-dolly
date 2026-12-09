# Local Replay Server — Phase 0: Transport Gate & Real-Demo Encoder Audit

Branch: `spike/local-replay-server` · Date: 2026-12-08 · Status: **Phase 0 complete. Decision: GO on Option A2-Demo (stream-backed `IDemoBuffer`), with a Phase 1 validation gate.**

Everything here comes from read-only static analysis of the installed binaries and from read-only parsing of one completed replay. Nothing in this phase launched `deadlock.exe` or Steam, and no `.dem` file was modified. The throwaway probes (an instrumented copy of `s2replay` and the Python PE/disassembly helpers) ran from `%TEMP%` and have been deleted.

---

## 0. Executive summary

| Question | Answer |
|---|---|
| What does Deadlock's `connect` ride on? | **SteamNetworkingSockets only.** `networksystem.dll` imports `SteamNetworkingSockets_LibV12`, `SteamGameServerNetworkingSockets_LibV12`, `SteamNetworkingUtils_LibV4` and `SteamDatagram*`. From `WS2_32` it imports only `WSAStartup`, `WSACleanup` and `gethostname`, so it does no raw UDP I/O of its own. Address kinds are direct UDP, SDR and in-process `loopback:%d` (using `CreateSocketPair`). |
| Is certificate auth the blocker for A1? | **No.** At `networksystem+0xf628f` the client unconditionally sets SteamNetworkingSockets config `52` (`IPLocalHost_AllowWithoutAuth`) to `2`. A localhost peer without a signed certificate is therefore accepted. What blocks A1 is the size of the protocol surface (Section 2.1). |
| Where do demo packets enter the engine? | `CDemoPlayer` (vtable `engine2+0x4d8e88`) embeds a `CDemoFile` at `+0x20`. That `CDemoFile` owns an **`IDemoBuffer*` at `+0x28`, which is `CDemoPlayer+0x48`**. Every header, command, tick, size and payload byte is read through virtual slots `{2,3,5,7,8,10,12}` of that buffer. `CDemoPlayer::InternalReadPacket` (`0x2b240`) and `CDemoFile::ReadMessage` (`0x1fe6c0`) read nothing else. |
| Does `CDemoPlayer` cap at `playback_ticks` or EOF? | It does not cap against `playback_ticks`. The only tick cap is `[player+0x224]` (the `timedemo_end` end-tick, default `-1`), which leads to `"disconnect demo reached end tick"` at `0x2c38e`. Playback ends when the buffer read fails or on `DEM_Stop`, which gives `"Demo %s finished"` at `0x2c51d`. The buffer's size (slot 8) is read by the header reader and the message reader, so a stream buffer that reports `INT_MAX` never reaches EOF. |
| Recommendation | **A2-Demo, implemented as a data-only swap of the `IDemoBuffer*` pointer.** It needs no code patches and no trampolines: one pointer write and one restore. Dolly owns the buffer object, which has a 15-slot vtable and serves a live record stream from `DollyReplayServer.exe` over shared memory. |
| Real demo `143834373.dem` | 313,784,342 B. Demo header `build_num=10932`; recorded by server build 6868 (`citadel_v6868`); installed client is 6899. 64 Hz (`0.015625`). **104,576 ticks, 1,634.0 s (27:14)**. 28 `DEM_FullPacket` records, spaced exactly every **3,840 ticks (60 s)**. Peak **2,808 live entities**. 894 classes, 931 serializers, 2,089 distinct fields. |
| Full-scan speed (Ryzen 9 7900X, warm page cache) | Container only (read + snappy): **0.10 s**. Stock `s2replay` `NextMessage` walk: **15.6 s**. Instrumented census probe: 16–25 s. Parallelizing over the 28 FullPacket segments should give a projected **~1–1.5 s** index build. |
| RAM (full match) | Naive full snapshots: ~340 MB at 64-tick spacing, ~170 MB at 128-tick. Structurally shared keyframes, which re-encode only the entities that changed: **72 MB at 64-tick, 38 MB at 128-tick**. Adding raw wire deltas (150 MB) and event tracks (~45 MB) gives **~270 MB at 64-tick or ~235 MB at 128-tick**. Halving the delta share with a snappy cache makes it ~190 MB / ~155 MB. |
| Time rebasing | Serializers expose **217 `GameTime_t`-typed fields** (122 updated in this match, 887,531 delta updates) and **5 `GameTick_t`-typed fields**. Both are typed cleanly in the `FlattenedSerializer`. About 10 untyped tick/time fields need an explicit list, `m_nTickBase` among them (1.67 M updates), alongside message-level tick and time fields. |
| Particles | 434,970 `UM_ParticleManager` messages; 98,042 creates using 322 distinct systems. **Particle indices are monotonic and never reused while live.** At most 1,443 controlled particles are live at once; at most 743 fire-and-forget creates fall in any trailing 5 s window. |

---

## 1. Binary identities (read-only)

| Module | SHA-256 | PE timestamp | SizeOfImage | Notes |
|---|---|---|---|---|
| `game/bin/win64/engine2.dll` | `b229deb4240fe5cf5ea5a21fc00e462b9a848bf0c7052e078c9a2bf9f4ce6b9b` | `0x6b137a9c` | `0x906000` | Same hash as the `engine` block of `native/profiles/deadlock-2026-12-06-6899-complete.json`. |
| `game/bin/win64/networksystem.dll` | `b0993588313e61a693b91dc72f125f555cd9a8ff62712e990358ab983915e2ed` | `0x6b1379ec` | `0x2c4000` | Not in any profile yet. |
| `game/bin/win64/steamnetworkingsockets.dll` | `ce0651d00c311606c7936fa730149d2b7e25557430ef5c3291eed47dfdcf0736` | — | — | Steam-shipped; dated Sep 29. |
| `game/citadel/bin/win64/client.dll` | `79958cfe648bf4d5babdc6edcbc43a222e44b70a0c62824b0f5e4635d06daa87` | — | — | Matches `camera_signature.client_sha256` in the 6899 profile. |

`steam.inf` reports `ClientVersion=6899`, `SourceRevision=11312395` and `VersionDate=Dec 06 2026`.

The RTTI-resolved vtables below match the existing profile and `bridge_win.cpp` (`kEngine6866Layout`):

| Class | Vtable RVA | Slots | Profile key |
|---|---|---|---|
| `CDemoPlayer` (IDemoPlayer primary) | `0x4d8e88` | 42 | `demo_player_vtable` ✔ |
| `CDemoPlayer` (secondary base, offset 8) | `0x4d8e78` | 1 | — |
| `CDemoFile` (IDemoStream) | `0x4d8fe0` | 9 | `demo_file_vtable` ✔ |
| `IDemoStream` (pure base) | `0x4d46a0` | 9 | — |
| `CDemoStreamHttp` (IDemoStream, playcast) | `0x4fbab8` | 9 | new |
| `CBroadcastPlayer` (IDemoPlayer) | `0x4fab60` | 43 | new |
| `CDiskDemoBuffer` (IDemoBuffer) | `0x526eb8` | 15 | **new — required for A2** |
| `CRealMemoryDemoBuffer` (IDemoBuffer) | `0x526f38` | 15 | **new — required for A2** |
| `CNetworkGameClient` | `0x4de550` | 145 | — |
| `CNetworkGameClientBase` | `0x4e57e0` | 145 | — |

Globals already in the profile: `demo_player_pointer 0x5b9430` and `demo_player_default_object 0x631ef8`. The known accessors are also confirmed. `CDemoPlayer` slot 1 (`0x24290`) is `lea rax,[rcx+0x20]; ret`, which is how we know the `CDemoFile` is embedded at `+0x20`.

---

## 2. Part 1 — Transport gate

### 2.1 Option A1: hidden localhost `connect 127.0.0.1:<port>` to a Go game server

**Transport layer (evidence):**

- `networksystem.dll` imports from `steamnetworkingsockets.dll`: `SteamNetworkingSockets_LibV12`, `SteamGameServerNetworkingSockets_LibV12`, `SteamNetworkingUtils_LibV4`, `SteamNetworkingMessages_LibV2`, `SteamDatagramClient_Init`, `SteamDatagramClient_InitSteam_InternalV1`, `SteamDatagramServer_Init`, `SteamDatagramServer_InitSteam_InternalV1`, `SteamDatagram_SetUniverse`, `SteamDatagram_SetAppID` and `SteamDatagram_Internal_SteamAPIKludge`. From `WS2_32` it takes only `WSAStartup`, `WSACleanup` and `gethostname`, so it makes **no `sendto` or `recvfrom` calls**.
- `CNetworkSystem::InitSteamNetworking` (chunk `0xf5e7a`) stores the interface pointers in globals:
  - `g_pSteamNetworkingSockets` is written to `0x2a57a0` (at `0xf6189`).
  - `g_pSteamNetworkingUtils` is written to `0x2a5760` (at `0xf60e8`).
- The connection-stats printer (`0xfc95a`/`0xfc972`) distinguishes `"Direct UDP connect"`, `"SDR connect"` and in-process `"loopback:%d"` addresses. The loopback pair is created with `ISteamNetworkingSockets::CreateSocketPair` (vtable `+0x98`, called at `0xfad44`). The `engine2` convar `cl_usesocketsforloopback` (registered at `0x1255d`) selects between in-process loopback and a real 127.0.0.1 socket.
- `engine2.dll`'s own `WS2_32` imports (`socket/bind/listen/accept/connect/send/recv/select`) are TCP primitives for console/tool pipes. One example is `"-concommandpipe requires -insecure"` at `0x1bc796`. They are not the game transport.

**Authentication (evidence):**

- `InitSteamNetworking` calls `ISteamNetworkingUtils` vtable `+0x80`. The call has `SetConfigValue`'s five-argument shape: `edx=eValue`, `r8d=1` (global scope), `r9=0`, type `Int32`, and a pointer to the value.
  - `0xf6279`: `eValue=0x17` (23, `IP_AllowWithoutAuth`) is set to `1`, conditionally. The guard is a startup flag plus a hashed command-line switch (`0xc8f0ffbc`), and the log string is `"Allowing IP connections without auth"`.
  - `0xf62a3`: **`eValue=0x34` (52, `IPLocalHost_AllowWithoutAuth`) is set to `2` unconditionally.** In SteamNetworkingSockets, 2 means "allow, don't even warn".
  - `0xf62dd`: `eValue=0x3b` (59) is set to `1`.
  - `InitGameServer` (`0xf66e2`/`0xf6720`/`0xf675e`) repeats all three for the server interface.
- Encryption stays mandatory. Config 34 (`Unencrypted`) is never set, so a Go peer still has to run the SteamNetworkingSockets session handshake (Curve25519 key exchange, AES-GCM data) even though certificates are waived.
- Once SteamNetworkingSockets connects, the game layer runs `connectionless_netmessages.proto`. Its serialized descriptor is embedded in `engine2` at `0x503460`:
  - `C2S_CONNECT_Message{host_version, auth_protocol, challenge_number, reservation_cookie, low_violence, encrypted_password, splitplayers, auth_steam, challenge_context, localhost_same_process_check}`
  - `C2S_CONNECTION_Message{addon_name, localhost_same_process_check}`
  - `C2S_CONNECT_SameProcessCheck{localhost_process_id, key}`
  - Client-side strings: `"SendConnectPacket"`, `"Invalid S2C_CONNECTION packet: %s"` (at `0x54dac`), `"Unexpected authentication protocol %i!"`, `"Invalid Steam key size"`, `"Failed to connect to %s. (%d) %s"`.
  - Server-side checks that a Go server would replace, not satisfy: `"Invalid challenge packet."` and `"Secure host does not allow insecure connection."` (`0x56ad8`), plus `sv_steamauth_ignore_localhost` (`0xa690`), whose help text is "Ignore VAC and auth errors for client connected via localhost address or in-engine loopback".

**What a Go A1 server would have to implement:**

1. The SteamNetworkingSockets UDP protocol: challenge and connect request/OK, crypto handshake, reliable/unreliable segments, acks, lanes, MTU and fragmentation.
2. Source 2 `CNetChan` framing on top: reliable, unreliable and voice buffers, split packets and compression (`CNetChan::ProcessMessages` is at `networksystem+0xc22f0`).
3. A `CNetworkGameServer` emulation of the connect challenge, `CSVCMsg_ServerInfo`, `svc_FlattenedSerializer` (41), `svc_ClassInfo`, `svc_CreateStringTable`, spawn groups, and the `CNETMsg_SignonState` sequence NEW→PRESPAWN→SPAWN→FULL.
4. Client-ack-driven delta bookkeeping. `delta_from` must name a frame the client has actually acknowledged.
5. Player-slot ownership. The client joins as a player, not a spectator, so it brings a controller, a pawn, HUD and prediction, and it sends `clc_Move`/user commands.

A1 would also tear down whatever session the client currently has, which is Stage Mode's local listen server, and it would lose the demo-only conveniences: `demo_pause`, `demo_timescale`, the demo HUD and Dolly's existing demo-state bridge.

**Verdict: No-Go.** Certificate auth turns out not to be the blocker. The blocker is roughly 10–15 k lines of protocol and server emulation with no Go reference implementation, and every Valve networking update could break it.

### 2.2 Option A2-Demo: feed `CDemoPlayer` a live record stream

**Ingestion boundary (evidence):**

- `CDemoPlayer` slot 22 = `0x2b1b0` (**ReadPacket**). It calls `0x2b240` (**`CDemoPlayer::InternalReadPacket`**, string at `0x4d5968`). The first thing that function does is `this->m_File(+0x20)->vfunc[1]()`, the open check (`CDemoFile` slot 1 = `0x1ffa50`, which tests `[rcx+0x28]`).
- `0x2ca60` is the player's command-header reader. It fills a read-ahead queue: a 24-byte `{cmd, tick, msg*}` array at `+0x1f0`, its size and flags at `+0x1ec`, the read cursor at `+0x1f8` (where `-1` means empty) and the write cursor at `+0x1fc`. It reads only through `IDemoBuffer* [player+0x48]`, calling slot 2 (`+0x10`, IsInitialized), slot 7 (`+0x38`, TellGet) and slot 12 (`+0x60`, GetVarInt32) for command, tick and size. After decoding one queueable record it returns; it loops only over non-queued commands.
- `CDemoFile::ReadMessage`-type readers (`0x1fe6c0`, `0x1ffea0` where `"CDemoFile::GetNetCmd"` is referenced) and the header and open paths (`0x1fed40`, `0x1ff057`, where `"PBDEMS2"` is checked) together use only buffer slots **{2, 3, 5, 7, 8, 10, 12}**. Static scanning of those six functions found no direct access to the inner `CUtlBuffer` at `[buffer+8]`.
- The dispatch jump table at `0x2b96a` (byte map `0x2c700`, offsets `0x2c6f4`) routes `DEM_Packet`, `DEM_ConsoleCmd`, `DEM_UserCmd` and `DEM_FullPacket` through the tick gate at `0x2b98b`. That gate compares the record tick `[+0x22c]` against `host_tick - m_nStartTick[+0x204]` and logs `"CDemoFile: %s bStopReading tick:%d playbacktick:%d"`. Every other command is processed immediately at `0x2ba73`. A `DEM_Packet` or `DEM_SignonPacket` with a null message is turned into `DEM_Stop` (`0x2b8d8`).
- End-of-demo handling:
  - The only tick cap is an end-tick field `[player+0x224]`, checked only when it is `> -1` (a `timedemo_end`-style limit). When `host_tick - start ≥ [+0x224]` the player issues the console command `"disconnect demo reached end tick"` (`0x2c360`–`0x2c39d`).
  - `playback_ticks` from `CDemoFileInfo` is not used to stop reading.
  - When the buffer read fails or `DEM_Stop` arrives, the player logs `"Demo %s finished"` (`0x2c51d`) and sets the finished flag `[+0x1231]`.
  - The buffer's size (slot 8) is read by the header/open code, while it validates `PBDEMS2` and the FileInfo offset, and by the message reader `0x1fe6c0`. A stream buffer reports `INT_MAX`.

**`IDemoBuffer` slot semantics (15 slots), taken from `CDiskDemoBuffer@0x526eb8` and `CRealMemoryDemoBuffer@0x526f38`. The backing store is a `CUtlBuffer` at `+8`:**

| Slot | Disk impl | Memory impl | Meaning | Used by player/file |
|---|---|---|---|---|
| 0 | `0x1fdde0` | `0x1fdfc0` | (deleting) destructor | on Close |
| 1 | `0x1fdea0` | `0x1fe0b0` | Init(params) | open only |
| 2 | `0x1fd9d0` | `0x1fdf90` | IsInitialized (→ slot 3 && …) | **yes** |
| 3 | `0x1fd9b0` | `0x1fd9b0` | IsValid (buffer && !error) | **yes** |
| 4 | `0x1fda00` | `0x1fda00` | `CUtlBuffer::SeekPut` | no |
| 5 | `0x1fda20` | `0x1fda20` | `CUtlBuffer::SeekGet` | **yes** |
| 6 | `0x1fda40` | `0x1fda40` | TellPut `[+0x14]` | no |
| 7 | `0x1fda50` | `0x1fda50` | TellGet `[+0x10]` | **yes** |
| 8 | `0x1fda60` | `0x1fda60` | TellMaxPut / size `[+0x20]` | **yes (header + message reader)** |
| 9 | `0x1fda70` | `ret` | Flush (disk) | no |
| 10 | `0x1fd900` | `0x1fdf80` | Get(void*, int) — raw bytes | **yes** |
| 11 | `0x1fd9a0` | `0x1fd9a0` | `CUtlBuffer::Put` | no (recording) |
| 12 | `0x1fda80` | `0x1fdfa0` | GetVarInt32 | **yes** |
| 13 | `0x1fdb70` | `0x1fdb70` | forwards to `0x98110` | not observed |
| 14 | `ret` | `0x1fe080` | copy-out | not observed |

**A2-Demo hook plan. Zero code bytes are patched.**

1. `DollyReplayServer.exe` writes a **stub `.dem`**. It contains the original replay's header, its signon section copied verbatim (`DEM_SendTables`, `DEM_ClassInfo`, `DEM_StringTables`, `DEM_SignonPacket`×10, `DEM_SpawnGroups`), `DEM_SyncTick`, and then about 10 s of **idle ticks**. Each idle tick is a `DEM_Packet` holding `net_Tick` plus an empty delta `svc_PacketEntities` (`updated_entries=0`, `delta_from=previous`), about 30 B per tick and about 20 KB in total. The stub ends with `DEM_Stop` and `DEM_FileInfo`.
2. Dolly runs `playdemo <stub>` through the existing console path.
3. During the idle window, the bridge issues `demo_pause`, waits until `IsPaused` is true (accessor `0x34e70` is already in the profile), and checks three things:
   - `CDemoPlayer` vtable == `engine2+0x4d8e88`
   - the demo filename == the stub
   - `[player+0x48]`'s vtable is `0x526eb8` or `0x526f38`, and `[player+0x1f8] == -1`

   It then **atomically swaps `[player+0x48]`** to a Dolly-owned `DollyStreamBuffer` object, stores the original pointer, and resumes playback.
4. `DollyStreamBuffer` implements all 15 slots. The used ones work like this:
   - Slots 2 and 3 return true.
   - Slot 7 returns the logical position.
   - Slot 8 returns `INT_MAX`.
   - Slot 5 is accepted only as a no-op or forward seek.
   - Slots 10 and 12 consume bytes from a single-producer/single-consumer shared-memory ring that `DollyReplayServer.exe` fills with fully framed `varint cmd | varint tick | varint size | payload` records.

   The producer only ever publishes whole records. If the ring is empty, slot 12 synthesizes an idle tick; it never blocks the game thread. Records already handed to the player are immutable; on a seek, only unread records are replaced.
5. On `disconnect`, demo stop, or the bridge detaching, the bridge restores the original pointer before `CDemoFile::Close` (`CDemoFile` slot 2 = `0x1ffa80`). Our slot 0 is written to tolerate a deleting-destructor call: it marks the object closed and never frees it.

There is one hook site. It is data-only: one `IDemoBuffer*` swap and its restore. No trampoline, no inline patch and no IAT edit is involved. `demo_pause`, `demo_timescale`, the demo HUD and the existing bridge state reads all keep working, because the engine still believes it is playing a demo.

### 2.3 Option A2-NetChannel

To feed a synthetic packet into a `CNetChan` or into `CNetworkGameClient`'s message handlers, we would need:

- an inline hook of `CNetChan::ProcessMessages` (`networksystem+0xc22f0`, string xref `0xc2910`), or of `CNetworkGameClient`'s `svc_PacketEntities` path (`CNetworkGameClient::InternalProcessPacketEntities`, chunk `0x4633f`, which is non-virtual)
- a fabricated connected netchan and signon state
- our own handling of pause, timescale and frame pacing

That adds up to two or more code patches in two modules, plus thread-affinity and ack-state hazards, and it gains nothing over the demo path. **No-Go.**

### 2.4 Alternative found during the audit: A3 "playcast" (no in-process change at all)

`engine2` includes Valve's HTTP broadcast player:

- the `playcast` concommand (`0xbde9`, "Play a broadcast")
- `CBroadcastPlayer` (`0x4fab60`) and `CDemoStreamHttp` (`0x4fbab8`)
- the URLs `/sync`, `/sync?fragment=%d`, `/%d/start`, `/%d/full`, `/%d/delta`
- the convars `tv_playcast_delay_resync`, `tv_playcast_fragment_cache_history_length`, `tv_playcast_retry_timeout` and `tv_playcast_origin_auth`

A Go HTTP server on 127.0.0.1 could serve fragments with no hooks at all, and several clients could share it, which makes it naturally Collab-friendly. The drawback is that the client sets the pace by polling fragments (keyframe interval plus delay), so a scrub would wait for the next fragment and resync. That is unlikely to meet the <150 ms target. **A3 is the zero-hook fallback and compatibility mode**; Phase 1 should run a one-hour experiment to measure its real resync latency.

### 2.5 Recommendation and maintenance surface

| | A1 hidden server | **A2-Demo buffer swap** | A2-NetChannel | A3 playcast |
|---|---|---|---|---|
| Code patches in game | 0 | **0** | 2+ inline hooks | 0 |
| Data writes in game | 0 | **1 pointer (+ restore)** | n/a | 0 |
| New profile keys | 0 | **~8 (below)** | ~6 + prologue sigs | 0 |
| Protocol to implement | GNS crypto + netchan + server + signon | **demo container + packet entities (both are already file formats)** | netchan framing + signon spoof | demo container + HTTP fragments |
| Pause, timescale, HUD | lost | **native** | manual | native (with broadcast delay) |
| Seek latency | good (if it works) | **≈1 tick + client apply (est. 40–80 ms)** | good | fragment-bounded (≥1 s likely) |
| Breakage on Valve update | protocol drift (high) | **offsets drift (low; RTTI-anchored)** | prologue drift (medium) | URL/protocol drift (low) |

**Winner: A2-Demo.** It is the only option that has zero code patches, keeps every native demo affordance, and lets the server own the tick stream (monotonic `server_tick`, arbitrary `replay_tick`).

**Profile and `update_game.py` impact.** Add an `engine.replay_stream` block to `native/profiles/*.json`. Every value is re-derivable offline by the existing update pipeline (`tools/update_game.py` → `generate_profile.py`):

```json
"replay_stream": {
  "demo_player_file_offset": "0x20",
  "demo_file_buffer_offset": "0x28",
  "demo_buffer_vtables": {"disk": "0x526eb8", "memory": "0x526f38"},
  "demo_buffer_slots": {"is_initialized": 2, "is_valid": 3, "seek_get": 5, "tell_get": 7,
                        "tell_max": 8, "get": 10, "get_varint32": 12, "count": 15},
  "demo_player_read_queue": {"size": "0x1ec", "data": "0x1f0", "read": "0x1f8", "write": "0x1fc"},
  "demo_player_end_tick": "0x224",
  "proof": {"read_header_fn": "0x2ca60", "pattern": "488b4b48 488b01 ff5010 / 488b4b48 488b11 ff5260"}
}
```

Re-derivation per build:

- `CDiskDemoBuffer` and `CRealMemoryDemoBuffer` vtables come from RTTI (`.?AVCDiskDemoBuffer@@` / `.?AVCRealMemoryDemoBuffer@@`). This survives code motion.
- `+0x20` comes from `CDemoPlayer` slot 1 (already resolved for `demo_get_file`).
- `+0x28`/`+0x48` comes from the `mov rcx,[rbx+0x48]; mov rax,[rcx]; call [rax+0x10]` proof in the header reader, which is reached from `CDemoPlayer` slot 22.

The bridge refuses to swap if any of the vtable, offset or proof checks fails. In that case it falls back to plain `playdemo`, or to A3.

**Failure modes and mitigations:**

| Failure mode | Mitigation |
|---|---|
| A swap lands mid-record | Swap only while paused and with `[+0x1f8] == -1`. |
| The read-ahead queue holds stale records after a seek | Records are tiny and queued one at a time. The server replaces only unread ring records. Phase 1 measures how full the queue gets. |
| The engine calls slot 0 or 13 unexpectedly | Implement every slot defensively and log it. |
| The demo is stopped from the game UI | Restore the pointer on a demo-state edge; the bridge already polls `IsPlaying`. |
| A Valve update changes offsets | Proof-gated, as above. |

---

## 3. Part 2 — `s2replay` and real-demo audit (`143834373.dem`)

### 3.1 Telemetry

| Item | Value |
|---|---|
| File | `B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\replays\143834373.dem`, **313,784,342 B**, `PBDEMS2`. Header offsets: FileInfo `313,784,322`, SpawnGroups `313,768,120`. |
| Header | `patch_version=48`, `build_num=10932`, `fullpackets_version=2`, `demo_version_name=valve_demo_2`, `allow_clientside_entities=true`, `allow_clientside_particles=true`, `server_start_tick=2917`, `game_dir=/opt/srcds/deadlock/citadel_v6868/citadel`. Header `map_name` is `start` (the bootstrap map; the playable world arrives through spawn groups). |
| Tick rate | `tick_interval=0.015625` (64 Hz, exact from ServerInfo) |
| Length | `playback_ticks=104,576`, `playback_time=1634.00 s`, `playback_frames=104,577`. Demo ticks 0…104,576, and **`server_tick = demo_tick + 2917`**. |
| Commands | 104,627 in total, 76,604 snappy-compressed. `DEM_Packet` ×104,577 (311.7 MB decompressed), `DEM_FullPacket` ×28 (9.6 MB), `DEM_SignonPacket` ×10, `DEM_Recovery` ×4, plus one each of SendTables, ClassInfo, StringTables, SpawnGroups, SyncTick, FileHeader, FileInfo and Stop. |
| FullPackets | 28, at ticks 0, 3840, …, 103,680 (**every 3,840 ticks = 60 s**). Payload median 328 KB (max 573 KB). Entity data min 125.5 KB / median 217 KB / max 258 KB. String-table part median 102 KB. |
| Delta `PacketEntities` | 104,577 messages carrying 150.3 MB of entity data, **1,437 B per tick on average** |
| Classes | 894 network classes (10-bit class id), 931 serializers, 2,089 distinct fields, 233 distinct var types, **193 classes ever live** |
| Peak live entities | **2,808** (tick 84,480). `max_entries` grows from 3,202 to 4,094. |

**Packet message census (kind, count, bytes):**

| Kind | Name | Count | Bytes | Strip? |
|---|---|---|---|---|
| 55 | `svc_PacketEntities` | 104,605 | 171.1 MB | core |
| 76 | `svc_UserCmds` | 1,539,746 | 85.6 MB | **strip** |
| 45 | `svc_UpdateStringTable` | 73,861 | 10.7 MB | core (ActiveModifiers) |
| 145 | `UM_ParticleManager` | 434,970 | 9.8 MB | core |
| 208 | `GE_SosStartSoundEvent` | 129,911 | 9.0 MB | audio phase |
| 340 | `k_EUserMsg_ParticipantStartSoundEvent` | 69,152 | 8.0 MB | audio phase |
| 300 | `k_EUserMsg_Damage` | 45,916 | 5.2 MB | HUD (filterable) |
| 450 | `GE_FireBullets` | 32,682 | 3.2 MB | **visual (tracers)** |
| 326 | `k_EUserMsg_CameraController` | 142,216 | 2.8 MB | strip |
| 308 | `k_EUserMsg_TriggerDamageFlash` | 52,761 | 1.7 MB | filterable |
| 4 | `net_Tick` | 104,606 | 1.3 MB | regenerate |
| 210 | `GE_SosSetSoundEventParams` | 26,482 | 1.0 MB | audio phase |
| 345 | `k_EUserMsg_CurrencyChanged` | 25,127 | 0.65 MB | strip |
| 400 / 500 / 166 / 209 / … | effect dispatch, BreakablePropSpawnDebris, PlayResponseConditional, SosStop… | small | — | keep the visual ones |

`svc_UserCmds`, the camera controller and the economy/HUD notifications together come to about 90 MB, about 30 % of the file, and none of it is needed for visual replay.

**Entity census.** The 30 heaviest classes are shown; bits are those actually consumed during decode. The probe walked 104,577 ticks.

| Class | Peak live | Creates | Delta updates | Delta KB | FullPacket KB (sum of 28) | Visual? |
|---|---|---|---|---|---|---|
| `CCitadelPlayerPawn` | 12 | 12 | 1,176,984 | 65,363 | 472 | **yes** |
| `CNPC_Trooper` | 160 | 1,447 | 2,473,002 | 32,981 | 420 | yes (filterable) |
| `CCitadelObserverPawn` | 8 | 47 | 364,907 | 13,671 | 21 | strip |
| `CCitadelPlayerController` | 16 | 16 | 1,667,516 | 5,690 | 108 | keep (names, `m_nTickBase`) |
| `CNPC_TrooperNeutral` | 105 | 543 | 299,653 | 3,733 | 339 | yes (filterable) |
| `CItemXP` | 60 | 2,618 | 253,709 | 1,852 | 4 | yes (soul orbs, filterable) |
| `CNPC_Neutral_Bug` | 62 | 66 | 263,500 | 1,589 | 71 | yes |
| `CNPC_Neutral_SinnersSacrifice` | 15 | 49 | 160,138 | 1,467 | 12 | yes |
| `CCitadelTeam` | 5 | 5 | 95,644 | 974 | 187 | keep (FOW lists) |
| `CCitadelTrooperMinimap` | 1 | 1 | 33,298 | 1,083 | 31 | strip |
| `CNPC_NurseLeech` | 9 | 150 | 110,854 | 1,085 | 6 | yes |
| `CCitadel_Ability_PrimaryWeapon_Empty` | 11 | 11 | 55,440 | 945 | 35 | yes |
| `CNPC_Boss_Tier3` | 2 | 2 | 105,049 | 939 | 9 | yes |
| `CCitadel_BreakableProp` | 617 | 2,013 | 2,053 | 173 | 983 | yes (static-ish) |
| `CCitadelZipLineNode` | 334 | 334 | 4,137 | 33 | 651 | yes (static) |
| `CEnvCombinedLightProbeVolume` | 170 | 170 | 170 | 11 | 302 | **required (lighting)** |
| `CEnvVolumetricFogVolume` | 124 | 124 | 124 | 7 | 208 | required |
| `CCitadel_Projectile_BatSwarmProjectile` | 55 | 456 | 21,129 | 374 | 1 | yes |
| `CCitadel_Ice_Path_Shard_Physics` | 56 | 552 | 22,512 | 219 | 23 | yes |
| `CCitadelProjectile` | 7 | 136 | 14,579 | 214 | 0.5 | yes |
| `CCitadel_Projectile_Viscous_GooGrenade` | 1 | 64 | 11,636 | 258 | 0.1 | yes |
| `CNPC_MidBoss`, `CNPC_Boss_Tier2`, `CNPC_TrooperBoss`, `CNPC_BarrackBoss` | 1/6/6/12 | — | — | 1,115 total | 79 | yes |
| `CCitadelTunnelTrigger`, `CTriggerInvisVolume`, `CCitadelTriggerNoPortals`, `CCitadelCatapultTrigger`, `CTriggerPassthroughFakeWall`, `CCitadelClimbRopeTrigger` | 100/46/31/17/30/17 | static | — | ~14 total | ~380 | **strip** (non-visual triggers) |
| `CBaseEntity` | 58 | 1,360 | 1,360 | 35 | 7 | inspect |
| `CParticleSystem` | 65 | 65 | 65 | 2 | 51 | yes (map FX) |

The rest is 160 more ability, item and modifier-carrier classes, each under 450 KB. All delta updates together come to 138.1 MB; the FullPacket sum is 5.6 MB.

Visual versus strippable:

- **Strip by default:** observer pawns, `CCitadelTrooperMinimap`, trigger volumes, `svc_UserCmds`, the camera controller and the economy messages.
- **Live filter (user toggles):** troopers, neutrals, soul orbs (`CItemXP`) and pickups.
- **Never strip** — controllers and teams (player names, FOW and HUD state), `CCitadelGameRulesProxy` (game clock), and light-probe and fog volumes (rendering).

Visual entities that are stripped must also be removed from the client mirror, so they generate no Create records at all.

**AnimGraph parity.** `CCitadelPlayerPawn` gets most of its updates from the networked AG2 pose recipe:

| Field | Delta decodes |
|---|---|
| `CBodyComponent.m_animationController.m_SerializePoseRecipeAG2Dynamic[]` (fixed8) | 15.26 M |
| `…m_nSerializePoseRecipeAG2ActiveSlot` | 149 k |
| `…m_SerializePoseRecipeAG2Slots[].m_topology` (CUtlBinaryBlock) | 108 k |

The remaining pawn fields are `m_primaryGraphId` (ResourceId_t), `m_flPlaybackRate` (8-bit quantized, [-4,12]), origin, rotation, eye angles and `m_vecVelocity`. Because the server sends the pose recipe directly, the client rebuilds the pose from the recipe; it does not run graph history. A scrub that delivers the target recipe fields therefore produces the exact pose. This is what makes 1:1 instant-scrub animation feasible.

### 3.2 Scan speed (this machine: AMD Ryzen 9 7900X, 24 threads, Go 1.27, warm cache)

| Pass | Wall time |
|---|---|
| Container only (`Parser.Next`: varint framing + snappy) | **0.10 s** |
| Stock `s2replay` `NextMessage` (decodes everything, entity state) | **15.6 s** (two runs: 15.57 / 15.73) |
| Instrumented census probe | 16.1–24.7 s |

Entity decode dominates, at about 0.15 ms per tick. Each `DEM_FullPacket` carries complete string tables and a non-delta entity snapshot, so the 28 sixty-second segments can be indexed independently on separate cores once the shared signon prefix (serializers, class info, baselines) has been parsed. **The projected index time is about 1–1.5 s**, against 15.6 s sequential. In the worst case a seek replays 63 delta ticks from the nearest 64-tick keyframe, which costs about **9 ms** of decode.

### 3.3 RAM footprint

| Strategy | 64-tick keyframes | 128-tick keyframes |
|---|---|---|
| Naive full snapshots (avg 208 KB entity data each) | 1,634 × 208 KB ≈ **340 MB** | 817 × 208 KB ≈ **170 MB** |
| **Structurally shared** (keyframe = per-entity immutable wire blobs; only entities changed since the previous keyframe are re-encoded) | **72.2 MB** (avg 132 entities changed / keyframe); 68.6 MB after strip | **38.4 MB** (avg 158); 36.4 MB after strip |
| Plus delta stream (raw wire `entity_data`) | +150 MB (≈75 MB with snappy, decompressed per seek window) | same |
| Plus event tracks (particles 9.8 MB, string-table updates 10.7 MB, sound and bullets ~22 MB, misc) | +~45 MB | same |
| **Total, recommended** | **≈ 270 MB** (≈ 190 MB with snappy deltas) | **≈ 235 MB** (≈ 155 MB) |

**Recommendation:** 64-tick keyframes with structural sharing and raw deltas, with snappy-cached deltas as an option.

Store states as **wire-encoded per-entity bit blobs**, not decoded Go `map[int]any` trees. The decoded representation costs 10–30× more memory and would push a 40-minute match past 2 GB.

### 3.4 `CSVCMsg_PacketEntities` encoding in this demo

**Message flags observed:**

- 104,576 delta messages with `legacy_is_delta=true` and `delta_from` set.
- 1 initial and 28 FullPacket messages with `legacy_is_delta=false`.
- `baseline=0`, `update_baseline=false` and no `alternate_baselines` everywhere.
- `non_transmitted_entities` present in every message (`header_count` up to 1,406).
- **`delta_from` equals the previous message's `server_tick` in all 104,605 messages (0 mismatches).**

Our stream reproduces this rule exactly: `delta_from := last emitted server_tick`.

**Per-entity records** (from `s2replay/entity.go` and checked against the census):

```
index  += ubitvar + 1
cmd    = 2 bits:  0b00 update | 0b10 create | 0b01 leave PVS | 0b11 leave + delete
create: class_id (classIDBits = 10) | serial (17 bits) | uvarint32 (unknown; preserve verbatim)
        then field paths/values relative to the class baseline (string table `instancebaseline`)
update: field paths/values relative to current state
```

- **Non-delta** messages (`legacy_is_delta=false`) are full frames: every live entity is a create against `instancebaseline`, and the client rebuilds its entity list.
- **Delta** messages carry only creates, updates and leave/delete records relative to `delta_from`.

Our seek emits a **delta**: the diff between the client mirror and the target state. That keeps persistent entities alive, so there is no world teardown. A non-delta frame is reserved for recovery.

**Field paths.** A Huffman code over 40 ops (`field-path.go` weights). The op histogram measured over the entire demo, 7,839,935 field blocks:

| # | Op | Weight | Count | # | Op | Weight | Count |
|---|---|---|---|---|---|---|---|
| 0 | PlusOne | 36271 | 33,429,550 | 20 | PushThreePack5LeftDeltaOne | 0 | 0 |
| 1 | PlusTwo | 10334 | 5,037,062 | 21 | PushTwoLeftDeltaN | 0 | 1,003,655 |
| 2 | PlusThree | 1375 | 2,985,067 | 22 | PushTwoPack5LeftDeltaN | 0 | 106,790 |
| 3 | PlusFour | 646 | 2,057,311 | 23 | PushThreeLeftDeltaN | 0 | 1,247 |
| 4 | PlusN | 4128 | 4,357,497 | 24 | PushThreePack5LeftDeltaN | 0 | 0 |
| 5 | PushOneLeftDeltaZeroRightZero | 35 | 267,065 | 25 | PushN | 0 | 0 |
| 6 | PushOneLeftDeltaZeroRightNonZero | 3 | 6,944 | 26 | PushNAndNonTopological | 310 | 27,808 |
| 7 | PushOneLeftDeltaOneRightZero | 521 | 99,909 | 27 | PopOnePlusOne | 2 | 258,541 |
| 8 | PushOneLeftDeltaOneRightNonZero | 2942 | 765,735 | 28 | PopOnePlusN | 0 | 7,793 |
| 9 | PushOneLeftDeltaNRightZero | 560 | 2,246,054 | 29 | PopAllButOnePlusOne | 1837 | 298,902 |
| 10 | PushOneLeftDeltaNRightNonZero | 471 | 23,084 | 30 | PopAllButOnePlusN | 149 | 1,099,609 |
| 11 | PushOneLeftDeltaNRightNonZeroPack6Bits | 10530 | 3,356,195 | 31 | PopAllButOnePlusNPack3Bits | 300 | 60,802 |
| 12 | PushOneLeftDeltaNRightNonZeroPack8Bits | 251 | 322,728 | 32 | PopAllButOnePlusNPack6Bits | 634 | 455,157 |
| 13 | PushTwoLeftDeltaZero | 0 | 6 | 33 | PopNPlusOne | 0 | 5,919 |
| 14 | PushTwoPack5LeftDeltaZero | 0 | 18,603 | 34 | PopNPlusN | 0 | 2 |
| 15 | PushThreeLeftDeltaZero | 0 | 0 | 35 | PopNAndNonTopographical | 1 | 358,343 |
| 16 | PushThreePack5LeftDeltaZero | 0 | 0 | 36 | NonTopoComplex | 76 | 630,383 |
| 17 | PushTwoLeftDeltaOne | 0 | 31,070 | 37 | NonTopoPenultimatePlusOne | 271 | 110,486 |
| 18 | PushTwoPack5LeftDeltaOne | 0 | 109,115 | 38 | NonTopoComplexPack4Bits | 99 | 323,199 |
| 19 | PushThreeLeftDeltaOne | 0 | 3,597 | 39 | FieldPathEncodeFinish | 25474 | 7,839,935 |

The maximum field-path depth observed is 5; s2replay allows up to 8. Encoder rules:

- Build the codebook from the **same** tree as `buildHuffmanTree(weights)`, including its tie-break order.
- For each consecutive pair of paths, pick the cheapest op that transforms one into the other, with `NonTopoComplex` (36) as the universal fallback, and terminate with op 39.

Valve's op choice does not have to be reproduced. The test criterion is that the decoded state is identical, not that the bytes are.

**Field encoders.** The schema holds 2,089 fields. The following combinations exist in this demo's `FlattenedSerializer`:

- 1,069 with no bit count
- 817 at `bits=32` (noscale float)
- 89 `fixed8`, 32 `coord`, 1 `fixed64`, 1 `simtime`
- `qangle` with bits 0, 11 and 13 (26/3/1); `qangle_precise` (5)
- quantized floats with these (bits, flags) pairs: (6,2), (7,1), (8,1|2|−1|−8), (10,−1|2|4), (12,1), (14,4), (15,1), (17,4), (18,4), (19,4), (20,1|4)

Every encoder family that was actually decoded, with decode counts. These are the encoder's minimum coverage:

| Family | Decodes | Example field |
|---|---|---|
| `fixed8` (uint8 and enums: MoveType_t, RenderFx_t, SolidType_t, AnimationAlgorithm_t, …) — 8 raw bits | 26.5 M + ~0.6 M | `m_SerializePoseRecipeAG2Dynamic[]`, `m_ubInterpolationFrame` |
| `fixed8` signed (int8) | 94 k | `m_nConsecutiveAirDashes` |
| `CNetworkedQuantizedFloat` 15-bit flags=1 [0,1024] | 7.97 M | non-pawn `m_vecOrigin.*` cell offsets |
| `CNetworkedQuantizedFloat` noscale (raw float32) | 3.70 M | pawn `m_skeletonInstance.m_vecOrigin.*` |
| `QAngle` `qangle_precise` (3 presence bits + 20-bit angles) | 3.38 M | `m_angRotation`, `m_vecPunchAngle` |
| uvarint32 (uint32/uint16/CHandle/CUtlStringToken/Color/enums/GameTick_t/CGameSceneNodeHandle/CEntityIndex/CPlayerSlot/HSequence/…) | ~4.9 M | `m_nTickBase`, `m_hOwnerEntity` |
| `CNetworkedQuantizedFloat` 18-bit flags=4 [−4096,4096] | 3.29 M | `m_vecVelocity.*` |
| `QAngle` `qangle` 11-bit pitch/yaw/roll | 1.83 M | `m_angEyeAngles`, `m_angClientCamera` |
| int8/16/32 zigzag varint32 | 1.27 M | `m_iHealth` |
| `GameTime_t` noscale float32 | 1.16 M | `m_flCooldownEnd` |
| float32 noscale | 1.11 M | various |
| bool (1 bit) | 1.11 M | various |
| `Vector` noscale (3×float32) | 557 k | `m_vecMins` |
| `VectorWS` coord | 386 k | `m_vTargetCameraPos` |
| fixed-table pointer-present bit | 353 k | `CBodyComponent`, `m_pPlayOfTheGame` |
| variable-array length (uvarint32) | 324 k | `m_vecExternalGraphIds` |
| uint64 uvarint64 / `CStrongHandle` uvarint64 / `ResourceId_t` | 282 k / 165 k / 34 k | `m_primaryGraphId`, particle and texture handles |
| `CUtlBinaryBlock` (uvarint32 length + bytes) | 173 k | `m_SerializePoseRecipeAG2Slots[].m_topology` |
| float32 quantized 14-bit flags=4 [−128,128] | 170 k | `m_flRootBoneOffset_*` |
| variable-table length | 117 k | `m_ServerViewAngleChanges` |
| `float32` coord | 68 k | `m_flElasticity` |
| `CNetworkedQuantizedFloat` 8-bit flags=5 [−4,12] | 36 k | `m_flPlaybackRate` |
| `VectorWS` noscale | 22 k | `m_vecAttachPoint` |
| `QAngle` `qangle` bits=0 (presence bits + coord) | 20 k | `m_angFacing` |
| `CUtlString` / `char[N]` / `CUtlSymbolLarge` strings | 17 k / 3 k / 0.4 k | names, skins |
| `CNetworkedQuantizedFloat` 10-bit flags=4 [−64,64], 20-bit flags=4 [0,128], 19-bit flags=4 [−16384,16384] | 16 k / 12 k / 2 k | `m_vecViewOffset.*`, rope endpoints |
| `EAbilitySlots_t` zigzag varint32 | 16 k | `m_eAbilitySlot` |
| float32 quantized 8-bit [0,4] / 12-bit [0,2048] / 17-bit [−4096,4096] / 8-bit flags=−8 [0,1] | 11 k / 0.5 k / 0.3 k / 0.5 k | friction, maxspeed, fall velocity, water level |
| `simtime` (uvarint32) | 9.4 k | `m_flAnimTime` |
| `Vector` coord, `Vector2D`, `Vector4D` noscale | 1 k / 0.7 k / 0.2 k | fog, panel size, shadow atlas |
| uint64 `fixed64` | 0.9 k | `m_steamID` |

Requirements for a lossless encoder:

- The model has to store **raw wire values**: float bits, the quantized integer, coord sub-fields, and for `qangle_precise` both the presence bits and the 20-bit integers. Re-quantizing decoded floats is not reliably lossless: low/high adjustment under the round-up/round-down flags and the encode-zero/encode-integers flags makes some values ambiguous, as does the `flags=-8` field.
- `s2replay` returns floats. Its `simtime` decoder also applies the Dota-era `×1/30` scale to `m_flAnimTime`, which is wrong for a 64 Hz game. The fork described below must return raw values.

**Teleport and no-interp snapping.** `m_ubInterpolationFrame` is a networked `fixed8` uint8 present on every `CBaseEntity`-derived serializer; this demo shows it on `CWorld`. The server increments it (2-bit parity) on a teleport, and the client then drops its interpolation history for that entity. When a scrub jumps an entity, the diff encoder **bumps `m_ubInterpolationFrame` (mod 4) for every entity whose transform changed discontinuously**. Each entity then snaps on the next frame instead of sliding there. If `m_fEffects` (with `EF_NOINTERP`) is networked for a class, it serves as a secondary lever. Confirm per class in Phase 1.

An entity whose identity changes (a different serial or class at the same index) is sent as **leave + delete (`0b11`) followed by a create (`0b10`)**. This recreates the entity, and the client tears down its attached particles itself.

### 3.5 Time and tick rebasing (`server_tick ≠ replay_tick`)

Let `Δticks = emitted_server_tick − original_server_tick(replay_tick)`. Then `Δt = Δticks × 0.015625`.

**Typed fields.** `FlattenedSerializer` var types expose these cleanly. Every `GameTime_t` is encoded as noscale float32, so `+Δt` is exact; every `GameTick_t` is uvarint32 and takes `+Δticks`.

- `GameTime_t`: **217** distinct (name, type) declarations, including `GameTime_t[4]` ×2, `GameTime_t[20]` and `CNetworkUtlVectorBase<GameTime_t>`. **122** of them updated in this match, for 887,531 delta updates. The busiest:

| Field | Delta updates |
|---|---|
| `m_tLastPlayerRevealTime` | 193,417 |
| `m_flForceInCombatAnimsUntilTime` | 191,145 |
| `m_flNextShotRecoilRecoveryTime` | 33,141 |
| `m_flNextPrimaryAttack` | 25,765 |
| `m_flNextAttackDelayStartTime` | 23,015 |
| `m_flCooldownStart` / `m_flCooldownEnd` | 22,215 / 22,209 |
| `m_flEndTime` | 22,025 |
| `m_flLastAttackTime` | 21,843 |
| `m_flLastDamageTime` | 21,784 |
| `m_flCreateTime` | 20,061 |
| `m_flPredTimeSlowedStart` / `End` | 19,515 |
| `m_flMovementControlActiveTime` | 18,817 |
| `m_flSeqStartTime` | 18,713 |

- `GameTick_t`: **5** — `m_nNextThinkTick` and `m_nTickHidden` (updated, 13,046 in total), plus `m_nNextPrimaryAttackTick`, `m_nNextSecondaryAttackTick` and `m_nPunchAngleJoltTick`.

**Untyped fields.** These need an explicit, reviewed table, versioned with the profile:

- **Rebase (ticks):** `m_nTickBase` (uint32; 1,667,929 updates on controllers), `m_nLastGroundDashTick`, `m_nMatchClockUpdateTick`, `m_nFlashStartTick`/`m_nFlashMaxStartTick`/`m_nFlashFadeStartTick`/`m_nFlashEndTick`, and `m_nPauseStartTick`.
- **Rebase (time):** `m_flAnimTime` (`simtime`, raw uvarint; confirm units in Phase 1), `m_flGlowStartTime`, `m_flStartTime`, `m_flCreationTime`, `m_fUnpauseRawTime`, `m_tNextMidBossSpawnTime`, `m_vecNeutralCampNextSpawnTimes[]`, and `m_flCaptureTime` / `m_flForceClientTime` (verify both).
- **Do not rebase (durations and scales):** `m_flMaxLifetime`, `m_flHeldTime`, `m_flChannelTime`, `m_flLastRemainingChannelTime`, `m_flAttackDelayPauseTotalTime`, `m_flBrewPausedTime`, `m_flGlowTime`, `m_flFadeTime`, `m_flLifeTime`, `m_nTotalPausedTicks`, every `*TimeScale*`, `m_flRandomTimePhase`, `m_flStreetBrawlTotalNonCombatTime`, and `m_flNext*AttackTickRatio`.

**Outside entities:**

- `CNETMsg_Tick.tick`
- `CSVCMsg_PacketEntities.server_tick` and `.delta_from`
- `CMsgSosStartSoundEvent.start_time`
- `CMsgSource1LegacyGameEvent.server_tick`
- Citadel user-message `gametime`, `start_time`/`end_time` and `server_tick` fields (`citadel_usermessages.proto` lines 170, 288–296, 456–457, 506 and 577)
- the string-table user data in `ActiveModifiers`, whose modifier entries carry creation and duration times. Decode its format in Phase 1.

The cleanest policy is **`server_tick = replay_tick + constant` while playing normally**; Δ changes only on a seek. A rebase is applied once per emitted record, at encode time.

### 3.6 Particle and event continuity (`UM_ParticleManager`)

`s2replay`'s `kind145.go` labels kind 145 as a "Deadlock per-tick game state envelope". **That label is wrong.** Kind 145 is `UM_ParticleManager` (`usermessages.proto: UM_ParticleManager = 145`). Its "subtype 27 transform" is `GAME_PARTICLE_MANAGER_EVENT_UPDATE_TRANSFORM`, and its "entity index" is the particle index.

| Type | Count | Bytes |
|---|---|---|
| `UPDATE_TRANSFORM` | 147,433 | 4.24 MB |
| `CREATE` | 98,042 | 2.54 MB |
| `UPDATE_ENT` | 84,728 | 2.34 MB |
| `RELEASE` | 81,943 | 0.48 MB |
| `DESTROY` | 16,667 | 0.16 MB |
| `DESTROY_INVOLVING` | 3,179 | 41 KB |
| `SHOULD_DRAW` | 2,556 | 26 KB |
| `SET_CONTROL_POINT_MODEL` | 325 | 24 KB |
| `SET_SCENE_OBJECT_TINT_AND_DESAT` | 92 | 1.7 KB |
| `UPDATE_OFFSET` | 5 | 135 B |

Other measurements:

- 322 distinct particle systems (`particle_name_index`, a resource hash).
- Up to 206 messages in a single tick; 83,168 ticks carry at least one.
- Index behaviour: **0 creates on an index that was still live**; the maximum index is 104,889. Indices are allocated monotonically. 1,154 releases arrive without a create, from particles created before tick 0 (signon). 3 destroys arrive without a create.
- Lifetime classes:

| Event | Same tick | <1 s | 1–5 s | 5–20 s | 20–60 s | ≥60 s |
|---|---|---|---|---|---|---|
| RELEASE | **79,943** (fire-and-forget) | 273 | 240 | 210 | 44 | 79 |
| DESTROY | 411 | **10,641** | 3,940 | 1,374 | 177 | 121 |

- Peak **controlled** particles (created and not yet destroyed or released): **1,443**. Peak fire-and-forget creates in any trailing 5 s window: **743**.

**Indexed interval table.** Built during indexing:

```
ParticleRec { replayIdx int32; createTick, releaseTick, destroyTick uint32; destroyImmediately bool
              createMsg []byte (raw proto); nameHash uint64; entityHandle uint32
              cpTimeline: per control point → sorted [(tick, msgRef)] for UPDATE_TRANSFORM/UPDATE_ENT/
                          SET_CONTROL_POINT_MODEL/UPDATE_OFFSET; flags timeline (SHOULD_DRAW/FROZEN/TINT) }
Index: interval tree on [createTick, end) where end = destroyTick ?? (releaseTick + lifetime(nameHash))
```

**Seek teardown and re-emission.** These all go out in one or two ticks after the entity diff:

1. For every particle in the client mirror: send `DESTROY{destroy_immediately=true}` followed by `RELEASE`. The client indices are tracked in the mirror.
2. Allocate **fresh client indices** (keep a monotonic client counter and map replay indices to client indices) so a re-emitted particle can never collide with one that is still fading.
3. For each controlled interval that covers T: send `CREATE`, then the latest state of each control point at or before T, then the flags state. For each fire-and-forget particle with `createTick ∈ [T − lifetime, T]`: send `CREATE` and its state, then `GAME_PARTICLE_MANAGER_EVENT_SKIP_TO_TIME` (type 24, `particle_skip_to_time`) set to `(T − createTick)/64` s.
4. The worst-case burst measured here is about 1.4 k controlled plus about 0.7 k fire-and-forget creates, roughly 150 KB of protobufs. To stay under a frame budget, spread fire-and-forget re-emission across 2–3 ticks, newest first.

Lifetimes for fire-and-forget systems are not in the demo. Use a per-`nameHash` table taken from the particle resources, or the observed release-to-destroy statistics; default to 2 s.

**Other continuity tracks** use the same approach — a keyframe state plus an interval or diff on seek:

- String tables, chiefly **ActiveModifiers**: 73,601 updates (10.7 MB) and 1,569 entries at the end. These drive buff VFX and material overlays, so a seek emits `UpdateStringTable` diffs.
- `instancebaseline` (62 updates), `EntityNames` (87), `CombatLogNames` (92) and `AnimAssetData` (15).
- Sounds (`GE_Sos*`, `ParticipantStartSoundEvent`) follow in the audio phase.
- `GE_FireBullets` tracers are fire-and-forget; re-emit only the ones within a short window.

---

## 4. Phase 1 blueprint

### 4.1 Package layout (`native/replay_server/`)

```
native/replay_server/
  go.mod                         module dolly/replay_server (Go 1.25+)
  THIRD_PARTY_NOTICES.txt        s2replay (MIT) fork notice
  cmd/DollyReplayServer/main.go  hidden helper (CREATE_NO_WINDOW), pipe/SHM endpoints, lifecycle
  internal/s2/                   minimal fork of s2replay: exported raw-value decoders, serializer model,
                                 field-path Huffman table (decode + encode), string-table codec
  internal/bitio/                BitWriter mirroring packetReader: bits, ubitvar, ubitvarFP, varint32/64,
                                 zigzag, coord, normal, angle(n), qangle_precise, quantized (raw int)
  internal/demofile/             PBDEMS2 reader/writer: header offsets, varint cmd|tick|size, snappy,
                                 CDemoFileInfo, signon extraction, stub/micro-demo writer
  internal/entity/               EntityState as (classID, serial, createExtra, ordered field blobs);
                                 PacketEntities decode/encode; per-entity diff → creates/updates/deletes;
                                 interpolation-frame bump
  internal/index/                parallel segment indexer (one goroutine per FullPacket segment),
                                 keyframe store (structural sharing), delta store, filters
  internal/rebase/               typed (GameTime_t/GameTick_t) + reviewed untyped tables, message-level rebase
  internal/particles/            interval table, client index remap, seek teardown/re-emit planner
  internal/tables/               string-table state + diff (ActiveModifiers, instancebaseline, …)
  internal/stream/               session: server_tick clock, client mirror, record framing, idle ticks
  internal/ipc/                  control pipe (protobuf) + SHM ring (SPSC, record-granular)
  internal/microdemo/            Phase 1 micro-demo generator
  testdata/                      tiny synthetic demos only (real replays are referenced by path, never copied)
```

The existing `native/replay_tracks` (positions) and `native/replay_index` stay as they are. Their readers can later move onto `internal/s2`.

### 4.2 Unit and integration test plan

1. **Bit primitives.** For each primitive in `bitio`, check that `Decode(Encode(x)) == x` (fuzzed, plus boundary values). Unaligned starts are covered by fuzzing bit offsets 0–7.
2. **Encoder families.** One table-driven test per row of the encoder table in §3.4. Each test covers raw-value round-trips, including every quantized (bits, flags, low, high) tuple found in this demo's schema, plus the qangle and coord presence-bit variants.
3. **Field paths.** Over random path sequences up to depth 8, `readFieldPaths(writeFieldPaths(seq)) == seq`. Also replay the op stream captured from `143834373.dem`.
4. **Entity round-trip (golden, real demo).** For every `svc_PacketEntities` in `143834373.dem`, decode it into state S, re-encode S's update set into E, decode E onto a parallel mirror, and assert `hash(mirror) == hash(S)` on every tick. This covers 104,605 messages and runs in CI only when the replay path exists.
5. **Snapshot round-trip.** For each keyframe K: `Decode(EncodeNonDelta(K)) == K`, and `apply(Kprev, Diff(Kprev, K)) == K` for random pairs. This is the seek primitive.
6. **Rebase.** Rebasing by Δ and then by −Δ is the identity on every field in the typed and untyped tables. Duration fields stay untouched.
7. **Particles.** For a random target T, the set of planned re-emissions equals the interval-table query, and no client index is ever reused while live.
8. **Container.** The demo-file writer output, parsed by stock `s2replay`, equals the source state, including `delta_from` chaining and FileInfo.
9. **Benchmarks.** Full index of `143834373.dem` (target ≤2 s at 24 threads); seek plan for a random T (target ≤20 ms Go-side); RSS (target ≤300 MB).

### 4.3 Micro-demo validation (before any live streaming)

`DollyReplayServer microdemo <in.dem> <startTick> <seconds=15> <out.dem> [--strip] [--rebase=N] [--jump=t:T]` builds the file like this:

- header and signon copied from the source
- a synthesized non-delta FullPacket at the start, then a **`DEM_FullPacket` every 64 ticks** (1 s keyframes, so `demo_gototick` can land anywhere)
- deltas re-encoded by our encoder, ticks renumbered from 0, `server_tick` optionally offset by `--rebase` (for example +100,000 ticks, to exercise every rebase path), and `DEM_FileInfo` written

Manual parity matrix, run by the developer in Deadlock with `playdemo`:

| Case | Expectation |
|---|---|
| (a) identity copy (no strip, no rebase) | Frame-identical to the original demo at the same replay ticks (screenshot diff at 10 marks). |
| (b) `--strip` | Identical except for the removed classes; no errors in console spew. |
| (c) `--rebase=+100000` | Cooldown HUD, ability VFX timing, anim cycles and projectile lifetimes all identical. This validates §3.5. |
| (d) `demo_gototick` to each 1 s keyframe | Instant and clean; no stuck particles. |
| (e) `--jump=8s:T2` (mid-stream delta diff to another part of the match + interp-frame bump + particle teardown/re-emit) | Clean snap, no sliding, no orphan particles. **This is the Phase 2 primitive, tested in a file.** |

When (a) through (e) pass, Phase 2 swaps the transport from a file to `DollyStreamBuffer` (§2.2). The record bytes stay the same; only where they come from changes.

### 4.4 IPC schema (Collab-ready)

There are two channels between `DollyReplayServer.exe` and the bridge. Control goes over a protobuf named pipe, `\\.\pipe\dolly-replay-<gamepid>`. Data goes over an SPSC SHM ring of framed demo records.

```
Open{replay_path, replay_sha256, engine_sha256, filters}      → Opened{ticks, tick_interval, keyframe_stride, index_ms}
Play{rate} | Pause{} | Seek{seq, replay_tick, snap=true}      → SeekApplied{seq, server_tick, replay_tick, plan_ms}
SetFilter{seq, strip_classes[], particle_hide[]}              → FilterApplied{seq}
Status{server_tick, replay_tick, client_tick_ack, ring_fill}  (bridge → server at 10 Hz; drives pacing)
Session{session_id, role: owner|follower, epoch}              (Collab: owner's Seek/Play/Pause/rate are re-broadcast;
                                                               followers run their own local server and apply by seq/epoch)
```

`seq` is monotonic for each session, and `epoch` increases whenever ownership changes. Followers ignore anything stale. Replay state is derived entirely from (`replay_sha256`, `replay_tick`, `filters`), so two machines given the same commands produce the same picture without streaming entity data between them.

### 4.5 Seek latency budget (<150 ms target)

These are estimates; Phase 1 measures them.

| Stage | Estimate |
|---|---|
| Go plan: nearest keyframe + ≤63 delta ticks (≈9 ms) + client-mirror diff over ≤2.8 k entities (≈5 ms) + particle plan (≈2 ms) | ≈ 16 ms |
| SHM publish | <1 ms |
| Client picks up the next record (one tick at 64 Hz) | ≤ 16 ms |
| Client applies a large delta, about FullPacket-sized (200 KB) | ≈ 10–30 ms |
| Total | **≈ 40–80 ms** |

---

## 5. Blockers and risks

| # | Risk | Severity | Mitigation |
|---|---|---|---|
| R1 | The A2 offsets (`+0x48`, slot set) come from static analysis only and have not been checked live. | High until Phase 1 | Proof-gated swap; micro-demo first; never swap outside paused demo playback of our own stub. |
| R2 | `s2replay` keeps its internals unexported, its decoders are lossy (floats), `simtime` uses a 1/30 scale, kind 145 is mislabeled, and the create record's trailing uvarint is unknown. | Medium | Fork the minimum into `internal/s2` with raw-value decoders; keep the trailing uvarint verbatim. |
| R3 | The semantics of `non_transmitted_entities` (present in every message) are unknown. | Medium | Micro-demo cases (a)/(c) with the field copied versus regenerated versus omitted. |
| R4 | The demo was recorded on server build 6868 and the client is 6899. Valve can change serializers in any patch. | Low | Always encode with the replay's own SendTables (signon copied verbatim). The probe never assumes schema. |
| R5 | Fire-and-forget particle lifetimes are not in the demo. | Medium | Per-system lifetime table plus `SKIP_TO_TIME`; conservative 2 s default. |
| R6 | ActiveModifiers user-data format (time fields inside) is undecoded. | Medium | Decode in Phase 1; rebase together with entity times. |
| R7 | Player read-ahead queue depth is unmeasured. | Low | Static reading suggests one record per call; instrument `[+0x1ec..+0x1fc]` in Phase 1. |
| R8 | Anti-cheat posture. | Low | The swap happens only during local demo playback of a Dolly stub. That is the same in-process posture as the existing bridge, which already gates on demo state. Never active in online sessions. |
| R9 | RAM blow-up if states are kept decoded. | Medium | Wire-blob states with structural sharing (§3.3). |

**Go/No-Go: GO** on A2-Demo. Phase 1 exit gate:

1. The golden entity round-trip over all 104,605 messages passes.
2. Micro-demo cases (a)–(e) are visually signed off in Deadlock.
3. The index build takes ≤2 s and seek planning ≤20 ms on this machine.
4. The buffer swap is proven on the stub, with zero code patches.

---

## 6. Architecture review and Phase 1/2 contract refinements

The Phase 0 audit above is confirmed **GO** on Option A2-Demo (`IDemoBuffer*` pointer swap). Before Phase 1 implementation begins, six contract refinements are locked in to prevent subtle runtime races and desyncs in Phases 1–2:

1. **Zero `delta_from` desync between Go and C++ (`handed_server_tick` ownership).**
   - `DollyStreamBuffer` must **never** fabricate `server_tick` numbers silently behind the Go producer's back; doing so would shift `delta_from` relative to the next queued Go packet and corrupt `CNetworkGameClient`.
   - Instead, the SHM header carries an atomic `handed_server_tick` updated whenever `DollyStreamBuffer` begins serving a record to `CDemoPlayer`. When a seek arrives, Go diffs against the mirror state at `handed_server_tick` (accounting for any record already pulled into `CDemoPlayer`'s read-ahead queue) and emits the seek diff at `handed_server_tick + 1` with `delta_from = handed_server_tick`.
   - Keep ring prefill tight (1–2 ticks during playback; 0 ticks / strictly on-demand during pause or lock-step export). During lock-step export, no idle ticks are ever inserted.
2. **Paused-scrub semantics (freeze vs. interactive scrub).**
   - When the user pauses in Dolly, `CDemoPlayer` should remain genuinely paused so particles, cloth and cooldown shaders freeze cleanly (matching current `demo_pause` UX).
   - When the user drags the scrubber while paused, Dolly publishes the seek delta for `handed_server_tick + 1` and steps `CDemoPlayer` forward by 1–2 ticks before re-pausing, so the viewport updates to the exact target frame and immediately re-freezes.
3. **Leak-free teardown on unexpected `disconnect`.**
   - If the user runs `disconnect` or leaves the replay from Deadlock's UI before the bridge polls `IsPlaying == false`, `CDemoFile::Close` will invoke `slot 0` (deleting destructor) on `DollyStreamBuffer`.
   - `DollyStreamBuffer::slot0(flags)` must forward teardown to the saved original `IDemoBuffer*` if it has not yet been restored, clear the saved pointer atomically, and mark the stream closed (never freeing the Dolly-owned static/heap buffer prematurely and never leaking the engine's original `CDiskDemoBuffer`).
4. **Full string-table coverage & `ActiveModifiers` protobuf rebasing.**
   - Every keyframe and Micro-Demo opening `DEM_FullPacket` must reconstruct **all** dynamic string tables (`instancebaseline`, `AnimAssetData`, `EntityNames`, `CombatLogNames`, `ActiveModifiers`, precache tables), not just `ActiveModifiers`, because baselines and asset entries can be appended mid-match (`instancebaseline` had 62 mid-match updates in `143834373.dem`).
   - Verify whether `ActiveModifiers` user-data entries use `CDOTAModifierBuffTableEntry` / `base_modifier.proto` (already present in `s2replay/protocol/base_modifier.proto`) so creation timestamps can be rebased cleanly alongside entity `GameTime_t` fields.
   - Verify whether any `CNETMsg_SpawnGroup_Load` occurs after signon; if so, track spawn-group state in keyframes as well.
5. **Raw bit-passthrough encoder strategy (minimizing encoder surface).**
   - Storing entity fields as raw wire values means >95% of fields (including AG2 pose recipes, quantized floats with exotic flags like `flags=-8`, `qangle_precise`, `CUtlBinaryBlock`, and `VectorWS coord`) are **lossless bit-passthrough** without re-quantizing floats.
   - Only four categories are mathematically modified at encode time: `GameTime_t` (raw IEEE-754 `float32 + Δt`), `GameTick_t` + reviewed untyped tick uint32s (`+ Δticks`), `m_flAnimTime` (`simtime` raw uvarint — exact units verified in Phase 1), and `m_ubInterpolationFrame` (`(val + 1) & 3` on discontinuous jump).
6. **Authoritative `replay_tick` / `replay_time` in `bridge_win.cpp` + thread check.**
   - Because `CDemoPlayer` sees a monotonic `server_tick` while the replay jumps arbitrarily, `bridge_win.cpp` must publish `(replay_tick, replay_time)` from the `DollyReplayServer` SHM frame header (not `CDemoPlayer::GetDemoTick()`) whenever Fast Replay Mode is active, keeping camera splines, weather hero tracks (`DLYTRK03`), kill markers and the Studio playhead aligned to true match time.
   - Before Phase 2 pointer-swap implementation, verify statically that `CDemoPlayer::InternalReadPacket` (`0x2b240`) and `0x2ca60` run exclusively on the game main thread (no async prefetch worker calling `IDemoBuffer`).
     - **Result (static, `engine2.dll` 6899, read-only):** `0x2b240` has exactly one caller, `CDemoPlayer` slot 22 (`0x2b1b0`, ReadPacket). `0x2ca60` is called only from inside `0x2b240` (`0x2b86c`) and from `CDemoPlayer` slot 24 (`0x2c8a0`). Neither function, nor slots 22/24, is referenced as data anywhere except the `CDemoPlayer` vtable (`0x4d8f38`, `0x4d8f48`): no `lea` of their addresses, no job, thread-pool or callback registration. Slots 22 and 24 are called virtually from `CNetworkGameClient` slot 22 (`0x63c20`) and from the broadcast path `0x10e170` (reached from a `CNetworkClientService` method, `0x1ce5b0`). `0x63c20` is called only from `0x1d1c90` and `0x1d1f20`, which `0x1cfd50` registers as the `CNetworkClientService` `OnClientAdvanceTick` / `OnClientPostAdvanceTick` listeners. All `IDemoBuffer` reads therefore happen on the client tick that also applies the decoded packets. Nothing prefetches the buffer asynchronously. The bridge swaps the pointer from its worker thread only while the player is paused and the read queue is empty (`[+0x1f8] == -1`), using one CAS.
     - The header reader also uses slot 5 (`SeekGet`): it skips an unknown command's payload with a relative seek of its size (`dl=0`). `DollyStreamBuffer` allows forward seeks inside the current record and refuses (and counts) backward ones.
   - For Phase 1 manual parity signoff in Deadlock (client build 6899), generate the Micro-Demo from a replay build that Deadlock 6899 already opens cleanly via `playdemo`.

## 7. Phase 2: live stream (implemented, not yet run in game)

| Piece | Where |
|---|---|
| Ring and pipe ABI | `native/replay_server/internal/ipc/ring.go`, `protocol.go`; `native/include/dolly_replay_stream.hpp` (static-asserted); `dolly/replay_stream.py` (`HEADER`) |
| Session (seek, play, pause, step, loop, filter, export) | `native/replay_server/internal/stream/session.go`; encoder in `internal/microdemo/live.go` |
| CLI | `DollyReplayServer serve <in.dem> --pid <pid> --stub <stub.dem> [--pipe] [--shm]`; built by `tools/build_replay_server.py` |
| Stream buffer and gate | `native/src/dolly_replay_stream.cpp` (portable), `native/src/dolly_replay_stream_win.cpp` (mapping, swap, restore), `native/src/bridge_win.cpp` (poll, clock) |
| Profile | `engine.replay_stream` in `native/profiles/deadlock-2026-12-06-6899-complete.json`, generated into `native/include/dolly_replay_stream_generated.hpp` |

**Shared memory** `Local\DollyReplayRing_<pid>`: a 4096-byte header (layout in `ring.go`) followed by an 8 MiB power-of-two ring. `write_pos` and `read_pos` are monotonic byte offsets. Each record is a 24-byte envelope `{total_bytes, server_tick, replay_tick, replay_time_bits, seek_seq, flags}` plus the framed PBDEMS2 record, padded to 8 bytes. The consumer copies a record and commits it with a CAS on `read_pos`. The server discards unread records by CAS-ing `read_pos` up to `write_pos` and bumping `ring_generation`. Every record ends up either handed or discarded, so `handed_server_tick` is exact without a lock.

**Stub**: the signon is copied verbatim, except `server_start_tick = base = max(last_tick + offset + 6400, 64000)`. For `143834373.dem` the base is 114,293, so every seek moves time forward. The opening frame at replay tick 0 (`DEM_Packet` + `DEM_FullPacket`) follows, then 15 s of idle ticks (`net_Tick` + empty delta).

**Attach**: the bridge publishes the original buffer's `TellGet` (`[[buffer+8]+0x10]`) and the demo tick, then sets `stream_attached`. The server maps that offset to the last stub packet read, which gives `handed_server_tick` and the next demo tick.

**Seek**:
1. Discard unread records.
2. Rewind the encoder to the snapshot taken after the last claimed record: string tables, particle mirror, time shift and template are restored, and entities are rebuilt with `StateAt`.
3. Emit one diff at `handed_server_tick + 1` with `delta_from = handed_server_tick`.

Related cases:
- Pause discards the lead the same way.
- A filter change re-sends the current tick, filtering each side with its own mask.
- Loops are emitted in order without a discard.
- Only `svc_UserCmds` is stripped from packets.

**Empty ring**: `DollyStreamBuffer` returns an empty `DEM_Packet` one demo tick after the last one it handed and increments `stall_count`. The packet carries no server tick. The server stamps later records after `handed_demo_tick`, so the player's tick gate keeps pacing them.

**Swap gate** (`check_swap`). The pointer is swapped only when all of these hold:
- The ring is armed and was never attached or detached before.
- The engine hash has a compiled profile.
- The player has the `CDemoPlayer` vtable.
- The demo name equals the stub name.
- The player is paused.
- The `[player+0x48]` vtable is `CDiskDemoBuffer` or `CRealMemoryDemoBuffer`.
- The read queue is empty.
- The 89 header-reader bytes at `0x2ca90` match.

The swap is one CAS on `[player+0x48]`. The result goes to `client_status`.

**Teardown**: `CDemoFile::Close` calls slot 0 on the stream. It forwards the deleting destructor, with the engine's flags, to the saved original exactly once and marks the stream closed. The static stream object is never freed. The bridge restores the pointer itself only while the player is paused (server closing, bridge teardown). If the server dies during playback, the stream keeps serving stall records until the demo is stopped.

**Not yet verified in game**:
- the swap itself
- `TellGet` being an absolute file offset for `CDiskDemoBuffer`
- the packet path accepting the stall record
- read-ahead depth (R7)
