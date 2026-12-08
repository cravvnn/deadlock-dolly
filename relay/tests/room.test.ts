import { DatabaseSync } from "node:sqlite";
import { beforeEach, describe, expect, it, vi } from "vitest";
import { handleRequest } from "../src/index";
import {
  IDLE_CLEANUP_MS,
  LOCK_TTL_MS,
  MAX_CLOCK_SKEW_MS,
  MAX_LOCKS_PER_PEER,
  MAX_MESSAGE_BYTES,
  MAX_PEERS,
  MAX_PENDING_SOCKETS,
  MAX_STATE_BYTES,
  MAX_STATE_KEYS,
  STATE_CHUNK_BYTES,
  parseOp,
  parseState,
  PEER_PALETTE,
  RATE_BUCKET_CAPACITY,
  RATE_MAX_DROPPED,
  compareHlc,
  lockUidForKey,
  normalizeRoomCode,
  type Entry,
} from "../src/protocol";
import {
  CollabRoom,
  RoomLogic,
  SqlRoomStore,
  hashPasscode,
  timingSafeEqualHex,
  type Env,
  type PeerSocket,
  type RoomMeta,
  type RoomStore,
  type SqlStorageLike,
} from "../src/room";

// ---- fakes -------------------------------------------------------------------

type Msg = Record<string, any>;

/** Mimics a hibernatable Workers WebSocket: attachments are serialized copies. */
class FakeSocket implements PeerSocket {
  sent: Msg[] = [];
  /** UTF-8 size of every frame sent to this socket. */
  sizes: number[] = [];
  closed: { code?: number; reason?: string } | null = null;
  private att: string | null = null;

  send(data: string): void {
    if (this.closed) throw new Error("socket closed");
    this.sent.push(JSON.parse(data));
    this.sizes.push(Buffer.byteLength(data, "utf8"));
  }
  close(code?: number, reason?: string): void {
    this.closed = { code, reason };
  }
  serializeAttachment(value: unknown): void {
    this.att = JSON.stringify(value);
  }
  deserializeAttachment(): unknown {
    return this.att === null ? null : JSON.parse(this.att);
  }
  of(t: string): Msg[] {
    return this.sent.filter((m) => m.t === t);
  }
  last(t: string): Msg | undefined {
    return this.of(t).at(-1);
  }
  clear(): void {
    this.sent = [];
    this.sizes = [];
  }
}

class MemoryStore implements RoomStore {
  meta: RoomMeta | null = null;
  entries = new Map<string, Entry>();
  alarm: number | null = null;
  writes = 0;

  loadMeta(): RoomMeta | null {
    return this.meta ? structuredClone(this.meta) : null;
  }
  saveMeta(meta: RoomMeta): void {
    this.writes++;
    this.meta = structuredClone(meta);
  }
  loadEntries(): Map<string, Entry> {
    return structuredClone(this.entries);
  }
  putEntries(entries: Iterable<[string, Entry]>): void {
    for (const [k, e] of entries) {
      this.writes++;
      this.entries.set(k, structuredClone(e));
    }
  }
  replaceEntries(entries: Map<string, Entry>): void {
    this.writes++;
    this.entries = structuredClone(entries);
  }
  async clear(): Promise<void> {
    this.meta = null;
    this.entries.clear();
    this.alarm = null;
  }
  async setAlarm(at: number): Promise<void> {
    this.alarm = at;
  }
  async deleteAlarm(): Promise<void> {
    this.alarm = null;
  }
}

const ROOM = "ABC234";

class Harness {
  sockets: FakeSocket[] = [];
  store = new MemoryStore();
  now = 1_700_000_000_000;
  logic = this.makeLogic();

  makeLogic(): RoomLogic {
    return new RoomLogic({
      sockets: () => this.sockets.filter((s) => !s.closed),
      store: this.store,
      now: () => this.now,
    });
  }

  /** Simulate hibernation: drop the in-memory instance, keep sockets + storage. */
  hibernate(): void {
    this.logic = this.makeLogic();
  }

  open(): FakeSocket {
    const ws = new FakeSocket();
    this.sockets.push(ws);
    this.logic.onOpen(ws, ROOM);
    return ws;
  }

  async send(ws: FakeSocket, frame: Msg): Promise<void> {
    await this.logic.onMessage(ws, JSON.stringify(frame));
  }

  async create(name = "Host", extra: Msg = {}): Promise<FakeSocket> {
    const ws = this.open();
    await this.send(ws, { t: "hello", v: 1, name, passcode: "", create: true, map: "dl_midtown", want_role: "host", ...extra });
    return ws;
  }

  async join(name: string, extra: Msg = {}): Promise<FakeSocket> {
    const ws = this.open();
    await this.send(ws, { t: "hello", v: 1, name, passcode: "", create: false, ...extra });
    return ws;
  }

  async disconnect(ws: FakeSocket): Promise<void> {
    ws.closed = { code: 1000, reason: "bye" };
    await this.logic.onClose(ws);
  }
}

let h: Harness;
beforeEach(() => {
  h = new Harness();
});

// ---- protocol helpers ----------------------------------------------------------

describe("protocol helpers", () => {
  it("normalizes room codes", () => {
    expect(normalizeRoomCode("abc234")).toBe("ABC234");
    expect(normalizeRoomCode("DOLLY-ABC-234")).toBe("ABC234");
    expect(normalizeRoomCode("dolly-abc-234")).toBe("ABC234");
    expect(normalizeRoomCode("ABC%2D234")).toBe("ABC234");
    expect(normalizeRoomCode("ABC0O1")).toBeNull(); // ambiguous glyphs excluded
    expect(normalizeRoomCode("ABC23")).toBeNull();
    expect(normalizeRoomCode("ABC2345")).toBeNull();
  });

  it("compares HLC tuples lexicographically", () => {
    expect(compareHlc([1, 0, 1], [1, 0, 1])).toBe(0);
    expect(compareHlc([2, 0, 1], [1, 9, 9])).toBe(1);
    expect(compareHlc([1, 1, 1], [1, 2, 0])).toBe(-1);
    expect(compareHlc([1, 1, 3], [1, 1, 2])).toBe(1);
  });

  it("extracts lockable uids from keys", () => {
    expect(lockUidForKey("scene:42")).toBe(42);
    expect(lockUidForKey("rig:7")).toBe(7);
    expect(lockUidForKey("scene:42:pose")).toBe(42);
    expect(lockUidForKey("camera:42")).toBe(0);
    expect(lockUidForKey("scene:abc")).toBe(0);
  });

  it("exposes the shared palette as unsigned 32-bit ints", () => {
    expect(PEER_PALETTE).toEqual([
      0x8bc1b8ff, 0xd8aaa0ff, 0x96b9d6ff, 0xd7c27fff, 0xb9a6d9ff, 0xa9c3a4ff, 0xe0a07aff, 0xcf8cb4ff,
    ]);
    expect(JSON.stringify(PEER_PALETTE[0])).toBe("2344728831");
  });

  it("hashes passcodes with salt and compares in constant time", async () => {
    const salt = "00112233445566778899aabbccddeeff";
    const a = await hashPasscode(salt, "hunter2");
    expect(a).toMatch(/^[0-9a-f]{64}$/);
    expect(await hashPasscode(salt, "hunter2")).toBe(a);
    expect(await hashPasscode("ff112233445566778899aabbccddeeff", "hunter2")).not.toBe(a);
    expect(timingSafeEqualHex(a, a)).toBe(true);
    expect(timingSafeEqualHex(a, await hashPasscode(salt, "hunter3"))).toBe(false);
  });
});

// ---- room lifecycle --------------------------------------------------------------

