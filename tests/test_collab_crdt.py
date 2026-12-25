"""Stage Mode collab state: protocol helpers, the HLC LWW map and soft locks."""
import itertools
import random
import unittest

from dolly import collab_protocol as cp
from dolly.collab_crdt import (DOMAINS, HLC, CollabDocument, CrdtOp, HybridClock, SoftLockTable,
                               diff_snapshots, empty_stage_state, flatten_stage_state, group_flat_map,
                               is_stage_state)


class FakeTime:
    def __init__(self, ms=1_000_000):
        self.ms = ms

    def __call__(self):
        return self.ms


def light(uid, **extra):
    obj = {"uid": uid, "kind": "light", "name": f"Key {uid}", "position": [1.0, 2.0, 3.0],
           "angles": [0.0, 90.0, 0.0], "color": [255, 220, 200], "temp": 5600, "intensity": 2.5,
           "radius": 400.0, "softness": 0.3, "cone_inner": 20.0, "cone_outer": 45.0,
           "parent_uid": None, "attach_bone": None, "flags": 0}
    obj.update(extra)
    return obj


def sample_stage():
    state = empty_stage_state()
    state["scene"] = {"l1": light("l1"), "p1": {"uid": "p1", "kind": "prop", "model_path": "models/a.vmdl",
                                                "position": [0, 0, 0], "angles": [0, 0, 0], "scale": 1.0}}
    state["rigs"] = {"r1": {"pose": {"spine": [0, 1, 0]}, "morphs": {"smile": 0.5}, "cloth": True,
                            "ik": {"hand_l": [1, 2, 3]}, "mesh_groups": [1, 0, 1], "props": []}}
    state["anim_strips"] = {"s1": {"start": 0, "end": 120}}
    state["anim_meta"] = {"duration": 10.0, "loop": False, "audio": None}
    state["cameras"] = {"k1": {"t": 0.0, "pos": [0, 0, 64], "ang": [0, 0, 0], "fov": 70}}
    state["weather"] = {"preset": "rain", "intensity": 0.7}
    state["atmosphere"] = {"fog_color": [128, 140, 160], "fog_opacity": 0.4, "sky_kind": "hdr"}
    state["stage"] = {"map_name": "street_test", "map_events_paused": True, "warmup_seconds": 0}
    return state


