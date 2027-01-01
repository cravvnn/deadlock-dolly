"""Report what a Deadlock update changed, before running the compatibility pipeline.

Reads the installed build id from ``game/citadel/steam.inf``, hashes the
reviewed modules against ``native/profiles/manifest.json`` plus the checked-in
``definitions.json`` feed, checks all native feature pins, runtime locators,
RTTI surfaces, fog volume, editing configuration modules, and depot headroom,
and reports the legacy Console-mode unlocker pin alongside Native built-in
ConVar unhide status.

Offline only: reads files, launches nothing.
"""
from __future__ import annotations

import argparse
import bisect
import json
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

from dolly import compatibility  # noqa: E402
from dolly import definitions  # noqa: E402
from dolly import launcher  # noqa: E402
from dolly import panorama_assets  # noqa: E402
from dolly import stock_provenance  # noqa: E402

STEAM_INF = "citadel/steam.inf"
CLIENT = "citadel/bin/win64/client.dll"
SERVER = "citadel/bin/win64/server.dll"
ENGINE = "bin/win64/engine2.dll"
TIER0 = "bin/win64/tier0.dll"
SCENESYSTEM = "bin/win64/scenesystem.dll"
SOUNDSYSTEM = "bin/win64/soundsystem.dll"
RESOURCESYSTEM = "bin/win64/resourcesystem.dll"
RENDERSYSTEM = "bin/win64/rendersystemdx11.dll"
FILESYSTEM_STDIO = "bin/win64/filesystem_stdio.dll"
MESHSYSTEM = "bin/win64/meshsystem.dll"
PARTICLES = "bin/win64/particles.dll"

_HEX64 = re.compile(r'"([0-9a-f]{64})"')
_CLOCK_DRIFT_NEEDLE = b"[s%5d c%5d t%6.3f] ApplyClockDrift correcting %d -> %d\n\x00"
_RIP_LEA_RE = re.compile(rb"[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]")

MAP_EDIT_VTABLE_SPECS: tuple[tuple[str, str], ...] = (
    ("CAggregateSceneObject", "kVtableAggregateObject"),
    ("CSceneObject", "kVtableSceneObject"),
    ("CSceneAnimatableObject", "kVtableAnimatableObject"),
    ("CClutterSceneObject", "kVtableClutterObject"),
    ("CInstancedMeshSceneObject", "kVtableInstancedMeshObject"),
    ("CMeshBuilderSceneObject", "kVtableMeshBuilderObject"),
    ("CSceneBarnLightObject", "kVtableBarnLightObject"),
    ("CSceneLightProbeVolumeObject", "kVtableLightProbeVolumeObject"),
    ("CSceneFarfieldProbeVolumeObject", "kVtableFarfieldProbeVolumeObject"),
    ("CSceneLightObject", "kVtableLightObject"),
)
MAP_EDIT_LIGHTING_CVARS: tuple[str, ...] = (
    "sc_disable_baked_lighting",
    "lb_enable_stationary_lights",
    "lb_enable_sunlight",
)

_GAMEPLAY_WEIGHT_PROLOGUE = bytes.fromhex("48895c2408574883ec40488bd933c9e8")
_GAMEPLAY_SCREEN_KEY_CALL = bytes.fromhex("baaab8dd66e8")
_LIGHT_NORMALIZE_PROLOGUE = bytes.fromhex("488bc4555657488d6c24904881ec70010000f30f104124")
_DROP_UPDATE_PROLOGUE = bytes.fromhex("488bc45355565741574881eca0000000f6829000000002")
_DROP_DESTROY_PROLOGUE = bytes.fromhex("40534883ec20488b01488bd94885c0746283b8f800000000")
_FOLLOW_TARGET_HELPER_PATTERN = bytes.fromhex("83f9ff0f44ca4863c14d8b04c04d85c074")


def read_steam_inf(game_dir: Path) -> dict[str, str]:
    info: dict[str, str] = {}
    path = game_dir / STEAM_INF
    if path.is_file():
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            if "=" in line:
                key, _, value = line.partition("=")
                info[key.strip()] = value.strip()
    return info


def resolve_game_dir(selected: Path) -> tuple[Path, Path]:
    selected = Path(selected)
    try:
        paths = launcher.validate_game(selected)
    except launcher.LaunchError:
        if selected.name.lower() == "game" or (selected / STEAM_INF).is_file():
            return selected.parent, selected
        if selected.name.lower() == "win64":
            return selected.parents[2], selected.parents[1]
        return selected, selected / "game"
    return paths.root, paths.game_dir