describe("room creation and joining", () => {
  it("creates a room and welcomes the host as peer 1", async () => {
    const host = await h.create("Andrew");
    const w = host.last("welcome")!;
    expect(w).toMatchObject({
      t: "welcome",
      v: 1,
      room: ROOM,
      peer_id: 1,
      role: "host",
      color: PEER_PALETTE[0],
      map: "dl_midtown",
      default_role: "editor",
      locks: {},
      state: {},
    });
    expect(w.peers).toHaveLength(1);
    expect(w.peers[0]).toMatchObject({ peer_id: 1, name: "Andrew", role: "host" });
    expect(h.store.meta?.pass_hash).toBe("");
  });

  it("rejects a second create while a host is active", async () => {
    await h.create();
    const other = await h.create("Squatter");
    expect(other.last("err")).toMatchObject({ code: "room_exists" });
    expect(other.closed?.code).toBe(4005);
  });

  it("rejects joining a room that does not exist", async () => {
    const ws = await h.join("Lost");
    expect(ws.last("err")).toMatchObject({ code: "no_room" });
    expect(ws.closed?.code).toBe(4004);
  });

  it("assigns ids, colors and default role to joiners and announces them", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    const w = bob.last("welcome")!;
    expect(w).toMatchObject({ peer_id: 2, role: "editor", color: PEER_PALETTE[1], map: "dl_midtown" });
    expect(w.peers.map((p: Msg) => p.peer_id)).toEqual([1, 2]);
    const peers = host.last("peers")!;
    expect(peers.default_role).toBe("editor");
    expect(peers.peers.map((p: Msg) => p.name)).toEqual(["Host", "Bob"]);
    expect(bob.of("peers")).toHaveLength(0); // joiner gets welcome, not a peers echo
  });

  it("honours want_role viewer on join", async () => {
    await h.create();
    const v = await h.join("Watcher", { want_role: "viewer" });
    expect(v.last("welcome")?.role).toBe("viewer");
  });

  it("enforces passcodes", async () => {
    await h.create("Host", { passcode: "s3cret" });
    expect(h.store.meta?.pass_hash).toMatch(/^[0-9a-f]{64}$/);
    expect(h.store.meta?.pass_salt).toMatch(/^[0-9a-f]{32}$/);
    expect(JSON.stringify(h.store.meta)).not.toContain("s3cret");

    const bad = await h.join("Mallory", { passcode: "guess" });
    expect(bad.last("err")).toMatchObject({ code: "bad_passcode" });
    expect(bad.closed?.code).toBe(4001);

    const none = await h.join("Mallory");
    expect(none.last("err")).toMatchObject({ code: "bad_passcode" });

    const good = await h.join("Bob", { passcode: "s3cret" });
    expect(good.last("welcome")).toBeDefined();
  });

  it("caps rooms at 8 peers", async () => {
    await h.create();
    for (let i = 2; i <= MAX_PEERS; i++) expect((await h.join(`P${i}`)).last("welcome")).toBeDefined();
    const ninth = await h.join("Ninth");
    expect(ninth.last("err")).toMatchObject({ code: "room_full" });
    expect(ninth.closed?.code).toBe(4002);
    const colors = h.logic.peerList().map((p) => p.color);
    expect(new Set(colors).size).toBe(MAX_PEERS);
  });

  it("evicts the oldest pre-hello socket instead of refusing joiners", async () => {
    const pending: FakeSocket[] = [];
    for (let i = 0; i < MAX_PENDING_SOCKETS; i++) {
      pending.push(h.open());
      h.now += 10;
    }
    expect(await h.logic.makeRoomForSocket()).toBe(true);
    expect(pending[0]!.closed?.code).toBe(4000);
    expect(pending.slice(1).every((s) => s.closed === null)).toBe(true);
  });

  it("requires hello before other frames, but answers JSON ping anytime", async () => {
    const ws = h.open();
    await h.send(ws, { t: "op", ops: [] });
    expect(ws.last("err")).toMatchObject({ code: "not_joined" });
    await h.send(ws, { t: "ping", ts: 123 });
    expect(ws.last("pong")).toEqual({ t: "pong", ts: 123 });
  });

  it("rejects unknown protocol versions", async () => {
    const ws = h.open();
    await h.send(ws, { t: "hello", v: 2, create: true });
    expect(ws.last("err")).toMatchObject({ code: "bad_version" });
    expect(ws.closed?.code).toBe(4000);
  });

  it("lets the original host resume an idle room with its passcode", async () => {
    const host = await h.create("Host", { passcode: "pw" });
    await h.send(host, { t: "op", ops: [{ key: "k", hlc: [1, 0, 1], value: 1, deleted: false }] });
    await h.disconnect(host);
    const back = await h.create("Host", { passcode: "pw" });
    expect(back.last("welcome")).toMatchObject({ role: "host", peer_id: 2, state: { k: { value: 1 } } });
  });

  it("starts fresh when an idle room is created with a different passcode", async () => {
    const host = await h.create("Host", { passcode: "pw" });
    await h.send(host, { t: "op", ops: [{ key: "k", hlc: [1, 0, 1], value: 1, deleted: false }] });
    await h.disconnect(host);
    const other = await h.create("Other", { passcode: "different" });
    expect(other.last("welcome")).toMatchObject({ role: "host", peer_id: 1, state: {} });
  });
});

// ---- CRDT ops ---------------------------------------------------------------------

describe("LWW-Map ops", () => {
  it("merges by HLC and broadcasts only winning ops to others", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    host.clear();
    bob.clear();

    await h.send(bob, { t: "op", ops: [{ key: "camera:fov", hlc: [100, 0, 2], value: 70, deleted: false }] });
    expect(host.last("op")).toEqual({
      t: "op",
      from: 2,
      ops: [{ key: "camera:fov", hlc: [100, 0, 2], value: 70, deleted: false }],
    });
    expect(bob.of("op")).toHaveLength(0);

    host.clear();
    // Older stamp loses; equal ts but higher counter wins; foreign peer ids are refused.
    await h.send(host, {
      t: "op",
      ops: [
        { key: "camera:fov", hlc: [99, 5, 1], value: 50 },
        { key: "camera:fov", hlc: [100, 1, 1], value: 80 },
        { key: "camera:fov", hlc: [100, 1, 0], value: 10 },
      ],
    });
    expect(bob.last("op")?.ops.map((o: Msg) => o.value)).toEqual([80]);
    expect(h.store.entries.get("camera:fov")).toEqual({ hlc: [100, 1, 1], value: 80, deleted: false });

    // Tombstones win when newer and are kept.
    await h.send(bob, { t: "op", ops: [{ key: "camera:fov", hlc: [200, 0, 2], deleted: true }] });
    expect(h.store.entries.get("camera:fov")).toEqual({ hlc: [200, 0, 2], value: null, deleted: true });

    const late = await h.join("Late");
    expect(late.last("welcome")?.state).toEqual({ "camera:fov": { hlc: [200, 0, 2], value: null, deleted: true } });
  });

  it("drops malformed ops", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    bob.clear();
    await h.send(host, {
      t: "op",
      ops: [{ key: "", hlc: [1, 0, 1] }, { key: "x", hlc: [1, 0] }, { key: "y", hlc: [-1, 0, 1] }, "junk"],
    });
    expect(bob.of("op")).toHaveLength(0);
    expect(h.store.entries.size).toBe(0);
  });

  it("enforces viewer read-only mode", async () => {
    await h.create();
    const v = await h.join("Watcher", { want_role: "viewer" });
    await h.send(v, { t: "op", ops: [{ key: "a", hlc: [1, 0, 2], value: 1 }] });
    expect(v.last("err")).toMatchObject({ code: "read_only" });
    await h.send(v, { t: "snapshot_push", state: { a: { hlc: [1, 0, 2], value: 1 } } });
    expect(v.last("err")).toMatchObject({ code: "read_only" });
    await h.send(v, { t: "lock", uid: 5, action: "acquire" });
    expect(v.last("err")).toMatchObject({ code: "read_only" });
    expect(h.store.entries.size).toBe(0);
  });

  it("caps the room at 4096 keys", async () => {
    const host = await h.create();
    for (let i = 0; i < MAX_STATE_KEYS; i++) h.store.entries.set(`k${i}`, { hlc: [1, 0, 1], value: i, deleted: false });
    h.hibernate(); // reload entries from storage
    await h.send(host, {
      t: "op",
      ops: [
        { key: "k0", hlc: [2, 0, 1], value: "updated" },
        { key: "brand_new", hlc: [2, 0, 1], value: 1 },
      ],
    });
    expect(host.last("err")).toMatchObject({ code: "state_full", keys: ["brand_new"] });
    expect(h.store.entries.get("k0")?.value).toBe("updated");
    expect(h.store.entries.has("brand_new")).toBe(false);
  });
});