class ProtocolTests(unittest.TestCase):
    def test_room_codes_normalize_and_generate(self):
        self.assertEqual(cp.normalize_room_code("dolly-ab3xyz"), "AB3XYZ")
        self.assertEqual(cp.normalize_room_code(" AB3 XYZ "), "AB3XYZ")
        self.assertEqual(cp.normalize_room_code("DOLLY-AB3-XYZ"), "AB3XYZ")
        self.assertEqual(cp.format_room_code("ab3xyz"), "DOLLY-AB3XYZ")
        for bad in ("AB3XY", "AB3XYZ7", "AB0XYZ", "ABIXYZ", "AB1XYZ", "", "DOLLY-", 123):
            with self.subTest(bad=bad):
                self.assertFalse(cp.is_room_code(bad))
                with self.assertRaises(ValueError):
                    cp.normalize_room_code(bad)
        codes = {cp.generate_room_code() for _ in range(200)}
        self.assertGreater(len(codes), 190)
        for code in codes:
            self.assertEqual(cp.normalize_room_code(code), code)
            self.assertTrue(set(code) <= set(cp.ROOM_ALPHABET))
        self.assertFalse(set("01IO") & set(cp.ROOM_ALPHABET))

    def test_constants(self):
        self.assertEqual(cp.MAX_FRAME_BYTES, 256 * 1024)
        self.assertEqual(cp.MAX_PEERS, 8)
        self.assertEqual(cp.LOCK_TTL_MS, 15_000)
        self.assertEqual(len(cp.PEER_COLORS), 8)
        self.assertEqual(len(set(cp.PEER_COLORS)), 8)
        for color in cp.PEER_COLORS:
            self.assertTrue(0 <= color <= 0xFFFFFFFF)
            self.assertEqual(color & 0xFF, 0xFF)
        self.assertEqual(cp.ROLES, ("host", "editor", "viewer"))
        self.assertTrue(cp.relay_url().startswith("wss://"))

    def test_passcode_hash_is_salted(self):
        salt_a, salt_b = cp.new_salt(), cp.new_salt()
        digest = cp.hash_passcode("open sesame", salt_a)
        self.assertEqual(len(digest), 64)
        self.assertNotEqual(digest, cp.hash_passcode("open sesame", salt_b))
        self.assertTrue(cp.verify_passcode("open sesame", salt_a, digest))
        self.assertFalse(cp.verify_passcode("open sesam", salt_a, digest))
        self.assertFalse(cp.verify_passcode("open sesame", salt_b, digest))

    def test_keys(self):
        for key in ("scene:7", "rig:abc", "anim_strip:1", "anim_pose:x", "anim_move:m", "anim_fx:f",
                    "anim_cut:c", "anim_marker:m", "anim_meta", "cam:k", "weather:preset",
                    "atmo:sky_tint", "stage:meta"):
            with self.subTest(key=key):
                self.assertTrue(cp.is_valid_key(key))
        for key in ("scene:", "scene", "bogus:1", "weather:nope", "atmo:fog", "stage:other", "",
                    "scene:a\nb", "x" * 300, None, 5):
            with self.subTest(key=key):
                self.assertFalse(cp.is_valid_key(key))
        # The room itself takes any key of 1..256 characters.
        self.assertTrue(cp.is_wire_key("bogus:1"))
        self.assertFalse(cp.is_wire_key("x" * 257))
        for key, uid in (("scene:42", 42), ("rig:42", 42), ("scene:42:pose", 42), ("rig:7/ik", 7),
                         ("scene:abc", 0), ("scene:0", 0), ("cam:3", 0), ("stage:meta", 0), (None, 0)):
            with self.subTest(key=key):
                self.assertEqual(cp.lock_uid_for_key(key), uid)
        self.assertEqual([cp.parse_uid(v) for v in (5, "5", 0, -1, "x", 1.5, True, 2 ** 60)], [5, 5, 0, 0, 0, 0, 0, 0])

    def test_messages_encode_and_decode(self):
        text = cp.encode_message({"t": "ping", "ts": 5})
        self.assertEqual(text, '{"t":"ping","ts":5}')
        self.assertEqual(cp.decode_message(text), {"t": "ping", "ts": 5})
        with self.assertRaises(cp.ProtocolError) as ctx:
            cp.encode_message({"t": "op", "blob": "x" * cp.MAX_FRAME_BYTES})
        self.assertEqual(ctx.exception.code, cp.E_TOO_LARGE)
        for bad in ("{", "[]", "5", b"\xff"):
            with self.assertRaises(cp.ProtocolError):
                cp.decode_message(bad)
        self.assertEqual(cp.error_message("locked", "Locked by A", uid=3),
                         {"t": "err", "code": "locked", "msg": "Locked by A", "uid": 3})

    def test_wire_ops(self):
        good = {"key": "scene:1", "hlc": [1, 0, 2], "value": {}, "deleted": False}
        self.assertIs(cp.validate_wire_op(good), good)
        for bad in (dict(good, key=""), dict(good, hlc=[1, 0]), dict(good, hlc=[-1, 0, 1]),
                    dict(good, hlc=[1, 0, "p"]), dict(good, hlc=[1, True, 1]), [], None):
            with self.subTest(op=bad):
                with self.assertRaises(cp.ProtocolError):
                    cp.validate_wire_op(bad)
        self.assertFalse(CrdtOp.from_wire(dict(good, deleted="yes")).deleted)
        state = {"scene:2": {"hlc": [1, 0, 1], "value": 2, "deleted": False},
                 "scene:1": {"hlc": [1, 0, 1], "value": None, "deleted": True}}
        ops = cp.state_to_wire_ops(state)
        self.assertEqual([op["key"] for op in ops], ["scene:1", "scene:2"])
        self.assertEqual(cp.wire_ops_to_state(ops), state)

    def test_chunking_keeps_every_entry_under_budget(self):
        state = {f"scene:{i}": {"hlc": [i, 0, 1], "value": {"blob": "x" * 1000}, "deleted": False}
                 for i in range(1, 101)}
        chunks = cp.chunk_state(state, budget=10_000)
        self.assertGreater(len(chunks), 5)
        merged = {}
        for chunk in chunks:
            merged.update(chunk)
            self.assertLessEqual(len(cp.encode_message({"t": "snapshot", "state": chunk})), 10_100)
        self.assertEqual(merged, state)
        self.assertEqual(cp.chunk_state({}), [{}])
        with self.assertRaises(cp.ProtocolError):
            cp.chunk_wire_ops([{"key": "scene:a", "value": "x" * 20_000}], budget=10_000)


