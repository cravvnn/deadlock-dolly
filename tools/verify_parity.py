#!/usr/bin/env python3
"""Layer 1 differential parity harness comparing upstream Dolly against Blood dolly."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import math
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
from typing import Any


TOL = 1e-4
WIRE_MAGICS = (
    "DLYCAM01",
    "DLYEDIT1",
    "DLYCON01",
    "DLYPFX03",
    "DLYODOF1",
    "DLYAOV01",
    "DLYFXF01",
    "DLYATT01",
    "DLYOBS01",
    "DLYSCN01",
    "DLYLGT01",
)


@dataclass
class CheckResult:
    group: str
    name: str
    passed: bool
    summary: str
    detail: str = ""


def _base_shot(name: str, keyframes: list[dict[str, Any]], version: int = 30) -> dict[str, Any]:
    return {
        "format": "deadlock-dolly",
        "version": version,
        "name": name,
        "interpolation": "smooth",
        "rotation_mode": "shortest",
        "start_tick": 0,
        "tick_rate": 64.0,
        "standard_aspect": 16.0 / 9.0,
        "lens_interpolation": "smooth",
        "confetti_enabled": False,
        "confetti_spawn_height": 120.0,
        "confetti_despawn_on_ground": True,
        "particles_preset": "confetti",
        "particles_intensity": 1.0,
        "setup_values": {},
        "keyframes": keyframes,
        "tracks": [],
    }


def _make_shots(shot_dir: Path) -> dict[str, Path]:
    shot_dir.mkdir(parents=True, exist_ok=True)
    aspect = 16.0 / 9.0

    simple = _base_shot(
        "Simple Parity",
        [
            {"time": 0.0, "x": 100.0, "y": 200.0, "z": 50.0, "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 90.0, "aspect_ratio": aspect},
            {"time": 1.0, "x": 160.0, "y": 240.0, "z": 70.0, "pitch": -5.0, "yaw": 30.0, "roll": 0.0, "fov": 75.0, "aspect_ratio": aspect},
            {"time": 2.0, "x": 220.0, "y": 280.0, "z": 90.0, "pitch": -10.0, "yaw": 60.0, "roll": 2.0, "fov": 60.0, "aspect_ratio": aspect},
        ],
        version=30,
    )

    multicam = _base_shot(
        "Multicam Parity",
        [
            {"time": 0.0, "x": 0.0, "y": 0.0, "z": 100.0, "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 90.0, "aspect_ratio": aspect, "ease": "smooth"},
            {"time": 1.5, "x": 150.0, "y": 50.0, "z": 110.0, "pitch": -4.0, "yaw": 45.0, "roll": 0.0, "fov": 65.0, "aspect_ratio": aspect, "ease_bezier": [0.25, 0.1, 0.25, 1.0]},
            {"time": 3.0, "x": 300.0, "y": 100.0, "z": 120.0, "pitch": -8.0, "yaw": 90.0, "roll": 0.0, "fov": 45.0, "aspect_ratio": aspect},
        ],
        version=30,
    )
    multicam["cameras"] = [
        {"id": 0, "name": "Cam A"},
        {
            "id": 1,
            "name": "Cam B",
            "keyframes": [
                {"time": 0.0, "x": -100.0, "y": 300.0, "z": 140.0, "pitch": -12.0, "yaw": -45.0, "roll": 0.0, "fov": 55.0, "aspect_ratio": aspect},
                {"time": 3.0, "x": 50.0, "y": 320.0, "z": 160.0, "pitch": -6.0, "yaw": -15.0, "roll": 1.5, "fov": 40.0, "aspect_ratio": aspect},
            ],
        },
    ]
    multicam["active_camera"] = 0
    multicam["camera_cuts"] = [
        {"cam_id": 0, "start_s": 0.0, "duration_s": 1.25},
        {"cam_id": 1, "start_s": 1.25, "duration_s": 1.75, "blend_s": 0.25, "blend_ease": "smooth"},
    ]

    malformed = _base_shot(
        "Malformed Parity",
        [
            {"time": 0.0, "x": 0.0, "y": 0.0, "z": 0.0, "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 90.0, "aspect_ratio": aspect},
            {"x": 10.0, "y": 20.0, "z": 30.0, "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 90.0, "aspect_ratio": aspect},
        ],
        version=30,
    )

    paths: dict[str, Path] = {}
    for label, payload in (("simple", simple), ("multicam", multicam), ("malformed", malformed)):
        path = shot_dir / f"{label}.dolly.json"
        path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
        paths[label] = path
    return paths


def _run(cmd: list[str], *, cwd: Path | None = None, env: dict[str, str] | None = None, input_bytes: bytes | None = None, timeout: int = 30) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(cmd, cwd=cwd, env=env, input=input_bytes, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout, check=False)


def _py_env(upstream: Path) -> dict[str, str]:
    env = os.environ.copy()
    existing = env.get("PYTHONPATH", "")
    env["PYTHONPATH"] = f"{upstream}{os.pathsep}{existing}" if existing else str(upstream)
    return env


def _close(a: float, b: float, tol: float = TOL) -> bool:
    return math.isfinite(a) and math.isfinite(b) and abs(a - b) <= tol


def _parse_tuple_nums(text: str) -> list[float]:
    return [float(tok) for tok in re.findall(r"[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?", text)]


def _parse_usd(text: str) -> dict[str, Any]:
    out: dict[str, Any] = {"header": text.splitlines()[0].strip() if text else ""}
    for key, pat in (
        ("up_axis", r'upAxis\s*=\s*"([^"]+)"'),
        ("meters_per_unit", r"metersPerUnit\s*=\s*([^\s)]+)"),
        ("fps", r"framesPerSecond\s*=\s*([^\s)]+)"),
        ("end_time_code", r"endTimeCode\s*=\s*([^\s)]+)"),
    ):
        m = re.search(pat, text)
        if m:
            out[key] = m.group(1)
    m_origin = re.search(r"double3\s+origin\s*=\s*\(([^)]+)\)", text)
    if m_origin:
        out["origin"] = _parse_tuple_nums(m_origin.group(1))
    m_focal = re.search(r"float\s+focalLength\.timeSamples\s*=\s*\{([^}]*)\}", text, re.DOTALL)
    if m_focal:
        samples = {}
        for k_s, v_s in re.findall(r"(\d+)\s*:\s*([-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?)", m_focal.group(1)):
            samples[int(k_s)] = float(v_s)
        out["focals"] = samples
    return out


def _parse_ae(text: str) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for key, pat in (
        ("fps", r"var\s+FPS\s*=\s*([^;]+);"),
        ("frames", r"var\s+FRAMES\s*=\s*([^;]+);"),
    ):
        m = re.search(pat, text)
        if m:
            out[key] = float(m.group(1).strip())
    m_origin = re.search(r"var\s+ORIGIN\s*=\s*(\[[^\]]+\]);", text)
    if m_origin:
        out["origin"] = json.loads(m_origin.group(1))
    for key, var in (("frame_numbers", "frameNumbers"), ("positions", "positions"), ("rotations", "rotations"), ("fovs", "fovs")):
        m = re.search(rf"var\s+{var}\s*=\s*(\[.*?\]);", text, re.DOTALL)
        if m:
            out[key] = json.loads(m.group(1))
    return out


def _max_abs_list_diff(a: list[float], b: list[float]) -> float:
    if len(a) != len(b):
        return math.inf
    return max((abs(x - y) for x, y in zip(a, b)), default=0.0)


def check_shot_inspect(upstream: Path, dolly: Path, shots: dict[str, Path]) -> list[CheckResult]:
    results: list[CheckResult] = []
    py_script = (
        "import json, sys\n"
        "from dolly.path import Project\n"
        "p = Project.load(sys.argv[1])\n"
        "cam_ids = {0} | {c.id for c in p.cameras}\n"
        "kf = len(p.keyframes) + sum(len(c.keyframes) for c in p.cameras if c.id != 0)\n"
        "print(json.dumps({'cameras': len(cam_ids), 'keyframes': kf, 'cuts': len(p.camera_cuts), 'tick_rate': p.tick_rate, 'duration_s': p.duration}))\n"
    )
    env = _py_env(upstream)

    for label in ("simple", "multicam"):
        path = shots[label]
        py_proc = _run([sys.executable, "-c", py_script, str(path)], env=env)
        bl_proc = _run([str(dolly), "inspect", "--json", str(path)])
        if py_proc.returncode != 0:
            results.append(CheckResult("Check 1", f"inspect:{label}", False, "upstream Python failed", py_proc.stderr.decode(errors="replace").strip()))
            continue
        if bl_proc.returncode != 0:
            results.append(CheckResult("Check 1", f"inspect:{label}", False, f"dolly exit {bl_proc.returncode}", bl_proc.stderr.decode(errors="replace").strip()))
            continue
        py_j = json.loads(py_proc.stdout.decode())
        bl_j = json.loads(bl_proc.stdout.decode())
        diffs = []
        for field in ("cameras", "keyframes", "cuts"):
            if py_j.get(field) != bl_j.get(field):
                diffs.append(f"{field}: py={py_j.get(field)} bl={bl_j.get(field)}")
        for field in ("tick_rate", "duration_s"):
            if not _close(float(py_j.get(field, math.nan)), float(bl_j.get(field, math.nan))):
                diffs.append(f"{field}: py={py_j.get(field)} bl={bl_j.get(field)}")
        results.append(CheckResult(
            "Check 1",
            f"inspect:{label}",
            not diffs,
            "match" if not diffs else "; ".join(diffs),
            f"py={py_j} bl={bl_j}",
        ))

    bad = shots["malformed"]
    py_bad = _run([sys.executable, "-c", py_script, str(bad)], env=env)
    bl_bad = _run([str(dolly), "inspect", "--json", str(bad)])
    passed = py_bad.returncode != 0 and bl_bad.returncode == 3
    results.append(CheckResult(
        "Check 1",
        "inspect:malformed",
        passed,
        f"py_rc={py_bad.returncode} bl_rc={bl_bad.returncode} (expect nonzero / 3)",
        bl_bad.stderr.decode(errors="replace").strip(),
    ))
    return results


def check_camera_export(upstream: Path, dolly: Path, shots: dict[str, Path], work: Path) -> list[CheckResult]:
    results: list[CheckResult] = []
    out_dir = work / "exports"
    out_dir.mkdir(parents=True, exist_ok=True)
    env = _py_env(upstream)
    py_script = (
        "import sys\n"
        "from pathlib import Path\n"
        "from dolly.path import Project\n"
        "from dolly.camera_export import build_usda, build_jsx, export_camera_track_json\n"
        "p = Project.load(sys.argv[1])\n"
        "fmt, out = sys.argv[2], Path(sys.argv[3])\n"
        "if fmt == 'usd':\n"
        "    text, _ = build_usda(p, 60.0)\n"
        "    out.write_text(text, encoding='utf-8')\n"
        "elif fmt == 'ae':\n"
        "    text, _ = build_jsx(p, 60.0)\n"
        "    out.write_text(text, encoding='utf-8')\n"
        "else:\n"
        "    export_camera_track_json(p, out, 60.0)\n"
    )

    for label in ("simple", "multicam"):
        shot_path = shots[label]
        for fmt, ext in (("usd", "usda"), ("ae", "jsx"), ("track", "track.json")):
            py_out = out_dir / f"{label}.py.{ext}"
            bl_out = out_dir / f"{label}.bl.{ext}"
            py_out.unlink(missing_ok=True)
            bl_out.unlink(missing_ok=True)
            py_proc = _run([sys.executable, "-c", py_script, str(shot_path), fmt, str(py_out)], env=env)
            bl_proc = _run([str(dolly), "export-camera", "--format", fmt, "--fps", "60", "-o", str(bl_out), str(shot_path)])
            if py_proc.returncode != 0:
                results.append(CheckResult("Check 2", f"export:{label}:{fmt}", False, "upstream Python failed", py_proc.stderr.decode(errors="replace").strip()))
                continue
            if bl_proc.returncode != 0:
                results.append(CheckResult("Check 2", f"export:{label}:{fmt}", False, f"dolly exit {bl_proc.returncode}", bl_proc.stderr.decode(errors="replace").strip()))
                continue

            py_text = py_out.read_text(encoding="utf-8")
            bl_text = bl_out.read_text(encoding="utf-8")
            diffs: list[str] = []
            if fmt == "usd":
                p_u, b_u = _parse_usd(py_text), _parse_usd(bl_text)
                for key in ("header", "up_axis"):
                    if p_u.get(key) != b_u.get(key):
                        diffs.append(f"{key}: py={p_u.get(key)} bl={b_u.get(key)}")
                for key in ("meters_per_unit", "fps", "end_time_code"):
                    if not _close(float(p_u.get(key, math.nan)), float(b_u.get(key, math.nan))):
                        diffs.append(f"{key}: py={p_u.get(key)} bl={b_u.get(key)}")
                od = _max_abs_list_diff(p_u.get("origin", []), b_u.get("origin", []))
                if od > TOL:
                    diffs.append(f"origin max_diff={od:.6g} py={p_u.get('origin')} bl={b_u.get('origin')}")
                pf, bf = p_u.get("focals", {}), b_u.get("focals", {})
                if len(pf) != len(bf):
                    diffs.append(f"focal_count: py={len(pf)} bl={len(bf)}")
                else:
                    max_f = max((abs(pf[k] - bf.get(k, math.nan)) for k in pf), default=0.0)
                    if not math.isfinite(max_f) or max_f > TOL:
                        sample_k = next(iter(pf), None)
                        diffs.append(f"focal max_diff={max_f:.6g} sample[{sample_k}] py={pf.get(sample_k)} bl={bf.get(sample_k)}")
            elif fmt == "ae":
                p_a, b_a = _parse_ae(py_text), _parse_ae(bl_text)
                for key in ("fps", "frames"):
                    if not _close(float(p_a.get(key, math.nan)), float(b_a.get(key, math.nan))):
                        diffs.append(f"{key}: py={p_a.get(key)} bl={b_a.get(key)}")
                od = _max_abs_list_diff(p_a.get("origin", []), b_a.get("origin", []))
                if od > TOL:
                    diffs.append(f"origin max_diff={od:.6g} py={p_a.get('origin')} bl={b_a.get('origin')}")
                if len(p_a.get("frame_numbers", [])) != len(b_a.get("frame_numbers", [])):
                    diffs.append(f"frame_numbers: py={len(p_a.get('frame_numbers', []))} bl={len(b_a.get('frame_numbers', []))}")
                for key in ("positions", "rotations"):
                    pa_rows, ba_rows = p_a.get(key, []), b_a.get(key, [])
                    if len(pa_rows) != len(ba_rows):
                        diffs.append(f"{key}_count: py={len(pa_rows)} bl={len(ba_rows)}")
                    else:
                        md = max((_max_abs_list_diff(r1, r2) for r1, r2 in zip(pa_rows, ba_rows)), default=0.0)
                        if not math.isfinite(md) or md > TOL:
                            diffs.append(f"{key} max_diff={md:.6g}")
                pf, bf = p_a.get("fovs", []), b_a.get("fovs", [])
                md = _max_abs_list_diff(pf, bf)
                if not math.isfinite(md) or md > TOL:
                    diffs.append(f"fovs max_diff={md:.6g} (len py={len(pf)} bl={len(bf)})")
            else:
                p_t, b_t = json.loads(py_text), json.loads(bl_text)
                for key in ("format", "version", "frames_written", "fields"):
                    if p_t.get(key) != b_t.get(key):
                        diffs.append(f"{key}: py={p_t.get(key)} bl={b_t.get(key)}")
                if not _close(float(p_t.get("fps", math.nan)), float(b_t.get("fps", math.nan))):
                    diffs.append(f"fps: py={p_t.get('fps')} bl={b_t.get('fps')}")
                p_rows, b_rows = p_t.get("frames", []), b_t.get("frames", [])
                if len(p_rows) != len(b_rows):
                    diffs.append(f"frames_len: py={len(p_rows)} bl={len(b_rows)}")
                else:
                    md = max((_max_abs_list_diff(r1, r2) for r1, r2 in zip(p_rows, b_rows)), default=0.0)
                    if not math.isfinite(md) or md > TOL:
                        diffs.append(f"frames max_diff={md:.6g}")

            results.append(CheckResult("Check 2", f"export:{label}:{fmt}", not diffs, "match" if not diffs else "; ".join(diffs)))
    return results


def _parse_jsonl(raw: bytes) -> list[dict[str, Any]]:
    rows = []
    for line in raw.decode("utf-8", errors="replace").splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            obj = json.loads(line)
        except json.JSONDecodeError:
            rows.append({"_raw": line})
        else:
            if isinstance(obj, dict):
                rows.append(obj)
    return rows


def check_cli_render(upstream: Path, dolly: Path, shots: dict[str, Path], work: Path) -> list[CheckResult]:
    results: list[CheckResult] = []
    env = _py_env(upstream)
    out_mp4 = work / "render_out.mp4"
    missing = work / "does_not_exist.dolly.json"
    cases = [
        ("dry_run", ["--dry-run", "-o", str(out_mp4), str(shots["simple"])], 0),
        ("validate_only", ["--validate-only", "-o", str(out_mp4), str(shots["simple"])], 0),
        ("invalid_flag", ["--bogus-flag"], 2),
        ("missing_file", ["--validate-only", "-o", str(out_mp4), str(missing)], 3),
    ]

    for label, args, expect_rc in cases:
        py_proc = _run([sys.executable, "-m", "dolly.cli_render", *args], env=env)
        bl_proc = _run([str(dolly), "render", *args])
        py_events = _parse_jsonl(py_proc.stdout)
        bl_events = _parse_jsonl(bl_proc.stdout)
        diffs: list[str] = []
        if py_proc.returncode != expect_rc or bl_proc.returncode != expect_rc:
            diffs.append(f"rc: py={py_proc.returncode} bl={bl_proc.returncode} expect={expect_rc}")
        py_types = [e.get("event") for e in py_events]
        bl_types = [e.get("event") for e in bl_events]
        if py_types != bl_types:
            diffs.append(f"events: py={py_types} bl={bl_types}")
        py_fin = next((e for e in reversed(py_events) if e.get("event") == "run_finished"), {})
        bl_fin = next((e for e in reversed(bl_events) if e.get("event") == "run_finished"), {})
        for field in ("exit_code", "ok", "mode", "completed", "skipped", "failed"):
            if py_fin.get(field) != bl_fin.get(field):
                diffs.append(f"run_finished.{field}: py={py_fin.get(field)} bl={bl_fin.get(field)}")
        results.append(CheckResult("Check 3", f"render:{label}", not diffs, "match" if not diffs else "; ".join(diffs)))
    return results


def _varint(value: int) -> bytes:
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def _pb_str(field_no: int, text: str) -> bytes:
    raw = text.encode("utf-8")
    return _varint((field_no << 3) | 2) + _varint(len(raw)) + raw


def _make_demo(path: Path) -> tuple[int, int, int]:
    file_info_off = 128
    spawn_groups_off = 256
    # CDemoFileHeader: demo_file_stamp(1), network_protocol(2), server_name(3), client_name(4), map_name(5)
    body = (
        _pb_str(1, "PBDEMS2\x00")
        + _pb_str(3, "dolly-parity-server")
        + _pb_str(4, "SourceTV Demo")
        + _pb_str(5, "street_test")
    )
    # DEM_FileHeader = 1, DEM_Stop = 0
    rec_hdr = _varint(1) + _varint(0) + _varint(len(body)) + body
    rec_stop = _varint(0) + _varint(0) + _varint(0)
    header = b"PBDEMS2\x00" + struct.pack("<II", file_info_off, spawn_groups_off)
    blob = header + rec_hdr + rec_stop
    path.write_bytes(blob)
    return len(blob), file_info_off, spawn_groups_off


def _run_go_replay_probe(upstream: Path, dem_path: Path, work: Path) -> tuple[bool, str, dict[str, Any]]:
    rs_dir = upstream / "native" / "replay_server"
    go_bin = shutil.which("go")
    if not go_bin or not rs_dir.is_dir():
        return False, "go or native/replay_server unavailable", {}

    build_out = work / "DollyReplayServer"
    full_build = _run([go_bin, "build", "-o", str(build_out), "./cmd/DollyReplayServer"], cwd=rs_dir, timeout=60)
    if full_build.returncode == 0:
        return True, "built full DollyReplayServer binary", {"mode": "binary", "path": str(build_out)}

    # DollyReplayServer's shared memory mapping uses Windows APIs; verify header and IPC schema via Go packages on Linux.
    probe_dir = rs_dir / "_parity_probe_tmp"
    probe_dir.mkdir(parents=True, exist_ok=True)
    probe_src = probe_dir / "main.go"
    probe_src.write_text(
        'package main\n'
        'import (\n'
        '  "bytes"\n'
        '  "encoding/json"\n'
        '  "fmt"\n'
        '  "os"\n'
        '  "dolly/replay_server/internal/demofile"\n'
        '  "dolly/replay_server/internal/ipc"\n'
        ')\n'
        'func main() {\n'
        '  r, err := demofile.Open(os.Args[1])\n'
        '  if err != nil { fmt.Fprintln(os.Stderr, err); os.Exit(1) }\n'
        '  defer r.Close()\n'
        '  var buf bytes.Buffer\n'
        '  c := ipc.NewConn(&buf)\n'
        '  _ = c.WriteReply(&ipc.Reply{OK: true, Op: ipc.OpStatus, Seq: 1})\n'
        '  var rep map[string]any\n'
        '  _ = json.Unmarshal(buf.Bytes(), &rep)\n'
        '  out := map[string]any{\n'
        '    "file_info_offset": r.Header.FileInfoOffset,\n'
        '    "spawn_groups_offset": r.Header.SpawnGroupsOffset,\n'
        '    "reply_keys": rep,\n'
        '  }\n'
        '  b, _ := json.Marshal(out)\n'
        '  fmt.Println(string(b))\n'
        '}\n',
        encoding="utf-8",
    )
    try:
        proc = _run([go_bin, "run", "./_parity_probe_tmp", str(dem_path)], cwd=rs_dir, timeout=60)
    finally:
        shutil.rmtree(probe_dir, ignore_errors=True)
    if proc.returncode != 0:
        return False, f"go probe failed: {proc.stderr.decode(errors='replace').strip()}", {}
    return True, "full binary Windows-only; ran Linux Go internal/demofile+ipc probe", json.loads(proc.stdout.decode())


def check_replay_server(upstream: Path, dolly: Path, work: Path) -> list[CheckResult]:
    results: list[CheckResult] = []
    dem_path = work / "parity.dem"
    ring_path = work / "parity.ring"
    size_bytes, file_info_off, spawn_groups_off = _make_demo(dem_path)

    go_ok, go_note, go_data = _run_go_replay_probe(upstream, dem_path, work)
    bl_info = _run([str(dolly), "replay", "info", "--json", str(dem_path)])
    if bl_info.returncode != 0:
        results.append(CheckResult("Check 4", "replay:info", False, f"dolly exit {bl_info.returncode}", bl_info.stderr.decode(errors="replace").strip()))
    else:
        info = json.loads(bl_info.stdout.decode())
        diffs = []
        if not info.get("ok"):
            diffs.append(f"ok={info.get('ok')}")
        if info.get("size_bytes") != size_bytes:
            diffs.append(f"size_bytes: expect={size_bytes} bl={info.get('size_bytes')}")
        exp_fi = go_data.get("file_info_offset", file_info_off) if go_ok else file_info_off
        exp_sg = go_data.get("spawn_groups_offset", spawn_groups_off) if go_ok else spawn_groups_off
        if info.get("file_info_offset") != exp_fi:
            diffs.append(f"file_info_offset: go={exp_fi} bl={info.get('file_info_offset')}")
        if info.get("spawn_groups_offset") != exp_sg:
            diffs.append(f"spawn_groups_offset: go={exp_sg} bl={info.get('spawn_groups_offset')}")
        results.append(CheckResult("Check 4", "replay:info", not diffs, f"{'match' if not diffs else '; '.join(diffs)} ({go_note})"))

    script_lines = [
        {"op": "status", "seq": 1, "epoch": 1},
        {"op": "play", "seq": 2, "epoch": 1, "rate": 1.25},
        {"op": "seek", "seq": 3, "epoch": 1, "replay_tick": 120},
        {"op": "step", "seq": 4, "epoch": 1, "count": 5},
        {"op": "set_loop", "seq": 5, "epoch": 1, "in_tick": 10, "out_tick": 100, "enabled": True},
        {"op": "set_filter", "seq": 6, "epoch": 1, "hide_mask": 3},
        {"op": "bogus", "seq": 7, "epoch": 1},
        {"op": "close", "seq": 8, "epoch": 1},
    ]
    raw_in = ("\n".join(json.dumps(x) for x in script_lines) + "\n").encode("utf-8")
    bl_srv = _run([str(dolly), "replay", "serve", str(dem_path), str(ring_path)], input_bytes=raw_in)
    if bl_srv.returncode != 0:
        results.append(CheckResult("Check 4", "replay:serve_jsonl", False, f"dolly exit {bl_srv.returncode}", bl_srv.stderr.decode(errors="replace").strip()))
        return results

    replies = _parse_jsonl(bl_srv.stdout)
    diffs = []
    if len(replies) != len(script_lines):
        diffs.append(f"reply_count: expect={len(script_lines)} bl={len(replies)}")
    else:
        expected_ok = [True, True, True, True, True, True, False, True]
        for idx, (req, rep, exp_ok) in enumerate(zip(script_lines, replies, expected_ok)):
            if rep.get("ok") is not exp_ok:
                diffs.append(f"line {idx} ({req['op']}): ok={rep.get('ok')} expect={exp_ok}")
            for req_key in ("ok", "op", "seq"):
                if req_key not in rep:
                    diffs.append(f"line {idx} ({req['op']}): missing key {req_key}")
            if exp_ok and rep.get("seq") != req["seq"]:
                diffs.append(f"line {idx} ({req['op']}): seq={rep.get('seq')} expect={req['seq']}")
        # Compare top-level required Go ipc.Reply keys ("ok", "op", "seq").
        if go_ok and "reply_keys" in go_data:
            go_keys = set(go_data["reply_keys"].keys())
            bl_keys = set(replies[0].keys())
            missing_keys = sorted(go_keys - bl_keys)
            if missing_keys:
                diffs.append(f"missing Go ipc.Reply keys: {missing_keys}")
        if replies[1].get("playing") is not True:
            diffs.append(f"play reply playing={replies[1].get('playing')}")
        if replies[4].get("loop_enabled") is not True:
            diffs.append(f"set_loop reply loop_enabled={replies[4].get('loop_enabled')}")
        if replies[5].get("hide_mask") != 3:
            diffs.append(f"set_filter reply hide_mask={replies[5].get('hide_mask')}")
    results.append(CheckResult("Check 4", "replay:serve_jsonl", not diffs, "match" if not diffs else "; ".join(diffs)))
    return results


def _cpp_probe_portable(upstream: Path, work: Path) -> tuple[bool, str]:
    cxx = shutil.which("g++") or shutil.which("clang++")
    if not cxx:
        return False, "no C++ compiler found"
    inc = upstream / "native" / "include"
    probe = work / "abi_probe.cpp"
    probe.write_text(
        '#include <cstddef>\n'
        '#include <cstdint>\n'
        '#include <iostream>\n'
        '#include "dolly_protocol.hpp"\n'
        '#include "dolly_post_fx_wire.hpp"\n'
        '#include "dolly_optical_dof_wire.hpp"\n'
        '#include "dolly_fx_filter_wire.hpp"\n'
        '#include "dolly_media.hpp"\n'
        'int main() {\n'
        '  std::cout << "DLYPFX03 " << post_fx::kOpticsOffset << " " << sizeof(post_fx::OpticsWire) << "\\n";\n'
        '  std::cout << "DLYODOF1 " << optical_dof::kWireOffset << " " << sizeof(optical_dof::Wire) << "\\n";\n'
        '  std::cout << "DLYFXF01 " << fx_filter::kWireOffset << " " << sizeof(fx_filter::Wire) << "\\n";\n'
        '  std::cout << "DLYAOV01 " << dolly::kMediaAovOffset << " " << sizeof(dolly::MediaAovCommand) << "\\n";\n'
        '  std::cout << "MAPPING " << dolly::kMappingBytes << "\\n";\n'
        '  return 0;\n'
        '}\n',
        encoding="utf-8",
    )
    bin_path = work / "abi_probe"
    comp = _run([cxx, "-std=c++20", f"-I{inc}", str(probe), "-o", str(bin_path)], timeout=30)
    if comp.returncode != 0:
        return False, f"compile failed ({comp.stderr.decode(errors='replace').strip()[:200]})"
    run = _run([str(bin_path)], timeout=10)
    if run.returncode != 0:
        return False, f"probe run failed ({run.returncode})"
    return True, run.stdout.decode().strip()


def _parse_cpp_specs(upstream: Path) -> dict[str, tuple[int | None, int | None]]:
    inc = upstream / "native" / "include"
    def read(name: str) -> str:
        return (inc / name).read_text(encoding="utf-8")

    proto = read("dolly_protocol.hpp")
    editor = read("dolly_editor.hpp")
    media = read("dolly_media.hpp")
    pfx = read("dolly_post_fx_wire.hpp")
    odof = read("dolly_optical_dof_wire.hpp")
    fxf = read("dolly_fx_filter_wire.hpp")

    def grab(text: str, pat: str) -> int | None:
        m = re.search(pat, text)
        return int(m.group(1)) if m else None

    scn_off = grab(proto, r"static_assert\(kEditorSceneSandboxOffset\s*==\s*(\d+)")
    con_off = grab(proto, r"static_assert\(kEditorStageConstraintsOffset\s*==\s*(\d+)")
    return {
        "DLYCAM01": (0, None),
        "DLYEDIT1": (grab(editor, r"kEditorConfigOffset\s*=\s*(\d+)"), grab(editor, r"sizeof\(EditorConfig\)\s*==\s*(\d+)")),
        "DLYCON01": (con_off, grab(editor, r"kOpticsOffset\s*=\s*dolly::kEditorStageConstraintsOffset\s*\+\s*(\d+)") or grab(pfx, r"kOpticsOffset\s*=\s*dolly::kEditorStageConstraintsOffset\s*\+\s*(\d+)")),
        "DLYPFX03": (grab(pfx, r"kOpticsOffset\s*==\s*(\d+)"), grab(pfx, r"sizeof\(OpticsWire\)\s*==\s*(\d+)")),
        "DLYODOF1": (grab(odof, r"kWireOffset\s*==\s*(\d+)"), grab(odof, r"sizeof\(Wire\)\s*==\s*(\d+)")),
        "DLYAOV01": (grab(media, r"kMediaAovOffset\s*=\s*(\d+)"), grab(media, r"sizeof\(MediaAovCommand\)\s*==\s*(\d+)")),
        "DLYFXF01": (grab(fxf, r"kWireOffset\s*==\s*(\d+)"), grab(fxf, r"sizeof\(Wire\)\s*==\s*(\d+)")),
        "DLYATT01": (None, None),
        "DLYOBS01": (None, 32 if "OBJECT_STATUS_BYTES = 32" in (upstream / "dolly/editor_wire.py").read_text(encoding="utf-8") else None),
        "DLYSCN01": (scn_off, None),
        "DLYLGT01": (scn_off + 25664 if scn_off is not None else None, None),
    }


def _load_python_wire_specs(upstream: Path) -> dict[str, tuple[int | None, int | None]]:
    env = _py_env(upstream)
    script = (
        "import json\n"
        "from dolly import editor_wire, fx_filter, media_wire, native_bridge, native_effects, object_wire, optical_dof, post_fx, stage_constraints\n"
        "specs = {\n"
        "  'DLYCAM01': [0, None],\n"
        "  'DLYEDIT1': [editor_wire.CONFIG_OFFSET, editor_wire.CONFIG.size],\n"
        "  'DLYCON01': [object_wire.SCENE_CONSTRAINTS_OFFSET, stage_constraints.BLOCK_BYTES],\n"
        "  'DLYPFX03': [post_fx.OPTICS_WIRE_OFFSET, post_fx.OPTICS_WIRE.size],\n"
        "  'DLYODOF1': [optical_dof.WIRE_OFFSET, optical_dof.WIRE_STRUCT.size],\n"
        "  'DLYAOV01': [media_wire.AOV_OFFSET, media_wire.AOV_COMMAND.size],\n"
        "  'DLYFXF01': [fx_filter.WIRE_OFFSET, fx_filter.BLOCK_BYTES],\n"
        "  'DLYATT01': [None, native_effects.ATTACH_HEADER.size],\n"
        "  'DLYOBS01': [object_wire.OBJECT_STATUS_OFFSET, object_wire.OBJECT_STATUS.size],\n"
        "  'DLYSCN01': [object_wire.SCENE_SANDBOX_OFFSET, object_wire.SCENE_SANDBOX_HEADER.size + 64 * object_wire.SCENE_SANDBOX_ROW.size],\n"
        "  'DLYLGT01': [object_wire.SCENE_LIGHT_EXT_OFFSET, object_wire.SCENE_LIGHT_EXT_HEADER.size + 64 * object_wire.SCENE_LIGHT_EXT_ROW.size],\n"
        "}\n"
        "print(json.dumps(specs))\n"
    )
    proc = _run([sys.executable, "-c", script], env=env)
    if proc.returncode != 0:
        raise RuntimeError(proc.stderr.decode(errors="replace").strip())
    raw = json.loads(proc.stdout.decode())
    return {k: (v[0], v[1]) for k, v in raw.items()}


def _load_blood_wire_specs(blood_root: Path) -> dict[str, tuple[int | None, int | None]]:
    places: dict[str, tuple[int | None, int | None]] = {}
    bp_text = (blood_root / "bridge/native/session/block_places.blood").read_text(encoding="utf-8")
    for magic, off, least in re.findall(r'BlockPlace\s*\{\s*magic:\s*"([^"]+)",\s*offset:\s*(\d+),\s*least:\s*(\d+)', bp_text):
        places[magic] = (int(off), int(least))

    def const_u64(rel: str, name: str) -> int | None:
        text = (blood_root / rel).read_text(encoding="utf-8")
        m = re.search(rf"const\s+{name}\s*:\s*u64\s*=\s*(\d+)", text)
        return int(m.group(1)) if m else None

    media_rel = "bridge/publication/wire/media_wire.blood"
    obj_rel = "bridge/publication/wire/object_wire_layout.blood"
    fx_rel = "bridge/publication/fx/fx_filter.blood"
    pfx_rel = "bridge/publication/fx/post_fx.blood"
    odof_rel = "bridge/publication/fx/optical_dof.blood"

    nb_text = (blood_root / "bridge/native/session/native_bridge.blood").read_text(encoding="utf-8")
    has_cam = "DLYCAM01" in nb_text
    sr_text = (blood_root / "bridge/native/reports/scene_report.blood").read_text(encoding="utf-8")
    has_obs = "DLYOBS01" in sr_text

    return {
        "DLYCAM01": (0 if has_cam else None, None),
        "DLYEDIT1": places.get("DLYEDIT1", (None, None)),
        "DLYCON01": places.get("DLYCON01", (None, None)),
        "DLYPFX03": places.get("DLYPFX03", (const_u64(pfx_rel, "OPTICS_WIRE_OFFSET"), const_u64(pfx_rel, "OPTICS_WIRE_SIZE"))),
        "DLYODOF1": places.get("DLYODOF1", (const_u64(odof_rel, "OPTICAL_DOF_OFFSET"), const_u64(odof_rel, "OPTICAL_DOF_WIRE_SIZE"))),
        "DLYAOV01": (const_u64(media_rel, "AOV_OFFSET"), const_u64(media_rel, "AOV_COMMAND_SIZE")),
        "DLYFXF01": places.get("DLYFXF01", (const_u64(fx_rel, "FX_WIRE_OFFSET"), const_u64(fx_rel, "FX_BLOCK_BYTES"))),
        "DLYATT01": (None, const_u64("bridge/publication/wire/native_effects.blood", "ATTACH_HEADER_SIZE")),
        "DLYOBS01": (const_u64(obj_rel, "OBJECT_CONFIG_OFFSET") + 2600 if const_u64(obj_rel, "OBJECT_CONFIG_OFFSET") is not None and has_obs else None, const_u64(obj_rel, "OBJECT_STATUS_SIZE")),
        "DLYSCN01": places.get("DLYSCN01", (const_u64(obj_rel, "SCENE_SANDBOX_OFFSET"), const_u64(obj_rel, "SCENE_SANDBOX_SIZE"))),
        "DLYLGT01": places.get("DLYLGT01", (const_u64(obj_rel, "SCENE_LIGHT_EXT_OFFSET"), const_u64(obj_rel, "SCENE_LIGHT_EXT_SIZE"))),
    }


def check_wire_abi(upstream: Path, blood_root: Path, work: Path) -> list[CheckResult]:
    results: list[CheckResult] = []
    probe_ok, probe_msg = _cpp_probe_portable(upstream, work)
    cpp_specs = _parse_cpp_specs(upstream)
    if probe_ok:
        for line in probe_msg.splitlines():
            parts = line.split()
            if len(parts) == 3 and parts[0] in WIRE_MAGICS:
                cpp_specs[parts[0]] = (int(parts[1]), int(parts[2]))

    try:
        py_specs = _load_python_wire_specs(upstream)
    except RuntimeError as exc:
        return [CheckResult("Check 5", "abi:python_load", False, str(exc))]
    bl_specs = _load_blood_wire_specs(blood_root)

    for magic in WIRE_MAGICS:
        c_off, c_sz = cpp_specs.get(magic, (None, None))
        p_off, p_sz = py_specs.get(magic, (None, None))
        b_off, b_sz = bl_specs.get(magic, (None, None))
        diffs: list[str] = []
        if p_off != b_off:
            diffs.append(f"offset py={p_off} bl={b_off}")
        if c_off is not None and c_off != p_off:
            diffs.append(f"offset cpp={c_off} py={p_off}")
        if p_sz != b_sz:
            diffs.append(f"size py={p_sz} bl={b_sz}")
        if c_sz is not None and c_sz != p_sz:
            diffs.append(f"size cpp={c_sz} py={p_sz}")
        note = f"off={b_off} size={b_sz}" if not diffs else "; ".join(diffs)
        if magic == "DLYPFX03":
            note += f" (cpp_probe={'ok' if probe_ok else 'static_assert'})"
        results.append(CheckResult("Check 5", f"abi:{magic}", not diffs, note))
    return results


def _print_matrix(results: list[CheckResult]) -> None:
    headers = ("Group", "Check", "Status", "Detail")
    rows = [(r.group, r.name, "PASS" if r.passed else "FAIL", r.summary) for r in results]
    widths = [
        max(len(headers[i]), *(len(row[i]) for row in rows))
        for i in range(4)
    ]
    widths[3] = min(widths[3], 120)
    sep = "+-" + "-+-".join("-" * w for w in widths) + "-+"
    print(sep)
    print("| " + " | ".join(headers[i].ljust(widths[i]) for i in range(4)) + " |")
    print(sep)
    for row in rows:
        detail = row[3] if len(row[3]) <= widths[3] else row[3][: widths[3] - 3] + "..."
        print(f"| {row[0].ljust(widths[0])} | {row[1].ljust(widths[1])} | {row[2].ljust(widths[2])} | {detail.ljust(widths[3])} |")
    print(sep)
    passed = sum(1 for r in results if r.passed)
    failed = len(results) - passed
    print(f"Parity summary: {passed}/{len(results)} passed, {failed} failed")
    if failed:
        print("\nFull failure details:")
        for r in results:
            if not r.passed:
                print(f"- [{r.group}] {r.name}: {r.summary}")
                if r.detail:
                    print(f"  {r.detail}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Layer 1 differential parity harness for Dolly.")
    parser.add_argument("--upstream", required=True, type=Path, help="Path to upstream origin/main checkout or archive.")
    parser.add_argument("--dolly", required=True, type=Path, help="Path to built Blood dolly binary.")
    parser.add_argument("--work", required=True, type=Path, help="Scratch directory for generated shots, exports, and probes.")
    parser.add_argument("--blood-root", type=Path, default=Path(__file__).resolve().parent.parent, help="Path to Blood repository root.")
    args = parser.parse_args()

    upstream = args.upstream.resolve()
    dolly = args.dolly.resolve()
    work = args.work.resolve()
    blood_root = args.blood_root.resolve()
    work.mkdir(parents=True, exist_ok=True)

    shots = _make_shots(work / "shots")
    results: list[CheckResult] = []
    results.extend(check_shot_inspect(upstream, dolly, shots))
    results.extend(check_camera_export(upstream, dolly, shots, work))
    results.extend(check_cli_render(upstream, dolly, shots, work))
    results.extend(check_replay_server(upstream, dolly, work))
    results.extend(check_wire_abi(upstream, blood_root, work))

    _print_matrix(results)
    return 0 if all(r.passed for r in results) else 1


if __name__ == "__main__":
    raise SystemExit(main())