describe("snapshots", () => {
  it("host pushes a snapshot that merges and is broadcast", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    await h.send(bob, { t: "op", ops: [{ key: "b", hlc: [500, 0, 2], value: "bob" }] });
    bob.clear();
    await h.send(host, {
      t: "snapshot_push",
      state: { a: { hlc: [10, 0, 1], value: "host" }, b: { hlc: [1, 0, 1], value: "old" } },
    });
    const snap = bob.last("snapshot")!;
    expect(snap.state.a).toEqual({ hlc: [10, 0, 1], value: "host", deleted: false });
    expect(snap.state.b.value).toBe("bob"); // newer op survives the merge
    expect(host.of("snapshot")).toHaveLength(0);
  });

  it("host can replace state outright", async () => {
    const host = await h.create();
    await h.send(host, { t: "op", ops: [{ key: "gone", hlc: [9, 0, 1], value: 1 }] });
    await h.send(host, { t: "snapshot_push", replace: true, state: { kept: { hlc: [1, 0, 1], value: 2 } } });
    expect([...h.store.entries.keys()]).toEqual(["kept"]);
  });

  it("editors may seed an empty room but not overwrite a populated one", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    await h.send(bob, { t: "snapshot_push", state: { a: { hlc: [1, 0, 2], value: 1 } } });
    expect(host.last("snapshot")?.state.a.value).toBe(1);
    await h.send(bob, { t: "snapshot_push", state: { a: { hlc: [9, 0, 2], value: 9 } } });
    expect(bob.last("err")).toMatchObject({ code: "not_host" });
    expect(h.store.entries.get("a")?.value).toBe(1);
  });
});

// ---- presence --------------------------------------------------------------------

describe("presence", () => {
  it("is relayed to others with zero storage writes", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    const writes = h.store.writes;
    await h.send(bob, {
      t: "presence",
      pose: [1, 2, 3, 0, 0, 0],
      selected_uid: 11,
      dragging_uid: 0,
      follow_peer_id: 1,
      activity: "Framing shot",
    });
    expect(h.store.writes).toBe(writes);
    expect(host.last("presence")).toEqual({
      t: "presence",
      from: 2,
      pose: [1, 2, 3, 0, 0, 0],
      selected_uid: 11,
      dragging_uid: 0,
      follow_peer_id: 1,
      activity: "Framing shot",
    });
    expect(bob.of("presence")).toHaveLength(0);
    expect(h.logic.peerList()[1]).toMatchObject({ selected_uid: 11, follow_peer_id: 1, activity: "Framing shot" });
  });
});

// ---- soft locks -------------------------------------------------------------------

describe("soft locks", () => {
  it("acquire, block other editors, and expire after the TTL", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    const cara = await h.join("Cara");

    await h.send(bob, { t: "lock", uid: 42, action: "acquire" });
    const locks = host.last("locks")!.locks;
    expect(locks["42"]).toEqual({ peer_id: 2, name: "Bob", color: PEER_PALETTE[1], expires_at: h.now + LOCK_TTL_MS });

    await h.send(cara, { t: "lock", uid: 42, action: "acquire" });
    expect(cara.last("err")).toMatchObject({ code: "locked", uid: 42, peer_id: 2 });

    host.clear();
    await h.send(cara, {
      t: "op",
      ops: [
        { key: "scene:42", hlc: [10, 0, 3], value: "blocked" },
        { key: "scene:43", hlc: [10, 0, 3], value: "fine" },
      ],
    });
    expect(cara.last("err")).toMatchObject({ code: "locked", uids: [42] });
    expect(host.last("op")?.ops.map((o: Msg) => o.key)).toEqual(["scene:43"]);

    // The holder itself can still write.
    await h.send(bob, { t: "op", ops: [{ key: "rig:42", hlc: [11, 0, 2], value: "mine" }] });
    expect(h.store.entries.get("rig:42")?.value).toBe("mine");

    h.now += LOCK_TTL_MS + 1;
    await h.send(cara, { t: "op", ops: [{ key: "scene:42", hlc: [12, 0, 3], value: "after expiry" }] });
    expect(h.store.entries.get("scene:42")?.value).toBe("after expiry");
    await h.send(cara, { t: "lock", uid: 42, action: "acquire" });
    expect(host.last("locks")!.locks["42"].peer_id).toBe(3);
  });

  it("host overrides locks for edits, acquire and release", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    await h.send(bob, { t: "lock", uid: 7, action: "acquire" });

    await h.send(host, { t: "op", ops: [{ key: "scene:7", hlc: [5, 0, 1], value: "host edit" }] });
    expect(h.store.entries.get("scene:7")?.value).toBe("host edit");

    await h.send(host, { t: "lock", uid: 7, action: "acquire" });
    expect(bob.last("locks")!.locks["7"].peer_id).toBe(1);

    await h.send(bob, { t: "lock", uid: 7, action: "release" });
    expect(bob.last("err")).toMatchObject({ code: "locked" });

    await h.send(bob, { t: "lock", uid: 7, action: "acquire" });
    await h.send(host, { t: "lock", uid: 7, action: "release" });
    expect(bob.last("locks")!.locks).toEqual({});
  });

  it("holders release their own locks", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    await h.send(bob, { t: "lock", uid: "9", action: "acquire" });
    expect(host.last("locks")!.locks["9"]).toBeDefined();
    await h.send(bob, { t: "lock", uid: 9, action: "release" });
    expect(host.last("locks")!.locks).toEqual({});
  });

  it("presence while dragging renews the lease", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    await h.send(bob, { t: "lock", uid: 3, action: "acquire" });
    const first = host.last("locks")!.locks["3"].expires_at;
    h.now += LOCK_TTL_MS - 1000;
    host.clear();
    await h.send(bob, { t: "presence", pose: [], dragging_uid: 3, selected_uid: 3, follow_peer_id: 0, activity: "Dragging" });
    expect(host.last("locks")!.locks["3"].expires_at).toBe(h.now + LOCK_TTL_MS);
    h.now += 2000; // past the original expiry
    expect(h.logic.locksMap()["3"]?.expires_at).toBeGreaterThan(first);
    expect(h.logic.locksMap()["3"]?.peer_id).toBe(2);
  });
});

// ---- host controls ------------------------------------------------------------------

