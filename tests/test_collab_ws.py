"""Stage Mode collab transport: RFC 6455 frames and the LAN host over real loopback sockets."""
import asyncio
import contextlib
import json
import struct
import time
import unittest
from unittest import mock

from dolly import collab_protocol as cp
from dolly.collab_crdt import HLC, CrdtOp
from dolly.collab_crdt import CollabDocument, HybridClock, SoftLockTable
from dolly.collab_ws import (MAX_FRAGMENTS, OP_BINARY, OP_CLOSE, OP_CONT, OP_PING, OP_TEXT, CollabError,
                             CollabLanServer, CollabWsClient, ConnectionClosed, _close_payload, _FrameError,
                             _parse_close, _Peer, _Request, _Room, accept_key, client_handshake,
                             connect_websocket, encode_frame, read_frame, room_url)

ROOM = "AB3XYZ"


def feed(data):
    reader = asyncio.StreamReader()
    reader.feed_data(data)
    reader.feed_eof()
    return reader


def obj(uid, **extra):
    return {"uid": uid, "kind": "prop", "position": [0, 0, 0], **extra}


class FrameTests(unittest.IsolatedAsyncioTestCase):
    def test_accept_key_matches_rfc_example(self):
        self.assertEqual(accept_key("dGhlIHNhbXBsZSBub25jZQ=="), "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=")

    async def test_frames_roundtrip_with_and_without_mask(self):
        for size in (0, 1, 125, 126, 65535, 65536, 200_000):
            payload = bytes(range(256)) * (size // 256) + bytes(size % 256)
            for masked in (False, True):
                with self.subTest(size=size, masked=masked):
                    frame = encode_frame(OP_BINARY, payload, mask=masked)
                    self.assertEqual(bool(frame[1] & 0x80), masked)
                    fin, opcode, got = await read_frame(feed(frame), max_size=cp.MAX_FRAME_BYTES,
                                                        expect_masked=masked)
                    self.assertEqual((fin, opcode, got), (True, OP_BINARY, payload))

    async def test_frame_guards(self):
        cases = [
            (encode_frame(OP_TEXT, b"x" * 10, mask=False), True, 1002),       # server needs masked
            (encode_frame(OP_TEXT, b"x" * 10, mask=True), False, 1002),       # client refuses masked
            (encode_frame(OP_PING, b"x" * 126, mask=True), True, 1002),       # long control frame
            (encode_frame(OP_PING, b"x", fin=False, mask=True), True, 1002),  # fragmented control
            (bytes([0xC1, 0x80]) + b"\0\0\0\0", True, 1002),                  # RSV1 set
            (bytes([0x83, 0x80]) + b"\0\0\0\0", True, 1002),                  # opcode 3
            (bytes([0x82, 0xFF]) + struct.pack("!Q", cp.MAX_FRAME_BYTES + 1), True, 1009),
        ]
        for frame, masked, code in cases:
            with self.subTest(frame=frame[:4]):
                with self.assertRaises(_FrameError) as ctx:
                    await read_frame(feed(frame), max_size=cp.MAX_FRAME_BYTES, expect_masked=masked)
                self.assertEqual(ctx.exception.close_code, code)

    def test_close_reason_never_splits_a_character(self):
        payload = _close_payload(1000, "é" * 100)
        self.assertLessEqual(len(payload), 125)
        code, reason = _parse_close(payload)
        self.assertEqual((code, reason), (1000, "é" * 61))

    async def test_ipv6_host_header_is_bracketed(self):
        heads = []

        async def capture(reader, writer):
            heads.append(await reader.readuntil(b"\r\n\r\n"))
            writer.write(b"HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n")
            await writer.drain()
            writer.close()

        try:
            server = await asyncio.start_server(capture, "::1", 0)
        except OSError:
            self.skipTest("no IPv6 loopback")
        port = server.sockets[0].getsockname()[1]
        async with server:
            with self.assertRaises(Exception):
                await connect_websocket(f"ws://[::1]:{port}/room/{ROOM}")
        self.assertIn(f"Host: [::1]:{port}\r\n".encode(), heads[0])
        self.assertEqual(CollabLanServer("::1", port).url, f"ws://[::1]:{port}")

    def test_room_url(self):
        self.assertEqual(room_url("wss://relay.example/", "dolly-ab3xyz"), "wss://relay.example/room/AB3XYZ")
        with self.assertRaises(ValueError):
            CollabWsClient("ws://127.0.0.1:1/no-room")
        self.assertEqual(CollabWsClient("ws://127.0.0.1:1", "DOLLY-AB3XYZ").room, ROOM)


class ClientBookkeepingTests(unittest.IsolatedAsyncioTestCase):
    """The optimistic replica without a room: barriers and refusals by hand."""

    def client(self):
        client = CollabWsClient("ws://127.0.0.1:1", ROOM, ping_interval=None)
        client.peer_id = 2
        client.document.clock.rebind(2)
        return client

    def pending(self, client, barrier, *keys, replace=False):
        ops = [client.document.local_set(key, {"v": barrier}) for key in keys]
        req = _Request(barrier, "op", ops, replace=replace)
        client._pending.append(req)
        return req

    def test_skipped_barrier_is_rolled_back(self):
        client = self.client()
        base = client.document.local_set("scene:1", {"v": "room"})
        client.confirmed.apply_op(base)
        self.pending(client, "b1", "scene:1", "scene:2")
        self.pending(client, "b2", "scene:3")
        self.pending(client, "b3", "scene:2")
        # b1's ping was dropped: its pong never comes, b2's does.
        client._handle({"t": "pong", "ts": "b2"})
        self.assertEqual([r.barrier for r in client._pending], ["b3"])
        self.assertEqual(client.confirmed.keys(), ["scene:1", "scene:3"])
        self.assertEqual(client.confirmed.get("scene:1"), {"v": "room"})
        self.assertEqual(client.document.get("scene:1"), {"v": "room"})
        self.assertEqual(client.document.get("scene:2"), {"v": "b3"})  # a later edit still in flight
        self.assertEqual(client.document.get("scene:3"), {"v": "b2"})

    def test_skipped_barrier_with_errors_rolls_back_the_reached_request_too(self):
        client = self.client()
        self.pending(client, "b1", "scene:1")
        self.pending(client, "b2", "scene:2")
        # An error that could belong to either request arrives before b2's pong.
        client._pending[0].errors.append({"t": "err", "code": cp.E_BAD_REQUEST, "keys": ["scene:9"]})
        client._handle({"t": "pong", "ts": "b2"})
        self.assertEqual(client._pending, [])
        self.assertEqual(client.confirmed.keys(), [])
        self.assertEqual(client.document.keys(), [])

    def test_state_full_with_keys_rolls_back_only_those(self):
        client = self.client()
        client.confirmed.apply_op(client.document.local_set("scene:1", {"v": 0}))
        self.pending(client, "b1", "scene:1", "scene:2", "scene:3")
        client._handle({"t": "err", "code": cp.E_STATE_FULL, "msg": "", "keys": ["scene:3"]})
        client._handle({"t": "pong", "ts": "b1"})
        self.assertEqual(client.confirmed.keys(), ["scene:1", "scene:2"])
        self.assertEqual(client.document.keys(), ["scene:1", "scene:2"])

    def test_refused_replace_restores_the_room_state(self):
        client = self.client()
        client.confirmed.apply_op(client.document.local_set("scene:1", {"v": 0}))
        client.document.replace_state({})
        self.pending(client, "b1", "scene:5", replace=True)
        client._handle({"t": "err", "code": cp.E_STATE_FULL, "msg": ""})
        client._handle({"t": "pong", "ts": "b1"})
        self.assertEqual(client.document.keys(), ["scene:1"])
        self.assertEqual(client.confirmed.keys(), ["scene:1"])

    async def test_concurrent_requests_keep_each_barrier_next_to_its_message(self):
        client = self.client()
        wire = []

        class Recorder:
            async def send_text(self, text):
                await asyncio.sleep(0)  # yield, as a real drain may
                wire.append(json.loads(text))

        client.ws = Recorder()
        await asyncio.gather(*(client.lock(uid) for uid in range(1, 21)))
        self.assertEqual(len(wire), 40)
        for message, ping in zip(wire[::2], wire[1::2]):
            self.assertEqual(message["t"], "lock")
            self.assertEqual(ping["t"], "ping")
            req = next(r for r in client._pending if r.barrier == ping["ts"])
            self.assertEqual(req.kind, "lock")
        self.assertEqual([m["uid"] for m in wire[::2]], list(range(1, 21)))


class LanTestCase(unittest.IsolatedAsyncioTestCase):
    server_options: dict = {}

    async def asyncSetUp(self):
        options = {"sweep_interval": 0.05, "presence_interval": 0.05, **self.server_options}
        self.server = await CollabLanServer("127.0.0.1", 0, **options).start()
        self.clients = []

    async def asyncTearDown(self):
        for client in self.clients:
            await client.close()
        await self.server.stop()

    async def join(self, name, *, room=ROOM, create=None, **options):
        """The first client into a room creates it."""
        if create is None:
            create = not any(c.room == room for c in self.clients)
        client = CollabWsClient(self.server.url, room, name=name, ping_interval=None, create=create, **options)
        self.clients.append(client)
        await client.connect()
        return client

    def room(self, code=ROOM):
        return self.server.rooms[code]

    async def eventually(self, condition, timeout=5.0, message="condition never held"):
        deadline = asyncio.get_running_loop().time() + timeout
        while not condition():
            if asyncio.get_running_loop().time() > deadline:
                self.fail(message)
            await asyncio.sleep(0.01)

    async def converged(self, *clients, code=ROOM):
        room_doc = self.room(code).doc
        await self.eventually(lambda: all(c.document.digest() == room_doc.digest() and not c._pending
                                          for c in clients),
                              message="replicas did not converge")

    async def roles_seen(self, client, expected):
        await self.eventually(lambda: {p["peer_id"]: p["role"] for p in client.peers} == expected,
                              message=f"{client.name} never saw roles {expected}")

    async def err_after(self, client, mark, code=None):
        err = await client.wait_for("err", since=mark)
        if code is not None:
            self.assertEqual(err["code"], code, err)
        return err


class RoomTests(LanTestCase):
    async def test_create_and_join(self):
        host = await self.join("Host", passcode="secret", map_name="street_test")
        self.assertEqual((host.peer_id, host.role, host.color), (1, "host", cp.PEER_COLORS[0]))
        self.assertEqual(host.host_id, 1)
        mark = host.mark()
        guest = await self.join("Guest", passcode="secret")
        welcome = guest.history[0]
        self.assertEqual(set(welcome), {"t", "v", "room", "peer_id", "role", "color", "map", "default_role",
                                        "peers", "locks", "state"})
        self.assertEqual((guest.peer_id, guest.role, guest.room_map), (2, "editor", "street_test"))
        self.assertEqual(guest.host_id, host.peer_id)
        self.assertNotEqual(guest.color, host.color)
        self.assertEqual([p["peer_id"] for p in guest.peers], [1, 2])
        self.assertEqual(set(guest.peers[0]), {"peer_id", "name", "role", "color", "selected_uid",
                                               "dragging_uid", "follow_peer_id", "activity"})
        peers = await host.wait_for("peers", since=mark)
        self.assertEqual([p["name"] for p in peers["peers"]], ["Host", "Guest"])
        viewer = await self.join("Shy", passcode="secret", want_role="viewer")
        self.assertEqual(viewer.role, "viewer")

    async def test_create_and_join_refusals(self):
        with self.assertRaises(CollabError) as ctx:
            await self.join("Early", create=False)
        self.assertEqual((ctx.exception.code, ctx.exception.close_code), (cp.E_NO_ROOM, cp.CLOSE_NO_ROOM))
        await self.join("Host", passcode="secret", create=True)
        with self.assertRaises(CollabError) as ctx:
            await self.join("Usurper", create=True)
        self.assertEqual((ctx.exception.code, ctx.exception.close_code), (cp.E_ROOM_EXISTS, cp.CLOSE_ROOM_EXISTS))
        for passcode in ("wrong", None):
            with self.subTest(passcode=passcode):
                with self.assertRaises(CollabError) as ctx:
                    await self.join("Intruder", passcode=passcode)
                self.assertEqual(ctx.exception.code, cp.E_BAD_PASSCODE)
                self.assertEqual(ctx.exception.close_code, cp.CLOSE_BAD_PASSCODE)
        self.assertEqual(len(self.room().peers()), 1)
        await self.join("Friend", passcode="secret")
        self.assertEqual(len(self.room().peers()), 2)

    async def test_room_full(self):
        self.server.max_peers = 2
        await self.join("Host")
        await self.join("Two")
        with self.assertRaises(CollabError) as ctx:
            await self.join("Three")
        self.assertEqual((ctx.exception.code, ctx.exception.close_code), (cp.E_ROOM_FULL, cp.CLOSE_ROOM_FULL))

    async def test_idle_room_keeps_state_for_its_host_then_is_cleaned_up(self):
        self.server.idle_cleanup_s = 0.3
        a = await self.join("A", room="AAAAAA", passcode="pw")
        b = await self.join("B", room="BBBBBB")
        self.assertEqual((a.role, b.role), ("host", "host"))
        await a.edit("scene:1", obj(1))
        await self.converged(a, code="AAAAAA")
        self.assertNotIn("scene:1", self.server.rooms["BBBBBB"].doc)
        await a.close()
        await self.eventually(lambda: not self.server.rooms["AAAAAA"].peers())
        # The same host comes back with the same passcode: state survives.
        again = await self.join("A2", room="AAAAAA", passcode="pw", create=True)
        self.assertIn("scene:1", again.document)
        await again.close()
        # A different passcode starts a clean room.
        fresh = await self.join("Other", room="AAAAAA", passcode="new", create=True)
        self.assertEqual(len(fresh.document), 0)
        self.assertEqual(fresh.peer_id, 1)
        await fresh.close()
        await self.eventually(lambda: "AAAAAA" not in self.server.rooms, timeout=3.0)

    async def test_late_join_hydrates_full_snapshot(self):
        host = await self.join("Host")
        await host.update_stage({
            "scene": {str(i): obj(i, position=[i, 0, 0]) for i in range(1, 21)},
            "weather": {"preset": "rain"}, "stage": {"map_name": "street_test"},
        })
        await host.delete("scene:3")
        await self.converged(host)
        late = await self.join("Late")
        self.assertEqual(late.document.digest(), host.document.digest())
        self.assertEqual(late.document.materialize_stage_state(), host.document.materialize_stage_state())
        self.assertNotIn("scene:3", late.document)
        self.assertIsNotNone(late.document.entry("scene:3"))  # tombstone came too

    async def test_late_join_over_frame_cap_arrives_in_chunks(self):
        host = await self.join("Host")
        blob = "x" * 20_000
        ops = [host.document.local_set(f"scene:{i}", obj(i, blob=blob)) for i in range(1, 31)]
        await host.send_ops(ops)
        await self.converged(host)
        self.assertGreater(len(json.dumps(self.room().doc.export_state())), cp.MAX_FRAME_BYTES)
        late = await self.join("Late")
        self.assertLess(len(late.history[0]["state"]), 30)
        await self.converged(late)
        self.assertEqual(len(late.document), 30)

    async def test_concurrent_edits_converge_across_three_peers(self):
        a = await self.join("A")
        b = await self.join("B")
        c = await self.join("C")
        await asyncio.gather(*(
            client.edit("scene:9", obj(9, by=client.name, n=n))
            for n in range(5) for client in (a, b, c)))
        await asyncio.gather(*(client.edit(f"scene:{client.peer_id * 100}", obj(client.peer_id))
                               for client in (a, b, c)))
        await asyncio.gather(a.delete("scene:200"), b.edit("cam:k1", {"fov": 75}),
                             c.edit("weather:preset", "storm"))
        await self.converged(a, b, c)
        self.assertEqual(len({client.document.value_digest() for client in (a, b, c)}), 1)
        self.assertEqual(a.document.get("weather:preset"), "storm")
        self.assertNotIn("scene:200", c.document)
        self.assertEqual(b.confirmed.digest(), self.room().doc.digest())

    async def test_forged_and_future_stamps_are_refused_and_rolled_back(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        mark = guest.mark()
        forged = CrdtOp("scene:5", HLC(guest.document.clock.now().ts_ms, 0, host.peer_id), obj(5))
        future = CrdtOp("scene:6", HLC(10 ** 15, 0, guest.peer_id), obj(6))
        guest.document.apply_ops([forged, future])
        await guest.send_ops([forged, future])
        err = await self.err_after(guest, mark, cp.E_BAD_REQUEST)
        self.assertEqual(err["keys"], ["scene:5", "scene:6"])
        await guest.settled()
        self.assertEqual(len(self.room().doc), 0)
        self.assertEqual(len(guest.document), 0)

    async def test_snapshot_push_rules(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        # Into an empty room, any editor may push.
        guest.document.local_set("scene:1", obj(1))
        await guest.push_snapshot()
        await self.converged(host, guest)
        # Into a non-empty room, only the host.
        mark = guest.mark()
        guest.document.local_set("scene:2", obj(2))
        await guest.push_snapshot()
        await self.err_after(guest, mark, cp.E_NOT_HOST)
        self.assertNotIn("scene:2", self.room().doc)
        await guest.settled()
        self.assertNotIn("scene:2", guest.confirmed)

        mark = guest.mark()
        host.document.local_update({"scene": {"1": obj(1), "3": obj(3)}, "atmosphere": {"fog_opacity": 0.3}})
        self.assertEqual(await host.push_snapshot(), 1)
        snap = await guest.wait_for("snapshot", since=mark)
        self.assertIn("scene:3", snap["state"])
        await self.eventually(lambda: guest.document.get("atmo:fog_opacity") == 0.3)

        # A replacing push resets every replica to exactly the host's state.
        host.document.replace_state({})
        host.document.local_set("scene:7", obj(7))
        await host.push_snapshot(replace=True)
        await self.converged(host, guest)
        self.assertEqual(guest.document.keys(), ["scene:7"])

        viewer = await self.join("Viewer", want_role="viewer")
        mark = viewer.mark()
        await viewer.push_snapshot()
        await self.err_after(viewer, mark, cp.E_READ_ONLY)


class HardeningTests(LanTestCase):
    async def test_snapshot_push_updates_confirmed_and_only_sends_each_piece(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        # A refused push (guest into a non-empty room) rolls the replica back.
        await host.edit("scene:1", obj(1))
        await self.converged(host, guest)
        guest.document.local_set("scene:2", obj(2))
        await guest.push_snapshot()
        await guest.settled()
        self.assertNotIn("scene:2", guest.document)

        big = {f"scene:{uid}": obj(uid, note="x" * 2000) for uid in range(100, 400)}
        for key, value in big.items():
            host.document.local_set(key, value)
        mark = guest.mark()
        pieces = await host.push_snapshot()
        self.assertGreater(pieces, 2)
        await self.converged(host, guest)
        self.assertEqual(host.confirmed.digest(), self.room().doc.digest())
        snapshots = [m for m in guest.history[mark - guest._history_base:] if m["t"] == "snapshot"]
        # Each piece goes out once, holding only what it changed (scene:1 was already there).
        self.assertEqual(sum(len(m["state"]) for m in snapshots), len(big))

        # A replacing push leaves confirmed exactly the host's state too.
        host.document.replace_state({})
        host.document.local_set("scene:7", obj(7))
        await host.push_snapshot(replace=True)
        await self.converged(host, guest)
        self.assertEqual(host.confirmed.keys(), ["scene:7"])
        self.assertEqual(guest.confirmed.keys(), ["scene:7"])

    async def test_guest_push_into_empty_room_respects_locks(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        await host.lock(5)
        await self.eventually(lambda: guest.locks.owner(5) == host.peer_id)
        guest.document.local_set("scene:5", obj(5))
        guest.document.local_set("scene:6", obj(6))
        mark = guest.mark()
        await guest.push_snapshot()
        err = await self.err_after(guest, mark, cp.E_LOCKED)
        self.assertEqual(err["uids"], [5])
        await self.converged(host, guest)
        self.assertEqual(self.room().doc.keys(), ["scene:6"])
        self.assertEqual(guest.document.keys(), ["scene:6"])

    async def test_state_full_names_the_refused_keys(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        await guest.edit("scene:1", obj(1))
        await self.converged(host, guest)
        with mock.patch.object(cp, "MAX_STATE_KEYS", 2):
            mark = guest.mark()
            await guest.update_stage({"scene:1": obj(1, intensity=2), "scene:2": obj(2), "scene:3": obj(3)})
            err = await self.err_after(guest, mark, cp.E_STATE_FULL)
            self.assertEqual(err["keys"], ["scene:3"])
            await self.converged(host, guest)
        self.assertEqual(guest.document.keys(), ["scene:1", "scene:2"])
        self.assertEqual(guest.document.get("scene:1")["intensity"], 2)

    async def test_state_bytes_are_capped(self):
        host = await self.join("Host")
        await host.edit("scene:1", obj(1))
        await self.converged(host)
        used = self.room().state_bytes
        with mock.patch.object(cp, "MAX_STATE_BYTES", used + 200):
            mark = host.mark()
            await host.edit("scene:2", obj(2, note="x" * 300))
            err = await self.err_after(host, mark, cp.E_STATE_FULL)
            self.assertEqual(err["keys"], ["scene:2"])
            await host.edit("scene:3", obj(3))
            await self.converged(host)
            self.assertNotIn("scene:2", host.document)
            # A replacing push over the budget is refused whole.
            host.document.local_set("scene:4", obj(4, note="y" * 400))
            mark = host.mark()
            await host.push_snapshot(replace=True)
            await self.err_after(host, mark, cp.E_STATE_FULL)
            await self.converged(host)
        self.assertEqual(self.room().doc.keys(), ["scene:1", "scene:3"])
        self.assertEqual(self.room().state_bytes, sum(self.room().sizes.values()))

    async def test_reconnect_starts_from_the_room_state(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        await guest.edit("scene:80", obj(80))
        await self.converged(host, guest)
        guest.ws.writer.transport.abort()
        await self.eventually(lambda: len(self.room().peers()) == 1)
        # While the guest is away the host replaces the stage and demotes newcomers.
        host.document.replace_state({})
        host.document.local_set("scene:81", obj(81))
        await host.push_snapshot(replace=True)
        await host.workshop("viewer", apply_to_existing=True)
        await host.settled()
        stale = guest.document.local_set("scene:82", obj(82))
        guest._pending.append(_Request("b-lost", "op", [stale]))
        await guest.reconnect(attempts=3, base_delay=0.01)
        self.assertEqual(guest.role, "viewer")
        await self.converged(host, guest)
        self.assertEqual(guest.document.keys(), ["scene:81"])

    async def test_presence_with_a_lock_expiring_mid_check(self):
        times = iter(range(0, 10 ** 9, 250))
        room = _Room(ROOM, self.server)
        room.locks = SoftLockTable(300, lambda: next(times))
        peer = _Peer(ws=None, queue=asyncio.Queue(), peer_id=1, joined=True)
        room.locks.acquire(9, 1)
        self.server._on_presence(room, peer, {"t": "presence", "dragging_uid": 9})
        self.assertEqual(peer.dragging_uid, 9)

    async def test_pose_size_is_capped(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        big = {"pos": [0.123456789] * 200}
        self.assertGreater(len(json.dumps(big)), cp.MAX_POSE_BYTES)
        mark, guest_mark = host.mark(), guest.mark()
        await host.presence(pose=big)
        await self.err_after(host, mark, cp.E_TOO_LARGE)
        mark = host.mark()
        await host.summon(big)
        await self.err_after(host, mark, cp.E_TOO_LARGE)
        await host.summon({"pos": [1, 2, 3]})
        await guest.wait_for("summon", since=guest_mark)
        self.assertFalse(any(m["t"] in ("presence",) for m in guest.history[guest_mark - guest._history_base:]))

    async def test_hello_v_must_be_an_integer(self):
        ws = await connect_websocket(self.server.room_url(ROOM))
        await ws.send_text(cp.encode_message({"t": "hello", "v": True, "create": True}))
        self.assertEqual(json.loads(await ws.recv())["code"], cp.E_BAD_VERSION)
        with self.assertRaises(ConnectionClosed):
            await ws.recv()


class PerPlayerTimelineTests(LanTestCase):
    async def test_only_the_owner_or_the_host_writes_a_timeline(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        await guest.edit(f"tl:{guest.peer_id}:meta", {"duration_s": 4.0, "loop": False})
        await self.converged(host, guest)
        # The relay's guard: a guest may not write the host's lane.
        mark = guest.mark()
        forged = CrdtOp(f"tl:{host.peer_id}:meta", guest.document.clock.now(), {"duration_s": 9.0, "loop": True})
        guest.document.apply_ops([forged])
        await guest.send_ops([forged])
        err = await self.err_after(guest, mark, cp.E_BAD_REQUEST)
        self.assertEqual(err["keys"], [f"tl:{host.peer_id}:meta"])
        await guest.settled()
        self.assertNotIn(f"tl:{host.peer_id}:meta", self.room().doc)
        self.assertNotIn(f"tl:{host.peer_id}:meta", guest.document)
        # The host may write anyone's lane (and a guest's own lane stays theirs).
        await host.edit(f"tl:{guest.peer_id}:cam:0", {"name": "Cam A", "keyframes": []})
        await self.converged(host, guest)
        self.assertEqual(guest.document.get(f"tl:{guest.peer_id}:cam:0"), {"name": "Cam A", "keyframes": []})
        self.assertEqual(guest.document.get(f"tl:{guest.peer_id}:meta"), {"duration_s": 4.0, "loop": False})

    async def test_presence_carries_playback_and_a_live_rename(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        mark = host.mark()
        await guest.presence(pose=None, playhead_s=2.5, duration_s=10.0, playing=True, loop=False,
                             name="Guest Two")
        frame = await host.wait_for("presence", since=mark)
        self.assertEqual((frame["playhead_s"], frame["duration_s"], frame["playing"], frame["loop"]),
                         (2.5, 10.0, True, False))
        self.assertNotIn("name", frame)
        await self.eventually(lambda: [p["name"] for p in host.peers] == ["Host", "Guest Two"],
                              message="the rename never reached the host")
        await self.eventually(lambda: [p["name"] for p in guest.peers] == ["Host", "Guest Two"])
        self.assertEqual(self.room().find(guest.peer_id).name, "Guest Two")
        # Out-of-range playback and non-boolean flags are dropped, not forwarded.
        await asyncio.sleep(0.1)
        mark = host.mark()
        await guest.send({"t": "presence", "playhead_s": 90000, "duration_s": -1, "playing": "yes", "loop": 1})
        frame = await host.wait_for("presence", since=mark)
        self.assertFalse({"playhead_s", "duration_s", "playing", "loop"} & set(frame), frame)

    def test_reconnect_rekeys_only_this_peers_lane(self):
        from dolly.collab_ws import _rekey_timeline
        self.assertEqual(_rekey_timeline("tl:2:strip:5@1.0000", 2, 7), "tl:7:strip:5@1.0000")
        self.assertEqual(_rekey_timeline("tl:3:meta", 2, 7), "tl:3:meta")
        self.assertEqual(_rekey_timeline("tl:2:meta", 0, 7), "tl:2:meta")


class RateLimitTests(LanTestCase):
    server_options = {"rate_capacity": 5, "rate_refill": 0.001, "rate_max_dropped": 10}

    async def test_token_bucket_warns_then_closes(self):
        ws = await connect_websocket(self.server.room_url(ROOM))
        for i in range(20):
            await ws.send_text(cp.encode_message({"t": "ping", "ts": i}))
        replies = []
        with self.assertRaises(ConnectionClosed) as ctx:
            while True:
                replies.append(json.loads(await ws.recv()))
        self.assertEqual(ctx.exception.code, cp.CLOSE_RATE_LIMITED)
        self.assertEqual([r["ts"] for r in replies if r["t"] == "pong"], list(range(5)))
        self.assertEqual([r["code"] for r in replies if r["t"] == "err"], [cp.E_RATE_LIMITED])


class SocketAdmissionTests(LanTestCase):
    server_options = {"hello_timeout": 0.5}

    async def test_hello_deadline_is_not_extended_by_pings(self):
        ws = await connect_websocket(self.server.room_url(ROOM))
        start = time.monotonic()
        with self.assertRaises(ConnectionClosed):
            while time.monotonic() - start < 5:
                await ws.send_text("ping")
                await ws.send_text(cp.encode_message({"t": "ping"}))
                await ws.ping()
                await asyncio.wait_for(ws.recv(), 0.2)
                await asyncio.sleep(0.05)
        self.assertLess(time.monotonic() - start, 3.0)

    async def test_squatters_are_evicted_for_real_joiners(self):
        self.server.max_sockets = 3
        self.server.hello_timeout = 60.0
        host = await self.join("Host")
        squatters = [await connect_websocket(self.server.room_url(ROOM)) for _ in range(2)]
        guest = await self.join("Guest")  # evicts the oldest squatter
        with self.assertRaises(ConnectionClosed) as ctx:
            await asyncio.wait_for(squatters[0].recv(), 3.0)
        self.assertEqual(ctx.exception.code, cp.CLOSE_POLICY)
        await self.eventually(lambda: len(host.peers) == 2)
        self.assertTrue(guest.connected)
        for ws in squatters[1:]:
            await ws.close()

    async def test_endless_empty_continuations_close_1009(self):
        host = await self.join("Host")
        await host.ws.send_frame(OP_TEXT, b"", fin=False)
        with contextlib.suppress(ConnectionClosed):
            for _ in range(MAX_FRAGMENTS + 10):
                await host.ws.send_frame(OP_CONT, b"", fin=False)
        await host.wait_for("closed")
        self.assertEqual(host.closed[0], cp.CLOSE_TOO_BIG)


class RoleTests(LanTestCase):
    async def test_workshop_mode_end_to_end(self):
        teacher = await self.join("Teacher")
        students = [await self.join(f"Student{i}") for i in range(3)]
        alice, bob, carol = students
        await teacher.edit("scene:10", obj(10))
        await self.converged(teacher, *students)

        # Lock all to Viewer.
        await teacher.workshop("viewer", apply_to_existing=True)
        expected = {teacher.peer_id: "host", **{s.peer_id: "viewer" for s in students}}
        for client in (teacher, *students):
            await self.roles_seen(client, expected)
        with self.assertRaises(PermissionError):
            await alice.edit("scene:10", obj(10, position=[9, 9, 9]))

        # A hostile or stale client sends anyway: refused and rolled back.
        mark = bob.mark()
        rogue = bob.document.local_set("scene:10", obj(10, position=[6, 6, 6]))
        self.assertEqual(bob.document.get("scene:10")["position"], [6, 6, 6])
        await bob.send_ops([rogue])
        await self.err_after(bob, mark, cp.E_READ_ONLY)
        await bob.settled()
        self.assertEqual(bob.document.get("scene:10")["position"], [0, 0, 0])
        self.assertEqual(self.room().doc.get("scene:10")["position"], [0, 0, 0])
        mark = bob.mark()
        await bob.lock(10)
        await self.err_after(bob, mark, cp.E_READ_ONLY)

        # New joiners inherit the default role.
        late = await self.join("Late")
        self.assertEqual(late.role, "viewer")

        # Promote one student to Editor; the others stay Viewer.
        await teacher.set_role(alice.peer_id, "editor")
        await self.eventually(lambda: alice.role == "editor")
        await alice.lock("scene:10")
        await self.eventually(lambda: self.room().locks.owner(10) == alice.peer_id)
        await alice.edit("scene:10", obj(10, position=[1, 2, 3]))
        await self.converged(teacher, alice, bob, carol, late)
        self.assertEqual(carol.document.get("scene:10")["position"], [1, 2, 3])
        self.assertEqual([bob.role, carol.role, late.role], ["viewer"] * 3)
        await self.eventually(lambda: carol.locks.owner(10) == alice.peer_id)
        self.assertEqual(carol.lock_info["10"]["name"], "Student0")

        # Kick the student: the socket closes with 4003 and the lock is gone.
        mark = teacher.mark()
        await teacher.kick(alice.peer_id, "class is over")
        await alice.wait_for("closed")
        self.assertEqual(alice.kicked, {"t": "kicked", "reason": "class is over"})
        self.assertEqual(alice.closed[0], cp.CLOSE_KICKED)
        await teacher.wait_for(lambda m: m["t"] == "locks" and not m["locks"], since=mark)
        self.assertIsNone(self.room().locks.owner(10))
        await self.eventually(lambda: alice.peer_id not in {p["peer_id"] for p in teacher.peers})
        with self.assertRaises(CollabError):
            await alice.reconnect(attempts=1)

        # Back to editors for everyone.
        await teacher.workshop("editor", apply_to_existing=True)
        await self.eventually(lambda: bob.role == "editor" and carol.role == "editor")
        await bob.edit("scene:10", obj(10, position=[5, 5, 5]))
        await self.converged(teacher, bob, carol, late)

    async def test_workshop_without_apply_only_changes_new_joiners(self):
        host = await self.join("Host")
        early = await self.join("Early")
        await host.workshop("viewer")
        await self.eventually(lambda: early.default_role == "viewer")
        self.assertEqual(early.role, "editor")
        late = await self.join("Late")
        self.assertEqual(late.role, "viewer")
        # A room created in workshop mode starts that way.
        teacher = await self.join("T", room="CCCCCC", default_role="viewer")
        student = await self.join("S", room="CCCCCC")
        self.assertEqual((teacher.role, student.role), ("host", "viewer"))

    async def test_host_only_messages(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        for send in (lambda: guest.set_role(host.peer_id, "viewer"), lambda: guest.workshop("viewer"),
                     lambda: guest.kick(host.peer_id), lambda: guest.summon({"pos": [0, 0, 0]})):
            mark = guest.mark()
            await send()
            await self.err_after(guest, mark, cp.E_NOT_HOST)
        self.assertEqual(host.role, "host")
        for send, code in ((lambda: host.set_role(99, "viewer"), cp.E_NO_PEER),
                           (lambda: host.set_role(guest.peer_id, "host"), cp.E_BAD_ROLE),
                           (lambda: host.workshop("host"), cp.E_BAD_ROLE),
                           (lambda: host.kick(99), cp.E_NO_PEER),
                           (lambda: host.kick(host.peer_id), cp.E_BAD_REQUEST)):
            mark = host.mark()
            await send()
            await self.err_after(host, mark, code)
        self.assertTrue(host.connected)

    async def test_demotion_releases_locks(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        await guest.lock(11)
        await self.eventually(lambda: self.room().locks.owner(11) == guest.peer_id)
        await host.set_role(guest.peer_id, "viewer")
        await self.eventually(lambda: len(guest.locks) == 0 and guest.role == "viewer")
        self.assertIsNone(self.room().locks.owner(11))

    async def test_host_leaving_hands_host_to_first_editor(self):
        host = await self.join("Host")
        viewer = await self.join("Viewer", want_role="viewer")
        editor = await self.join("Editor")
        await host.close()
        await self.roles_seen(viewer, {viewer.peer_id: "viewer", editor.peer_id: "host"})
        self.assertEqual(editor.role, "host")
        mark = viewer.mark()
        await editor.summon({"pos": [1, 2, 3]})
        summon = await viewer.wait_for("summon", since=mark)
        self.assertEqual((summon["from"], summon["name"]), (editor.peer_id, "Editor"))


class LockTests(LanTestCase):
    server_options = {"lock_ttl_ms": 300}

    async def test_lock_conflicts_override_and_expiry(self):
        host = await self.join("Host")
        a = await self.join("A")
        b = await self.join("B")
        await a.edit("scene:21", obj(21, intensity=1))
        await a.lock("scene:21")
        await self.eventually(lambda: b.locks.owner(21) == a.peer_id)

        mark = b.mark()
        await b.lock(21)
        err = await self.err_after(b, mark, cp.E_LOCKED)
        self.assertEqual((err["uid"], err["peer_id"]), (21, a.peer_id))

        # A guest's edit of a locked object is refused and rolled back; rig:21 is the same object.
        mark = b.mark()
        await b.edit("scene:21", obj(21, intensity=99))
        await b.edit("rig:21", {"pose": {}})
        await b.edit("scene:22", obj(22))
        err = await self.err_after(b, mark, cp.E_LOCKED)
        self.assertEqual(err["uids"], [21])
        await self.converged(host, a, b)
        self.assertEqual(b.document.get("scene:21")["intensity"], 1)
        self.assertNotIn("rig:21", b.document)
        self.assertIn("scene:22", a.document)

        # The owner edits through its lock, and so does the host.
        await a.edit("scene:21", obj(21, intensity=2))
        await self.converged(host, a, b)  # the host's edit must come after A's, not tie it
        await host.edit("scene:21", obj(21, intensity=3))
        await self.converged(host, a, b)
        self.assertEqual(b.document.get("scene:21")["intensity"], 3)

        # A guest cannot release someone else's lock; the host takes it over.
        mark = b.mark()
        await b.unlock(21)
        await self.err_after(b, mark, cp.E_LOCKED)
        await host.lock(21)
        await self.eventually(lambda: a.locks.owner(21) == host.peer_id)
        await host.unlock(21)
        await self.eventually(lambda: a.locks.owner(21) is None)

        # Unrenewed locks expire on the room's sweep and the release is broadcast.
        await b.lock(23)
        await self.eventually(lambda: a.locks.owner(23) == b.peer_id)
        await self.eventually(lambda: self.room().locks_sent == [] and a.lock_info == {},
                              timeout=3.0, message="lock never expired")
        # Dragging renews the lock through presence.
        await b.lock(23)
        for _ in range(5):
            await asyncio.sleep(0.12)
            await b.presence(dragging_uid=23, activity="Moving")
        self.assertEqual(self.room().locks.owner(23), b.peer_id)

    async def test_lock_cap_viewer_release_and_quiet_noops(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        for uid in range(1, cp.MAX_LOCKS_PER_PEER + 1):
            await guest.lock(uid)
        await guest.settled()
        mark = guest.mark()
        await guest.lock(999)
        err = await self.err_after(guest, mark, cp.E_STATE_FULL)
        self.assertEqual(err["uid"], 999)
        await guest.lock(1)  # renewing a held lock is not a new one
        await guest.settled()
        self.assertEqual(len(self.room().locks.held_by(guest.peer_id)), cp.MAX_LOCKS_PER_PEER)
        # Expired locks no longer count.
        await self.eventually(lambda: not self.room().locks.held_by(guest.peer_id), timeout=3.0)
        mark = guest.mark()
        await guest.lock(999)
        await guest.settled()
        self.assertFalse(any(m["t"] == "err" for m in guest.history[mark - guest._history_base:]))

        # Releasing a lock nobody holds changes nothing and announces nothing.
        await guest.unlock(999)
        await guest.settled()
        mark = host.mark()
        await guest.unlock(999)
        await guest.settled()
        await host.ping()
        await host.wait_for("pong", since=mark)
        self.assertFalse(any(m["t"] == "locks" for m in host.history[mark - host._history_base:]))

        await host.set_role(guest.peer_id, "viewer")
        await self.eventually(lambda: guest.role == "viewer")
        mark = guest.mark()
        await guest.unlock(1)
        await self.err_after(guest, mark, cp.E_READ_ONLY)

    async def test_disconnect_releases_locks(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        await guest.lock(31)
        await guest.lock("rig:32")
        await self.eventually(lambda: len(host.locks) == 2)
        guest.ws.writer.transport.abort()  # no close handshake
        await self.eventually(lambda: len(host.locks) == 0 and len(host.peers) == 1)
        self.assertEqual(self.room().locks.held_by(guest.peer_id), [])


class MessagingTests(LanTestCase):
    async def test_summon_and_presence_fanout(self):
        host = await self.join("Host")
        a = await self.join("A")
        b = await self.join("B")
        marks = a.mark(), b.mark(), host.mark()
        pose = {"pos": [10.0, 20.0, 30.0], "ang": [0.0, 45.0, 0.0], "fov": 70}
        await host.summon(pose)
        for client, mark in ((a, marks[0]), (b, marks[1])):
            summon = await client.wait_for("summon", since=mark)
            self.assertEqual(summon, {"t": "summon", "from": host.peer_id, "name": "Host", "pose": pose})
        await host.settled()
        self.assertFalse(any(m["t"] == "summon" for m in host.history[marks[2]:]))

        # A burst of presence is coalesced; the last state always arrives.
        marks = host.mark(), b.mark()
        for i in range(30):
            await a.presence(pose={"pos": [i, 0, 0]}, selected_uid=7, follow_peer_id=host.peer_id,
                             activity="Posing" + "!" * 80)
        for client, mark in ((host, marks[0]), (b, marks[1])):
            last = await client.wait_for(lambda m: m["t"] == "presence" and m["pose"]["pos"][0] == 29, since=mark)
            self.assertEqual(last, {"t": "presence", "from": a.peer_id, "pose": {"pos": [29, 0, 0]},
                                    "selected_uid": 7, "dragging_uid": 0, "follow_peer_id": host.peer_id,
                                    "activity": ("Posing" + "!" * 80)[:cp.MAX_ACTIVITY_CHARS]})
            seen = [m for m in client.history[mark:] if m["t"] == "presence"]
            self.assertLess(len(seen), 30)
        self.assertFalse(any(m["t"] == "presence" for m in a.history[1:]))
        late = await self.join("Late")
        self.assertEqual(late.peers[1]["selected_uid"], 7)

    async def test_ping_text_and_json(self):
        host = await self.join("Host")
        mark = host.mark()
        await host.ping()
        pong = await host.wait_for("pong", since=mark)
        self.assertIsInstance(pong["ts"], int)
        ws = await connect_websocket(self.server.room_url(ROOM))
        try:
            await ws.send_text("ping")
            self.assertEqual(await ws.recv(), "pong")
            await ws.send_text(cp.encode_message({"t": "ping", "ts": "before hello"}))
            self.assertEqual(json.loads(await ws.recv()), {"t": "pong", "ts": "before hello"})
            await ws.send_text(cp.encode_message({"t": "ping"}))
            self.assertEqual(json.loads(await ws.recv()), {"t": "pong", "ts": None})
            await ws.send_text(cp.encode_message({"t": "hello", "name": "Raw"}))
            self.assertEqual(json.loads(await ws.recv())["t"], "welcome")
            await ws.send_text("ping")
            while (reply := await ws.recv()) != "pong":
                self.assertEqual(json.loads(reply)["t"], "peers")
        finally:
            await ws.close()

    async def test_bad_messages(self):
        ws = await connect_websocket(self.server.room_url(ROOM))
        await ws.send_text(cp.encode_message({"t": "op", "ops": []}))
        self.assertEqual(json.loads(await ws.recv())["code"], cp.E_NOT_JOINED)
        await ws.send_bytes(b"\x00")
        self.assertEqual(json.loads(await ws.recv())["code"], cp.E_BAD_FRAME)
        await ws.send_text(cp.encode_message({"t": "hello", "v": 2, "create": True}))
        self.assertEqual(json.loads(await ws.recv())["code"], cp.E_BAD_VERSION)
        with self.assertRaises(ConnectionClosed) as ctx:
            await ws.recv()
        self.assertEqual(ctx.exception.code, cp.CLOSE_BAD_REQUEST)

        host = await self.join("Host")
        for raw, code in (("not json", cp.E_BAD_REQUEST), ("[1]", cp.E_BAD_REQUEST),
                          ('{"t":"teleport"}', cp.E_BAD_REQUEST), ('{"t":"hello"}', cp.E_ALREADY_JOINED),
                          ('{"t":"op","ops":5}', cp.E_BAD_REQUEST),
                          ('{"t":"lock","action":"x","uid":1}', cp.E_BAD_REQUEST),
                          ('{"t":"lock","action":"acquire","uid":"abc"}', cp.E_BAD_REQUEST),
                          ('{"t":"snapshot_push","state":[]}', cp.E_BAD_REQUEST)):
            mark = host.mark()
            await host.ws.send_text(raw)
            await self.err_after(host, mark, code)
        # Malformed ops inside a valid message are dropped silently, as the relay does.
        mark = host.mark()
        await host.send({"t": "op", "ops": [{"key": "", "hlc": [1, 0, 1]}, {"key": "scene:1"}]})
        await host.ping()
        await host.wait_for("pong", since=mark)
        self.assertFalse(any(m["t"] == "err" for m in host.history[mark:]))
        self.assertTrue(host.connected)
        self.assertEqual(len(self.room().doc), 0)

    async def test_http_errors(self):
        self.server.max_sockets = 1
        await self.join("Host")
        upgrade = (b"Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                   b"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n")
        for request, status in ((b"GET /nope HTTP/1.1\r\nHost: x\r\n" + upgrade + b"\r\n", b"404"),
                                (b"GET /room/AB3XYZ HTTP/1.1\r\nHost: x\r\n\r\n", b"426"),
                                (b"GET /room/AB3XYZ HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\n"
                                 b"Connection: Upgrade\r\nSec-WebSocket-Key: short\r\n"
                                 b"Sec-WebSocket-Version: 13\r\n\r\n", b"400"),
                                (b"GET /room/AB3XYZ HTTP/1.1\r\nHost: x\r\n" + upgrade + b"\r\n", b"503")):
            with self.subTest(status=status):
                reader, writer = await asyncio.open_connection("127.0.0.1", self.server.port)
                writer.write(request)
                await writer.drain()
                line = await reader.readline()
                self.assertIn(status, line)
                writer.close()


class FramingTests(LanTestCase):
    async def test_fragmented_op_with_interleaved_ping(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        op = guest.document.local_set("scene:40", obj(40, note="é" * 3000))
        guest.confirmed.apply_op(op)
        data = cp.encode_message({"t": "op", "ops": [op.to_wire()]}).encode("utf-8")
        pieces = [data[i:i + 700] for i in range(0, len(data), 700)]
        self.assertGreater(len(pieces), 5)
        for i, piece in enumerate(pieces):
            await guest.ws.send_frame(OP_TEXT if i == 0 else OP_CONT, piece, fin=i == len(pieces) - 1)
            if i == 2:
                await guest.ws.send_frame(OP_PING, b"mid")
        await self.converged(host, guest)
        self.assertEqual(host.document.get("scene:40")["note"], "é" * 3000)

        # The connection's own fragmenting sender is equivalent.
        await guest.ws.send_text(cp.encode_message({"t": "ping", "ts": 7}), fragment_size=5)
        await guest.wait_for(lambda m: m["t"] == "pong" and m["ts"] == 7)

    async def test_large_payload_near_the_cap(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        big = {"uid": 50, "pose": {f"bone_{i}": [i * 0.001, 0.5, 1.5] for i in range(5000)}}
        size = len(json.dumps(big))
        self.assertGreater(size, 64 * 1024)
        self.assertLess(size, cp.STATE_CHUNK_BYTES)
        await guest.edit("rig:50", big)
        await self.converged(host, guest)
        self.assertEqual(host.document.get("rig:50"), big)

    async def test_oversized_message_closes_1009(self):
        host = await self.join("Host")
        data = ('{"t":"presence","x":"' + "x" * cp.MAX_FRAME_BYTES + '"}').encode()
        half = len(data) // 2
        # Fragments each under the cap still add up past it.
        await host.ws.send_frame(OP_TEXT, data[:half], fin=False)
        with contextlib.suppress(ConnectionClosed):
            await host.ws.send_frame(OP_CONT, data[half:], fin=True)
        await host.wait_for("closed")
        self.assertEqual(host.closed[0], cp.CLOSE_TOO_BIG)
        # The sender refuses an over-cap message before it reaches the wire.
        with self.assertRaises(cp.ProtocolError):
            await host.ws.send_text("x" * (cp.MAX_FRAME_BYTES + 1))

    async def test_unmasked_client_frame_is_a_protocol_error(self):
        await self.join("Host")
        reader, writer = await asyncio.open_connection("127.0.0.1", self.server.port)
        await client_handshake(reader, writer, host="127.0.0.1", path=f"/room/{ROOM}")
        writer.write(encode_frame(OP_TEXT, b'{"t":"hello"}', mask=False))
        await writer.drain()
        _, opcode, payload = await read_frame(reader, max_size=1024, expect_masked=False)
        self.assertEqual(opcode, OP_CLOSE)
        self.assertEqual(struct.unpack("!H", payload[:2])[0], cp.CLOSE_PROTOCOL_ERROR)
        writer.close()

    async def test_client_close_handshake(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        mark = host.mark()
        await guest.close()
        self.assertEqual(guest.closed, (cp.CLOSE_NORMAL, ""))
        await host.wait_for(lambda m: m["t"] == "peers" and len(m["peers"]) == 1, since=mark)


class ReconnectTests(LanTestCase):
    async def test_reconnect_restamps_and_resends_unconfirmed_ops(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        await guest.lock(60)
        await self.eventually(lambda: host.locks.owner(60) == guest.peer_id)
        old_id = guest.peer_id

        # Drop the connection with an edit the room never confirmed.
        guest.ws.writer.transport.abort()
        await self.eventually(lambda: len(self.room().peers()) == 1 and len(host.locks) == 0)
        stale = guest.document.local_set("scene:61", obj(61))
        guest._pending.append(_Request("b-lost", "op", [stale]))
        await host.edit("scene:62", obj(62))

        await guest.reconnect(attempts=3, base_delay=0.01)
        self.assertNotEqual(guest.peer_id, old_id)
        self.assertEqual(guest.role, "editor")
        await self.converged(host, guest)
        self.assertIn("scene:61", host.document)
        self.assertEqual(self.room().doc.entry("scene:61").hlc.peer_id, guest.peer_id)
        self.assertIn("scene:62", guest.document)

    async def test_returning_host_rejoins_as_guest_after_handover(self):
        host = await self.join("Host")
        guest = await self.join("Guest")
        old_host = host.peer_id
        await host.close()
        await self.eventually(lambda: guest.role == "host")
        await host.reconnect(attempts=2, base_delay=0.01)
        self.assertEqual(host.role, "editor")
        await self.roles_seen(guest, {guest.peer_id: "host", host.peer_id: "editor"})
        self.assertNotEqual(host.peer_id, old_host)

    async def test_reconnect_into_empty_room_makes_host(self):
        solo = await self.join("Solo")
        await solo.edit("scene:70", obj(70))
        await self.converged(solo)
        await solo.close()
        await solo.reconnect(attempts=1)
        self.assertEqual(solo.role, "host")
        self.assertIn("scene:70", solo.document)

    async def test_reconnect_stops_on_wrong_passcode(self):
        await self.join("Host", passcode="pw")
        guest = await self.join("Guest", passcode="pw")
        await guest.close()
        guest.passcode = "nope"
        with self.assertRaises(CollabError) as ctx:
            await guest.reconnect(attempts=5, base_delay=0.01)
        self.assertEqual(ctx.exception.code, cp.E_BAD_PASSCODE)

    async def test_server_stop_closes_clients(self):
        host = await self.join("Host")
        await self.server.stop()
        await host.wait_for("closed")
        self.assertEqual(host.closed[0], cp.CLOSE_GOING_AWAY)
        self.server = await CollabLanServer("127.0.0.1", 0).start()

    async def test_tcp_nodelay_and_coalesced_request_writes(self):
        import socket
        host = await self.join("Host")
        client_sock = host.ws.writer.get_extra_info("socket")
        self.assertIsNotNone(client_sock)
        self.assertNotEqual(client_sock.getsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY), 0)
        server_peer = next(iter(self.room().peers()))
        server_sock = server_peer.ws.writer.get_extra_info("socket")
        self.assertIsNotNone(server_sock)
        self.assertNotEqual(server_sock.getsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY), 0)

        # Op + barrier ping must coalesce into a single writer.write() call.
        writes = []
        orig_write = host.ws.writer.write

        def counted_write(data):
            writes.append(len(data))
            return orig_write(data)

        host.ws.writer.write = counted_write
        try:
            await host.edit("scene:90", obj(90))
            await host.settled()
        finally:
            host.ws.writer.write = orig_write
        self.assertEqual(len(writes), 1)
        self.assertIn("scene:90", self.room().doc)

    async def test_keepalive_stays_alive_and_detects_blackholed_socket(self):
        from dolly.collab_ws import CLOSE_ABNORMAL, WebSocket, _upgrade_response, server_handshake

        # Healthy connection stays alive across multiple keepalive ping/pong cycles.
        live = CollabWsClient(self.server.url, ROOM, name="Live", create=True,
                              ping_interval=0.08, ping_timeout=0.2)
        self.clients.append(live)
        await live.connect()
        await asyncio.sleep(0.28)
        self.assertTrue(live.connected)
        self.assertGreater(live.ws.last_pong, 0.0)

        # Blackholed server completes handshake + welcome then stops replying without FIN/RST.
        held = []

        async def silent_server(reader, writer):
            held.append(writer)
            req = await server_handshake(reader, writer)
            if req is None:
                return
            _path, headers = req
            writer.write(_upgrade_response(headers["sec-websocket-key"]))
            await writer.drain()
            ws = WebSocket(reader, writer, client=False)
            await ws.recv()
            await ws.send_text(cp.encode_message({
                "t": cp.T_WELCOME, "v": cp.PROTOCOL_VERSION, "room": ROOM,
                "peer_id": 1, "role": "host", "color": cp.PEER_COLORS[0],
                "map": "", "default_role": "editor",
                "peers": [{"peer_id": 1, "name": "Host", "role": "host", "color": cp.PEER_COLORS[0],
                           "selected_uid": 0, "dragging_uid": 0, "follow_peer_id": 0, "activity": "Idle"}],
                "locks": {}, "state": {},
            }))
            with contextlib.suppress(asyncio.CancelledError):
                await asyncio.sleep(30.0)

        bh = await asyncio.start_server(silent_server, "127.0.0.1", 0)
        bh_port = bh.sockets[0].getsockname()[1]
        try:
            client = CollabWsClient(f"ws://127.0.0.1:{bh_port}", ROOM, name="Blackhole", create=True,
                                    ping_interval=0.1, ping_timeout=0.1)
            await client.connect()
            t0 = time.monotonic()
            closed_msg = await client.wait_for("closed", timeout=1.5)
            elapsed = time.monotonic() - t0
            self.assertLess(elapsed, 1.0)
            self.assertEqual(closed_msg["code"], CLOSE_ABNORMAL)
            self.assertIn("heartbeat", closed_msg["reason"])
            t_close = time.monotonic()
            await client.close()
            self.assertLess(time.monotonic() - t_close, 0.1)

            # Reconnect from an undetected blackholed socket fails over without a 2s stall.
            failover = CollabWsClient(f"ws://127.0.0.1:{bh_port}", ROOM, name="Failover", create=True,
                                      ping_interval=None)
            await failover.connect()
            failover.url = self.server.room_url(ROOM)
            t_rec = time.monotonic()
            await failover.reconnect(attempts=2, base_delay=0.01)
            self.assertLess(time.monotonic() - t_rec, 0.5)
            self.assertTrue(failover.connected)
            await failover.close()
        finally:
            for w in held:
                t = getattr(w, "transport", None)
                if t is not None:
                    t.abort()
            bh.close()


if __name__ == "__main__":
    unittest.main()