def editing_server_pin(root: Path = ROOT) -> str | None:
    try:
        profile = json.loads((root / "assets" / "editing" / "profile.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    pin = profile.get("unlocker_server_sha256")
    return pin if isinstance(pin, str) else None


def published_definitions() -> tuple[definitions.Definitions | None, str]:
    try:
        return definitions.load(ROOT / definitions.DEFINITIONS_PATH), ""
    except definitions.DefinitionsError as error:
        return None, str(error)


def raw_definitions_document(root: Path = ROOT) -> dict | None:
    path = root / definitions.DEFINITIONS_PATH
    if not path.is_file():
        return None
    try:
        doc = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    return doc if isinstance(doc, dict) else None


def _strip_cpp_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def _cpp_hashes(path: Path, *, block_pattern: str | None = None) -> set[str]:
    if not path.is_file():
        return set()
    cleaned = _strip_cpp_comments(path.read_text(encoding="utf-8", errors="replace"))
    if block_pattern is not None:
        match = re.search(block_pattern, cleaned, flags=re.S)
        if not match:
            return set()
        cleaned = match.group(0)
    return set(_HEX64.findall(cleaned))


def _parse_pe_sections(data: bytes) -> dict[str, tuple[int, int, int, int]]:
    if len(data) < 0x40 or data[:2] != b"MZ":
        raise ValueError("not a PE image")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if pe + 24 > len(data) or data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("invalid PE header")
    n_sec = struct.unpack_from("<H", data, pe + 6)[0]
    opt_sz = struct.unpack_from("<H", data, pe + 20)[0]
    sec_off = pe + 24 + opt_sz
    secs: dict[str, tuple[int, int, int, int]] = {}
    for i in range(n_sec):
        o = sec_off + i * 40
        if o + 40 > len(data):
            break
        name = data[o:o + 8].rstrip(b"\0").decode("ascii", errors="replace")
        vsz, va, rsz, rptr = struct.unpack_from("<IIII", data, o + 8)
        secs[name] = (va, vsz, rptr, rsz)
    return secs


def _va_to_raw(secs: dict[str, tuple[int, int, int, int]], rva: int) -> int | None:
    for sva, vsz, rptr, rsz in secs.values():
        if sva <= rva < sva + max(vsz, rsz):
            return rptr + (rva - sva)
    return None


class _PEView:
    """Lightweight stdlib-only PE64 reader for offline RTTI, .pdata, and byte checks."""

    def __init__(self, data: bytes):
        self.data = data
        if len(data) < 0x40 or data[:2] != b"MZ":
            raise ValueError("not a PE image")
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        if pe + 24 > len(data) or data[pe:pe + 4] != b"PE\0\0":
            raise ValueError("invalid PE header")
        self.timestamp = struct.unpack_from("<I", data, pe + 8)[0]
        opt_off = pe + 24
        opt_sz = struct.unpack_from("<H", data, pe + 20)[0]
        if opt_off + 64 > len(data):
            raise ValueError("truncated optional header")
        magic = struct.unpack_from("<H", data, opt_off)[0]
        if magic != 0x20B:
            raise ValueError("not a PE32+ (x64) image")
        self.image_base = struct.unpack_from("<Q", data, opt_off + 24)[0]
        self.image_size = struct.unpack_from("<I", data, opt_off + 56)[0]
        self.secs = _parse_pe_sections(data)
        self._pdata_entries: list[tuple[int, int, int]] | None = None
        self._pdata_begins: list[int] | None = None

    def rva_to_raw(self, rva: int) -> int | None:
        raw = _va_to_raw(self.secs, rva)
        if raw is None or raw < 0 or raw >= len(self.data):
            return None
        return raw

    def read(self, rva: int, size: int) -> bytes | None:
        raw = self.rva_to_raw(rva)
        if raw is None or raw + size > len(self.data):
            return None
        return self.data[raw:raw + size]

    def section_bytes(self, name: str) -> tuple[int, bytes] | None:
        entry = self.secs.get(name)
        if entry is None:
            return None
        va, _vsz, rptr, rsz = entry
        return va, self.data[rptr:rptr + rsz]

    def find_all_in_section(self, name: str, needle: bytes) -> list[int]:
        sec = self.section_bytes(name)
        if sec is None:
            return []
        va, buf = sec
        hits: list[int] = []
        pos = 0
        while True:
            idx = buf.find(needle, pos)
            if idx < 0:
                return hits
            hits.append(va + idx)
            pos = idx + 1

    def locate_rtti_vtable(self, class_name: str, *, offset: int = 0) -> int | None:
        needle = f".?AV{class_name}@@\x00".encode("ascii")
        name_rvas: list[int] = []
        for sname in (".data", ".rdata"):
            name_rvas.extend(self.find_all_in_section(sname, needle))
        if not name_rvas:
            return None
        vtables: set[int] = set()
        for name_rva in name_rvas:
            td_rva = name_rva - 0x10
            td_packed = struct.pack("<I", td_rva)
            for sname in (".rdata", ".data"):
                for hit_rva in self.find_all_in_section(sname, td_packed):
                    col_rva = hit_rva - 0xC
                    if col_rva < 0:
                        continue
                    col_bytes = self.read(col_rva, 16)
                    if not col_bytes:
                        continue
                    sig, col_off, cd_off, desc = struct.unpack_from("<IIII", col_bytes, 0)
                    if sig != 1 or col_off != offset or cd_off != 0 or desc != td_rva:
                        continue
                    col_va = struct.pack("<Q", self.image_base + col_rva)
                    for vt_sec in (".rdata", ".data"):
                        for ptr_rva in self.find_all_in_section(vt_sec, col_va):
                            vtables.add(ptr_rva + 8)
        return next(iter(vtables)) if len(vtables) == 1 else None

    def _unwind_root(self, b: int, e: int, u: int) -> tuple[int, int, int] | None:
        for _ in range(16):
            u_raw = self.rva_to_raw(u)
            if u_raw is None or u_raw + 4 > len(self.data):
                return None
            ver_flags, _prolog, count_codes, _ = struct.unpack_from("<BBBB", self.data, u_raw)
            if not ((ver_flags >> 3) & 4):
                return (b, e, u)
            codes_padded = (count_codes + 1) & ~1
            chain_raw = u_raw + 4 + 2 * codes_padded
            if chain_raw + 12 > len(self.data):
                return None
            b, e, u = struct.unpack_from("<III", self.data, chain_raw)
        return None

    def pdata_bounds(self, rva: int) -> tuple[int, int] | None:
        if self._pdata_entries is None:
            sec = self.section_bytes(".pdata")
            if sec is None:
                self._pdata_entries, self._pdata_begins = [], []
            else:
                _va, raw = sec
                usable = len(raw) - (len(raw) % 12)
                entries = sorted(
                    ((b, e, u) for b, e, u in struct.iter_unpack("<III", raw[:usable]) if b and e > b),
                    key=lambda item: item[0],
                )
                self._pdata_entries = entries
                self._pdata_begins = [b for b, _e, _u in entries]
        entries = self._pdata_entries
        begins = self._pdata_begins or []
        idx = bisect.bisect_right(begins, rva) - 1
        if idx < 0:
            return None
        b, e, u = entries[idx]
        if not (b <= rva < e):
            return None
        root = self._unwind_root(b, e, u)
        if root is None:
            return (b, e)
        fn_start, fn_end = root[0], e
        for nb, ne, nu in entries[idx + 1:]:
            if nb != fn_end or self._unwind_root(nb, ne, nu) != root:
                break
            fn_end = ne
        if fn_start < b:
            root_idx = bisect.bisect_left(begins, fn_start)
            if root_idx < len(entries):
                fn_end = max(fn_end, entries[root_idx][1])
                for nb, ne, nu in entries[root_idx + 1:]:
                    if nb > fn_end:
                        break
                    if self._unwind_root(nb, ne, nu) == root:
                        fn_end = max(fn_end, ne)
        return (fn_start, fn_end)


def _proof_matches_pe(data: bytes, secs: dict[str, tuple[int, int, int, int]], proof: dict) -> bool:
    try:
        fn_rva = int(str(proof["read_header_fn"]), 0)
        offset = int(str(proof["offset"]), 0)
        expected = bytes.fromhex(str(proof["bytes"]))
    except (KeyError, ValueError, TypeError):
        return False
    raw = _va_to_raw(secs, fn_rva + offset)
    if raw is None or raw + len(expected) > len(data):
        return False
    return data[raw:raw + len(expected)] == expected


def check_replay_stream(engine_path: Path, root: Path = ROOT) -> tuple[str, str]:
    if not engine_path.is_file():
        return "n/a", ""
    digest = compatibility.hash_file(engine_path)
    data = engine_path.read_bytes()
    try:
        secs = _parse_pe_sections(data)
    except ValueError as exc:
        return "ERROR", f"  <- {exc}"

    profiles_dir = root / "native" / "profiles"
    reviewed: dict[str, tuple[str, dict]] = {}
    latest_proof: tuple[str, dict] | None = None
    for path in sorted(profiles_dir.glob("*.json")):
        if path.name == "manifest.json":
            continue
        try:
            doc = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        engine = doc.get("engine")
        if not isinstance(engine, dict) or not isinstance(engine.get("replay_stream"), dict):
            continue
        sha = engine.get("sha256")
        block = engine["replay_stream"]
        if isinstance(sha, str) and len(sha) == 64:
            reviewed[sha] = (path.name, block)
            if isinstance(block.get("proof"), dict):
                latest_proof = (path.name, block["proof"])

    generated_hashes = _cpp_hashes(root / "native" / "include" / "dolly_replay_stream_generated.hpp")
    if digest in reviewed:
        prof_name, block = reviewed[digest]
        proof = block.get("proof")
        if not isinstance(proof, dict) or not _proof_matches_pe(data, secs, proof):
            return "ERROR", f"  <- read_header_fn proof mismatch vs {prof_name}"
        if digest not in generated_hashes:
            return "STALE", f"  <- run tools/generate_compatibility.py ({prof_name} missing in generated header)"
        return "ok", f"  ({prof_name}, proof verified)"

    hint = ""
    if latest_proof is not None:
        pname, proof = latest_proof
        if _proof_matches_pe(data, secs, proof):
            hint = f"; {pname} proof bytes still match"
        else:
            hint = f"; {pname} proof bytes changed"
    return "STALE", f"  <- no reviewed engine.replay_stream profile for {digest[:16]}{hint}"


def check_clock_drift_pattern(engine_path: Path) -> tuple[str, str]:
    if not engine_path.is_file():
        return "n/a", ""
    data = engine_path.read_bytes()
    try:
        secs = _parse_pe_sections(data)
    except ValueError as exc:
        return "ERROR", f"  <- {exc}"
    if ".rdata" not in secs or ".text" not in secs or ".pdata" not in secs:
        return "ERROR", "  <- missing .rdata/.text/.pdata section"

    r_va, _r_vsz, r_ptr, r_rsz = secs[".rdata"]
    rdata = data[r_ptr:r_ptr + r_rsz]
    idx = rdata.find(_CLOCK_DRIFT_NEEDLE)
    if idx < 0 or rdata.find(_CLOCK_DRIFT_NEEDLE, idx + 1) >= 0:
        return "ERROR", "  <- ApplyClockDrift log string not uniquely found"
    str_va = r_va + idx

    t_va, _t_vsz, t_ptr, t_rsz = secs[".text"]
    text = data[t_ptr:t_ptr + t_rsz]
    xrefs = []
    for m in _RIP_LEA_RE.finditer(text):
        i = m.start()
        if i + 7 <= len(text):
            disp = struct.unpack_from("<i", text, i + 3)[0]
            if (t_va + i + 7 + disp) == str_va:
                xrefs.append(t_va + i)
    if len(xrefs) != 1:
        return "ERROR", f"  <- expected 1 ApplyClockDrift LEA xref, found {len(xrefs)}"
    xref = xrefs[0]

    def unwind_root(b: int, e: int, u: int):
        for _ in range(16):
            u_raw = _va_to_raw(secs, u)
            if u_raw is None or u_raw + 4 > len(data):
                return None
            ver_flags, _prolog, count_codes, _ = struct.unpack_from("<BBBB", data, u_raw)
            if not ((ver_flags >> 3) & 4):
                return (b, e, u)
            codes_padded = (count_codes + 1) & ~1
            chain_raw = u_raw + 4 + 2 * codes_padded
            if chain_raw + 12 > len(data):
                return None
            b, e, u = struct.unpack_from("<III", data, chain_raw)
        return None

    _p_va, _p_vsz, p_ptr, p_rsz = secs[".pdata"]
    entries = [struct.unpack_from("<III", data, o) for o in range(p_ptr, p_ptr + p_rsz - 11, 12)]
    hit = next((i for i, (b, e, _u) in enumerate(entries) if b <= xref < e), None)
    if hit is None:
        return "ERROR", "  <- ApplyClockDrift xref not in .pdata"
    root = unwind_root(*entries[hit])
    if root is None:
        return "ERROR", "  <- chained .pdata unwind failed"
    fn_start, fn_end = root[0], entries[hit][1]
    for b, e, u in entries[hit + 1:]:
        if b != fn_end or unwind_root(b, e, u) != root:
            break
        fn_end = e

    body_raw = _va_to_raw(secs, fn_start)
    if body_raw is None or body_raw + (fn_end - fn_start) > len(data):
        return "ERROR", "  <- ApplyClockDrift body out of bounds"
    body = data[body_raw:body_raw + (fn_end - fn_start)]
    xref_off = xref - fn_start

    srv_pro = next((struct.unpack_from("<I", body, i + 3)[0]
                    for i in range(max(0, xref_off - 6))
                    if body[i:i + 3] == b"\x44\x8b\xb1"), None)
    srv_log = None
    for i in range(max(0, xref_off - 32), max(0, xref_off - 6)):
        if body[i:i + 3] == b"\x44\x8b\x8b":
            srv_log = struct.unpack_from("<I", body, i + 3)[0]
    if not srv_pro or srv_pro != srv_log:
        return "ERROR", "  <- ApplyClockDrift server_tick pattern mismatch"

    force_off = None
    for i in range(max(0, xref_off - 6)):
        if body[i] == 0x83 and body[i + 1] == 0xBB and body[i + 6] == 0x00:
            cand = struct.unpack_from("<I", body, i + 2)[0]
            lim = min(i + 40, xref_off)
            for j in range(i + 7, max(i + 7, lim - 9)):
                if body[j] == 0xC7 and body[j + 1] == 0x83:
                    c2, v2 = struct.unpack_from("<II", body, j + 2)
                    if c2 == cand and v2 == 0:
                        if force_off is not None and force_off != cand:
                            return "ERROR", "  <- ApplyClockDrift ambiguous force_slam offset"
                        force_off = cand
                        break
    if not force_off:
        return "ERROR", "  <- ApplyClockDrift force_slam pattern mismatch"

    clamp_off = None
    for i in range(xref_off, max(xref_off, len(body) - 13)):
        if body[i:i + 2] == b"\x39\xbb" and body[i + 6:i + 10] == b"\x7e\x06\x89\xbb":
            a = struct.unpack_from("<I", body, i + 2)[0]
            b = struct.unpack_from("<I", body, i + 10)[0]
            if a and a == b:
                if clamp_off is not None and clamp_off != a:
                    return "ERROR", "  <- ApplyClockDrift ambiguous clamp offset"
                clamp_off = a
    if not clamp_off:
        return "ERROR", "  <- ApplyClockDrift epilogue clamp pattern mismatch"

    return "ok", f"  (fn=0x{fn_start:x} srv=0x{srv_pro:x} slam=0x{force_off:x} clamp=0x{clamp_off:x})"


# ---------------------------------------------------------------------------
# Wave 2 blind-spot offline checks (1 through 14)
# ---------------------------------------------------------------------------

def _drop_update_offsets_sane(body: bytes) -> bool:
    if len(body) < 0x450:
        return False
    for disp in (0xF0, 0xFC, 0x108):
        if struct.pack("<I", disp) not in body[:0x450]:
            return False
    h_pack, d_pack = struct.pack("<I", 0x12C), struct.pack("<I", 0x130)
    pos = 0
    while True:
        idx = body.find(h_pack, pos, 0x450)
        if idx < 0:
            return False
        if d_pack in body[max(0, idx - 32):min(0x450, idx + 48)]:
            return True
        pos = idx + 1


def _locate_gameplay_effects_offline(pe: _PEView) -> dict[str, int] | None:
    text_sec = pe.section_bytes(".text")
    data_sec = pe.section_bytes(".data")
    if text_sec is None or data_sec is None:
        return None
    tva, text = text_sec
    pp_vt = pe.locate_rtti_vtable("CCitadelPostProcessingController")
    if pp_vt is None:
        return None
    ctrl_hits = pe.find_all_in_section(".data", struct.pack("<Q", pe.image_base + pp_vt))
    if len(ctrl_hits) != 1:
        return None
    controller_rva = ctrl_hits[0]

    scr_hits = pe.find_all_in_section(".text", _GAMEPLAY_SCREEN_KEY_CALL)
    if len(scr_hits) != 1:
        return None
    scr = scr_hits[0]
    screen_caller = scr + 10
    option_rva = screen_caller + struct.unpack_from("<i", text, scr - tva + 6)[0]
    opt_head = pe.read(option_rva, 16)
    if (not opt_head or opt_head[:7] != bytes.fromhex("660f6eca4c8d1d")
            or opt_head[11:16] != bytes.fromhex("660f70c900")):
        return None

    wt_hits = pe.find_all_in_section(".text", _GAMEPLAY_WEIGHT_PROLOGUE)
    if len(wt_hits) != 1:
        return None
    weight_rva = wt_hits[0]

    # Direct callers of weight_rva; disambiguate by post-call `movss [rsp+...], xmm0` (f3 0f 11 44 24)
    callers: list[int] = []
    pos = 0
    while True:
        idx = text.find(b"\xe8", pos)
        if idx < 0 or idx + 5 > len(text):
            break
        rel = struct.unpack_from("<i", text, idx + 1)[0]
        if tva + idx + 5 + rel == weight_rva:
            post = text[idx + 5:idx + 29]
            if b"\xf3\x0f\x11\x44\x24" in post:
                callers.append(tva + idx + 5)
        pos = idx + 1
    if len(callers) != 1:
        return None
    return {
        "controller": controller_rva,
        "weight": weight_rva,
        "weight_caller": callers[0],
        "option": option_rva,
        "screen_caller": screen_caller,
    }


def _locate_client_normalizers_offline(pe: _PEView) -> dict[str, int] | None:
    ln_hits = pe.find_all_in_section(".text", _LIGHT_NORMALIZE_PROLOGUE)
    du_hits = pe.find_all_in_section(".text", _DROP_UPDATE_PROLOGUE)
    dd_hits = pe.find_all_in_section(".text", _DROP_DESTROY_PROLOGUE)
    if len(ln_hits) != 1 or len(du_hits) != 1 or len(dd_hits) != 1:
        return None
    du_body = pe.read(du_hits[0], 0x450)
    if not du_body or not _drop_update_offsets_sane(du_body):
        return None
    return {
        "light_normalize": ln_hits[0],
        "drop_update": du_hits[0],
        "drop_destroy": dd_hits[0],
    }


def check_map_edit_runtime(scene_path: Path, root: Path = ROOT, *, pe: _PEView | None = None) -> tuple[str, str]:
    """Blind spot #1: scenesystem.dll 10 Map Edit RTTI vtables + 3 lighting ConVar strings."""
    if not scene_path.is_file():
        return "n/a", ""
    try:
        view = pe if pe is not None else _PEView(scene_path.read_bytes())
    except ValueError as exc:
        return "ERROR", f"  <- {exc}"

    hpp = root / "native" / "include" / "dolly_map_edit_runtime.hpp"
    expected_rvas: dict[str, int] = {}
    has_dynamic_rtti = False
    if hpp.is_file():
        cleaned = _strip_cpp_comments(hpp.read_text(encoding="utf-8", errors="replace"))
        has_dynamic_rtti = "set_cvar_resolver" in cleaned
        for _cls, const_name in MAP_EDIT_VTABLE_SPECS:
            m = re.search(rf"\b{const_name}\s*=\s*(0x[0-9a-fA-F]+)", cleaned)
            if m:
                expected_rvas[const_name] = int(m.group(1), 16)

    missing_rtti: list[str] = []
    shifted: list[str] = []
    for cls, const_name in MAP_EDIT_VTABLE_SPECS:
        rva = view.locate_rtti_vtable(cls)
        if rva is None:
            missing_rtti.append(cls)
        elif const_name in expected_rvas and rva != expected_rvas[const_name]:
            shifted.append(f"{cls}(0x{expected_rvas[const_name]:x}->0x{rva:x})")

    rdata_sec = view.section_bytes(".rdata")
    if rdata_sec is None:
        return "ERROR", "  <- scenesystem.dll missing .rdata"
    _rva_s, rdata = rdata_sec
    missing_cvars = [
        name for name in MAP_EDIT_LIGHTING_CVARS
        if (b"\x00" + name.encode("ascii") + b"\x00") not in rdata
    ]

    if missing_rtti:
        return "ERROR", f"  <- missing Map Edit RTTI vtable(s): {', '.join(missing_rtti[:4])}"
    if missing_cvars:
        return "ERROR", f"  <- missing lighting ConVar string(s): {', '.join(missing_cvars)}"
    if shifted:
        if has_dynamic_rtti:
            return "ok (runtime locator)", (
                f"  (10/10 RTTI vtables + 3/3 lighting cvars resolved; "
                f"{len(shifted)}/10 shifted vs static fallback)"
            )
        return "STALE", (
            f"  <- {len(shifted)}/10 Map Edit vtable(s) shifted vs dolly_map_edit_runtime.hpp: "
            + ", ".join(shifted[:3])
        )
    return "ok", "  (10/10 RTTI vtables + 3/3 lighting cvars verified)"


def check_scene_sandbox_scenesystem(
    scene_path: Path, root: Path = ROOT, *, pe: _PEView | None = None
) -> tuple[str, str]:
    """Blind spot #2a: scenesystem.dll kSceneLayouts + RTTI + flex producer bytes."""
    if not scene_path.is_file():
        return "n/a", ""
    try:
        view = pe if pe is not None else _PEView(scene_path.read_bytes())
    except ValueError as exc:
        return "ERROR", f"  <- {exc}"

    cpp_path = root / "native" / "src" / "dolly_scene_sandbox_runtime_win.cpp"
    if not cpp_path.is_file():
        return "ERROR", "  <- missing dolly_scene_sandbox_runtime_win.cpp"
    cleaned = _strip_cpp_comments(cpp_path.read_text(encoding="utf-8", errors="replace"))

    m_sz = re.search(r"kSceneImageSize\s*=\s*(0x[0-9a-fA-F]+)", cleaned)
    m_sw = re.search(r"kSceneWorldVtable\s*=\s*(0x[0-9a-fA-F]+)", cleaned)
    m_bn = re.search(r"kSceneBarnVtable\s*=\s*(0x[0-9a-fA-F]+)", cleaned)
    m_lay = re.search(r"kSceneLayouts\[\]\s*=\s*\{(.*?)\n\};", cleaned, flags=re.S)
    if not (m_sz and m_sw and m_bn and m_lay):
        return "ERROR", "  <- could not parse kSceneLayouts constants"

    exp_sz = int(m_sz.group(1), 16)
    exp_sw = int(m_sw.group(1), 16)
    exp_bn = int(m_bn.group(1), 16)

    if view.image_size != exp_sz:
        return "STALE", f"  <- SizeOfImage 0x{view.image_size:x} != kSceneImageSize 0x{exp_sz:x}"

    sys_vt = view.locate_rtti_vtable("CSceneSystem")
    world_vt = view.locate_rtti_vtable("CSceneWorld")
    barn_vt = view.locate_rtti_vtable("CSceneBarnLightObject")
    if sys_vt is None or world_vt is None or barn_vt is None:
        return "ERROR", "  <- missing CSceneSystem/CSceneWorld/CSceneBarnLightObject RTTI"
    if world_vt != exp_sw or barn_vt != exp_bn:
        return "STALE", f"  <- vtable shift (world=0x{world_vt:x}, barn=0x{barn_vt:x})"

    # Parse kSceneLayouts rows: {singleton, vtable, ... flex_producer, flex_fetch1, morph_set_count}
    row_re = re.compile(
        r"\{\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+)\s*,.*?,\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+)\s*\}",
        re.S,
    )
    morph_bytes = bytes.fromhex("488b81880100004885c07501c38b4020c3")
    for row_m in row_re.finditer(m_lay.group(1)):
        row_vt = int(row_m.group(2), 16)
        row_morph = int(row_m.group(5), 16)
        if row_vt == sys_vt and view.read(row_morph, len(morph_bytes)) == morph_bytes:
            return "ok", f"  (kSceneLayouts match, CSceneSystem=0x{sys_vt:x}, morph=0x{row_morph:x})"
    return "STALE", f"  <- no kSceneLayouts row matches scenesystem.dll (CSceneSystem=0x{sys_vt:x})"


def check_scene_sandbox_resourcesystem(res_path: Path, root: Path = ROOT) -> tuple[str, str]:
    """Blind spot #2b: resourcesystem.dll kResourceImageSize + CResourceSystem RTTI."""
    if not res_path.is_file():
        return "n/a", ""
    try:
        view = _PEView(res_path.read_bytes())
    except ValueError as exc:
        return "ERROR", f"  <- {exc}"

    cpp_path = root / "native" / "src" / "dolly_scene_sandbox_runtime_win.cpp"
    if not cpp_path.is_file():
        return "ERROR", "  <- missing dolly_scene_sandbox_runtime_win.cpp"
    cleaned = _strip_cpp_comments(cpp_path.read_text(encoding="utf-8", errors="replace"))
    m_sz = re.search(r"kResourceImageSize\s*=\s*(0x[0-9a-fA-F]+)", cleaned)
    m_vt = re.search(r"kResourceVtable\s*=\s*(0x[0-9a-fA-F]+)", cleaned)
    if not (m_sz and m_vt):
        return "ERROR", "  <- could not parse kResourceImageSize/kResourceVtable"
    exp_sz = int(m_sz.group(1), 16)
    exp_vt = int(m_vt.group(1), 16)

    vt = view.locate_rtti_vtable("CResourceSystem")
    if vt is None:
        return "ERROR", "  <- CResourceSystem RTTI not found"
    if view.image_size != exp_sz or vt != exp_vt:
        return "STALE", (
            f"  <- SizeOfImage=0x{view.image_size:x} (exp 0x{exp_sz:x}), "
            f"CResourceSystem=0x{vt:x} (exp 0x{exp_vt:x})"
        )
    return "ok", f"  (SizeOfImage=0x{view.image_size:x}, CResourceSystem=0x{vt:x})"


def _bridge_sound_engine_pairs(bridge_path: Path) -> set[tuple[str, str]]:
    """Parse (engine2_sha256, soundsystem_sha256) pairs from bridge_win.cpp install_movie_audio."""
    if not bridge_path.is_file():
        return set()
    cleaned = _strip_cpp_comments(bridge_path.read_text(encoding="utf-8", errors="replace"))
    consts: dict[str, str] = {}
    for m in re.finditer(r'constexpr\s+char\s+(\w+)\[\]\s*=\s*"([0-9a-f]{64})"', cleaned):
        consts[m.group(1)] = m.group(2)
    pairs: set[tuple[str, str]] = set()
    pair_re = re.compile(
        r"module_matches\(\s*engine\s*,\s*(\w+|\"[0-9a-f]{64}\")\s*,[^)]+\)\s*&&\s*"
        r"module_matches\(\s*sound_module\s*,\s*(\w+|\"[0-9a-f]{64}\")\s*,[^)]+\)",
        re.S,
    )
    for m in pair_re.finditer(cleaned):
        e_tok, s_tok = m.group(1), m.group(2)
        e_hash = e_tok.strip('"') if e_tok.startswith('"') else consts.get(e_tok)
        s_hash = s_tok.strip('"') if s_tok.startswith('"') else consts.get(s_tok)
        if e_hash and s_hash:
            pairs.add((e_hash, s_hash))
    return pairs


def _runtime_profiles_from_raw(raw_defs: dict | None) -> list[dict]:
    if not isinstance(raw_defs, dict):
        return []
    rt = raw_defs.get("runtime")
    if not isinstance(rt, dict):
        return []
    profiles = rt.get("profiles")
    return [p for p in profiles if isinstance(p, dict)] if isinstance(profiles, list) else []


def _parse_int_or_hex(val) -> int | None:
    if type(val) is int:
        return val
    if isinstance(val, str) and val.lower().startswith("0x"):
        try:
            return int(val, 16)
        except ValueError:
            return None
    return None


def _verify_runtime_profile_pe_bytes(
    prof: dict, client_pe: _PEView | None
) -> str | None:
    """Return an error string if any byte/call proof in ``prof`` fails against ``client_pe``."""
    if client_pe is None:
        return None
    ar = prof.get("attach_runtime")
    if isinstance(ar, dict) and "initializer" in ar and "initializer_bytes" in ar:
        init_rva = _parse_int_or_hex(ar["initializer"])
        try:
            expected = bytes.fromhex(str(ar["initializer_bytes"]))
        except ValueError:
            return "attach_runtime.initializer_bytes is invalid hex"
        if init_rva is None or client_pe.read(init_rva, len(expected)) != expected:
            return f"attach_runtime.initializer bytes mismatch at {ar['initializer']}"
    rc = prof.get("replay_camera")
    if isinstance(rc, dict):
        if "minimap_update" in rc and "minimap_update_prefix" in rc:
            u_rva = _parse_int_or_hex(rc["minimap_update"])
            try:
                u_exp = bytes.fromhex(str(rc["minimap_update_prefix"]))
            except ValueError:
                return "replay_camera.minimap_update_prefix is invalid hex"
            if u_rva is None or client_pe.read(u_rva, len(u_exp)) != u_exp:
                return f"replay_camera.minimap_update_prefix mismatch at {rc['minimap_update']}"
        if "minimap_range_read" in rc and "minimap_range_read_bytes" in rc:
            r_rva = _parse_int_or_hex(rc["minimap_range_read"])
            try:
                r_exp = bytes.fromhex(str(rc["minimap_range_read_bytes"]))
            except ValueError:
                return "replay_camera.minimap_range_read_bytes is invalid hex"
            if r_rva is None or client_pe.read(r_rva, len(r_exp)) != r_exp:
                return f"replay_camera.minimap_range_read_bytes mismatch at {rc['minimap_range_read']}"
    return None


def check_runtime_generated(
    game_dir: Path,
    root: Path = ROOT,
    *,
    raw_defs: dict | None = None,
    client_pe: _PEView | None = None,
) -> tuple[str, str]:
    """Blind spot #4: dolly_runtime_generated.hpp (all 5 groups) OR definitions.json runtime.profiles."""
    client_path = game_dir / CLIENT
    if not client_path.is_file():
        return "n/a", ""
    client_hash = compatibility.hash_file(client_path)
    res_path = game_dir / RESOURCESYSTEM
    ren_path = game_dir / RENDERSYSTEM
    t0_path = game_dir / TIER0
    res_hash = compatibility.hash_file(res_path) if res_path.is_file() else None
    ren_hash = compatibility.hash_file(ren_path) if ren_path.is_file() else None
    t0_hash = compatibility.hash_file(t0_path) if t0_path.is_file() else None

    hpp = root / "native" / "include" / "dolly_runtime_generated.hpp"
    missing_groups: list[str] = []
    if hpp.is_file():
        cleaned = _strip_cpp_comments(hpp.read_text(encoding="utf-8", errors="replace"))

        def _extract_ns(ns: str) -> str | None:
            m = re.search(rf"\bnamespace\s+{ns}\s*\{{", cleaned)
            if not m:
                return None
            depth = 1
            pos = m.end()
            while pos < len(cleaned) and depth > 0:
                ch = cleaned[pos]
                if ch == "{":
                    depth += 1
                elif ch == "}":
                    depth -= 1
                pos += 1
            return cleaned[m.end():pos - 1] if depth == 0 else None

        def ns_hash(ns: str, const: str) -> str | None:
            body = _extract_ns(ns)
            if body is None:
                return None
            hm = re.search(rf'{const}\[\]\s*=\s*"([0-9a-f]{{64}})"', body)
            return hm.group(1) if hm else None

        if ns_hash("Preload", "CLIENT_SHA256") != client_hash:
            missing_groups.append("Preload(client)")
        if res_hash is not None and ns_hash("Preload", "RESOURCE_SHA256") != res_hash:
            missing_groups.append("Preload(resource)")
        if ren_hash is not None and ns_hash("Preload", "RESOURCE_RENDERER_SHA256") != ren_hash:
            missing_groups.append("Preload(renderer)")
        if ns_hash("ReplayCamera", "CLIENT_SHA256") != client_hash:
            missing_groups.append("ReplayCamera")
        if t0_hash is not None and ns_hash("FollowCapabilities", "TIER0_SHA256") != t0_hash:
            missing_groups.append("FollowCapabilities(tier0)")
        if ns_hash("AttachRuntime", "CLIENT_SHA256") != client_hash:
            missing_groups.append("AttachRuntime")
        ft_py = root / "dolly" / "follow_target.py"
        if ft_py.is_file():
            ft_m = re.search(r"REVIEWED_CLIENT_SHA256\s*=\s*['\"]([0-9a-f]{64})['\"]",
                             ft_py.read_text(encoding="utf-8", errors="replace"))
            if not ft_m or ft_m.group(1) != client_hash:
                missing_groups.append("FollowTarget")
    else:
        missing_groups.append("dolly_runtime_generated.hpp missing")

    if not missing_groups:
        return "ok", "  (Preload/ReplayCamera/FollowCapabilities/FollowTarget/AttachRuntime)"

    # Fallback: check definitions.json ABI 5 runtime.profiles
    for prof in _runtime_profiles_from_raw(raw_defs):
        if prof.get("client_sha256") != client_hash:
            continue
        req = ("preload", "replay_camera", "follow_target", "attach_runtime", "follow_capabilities")
        if all(isinstance(prof.get(k), dict) for k in req):
            pl = prof["preload"]
            fc = prof["follow_capabilities"]
            res_ok = res_hash is None or pl.get("resource_sha256") in (None, res_hash)
            ren_ok = ren_hash is None or pl.get("resource_renderer_sha256") in (None, ren_hash)
            t0_ok = t0_hash is None or fc.get("tier0_sha256") in (None, t0_hash)
            if res_ok and ren_ok and t0_ok:
                pe_err = _verify_runtime_profile_pe_bytes(prof, client_pe)
                if pe_err is not None:
                    return "ERROR", f"  <- definitions.json {pe_err}"
                return "ok", "  (via definitions.json runtime.profiles)"

    return "STALE", f"  <- uncovered runtime groups: {', '.join(missing_groups)}"


def check_follow_anchor_generated(
    client_path: Path,
    root: Path = ROOT,
    *,
    raw_defs: dict | None = None,
    client_pe: _PEView | None = None,
) -> tuple[str, str]:
    """Blind spot #5: dolly_follow_anchor_generated.hpp kFollowAnchorProfiles OR definitions.json."""
    if not client_path.is_file():
        return "n/a", ""
    client_hash = compatibility.hash_file(client_path)
    fa_hashes = _cpp_hashes(
        root / "native" / "src" / "dolly_follow_anchor_generated.hpp",
        block_pattern=r"kFollowAnchorProfiles\[\]\s*=\s*\{.*?\};",
    )
    if client_hash in fa_hashes:
        return "ok", ""
    for prof in _runtime_profiles_from_raw(raw_defs):
        if prof.get("client_sha256") == client_hash and isinstance(prof.get("follow_anchor"), dict):
            fa = prof["follow_anchor"]
            if client_pe is not None and "blend_caller" in fa and "blend" in fa:
                bc = _parse_int_or_hex(fa["blend_caller"])
                bl = _parse_int_or_hex(fa["blend"])
                call_bytes = client_pe.read(bc - 5, 5) if bc is not None and bc >= 5 else None
                if (call_bytes is None or bl is None or call_bytes[0] != 0xE8
                        or (bc + struct.unpack_from("<i", call_bytes, 1)[0]) != bl):
                    return "ERROR", (
                        f"  <- definitions.json follow_anchor blend_caller {fa['blend_caller']} "
                        f"does not CALL blend {fa['blend']}"
                    )
            return "ok", "  (via definitions.json runtime.profiles)"
    return "STALE", f"  <- {client_hash[:16]} missing from kFollowAnchorProfiles and definitions.json"


_TEAM_FN_PATTERN: tuple[int | None, ...] = (
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0xD9, 0xF7, 0xC1, 0xFB, 0xFF, 0xFF, 0xFF, 0x74, None,
    0x33, 0xC9, 0xE8, None, None, None, None, 0x48, 0x85, 0xC0, 0x75, None, 0x33, 0xC9, 0xEB, None,
    0x0F, 0xB6, 0x88, None, None, None, None, 0x83, 0xF9, 0x01, 0x74, None, 0x85, 0xC9, 0x74, None,
    0x48, 0x8B, 0x05, None, None, None, None, 0x80, 0x78, None, 0x00, 0x74, None, 0x83, 0xFB, 0x02,
    0x75, None, 0xB8, 0x04, 0x00, 0x00, 0x00,
)
_ENTITY_TEAM_FN_PATTERN: tuple[int | None, ...] = (
    0x48, 0x83, 0xEC, 0x28, 0x48, 0x85, 0xC9, 0x75, None, 0x33, 0xC0, 0x48, 0x83, 0xC4, 0x28, 0xC3,
    0x48, 0x89, 0x5C, 0x24, 0x20, 0x0F, 0xB6, 0x99, None, None, None, None, 0xF6, 0xC3, 0xFB,
    0x0F, 0x84, None, None, None, None, 0x33, 0xC9, 0xE8, None, None, None, None, 0x48, 0x85, 0xC0,
    0x75, None, 0x33, 0xC9, 0xEB, None, 0x0F, 0xB6, 0x88, None, None, None, None, 0x83, 0xF9, 0x01,
    0x74, None, 0x85, 0xC9, 0x74, None, 0x48, 0x8B, 0x05, None, None, None, None, 0x80, 0x78, None,
    0x00, 0x74, None, 0x80, 0xFB, 0x02,
)


def _find_masked_pattern(buf: bytes, pat: tuple[int | None, ...]) -> list[int]:
    hits: list[int] = []
    if not pat or pat[0] is None or len(buf) < len(pat):
        return hits
    first = bytes([pat[0]])
    plen = len(pat)
    limit = len(buf) - plen
    pos = 0
    while pos <= limit:
        idx = buf.find(first, pos, limit + 1)
        if idx < 0:
            break
        ok = True
        for j in range(1, plen):
            expected = pat[j]
            if expected is not None and buf[idx + j] != expected:
                ok = False
                break
        if ok:
            hits.append(idx)
            if len(hits) > 1:
                break
        pos = idx + 1
    return hits


def check_team_colors(client_path: Path, *, pe: _PEView | None = None) -> tuple[str, str]:
    """Verify Ally-green / Enemy-red HUD AOB discovery (dolly_team_colors.hpp) against client.dll."""
    if not client_path.is_file():
        return "n/a", ""
    view = pe
    if view is None:
        try:
            view = _PEView(client_path.read_bytes())
        except ValueError as exc:
            return "ERROR", f"  <- {exc}"
    sec = view.section_bytes(".text")
    if sec is None:
        return "ERROR", "  <- client.dll has no .text section"
    tva, text = sec
    h1 = _find_masked_pattern(text, _TEAM_FN_PATTERN)
    h2 = _find_masked_pattern(text, _ENTITY_TEAM_FN_PATTERN)
    if len(h1) != 1 or len(h2) != 1:
        return "ERROR", f"  <- team color AOB mismatch (team_hits={len(h1)}, entity_hits={len(h2)})"
    f1 = struct.unpack_from("<I", text, h1[0] + 35)[0]
    f2a = struct.unpack_from("<I", text, h2[0] + 24)[0]
    f2b = struct.unpack_from("<I", text, h2[0] + 56)[0]
    c1 = tva + h1[0] + 55 + struct.unpack_from("<i", text, h1[0] + 51)[0]
    c2 = tva + h2[0] + 76 + struct.unpack_from("<i", text, h2[0] + 72)[0]
    if not (f1 == f2a == f2b and c1 == c2):
        return "ERROR", "  <- team color AOB field/cvar disagreement"
    return "ok", (
        f"  (team=0x{tva + h1[0]:x} entity=0x{tva + h2[0]:x} "
        f"m_iTeamNum=0x{f1:x} cvar=0x{c1:x})"
    )


def _pe_imports_symbol(path: Path, dll_name: str, fn_name: str) -> bool:
    data = path.read_bytes()
    view = _PEView(data)
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    opt = pe + 24
    # Import directory is DataDirectory[1] at opt + 112 + 8 (PE32+ optional header)
    if opt + 128 > len(data):
        return False
    imp_rva, imp_sz = struct.unpack_from("<II", data, opt + 120)
    if not imp_rva or imp_sz < 20:
        return False
    target_dll = dll_name.lower().encode("ascii")
    target_fn = fn_name.encode("ascii")
    pos = imp_rva
    for _ in range(256):
        desc = view.read(pos, 20)
        if not desc:
            break
        oft, _ts, _fwd, name_rva, ft = struct.unpack_from("<IIIII", desc, 0)
        if not (oft or name_rva or ft):
            break
        pos += 20
        raw_name = view.rva_to_raw(name_rva)
        if raw_name is None:
            continue
        end = data.find(b"\0", raw_name, min(len(data), raw_name + 128))
        if end < 0 or data[raw_name:end].lower() != target_dll:
            continue
        thunk_rva = oft or ft
        for _ in range(4096):
            raw_t = view.read(thunk_rva, 8)
            if not raw_t:
                break
            val = struct.unpack_from("<Q", raw_t, 0)[0]
            if val == 0:
                break
            thunk_rva += 8
            if val & (1 << 63):
                continue
            hint_raw = view.rva_to_raw(int(val & 0x7FFFFFFF) + 2)
            if hint_raw is None:
                continue
            fn_end = data.find(b"\0", hint_raw, min(len(data), hint_raw + 128))
            if fn_end >= 0 and data[hint_raw:fn_end] == target_fn:
                return True
    return False


def check_panorama_clock(game_dir: Path) -> tuple[str, str]:
    """Verify fixed-step POV Panorama HUD clock IAT targets (Plat_FloatTime from tier0.dll)."""
    targets = ("bin/win64/panorama.dll", "bin/win64/panoramauiclient.dll")
    present = [game_dir / rel for rel in targets if (game_dir / rel).is_file()]
    if not present:
        return "n/a", ""
    missing: list[str] = []
    for path in present:
        try:
            if not _pe_imports_symbol(path, "tier0.dll", "Plat_FloatTime"):
                missing.append(path.name)
        except (OSError, ValueError):
            missing.append(path.name)
    if missing:
        return "ERROR", f"  <- missing tier0.dll!Plat_FloatTime import in {', '.join(missing)}"
    return "ok", f"  ({', '.join(p.name for p in present)} import tier0!Plat_FloatTime)"


def check_player_scene_generated(
    scene_path: Path, renderer_path: Path, root: Path = ROOT
) -> tuple[str, str]:
    """Blind spot #6: dolly_player_scene_generated.hpp (scenesystem + rendersystemdx11 pair)."""
    if not scene_path.is_file() and not renderer_path.is_file():
        return "n/a", ""
    hpp = root / "native" / "include" / "dolly_player_scene_generated.hpp"
    if not hpp.is_file():
        return "ERROR", "  <- missing dolly_player_scene_generated.hpp"
    cleaned = _strip_cpp_comments(hpp.read_text(encoding="utf-8", errors="replace"))
    pair_re = re.compile(
        r'\{\s*"([0-9a-f]{64})"\s*,\s*(0x[0-9a-fA-F]+)\s*,\s*"([0-9a-f]{64})"\s*,\s*(0x[0-9a-fA-F]+)',
        re.S,
    )
    rows = [
        (m.group(1), int(m.group(2), 16), m.group(3), int(m.group(4), 16))
        for m in pair_re.finditer(cleaned)
    ]
    scene_hash = compatibility.hash_file(scene_path) if scene_path.is_file() else None
    ren_hash = compatibility.hash_file(renderer_path) if renderer_path.is_file() else None
    try:
        scene_size = _PEView(scene_path.read_bytes()).image_size if scene_path.is_file() else None
        ren_size = _PEView(renderer_path.read_bytes()).image_size if renderer_path.is_file() else None
    except ValueError as exc:
        return "ERROR", f"  <- {exc}"

    for s_h, s_sz, r_h, r_sz in rows:
        s_ok = scene_hash is None or (scene_hash == s_h and scene_size == s_sz)
        r_ok = ren_hash is None or (ren_hash == r_h and ren_size == r_sz)
        if s_ok and r_ok:
            return "ok", "  (scenesystem + rendersystemdx11 pair covered)"
    return "STALE", (
        f"  <- pair ({(scene_hash or 'n/a')[:12]}, {(ren_hash or 'n/a')[:12]}) "
        "missing from kSceneProfiles"
    )


def check_renderer_diagnostics(renderer_path: Path, root: Path = ROOT) -> tuple[str, str]:
    """Blind spot #7: dolly_renderer_diagnostics.hpp exact pin OR CRenderDeviceDx11 RTTI readiness."""
    if not renderer_path.is_file():
        return "n/a", ""
    ren_hash = compatibility.hash_file(renderer_path)
    try:
        view = _PEView(renderer_path.read_bytes())
    except ValueError as exc:
        return "ERROR", f"  <- {exc}"

    hpp = root / "native" / "include" / "dolly_renderer_diagnostics.hpp"
    if hpp.is_file():
        cleaned = _strip_cpp_comments(hpp.read_text(encoding="utf-8", errors="replace"))
        consts_str: dict[str, str] = {}
        consts_int: dict[str, int] = {}
        for m in re.finditer(r'constexpr\s+char\s+(\w+)\[\]\s*=\s*"([0-9a-f]{64})"', cleaned):
            consts_str[m.group(1)] = m.group(2)
        for m in re.finditer(r'constexpr\s+std::uint32_t\s+(\w+)\s*=\s*(0x[0-9a-fA-F]+|\d+)', cleaned):
            consts_int[m.group(1)] = int(m.group(2), 0)
        m_arr = re.search(r"kRendererDiagnosticLayouts\[\]\s*=\s*\{(.*?)\n\};", cleaned, flags=re.S)
        if m_arr:
            entry_re = re.compile(
                r'\{\s*(\w+|"[0-9a-f]{64}")\s*,\s*(\w+|0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+|\d+)',
                re.S,
            )
            for em in entry_re.finditer(m_arr.group(1)):
                h_tok, sz_tok, ts_tok = em.group(1), em.group(2), em.group(3)
                h = h_tok.strip('"') if h_tok.startswith('"') else consts_str.get(h_tok)
                sz = int(sz_tok, 0) if sz_tok.startswith("0x") else consts_int.get(sz_tok)
                ts = int(ts_tok, 0)
                if h == ren_hash and sz == view.image_size and ts == view.timestamp:
                    return "ok", f"  (exact pin SizeOfImage=0x{sz:x} TimeDateStamp=0x{ts:x})"

    vt = view.locate_rtti_vtable("CRenderDeviceDx11")
    if vt is not None:
        return "ok", (
            f"  (optional probe gated; CRenderDeviceDx11 RTTI ready @ 0x{vt:x}, "
            f"SizeOfImage=0x{view.image_size:x}, TimeDateStamp=0x{view.timestamp:x})"
        )
    return "ERROR", "  <- CRenderDeviceDx11 RTTI not found in rendersystemdx11.dll"


def check_game_clock_seconds(client_path: Path, *, pe: _PEView | None = None) -> tuple[str, str]:
    """Blind spot #8: offline GetGameClockSeconds locator matching native_clock_drift_win.hpp."""
    if not client_path.is_file():
        return "n/a", ""
    try:
        view = pe if pe is not None else _PEView(client_path.read_bytes())
    except ValueError as exc:
        return "ERROR", f"  <- {exc}"

    rdata_sec = view.section_bytes(".rdata")
    text_sec = view.section_bytes(".text")
    if rdata_sec is None or text_sec is None:
        return "ERROR", "  <- missing .rdata/.text"
    rva_s, rdata = rdata_sec
    tva, text = text_sec
    t_vsz = view.secs[".text"][1]
    t_end = tva + max(t_vsz, len(text))

    gc_rvas: set[int] = set()
    pos = 0
    while True:
        idx = rdata.find(b"\x00game_clock\x00", pos)
        if idx < 0:
            break
        gc_rvas.add(rva_s + idx + 1)
        pos = idx + 1
    if not gc_rvas:
        return "ERROR", "  <- 'game_clock' string not found in client.dll"

    xrefs: list[int] = []
    for m in _RIP_LEA_RE.finditer(text):
        i = m.start()
        if i + 7 <= len(text):
            disp = struct.unpack_from("<i", text, i + 3)[0]
            if (tva + i + 7 + disp) in gc_rvas:
                xrefs.append(tva + i)

    def parse_body(body: bytes, fn_rva: int) -> dict[str, int] | None:
        sz = len(body)
        if sz < 128 or sz > 1024:
            return None
        u32 = lambda a: struct.unpack_from("<I", body, a)[0]
        i32 = lambda a: struct.unpack_from("<i", body, a)[0]
        rip = lambda a, l: fn_rva + a + l + i32(a + l - 4)

        def vcall(a: int):
            if a + 3 <= sz and body[a] == 0xFF and body[a + 1] == 0x50:
                return body[a + 2], a + 3
            if a + 6 <= sz and body[a] == 0xFF and body[a + 1] == 0x90:
                return u32(a + 2), a + 6
            return None

        def jcc(a: int, s_op: int, n_op: int):
            if a + 2 <= sz and body[a] == s_op:
                dst = a + 2 + struct.unpack_from("<b", body, a + 1)[0]
                if 0 <= dst < sz:
                    return dst, a + 2
            if a + 6 <= sz and body[a] == 0x0F and body[a + 1] == n_op:
                dst = a + 6 + i32(a + 2)
                if 0 <= dst < sz:
                    return dst, a + 6
            return None

        state_off = after_ret = 0
        for i in range(min(48, sz) - 3):
            if body[i] == 0x83 and body[i + 1] == 0x79:
                co, cm, ac = body[i + 2], struct.unpack_from("<b", body, i + 3)[0], i + 4
            elif i + 7 <= min(48, sz) and body[i] == 0x83 and body[i + 1] == 0xB9:
                co, cm, ac = u32(i + 2), struct.unpack_from("<b", body, i + 6)[0], i + 7
            else:
                continue
            if not co or not (1 <= cm <= 16):
                continue
            saw_xor = False
            for j in range(ac, min(ac + 24, sz)):
                if j + 3 <= sz and body[j:j + 3] == b"\x0f\x57\xc0":
                    saw_xor = True
                if saw_xor and body[j] == 0xC3:
                    state_off, after_ret = co, j + 1
                    break
            if after_ret:
                break
        if not after_ret:
            return None

        non_demo = 0
        for i in range(after_ret, sz - 20):
            if body[i:i + 3] != b"\x48\x8b\x0d" or body[i + 7:i + 10] != b"\x48\x8b\x01":
                continue
            e1 = rip(i, 7)
            vc1 = vcall(i + 10)
            if not vc1 or vc1[1] + 4 > sz or body[vc1[1]:vc1[1] + 2] != b"\x84\xc0":
                continue
            j1 = jcc(vc1[1] + 2, 0x74, 0x84)
            if not j1 or j1[1] + 16 > sz:
                continue
            p2 = j1[1]
            if body[p2:p2 + 3] != b"\x48\x8b\x0d" or body[p2 + 7:p2 + 10] != b"\x48\x8b\x01" or rip(p2, 7) != e1:
                continue
            vc2 = vcall(p2 + 10)
            if not vc2 or vc2[0] == vc1[0] or vc2[1] + 4 > sz or body[vc2[1]:vc2[1] + 2] != b"\x84\xc0":
                continue
            j2 = jcc(vc2[1] + 2, 0x75, 0x85)
            if not j2 or j2[0] != j1[0] or j2[1] + 16 > j1[0]:
                continue
            p4 = j2[1]
            if body[p4:p4 + 3] != b"\x48\x8b\x0d" or body[p4 + 7:p4 + 10] != b"\x48\x8b\x01" or rip(p4, 7) != e1:
                continue
            vc3 = vcall(p4 + 10)
            if not vc3 or vc3[0] in (vc1[0], vc2[0]) or j1[0] < vc3[1] + 5 or body[j1[0] - 5] != 0xE9:
                continue
            non_demo = j1[0]
            break
        if not non_demo or sz - non_demo < 64:
            return None

        cvar_fn = after_cvar1 = 0
        for i in range(non_demo, sz - 11):
            if body[i:i + 3] == b"\x48\x8d\x0d":
                for j in range(i + 7, min(i + 24, sz - 4)):
                    if body[j] == 0xE8:
                        cvar_fn, after_cvar1 = rip(j, 5), j + 5
                        break
                if after_cvar1:
                    break
        if not after_cvar1 or not (tva <= cvar_fn < t_end):
            return None

        skip_brawl = 0
        for i in range(after_cvar1, sz - 13):
            if body[i:i + 3] != b"\x48\x8b\x05":
                continue
            for j in range(i + 7, min(i + 28, sz - 3)):
                if body[j] == 0x80 and body[j + 1] == 0x78 and body[j + 3] == 0x00:
                    bo, ac = body[j + 2], j + 4
                elif j + 7 <= min(i + 28, sz) and body[j] == 0x80 and body[j + 1] == 0xB8 and body[j + 6] == 0x00:
                    bo, ac = u32(j + 2), j + 7
                else:
                    continue
                je = jcc(ac, 0x74, 0x84)
                if bo and je and je[0] > je[1]:
                    skip_brawl = je[0]
                    break
            if skip_brawl:
                break
        if not skip_brawl:
            return None

        start_off = sub_fn = 0
        saw_add = saw_sub = False
        for i in range(skip_brawl, sz - 15):
            if not (body[i] == 0x45 and body[i + 1] in (0x33, 0x31) and body[i + 2] == 0xC0):
                continue
            for j in range(i + 3, min(i + 20, sz - 7)):
                if body[j:j + 4] == b"\x48\x8b\xcb\xe8":
                    p = j + 8
                    after_lea = 0
                    if p + 4 <= sz and body[p:p + 3] == b"\x48\x8d\x53":
                        start_off, after_lea = body[p + 3], p + 4
                    elif p + 7 <= sz and body[p:p + 3] == b"\x48\x8d\x93":
                        start_off, after_lea = u32(p + 3), p + 7
                    if start_off and after_lea + 8 <= sz and body[after_lea:after_lea + 4] == b"\x48\x8b\xc8\xe8":
                        sub_fn = rip(after_lea + 3, 5)
                        for k in range(after_lea + 8, sz - 2):
                            if body[k:k + 3] == b"\xf3\x0f\x58":
                                saw_add = True
                            if body[k:k + 3] == b"\xf3\x0f\x5c":
                                saw_sub = True
                    break
            if sub_fn:
                break
        if not (sub_fn and start_off and saw_add and saw_sub and tva <= sub_fn < t_end):
            return None
        return {"fn_rva": fn_rva, "state_off": state_off, "start_off": start_off}

    found: dict[str, int] | None = None
    for xr in xrefs:
        i = xr - tva
        back = max(0, i - 16)
        for k in range(i, back + 4, -1):
            if text[k - 5] != 0xE8:
                continue
            ct = tva + k + struct.unpack_from("<i", text, k - 4)[0]
            if not (tva <= ct < t_end):
                continue
            fb = view.pdata_bounds(ct)
            if fb is None:
                continue
            for j in range(fb[0] - tva, fb[1] - tva - 4):
                if text[j] != 0xE8:
                    continue
                cal = tva + j + 5 + struct.unpack_from("<i", text, j + 1)[0]
                if not (tva <= cal < t_end):
                    continue
                cb = view.pdata_bounds(cal)
                if cb is None or cb[0] != cal:
                    continue
                cand = parse_body(text[cal - tva:cb[1] - tva], cal)
                if cand is None:
                    continue
                if found is not None and found["fn_rva"] != cand["fn_rva"]:
                    return "ERROR", "  <- ambiguous GetGameClockSeconds match"
                found = cand
    if found is None:
        return "ERROR", "  <- GetGameClockSeconds pattern not found in client.dll"
    return "ok", (
        f"  (fn=0x{found['fn_rva']:x} state=0x{found['state_off']:x} "
        f"start=0x{found['start_off']:x})"
    )


def check_particles_dll(particles_path: Path) -> tuple[str, str]:
    """Blind spot #9: particles.dll existence, CParticleCollection RTTI, and vtable slot contracts."""
    if not particles_path.is_file():
        return "n/a", ""
    try:
        view = _PEView(particles_path.read_bytes())
    except ValueError as exc:
        return "ERROR", f"  <- {exc}"

    vt = view.locate_rtti_vtable("CParticleCollection")
    if vt is None:
        return "ERROR", "  <- CParticleCollection RTTI vtable not found"

    def slot_bytes(byte_off: int, size: int) -> bytes | None:
        raw_q = view.read(vt + byte_off, 8)
        if not raw_q:
            return None
        fn_rva = struct.unpack("<Q", raw_q)[0] - view.image_base
        return view.read(fn_rva, size)

    # Check slots used by bridge_win.cpp::resolve_live_particle_offsets (10, 24, 33)
    # and dolly_confetti.cpp::verifyPausedVtablesLocked (0x108, 0x200, 0x290, 0x298, 0x360).
    b_def = slot_bytes(10 * 8, 12)
    b_pos = slot_bytes(24 * 8, 30)
    b_sim = slot_bytes(0x108, 10)
    b_upd = slot_bytes(0x200, 7)
    b_clr = slot_bytes(0x290, 3)
    b_nds = slot_bytes(0x298, 3)
    b_set = slot_bytes(0x360, 12)

    if (not b_def or b_def[:3] != b"\x48\x8b\x41" or b_def[4:11] != b"\x48\x89\x02\x48\x8b\xc2\xc3"):
        return "ERROR", f"  <- CParticleCollection::GetDef (slot 10) prologue mismatch (vt=0x{vt:x})"
    if (not b_pos or b_pos[:3] != b"\x48\x8b\x81" or b_pos[7:17] != bytes.fromhex("4863d20fb614104869c2")
            or b_pos[21:24] != b"\x48\x03\x81" or b_pos[28] != 0xC3):
        return "ERROR", f"  <- CParticleCollection::GetControlPointPosition (slot 24) mismatch"
    if (not b_sim or b_sim != bytes.fromhex("40534883ec20488bd9e8")
            or not b_upd or b_upd != bytes.fromhex("48897c24204156")
            or not b_clr or b_clr != b"\x0f\xb6\x81"
            or not b_nds or b_nds != b"\x0f\xb6\x81"
            or not b_set or b_set != bytes.fromhex("48895c2408574883ec200991")):
        return "ERROR", f"  <- CParticleCollection paused-sim vtable slot prologue mismatch"

    return "ok", f"  (CParticleCollection=0x{vt:x}, slots 10/24/33 + paused-sim slots verified)"


def check_fog_volume(
    client_path: Path,
    scene_path: Path,
    published: definitions.Definitions | None,
) -> tuple[str, str]:
    """Blind spot #10: dolly.definitions.fog_volume_profile_for coverage."""
    if not client_path.is_file():
        return "n/a", ""
    client_hash = compatibility.hash_file(client_path)
    scene_hash = compatibility.hash_file(scene_path) if scene_path.is_file() else None
    profile = definitions.fog_volume_profile_for(client_hash, scene_hash, document=published)
    if profile is not None:
        return "ok", f"  (build {profile.build}, {profile.entity_class})"
    return "STALE", (
        f"  <- no fog_volume profile for client={client_hash[:16]}"
        + (f", scene={scene_hash[:16]}" if scene_hash else "")
    )


def check_filesystem_stdio(
    fs_path: Path,
    root: Path = ROOT,
    *,
    published: definitions.Definitions | None = None,
    raw_defs: dict | None = None,
) -> tuple[str, str]:
    """Blind spot #11: filesystem_stdio.dll vs assets/editing/profile.json & definitions.json."""
    if not fs_path.is_file():
        return "n/a", ""
    fs_hash = compatibility.hash_file(fs_path)
    profile_pin: str | None = None
    try:
        prof = json.loads((root / "assets" / "editing" / "profile.json").read_text(encoding="utf-8"))
        val = prof.get("configuration_modules", {}).get(FILESYSTEM_STDIO)
        if isinstance(val, str):
            profile_pin = val
    except (OSError, ValueError):
        pass
    if fs_hash == profile_pin:
        return "ok", "  (assets/editing/profile.json)"

    def_hashes: set[str] = set()
    if published is not None:
        def_hashes.update(published.editing_modules.get(FILESYSTEM_STDIO, ()))
    if isinstance(raw_defs, dict):
        raw_cfg = raw_defs.get("editing", {}).get("configuration_modules", {}).get(FILESYSTEM_STDIO)
        if isinstance(raw_cfg, str):
            def_hashes.add(raw_cfg)
        elif isinstance(raw_cfg, list):
            def_hashes.update(h for h in raw_cfg if isinstance(h, str))
    if fs_hash in def_hashes:
        return "ok", "  (via definitions.json editing.configuration_modules)"
    return "STALE", f"  <- {fs_hash[:16]} missing from editing/profile.json and definitions.json"


def _read_installed_depots(install_root: Path) -> dict[str, str] | None:
    candidates = [
        install_root.parent.parent / "appmanifest_1422450.acf",
        install_root.parent / "appmanifest_1422450.acf",
    ]
    acf_path = next((p for p in candidates if p.is_file()), None)
    if acf_path is None:
        return None
    text = acf_path.read_text(encoding="utf-8-sig", errors="replace")
    header = re.search(r'"InstalledDepots"\s*\{', text, flags=re.I)
    if not header:
        return None
    depth = 1
    pos = header.end()
    while pos < len(text) and depth > 0:
        if text[pos] == "{":
            depth += 1
        elif text[pos] == "}":
            depth -= 1
        pos += 1
    if depth != 0:
        return None
    block = text[header.end():pos - 1]
    depots: dict[str, str] = {}
    for dm in re.finditer(r'"([1-9][0-9]{0,9})"\s*\{([^{}]*)\}', block, flags=re.S | re.I):
        man = re.search(r'"manifest"\s*"([1-9][0-9]{0,19})"', dm.group(2), flags=re.I)
        if man:
            depots[dm.group(1)] = man.group(1)
    return depots or None


def check_stock_provenance_depots(
    install_root: Path,
    root: Path = ROOT,
    *,
    raw_defs: dict | None = None,
) -> tuple[str, str]:
    """Blind spot #12: stock-provenance.json depot cap headroom + installed appmanifest coverage."""
    prov_path = root / "assets" / "editing" / "stock-provenance.json"
    if not prov_path.is_file():
        return "ERROR", "  <- missing assets/editing/stock-provenance.json"
    try:
        doc = json.loads(prov_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        return "ERROR", f"  <- invalid stock-provenance.json: {exc}"
    reviewed = doc.get("reviewed_depots")
    if not isinstance(reviewed, list):
        return "ERROR", "  <- stock-provenance.json missing reviewed_depots list"

    cap = stock_provenance._MAX_REVIEWED_DEPOTS
    count = len(reviewed)
    headroom = f"{count}/{cap} depots"
    if count > cap:
        return "ERROR", f"  <- {headroom} EXCEEDS _MAX_REVIEWED_DEPOTS cap"

    defs_depots: list[dict] = []
    if isinstance(raw_defs, dict):
        rd = raw_defs.get("editing", {}).get("reviewed_depots")
        if isinstance(rd, list):
            defs_depots = [d for d in rd if isinstance(d, dict)]

    installed = _read_installed_depots(install_root)
    if installed is not None:
        if installed in reviewed:
            cov = "installed depots covered"
        elif installed in defs_depots:
            cov = "installed depots covered via definitions.json"
        else:
            return "STALE", f"  <- {headroom}; installed appmanifest_1422450.acf depots not in reviewed_depots"
    else:
        cov = "appmanifest n/a"

    if count >= int(cap * 0.9):
        return "WARN", f"  <- {headroom} (>=90% of cap; {cov})"
    return "ok", f"  ({headroom}; {cov})"


def check_native_pin_surfaces(
    game_dir: Path,
    root: Path = ROOT,
    *,
    install_root: Path | None = None,
    published: definitions.Definitions | None = None,
    raw_defs: dict | None = None,
) -> list[tuple[str, str, str, str]]:
    rows: list[tuple[str, str, str, str]] = []
    client_path = game_dir / CLIENT
    engine_path = game_dir / ENGINE
    tier0_path = game_dir / TIER0
    scene_path = game_dir / SCENESYSTEM
    sound_path = game_dir / SOUNDSYSTEM
    res_path = game_dir / RESOURCESYSTEM
    ren_path = game_dir / RENDERSYSTEM
    fs_path = game_dir / FILESYSTEM_STDIO
    mesh_path = game_dir / MESHSYSTEM
    particles_path = game_dir / PARTICLES

    client_hash = compatibility.hash_file(client_path) if client_path.is_file() else None
    engine_hash = compatibility.hash_file(engine_path) if engine_path.is_file() else None
    tier0_hash = compatibility.hash_file(tier0_path) if tier0_path.is_file() else None
    sound_hash = compatibility.hash_file(sound_path) if sound_path.is_file() else None
    mesh_hash = compatibility.hash_file(mesh_path) if mesh_path.is_file() else None

    # Parse large DLLs once so multiple checks reuse the same in-memory PE view.
    client_pe: _PEView | None = None
    client_pe_err: str | None = None
    if client_path.is_file():
        try:
            client_pe = _PEView(client_path.read_bytes())
        except ValueError as exc:
            client_pe_err = str(exc)

    scene_pe: _PEView | None = None
    if scene_path.is_file():
        try:
            scene_pe = _PEView(scene_path.read_bytes())
        except ValueError:
            scene_pe = None

    rs_state, rs_detail = check_replay_stream(engine_path, root=root)
    rows.append(("Replay stream (engine.replay_stream)", "engine2.dll", rs_state, rs_detail))

    cd_state, cd_detail = check_clock_drift_pattern(engine_path)
    rows.append(("Clock drift guard (native_clock_drift_win.hpp)", "engine2.dll", cd_state, cd_detail))

    # Blind spot #8: client.dll GetGameClockSeconds
    gc_state, gc_detail = (
        ("ERROR", f"  <- {client_pe_err}") if client_pe_err
        else check_game_clock_seconds(client_path, pe=client_pe)
    )
    rows.append(("Match clock guard (GetGameClockSeconds)", "client.dll", gc_state, gc_detail))

    bridge_path = root / "native" / "src" / "bridge_win.cpp"
    bridge_hashes = _cpp_hashes(bridge_path)
    if engine_hash is None:
        rows.append(("Engine layout / movie audio (bridge_win.cpp)", "engine2.dll", "n/a", ""))
    elif engine_hash in bridge_hashes:
        rows.append(("Engine layout / movie audio (bridge_win.cpp)", "engine2.dll", "ok", ""))
    else:
        rows.append(("Engine layout / movie audio (bridge_win.cpp)", "engine2.dll", "STALE",
                     f"  <- {engine_hash[:16]} missing from bridge_win.cpp"))

    # Blind spot #3: dolly_sound_compat + (engine2.dll, soundsystem.dll) paired pin check
    sound_gen_hashes = _cpp_hashes(root / "native" / "src" / "dolly_sound_compat_generated.hpp")
    sound_pairs = _bridge_sound_engine_pairs(bridge_path)
    if sound_hash is None:
        rows.append(("Sound capture (dolly_sound_compat_generated.hpp)", "soundsystem.dll", "n/a", ""))
    else:
        missing_in = []
        if sound_hash not in sound_gen_hashes:
            missing_in.append("dolly_sound_compat_generated.hpp")
        if sound_hash not in bridge_hashes:
            missing_in.append("bridge_win.cpp")
        pair_ok = engine_hash is None or (engine_hash, sound_hash) in sound_pairs
        if not pair_ok:
            missing_in.append("bridge_win.cpp (engine2+soundsystem pair)")
        if not missing_in:
            detail = "  (paired with engine2.dll in bridge_win.cpp)" if engine_hash is not None else ""
            rows.append(("Sound capture (dolly_sound_compat_generated.hpp)", "soundsystem.dll", "ok", detail))
        else:
            rows.append(("Sound capture (dolly_sound_compat_generated.hpp)", "soundsystem.dll", "STALE",
                         f"  <- {sound_hash[:16]} missing from {', '.join(missing_in)}"))

    effects_hashes = _cpp_hashes(root / "native" / "src" / "native_effects_win.hpp") | bridge_hashes
    if tier0_hash is None:
        rows.append(("Native effects CVar setter (native_effects_win.hpp)", "tier0.dll", "n/a", ""))
    elif tier0_hash in effects_hashes:
        rows.append(("Native effects CVar setter (native_effects_win.hpp)", "tier0.dll", "ok", ""))
    else:
        rows.append(("Native effects CVar setter (native_effects_win.hpp)", "tier0.dll", "STALE",
                     f"  <- {tier0_hash[:16]} missing from native_effects_win.hpp"))

    # Blind spot #14b: gameplay_effects static table + runtime locator
    gp_hashes = _cpp_hashes(root / "native" / "src" / "native_gameplay_effects_win.hpp")
    if client_hash is None:
        rows.append(("Gameplay effects table (native_gameplay_effects_win.hpp)", "client.dll", "n/a", ""))
    else:
        gp_loc = _locate_gameplay_effects_offline(client_pe) if client_pe is not None else None
        if client_hash in gp_hashes and gp_loc is not None:
            rows.append(("Gameplay effects table (native_gameplay_effects_win.hpp)", "client.dll", "ok",
                         f"  (static + runtime locator: weight=0x{gp_loc['weight']:x})"))
        elif client_hash not in gp_hashes and gp_loc is not None:
            rows.append(("Gameplay effects table (native_gameplay_effects_win.hpp)", "client.dll",
                         "ok (runtime locator)",
                         f"  (hash unpinned; runtime locator resolved weight=0x{gp_loc['weight']:x})"))
        elif client_hash in gp_hashes and gp_loc is None:
            rows.append(("Gameplay effects table (native_gameplay_effects_win.hpp)", "client.dll", "ERROR",
                         f"  <- {client_hash[:16]} pinned, but runtime locator failed"))
        else:
            rows.append(("Gameplay effects table (native_gameplay_effects_win.hpp)", "client.dll", "STALE",
                         f"  <- {client_hash[:16]} missing from table and runtime locator failed"))

    # Blind spot #14c: client_normalizers static table + runtime locator
    sandbox_cpp = root / "native" / "src" / "dolly_scene_sandbox_runtime_win.cpp"
    norm_hashes = _cpp_hashes(sandbox_cpp, block_pattern=r"kClientNormalizers\[\]\s*=\s*\{.*?\};")
    if client_hash is None:
        rows.append(("Scene Sandbox light/shadow pins (kClientNormalizers)", "client.dll", "n/a", ""))
    else:
        cn_loc = _locate_client_normalizers_offline(client_pe) if client_pe is not None else None
        if client_hash in norm_hashes and cn_loc is not None:
            rows.append(("Scene Sandbox light/shadow pins (kClientNormalizers)", "client.dll", "ok",
                         f"  (static + runtime locator: norm=0x{cn_loc['light_normalize']:x})"))
        elif client_hash not in norm_hashes and cn_loc is not None:
            rows.append(("Scene Sandbox light/shadow pins (kClientNormalizers)", "client.dll",
                         "ok (runtime locator)",
                         f"  (hash unpinned; runtime locator resolved norm=0x{cn_loc['light_normalize']:x})"))
        elif client_hash in norm_hashes and cn_loc is None:
            rows.append(("Scene Sandbox light/shadow pins (kClientNormalizers)", "client.dll", "ERROR",
                         f"  <- {client_hash[:16]} pinned, but runtime signature check failed"))
        else:
            rows.append(("Scene Sandbox light/shadow pins (kClientNormalizers)", "client.dll", "STALE",
                         f"  <- {client_hash[:16]} missing from kClientNormalizers and runtime locator failed"))

    # Blind spot #2: Scene Sandbox (scenesystem, resourcesystem, meshsystem)
    ss_state, ss_detail = check_scene_sandbox_scenesystem(scene_path, root=root, pe=scene_pe)
    rows.append(("Scene Sandbox runtime (kSceneLayouts)", "scenesystem.dll", ss_state, ss_detail))

    sr_state, sr_detail = check_scene_sandbox_resourcesystem(res_path, root=root)
    rows.append(("Scene Sandbox resource system (kResourceImageSize/RTTI)", "resourcesystem.dll", sr_state, sr_detail))

    mesh_hashes = _cpp_hashes(sandbox_cpp, block_pattern=r"kMeshSystemSha256s\[\]\s*=\s*\{.*?\};")
    if mesh_hash is None:
        rows.append(("Scene Sandbox face morphs (kMeshSystemSha256s)", "meshsystem.dll", "n/a", ""))
    elif mesh_hash in mesh_hashes:
        rows.append(("Scene Sandbox face morphs (kMeshSystemSha256s)", "meshsystem.dll", "ok", ""))
    else:
        rows.append(("Scene Sandbox face morphs (kMeshSystemSha256s)", "meshsystem.dll", "STALE",
                     f"  <- {mesh_hash[:16]} missing from kMeshSystemSha256s"))

    # Blind spot #1: Map Edit runtime (10 RTTI vtables + 3 lighting cvars)
    me_state, me_detail = check_map_edit_runtime(scene_path, root=root, pe=scene_pe)
    rows.append(("Map Edit runtime (dolly_map_edit_runtime)", "scenesystem.dll", me_state, me_detail))

    # Blind spot #4: dolly_runtime_generated (all 5 groups) + PE byte-proof verification
    rt_state, rt_detail = check_runtime_generated(
        game_dir, root=root, raw_defs=raw_defs, client_pe=client_pe
    )
    rows.append(("Runtime contracts (dolly_runtime_generated.hpp)", "client.dll", rt_state, rt_detail))

    # Blind spot #5: dolly_follow_anchor_generated.hpp + blend CALL verification
    fa_state, fa_detail = check_follow_anchor_generated(
        client_path, root=root, raw_defs=raw_defs, client_pe=client_pe
    )
    rows.append(("Follow anchor (dolly_follow_anchor_generated.hpp)", "client.dll", fa_state, fa_detail))

    # Blind spot #15: Replay Ally-green / Enemy-red HUD AOB (dolly_team_colors.hpp)
    tc_state, tc_detail = check_team_colors(client_path, pe=client_pe)
    rows.append(("Replay team colors (dolly_team_colors.hpp)", "client.dll", tc_state, tc_detail))

    # Blind spot #16: Fixed-step POV Panorama HUD clock IAT (dolly_panorama_clock_win.cpp)
    pc_state, pc_detail = check_panorama_clock(game_dir)
    rows.append(("Panorama HUD clock IAT (dolly_panorama_clock)", "panorama.dll", pc_state, pc_detail))

    # Blind spot #6: dolly_player_scene_generated.hpp
    ps_state, ps_detail = check_player_scene_generated(scene_path, ren_path, root=root)
    rows.append(("Player capture scene (dolly_player_scene_generated.hpp)", "scenesystem.dll", ps_state, ps_detail))

    # Blind spot #7: dolly_renderer_diagnostics.hpp
    rd_state, rd_detail = check_renderer_diagnostics(ren_path, root=root)
    rows.append(("Renderer diagnostics (dolly_renderer_diagnostics.hpp)", "rendersystemdx11.dll", rd_state, rd_detail))

    # Blind spot #9: particles.dll
    pt_state, pt_detail = check_particles_dll(particles_path)
    rows.append(("Particle collection vtable (particles.dll)", "particles.dll", pt_state, pt_detail))

    # Blind spot #10: dolly_fog_volume
    fv_state, fv_detail = check_fog_volume(client_path, scene_path, published)
    rows.append(("Volumetric fog profile (dolly_fog_volume)", "client.dll", fv_state, fv_detail))

    # Blind spot #11: filesystem_stdio.dll
    fs_state, fs_detail = check_filesystem_stdio(fs_path, root=root, published=published, raw_defs=raw_defs)
    rows.append(("Editing filesystem pin (filesystem_stdio.dll)", "filesystem_stdio.dll", fs_state, fs_detail))

    # Blind spot #12: stock-provenance.json depot headroom & appmanifest coverage
    effective_install = install_root if install_root is not None else game_dir.parent
    sp_state, sp_detail = check_stock_provenance_depots(effective_install, root=root, raw_defs=raw_defs)
    rows.append(("Stock provenance depots (stock-provenance.json)", "appmanifest_1422450", sp_state, sp_detail))

    return rows


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game-dir", type=Path, default=None,
                        help="Deadlock install root, game dir, or deadlock.exe (default: Dolly settings)")
    parser.add_argument("--require-compiled", action="store_true",
                        help="Fail unless compiled native profiles and generated headers cover the installed build "
                             "without relying on definitions.json fallback")
    args = parser.parse_args(argv)

    selected = args.game_dir
    if selected is None:
        from dolly.settings import load_settings
        selected = Path(load_settings().game_path)
    root, game_dir = resolve_game_dir(selected)

    if not game_dir.is_dir():
        print(f"error: no game directory at {game_dir}", file=sys.stderr)
        return 2

    steam = read_steam_inf(game_dir)
    client_version = steam.get("ClientVersion", "?")
    server_version = steam.get("ServerVersion", "?")
    version_date = steam.get("VersionDate", "?")
    version_time = steam.get("VersionTime", "")

    published, published_error = published_definitions()
    raw_defs = raw_definitions_document()
    try:
        pins = compatibility.merged_pins(
            compatibility.accepted_pins(), published.modules if published else None)
    except compatibility.CompatibilityError as error:
        print(f"error: {error}", file=sys.stderr)
        return 2

    report = compatibility.scan_game_modules(game_dir, pins=pins)
    changed = [m for m in report.modules if m.installed and not m.matched]
    missing = [m for m in report.modules if not m.installed]
    bundled = compatibility.accepted_pins()
    published_only = {m.relative for m in report.modules
                      if m.installed and m.matched
                      and m.observed_sha256 not in bundled.get(m.relative, ())}

    # Blind spot #13: Wave 2 Native built-in ConVar unhide (server.dll no longer blocks Native mode)
    server_path = game_dir / SERVER
    server_hash = compatibility.hash_file(server_path) if server_path.is_file() else None
    server_pin = editing_server_pin()
    server_state = ("MISSING" if server_hash is None else
                    "KNOWN" if server_hash == server_pin else "CHANGED")

    # Blind spot #14a: Confetti static kBuilds table + runtime locator
    particle_state = "n/a"
    particle_detail = ""
    client_path = game_dir / CLIENT
    if client_path.is_file():
        import confetti_offsets  # noqa: E402
        try:
            row = confetti_offsets.scan(client_path)
            if confetti_offsets.newest_row_matches(confetti_offsets.parse_rows(
                    confetti_offsets.source_path().read_text(encoding="utf-8")), row):
                particle_state = "ok"
                particle_detail = f"  (kBuilds + runtime locator: create=0x{row.create:x})"
            else:
                particle_state = "ok (runtime locator)"
                particle_detail = f"  (kBuilds stale; runtime locator resolved create=0x{row.create:x})"
        except ValueError as error:
            particle_state = "ERROR"
            particle_detail = f"  <- {error}"

    native_surfaces = check_native_pin_surfaces(
        game_dir,
        install_root=root,
        published=published,
        raw_defs=raw_defs,
    )

    panorama_state = "n/a"
    panorama_detail = ""
    citadel_dir = game_dir / "citadel"
    if (citadel_dir / "pak01_dir.vpk").is_file():
        try:
            panorama_assets.verify_stock_ui_assets(citadel_dir)
            launcher._verified_ui_override_pack()
            panorama_state = "ok"
        except (OSError, ValueError, launcher.LaunchError) as error:
            panorama_state = "CHANGED"
            panorama_detail = f"  <- {error}"

    print("Deadlock update check")
    print(f"  install:       {root}")
    print(f"  game dir:      {game_dir}")
    print(f"  ClientVersion: {client_version}   ServerVersion: {server_version}   "
          f"VersionDate: {version_date} {version_time}".rstrip())
    print()
    print("Reviewed modules (vs native/profiles/manifest.json + definitions.json):")
    for module in report.modules:
        state = "MISSING" if not module.installed else ("ok" if module.matched else "CHANGED")
        digest = (module.observed_sha256 or "n/a")[:16]
        extra = "" if module.matched or not module.installed else "  <- not in the accepted list"
        source = "  via published definitions" if module.relative in published_only else ""
        print(f"  {state:8s} {module.name:22s} {digest}  reviewed={module.reviewed_utc}{extra}{source}")
    print()
    print(f"Published definitions ({definitions.DEFINITIONS_PATH}):")
    if published is None:
        print(f"  INVALID  {published_error}")
    else:
        print(f"  updated: {published.updated or 'unknown'}   covers: {published.describe()}")
        client_digest = compatibility.hash_file(client_path) if client_path.is_file() else None
        covered = ({row.sha256 for row in published.client_profiles}
                   | {row.sha256 for row in published.engine_profiles}
                   | {row.sha256 for row in published.tier0_profiles})
        if client_digest in covered:
            print("  installed client/engine/tier0 is named by a published build record")
        elif published.empty:
            print("  no published builds yet; release pins only")
        else:
            print("  no published record for the installed camera modules")
    print()
    print("ConVar unhide / Unlocker target:")
    print("  NATIVE_BUILT_IN  tier0.dll             built-in CCvar unhide active (server.dll non-blocking for Native mode)")
    print(f"  {server_state:16s} server.dll             "
          f"{(server_hash or 'n/a')[:16]}  pin={(server_pin or 'n/a')[:16]}  (legacy Console mode unlocker pin)")
    print()
    print("Confetti/particle table (native/src/dolly_confetti.cpp kBuilds + runtime locator):")
    print(f"  {particle_state:20s} client.dll             {particle_detail}")
    print()
    print("Native feature pins & Wave 2 offline checks:")
    for label, mod_name, state, detail in native_surfaces:
        print(f"  {state:20s} {mod_name:22s} {label}{detail}")
    print()
    print("Stock Panorama UI (dolly/panorama_assets.py STOCK_UI_SHA256 + pak02_dir.vpk):")
    print(f"  {panorama_state:8s} pak01_dir.vpk          {panorama_detail}")
    print()

    if missing:
        print(f"SUMMARY: {len(missing)} reviewed module(s) missing: "
              + ", ".join(m.name for m in missing))
        return 2
    if published is None:
        print(f"SUMMARY: the published definitions feed is invalid: {published_error}")
        return 2
    camera_changed = [m for m in changed
                      if m.relative in compatibility.CAMERA_MODULE_RELATIVES]
    other_changed = [m for m in changed if m not in camera_changed]
    blockers = []
    # Note: server.dll CHANGED is intentionally NOT a Native release blocker in Wave 2
    # (built-in tier0 CCvar unhide replaces server.dll unlocker for Native mode).
    if particle_state in ("STALE", "ERROR"):
        blockers.append("the confetti/particle table/locator failed")
    if panorama_state == "CHANGED":
        blockers.append("stock Panorama UI changed, so pak02_dir.vpk and STOCK_UI_SHA256 must be refreshed")
    for label, _mod_name, state, _detail in native_surfaces:
        if state in ("STALE", "ERROR"):
            blockers.append(f"{label} is {state.lower()}")

    defs_only_surfaces = [label for label, _mod_name, state, detail in native_surfaces
                          if state == "ok" and "via definitions.json" in detail]
    compiled_contract_error = None
    if args.require_compiled:
        import generate_compatibility  # noqa: E402
        try:
            generate_compatibility.check_generated(ROOT)
            generate_compatibility.verify_game(ROOT, game_dir)
        except Exception as exc:
            compiled_contract_error = str(exc)

    if blockers:
        print("SUMMARY: Dolly release required - " + "; ".join(blockers) + ".")
        if camera_changed or other_changed:
            print("         Run the update pipeline so that release also carries the reviewed data.")
        return 1
    if args.require_compiled and (published_only or defs_only_surfaces or compiled_contract_error):
        reasons = []
        if published_only:
            reasons.append("manifest.json missing: " + ", ".join(sorted(published_only)))
        if defs_only_surfaces:
            reasons.append("definitions-only surfaces: " + ", ".join(defs_only_surfaces))
        if compiled_contract_error:
            reasons.append("generate_compatibility: " + compiled_contract_error)
        print("SUMMARY: compiled native profiles lag behind installed build "
              f"{client_version} - " + "; ".join(reasons) + ".")
        return 1
    if camera_changed:
        print("SUMMARY: camera modules changed ("
              + ", ".join(m.name for m in camera_changed)
              + "). Review them, then publish definitions if the camera shape is unchanged.")
        return 1
    if other_changed:
        print("SUMMARY: optional feature modules changed ("
              + ", ".join(m.name for m in other_changed)
              + "). Native camera can still be published; those features need their own review.")
        return 1
    if published_only or defs_only_surfaces:
        print("SUMMARY: covered by published definitions; no hotfix rebuild needed.")
        print("         NOTE: compiled native profiles still lag behind this game build; "
              "update native/profiles/* and verify with --require-compiled before shipping a full Dolly release.")
        return 0
    if server_state == "CHANGED":
        print(f"SUMMARY: build {client_version} matches a reviewed Native Dolly profile "
              "(server.dll changed: legacy Console mode unlocker pin only; Native built-in unhide unaffected).")
        return 0
    print(f"SUMMARY: build {client_version} matches a reviewed Dolly profile; no update needed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