describe("host controls", () => {
  it("role changes are host only and cannot demote the host", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    await h.send(bob, { t: "role", target_peer_id: 1, role: "viewer" });
    expect(bob.last("err")).toMatchObject({ code: "not_host" });
    await h.send(host, { t: "role", target_peer_id: 1, role: "viewer" });
    expect(host.last("err")).toMatchObject({ code: "bad_role" });
    await h.send(host, { t: "role", target_peer_id: 99, role: "viewer" });
    expect(host.last("err")).toMatchObject({ code: "no_peer" });

    await h.send(bob, { t: "lock", uid: 5, action: "acquire" });
    bob.clear();
    await h.send(host, { t: "role", target_peer_id: 2, role: "viewer" });
    expect(bob.last("peers")!.peers[1].role).toBe("viewer");
    expect(bob.last("locks")!.locks).toEqual({}); // demotion drops locks
    await h.send(bob, { t: "op", ops: [{ key: "a", hlc: [1, 0, 2], value: 1 }] });
    expect(bob.last("err")).toMatchObject({ code: "read_only" });
  });

  it("workshop mode sets the default role and optionally applies it", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    await h.send(bob, { t: "lock", uid: 8, action: "acquire" });
    bob.clear();

    await h.send(host, { t: "workshop", default_role: "viewer", apply_to_existing: false });
    expect(bob.last("peers")).toMatchObject({ default_role: "viewer" });
    expect(bob.last("peers")!.peers[1].role).toBe("editor");
    expect(h.store.meta?.default_role).toBe("viewer");
    expect((await h.join("Student")).last("welcome")).toMatchObject({ role: "viewer", default_role: "viewer" });

    bob.clear();
    await h.send(host, { t: "workshop", default_role: "viewer", apply_to_existing: true });
    expect(bob.last("peers")!.peers.map((p: Msg) => p.role)).toEqual(["host", "viewer", "viewer"]);
    expect(bob.last("locks")!.locks).toEqual({});

    await h.send(host, { t: "workshop", default_role: "editor", apply_to_existing: true });
    expect(host.last("peers")!.peers.map((p: Msg) => p.role)).toEqual(["host", "editor", "editor"]);

    await h.send(bob, { t: "workshop", default_role: "viewer" });
    expect(bob.last("err")).toMatchObject({ code: "not_host" });
  });

  it("kick notifies the target, closes 4003, releases locks and updates peers", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    const cara = await h.join("Cara");
    await h.send(bob, { t: "lock", uid: 4, action: "acquire" });
    cara.clear();

    await h.send(cara, { t: "kick", target_peer_id: 2 });
    expect(cara.last("err")).toMatchObject({ code: "not_host" });

    await h.send(host, { t: "kick", target_peer_id: 2, reason: "spam" });
    expect(bob.last("kicked")).toEqual({ t: "kicked", reason: "spam" });
    expect(bob.closed?.code).toBe(4003);
    expect(cara.last("peers")!.peers.map((p: Msg) => p.peer_id)).toEqual([1, 3]);
    expect(cara.last("locks")!.locks).toEqual({});

    // The runtime's later close event for the kicked socket is a no-op.
    cara.clear();
    await h.logic.onClose(bob);
    expect(cara.sent).toHaveLength(0);
  });

  it("summon is host only and goes to everyone else", async () => {
    const host = await h.create("Director");
    const bob = await h.join("Bob");
    await h.send(host, { t: "summon", pose: [1, 2, 3, 4, 5, 6] });
    expect(bob.last("summon")).toEqual({ t: "summon", from: 1, name: "Director", pose: [1, 2, 3, 4, 5, 6] });
    expect(host.of("summon")).toHaveLength(0);
    await h.send(bob, { t: "summon", pose: [] });
    expect(bob.last("err")).toMatchObject({ code: "not_host" });
  });
});

// ---- disconnects --------------------------------------------------------------------

describe("disconnect handling", () => {
  it("releases a leaver's locks and announces peers + locks", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    await h.send(bob, { t: "lock", uid: 12, action: "acquire" });
    host.clear();
    await h.disconnect(bob);
    expect(host.last("peers")!.peers.map((p: Msg) => p.peer_id)).toEqual([1]);
    expect(host.last("locks")!.locks).toEqual({});
  });

  it("promotes the lowest-id editor when the host leaves", async () => {
    const host = await h.create();
    const viewer = await h.join("V", { want_role: "viewer" });
    const ed3 = await h.join("E3");
    const ed4 = await h.join("E4");
    await h.disconnect(host);
    const peers = ed4.last("peers")!.peers;
    expect(peers.map((p: Msg) => [p.peer_id, p.role])).toEqual([
      [2, "viewer"],
      [3, "host"],
      [4, "editor"],
    ]);
    // The new host has host powers.
    await h.send(ed3, { t: "kick", target_peer_id: 2 });
    expect(viewer.closed?.code).toBe(4003);
  });

  it("promotes the lowest-id peer when only viewers remain", async () => {
    const host = await h.create();
    await h.send(host, { t: "workshop", default_role: "viewer" });
    const v2 = await h.join("V2");
    await h.join("V3");
    await h.disconnect(host);
    expect(v2.last("peers")!.peers.map((p: Msg) => p.role)).toEqual(["host", "viewer"]);
  });

  it("schedules a 30 minute cleanup alarm when the room empties", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    await h.send(host, { t: "op", ops: [{ key: "k", hlc: [1, 0, 1], value: 1 }] });
    await h.disconnect(bob);
    expect(h.store.alarm).toBeNull();
    await h.disconnect(host);
    expect(h.store.alarm).toBe(h.now + IDLE_CLEANUP_MS);

    // Someone rejoining before the alarm cancels it and keeps state.
    const back = await h.join("Bob");
    expect(back.last("welcome")).toMatchObject({ role: "host", state: { k: { value: 1 } } });
    expect(h.store.alarm).toBeNull();

    // An alarm firing while peers are present is a no-op.
    await h.logic.onAlarm();
    expect(h.store.meta).not.toBeNull();

    await h.disconnect(back);
    await h.logic.onAlarm();
    expect(h.store.meta).toBeNull();
    expect(h.store.entries.size).toBe(0);
    const late = await h.join("Late");
    expect(late.last("err")).toMatchObject({ code: "no_room" });
  });

  it("ignores close events from sockets that never joined", async () => {
    const host = await h.create();
    const stranger = h.open();
    host.clear();
    await h.disconnect(stranger);
    expect(host.sent).toHaveLength(0);
  });
});

// ---- hibernation ----------------------------------------------------------------------

describe("hibernation", () => {
  it("peer identity, roles, presence and locks survive via attachments", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    await h.send(bob, { t: "lock", uid: 77, action: "acquire" });
    await h.send(bob, { t: "presence", pose: [], selected_uid: 77, dragging_uid: 0, follow_peer_id: 0, activity: "Posing" });
    await h.send(host, { t: "op", ops: [{ key: "k", hlc: [1, 0, 1], value: "v" }] });
    const before = h.logic.peerList();

    h.hibernate();

    expect(h.logic.peerList()).toEqual(before);
    expect(h.logic.locksMap()["77"]?.peer_id).toBe(2);
    expect(h.logic.stateObject()).toEqual({ k: { hlc: [1, 0, 1], value: "v", deleted: false } });

    const cara = await h.join("Cara");
    expect(cara.last("welcome")).toMatchObject({ peer_id: 3, color: PEER_PALETTE[2] });
    await h.send(cara, { t: "op", ops: [{ key: "scene:77", hlc: [5, 0, 3], value: "x" }] });
    expect(cara.last("err")).toMatchObject({ code: "locked" });
    await h.send(bob, { t: "role", target_peer_id: 3, role: "viewer" });
    expect(bob.last("err")).toMatchObject({ code: "not_host" });
  });

  it("attachments are plain JSON-serializable data", async () => {
    const host = await h.create("Andrew");
    const att = host.deserializeAttachment() as Msg;
    expect(JSON.parse(JSON.stringify(att))).toEqual(att);
    expect(att).toMatchObject({ v: 1, room: ROOM, joined: true, peer_id: 1, name: "Andrew", role: "host" });
  });
});

// ---- limits --------------------------------------------------------------------------