class ClockTests(unittest.TestCase):
    def test_hlc_order_is_ts_then_counter_then_peer(self):
        self.assertLess(HLC(1, 9, 26), HLC(2, 0, 1))
        self.assertLess(HLC(1, 0, 26), HLC(1, 1, 1))
        self.assertLess(HLC(1, 1, 1), HLC(1, 1, 2))
        self.assertEqual(HLC.from_wire([5, 2, 1]), HLC(5, 2, 1))
        self.assertEqual(HLC(5, 2, 1).to_wire(), [5, 2, 1])

    def test_clock_is_monotonic_and_absorbs_remote_stamps(self):
        t = FakeTime(100)
        clock = HybridClock(1, t)
        a, b = clock.now(), clock.now()
        self.assertLess(a, b)
        self.assertEqual((b.ts_ms, b.counter), (100, 1))
        t.ms = 50  # wall clock steps backwards
        self.assertGreater(clock.now(), b)
        clock.observe(HLC(500, 7, 2))
        after = clock.now()
        self.assertGreater(after, HLC(500, 7, 2))
        t.ms = 1000
        self.assertEqual(clock.now(), HLC(1000, 0, 1))


class DocumentTests(unittest.TestCase):
    def test_apply_op_accepts_only_newer(self):
        doc = CollabDocument()
        first = CrdtOp("scene:a", HLC(10, 0, 1), light("a"))
        self.assertTrue(doc.apply_op(first))
        self.assertFalse(doc.apply_op(first))  # duplicate
        self.assertFalse(doc.apply_op(CrdtOp("scene:a", HLC(9, 5, 9), {"old": True})))
        self.assertTrue(doc.apply_op(CrdtOp("scene:a", HLC(10, 0, 2), {"tie": "p2"})))
        self.assertEqual(doc.get("scene:a"), {"tie": "p2"})

    def test_values_are_private_copies(self):
        value = light("a")
        doc = CollabDocument()
        doc.apply_op(CrdtOp("scene:a", HLC(1, 0, 1), value))
        value["name"] = "mutated"
        got = doc.get("scene:a")
        got["name"] = "also mutated"
        self.assertEqual(doc.get("scene:a")["name"], "Key a")
        with self.assertRaises(ValueError):
            CrdtOp("scene:b", HLC(1, 0, 1), {"bad": object()})
        with self.assertRaises(cp.ProtocolError):
            CrdtOp("", HLC(1, 0, 1), 1)
        with self.assertRaises(cp.ProtocolError):
            HLC.from_wire([1, 0, "peer"])

    def test_tombstone_blocks_older_writes_and_newer_write_recreates(self):
        doc = CollabDocument()
        doc.apply_op(CrdtOp("scene:a", HLC(1, 0, 1), {"v": 1}))
        self.assertTrue(doc.apply_op(CrdtOp("scene:a", HLC(3, 0, 2), None, True)))
        self.assertNotIn("scene:a", doc)
        self.assertEqual(len(doc), 0)
        self.assertFalse(doc.apply_op(CrdtOp("scene:a", HLC(2, 0, 1), {"v": 2})))
        self.assertIsNone(doc.get("scene:a"))
        self.assertIsNotNone(doc.entry("scene:a"))
        self.assertTrue(doc.apply_op(CrdtOp("scene:a", HLC(4, 0, 1), {"v": 3})))
        self.assertEqual(doc.get("scene:a"), {"v": 3})

    def test_equal_stamps_still_pick_one_winner(self):
        a = CrdtOp("cam:k", HLC(5, 0, 1), {"fov": 70})
        b = CrdtOp("cam:k", HLC(5, 0, 1), {"fov": 90})
        one, two = CollabDocument(), CollabDocument()
        one.apply_ops([a, b])
        two.apply_ops([b, a])
        self.assertEqual(one.digest(), two.digest())

    def test_concurrent_edits_tiebreak_on_peer_id(self):
        docs = [CollabDocument(HybridClock(p, FakeTime(1000))) for p in (1, 2, 3)]
        ops = [doc.local_set("scene:shared", {"by": doc.clock.peer_id}) for doc in docs]
        self.assertEqual({op.hlc.ts_ms for op in ops}, {1000})
        for doc in docs:
            doc.apply_ops(ops)
        for doc in docs:
            self.assertEqual(doc.get("scene:shared"), {"by": 3})

    def test_convergence_under_reordering_and_duplicates(self):
        rng = random.Random(1234)
        keys = ["scene:a", "scene:b", "rig:r", "cam:k1", "weather:preset", "anim_meta", "stage:meta"]
        times = FakeTime(10_000)
        authors = [CollabDocument(HybridClock(i + 1, times)) for i in range(3)]
        ops = []
        for step in range(150):
            times.ms += rng.choice([0, 0, 1, 7])
            doc = rng.choice(authors)
            if ops and rng.random() < 0.3:  # deliver something first: causal history
                doc.apply_op(rng.choice(ops))
            key = rng.choice(keys)
            if rng.random() < 0.25:
                ops.append(doc.local_delete(key))
            else:
                ops.append(doc.local_set(key, {"step": step, "n": rng.random()}))
        reference = CollabDocument()
        reference.apply_ops(ops)
        for trial in range(25):
            shuffled = ops + rng.sample(ops, 40)
            rng.shuffle(shuffled)
            replica = CollabDocument()
            replica.apply_ops(shuffled)
            self.assertEqual(replica.digest(), reference.digest(), trial)
        for doc in authors:
            doc.apply_ops(ops)
            self.assertEqual(doc.digest(), reference.digest())
        # Merge in pieces through export/import: still the same state.
        halves = CollabDocument(), CollabDocument()
        halves[0].apply_ops(ops[::2])
        halves[1].apply_ops(ops[1::2])
        halves[0].import_state(halves[1].export_state())
        self.assertEqual(halves[0].digest(), reference.digest())

    def test_small_exhaustive_permutations_converge(self):
        ops = [CrdtOp("scene:x", HLC(1, 0, 1), {"v": "a"}),
               CrdtOp("scene:x", HLC(1, 0, 2), {"v": "b"}),
               CrdtOp("scene:x", HLC(2, 0, 1), None, True),
               CrdtOp("scene:y", HLC(1, 1, 1), 1),
               CrdtOp("scene:x", HLC(1, 5, 3), {"v": "c"})]
        digests = set()
        for order in itertools.permutations(ops):
            doc = CollabDocument()
            doc.apply_ops(order)
            digests.add(doc.digest())
        self.assertEqual(len(digests), 1)

    def test_export_import_roundtrip(self):
        doc = CollabDocument(HybridClock(1, FakeTime()))
        doc.local_update(sample_stage())
        doc.local_delete("scene:p1")
        copy = CollabDocument()
        accepted = copy.import_state(doc.export_state())
        self.assertEqual(len(accepted), len(doc.entries()))
        self.assertEqual(copy.digest(), doc.digest())
        self.assertEqual(copy.import_state(doc.export_state()), [])
        self.assertEqual(set(doc.export_state()), {op.key for op in doc.entries()})
        self.assertEqual(doc.export_state()["scene:p1"]["deleted"], True)
        with self.assertRaises(cp.ProtocolError):
            copy.import_state({"scene:a": {"value": 1}})
        with self.assertRaises(cp.ProtocolError):
            copy.import_state([])

    def test_replace_state_drops_keys_and_tombstones(self):
        doc = CollabDocument()
        doc.apply_ops([CrdtOp("scene:1", HLC(5, 0, 1), {"v": 1}), CrdtOp("scene:2", HLC(5, 0, 1), None, True)])
        doc.replace_state({"scene:3": {"hlc": [1, 0, 2], "value": {"v": 3}, "deleted": False}})
        self.assertEqual(doc.keys(), ["scene:3"])
        self.assertIsNone(doc.entry("scene:2"))


