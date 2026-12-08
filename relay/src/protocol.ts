// Stage Mode collab wire protocol v1.
//
// This module is shared vocabulary only: constants, frame shapes, and small
// pure helpers. It must stay byte-compatible with the desktop client
// (dolly/collab_ws.py): compact JSON, the same field names, the same palette.

export const PROTOCOL_VERSION = 1;

/** Room code alphabet (no 0/O, 1/I ambiguity). */
export const ROOM_CODE_ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
export const ROOM_CODE_LENGTH = 6;

/**
 * Peer palette, RGBA packed as unsigned 32-bit integers. Must match
 * PEER_COLORS in dolly/collab_protocol.py: mint, rose, sky, gold, lavender,
 * sage, apricot, orchid.
 */
export const PEER_PALETTE: readonly number[] = [
  0x8bc1b8ff, 0xd8aaa0ff, 0x96b9d6ff, 0xd7c27fff, 0xb9a6d9ff, 0xa9c3a4ff, 0xe0a07aff, 0xcf8cb4ff,
];

// ---- Hard limits (sized for the Cloudflare Workers Free plan) -------------

export const MAX_PEERS = 8;
/** Sockets allowed in the room, joined or still saying hello. */
export const MAX_SOCKETS = MAX_PEERS + 4;
/** Sockets allowed to sit in the room before sending hello. */
export const MAX_PENDING_SOCKETS = MAX_SOCKETS - MAX_PEERS;
export const MAX_MESSAGE_BYTES = 256 * 1024;
/** Outgoing state/op payloads are packed into frames of at most this many bytes. */
export const STATE_CHUNK_BYTES = 192 * 1024;
export const MAX_STATE_KEYS = 4096;
/** Total encoded size of the room's LWW-Map. */
export const MAX_STATE_BYTES = 12 * 1024 * 1024;
/** Encoded size of a presence/summon camera pose. */
export const MAX_POSE_BYTES = 1024;
/** Soft-locks one peer may hold at once (keeps the socket attachment under 2 KiB). */
export const MAX_LOCKS_PER_PEER = 32;
/** Ops stamped further ahead of the room's clock than this are refused. */
export const MAX_CLOCK_SKEW_MS = 5 * 60 * 1000;
export const MAX_KEY_LENGTH = 256;
export const MAX_NAME_LENGTH = 32;
export const MAX_ACTIVITY_LENGTH = 64;
export const MAX_REASON_LENGTH = 200;
export const MAX_MAP_LENGTH = 64;
export const MAX_PASSCODE_LENGTH = 128;

export const LOCK_TTL_MS = 15_000;
export const IDLE_CLEANUP_MS = 30 * 60 * 1000;

/** Per-socket token bucket: burst capacity and steady refill rate. */
export const RATE_BUCKET_CAPACITY = 240;
export const RATE_REFILL_PER_SEC = 120;
/** Consecutive dropped frames before the socket is closed. */
export const RATE_MAX_DROPPED = 2000;

// ---- Close codes -----------------------------------------------------------

export const CLOSE_NORMAL = 1000;
export const CLOSE_TOO_LARGE = 1009;
export const CLOSE_BAD_REQUEST = 4000;
export const CLOSE_BAD_PASSCODE = 4001;
export const CLOSE_ROOM_FULL = 4002;
export const CLOSE_KICKED = 4003;
export const CLOSE_NO_ROOM = 4004;
export const CLOSE_ROOM_EXISTS = 4005;
export const CLOSE_RATE_LIMITED = 4008;

// ---- Types -----------------------------------------------------------------

export type Role = "host" | "editor" | "viewer";
export type DefaultRole = "editor" | "viewer";

/** Hybrid logical clock stamp: [ts_ms, counter, peer_id]. */
export type Hlc = [number, number, number];

export interface Entry {
  hlc: Hlc;
  value: unknown;
  deleted: boolean;
}

export interface Op extends Entry {
  key: string;
}

