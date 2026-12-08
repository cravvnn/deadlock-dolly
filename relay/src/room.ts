// Stage Mode collab room.
//
// RoomLogic is a plain state machine with no Cloudflare dependencies: it sees
// sockets through the small PeerSocket interface and persistence through
// RoomStore, so it runs unchanged under Vitest. CollabRoom (bottom of file) is
// the thin Durable Object wrapper that wires it to the WebSocket Hibernation
// API and DO SQLite storage.
//
// Where state lives:
//   - Per-peer identity, role, presence fields and held soft-locks live in the
//     socket attachment (serializeAttachment), so they survive hibernation
//     without touching storage.
//   - Canonical LWW-Map entries and room metadata live in DO SQLite, written
//     only on real mutations (join, op, snapshot, workshop). Presence never
//     writes storage.
//   - Rate buckets are in memory only; losing them on hibernation is harmless
//     because hibernation only happens when the room is idle.

import { DurableObject } from "cloudflare:workers";
import {
  CLOSE_BAD_PASSCODE,
  CLOSE_BAD_REQUEST,
  CLOSE_KICKED,
  CLOSE_NO_ROOM,
  CLOSE_NORMAL,
  CLOSE_RATE_LIMITED,
  CLOSE_ROOM_EXISTS,
  CLOSE_ROOM_FULL,
  CLOSE_TOO_LARGE,
  IDLE_CLEANUP_MS,
  LOCK_TTL_MS,
  MAX_ACTIVITY_LENGTH,
  MAX_CLOCK_SKEW_MS,
  MAX_LOCKS_PER_PEER,
  MAX_MAP_LENGTH,
  MAX_MESSAGE_BYTES,
  MAX_NAME_LENGTH,
  MAX_PASSCODE_LENGTH,
  MAX_PEERS,
  MAX_PENDING_SOCKETS,
  MAX_POSE_BYTES,
  MAX_REASON_LENGTH,
  MAX_SOCKETS,
  MAX_STATE_BYTES,
  MAX_STATE_KEYS,
  PEER_PALETTE,
  PROTOCOL_VERSION,
  RATE_BUCKET_CAPACITY,
  RATE_MAX_DROPPED,
  RATE_REFILL_PER_SEC,
  STATE_CHUNK_BYTES,
  chunkOps,
  chunkState,
  clampString,
  compareHlc,
  encode,
  encodedBytes,
  entryBytes,
  exceedsChunk,
  isDefaultRole,
  isValidKey,
  lockUidForKey,
  messageTooLarge,
  normalizeRoomCode,
  opBytes,
  parseOp,
  parseState,
  parseUid,
  type DefaultRole,
  type Entry,
  type ErrorCode,
  type LockInfo,
  type Op,
  type PeerInfo,
  type Role,
} from "./protocol";

// ---- Seams -----------------------------------------------------------------

/** The subset of the Workers WebSocket API the room uses. */
export interface PeerSocket {
  send(data: string): void;
  close(code?: number, reason?: string): void;
  serializeAttachment(value: unknown): void;
  deserializeAttachment(): unknown;
}

export interface RoomMeta {
  room: string;
  map: string;
  default_role: DefaultRole;
  /** Hex SHA-256 of salt||passcode, or "" for an open room. */
  pass_hash: string;
  /** Hex 16-byte salt, or "" for an open room. */
  pass_salt: string;
  next_peer_id: number;
  created_at: number;
}

export interface RoomStore {
  loadMeta(): RoomMeta | null;
  saveMeta(meta: RoomMeta): void;
  loadEntries(): Map<string, Entry>;
  putEntries(entries: Iterable<[string, Entry]>): void;
  replaceEntries(entries: Map<string, Entry>): void;
  /** Wipe everything (metadata, entries, alarm). */
  clear(): Promise<void>;
  setAlarm(at: number): Promise<void>;
  deleteAlarm(): Promise<void>;
}

export interface RoomDeps {
  sockets(): PeerSocket[];
  store: RoomStore;
  now?: () => number;
  randomBytes?: (n: number) => Uint8Array;
}

export interface PeerAttachment {
  v: 1;
  room: string;
  joined: boolean;
  /** When the socket was accepted (ms epoch); the oldest pre-hello socket is evicted first. */
  opened_at: number;
  peer_id: number;
  name: string;
  role: Role;
  color: number;
  selected_uid: number;
  dragging_uid: number;
  follow_peer_id: number;
  activity: string;
  /** Held soft-locks: uid (decimal string) -> expires_at (ms epoch). */
  locks: Record<string, number>;
}

interface Bucket {
  tokens: number;
  last: number;
  dropped: number;
}

interface Peer {
  ws: PeerSocket;
  a: PeerAttachment;
}

type Frame = Record<string, unknown>;

// ---- Passcode hashing --------------------------------------------------------

const textEncoder = new TextEncoder();

function toHex(bytes: Uint8Array): string {
  let s = "";
  for (const b of bytes) s += b.toString(16).padStart(2, "0");
  return s;
}

function fromHex(hex: string): Uint8Array {
  const out = new Uint8Array(hex.length >>> 1);
  for (let i = 0; i < out.length; i++) out[i] = parseInt(hex.slice(i * 2, i * 2 + 2), 16);
  return out;
}

export async function hashPasscode(saltHex: string, passcode: string): Promise<string> {
  const salt = fromHex(saltHex);
  const pass = textEncoder.encode(passcode);
  const buf = new Uint8Array(salt.length + pass.length);
  buf.set(salt, 0);
  buf.set(pass, salt.length);
  return toHex(new Uint8Array(await crypto.subtle.digest("SHA-256", buf)));
}