class DiffTests(unittest.TestCase):
    def test_flatten_and_group_roundtrip(self):
        state = sample_stage()
        flat = flatten_stage_state(state)
        self.assertIn("scene:l1", flat)
        self.assertIn("weather:preset", flat)
        self.assertIn("atmo:fog_color", flat)
        self.assertIn("stage:meta", flat)
        self.assertIn("anim_meta", flat)
        self.assertEqual(group_flat_map(flat), state)
        self.assertTrue(is_stage_state(state))
        self.assertFalse(is_stage_state(flat))
        self.assertEqual(set(empty_stage_state()), set(DOMAINS))
        with self.assertRaises(ValueError):
            flatten_stage_state({"bogus": {}})
        with self.assertRaises(cp.ProtocolError):
            flatten_stage_state({"weather": {"not_a_field": 1}})

    def test_diff_is_minimal_and_roundtrips(self):
        clock = HybridClock(1, FakeTime())
        before = sample_stage()
        doc = CollabDocument(clock)
        doc.apply_ops(diff_snapshots({}, before, clock))
        self.assertEqual(doc.materialize_stage_state(), before)
        after = sample_stage()
        after["scene"]["l1"]["intensity"] = 4.0
        del after["scene"]["p1"]
        after["scene"]["n1"] = light("n1", parent_uid="l1", attach_bone="head")
        after["weather"]["preset"] = "snow"
        del after["atmosphere"]["sky_kind"]
        after["rigs"]["r1"]["morphs"]["smile"] = 0.9
        after["stage"]["warmup_seconds"] = 3
        ops = diff_snapshots(before, after, clock)
        self.assertEqual([(op.key, op.deleted) for op in ops], [
            ("atmo:sky_kind", True), ("rig:r1", False), ("scene:l1", False), ("scene:n1", False),
            ("scene:p1", True), ("stage:meta", False), ("weather:preset", False)])
        self.assertEqual(ops, sorted(ops, key=lambda op: op.key))
        stamps = [op.hlc for op in ops]
        self.assertEqual(stamps, sorted(stamps))
        self.assertEqual(diff_snapshots(after, after, clock), [])

        doc.apply_ops(ops)
        self.assertEqual(doc.materialize_stage_state(), after)
        # A flat map diffs the same way.
        flat_ops = diff_snapshots(flatten_stage_state(before), flatten_stage_state(after), clock.now)
        self.assertEqual([(o.key, o.value, o.deleted) for o in flat_ops],
                         [(o.key, o.value, o.deleted) for o in ops])

    def test_tuples_and_lists_compare_equal(self):
        clock = HybridClock(1, FakeTime())
        self.assertEqual(diff_snapshots({"cam:k": {"pos": (1, 2, 3)}}, {"cam:k": {"pos": [1, 2, 3]}}, clock), [])

    def test_local_update_on_two_replicas_converges(self):
        times = FakeTime()
        a = CollabDocument(HybridClock(1, times))
        b = CollabDocument(HybridClock(2, times))
        base_ops = a.local_update(sample_stage())
        b.apply_ops(base_ops)
        times.ms += 5
        edit_a = sample_stage()
        edit_a["scene"]["l1"]["name"] = "Rim"
        edit_b = sample_stage()
        edit_b["scene"]["l1"]["name"] = "Fill"
        edit_b["cameras"]["k2"] = {"t": 1.0}
        ops_a, ops_b = a.local_update(edit_a), b.local_update(edit_b)
        a.apply_ops(ops_b)
        b.apply_ops(ops_a)
        self.assertEqual(a.digest(), b.digest())
        self.assertEqual(a.get("scene:l1")["name"], "Fill")  # same ms: peer 2 > peer 1
        self.assertIn("cam:k2", a)


