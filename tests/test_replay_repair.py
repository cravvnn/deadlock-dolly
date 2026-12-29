"""The optional manifest repair preserves the original and all other records."""
from pathlib import Path
import os
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch

from dolly import demo_packets, process_job, replay_repair
def varint(number):
    result = bytearray()
    while number >= 128:
        result.append((number & 127) | 128)
        number >>= 7
    result.append(number)
    return bytes(result)

def record(command, tick, payload=b""):
    return varint(command) + varint(tick) + varint(len(payload)) + payload



def network_message(messages):
    # Independent Source 2 bit writer: message id (6 bits here), varint size,
    # then the protobuf payload; each next message begins at the current bit.
    bits = []
    def append(value, size):
        bits.extend((value >> i) & 1 for i in range(size))
    for kind, payload in messages:
        append(kind, 6)
        for byte in varint(len(payload)) + payload:
            append(byte, 8)
    output = bytearray((len(bits) + 7) // 8)
    for i, bit in enumerate(bits):
        output[i // 8] |= bit << (i % 8)
    return bytes(output)


def snappy_literal(payload):
    # A literal-only Snappy block, independent of the production writer.
    length = len(payload)
    if not length:
        return b"\0"
    if length <= 60:
        prefix = bytes([(length - 1) * 4])
    elif length <= 256:
        prefix = b"\xf0" + bytes([length - 1])
    else:
        prefix = b"\xf4" + struct.pack("<H", length - 1)
    return varint(length) + prefix + payload


def spawn_load(handle, *, incomplete=True, initial=False):
    # group handle=4; manifest=8; flags=9; manifestincomplete=11.
    return (b"\x20" + varint(handle) + b"\x42\x01x\x48" +
            varint(152 if initial else 144) + b"\x58" + bytes([int(incomplete)]))


def spawn_update(handle):
    # group handle=1; manifest=2; manifestincomplete=3 (false).
    return b"\x08" + varint(handle) + b"\x12\x01y\x18\x00"


def make_demo(*, duplicate=True, compressed=True, updates=True, initial=False,
              full_packet=False, split=False):
    # Two dynamic groups with repeated incomplete loads and later updates.
    # Another message and the footer must remain byte-for-byte untouched.
    a, b = spawn_load(5, initial=initial), spawn_load(7, initial=initial)
    repeated = (a, b) if duplicate else (spawn_load(5, incomplete=False),
                                         spawn_load(7, incomplete=False))
    if split:
        network = network_message([(8, a), (8, repeated[0]), (4, b"tick data")])
    else:
        network = network_message([(8, a), (8, b), (8, repeated[0]), (8, repeated[1]),
                                   (4, b"tick data"), (7, b"keep this too")])
    envelope = b"\x1a" + varint(len(network)) + network
    if full_packet:
        # Full snapshots carry the packet in field 2, beside string tables.
        envelope = b"\x0a\x04keep\x12" + varint(len(envelope)) + envelope
    payload = snappy_literal(envelope) if compressed else envelope
    header = record(1, 0xffffffff, b"\x0a\x08PBDEMS2\0\x10\x30")
    first = record((13 if full_packet else 7) | (64 if compressed else 0), 1, payload)
    if full_packet:
        simple = network_message([(4, b"first packet")])
        first += record(7, 1, b"\x1a" + varint(len(simple)) + simple)
    if split:
        second_network = network_message([(8, b), (8, repeated[1]), (4, b"second packet")])
        second_packet = b"\x1a" + varint(len(second_network)) + second_network
        second = record(7 | (64 if compressed else 0), 4,
                        snappy_literal(second_packet) if compressed else second_packet)
    else:
        second = b""
    later_messages = [(4, b"later packet")]
    if updates:
        later_messages += [(9, spawn_update(5)), (9, spawn_update(7))]
    later_network = network_message(later_messages)
    later = record(7, 12, b"\x1a" + varint(len(later_network)) + later_network)
    stop = record(0, 12)
    body = header + first + second + later + stop
    spawn = 16 + len(body)
    body += record(15, 12)
    info = 16 + len(body)
    body += record(2, 12, b"\x10\x0c\x18\x02")
    return b"PBDEMS2\0" + struct.pack("<II", info, spawn) + body


class ReplayRepairTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.original = self.root / "mydemo.dem"
        self.output = self.root / "mydemo-repaired.dem"

    def test_known_snappy_literals_and_copy_forms(self):
        for encoded, expected in ((b"\x05\x10hello", b"hello"),
                                  (b"\x0a\x00a\x15\x01", b"a" * 10),
                                  (b"\x05\x00b\x0e\x01\x00", b"b" * 5),
                                  (b"\x05\x00c\x0f\x01\x00\x00\x00", b"c" * 5)):
            with self.subTest(encoded=encoded):
                self.assertEqual(replay_repair._uncompress_snappy(encoded), expected)
        for size in (0, 1, 60, 61, 256, 257, 1024):
            data = bytes(i % 256 for i in range(size))
            self.assertEqual(replay_repair._uncompress_snappy(replay_repair._compress_literal(data)), data)
        for invalid in (b"\x01\x01\x00", b"\x05\x10hel", b"\x00\x00", b"\x80"):
            with self.subTest(invalid=invalid), self.assertRaises(replay_repair.ReplayRepairUnavailable):
                replay_repair._uncompress_snappy(invalid)

    def test_repaired_copy_clears_only_matched_incomplete_manifest_flags(self):
        for compressed in (False, True):
            with self.subTest(compressed=compressed):
                original = make_demo(compressed=compressed)
                self.original.write_bytes(original)
                if self.output.exists():
                    self.output.unlink()
                self.assertEqual(replay_repair.repair_replay(self.original, self.output), self.output.resolve())
                self.assertEqual(self.original.read_bytes(), original)
                before = demo_packets.packet_index(self.original)
                after = demo_packets.packet_index(self.output)
                self.assertEqual(list(after.ticks), [1, 12])
                self.assertEqual(before.total_ticks, after.total_ticks)
                # Independent byte-for-byte expectation for every retained
                # network message, not just the number of removed entries.
                source = self.output.read_bytes()
                pos = 16 + len(record(1, 0xffffffff, b"\x0a\x08PBDEMS2\0\x10\x30"))
                command, pos = replay_repair._read_varint(source, pos)
                _, pos = replay_repair._read_varint(source, pos)
                length, pos = replay_repair._read_varint(source, pos)
                payload = source[pos:pos + length]
                if command & 64:
                    payload = replay_repair._uncompress_snappy(payload)
                _, data_start, data_end = replay_repair._packet_data_range(payload)
                expected = network_message([(8, spawn_load(5, incomplete=False)),
                                            (8, spawn_load(7, incomplete=False)),
                                            (8, spawn_load(5, incomplete=False)),
                                            (8, spawn_load(7, incomplete=False)),
                                            (4, b"tick data"), (7, b"keep this too")])
                self.assertEqual(payload[data_start:data_end], expected)
                later = network_message([(4, b"later packet"), (9, spawn_update(5)),
                                         (9, spawn_update(7))])
                self.assertIn(record(7, 12, b"\x1a" + varint(len(later)) + later), source)

    def test_full_packet_snapshot_keeps_string_tables_and_updates_flags(self):
        original = make_demo(full_packet=True)
        self.original.write_bytes(original)
        replay_repair.repair_replay(self.original, self.output)
        self.assertEqual(self.original.read_bytes(), original)
        source = self.output.read_bytes()
        pos = 16 + len(record(1, 0xffffffff, b"\x0a\x08PBDEMS2\0\x10\x30"))
        command, pos = replay_repair._read_varint(source, pos)
        _, pos = replay_repair._read_varint(source, pos)
        length, pos = replay_repair._read_varint(source, pos)
        self.assertEqual(command & ~64, 13)
        snapshot = replay_repair._uncompress_snappy(source[pos:pos + length])
        self.assertTrue(snapshot.startswith(b"\x0a\x04keep"))
        _, packet_start, packet_end = replay_repair._byte_field_range(snapshot, 2)
        packet = snapshot[packet_start:packet_end]
        _, start, end = replay_repair._packet_data_range(packet)
        expected = network_message([(8, spawn_load(5, incomplete=False)),
                                    (8, spawn_load(7, incomplete=False)),
                                    (8, spawn_load(5, incomplete=False)),
                                    (8, spawn_load(7, incomplete=False)),
                                    (4, b"tick data"), (7, b"keep this too")])
        self.assertEqual(packet[start:end], expected)

    def test_multiple_changed_packets_keep_footer_offsets_and_later_records(self):
        original = make_demo(split=True)
        self.original.write_bytes(original)
        replay_repair.repair_replay(self.original, self.output)
        self.assertEqual(self.original.read_bytes(), original)
        self.assertEqual(list(demo_packets.packet_index(self.output).ticks), [1, 4, 12])

        def records(data):
            result = []
            position = 16
            while position < len(data):
                command, position = replay_repair._read_varint(data, position)
                tick, position = replay_repair._read_varint(data, position)
                size, position = replay_repair._read_varint(data, position)
                result.append((command, tick, data[position:position + size]))
                position += size
            return result

        before, after = records(original), records(self.output.read_bytes())
        self.assertEqual([(x[0], x[1]) for x in before], [(x[0], x[1]) for x in after])
        for record_index, group, suffix in ((1, 5, b"tick data"), (2, 7, b"second packet")):
            command, tick, payload = after[record_index]
            self.assertEqual(command, 71)
            self.assertIn(tick, (1, 4))
            packet = replay_repair._uncompress_snappy(payload)
            _, start, end = replay_repair._packet_data_range(packet)
            expected = network_message([(8, spawn_load(group, incomplete=False)),
                                        (8, spawn_load(group, incomplete=False)), (4, suffix)])
            self.assertEqual(packet[start:end], expected)
        self.assertEqual(before[3:], after[3:])

    def test_unrecognized_pattern_and_invalid_source_create_no_output(self):
        for original in (make_demo(duplicate=False), make_demo(updates=False),
                         make_demo(initial=True), b"bad demo"):
            with self.subTest(length=len(original)):
                self.original.write_bytes(original)
                with self.assertRaises(replay_repair.ReplayRepairUnavailable):
                    replay_repair.repair_replay(self.original, self.output)
                self.assertEqual(self.original.read_bytes(), original)
                self.assertFalse(self.output.exists())

    def test_existing_destination_and_original_are_never_overwritten(self):
        original = make_demo()
        self.original.write_bytes(original)
        self.output.write_bytes(b"existing file")
        with self.assertRaises(FileExistsError):
            replay_repair.repair_replay(self.original, self.output)
        with self.assertRaises(ValueError):
            replay_repair.repair_replay(self.original, self.original)
        self.assertEqual(self.original.read_bytes(), original)
        self.assertEqual(self.output.read_bytes(), b"existing file")

    def test_failed_output_verification_removes_only_the_created_file(self):
        self.original.write_bytes(make_demo())
        original = self.original.read_bytes()
        valid = demo_packets.packet_index(self.original)
        with patch.object(replay_repair, "packet_index", side_effect=[valid, None]):
            with self.assertRaisesRegex(replay_repair.ReplayRepairUnavailable, "did not pass"):
                replay_repair.repair_replay(self.original, self.output)
        self.assertFalse(self.output.exists())
        self.assertEqual(self.original.read_bytes(), original)


class ReplayRepairGuiTests(unittest.TestCase):
    def test_chosen_destination_is_used_by_worker_and_success_describes_copy(self):
        from dolly.gui import DollyApp
        app = DollyApp.__new__(DollyApp)
        app.busy = False
        app.demo_path = Mock(get=Mock(return_value="C:/replays/mydemo.dem"))
        app.status_text = Mock()
        app.root = Mock()
        app._submit = Mock(return_value=True)
        with patch("dolly.gui.filedialog.asksaveasfilename", return_value="C:/replays/fixed.dem"), \
                patch("dolly.replay_repair.repair_replay", return_value=Path("C:/replays/fixed.dem")) as repair:
            app._repair_selected_replay()
            label, work, finished = app._submit.call_args.args
            self.assertEqual(label, "Repairing replay")
            result = work()
        repair.assert_called_once_with(Path("C:/replays/mydemo.dem"), Path("C:/replays/fixed.dem"))
        with patch("dolly.gui.messagebox.showinfo") as notice:
            finished(result)
        self.assertIn("original replay was not changed", notice.call_args.args[1])
        self.assertIn("Select it", app.status_text.set.call_args.args[0])

    def test_cancelled_save_or_busy_state_does_not_submit_work(self):
        from dolly.gui import DollyApp
        app = DollyApp.__new__(DollyApp)
        app.busy = False
        app.demo_path = Mock(get=Mock(return_value="C:/replays/mydemo.dem"))
        app.status_text = Mock()
        app.root = Mock()
        app._submit = Mock()
        with patch("dolly.gui.filedialog.asksaveasfilename", return_value="") as save:
            app._repair_selected_replay()
            app.busy = True
            app._repair_selected_replay()
        save.assert_called_once()
        app._submit.assert_not_called()


class ReplayPublicationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.source = self.root / 'original.dem'
        self.output = self.root / 'repaired.dem'
        self.source.write_bytes(make_demo())

    def test_copy_failure_never_exposes_final_name_and_retry_succeeds(self):
        original = self.source.read_bytes()
        def fail(source, target, count):
            self.assertFalse(self.output.exists())
            target.write(b'partial')
            raise OSError('copy interrupted')
        with patch.object(replay_repair, '_copy_exact', side_effect=fail):
            with self.assertRaisesRegex(OSError, 'copy interrupted'):
                replay_repair.repair_replay(self.source, self.output)
        self.assertFalse(self.output.exists())
        self.assertEqual(self.source.read_bytes(), original)
        self.assertEqual(replay_repair.repair_replay(self.source, self.output), self.output)

    def test_packet_verification_happens_before_final_publication(self):
        index = replay_repair.packet_index
        def verify(path):
            if Path(path) != self.source:
                self.assertFalse(self.output.exists())
                self.assertEqual(Path(path).parent, self.output.parent)
                self.assertIsNotNone(index(path))
                raise replay_repair.ReplayRepairUnavailable('verification refused')
            return index(path)
        with patch.object(replay_repair, 'packet_index', side_effect=verify):
            with self.assertRaisesRegex(replay_repair.ReplayRepairUnavailable, 'verification refused'):
                replay_repair.repair_replay(self.source, self.output)
        self.assertFalse(self.output.exists())
        self.assertEqual(set(self.root.iterdir()), {self.source})

    def test_final_appearing_after_verification_is_never_overwritten_or_cleaned(self):
        index = replay_repair.packet_index
        def verify(path):
            result = index(path)
            if Path(path) != self.source:
                self.output.write_bytes(b'another owner')
            return result
        with patch.object(replay_repair, 'packet_index', side_effect=verify):
            with self.assertRaises(FileExistsError):
                replay_repair.repair_replay(self.source, self.output)
        self.assertEqual(self.output.read_bytes(), b'another owner')
        self.assertEqual(set(self.root.iterdir()), {self.source, self.output})


def header_only_demo(first_tick, client):
    # File stamp (1), patch version (2), server name (3), optional client name (4).
    fields = b"\x0a\x08PBDEMS2\0\x10\x30\x1a\x06server"
    if client is not None:
        fields += b"\x22" + varint(len(client)) + client
    body = record(1, first_tick, fields) + record(0, 12)
    return b"PBDEMS2\0" + struct.pack("<II", 16, 16) + body


class PlayerRecordedDemoTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    def demo(self, name, data):
        path = self.root / name
        path.write_bytes(data)
        return path

    def test_record_command_demo_is_refused_before_launch(self):
        from dolly import launcher
        path = self.demo("pov.dem", header_only_demo(0, b"Some Player"))
        self.assertEqual(demo_packets.recorded_by_player(path), "Some Player")
        self.assertEqual(demo_packets.replay_header(path)["client_name"], "Some Player")
        with self.assertRaises(launcher.LaunchError) as refused:
            launcher._validate_demo(path)
        self.assertIn("tv_record", str(refused.exception))

    def test_sourcetv_and_unreadable_demos_are_left_to_the_game(self):
        from dolly import launcher
        cases = {
            "tv.dem": header_only_demo(0xffffffff, b"SourceTV Demo"),
            "unnamed.dem": header_only_demo(0xffffffff, None),
            "empty_name.dem": header_only_demo(0, b""),
            "other.dem": b"not a replay at all",
            "complete.dem": make_demo(),
        }
        for name, data in cases.items():
            with self.subTest(name):
                path = self.demo(name, data)
                self.assertIsNone(demo_packets.recorded_by_player(path))
                self.assertEqual(launcher._validate_demo(path), path.resolve())

    def test_packet_index_accepts_zero_tick_file_header(self):
        header_fields = b"\x0a\x08PBDEMS2\0\x10\x30"
        body = record(1, 0, header_fields) + record(7, 32, b"\x01") + record(0, 64)
        spawn_offset = 16 + len(body)
        body += record(15, 64, b"\x01")
        info_offset = 16 + len(body)
        info_payload = b"\x0d" + struct.pack("<f", 2.0) + b"\x10" + varint(64)
        body += record(2, 64, info_payload)
        path = self.demo("tick0_header.dem",
                         b"PBDEMS2\0" + struct.pack("<II", info_offset, spawn_offset) + body)
        index = demo_packets.packet_index(path)
        self.assertIsNotNone(index)
        self.assertAlmostEqual(index.tick_rate, 32.0)

    def test_read_demo_file_info_matches_packet_index_and_handles_bad_offsets(self):
        header_fields = b"\x0a\x08PBDEMS2\0\x10\x30"
        body = record(1, 0xffffffff, header_fields) + record(7, 32, b"\x01") + record(0, 128)
        spawn_offset = 16 + len(body)
        body += record(15, 128, b"\x01")
        info_offset = 16 + len(body)
        info_payload = b"\x0d" + struct.pack("<f", 2.0) + b"\x10" + varint(128)
        body += record(2, 128, info_payload)
        valid_bytes = b"PBDEMS2\0" + struct.pack("<II", info_offset, spawn_offset) + body
        valid = self.demo("valid_fast.dem", valid_bytes)

        info = demo_packets.read_demo_file_info(valid)
        idx = demo_packets.packet_index(valid)
        self.assertIsNotNone(info)
        self.assertIsNotNone(idx)
        self.assertEqual(info.total_ticks, idx.total_ticks)
        self.assertEqual(demo_packets.read_demo_total_ticks(valid), 128)
        self.assertAlmostEqual(info.tick_rate, idx.tick_rate)

        # Zero file_info_offset and truncated demo fail closed cleanly via fallback.
        zero_off = self.demo("zero_offset.dem",
                             b"PBDEMS2\0" + struct.pack("<II", 0, spawn_offset) + body)
        self.assertIsNone(demo_packets.read_demo_file_info(zero_off))
        self.assertIsNone(demo_packets.read_demo_total_ticks(zero_off))

        truncated = self.demo("truncated_fast.dem", valid_bytes[:-10])
        self.assertIsNone(demo_packets.read_demo_file_info(truncated))
        self.assertIsNone(demo_packets.read_demo_total_ticks(truncated))

        # Corrupt DEM_FileInfo record falls back cleanly without crashing.
        bad_info_body = body[:-len(info_payload)] + b"\xff" * len(info_payload)
        corrupt = self.demo("corrupt_info.dem",
                            b"PBDEMS2\0" + struct.pack("<II", info_offset, spawn_offset) + bad_info_body)
        self.assertIsNone(demo_packets.read_demo_file_info(corrupt))


class ControllerRepairPass2Tests(unittest.TestCase):
    """Pass 2 delegates missing-controller repair to DollyReplayServer with atomic publish."""

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.source = self.root / "listen.dem"
        self.output = self.root / "listen-repaired.dem"
        self.fake_helper = self.root / "DollyReplayServer.exe"
        self.fake_helper.write_bytes(b"stub")
        # Valid demo with no incomplete-manifest pattern so Pass 1 misses cleanly.
        self.source.write_bytes(make_demo(duplicate=False))

    def test_pass1_manifest_match_does_not_invoke_pass2_helper(self):
        self.source.write_bytes(make_demo(duplicate=True))
        with patch("dolly.replay_stream.helper_path", return_value=self.fake_helper), \
                patch("dolly.process_job.run_in_job") as run_job:
            result = replay_repair.repair_replay(self.source, self.output)
        self.assertEqual(result, self.output.resolve())
        run_job.assert_not_called()

    def test_pass2_invoked_on_manifest_miss_verifies_and_publishes_atomically(self):
        repaired_bytes = make_demo(duplicate=False, compressed=False)
        observed = {}

        def fake_run(command, **kwargs):
            observed["command"] = list(command)
            observed["kwargs"] = dict(kwargs)
            candidate = Path(command[3])
            self.assertFalse(self.output.exists())
            self.assertEqual(candidate.parent, self.output.parent)
            self.assertTrue(candidate.name.startswith(".dolly-repair-"))
            self.assertTrue(candidate.name.endswith(".tmp"))
            candidate.write_bytes(repaired_bytes)
            proc = subprocess.CompletedProcess(
                command, 0,
                stdout=b'{"repaired":true,"controllers":[],"patched_packets":1,"patched_fullpackets":0}\n',
                stderr=b"",
            )
            proc.memory_limit_exceeded = False
            return proc

        with patch("dolly.replay_stream.helper_path", return_value=self.fake_helper), \
                patch("dolly.process_job.run_in_job", side_effect=fake_run):
            result = replay_repair.repair_replay(self.source, self.output)

        self.assertEqual(result, self.output.resolve())
        self.assertEqual(self.output.read_bytes(), repaired_bytes)
        self.assertEqual(observed["command"][:3], [
            str(self.fake_helper), "repair-controller", str(self.source.resolve()),
        ])
        kwargs = observed["kwargs"]
        self.assertEqual(kwargs["timeout"], 120)
        self.assertEqual(kwargs["memory_limit_bytes"], process_job.PARSER_MEMORY_LIMIT_BYTES)
        self.assertEqual(kwargs["helper_kind"], "go")
        self.assertIs(kwargs["pool"], process_job.HELPER_POOL)
        if os.name == "nt":
            expected_flags = (
                getattr(subprocess, "CREATE_NO_WINDOW", 0)
                | getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0)
            )
            self.assertEqual(kwargs["creationflags"], expected_flags)
        self.assertEqual(set(self.root.iterdir()), {self.source, self.output, self.fake_helper})

    def test_pass2_exit_code_3_and_missing_helper_raise_unavailable(self):
        proc = subprocess.CompletedProcess([], 3, stdout=b"", stderr=b"repair: replay has no missing player controllers\n")
        proc.memory_limit_exceeded = False
        with patch("dolly.replay_stream.helper_path", return_value=self.fake_helper), \
                patch("dolly.process_job.run_in_job", return_value=proc):
            with self.assertRaisesRegex(
                replay_repair.ReplayRepairUnavailable,
                "incomplete manifest or missing player controller",
            ):
                replay_repair.repair_replay(self.source, self.output)
        self.assertFalse(self.output.exists())
        self.assertEqual(set(self.root.iterdir()), {self.source, self.fake_helper})

        missing_helper = self.root / "missing.exe"
        with patch("dolly.replay_stream.helper_path", return_value=missing_helper):
            with self.assertRaisesRegex(
                replay_repair.ReplayRepairUnavailable,
                "incomplete manifest or missing player controller",
            ):
                replay_repair.repair_replay(self.source, self.output)
        self.assertFalse(self.output.exists())

    def test_pass2_oom_error_timeout_and_bad_output_leave_no_tmp_files(self):
        def oom_run(command, **_kwargs):
            Path(command[3]).write_bytes(b"partial-oom-output")
            proc = subprocess.CompletedProcess(command, 0xC0000017, stdout=b"", stderr=b"")
            proc.memory_limit_exceeded = True
            return proc

        def fail_run(command, **_kwargs):
            Path(command[3]).write_bytes(b"partial-error-output")
            proc = subprocess.CompletedProcess(command, 1, stdout=b"", stderr=b"corrupt packet entities\n")
            proc.memory_limit_exceeded = False
            return proc

        def timeout_run(command, **_kwargs):
            Path(command[3]).write_bytes(b"partial-timeout-output")
            raise subprocess.TimeoutExpired(command, 120)

        def bad_demo_run(command, **_kwargs):
            Path(command[3]).write_bytes(b"not a valid demo")
            proc = subprocess.CompletedProcess(command, 0, stdout=b"{}", stderr=b"")
            proc.memory_limit_exceeded = False
            return proc

        def toctou_run(command, **_kwargs):
            Path(command[3]).write_bytes(make_demo(duplicate=False))
            # Mutate source size while helper runs to trigger source TOCTOU refusal.
            self.source.write_bytes(make_demo(duplicate=False) + b"\x00")
            proc = subprocess.CompletedProcess(command, 0, stdout=b"{}", stderr=b"")
            proc.memory_limit_exceeded = False
            return proc

        cases = (
            ("oom", oom_run, "memory limit"),
            ("nonzero", fail_run, "corrupt packet entities"),
            ("timeout", timeout_run, "timed out"),
            ("bad_output", bad_demo_run, "did not pass"),
            ("toctou", toctou_run, "changed while the copy was made"),
        )
        for label, side_effect, pattern in cases:
            with self.subTest(case=label):
                self.source.write_bytes(make_demo(duplicate=False))
                with patch("dolly.replay_stream.helper_path", return_value=self.fake_helper), \
                        patch("dolly.process_job.run_in_job", side_effect=side_effect):
                    with self.assertRaisesRegex(replay_repair.ReplayRepairUnavailable, pattern):
                        replay_repair.repair_replay(self.source, self.output)
                self.assertFalse(self.output.exists())
                self.assertEqual(set(self.root.iterdir()), {self.source, self.fake_helper})

    def test_pass2_refuses_existing_destination_without_running_helper(self):
        self.output.write_bytes(b"existing output")
        with patch("dolly.replay_stream.helper_path", return_value=self.fake_helper), \
                patch("dolly.process_job.run_in_job") as run_job:
            with self.assertRaises(FileExistsError):
                replay_repair.repair_replay(self.source, self.output)
        run_job.assert_not_called()
        self.assertEqual(self.output.read_bytes(), b"existing output")


if __name__ == "__main__":
    unittest.main()