describe("safety limits", () => {
  it("closes sockets that send frames over 256 KiB", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    host.clear();
    const big = JSON.stringify({ t: "presence", pose: "x".repeat(MAX_MESSAGE_BYTES) });
    await h.logic.onMessage(bob, big);
    expect(bob.last("err")).toMatchObject({ code: "too_large" });
    expect(bob.closed?.code).toBe(1009);
    expect(host.of("presence")).toHaveLength(0);
    expect(host.last("peers")!.peers).toHaveLength(1);
  });

  it("counts UTF-8 bytes, not UTF-16 units", async () => {
    const host = await h.create();
    const s = JSON.stringify({ t: "presence", activity: "é".repeat(MAX_MESSAGE_BYTES / 2 + 10) });
    expect(s.length).toBeLessThan(MAX_MESSAGE_BYTES);
    await h.logic.onMessage(host, s);
    expect(host.closed?.code).toBe(1009);
  });

  it("rejects binary frames and non-JSON", async () => {
    const host = await h.create();
    await h.logic.onMessage(host, new ArrayBuffer(4));
    expect(host.last("err")).toMatchObject({ code: "bad_frame" });
    await h.logic.onMessage(host, "{nope");
    expect(host.last("err")).toMatchObject({ code: "bad_request" });
    await h.logic.onMessage(host, "[1,2]");
    expect(host.last("err")).toMatchObject({ code: "bad_request" });
  });

  it("rate limits floods with a token bucket and recovers", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    host.clear();
    const frame = { t: "presence", pose: [], selected_uid: 0, dragging_uid: 0, follow_peer_id: 0, activity: "x" };
    for (let i = 0; i < RATE_BUCKET_CAPACITY + 10; i++) await h.send(bob, frame);
    expect(host.of("presence")).toHaveLength(RATE_BUCKET_CAPACITY - 1); // hello spent one token
    // Dropped presence is silent: an error would be pinned on an unrelated pending request.
    expect(bob.of("err").filter((e) => e.code === "rate_limited")).toHaveLength(0);
    expect(bob.closed).toBeNull();

    h.now += 1000;
    host.clear();
    await h.send(bob, frame);
    expect(host.of("presence")).toHaveLength(1);
  });

  it("disconnects sockets that keep flooding", async () => {
    await h.create();
    const bob = await h.join("Bob");
    for (let i = 0; i < RATE_BUCKET_CAPACITY + RATE_MAX_DROPPED; i++) await h.logic.onMessage(bob, '{"t":"ping"}');
    expect(bob.closed?.code).toBe(4008);
  });
});

// ---- SQLite store ----------------------------------------------------------------------

/** Adapts node:sqlite to the DO `ctx.storage.sql.exec` shape. */
function sqliteStorage(): SqlStorageLike & { db: DatabaseSync; alarm: number | null } {
  const db = new DatabaseSync(":memory:");
  const storage = {
    db,
    alarm: null as number | null,
    sql: {
      exec(query: string, ...bindings: unknown[]) {
        const stmt = db.prepare(query);
        const isRead = /^\s*select/i.test(query);
        const rows = isRead ? stmt.all(...bindings) : (stmt.run(...bindings), []);
        return { toArray: () => rows as Record<string, unknown>[] };
      },
    },
    async deleteAll() {
      for (const r of db.prepare("SELECT name FROM sqlite_master WHERE type = 'table'").all()) {
        db.exec(`DROP TABLE "${String(r.name)}"`);
      }
      storage.alarm = null;
    },
    async setAlarm(t: number) {
      storage.alarm = t;
    },
    async deleteAlarm() {
      storage.alarm = null;
    },
  };
  return storage;
}

describe("SqlRoomStore", () => {
  it("round-trips meta and entries through SQLite", async () => {
    const storage = sqliteStorage();
    const store = new SqlRoomStore(storage);
    expect(store.loadMeta()).toBeNull();
    const meta: RoomMeta = {
      room: ROOM,
      map: "dl_midtown",
      default_role: "viewer",
      pass_hash: "ab",
      pass_salt: "cd",
      next_peer_id: 3,
      created_at: 1,
    };
    store.saveMeta(meta);
    store.saveMeta({ ...meta, next_peer_id: 4 });
    expect(new SqlRoomStore(storage).loadMeta()).toEqual({ ...meta, next_peer_id: 4 });

    store.putEntries([
      ["a", { hlc: [1, 2, 3], value: { nested: [1, "two"] }, deleted: false }],
      ["b", { hlc: [4, 5, 6], value: null, deleted: true }],
    ]);
    store.putEntries([["a", { hlc: [7, 0, 1], value: 42, deleted: false }]]);
    expect(Object.fromEntries(new SqlRoomStore(storage).loadEntries())).toEqual({
      a: { hlc: [7, 0, 1], value: 42, deleted: false },
      b: { hlc: [4, 5, 6], value: null, deleted: true },
    });

    store.replaceEntries(new Map([["c", { hlc: [1, 1, 1], value: "c", deleted: false }]]));
    expect([...store.loadEntries().keys()]).toEqual(["c"]);

    await store.setAlarm(99);
    expect(storage.alarm).toBe(99);
    await store.clear();
    expect(storage.alarm).toBeNull();
    expect(store.loadMeta()).toBeNull();
    expect(store.loadEntries().size).toBe(0);
  });

  it("drives a full room session end to end", async () => {
    const storage = sqliteStorage();
    const sockets: FakeSocket[] = [];
    let logic = new RoomLogic({ sockets: () => sockets.filter((s) => !s.closed), store: new SqlRoomStore(storage) });
    const open = () => {
      const ws = new FakeSocket();
      sockets.push(ws);
      logic.onOpen(ws, ROOM);
      return ws;
    };
    const host = open();
    await logic.onMessage(host, JSON.stringify({ t: "hello", v: 1, name: "H", passcode: "pw", create: true, map: "m" }));
    await logic.onMessage(host, JSON.stringify({ t: "op", ops: [{ key: "x", hlc: [1, 0, 1], value: [1, 2] }] }));

    // Fresh instance + fresh store object, same database: like a DO restart.
    logic = new RoomLogic({ sockets: () => sockets.filter((s) => !s.closed), store: new SqlRoomStore(storage) });
    const bob = open();
    await logic.onMessage(bob, JSON.stringify({ t: "hello", v: 1, name: "B", passcode: "pw", create: false }));
    expect(bob.last("welcome")).toMatchObject({ peer_id: 2, map: "m", state: { x: { value: [1, 2] } } });
  });
});

// ---- Worker + Durable Object wrappers ----------------------------------------------

describe("worker routing", () => {
  function fakeEnv() {
    const fetched: Request[] = [];
    const idFromName = vi.fn((name: string) => ({ name }));
    const env = {
      COLLAB_ROOM: {
        idFromName,
        get: vi.fn(() => ({
          fetch: async (req: Request) => {
            fetched.push(req);
            return new Response("upgraded", { status: 200 });
          },
        })),
      },
    } as unknown as Env;
    return { env, fetched, idFromName };
  }

  it("serves /health and /info with CORS headers", async () => {
    const { env } = fakeEnv();
    const health = await handleRequest(new Request("https://relay.example/health"), env);
    expect(health.status).toBe(200);
    expect(health.headers.get("Access-Control-Allow-Origin")).toBe("*");
    expect(await health.json()).toEqual({ ok: true, protocol: 1 });

    const info = await handleRequest(new Request("https://relay.example/info"), env);
    expect(info.headers.get("Access-Control-Allow-Origin")).toBe("*");
    expect(await info.json()).toMatchObject({ protocol: 1, max_peers: 8, max_message_bytes: 262144, max_state_keys: 4096 });

    const pre = await handleRequest(new Request("https://relay.example/info", { method: "OPTIONS" }), env);
    expect(pre.status).toBe(204);
    expect(pre.headers.get("Access-Control-Allow-Methods")).toContain("GET");
  });

  it("routes normalized room codes to one Durable Object", async () => {
    const { env, fetched, idFromName } = fakeEnv();
    const res = await handleRequest(
      new Request("https://relay.example/room/dolly-abc-234", { headers: { Upgrade: "websocket" } }),
      env,
    );
    expect(res.status).toBe(200);
    expect(idFromName).toHaveBeenCalledWith("ABC234");
    expect(new URL(fetched[0]!.url).pathname).toBe("/room/ABC234");
  });

  it("rejects bad codes, plain HTTP on room routes, and unknown paths", async () => {
    const { env } = fakeEnv();
    expect((await handleRequest(new Request("https://relay.example/room/OOOOOO", { headers: { Upgrade: "websocket" } }), env)).status).toBe(400);
    expect((await handleRequest(new Request("https://relay.example/room/ABC234"), env)).status).toBe(426);
    expect((await handleRequest(new Request("https://relay.example/nope"), env)).status).toBe(404);
  });

  it("CollabRoom registers the hibernation ping/pong auto-response", () => {
    class Pair {
      constructor(
        public request: string,
        public response: string,
      ) {}
    }
    vi.stubGlobal("WebSocketRequestResponsePair", Pair);
    try {
      const setWebSocketAutoResponse = vi.fn();
      const ctx = { setWebSocketAutoResponse, getWebSockets: () => [], storage: sqliteStorage() };
      new CollabRoom(ctx as unknown as DurableObjectState, {} as Env);
      expect(setWebSocketAutoResponse).toHaveBeenCalledTimes(1);
      expect(setWebSocketAutoResponse.mock.calls[0]![0]).toMatchObject({ request: "ping", response: "pong" });
    } finally {
      vi.unstubAllGlobals();
    }
  });
});