/** Constant-time comparison of two equal-format hex digests. */
export function timingSafeEqualHex(a: string, b: string): boolean {
  const x = fromHex(a);
  const y = fromHex(b);
  let diff = x.length ^ y.length;
  const n = Math.max(x.length, y.length);
  for (let i = 0; i < n; i++) diff |= (x[i] ?? 0) ^ (y[i] ?? 0);
  return diff === 0;
}

function defaultRandomBytes(n: number): Uint8Array {
  return crypto.getRandomValues(new Uint8Array(n));
}

// ---- Room state machine ------------------------------------------------------

export class RoomLogic {
  private meta: RoomMeta | null | undefined = undefined; // undefined = not loaded yet
  private entries: Map<string, Entry> | null = null; // null = not loaded yet
  private bytes: number | null = null; // encoded size of `entries`; null = not computed yet
  private readonly buckets = new WeakMap<PeerSocket, Bucket>();
  private readonly departed = new WeakSet<PeerSocket>();
  private readonly now: () => number;
  private readonly randomBytes: (n: number) => Uint8Array;

  constructor(private readonly deps: RoomDeps) {
    this.now = deps.now ?? Date.now;
    this.randomBytes = deps.randomBytes ?? defaultRandomBytes;
  }

  // ---- socket lifecycle ----

  /**
   * Call before accepting a new socket. When the room is at its socket
   * ceiling, the oldest socket that never sent hello is evicted so idle
   * pre-hello sockets cannot lock real joiners out. Returns false only when
   * no room could be made.
   */
  async makeRoomForSocket(): Promise<boolean> {
    const live = this.deps.sockets().filter((ws) => !this.departed.has(ws));
    const pending: { ws: PeerSocket; openedAt: number }[] = [];
    for (const ws of live) {
      const a = this.attachment(ws);
      if (!a?.joined) pending.push({ ws, openedAt: a?.opened_at ?? 0 });
    }
    if (live.length < MAX_SOCKETS && pending.length < MAX_PENDING_SOCKETS) return true;
    pending.sort((x, y) => x.openedAt - y.openedAt);
    const oldest = pending[0];
    if (!oldest) return false;
    await this.forceClose(oldest.ws, CLOSE_BAD_REQUEST, "hello_timeout");
    return true;
  }

  /** Call right after acceptWebSocket(); marks the socket as pending hello. */
  onOpen(ws: PeerSocket, room: string): void {
    const a: PeerAttachment = {
      v: 1,
      room,
      joined: false,
      opened_at: this.now(),
      peer_id: 0,
      name: "",
      role: "viewer",
      color: 0,
      selected_uid: 0,
      dragging_uid: 0,
      follow_peer_id: 0,
      activity: "",
      locks: {},
    };
    ws.serializeAttachment(a);
  }

  async onMessage(ws: PeerSocket, data: string | ArrayBuffer): Promise<void> {
    if (this.departed.has(ws)) return;
    const tooLarge = typeof data === "string" ? messageTooLarge(data) : data.byteLength > MAX_MESSAGE_BYTES;
    if (tooLarge) {
      this.error(ws, "too_large", "Message exceeds 256 KiB");
      await this.forceClose(ws, CLOSE_TOO_LARGE, "too_large");
      return;
    }
    if (!this.takeToken(ws)) {
      await this.onRateLimited(ws, data);
      return;
    }
    if (typeof data !== "string") {
      this.error(ws, "bad_frame", "Binary frames are not supported");
      return;
    }

    let msg: Frame;
    try {
      const parsed: unknown = JSON.parse(data);
      if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) throw new Error("not an object");
      msg = parsed as Frame;
    } catch {
      this.error(ws, "bad_request", "Frame is not a JSON object");
      return;
    }
    const a = this.attachment(ws);
    if (!a) {
      this.error(ws, "bad_frame", "Unknown socket");
      return;
    }