export interface PeerInfo {
  peer_id: number;
  name: string;
  role: Role;
  color: number;
  selected_uid: number;
  dragging_uid: number;
  follow_peer_id: number;
  activity: string;
}

export interface LockInfo {
  peer_id: number;
  name: string;
  color: number;
  expires_at: number;
}

export type ErrorCode =
  | "bad_request"
  | "bad_frame"
  | "not_joined"
  | "already_joined"
  | "room_exists"
  | "no_room"
  | "bad_passcode"
  | "room_full"
  | "read_only"
  | "not_host"
  | "locked"
  | "no_peer"
  | "bad_role"
  | "state_full"
  | "too_large"
  | "rate_limited"
  | "bad_version";

// ---- Helpers ---------------------------------------------------------------

/**
 * Normalize a user-typed room code: strip an optional "DOLLY-" prefix, drop
 * dashes and whitespace, uppercase. Returns null when the result is not a
 * valid 6-character code from the room alphabet.
 */
export function normalizeRoomCode(raw: string): string | null {
  if (typeof raw !== "string") return null;
  let code: string;
  try {
    code = decodeURIComponent(raw);
  } catch {
    return null;
  }
  code = code.trim().toUpperCase();
  if (code.startsWith("DOLLY-")) code = code.slice("DOLLY-".length);
  code = code.replace(/[-\s]/g, "");
  if (code.length !== ROOM_CODE_LENGTH) return null;
  for (const ch of code) {
    if (!ROOM_CODE_ALPHABET.includes(ch)) return null;
  }
  return code;
}

/** Lexicographic comparison of HLC tuples (ts_ms, counter, peer_id). */
export function compareHlc(a: Hlc, b: Hlc): number {
  for (let i = 0; i < 3; i++) {
    const d = a[i]! - b[i]!;
    if (d !== 0) return d < 0 ? -1 : 1;
  }
  return 0;
}

export function isHlc(v: unknown): v is Hlc {
  return (
    Array.isArray(v) &&
    v.length === 3 &&
    v.every((n) => typeof n === "number" && Number.isSafeInteger(n) && n >= 0)
  );
}

/** Keys that would alias Object.prototype machinery if used as plain-object keys. */
const RESERVED_KEYS: ReadonlySet<string> = new Set(["__proto__", "constructor", "prototype"]);

export function isValidKey(key: unknown): key is string {
  return typeof key === "string" && key.length > 0 && key.length <= MAX_KEY_LENGTH && !RESERVED_KEYS.has(key);
}

/** Validate one op from the wire; returns a normalized copy or null. */
export function parseOp(raw: unknown): Op | null {
  if (!raw || typeof raw !== "object" || Array.isArray(raw)) return null;
  const o = raw as Record<string, unknown>;
  if (!isValidKey(o.key)) return null;
  if (!isHlc(o.hlc)) return null;
  const deleted = o.deleted === true;
  return { key: o.key, hlc: [o.hlc[0], o.hlc[1], o.hlc[2]], value: deleted ? null : (o.value ?? null), deleted };
}

/** Validate a state map ({key: entry}) from the wire. Invalid entries are dropped. */
export function parseState(raw: unknown): Map<string, Entry> | null {
  if (!raw || typeof raw !== "object" || Array.isArray(raw)) return null;
  const out = new Map<string, Entry>();
  for (const [key, val] of Object.entries(raw as Record<string, unknown>)) {
    if (!isValidKey(key)) continue;
    const op = parseOp(val && typeof val === "object" ? { ...(val as object), key } : null);
    if (op) out.set(key, { hlc: op.hlc, value: op.value, deleted: op.deleted });
  }
  return out;
}

/**
 * Soft-lockable keys are `scene:<uid>` and `rig:<uid>`, optionally followed by
 * a sub-path (`scene:42:pose`). Returns the uid, or 0 for unlockable keys.
 */
export function lockUidForKey(key: string): number {
  const m = /^(?:scene|rig):(\d+)(?:[:/.].*)?$/.exec(key);
  if (!m) return 0;
  const uid = Number(m[1]);
  return Number.isSafeInteger(uid) && uid > 0 ? uid : 0;
}