// ---- review hardening regressions ------------------------------------------------

/** `n` entries whose values are `size` ASCII bytes each, stamped by peer 1. */
function bigEntries(n: number, size: number, prefix = "k"): Record<string, Msg> {
  const out: Record<string, Msg> = {};
  for (let i = 0; i < n; i++) out[`${prefix}${i}`] = { hlc: [i + 1, 0, 1], value: "x".repeat(size), deleted: false };
  return out;
}

function seedStore(entries: Record<string, Msg>): void {
  for (const [k, e] of Object.entries(entries)) h.store.entries.set(k, e as Entry);
  h.hibernate();
}

describe("lock cap keeps attachments small", () => {
  it("refuses a peer's 33rd lock with state_full, prunes expired ones first", async () => {
    const host = await h.create();
    const bob = await h.join("é".repeat(32));
    for (let uid = 1; uid <= MAX_LOCKS_PER_PEER; uid++) await h.send(bob, { t: "lock", uid: 9_007_199_254_740_000 + uid, action: "acquire" });
    expect(Object.keys(h.logic.locksMap())).toHaveLength(MAX_LOCKS_PER_PEER);
    await h.send(bob, { t: "presence", pose: [], activity: "é".repeat(64) });
    expect(JSON.stringify(bob.deserializeAttachment()).length).toBeLessThan(2048);

    host.clear();
    await h.send(bob, { t: "lock", uid: 5, action: "acquire" });
    expect(bob.last("err")).toMatchObject({ code: "state_full", uid: 5 });
    expect(host.of("locks")).toHaveLength(0);
    expect(Object.keys((bob.deserializeAttachment() as Msg).locks)).toHaveLength(MAX_LOCKS_PER_PEER);

    // Re-acquiring an already-held uid at the cap is a renewal, not a new lock.
    await h.send(bob, { t: "lock", uid: 9_007_199_254_740_001, action: "acquire" });
    expect(host.last("locks")).toBeDefined();

    h.now += LOCK_TTL_MS + 1;
    await h.send(bob, { t: "lock", uid: 5, action: "acquire" });
    expect(Object.keys((bob.deserializeAttachment() as Msg).locks)).toEqual(["5"]);
  });
});

describe("large state is chunked under the frame limit", () => {
  it("welcome carries chunk 0 and the rest follow as snapshot merges", async () => {
    await h.create();
    const state = bigEntries(40, 20_000);
    seedStore(state);
    const bob = await h.join("Bob");
    const w = bob.last("welcome")!;
    const snaps = bob.of("snapshot");
    expect(snaps.length).toBeGreaterThanOrEqual(3);
    expect(snaps.every((s) => s.replace === undefined)).toBe(true);
    expect(Math.max(...bob.sizes)).toBeLessThanOrEqual(MAX_MESSAGE_BYTES);
    const merged = Object.assign({}, w.state, ...snaps.map((s) => s.state));
    expect(Object.keys(merged).sort()).toEqual(Object.keys(state).sort());
    // welcome precedes every follow-up chunk
    expect(bob.sent.findIndex((m) => m.t === "welcome")).toBeLessThan(bob.sent.findIndex((m) => m.t === "snapshot"));
  });

  it("snapshot_push replace broadcasts replace on chunk 0 only", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    await h.send(host, { t: "op", ops: [{ key: "gone", hlc: [9, 0, 1], value: 1 }] });
    bob.clear();
    const state = bigEntries(24, 10_000);
    const frame = JSON.stringify({ t: "snapshot_push", replace: true, state });
    expect(Buffer.byteLength(frame)).toBeLessThanOrEqual(MAX_MESSAGE_BYTES);
    await h.logic.onMessage(host, frame);
    const snaps = bob.of("snapshot");
    expect(snaps.length).toBe(2);
    expect(snaps[0]!.replace).toBe(true);
    expect(snaps[1]!.replace).toBeUndefined();
    expect(Math.max(...bob.sizes)).toBeLessThanOrEqual(MAX_MESSAGE_BYTES);
    const merged = Object.assign({}, ...snaps.map((s) => s.state));
    expect(Object.keys(merged).sort()).toEqual(Object.keys(state).sort());
    expect(h.store.entries.has("gone")).toBe(false);
  });

  it("small replace pushes still tell peers to replace", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    await h.send(host, { t: "snapshot_push", replace: true, state: { a: { hlc: [1, 0, 1], value: 1 } } });
    expect(bob.last("snapshot")).toEqual({ t: "snapshot", replace: true, state: { a: { hlc: [1, 0, 1], value: 1, deleted: false } } });
    // A merge push (and a non-host's replace request) never carries replace.
    await h.send(host, { t: "snapshot_push", state: { b: { hlc: [1, 0, 1], value: 2 } } });
    expect(bob.last("snapshot")!.replace).toBeUndefined();
  });

  it("accepted ops are re-broadcast in frames under the limit", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    bob.clear();
    const ops = Object.entries(bigEntries(24, 10_000)).map(([key, e]) => ({ key, ...e }));
    const frame = JSON.stringify({ t: "op", ops });
    expect(Buffer.byteLength(frame)).toBeLessThanOrEqual(MAX_MESSAGE_BYTES);
    await h.logic.onMessage(host, frame);
    const frames = bob.of("op");
    expect(frames.length).toBe(2);
    expect(frames.every((f) => f.from === 1)).toBe(true);
    expect(frames.flatMap((f) => f.ops.map((o: Msg) => o.key))).toEqual(ops.map((o) => o.key));
    expect(Math.max(...bob.sizes)).toBeLessThanOrEqual(STATE_CHUNK_BYTES + 64);
  });

  it("refuses a single op that could never fit in one chunk", async () => {
    const host = await h.create();
    await h.send(host, { t: "op", ops: [{ key: "huge", hlc: [1, 0, 1], value: "x".repeat(STATE_CHUNK_BYTES) }] });
    expect(host.last("err")).toMatchObject({ code: "too_large", keys: ["huge"] });
    expect(h.store.entries.has("huge")).toBe(false);
  });
});

describe("HLC ownership and clock skew", () => {
  it("refuses ops stamped with another peer's id or too far in the future", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    host.clear();
    await h.send(bob, {
      t: "op",
      ops: [
        { key: "spoof", hlc: [1, 0, 1], value: "as host" },
        { key: "future", hlc: [h.now + MAX_CLOCK_SKEW_MS + 1, 0, 2], value: "wins forever" },
        { key: "edge", hlc: [h.now + MAX_CLOCK_SKEW_MS, 0, 2], value: "ok" },
      ],
    });
    expect(bob.last("err")).toMatchObject({ code: "bad_request", keys: ["spoof", "future"] });
    expect(host.last("op")!.ops.map((o: Msg) => o.key)).toEqual(["edge"]);
    expect([...h.store.entries.keys()]).toEqual(["edge"]);
  });

  it("filters future-stamped snapshot entries but accepts any peer id", async () => {
    const host = await h.create();
    await h.send(host, {
      t: "snapshot_push",
      state: {
        other: { hlc: [5, 0, 7], value: "from an earlier session" },
        future: { hlc: [h.now + MAX_CLOCK_SKEW_MS + 1, 0, 1], value: "x" },
      },
    });
    expect([...h.store.entries.keys()]).toEqual(["other"]);
  });
});