    switch (msg.t) {
      case "ping":
        this.send(ws, { t: "pong", ts: msg.ts ?? null });
        return;
      case "hello":
        if (a.joined) {
          this.error(ws, "already_joined", "Already joined");
          return;
        }
        await this.onHello(ws, a, msg);
        return;
    }
    if (!a.joined) {
      this.error(ws, "not_joined", "Send hello first");
      return;
    }
    switch (msg.t) {
      case "op":
        return this.onOp(ws, a, msg);
      case "snapshot_push":
        return this.onSnapshotPush(ws, a, msg);
      case "presence":
        return this.onPresence(ws, a, msg);
      case "lock":
        return this.onLock(ws, a, msg);
      case "role":
        return this.onRole(ws, a, msg);
      case "workshop":
        return this.onWorkshop(ws, a, msg);
      case "kick":
        return await this.onKick(ws, a, msg);
      case "summon":
        return this.onSummon(ws, a, msg);
      default:
        this.error(ws, "bad_request", `Unknown frame type: ${String(msg.t)}`);
    }
  }

  /**
   * A frame arrived with the bucket empty. Clients follow each request with
   * a barrier ping and treat errors seen before its pong as that request's
   * refusals, so a dropped request must never be silent: pings are always
   * answered (in order), and dropped mutating frames get a rate_limited
   * error (ops name their keys so only those roll back). Presence is
   * dropped quietly; an error there would be pinned on an unrelated request.
   */
  private async onRateLimited(ws: PeerSocket, data: string | ArrayBuffer): Promise<void> {
    if ((this.buckets.get(ws)?.dropped ?? 0) >= RATE_MAX_DROPPED) {
      await this.forceClose(ws, CLOSE_RATE_LIMITED, "rate_limited");
      return;
    }
    if (typeof data !== "string") return;
    let msg: Frame;
    try {
      const parsed: unknown = JSON.parse(data);
      if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) return;
      msg = parsed as Frame;
    } catch {
      return;
    }
    const text = "Too many messages; slow down";
    switch (msg.t) {
      case "ping":
        this.send(ws, { t: "pong", ts: msg.ts ?? null });
        return;
      case "op": {
        const keys = new Set<string>();
        if (Array.isArray(msg.ops)) {
          for (const raw of msg.ops) {
            const key = raw && typeof raw === "object" ? (raw as Frame).key : undefined;
            if (isValidKey(key)) keys.add(key);
          }
        }
        this.error(ws, "rate_limited", text, { keys: [...keys] });
        return;
      }
      case "snapshot_push":
      case "lock":
      case "hello":
        this.error(ws, "rate_limited", text);
        return;
    }
  }

  /** webSocketClose / webSocketError. Idempotent. */
  async onClose(ws: PeerSocket): Promise<void> {
    await this.depart(ws);
  }

  /** DO alarm: wipe the room if it is still empty. */
  async onAlarm(): Promise<void> {
    if (this.peers().length > 0) return;
    await this.deps.store.clear();
    this.meta = undefined;
    this.entries = null;
    this.bytes = null;
  }

  // ---- hello ----

  private async onHello(ws: PeerSocket, a: PeerAttachment, msg: Frame): Promise<void> {
    if (msg.v !== undefined && msg.v !== PROTOCOL_VERSION) {
      this.reject(ws, "bad_version", `Unsupported protocol version (relay speaks v${PROTOCOL_VERSION})`, CLOSE_BAD_REQUEST);
      return;
    }
    const passcode = typeof msg.passcode === "string" ? msg.passcode.slice(0, MAX_PASSCODE_LENGTH) : "";
    const name = clampString(msg.name, MAX_NAME_LENGTH);
    const map = clampString(msg.map, MAX_MAP_LENGTH);

    if (msg.create === true) {
      // Do every await first, then make all decisions synchronously so two
      // racing hellos cannot both pass the checks.
      const prior = this.loadMeta();
      const priorMatches = prior ? await this.passcodeMatches(prior, passcode) : false;
      let salt = "";
      let hash = "";
      if (passcode) {
        salt = toHex(this.randomBytes(16));
        hash = await hashPasscode(salt, passcode);
      }
      if (this.departed.has(ws)) return;
      if (this.peers().length > 0) {
        this.reject(ws, "room_exists", "A room with this code is already active", CLOSE_ROOM_EXISTS);
        return;
      }
      const current = this.loadMeta();
      let meta: RoomMeta;
      if (current && current === prior && priorMatches) {
        // The previous host coming back to an idle room: keep its state.
        meta = { ...current };
        if (map) meta.map = map;
        if (isDefaultRole(msg.default_role)) meta.default_role = msg.default_role;
      } else {
        // Fresh room (or an idle stale one nobody can reclaim): start clean.
        this.entries = new Map();
        this.bytes = 0;
        this.deps.store.replaceEntries(this.entries);
        meta = {
          room: a.room,
          map,
          default_role: isDefaultRole(msg.default_role) ? msg.default_role : "editor",
          pass_hash: hash,
          pass_salt: salt,
          next_peer_id: 1,
          created_at: this.now(),
        };
      }
      await this.admit(ws, a, meta, name, "host");
      return;
    }

    const prior = this.loadMeta();
    if (!prior) {
      this.reject(ws, "no_room", "No room with this code", CLOSE_NO_ROOM);
      return;
    }
    const ok = await this.passcodeMatches(prior, passcode);
    if (this.departed.has(ws)) return;
    if (!ok) {
      this.reject(ws, "bad_passcode", "Wrong passcode", CLOSE_BAD_PASSCODE);
      return;
    }
    const meta = this.loadMeta();
    if (!meta) {
      this.reject(ws, "no_room", "No room with this code", CLOSE_NO_ROOM);
      return;
    }
    // The room may have been wiped and re-created (with a different passcode)
    // while the hash was being computed; the check above was against `prior`.
    if (meta.pass_hash !== prior.pass_hash || meta.pass_salt !== prior.pass_salt) {
      this.reject(ws, "bad_passcode", "Wrong passcode", CLOSE_BAD_PASSCODE);
      return;
    }
    const live = this.peers();
    if (live.length >= MAX_PEERS) {
      this.reject(ws, "room_full", `Room is full (${MAX_PEERS} peers)`, CLOSE_ROOM_FULL);
      return;
    }
    let role: Role;
    if (live.length === 0) role = "host"; // nobody left to own the room
    else if (msg.want_role === "viewer") role = "viewer";
    else role = meta.default_role;
    await this.admit(ws, a, { ...meta }, name, role);
  }

  private async passcodeMatches(meta: RoomMeta, passcode: string): Promise<boolean> {
    if (!meta.pass_hash) return passcode === "";
    const candidate = await hashPasscode(meta.pass_salt, passcode);
    return timingSafeEqualHex(candidate, meta.pass_hash);
  }

  private async admit(ws: PeerSocket, a: PeerAttachment, meta: RoomMeta, name: string, role: Role): Promise<void> {
    const live = this.peers();
    const peerId = meta.next_peer_id;
    meta.next_peer_id = peerId + 1;
    this.saveMeta(meta);

    const used = new Set(live.map((p) => p.a.color));
    const color = PEER_PALETTE.find((c) => !used.has(c)) ?? PEER_PALETTE[(peerId - 1) % PEER_PALETTE.length]!;

    a.joined = true;
    a.peer_id = peerId;
    a.name = name || `Peer ${peerId}`;
    a.role = role;
    a.color = color;
    a.activity = "Idle";
    a.locks = {};
    ws.serializeAttachment(a);

    // A state too large for one frame goes out as welcome + snapshot merges.
    const [first, ...rest] = chunkState(this.loadEntries());
    this.send(ws, {
      t: "welcome",
      v: PROTOCOL_VERSION,
      room: meta.room,
      peer_id: peerId,
      role,
      color,
      map: meta.map,
      default_role: meta.default_role,
      peers: this.peerList(),
      locks: this.locksMap(),
      state: first,
    });
    for (const state of rest) this.send(ws, { t: "snapshot", state });
    this.broadcast(this.peersFrame(), ws);
    if (live.length === 0) await this.deps.store.deleteAlarm();
  }

  // ---- state mutations ----

  private onOp(ws: PeerSocket, a: PeerAttachment, msg: Frame): void {
    if (a.role === "viewer") {
      this.error(ws, "read_only", "Viewers cannot edit");
      return;
    }
    if (!Array.isArray(msg.ops)) {
      this.error(ws, "bad_request", "op.ops must be an array");
      return;
    }
    const maxTs = this.now() + MAX_CLOCK_SKEW_MS;
    const locks = this.lockHolders();
    const entries = this.loadEntries();
    let bytes = this.stateBytes();
    const changed = new Map<string, Entry>();
    const accepted: Op[] = [];
    const lockedUids = new Set<number>();
    const badKeys: string[] = [];
    const bigKeys: string[] = [];
    const fullKeys: string[] = [];

    const canWriteKey = (key: string): boolean => {
      if (key === "stage:timeline_push") return a.role === "host";
      if (key.startsWith("tl:")) {
        const owner = parseUid(key.split(":")[1]);
        if (owner <= 0) return false;
        return owner === a.peer_id || a.role === "host";
      }
      return true;
    };

    for (const raw of msg.ops) {
      const op = parseOp(raw);
      if (!op) continue;
      if (!canWriteKey(op.key)) {
        badKeys.push(op.key);
        continue;
      }
      const uid = lockUidForKey(op.key);
      if (uid && a.role !== "host") {
        const holder = locks.get(uid);
        if (holder && holder.peer_id !== a.peer_id) {
          lockedUids.add(uid);
          continue;
        }
      }
      // Stamps must be the sender's own and not run ahead of the room clock,
      // or one peer could win every future edit.
      if (op.hlc[2] !== a.peer_id || op.hlc[0] > maxTs) {
        badKeys.push(op.key);
        continue;
      }
      if (exceedsChunk(opBytes(op))) {
        bigKeys.push(op.key);
        continue;
      }
      const cur = entries.get(op.key);
      if (cur && compareHlc(op.hlc, cur.hlc) <= 0) continue; // stale: canonical already newer
      const entry: Entry = { hlc: op.hlc, value: op.value, deleted: op.deleted };
      const delta = entryBytes(op.key, entry) - (cur ? entryBytes(op.key, cur) : 0);
      if ((!cur && entries.size >= MAX_STATE_KEYS) || bytes + delta > MAX_STATE_BYTES) {
        fullKeys.push(op.key);
        continue;
      }
      entries.set(op.key, entry);
      changed.set(op.key, entry);
      accepted.push(op);
      bytes += delta;
    }
    this.bytes = bytes;

    if (changed.size > 0) this.deps.store.putEntries(changed);
    for (const ops of chunkOps(accepted)) this.broadcast({ t: "op", from: a.peer_id, ops }, ws);
    if (lockedUids.size > 0) {
      this.error(ws, "locked", "Some ops target objects locked by another peer", { uids: [...lockedUids] });
    }
    if (badKeys.length > 0) {
      this.error(ws, "bad_request", "Ops must carry the sender's peer id and a current clock", { keys: badKeys });
    }
    if (badKeys.length > 0) {
      this.error(ws, "bad_request", "Some keys require host permission or a valid timeline owner", { keys: badKeys });
    }
    if (bigKeys.length > 0) {
      this.error(ws, "too_large", `A single value may not exceed ${STATE_CHUNK_BYTES} bytes`, { keys: bigKeys });
    }
    if (fullKeys.length > 0) this.stateFull(ws, fullKeys);
  }

  private onSnapshotPush(ws: PeerSocket, a: PeerAttachment, msg: Frame): void {
    if (a.role === "viewer") {
      this.error(ws, "read_only", "Viewers cannot push snapshots");
      return;
    }
    const entries = this.loadEntries();
    if (a.role !== "host" && entries.size > 0) {
      this.error(ws, "not_host", "Only the host can push a snapshot into a non-empty room");
      return;
    }
    const incoming = parseState(msg.state);
    if (!incoming) {
      this.error(ws, "bad_request", "snapshot_push.state must be an object");
      return;
    }

    const replace = msg.replace === true && a.role === "host";
    const maxTs = this.now() + MAX_CLOCK_SKEW_MS;
    // A non-host seeding an empty room still has to respect other peers' locks.
    const locks = a.role === "host" ? null : this.lockHolders();
    const lockedUids = new Set<number>();
    const badKeys: string[] = [];
    const bigKeys: string[] = [];
    const usable = new Map<string, { entry: Entry; size: number }>();
    for (const [key, entry] of incoming) {
      if (entry.hlc[0] > maxTs) continue; // future-stamped: dropped, as on the LAN host
      if (key === "stage:timeline_push" && a.role !== "host") {
        badKeys.push(key);
        continue;
      }
      if (key.startsWith("tl:")) {
        const owner = parseUid(key.split(":")[1]);
        if (owner <= 0 || (owner !== a.peer_id && a.role !== "host")) {
          badKeys.push(key);
          continue;
        }
      }
      const size = entryBytes(key, entry);
      if (exceedsChunk(size)) {
        bigKeys.push(key);
        continue;
      }
      if (locks) {
        const uid = lockUidForKey(key);
        const holder = uid ? locks.get(uid) : undefined;
        if (holder && holder.peer_id !== a.peer_id) {
          lockedUids.add(uid);
          continue;
        }
      }
      usable.set(key, { entry, size });
    }

    const fullKeys: string[] = [];
    if (replace) {
      let total = 0;
      for (const { size } of usable.values()) total += size;
      if (usable.size > MAX_STATE_KEYS || total > MAX_STATE_BYTES) {
        this.stateFull(ws, [...usable.keys()]);
        return;
      }
      const next = new Map<string, Entry>();
      for (const [key, { entry }] of usable) next.set(key, entry);
      this.entries = next;
      this.bytes = total;
      this.deps.store.replaceEntries(next);
    } else {
      let bytes = this.stateBytes();
      const changed = new Map<string, Entry>();
      for (const [key, { entry, size }] of usable) {
        const cur = entries.get(key);
        if (cur && compareHlc(entry.hlc, cur.hlc) <= 0) continue;
        const delta = size - (cur ? entryBytes(key, cur) : 0);
        if ((!cur && entries.size >= MAX_STATE_KEYS) || bytes + delta > MAX_STATE_BYTES) {
          fullKeys.push(key);
          continue;
        }
        entries.set(key, entry);
        changed.set(key, entry);
        bytes += delta;
      }
      this.bytes = bytes;
      if (changed.size > 0) this.deps.store.putEntries(changed);
    }

    chunkState(this.loadEntries()).forEach((state, i) => {
      this.broadcast(replace && i === 0 ? { t: "snapshot", state, replace: true } : { t: "snapshot", state }, ws);
    });
    if (lockedUids.size > 0) {
      this.error(ws, "locked", "Some entries target objects locked by another peer", { uids: [...lockedUids] });
    }
    if (badKeys.length > 0) {
      this.error(ws, "bad_request", "Some keys require host permission or a valid timeline owner", { keys: badKeys });
    }
    if (bigKeys.length > 0) {
      this.error(ws, "too_large", `A single value may not exceed ${STATE_CHUNK_BYTES} bytes`, { keys: bigKeys });
    }
    if (fullKeys.length > 0) this.stateFull(ws, fullKeys);
  }

  private stateFull(ws: PeerSocket, keys: string[]): void {
    this.error(ws, "state_full", `Room state is limited to ${MAX_STATE_KEYS} keys and ${MAX_STATE_BYTES} bytes`, { keys });
  }

  // ---- ephemeral presence (no storage writes) ----

  private poseTooLarge(ws: PeerSocket, pose: unknown): boolean {
    if (encodedBytes(pose) <= MAX_POSE_BYTES) return false;
    this.error(ws, "bad_request", `pose may not exceed ${MAX_POSE_BYTES} bytes`);
    return true;
  }

  private onPresence(ws: PeerSocket, a: PeerAttachment, msg: Frame): void {
    const pose = msg.pose ?? null;
    if (this.poseTooLarge(ws, pose)) return;
    a.selected_uid = parseUid(msg.selected_uid);
    a.dragging_uid = parseUid(msg.dragging_uid);
    a.follow_peer_id = parseUid(msg.follow_peer_id);
    a.activity = clampString(msg.activity, MAX_ACTIVITY_LENGTH, a.activity);
    let renamed = false;
    if (typeof msg.name === "string") {
      const nextName = clampString(msg.name, MAX_NAME_LENGTH, "");
      if (nextName && nextName !== a.name) {
        a.name = nextName;
        renamed = true;
      }
    }

    const now = this.now();
    let renewedVisibly = false;
    this.pruneLocks(a, now);
    const key = String(a.dragging_uid);
    const held = a.dragging_uid ? a.locks[key] : undefined;
    if (held !== undefined) {
      const next = now + LOCK_TTL_MS;
      // Only re-announce when the lease moved meaningfully, to keep traffic low.
      renewedVisibly = next - held >= LOCK_TTL_MS / 3;
      a.locks[key] = next;
    }
    ws.serializeAttachment(a);

    const frame: Frame = {
      t: "presence",
      from: a.peer_id,
      pose,
      selected_uid: a.selected_uid,
      dragging_uid: a.dragging_uid,
      follow_peer_id: a.follow_peer_id,
      activity: a.activity,
    };
    const clampTime = (v: unknown): number | undefined =>
      typeof v === "number" && Number.isFinite(v) && v >= 0 && v <= 86400 ? v : undefined;
    const playhead = clampTime(msg.playhead_s);
    if (playhead !== undefined) frame.playhead_s = playhead;
    const duration = clampTime(msg.duration_s);
    if (duration !== undefined) frame.duration_s = duration;
    if (typeof msg.playing === "boolean") frame.playing = msg.playing;
    if (typeof msg.loop === "boolean") frame.loop = msg.loop;
    if (typeof msg.clean_view === "boolean") frame.clean_view = msg.clean_view;

    this.broadcast(frame, ws);
    if (renamed) this.broadcast(this.peersFrame());
    if (renewedVisibly) this.broadcast(this.locksFrame());
  }

  // ---- soft locks ----

  private pruneLocks(a: PeerAttachment, now: number): void {
    const pruned: Record<string, number> = {};
    for (const [uid, exp] of Object.entries(a.locks)) if (exp > now) pruned[uid] = exp;
    a.locks = pruned;
  }

  private onLock(ws: PeerSocket, a: PeerAttachment, msg: Frame): void {
    const uid = parseUid(msg.uid);
    if (!uid) {
      this.error(ws, "bad_request", "lock.uid must be a positive integer");
      return;
    }
    if (msg.action !== "acquire" && msg.action !== "release") {
      this.error(ws, "bad_request", "lock.action must be acquire or release");
      return;
    }
    if (a.role === "viewer") {
      this.error(ws, "read_only", "Viewers cannot lock objects");
      return;
    }
    const key = String(uid);
    const now = this.now();
    const holder = this.peers().find((p) => p.ws !== ws && (p.a.locks[key] ?? 0) > now);

    if (msg.action === "acquire") {
      if (holder && a.role !== "host") {
        this.error(ws, "locked", `Locked by ${holder.a.name}`, { uid, peer_id: holder.a.peer_id });
        return;
      }
      // The attachment must stay under the 2 KiB serializeAttachment limit.
      this.pruneLocks(a, now);
      if (a.locks[key] === undefined && Object.keys(a.locks).length >= MAX_LOCKS_PER_PEER) {
        this.error(ws, "state_full", `A peer may hold at most ${MAX_LOCKS_PER_PEER} locks`, { uid });
        return;
      }
      if (holder) {
        delete holder.a.locks[key]; // host override
        holder.ws.serializeAttachment(holder.a);
      }
      a.locks[key] = now + LOCK_TTL_MS;
      ws.serializeAttachment(a);
      this.broadcast(this.locksFrame());
      return;
    }

    // release
    if (holder && a.role !== "host") {
      this.error(ws, "locked", `Locked by ${holder.a.name}`, { uid, peer_id: holder.a.peer_id });
      return;
    }
    let removed = false;
    if (holder) {
      delete holder.a.locks[key];
      holder.ws.serializeAttachment(holder.a);
      removed = true;
    }
    const own = a.locks[key];
    if (own !== undefined) {
      if (own > now) removed = true;
      delete a.locks[key];
      ws.serializeAttachment(a);
    }
    if (removed) this.broadcast(this.locksFrame());
  }

  // ---- host controls ----

  private requireHost(ws: PeerSocket, a: PeerAttachment): boolean {
    if (a.role === "host") return true;
    this.error(ws, "not_host", "Only the host can do that");
    return false;
  }

  private onRole(ws: PeerSocket, a: PeerAttachment, msg: Frame): void {
    if (!this.requireHost(ws, a)) return;
    const target = this.findPeer(parseUid(msg.target_peer_id));
    if (!target) {
      this.error(ws, "no_peer", "No such peer");
      return;
    }
    if (target.a.role === "host") {
      this.error(ws, "bad_role", "The host cannot be demoted");
      return;
    }
    if (!isDefaultRole(msg.role)) {
      this.error(ws, "bad_role", "Role must be editor or viewer");
      return;
    }
    target.a.role = msg.role;
    const locksChanged = msg.role === "viewer" && this.dropLocks(target.a);
    target.ws.serializeAttachment(target.a);
    this.broadcast(this.peersFrame());
    if (locksChanged) this.broadcast(this.locksFrame());
  }

  private onWorkshop(ws: PeerSocket, a: PeerAttachment, msg: Frame): void {
    if (!this.requireHost(ws, a)) return;
    if (!isDefaultRole(msg.default_role)) {
      this.error(ws, "bad_role", "default_role must be editor or viewer");
      return;
    }
    const meta = this.loadMeta();
    if (meta && meta.default_role !== msg.default_role) {
      this.saveMeta({ ...meta, default_role: msg.default_role });
    }
    let locksChanged = false;
    if (msg.apply_to_existing === true) {
      for (const p of this.peers()) {
        if (p.ws === ws || p.a.role === "host") continue;
        p.a.role = msg.default_role;
        if (msg.default_role === "viewer" && this.dropLocks(p.a)) locksChanged = true;
        p.ws.serializeAttachment(p.a);
      }
    }
    this.broadcast(this.peersFrame());
    if (locksChanged) this.broadcast(this.locksFrame());
  }

  private async onKick(ws: PeerSocket, a: PeerAttachment, msg: Frame): Promise<void> {
    if (!this.requireHost(ws, a)) return;
    const target = this.findPeer(parseUid(msg.target_peer_id));
    if (!target) {
      this.error(ws, "no_peer", "No such peer");
      return;
    }
    if (target.ws === ws) {
      this.error(ws, "bad_request", "The host cannot kick themselves");
      return;
    }
    const reason = clampString(msg.reason, MAX_REASON_LENGTH);
    this.send(target.ws, { t: "kicked", reason });
    await this.forceClose(target.ws, CLOSE_KICKED, "kicked");
  }

  private onSummon(ws: PeerSocket, a: PeerAttachment, msg: Frame): void {
    if (!this.requireHost(ws, a)) return;
    const pose = msg.pose ?? null;
    if (this.poseTooLarge(ws, pose)) return;
    this.broadcast({ t: "summon", from: a.peer_id, name: a.name, pose }, ws);
  }

  // ---- departure ----

  /**
   * Server-initiated close: run departure bookkeeping, close, and wait for
   * the bookkeeping (including the idle-cleanup alarm write) to finish.
   */
  private async forceClose(ws: PeerSocket, code: number, reason: string): Promise<void> {
    const departing = this.depart(ws);
    try {
      ws.close(code, reason);
    } catch {
      // already closing
    }
    await departing;
  }

  private async depart(ws: PeerSocket): Promise<void> {
    if (this.departed.has(ws)) return;
    this.departed.add(ws);
    const a = this.attachment(ws);
    if (!a || !a.joined) return;
    a.joined = false;
    a.locks = {};
    try {
      ws.serializeAttachment(a);
    } catch {
      // socket may already be gone; the departed set covers us
    }

    const remaining = this.peers();
    if (remaining.length === 0) {
      await this.deps.store.setAlarm(this.now() + IDLE_CLEANUP_MS);
      return;
    }
    if (a.role === "host" && !remaining.some((p) => p.a.role === "host")) {
      const editors = remaining.filter((p) => p.a.role === "editor");
      const heir = (editors.length > 0 ? editors : remaining)[0]!; // peers() is sorted by peer_id
      heir.a.role = "host";
      heir.ws.serializeAttachment(heir.a);
    }
    this.broadcast(this.peersFrame());
    this.broadcast(this.locksFrame());
  }

  // ---- views ----

  /** Joined, live peers sorted by peer_id. */
  peers(): Peer[] {
    const out: Peer[] = [];
    for (const ws of this.deps.sockets()) {
      if (this.departed.has(ws)) continue;
      const a = this.attachment(ws);
      if (a?.joined) out.push({ ws, a });
    }
    return out.sort((x, y) => x.a.peer_id - y.a.peer_id);
  }

  private findPeer(peerId: number): Peer | undefined {
    return peerId ? this.peers().find((p) => p.a.peer_id === peerId) : undefined;
  }

  peerList(): PeerInfo[] {
    return this.peers().map(({ a }) => ({
      peer_id: a.peer_id,
      name: a.name,
      role: a.role,
      color: a.color,
      selected_uid: a.selected_uid,
      dragging_uid: a.dragging_uid,
      follow_peer_id: a.follow_peer_id,
      activity: a.activity,
    }));
  }

  private lockHolders(): Map<number, LockInfo> {
    const now = this.now();
    const out = new Map<number, LockInfo>();
    for (const { a } of this.peers()) {
      for (const [uid, exp] of Object.entries(a.locks)) {
        if (exp <= now) continue;
        const prev = out.get(Number(uid));
        if (prev && prev.expires_at >= exp) continue;
        out.set(Number(uid), { peer_id: a.peer_id, name: a.name, color: a.color, expires_at: exp });
      }
    }
    return out;
  }

  locksMap(): Record<string, LockInfo> {
    const out = Object.create(null) as Record<string, LockInfo>;
    for (const [uid, info] of this.lockHolders()) out[String(uid)] = info;
    return out;
  }

  stateObject(): Record<string, Entry> {
    const out = Object.create(null) as Record<string, Entry>;
    for (const [key, e] of this.loadEntries()) out[key] = { hlc: e.hlc, value: e.value, deleted: e.deleted };
    return out;
  }

  private peersFrame(): Frame {
    return { t: "peers", default_role: this.loadMeta()?.default_role ?? "editor", peers: this.peerList() };
  }

  private locksFrame(): Frame {
    return { t: "locks", locks: this.locksMap() };
  }

  /** Clears a peer's locks; returns true when any live lock was dropped. */
  private dropLocks(a: PeerAttachment): boolean {
    const now = this.now();
    const had = Object.values(a.locks).some((exp) => exp > now);
    a.locks = {};
    return had;
  }

  // ---- storage cache ----

  private loadMeta(): RoomMeta | null {
    if (this.meta === undefined) this.meta = this.deps.store.loadMeta();
    return this.meta;
  }

  private saveMeta(meta: RoomMeta): void {
    this.meta = meta;
    this.deps.store.saveMeta(meta);
  }

  private loadEntries(): Map<string, Entry> {
    if (this.entries === null) {
      this.entries = this.deps.store.loadEntries();
      this.bytes = null;
    }
    return this.entries;
  }

  /** Encoded size of the whole room state, as packed into snapshot chunks. */
  stateBytes(): number {
    const entries = this.loadEntries();
    if (this.bytes === null) {
      let total = 0;
      for (const [key, e] of entries) total += entryBytes(key, e);
      this.bytes = total;
    }
    return this.bytes;
  }

  // ---- transport helpers ----

  private attachment(ws: PeerSocket): PeerAttachment | null {
    try {
      const a = ws.deserializeAttachment() as PeerAttachment | null;
      return a && a.v === 1 ? a : null;
    } catch {
      return null;
    }
  }

  /** Token bucket; false when the frame must be dropped (see onRateLimited). */
  private takeToken(ws: PeerSocket): boolean {
    const now = this.now();
    let b = this.buckets.get(ws);
    if (!b) {
      b = { tokens: RATE_BUCKET_CAPACITY, last: now, dropped: 0 };
      this.buckets.set(ws, b);
    }
    b.tokens = Math.min(RATE_BUCKET_CAPACITY, b.tokens + ((now - b.last) / 1000) * RATE_REFILL_PER_SEC);
    b.last = now;
    if (b.tokens >= 1) {
      b.tokens -= 1;
      b.dropped = 0;
      return true;
    }
    b.dropped += 1;
    return false;
  }

  private send(ws: PeerSocket, frame: Frame): void {
    this.sendRaw(ws, encode(frame));
  }

  private sendRaw(ws: PeerSocket, data: string): void {
    try {
      ws.send(data);
    } catch {
      // socket closing; its close handler will clean up
    }
  }

  /** Send to every joined peer, optionally skipping one socket. */
  private broadcast(frame: Frame, except?: PeerSocket): void {
    const data = encode(frame);
    for (const { ws } of this.peers()) if (ws !== except) this.sendRaw(ws, data);
  }

  private error(ws: PeerSocket, code: ErrorCode, msg: string, extra?: Frame): void {
    this.send(ws, { t: "err", code, msg, ...extra });
  }

  private reject(ws: PeerSocket, code: ErrorCode, msg: string, closeCode: number): void {
    this.error(ws, code, msg);
    this.departed.add(ws);
    try {
      ws.close(closeCode, code);
    } catch {
      // already closing
    }
  }
}