class ForeignKeyTests(unittest.TestCase):
    """The room accepts any wire key; a replica must survive keys Dolly never writes."""

    def foreign_doc(self):
        clock = HybridClock(1, FakeTime())
        doc = CollabDocument(clock)
        doc.local_update(sample_stage())
        doc.apply_ops([CrdtOp("future_ns:9", HLC(5, 0, 2), {"x": 1}),
                       CrdtOp("weather:new_field", HLC(5, 0, 2), 3),
                       CrdtOp("nocolon", HLC(5, 0, 2), True),
                       CrdtOp("scene:", HLC(5, 0, 2), 1)])
        return doc

    def test_materialize_ignores_unknown_namespaces(self):
        doc = self.foreign_doc()
        self.assertEqual(doc.materialize_stage_state(), sample_stage())
        self.assertEqual(group_flat_map({"future_ns:1": 1, "scene:a": 2}), {**empty_stage_state(), "scene": {"a": 2}})

    def test_local_update_leaves_foreign_keys_alone(self):
        doc = self.foreign_doc()
        edited = doc.materialize_stage_state()
        edited["scene"]["l1"]["intensity"] = 9.0
        ops = doc.local_update(edited)
        self.assertEqual([op.key for op in ops], ["scene:l1"])
        self.assertEqual(doc.get("future_ns:9"), {"x": 1})
        self.assertEqual(doc.get("weather:new_field"), 3)
        # A flat map with a foreign key neither writes nor deletes it.
        flat = doc.flat_map()
        flat["other:1"] = 5
        del flat["future_ns:9"]
        self.assertEqual(doc.local_update(flat), [])
        self.assertIn("future_ns:9", doc)
        self.assertNotIn("other:1", doc)
        clock = HybridClock(1, FakeTime())
        self.assertEqual(diff_snapshots({"x:1": 1}, {"y:2": 2}, clock), [])

    def test_reserved_keys_are_refused(self):
        for key in sorted(cp.RESERVED_KEYS):
            with self.subTest(key=key):
                self.assertFalse(cp.is_wire_key(key))
                with self.assertRaises(cp.ProtocolError):
                    cp.validate_wire_key(key)
                with self.assertRaises(cp.ProtocolError):
                    CrdtOp.from_wire({"key": key, "hlc": [1, 0, 1], "value": 1})
                with self.assertRaises(cp.ProtocolError):
                    CollabDocument().import_state({key: {"hlc": [1, 0, 1], "value": 1}})
        self.assertTrue(cp.is_wire_key("scene:__proto__"))

    def test_decode_message_counts_utf8_bytes(self):
        chars = cp.MAX_FRAME_BYTES // 2 + 16
        text = '{"t":"x","s":"' + "é" * chars + '"}'
        self.assertLess(len(text), cp.MAX_FRAME_BYTES)
        with self.assertRaises(cp.ProtocolError) as ctx:
            cp.decode_message(text)
        self.assertEqual(ctx.exception.code, cp.E_TOO_LARGE)
        self.assertEqual(cp.decode_message('{"t":"x","s":"' + "é" * 1000 + '"}')["t"], "x")