describe("passcode TOCTOU", () => {
  it("re-checks the room after hashing so a re-created room cannot be joined with the old passcode", async () => {
    const host = await h.create("Host", { passcode: "old" });
    await h.disconnect(host);

    const realDigest = crypto.subtle.digest.bind(crypto.subtle);
    let release!: () => void;
    const gate = new Promise<void>((r) => (release = r));
    const spy = vi.spyOn(crypto.subtle, "digest").mockImplementationOnce(async (alg, data) => {
      await gate;
      return realDigest(alg, data);
    });
    try {
      const joiner = h.open();
      const pending = h.send(joiner, { t: "hello", v: 1, name: "Late", passcode: "old", create: false });
      await h.logic.onAlarm(); // idle room wiped...
      const owner = await h.create("Owner", { passcode: "new" }); // ...and re-created by someone else
      expect(owner.last("welcome")).toBeDefined();
      release();
      await pending;
      expect(joiner.last("err")).toMatchObject({ code: "bad_passcode" });
      expect(joiner.closed?.code).toBe(4001);
      expect(h.logic.peerList().map((p) => p.name)).toEqual(["Owner"]);
    } finally {
      spy.mockRestore();
    }
  });
});

describe("rate limiting never hides a refusal from the barrier", () => {
  async function drain(ws: FakeSocket): Promise<void> {
    for (let i = 0; i < RATE_BUCKET_CAPACITY; i++) await h.send(ws, { t: "presence", pose: [] });
    ws.clear();
  }

  it("answers pings and reports dropped ops with their keys, in order", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    await drain(bob);
    host.clear();
    await h.send(bob, { t: "op", ops: [{ key: "a", hlc: [1, 0, 2], value: 1 }, { key: "b", hlc: [1, 0, 2], value: 2 }] });
    await h.send(bob, { t: "ping", ts: "b1" });
    expect(bob.sent).toEqual([
      { t: "err", code: "rate_limited", msg: expect.any(String), keys: ["a", "b"] },
      { t: "pong", ts: "b1" },
    ]);
    expect(host.of("op")).toHaveLength(0);
    expect(h.store.entries.size).toBe(0);
  });

  it("reports dropped snapshot_push and lock frames, drops presence quietly", async () => {
    await h.create();
    const bob = await h.join("Bob");
    await drain(bob);
    await h.send(bob, { t: "snapshot_push", state: {} });
    await h.send(bob, { t: "lock", uid: 1, action: "acquire" });
    await h.send(bob, { t: "presence", pose: [] });
    expect(bob.sent.map((m) => [m.t, m.code])).toEqual([
      ["err", "rate_limited"],
      ["err", "rate_limited"],
    ]);
  });
});

describe("server-initiated closes finish their bookkeeping", () => {
  function slowAlarm(): void {
    h.store.setAlarm = async (at: number) => {
      await new Promise((r) => setTimeout(r, 5));
      h.store.alarm = at;
    };
  }

  it("too_large close of the last peer has armed the cleanup alarm on return", async () => {
    const host = await h.create();
    slowAlarm();
    await h.logic.onMessage(host, "x".repeat(MAX_MESSAGE_BYTES + 1));
    expect(host.closed?.code).toBe(1009);
    expect(h.store.alarm).toBe(h.now + IDLE_CLEANUP_MS);
  });

  it("flood close of the last peer has armed the cleanup alarm on return", async () => {
    const host = await h.create();
    slowAlarm();
    for (let i = 0; i < RATE_BUCKET_CAPACITY + RATE_MAX_DROPPED; i++) await h.logic.onMessage(host, '{"t":"presence"}');
    expect(host.closed?.code).toBe(4008);
    expect(h.store.alarm).toBe(h.now + IDLE_CLEANUP_MS);
  });
});

describe("pre-hello socket squatting", () => {
  it("a full room of joined peers plus squatters still admits a new socket", async () => {
    await h.create();
    for (let i = 2; i <= MAX_PEERS - 1; i++) await h.join(`P${i}`);
    const squatters: FakeSocket[] = [];
    for (let i = 0; i < MAX_PENDING_SOCKETS; i++) {
      squatters.push(h.open());
      h.now += 1;
    }
    expect(await h.logic.makeRoomForSocket()).toBe(true);
    expect(squatters[0]!.closed?.code).toBe(4000);
    const late = await h.join("Late");
    expect(late.last("welcome")).toBeDefined();
    expect(h.logic.peerList()).toHaveLength(MAX_PEERS);
  });

  it("does not evict anyone while under the ceiling", async () => {
    await h.create();
    const s = h.open();
    expect(await h.logic.makeRoomForSocket()).toBe(true);
    expect(s.closed).toBeNull();
  });
});

describe("prototype-key safety", () => {
  it("rejects __proto__/constructor/prototype keys and builds null-prototype state", async () => {
    expect(parseOp({ key: "__proto__", hlc: [1, 0, 1], value: 1 })).toBeNull();
    expect(parseOp({ key: "constructor", hlc: [1, 0, 1], value: 1 })).toBeNull();
    expect(parseOp({ key: "prototype", hlc: [1, 0, 1], value: 1 })).toBeNull();
    expect(parseState(JSON.parse('{"__proto__":{"hlc":[1,0,1],"value":1},"ok":{"hlc":[1,0,1],"value":2}}'))!.size).toBe(1);

    const host = await h.create();
    await h.logic.onMessage(
      host,
      '{"t":"op","ops":[{"key":"__proto__","hlc":[1,0,1],"value":{"polluted":true}},{"key":"constructor","hlc":[1,0,1],"value":1}]}',
    );
    await h.logic.onMessage(host, '{"t":"snapshot_push","state":{"__proto__":{"hlc":[2,0,1],"value":{"polluted":true}}}}');
    expect(h.store.entries.size).toBe(0);
    expect(({} as Msg).polluted).toBeUndefined();
    expect(Object.getPrototypeOf(h.logic.stateObject())).toBeNull();
  });
});

describe("binary frames", () => {
  it("are size-checked before anything else", async () => {
    const host = await h.create();
    await h.logic.onMessage(host, new ArrayBuffer(MAX_MESSAGE_BYTES + 1));
    expect(host.last("err")).toMatchObject({ code: "too_large" });
    expect(host.closed?.code).toBe(1009);
  });

  it("spend rate tokens, so a binary flood is disconnected", async () => {
    await h.create();
    const bob = await h.join("Bob");
    for (let i = 0; i < RATE_BUCKET_CAPACITY + RATE_MAX_DROPPED; i++) await h.logic.onMessage(bob, new ArrayBuffer(8));
    expect(bob.closed?.code).toBe(4008);
    expect(bob.of("err").filter((e) => e.code === "bad_frame").length).toBeLessThanOrEqual(RATE_BUCKET_CAPACITY);
  });
});

