"""End-to-end test of DollyReplayServer.exe and dolly.replay_stream without the game.

The test plays the game side itself: it reads the stub demo, publishes a swap point in
the shared ring the way the bridge does, and consumes framed records the way
DollyStreamBuffer does. Requests are sent from the same thread between claims, so the
plain stores below never race the helper's discard CAS (the native consumer uses CAS).
"""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import struct
import tempfile
import time
import unittest

from dolly import replay_stream as rs
from dolly.demo_packets import packet_index

ROOT = Path(__file__).resolve().parents[1]
DEMO = Path(os.environ.get(
    'DOLLY_TEST_DEMO', r'B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\replays\143834373.dem'))
HELPER = ROOT / 'native/bin/win64/DollyReplayServer.exe'

DEM_PACKET = 7
NET_TICK = 4
SVC_PACKET_ENTITIES = 55
SVC_USER_CMDS = 76


def varint(data: bytes, pos: int) -> tuple[int, int]:
    value = shift = 0
    while True:
        byte = data[pos]
        pos += 1
        value |= (byte & 0x7F) << shift
        if byte < 0x80:
            return value, pos
        shift += 7
        if shift > 63:
            raise ValueError('varint too long')


def proto_fields(data: bytes) -> dict[int, list]:
    out: dict[int, list] = {}
    pos = 0
    while pos < len(data):
        key, pos = varint(data, pos)
        number, kind = key >> 3, key & 7
        if kind == 0:
            value, pos = varint(data, pos)
        elif kind == 2:
            size, pos = varint(data, pos)
            value, pos = data[pos:pos + size], pos + size
        elif kind == 5:
            value, pos = data[pos:pos + 4], pos + 4
        elif kind == 1:
            value, pos = data[pos:pos + 8], pos + 8
        else:
            raise ValueError(f'wire type {kind}')
        out.setdefault(number, []).append(value)
    return out


class Bits:
    def __init__(self, data: bytes):
        self.value = int.from_bytes(data, 'little')
        self.size = len(data) * 8
        self.pos = 0

    def read(self, n: int) -> int:
        if self.pos + n > self.size:
            raise ValueError('bit read past the end')
        out = (self.value >> self.pos) & ((1 << n) - 1)
        self.pos += n
        return out

    def ubitvar(self) -> int:
        v = self.read(6)
        tail = v & 0x30
        if tail == 0x10:
            return (v & 15) | self.read(4) << 4
        if tail == 0x20:
            return (v & 15) | self.read(8) << 4
        if tail == 0x30:
            return (v & 15) | self.read(28) << 4
        return v

    def varint32(self) -> int:
        out = shift = 0
        while True:
            b = self.read(8)
            out |= (b & 0x7F) << shift
            if b < 0x80:
                return out
            shift += 7


def packet_messages(payload: bytes) -> list[tuple[int, bytes]]:
    """Split a CDemoPacket payload into its bit-packed (kind, bytes) messages."""
    data = proto_fields(payload).get(3, [b''])[0]
    bits = Bits(data)
    out = []
    while bits.size - bits.pos > 8:
        kind = bits.ubitvar()
        size = bits.varint32()
        body = bytes(bits.read(8) for _ in range(size))
        out.append((kind, body))
    return out


def stub_packet_ends(path: Path) -> list[tuple[int, int]]:
    """(end offset, demo tick) of every DEM_Packet in a demo file."""
    data = path.read_bytes()
    pos, out = 16, []
    while pos < len(data):
        cmd, pos = varint(data, pos)
        tick, pos = varint(data, pos)
        size, pos = varint(data, pos)
        pos += size
        if cmd & ~64 == DEM_PACKET:
            out.append((pos, tick))
    return out