// ---- SQLite-backed store -----------------------------------------------------

/** Structural subset of DurableObjectStorage used by the store. */
export interface SqlStorageLike {
  sql: {
    exec(query: string, ...bindings: unknown[]): { toArray(): Record<string, unknown>[] };
  };
  deleteAll(): Promise<void>;
  setAlarm(scheduledTime: number): Promise<void>;
  deleteAlarm(): Promise<void>;
}

export class SqlRoomStore implements RoomStore {
  private ready = false;

  constructor(private readonly storage: SqlStorageLike) {}

  private ensureSchema(): void {
    if (this.ready) return;
    const sql = this.storage.sql;
    sql.exec("CREATE TABLE IF NOT EXISTS meta (k TEXT PRIMARY KEY, v TEXT NOT NULL)");
    sql.exec(
      "CREATE TABLE IF NOT EXISTS entries (" +
        "key TEXT PRIMARY KEY, ts INTEGER NOT NULL, ctr INTEGER NOT NULL, peer INTEGER NOT NULL, " +
        "deleted INTEGER NOT NULL, value TEXT NOT NULL)",
    );
    this.ready = true;
  }

  loadMeta(): RoomMeta | null {
    this.ensureSchema();
    const row = this.storage.sql.exec("SELECT v FROM meta WHERE k = 'room'").toArray()[0];
    return row ? (JSON.parse(String(row.v)) as RoomMeta) : null;
  }