class SoftLockTests(unittest.TestCase):
    def test_acquire_renew_release(self):
        t = FakeTime(0)
        locks = SoftLockTable(now_ms=t)
        self.assertTrue(locks.acquire("scene:7", 1))
        self.assertTrue(locks.acquire(7, 1))  # re-acquire renews; rig:7 is the same object
        self.assertFalse(locks.acquire("rig:7:ik", 2))
        self.assertEqual(locks.owner("7"), 1)
        self.assertTrue(locks.is_locked_by_other(7, 2))
        self.assertFalse(locks.is_locked_by_other(7, 1))
        self.assertFalse(locks.release(7, 2))
        self.assertFalse(locks.renew(7, 2))
        self.assertTrue(locks.release(7, 1))
        self.assertIsNone(locks.owner(7))
        self.assertFalse(locks.release(7, 1))
        for bad in ("cam:k", "scene:abc", 0, -3):
            with self.assertRaises(cp.ProtocolError):
                locks.acquire(bad, 1)

    def test_expiry_and_renewal(self):
        t = FakeTime(0)
        locks = SoftLockTable(now_ms=t)
        locks.acquire(9, 1)
        t.ms = cp.LOCK_TTL_MS - 1
        self.assertTrue(locks.renew(9, 1))
        t.ms = 2 * cp.LOCK_TTL_MS - 2
        self.assertEqual(locks.owner(9), 1)
        t.ms = 2 * cp.LOCK_TTL_MS
        self.assertEqual(locks.expire(), [9])
        self.assertIsNone(locks.owner(9))
        self.assertTrue(locks.acquire(9, 2))

    def test_host_override_and_release_all(self):
        t = FakeTime(0)
        locks = SoftLockTable(now_ms=t)
        locks.acquire(1, 5)
        locks.acquire(2, 5)
        locks.acquire(3, 6)
        self.assertFalse(locks.acquire(1, 9))
        self.assertTrue(locks.acquire(1, 9, host_override=True))
        self.assertEqual(locks.owner(1), 9)
        self.assertTrue(locks.release(3, 9, host_override=True))
        self.assertEqual(locks.held_by(5), [2])
        self.assertEqual(locks.release_all_for_peer(5), [2])
        self.assertEqual(locks.held_by(5), [])
        snap = locks.snapshot(lambda peer: {"name": f"P{peer}", "color": 7})
        self.assertEqual(snap, {"1": {"peer_id": 9, "name": "P9", "color": 7, "expires_at": cp.LOCK_TTL_MS}})
        mirror = SoftLockTable(now_ms=t)
        mirror.load({**snap, "x": {"peer_id": 1, "expires_at": 5}, "4": {"peer_id": "?", "expires_at": 5}})
        self.assertEqual(mirror.snapshot(), {"1": {"peer_id": 9, "expires_at": cp.LOCK_TTL_MS}})
        self.assertEqual(len(mirror), 1)
        t.ms = cp.LOCK_TTL_MS
        self.assertEqual(locks.release_all_for_peer(9), [])  # expired locks are not reported