class GameSide:
    """The bridge swap and DollyStreamBuffer, reduced to ring reads and stores."""

    def __init__(self, ring: rs.RingView, handed_server: int):
        self.ring = ring
        self.server = handed_server
        self.demo_tick = 0
        self.records = []

    def attach(self, offset: int, demo_tick: int) -> None:
        self.ring.store_u64('attach_stub_offset', offset)
        self.ring.store_u32('attach_demo_tick', demo_tick)
        self.demo_tick = demo_tick
        self.ring.store_u32('state_flags', self.ring.field('state_flags') | rs.FLAGS['stream_attached'])

    def claim(self):
        read, write = self.ring.field('read_pos'), self.ring.field('write_pos')
        if read == write:
            return None
        envelope = rs.ENVELOPE.unpack(self.ring.read(read, rs.ENVELOPE.size))
        total, server, replay, time_bits, seq, flags = envelope
        assert rs.ENVELOPE.size <= total <= write - read
        frame = self.ring.read(read + rs.ENVELOPE.size, total - rs.ENVELOPE.size)
        self.ring.store_u64('read_pos', read + ((total + 7) & ~7))
        self.ring.store_u32('handed_server_tick', server)
        self.ring.store_u32('active_replay_tick', replay)
        self.ring.store_u32('active_replay_time_bits', time_bits)
        self.ring.store_u32('active_seek_seq', seq)
        cmd, pos = varint(frame, 0)
        tick, pos = varint(frame, pos)
        size, pos = varint(frame, pos)
        assert cmd == DEM_PACKET and size == len(frame) - pos, 'framing'
        assert tick > self.demo_tick, 'demo ticks must increase'
        self.demo_tick = tick
        self.ring.store_u32('handed_demo_tick', tick)
        full = self.check_packet(frame[pos:], server)
        record = {'server': server, 'replay': replay, 'seq': seq, 'flags': flags, 'full': full,
                  'time': struct.unpack('<f', struct.pack('<I', time_bits))[0], 'bytes': size}
        self.records.append(record)
        return record

    def check_packet(self, payload: bytes, server: int) -> bool:
        """Checks one record and returns whether its entities are a non-delta frame."""
        kinds = []
        entities = None
        for kind, body in packet_messages(payload):
            kinds.append(kind)
            if kind == NET_TICK:
                assert proto_fields(body)[1][0] == server, 'net_Tick'
            elif kind == SVC_PACKET_ENTITIES:
                entities = proto_fields(body)
        assert SVC_USER_CMDS not in kinds, 'svc_UserCmds must be stripped'
        assert entities is not None, 'every record carries PacketEntities'
        assert entities[12][0] == server, 'server_tick'
        assert server > self.server, f'server_tick {server} did not advance past {self.server}'
        full = entities.get(3, [0])[0] == 0
        if not full:
            assert entities[6][0] == self.server, f'delta_from {entities[6][0]} != handed {self.server}'
        self.server = server
        return full

    def take(self, count: int, timeout: float = 10.0) -> list[dict]:
        out, deadline = [], time.monotonic() + timeout
        while len(out) < count and time.monotonic() < deadline:
            record = self.claim()
            if record is None:
                time.sleep(0.002)
                continue
            out.append(record)
        return out


class HeaderLayout(unittest.TestCase):
    def test_execution_fields_follow_diagnostics(self):
        self.assertEqual(rs.HEADER['unexpected_calls'], (136, '<I'))
        self.assertEqual(rs.HEADER['executed_demo_tick'], (140, '<I'))
        self.assertEqual(rs.HEADER['executed_server_tick'], (144, '<I'))
        self.assertEqual(rs._HEADER_FIELDS_END, 148)
        self.assertLessEqual(rs._HEADER_FIELDS_END, rs.STUB_NAME_OFFSET)
        spans = sorted((offset, offset + struct.calcsize(fmt)) for offset, fmt in rs.HEADER.values())
        for (_, end), (start, _) in zip(spans, spans[1:]):
            self.assertLessEqual(end, start)