/** Parse a uid that may arrive as a JSON number or numeric string. 0 = invalid. */
export function parseUid(v: unknown): number {
  const n = typeof v === "string" && /^\d+$/.test(v) ? Number(v) : v;
  return typeof n === "number" && Number.isSafeInteger(n) && n > 0 ? n : 0;
}

export function clampString(v: unknown, max: number, fallback = ""): string {
  if (typeof v !== "string") return fallback;
  const s = v.trim();
  return s.length > max ? s.slice(0, max) : s;
}

export function isDefaultRole(v: unknown): v is DefaultRole {
  return v === "editor" || v === "viewer";
}

/** True when a text frame exceeds MAX_MESSAGE_BYTES once UTF-8 encoded. */
export function messageTooLarge(s: string): boolean {
  if (s.length > MAX_MESSAGE_BYTES) return true; // every UTF-16 unit is >= 1 byte
  if (s.length * 3 <= MAX_MESSAGE_BYTES) return false; // every UTF-16 unit is <= 3 bytes
  return new TextEncoder().encode(s).byteLength > MAX_MESSAGE_BYTES;
}

export function encode(frame: Record<string, unknown>): string {
  return JSON.stringify(frame);
}

const utf8 = new TextEncoder();

/** UTF-8 byte length of a string. */
export function utf8Length(s: string): number {
  return utf8.encode(s).byteLength;
}

/** UTF-8 byte length of a value's compact JSON encoding. */
export function encodedBytes(value: unknown): number {
  return utf8Length(JSON.stringify(value ?? null));
}

function entryWire(e: Entry): Entry {
  return { hlc: e.hlc, value: e.value, deleted: e.deleted };
}

function opWire(op: Op): Op {
  return { key: op.key, hlc: op.hlc, value: op.value, deleted: op.deleted };
}

/** Bytes one `"key":{entry},` member adds to an encoded state object. */
export function entryBytes(key: string, e: Entry): number {
  return utf8Length(JSON.stringify(key)) + 1 + encodedBytes(entryWire(e)) + 1;
}

/** Bytes one `{op},` element adds to an encoded ops array. */
export function opBytes(op: Op): number {
  return encodedBytes(opWire(op)) + 1;
}

/** True when one entry/op of `bytes` could never fit in a chunk by itself. */
export function exceedsChunk(bytes: number, budget = STATE_CHUNK_BYTES): boolean {
  return bytes + 2 > budget;
}

/**
 * Split a state into `{key: entry}` objects whose encoded size stays under
 * `budget`. Always returns at least one (possibly empty) object. The objects
 * are prototype-less so no key can alias Object.prototype.
 */
export function chunkState(entries: Iterable<[string, Entry]>, budget = STATE_CHUNK_BYTES): Record<string, Entry>[] {
  const chunks: Record<string, Entry>[] = [];
  let cur = Object.create(null) as Record<string, Entry>;
  let size = 2;
  let count = 0;
  for (const [key, e] of entries) {
    const n = entryBytes(key, e);
    if (count > 0 && size + n > budget) {
      chunks.push(cur);
      cur = Object.create(null) as Record<string, Entry>;
      size = 2;
      count = 0;
    }
    cur[key] = entryWire(e);
    size += n;
    count++;
  }
  if (count > 0 || chunks.length === 0) chunks.push(cur);
  return chunks;
}

/** Split ops into arrays whose encoded size stays under `budget`. */
export function chunkOps(ops: Iterable<Op>, budget = STATE_CHUNK_BYTES): Op[][] {
  const chunks: Op[][] = [];
  let cur: Op[] = [];
  let size = 2;
  for (const op of ops) {
    const n = opBytes(op);
    if (cur.length > 0 && size + n > budget) {
      chunks.push(cur);
      cur = [];
      size = 2;
    }
    cur.push(opWire(op));
    size += n;
  }
  if (cur.length > 0) chunks.push(cur);
  return chunks;
}