class IncrementalCrdtTests(unittest.TestCase):
    def test_document_version_and_changed_keys_since(self):
        doc = CollabDocument(HybridClock(1, FakeTime(100)))
        v0 = doc.version
        self.assertEqual(doc.changed_keys_since(v0), set())
        op1 = doc.local_set("scene:1", {"v": 1})
        op2 = doc.local_set("scene:2", {"v": 2})
        self.assertEqual(doc.changed_keys_since(v0), {"scene:1", "scene:2"})
        v2 = doc.version
        # Duplicate / older ops must not bump version or report changes.
        self.assertFalse(doc.apply_op(op1))
        self.assertEqual(doc.version, v2)
        self.assertEqual(doc.changed_keys_since(v2), set())
        doc.restore_entry("scene:2", None)
        self.assertEqual(doc.changed_keys_since(v2), {"scene:2"})
        # replace_state invalidates incremental deltas.
        v3 = doc.version
        doc.replace_state({"scene:9": op2.to_entry()})
        self.assertIsNone(doc.changed_keys_since(v3))
        self.assertEqual(doc.changed_keys_since(doc.version), set())

    def test_json_equal_and_owned_wire_edge_cases(self):
        clock = HybridClock(1, FakeTime(500))
        # bool vs int, int vs float, and -0.0 vs 0.0 differ in canonical JSON.
        self.assertEqual(len(diff_snapshots({"scene:1": {"v": 1}}, {"scene:1": {"v": True}}, clock)), 1)
        self.assertEqual(len(diff_snapshots({"scene:1": {"v": 1}}, {"scene:1": {"v": 1.0}}, clock)), 1)
        self.assertEqual(len(diff_snapshots({"scene:1": {"v": 0.0}}, {"scene:1": {"v": -0.0}}, clock)), 1)
        self.assertEqual(diff_snapshots({"scene:1": {"v": (1, 2)}}, {"scene:1": {"v": [1, 2]}}, clock), [])
        # _from_owned_wire rejects NaN/Inf just like from_wire.
        for bad in (float("nan"), float("inf"), float("-inf")):
            with self.assertRaises(ValueError):
                CrdtOp._from_owned_wire({"key": "scene:1", "hlc": [1, 0, 1], "value": {"x": bad}, "deleted": False})
        raw = {"key": "scene:1", "hlc": [10, 0, 2], "value": {"pos": [1.0, 2.0, 3.0]}, "deleted": False}
        self.assertEqual(CrdtOp._from_owned_wire(raw), CrdtOp.from_wire(raw))


if __name__ == "__main__":
    unittest.main()