  saveMeta(meta: RoomMeta): void {
    this.ensureSchema();
    this.storage.sql.exec(
      "INSERT INTO meta (k, v) VALUES ('room', ?) ON CONFLICT(k) DO UPDATE SET v = excluded.v",
      JSON.stringify(meta),
    );
  }

  loadEntries(): Map<string, Entry> {
    this.ensureSchema();
    const out = new Map<string, Entry>();
    for (const r of this.storage.sql.exec("SELECT key, ts, ctr, peer, deleted, value FROM entries").toArray()) {
      out.set(String(r.key), {
        hlc: [Number(r.ts), Number(r.ctr), Number(r.peer)],
        value: JSON.parse(String(r.value)) as unknown,
        deleted: Number(r.deleted) !== 0,
      });
    }
    return out;
  }

  putEntries(entries: Iterable<[string, Entry]>): void {
    this.ensureSchema();
    for (const [key, e] of entries) {
      this.storage.sql.exec(
        "INSERT INTO entries (key, ts, ctr, peer, deleted, value) VALUES (?, ?, ?, ?, ?, ?) " +
          "ON CONFLICT(key) DO UPDATE SET ts = excluded.ts, ctr = excluded.ctr, peer = excluded.peer, " +
          "deleted = excluded.deleted, value = excluded.value",
        key,
        e.hlc[0],
        e.hlc[1],
        e.hlc[2],
        e.deleted ? 1 : 0,
        JSON.stringify(e.value ?? null),
      );
    }
  }