@unittest.skipUnless(os.name == 'nt', 'Windows named pipes and shared memory')
@unittest.skipUnless(DEMO.is_file(), 'test replay not available')
@unittest.skipUnless(HELPER.is_file(), 'DollyReplayServer.exe not built (tools/build_replay_server.py)')
class ReplayStreamEndToEnd(unittest.TestCase):
    def test_live_stream(self):
        temp = Path(tempfile.mkdtemp(prefix='dolly-stream-test-'))
        self.addCleanup(lambda: temp.rmdir() if temp.exists() and not any(temp.iterdir()) else None)
        client = rs.ReplayStreamClient(DEMO, helper=HELPER, stub_dir=temp, idle_seconds=10)
        self.addCleanup(client.close)
        started = time.monotonic()
        info = client.start()
        self.assertTrue(info['ready'])
        self.assertEqual(info['abi'], rs.ABI)
        self.assertEqual(info['ticks'], 104576)
        self.assertAlmostEqual(info['tick_rate'], 64.0, places=3)
        self.assertEqual(info['idle_ticks'], 640)
        self.assertLess(time.monotonic() - started, 60)
        digest = hashlib.sha256()
        with DEMO.open('rb') as stream:
            for block in iter(lambda: stream.read(1 << 22), b''):
                digest.update(block)
        self.assertEqual(info['sha256'], digest.hexdigest())
        self.assertEqual(client.open()['sha256'], info['sha256'])
        with self.assertRaises(rs.ReplayStreamError):
            client.open('0' * 64)

        # The stub is a valid demo the game can playdemo.
        stub = client.stub
        self.assertTrue(stub.is_file())
        self.assertEqual(stub.parent, temp)
        index = packet_index(stub)
        self.assertIsNotNone(index)
        self.assertGreaterEqual(index.total_ticks, info['idle_ticks'])
        self.assertGreaterEqual(index.total_ticks, 100_000_000)
        self.assertAlmostEqual(index.tick_rate, 64.0, places=2)
        ends = stub_packet_ends(stub)
        self.assertEqual(len(ends), info['idle_ticks'] + 1)
        base = info['base_tick']
        self.assertEqual(base, max(104576 + 2917 + 6400, 64000))

        ring = client.ring
        header = ring.header()
        self.assertEqual(header['magic'], rs.MAGIC)
        self.assertEqual(header['stub_name'], stub.name)
        self.assertEqual(header['stub_base_tick'], base)
        self.assertEqual(header['total_ticks'], 104576)
        self.assertAlmostEqual(header['tick_interval'], 1 / 64)
        self.assertEqual(header['ring_capacity'], 8 << 20)
        self.assertTrue({'server_ready', 'armed', 'paused'} <= set(header['flags']))
        self.assertEqual(header['handed_server_tick'], rs.NO_TICK)
        self.assertEqual(header['executed_demo_tick'], rs.NO_TICK)
        self.assertEqual(header['executed_server_tick'], rs.NO_TICK)
        self.assertEqual(header['client_gate'], 'none')
        for counter in ('short_reads', 'refused_seeks', 'unexpected_calls'):
            self.assertEqual(header[counter], 0)

        # A seek before the swap waits for it.
        self.assertFalse(client.status()['attached'])
        self.assertTrue(client.seek(50000).get('pending'))

        # The game read the opening frame and 200 idle ticks, paused and swapped.
        swap_end, swap_tick = ends[200]
        game = GameSide(ring, base + 200)
        game.attach(swap_end, swap_tick)
        deadline = time.monotonic() + 5
        while not client.status()['attached'] and time.monotonic() < deadline:
            time.sleep(0.01)
        status = client.status()
        self.assertTrue(status['attached'])
        first = game.take(1)
        self.assertEqual(len(first), 1)
        self.assertEqual(first[0]['replay'], 50000)
        self.assertEqual(first[0]['server'], base + 201)
        self.assertTrue(first[0]['flags'] & rs.RECORD_FLAGS['seek'])
        self.assertAlmostEqual(first[0]['time'], 50000 / 64, places=2)
        self.assertEqual(ring.field('handed_server_tick'), base + 201)
        self.assertEqual(ring.field('active_replay_tick'), 50000)

        # Play: consecutive replay ticks, a short lead.
        client.play(1.0)
        played = game.take(64)
        self.assertEqual([r['replay'] for r in played], list(range(50001, 50065)))
        time.sleep(0.05)
        self.assertLessEqual(client.status()['unread_records'], 32)  # the server's lead

        # Backward and forward seeks discard the unread lead and diff from the last record
        # claimed (or from a leading deferred-destroy flush record when re-creating a
        # recently deleted handle; checked inside GameSide.check_packet).
        for target in (1200, 90000, 30000):
            reply = client.seek(target)
            if reply['seek'].get('flushed'):
                flush_rec = game.take(1)[0]
                self.assertEqual(flush_rec['server'], reply['seek']['delta_from'])
            self.assertEqual(reply['seek']['delta_from'], game.server)
            self.assertLess(reply['seek']['plan_ms'], 250)
            record = game.take(1)[0]
            self.assertEqual(record['replay'], target)
            self.assertEqual(record['server'], reply['seek']['server_tick'])
            if reply['seek'].get('post_flushed'):
                post_flush = game.take(1)[0]
                self.assertEqual(post_flush['replay'], target)
                self.assertTrue(post_flush['flags'] & rs.RECORD_FLAGS['idle'])
            following = game.take(16)
            self.assertEqual([r['replay'] for r in following], list(range(target + 1, target + 17)))
        self.assertGreater(client.status()['discarded'], 0)
        self.assertFalse(any(r['full'] for r in game.records))

        # A full seek sends a non-delta frame; deltas chain from it.
        reply = client.seek(40000, full=True)
        self.assertTrue(reply['seek']['full'])
        if reply['seek'].get('flushed'):
            game.take(1)
        record = game.take(1)[0]
        self.assertEqual(record['replay'], 40000)
        self.assertTrue(record['full'])
        following = game.take(8)
        self.assertEqual([r['replay'] for r in following], list(range(40001, 40009)))
        self.assertFalse(any(r['full'] for r in following))
        status = client.status()
        self.assertEqual((status['short_reads'], status['refused_seeks'], status['unexpected_calls']), (0, 0, 0))

        # Pause queues idle keepalives so CDemoPlayer's lookahead stays fed; step discards
        # unread keepalives and emits the requested replay ticks before resuming keepalives.
        client.pause()
        time.sleep(0.05)
        status = client.status()
        self.assertFalse(status['playing'])
        self.assertGreaterEqual(status['unread_records'], 4)
        self.assertIn('paused', ring.header()['flags'])
        here = game.records[-1]['replay']
        idle = game.take(1)[0]
        self.assertEqual(idle['replay'], here)
        self.assertTrue(idle['flags'] & rs.RECORD_FLAGS['idle'])
        client.step(2)
        stepped = game.take(3)
        self.assertEqual([r['replay'] for r in stepped[:2]], [here + 1, here + 2])
        self.assertTrue(all(r['flags'] & rs.RECORD_FLAGS['step'] for r in stepped[:2]))
        self.assertEqual(stepped[2]['replay'], here + 2)
        self.assertTrue(stepped[2]['flags'] & rs.RECORD_FLAGS['idle'])

        # Paused scrub: seek delivers the target tick (followed by idle keepalives), then a
        # single step discards unread keepalives and advances one tick.
        reply = client.seek(70000)
        if reply['seek'].get('flushed'):
            game.take(1)
        self.assertEqual(game.take(1)[0]['replay'], 70000)
        client.step(1)
        self.assertEqual(game.take(1)[0]['replay'], 70001)

        # Live filter re-sends the current tick under the new mask.
        reply = client.set_filter(rs.HIDE_TROOPERS | rs.HIDE_SOUL_ORBS)
        self.assertEqual(reply['status']['hide_mask'], rs.HIDE_TROOPERS | rs.HIDE_SOUL_ORBS)
        if (reply.get('seek') or {}).get('flushed'):
            game.take(1)
        filtered = game.take(1)[0]
        self.assertEqual(filtered['replay'], 70001)
        self.assertTrue(filtered['flags'] & rs.RECORD_FLAGS['filter'])
        reply = client.set_filter(0)
        if (reply.get('seek') or {}).get('flushed'):
            game.take(1)
        game.take(1)

        # Loop: playback wraps from out back to in.
        client.set_loop(70010, 70030)
        reply = client.seek(70010)
        if reply['seek'].get('flushed'):
            game.take(1)
        client.play()
        looped = game.take(60)
        self.assertEqual(len(looped), 60)
        self.assertTrue(all(70010 <= r['replay'] <= 70030 for r in looped))
        self.assertGreaterEqual(sum(1 for r in looped if r['flags'] & rs.RECORD_FLAGS['loop']), 2)
        client.set_loop(0, 0, enabled=False)
        with self.assertRaises(rs.ReplayStreamError):
            client.set_loop(500, 400)

        # Lock-step export: nothing speculative; one record per step.
        client.set_export(True)
        time.sleep(0.05)
        self.assertEqual(client.status()['unread_records'], 0)
        self.assertIn('lockstep_export', ring.header()['flags'])
        before = len(game.records)
        game.take(1, timeout=0.2)
        self.assertEqual(len(game.records), before)
        client.step(1)
        self.assertEqual(len(game.take(1)), 1)
        client.set_export(False)
        client.pause()

        # Collab ordering: an older epoch is ignored.
        client.epoch = 3
        client.seek(1000)
        game.take(1)
        client.epoch = 2
        reply = client.seek(2000)
        self.assertTrue(reply.get('stale'))
        client.epoch = 3

        # Every record decoded with delta_from chained to the previous one.
        self.assertGreater(len(game.records), 150)
        servers = [r['server'] for r in game.records]
        self.assertEqual(servers[0], base + 201)
        self.assertTrue(all(b > a for a, b in zip(servers, servers[1:])))

        process = client.process
        client.close()
        self.assertIsNotNone(process.poll())
        self.assertEqual(process.returncode, 0)
        self.assertFalse(stub.exists())
        self.assertFalse(Path(info['pipe']).exists())
        with self.assertRaises(rs.ReplayStreamError):
            rs.RingView(info['shm'])

    def test_bad_replay_reports_error(self):
        with tempfile.TemporaryDirectory() as temp:
            bad = Path(temp) / 'bad.dem'
            bad.write_bytes(b'PBDEMS2\0' + b'\0' * 64)
            client = rs.ReplayStreamClient(bad, helper=HELPER, stub_dir=Path(temp) / 'stub')
            try:
                with self.assertRaises(rs.ReplayStreamError):
                    client.start()
            finally:
                client.close()
            self.assertFalse(any((Path(temp) / 'stub').glob('*.dem')))


if __name__ == '__main__':
    unittest.main()