describe("payload and room size caps", () => {
  it("drops oversized presence and summon poses", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    host.clear();
    bob.clear();
    const pose = "p".repeat(1100);
    await h.send(bob, { t: "presence", pose, activity: "x" });
    expect(bob.last("err")).toMatchObject({ code: "bad_request" });
    expect(host.of("presence")).toHaveLength(0);
    await h.send(host, { t: "summon", pose });
    expect(host.last("err")).toMatchObject({ code: "bad_request" });
    expect(bob.of("summon")).toHaveLength(0);
    await h.send(bob, { t: "presence", pose: [1, 2, 3, 4, 5, 6] });
    expect(host.last("presence")!.pose).toEqual([1, 2, 3, 4, 5, 6]);
  });

  it("caps total room state bytes with state_full naming the refused keys", async () => {
    const host = await h.create();
    const per = 180_000;
    seedStore(bigEntries(Math.floor(MAX_STATE_BYTES / per), per));
    const before = h.logic.stateBytes();
    expect(before).toBeLessThanOrEqual(MAX_STATE_BYTES);
    expect(before + per).toBeGreaterThan(MAX_STATE_BYTES);
    await h.send(host, {
      t: "op",
      ops: [
        { key: "overflow", hlc: [h.now, 0, 1], value: "y".repeat(per) },
        { key: "tiny", hlc: [h.now, 0, 1], value: 1 },
      ],
    });
    expect(host.last("err")).toMatchObject({ code: "state_full", keys: ["overflow"] });
    expect(h.store.entries.has("overflow")).toBe(false);
    expect(h.store.entries.get("tiny")?.value).toBe(1);
  });

  it("caps merge snapshot pushes by bytes too, and tracks shrinking values", async () => {
    const host = await h.create();
    const per = 180_000;
    seedStore(bigEntries(Math.floor(MAX_STATE_BYTES / per), per));
    await h.send(host, { t: "snapshot_push", state: { more: { hlc: [h.now, 0, 1], value: "z".repeat(per) } } });
    expect(host.last("err")).toMatchObject({ code: "state_full", keys: ["more"] });
    expect(h.store.entries.has("more")).toBe(false);
    // Overwriting a big value with a small one frees room for the refused key.
    await h.send(host, { t: "op", ops: [{ key: "k0", hlc: [h.now, 0, 1], value: "small" }] });
    await h.send(host, { t: "snapshot_push", state: { more: { hlc: [h.now, 1, 1], value: "z".repeat(per) } } });
    expect(h.store.entries.has("more")).toBe(true);
    expect(h.logic.stateBytes()).toBeLessThanOrEqual(MAX_STATE_BYTES);
  });
});

describe("lock edge cases", () => {
  it("viewers cannot release, and no-op releases do not broadcast", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    const v = await h.join("V", { want_role: "viewer" });
    await h.send(bob, { t: "lock", uid: 3, action: "acquire" });
    await h.send(v, { t: "lock", uid: 3, action: "release" });
    expect(v.last("err")).toMatchObject({ code: "read_only" });
    expect(h.logic.locksMap()["3"]?.peer_id).toBe(2);

    host.clear();
    await h.send(bob, { t: "lock", uid: 99, action: "release" });
    expect(host.of("locks")).toHaveLength(0);
    await h.send(bob, { t: "lock", uid: 3, action: "release" });
    expect(host.last("locks")!.locks).toEqual({});
  });

  it("an editor seeding an empty room cannot write objects another peer has locked", async () => {
    const host = await h.create();
    const bob = await h.join("Bob");
    const cara = await h.join("Cara");
    await h.send(bob, { t: "lock", uid: 42, action: "acquire" });
    host.clear();
    await h.send(cara, {
      t: "snapshot_push",
      state: { "scene:42": { hlc: [1, 0, 3], value: "stolen" }, "scene:43": { hlc: [1, 0, 3], value: "fine" } },
    });
    expect(cara.last("err")).toMatchObject({ code: "locked", uids: [42] });
    expect([...h.store.entries.keys()]).toEqual(["scene:43"]);
    expect(Object.keys(host.last("snapshot")!.state)).toEqual(["scene:43"]);
  });
});

describe("per-player timelines, playback presence, and live rename", () => {
  it("forwards playback presence fields with zero storage writes and clamps invalid times", async () => {
    const host = await h.create("Cravvnn");
    const bob = await h.join("Bob");
    const writesBefore = h.store.writes;
    bob.clear();
    await h.send(host, {
      t: "presence",
      pose: [1, 2, 3, 0, 90, 0, 90],
      playhead_s: 4.25,
      duration_s: 15.0,
      playing: true,
      loop: false,
      clean_view: true,
    });
    expect(h.store.writes).toBe(writesBefore);
    expect(bob.last("presence")).toMatchObject({
      from: 1,
      playhead_s: 4.25,
      duration_s: 15.0,
      playing: true,
      loop: false,
      clean_view: true,
    });

    bob.clear();
    await h.send(host, { t: "presence", playhead_s: -5, duration_s: 999999 });
    const p = bob.last("presence")!;
    expect(p.playhead_s).toBeUndefined();
    expect(p.duration_s).toBeUndefined();
  });

  it("allows live display-name updates via presence and broadcasts updated peers", async () => {
    const host = await h.create("Host");
    const bob = await h.join("DesktopUser");
    host.clear();
    await h.send(bob, { t: "presence", name: "SteamBob" });
    const peers = host.last("peers")!;
    expect(peers.peers.find((p: { peer_id: number }) => p.peer_id === 2)?.name).toBe("SteamBob");
  });

  it("isolates per-player timeline keys tl:<peer_id>:* to their owner (or host)", async () => {
    const host = await h.create("Host");
    const bob = await h.join("Bob");
    const cara = await h.join("Cara");
    await h.send(bob, { t: "op", ops: [{ key: "tl:2:meta", hlc: [10, 0, 2], value: { duration_s: 12 } }] });
    expect(h.store.entries.get("tl:2:meta")?.value).toEqual({ duration_s: 12 });

    // Cara (peer 3) cannot overwrite Bob's (peer 2) timeline
    cara.clear();
    await h.send(cara, { t: "op", ops: [{ key: "tl:2:meta", hlc: [20, 0, 3], value: { duration_s: 99 } }] });
    expect(cara.last("err")).toMatchObject({ code: "bad_request", keys: ["tl:2:meta"] });
    expect(h.store.entries.get("tl:2:meta")?.value).toEqual({ duration_s: 12 });

    // Host can still manage timeline keys
    await h.send(host, { t: "op", ops: [{ key: "tl:2:meta", hlc: [30, 0, 1], value: { duration_s: 8 } }] });
    expect(h.store.entries.get("tl:2:meta")?.value).toEqual({ duration_s: 8 });

    // Non-host cannot write stage:timeline_push or malformed tl:0:* in op or snapshot_push
    bob.clear();
    await h.send(bob, {
      t: "op",
      ops: [
        { key: "stage:timeline_push", hlc: [40, 0, 2], value: { seq: 1, from: 2 } },
        { key: "tl:0:meta", hlc: [41, 0, 2], value: { duration_s: 1 } },
      ],
    });
    expect(bob.last("err")).toMatchObject({
      code: "bad_request",
      keys: ["stage:timeline_push", "tl:0:meta"],
    });
    expect(h.store.entries.has("stage:timeline_push")).toBe(false);
    expect(h.store.entries.has("tl:0:meta")).toBe(false);

    // Host can write stage:timeline_push
    await h.send(host, {
      t: "op",
      ops: [{ key: "stage:timeline_push", hlc: [50, 0, 1], value: { seq: 1, from: 1 } }],
    });
    expect(h.store.entries.get("stage:timeline_push")?.value).toEqual({ seq: 1, from: 1 });
  });

  it("enforces key ownership in snapshot_push for non-hosts seeding an empty room", async () => {
    const host = await h.create("Host2");
    const guest = await h.join("Guest2");
    guest.clear();
    await h.send(guest, {
      t: "snapshot_push",
      state: {
        "tl:1:meta": { hlc: [10, 0, 2], value: { duration_s: 9 } },
        "stage:timeline_push": { hlc: [11, 0, 2], value: { seq: 1, from: 2 } },
        "tl:2:meta": { hlc: [12, 0, 2], value: { duration_s: 5 } },
      },
    });
    expect(guest.last("err")).toMatchObject({
      code: "bad_request",
      keys: ["tl:1:meta", "stage:timeline_push"],
    });
    expect(h.store.entries.has("tl:1:meta")).toBe(false);
    expect(h.store.entries.has("stage:timeline_push")).toBe(false);
    expect(h.store.entries.get("tl:2:meta")?.value).toEqual({ duration_s: 5 });
    expect(host.last("snapshot")?.state).toHaveProperty("tl:2:meta");
  });
});