  replaceEntries(entries: Map<string, Entry>): void {
    this.ensureSchema();
    this.storage.sql.exec("DELETE FROM entries");
    this.putEntries(entries);
  }

  async clear(): Promise<void> {
    await this.storage.deleteAll();
    this.ready = false;
  }

  setAlarm(at: number): Promise<void> {
    return this.storage.setAlarm(at);
  }

  deleteAlarm(): Promise<void> {
    return this.storage.deleteAlarm();
  }
}

// ---- Durable Object wrapper ----------------------------------------------------

export interface Env {
  COLLAB_ROOM: DurableObjectNamespace<CollabRoom>;
}

export class CollabRoom extends DurableObject<Env> {
  private readonly logic: RoomLogic;

  constructor(ctx: DurableObjectState, env: Env) {
    super(ctx, env);
    // Raw "ping" text frames are answered by the runtime without waking us.
    ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping", "pong"));
    this.logic = new RoomLogic({
      sockets: () => ctx.getWebSockets(),
      store: new SqlRoomStore(ctx.storage),
    });
  }

  override async fetch(request: Request): Promise<Response> {
    if (request.headers.get("Upgrade")?.toLowerCase() !== "websocket") {
      return new Response("Expected a WebSocket upgrade", { status: 426 });
    }
    const code = normalizeRoomCode(new URL(request.url).pathname.split("/").pop() ?? "");
    if (!code) return new Response("Invalid room code", { status: 400 });
    if (!(await this.logic.makeRoomForSocket())) return new Response("Room is busy", { status: 503 });

    const pair = new WebSocketPair();
    const client = pair[0];
    const server = pair[1];
    this.ctx.acceptWebSocket(server);
    this.logic.onOpen(server, code);
    return new Response(null, { status: 101, webSocket: client });
  }

  override async webSocketMessage(ws: WebSocket, message: string | ArrayBuffer): Promise<void> {
    await this.logic.onMessage(ws, message);
  }

  override async webSocketClose(ws: WebSocket, code: number, reason: string): Promise<void> {
    await this.logic.onClose(ws);
    try {
      // Complete the closing handshake; 1005/1006 are reserved and cannot be sent.
      ws.close(code === 1005 || code === 1006 ? CLOSE_NORMAL : code, reason);
    } catch {
      // already closed
    }
  }

  override async webSocketError(ws: WebSocket): Promise<void> {
    await this.logic.onClose(ws);
  }

  override async alarm(): Promise<void> {
    await this.logic.onAlarm();
  }
}
