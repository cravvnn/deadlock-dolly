"""Offline Deadlock update analyzer, symbol verifier, ConVar differ, and ABI 5 emitter.

Inspects an installed Deadlock directory completely offline (<15 seconds),
computes module inventories, resolves and Capstone-verifies shifted RVAs,
signatures, and RTTI vtables across client/engine2/tier0/scenesystem/renderer,
diffs ConVars against ``docs/SUPPORTED_CAMERA_CVARS.json``, and emits an
additive ABI 5 ``definitions.json`` patch.

Strict fail-closed policy: any missing, ambiguous, or structurally changed
symbol raises ``AnalysisError`` with the exact symbol name and reason. Never
guesses an address or silently drops an existing definition entry.

Usage:
    py -3.12 tools/analyze_update.py
    py -3.12 tools/analyze_update.py --game-dir "B:/SteamLibrary/steamapps/common/Deadlock/game"
    py -3.12 tools/analyze_update.py --json
    py -3.12 tools/analyze_update.py --write --definitions definitions.json
"""
from __future__ import annotations

import argparse
import bisect
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import sys
import tempfile
import time
from typing import Any, Iterable

import capstone
import pefile

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

import check_game_update  # noqa: E402
import confetti_offsets  # noqa: E402
from dolly import definitions as dolly_definitions  # noqa: E402

NATIVE_ABI = 5
FORMAT = 1

STEAM_INF = "citadel/steam.inf"
SUPPORTED_CVARS_PATH = ROOT / "docs" / "SUPPORTED_CAMERA_CVARS.json"
DEFAULT_DEFINITIONS_PATH = ROOT / dolly_definitions.DEFINITIONS_PATH

INVENTORY_MODULES: tuple[tuple[str, str], ...] = (
    ("client", "citadel/bin/win64/client.dll"),
    ("engine2", "bin/win64/engine2.dll"),
    ("tier0", "bin/win64/tier0.dll"),
    ("scenesystem", "bin/win64/scenesystem.dll"),
    ("soundsystem", "bin/win64/soundsystem.dll"),
    ("resourcesystem", "bin/win64/resourcesystem.dll"),
    ("rendersystemdx11", "bin/win64/rendersystemdx11.dll"),
    ("filesystem_stdio", "bin/win64/filesystem_stdio.dll"),
    ("meshsystem", "bin/win64/meshsystem.dll"),
    ("server", "citadel/bin/win64/server.dll"),
)

MAP_EDIT_VTABLE_CLASSES: tuple[tuple[str, str], ...] = (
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

CVAR_DISCOVERY_PREFIXES: tuple[str, ...] = (
    "citadel_camera_",
    "r_citadel_",
    "demo_",
    "lb_enable_",
    "sc_disable_",
    "r_depth_of_field",
    "fog_",
    "citadel_hud_",
    "cl_camera_",
    "spec_",
)

FOLLOW_CAPABILITY_PREFIX = "citadel_camera_override_"
FOLLOW_CAPABILITY_SUFFIXES: tuple[str, ...] = (
    "pivot_x_offset",
    "pivot_y_offset",
    "pivot_z_offset",
    "pivot_x_offset_crouching",
    "pivot_y_offset_crouching",
    "pivot_z_offset_crouching",
    "x_offset",
    "y_offset",
    "z_offset",
    "x_worst_case_offset",
    "y_worst_case_offset",
    "z_worst_case_offset",
    "ads_x_offset",
    "ads_y_offset",
    "ads_z_offset",
    "fov",
    "ads_fov",
)
FOLLOW_ENABLED_CVAR = "citadel_camera_overrides_enabled"
FOLLOW_AIM_CVAR = "citadel_camera_spectator_auto_target_view"
OWN_HEALTH_CVAR = "citadel_hud_hide_own_health"

_RIP_MOV_LEA_RE = re.compile(rb"[\x48\x4c][\x89\x8b\x8d][\x05\x0d\x15\x1d\x25\x2d\x35\x3d]")
_RIP_LEA_RE = re.compile(rb"[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]")
_RIP_DISP_RE = re.compile(r"rip ([+-]) 0x([0-9a-f]+)")

_MAIN_VIEW_CALLER_PATTERN = bytes.fromhex(
    "ff 90 88 00 00 00 48 8d 44 24 70 41 c6 86 30 13 00 00 01"
)
_ATTACH_INIT_BYTES = bytes.fromhex("83ec2048833a00488bda488bf9752333d2488bcbe8")
_ENTITY_CONSUMER_PROLOGUE = bytes.fromhex("488bc4488948085741554883ec584c8b2d")
_FOLLOW_TARGET_HELPER_PATTERN = bytes.fromhex("83f9ff0f44ca4863c14d8b04c04d85c074")
_MINIMAP_UPDATE_PREFIX = bytes.fromhex(
    "488bc45553564154415541564157488d68a84881ec20010000448b05"
)
_MINIMAP_RANGE_READ_BYTES = bytes.fromhex("488b8680000000f30f5ef0488b4808")
_FOLLOW_COMPOSITION_PROLOGUE = bytes.fromhex(
    "488bc4488958185556574154415541564157488da818ffffff4881ecb0010000"
)
_FOLLOW_BLEND_PROLOGUE = bytes.fromhex(
    "488bc448895808488970104889781855488d68c84881ec30010000"
)
_GAMEPLAY_WEIGHT_PROLOGUE = bytes.fromhex("48895c2408574883ec40488bd933c9e8")
_GAMEPLAY_SCREEN_KEY_CALL = bytes.fromhex("baaab8dd66e8")
_LIGHT_NORMALIZE_PROLOGUE = bytes.fromhex("488bc4555657488d6c24904881ec70010000f30f104124")
_DROP_UPDATE_PROLOGUE = bytes.fromhex(
    "488bc45355565741574881eca0000000f6829000000002"
)
_DROP_DESTROY_PROLOGUE = bytes.fromhex(
    "40534883ec20488b01488bd94885c0746283b8f800000000"
)
_TIER0_SETTER_PROLOGUE = bytes.fromhex("4c8944241848894c2408555657415441")

_CS_FAST = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
_CS_DETAIL = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
_CS_DETAIL.detail = True


class AnalysisError(RuntimeError):
    """Raised when any required module, symbol, or structural invariant fails."""


class PEImage:
    """In-memory PE64 image loaded once for hashing, RTTI, .pdata, and Capstone checks."""

    def __init__(self, path: Path, data: bytes | None = None):
        self.path = Path(path)
        if data is None:
            try:
                data = self.path.read_bytes()
            except OSError as exc:
                raise AnalysisError(f"cannot read module {self.path}: {exc}") from exc
        self.data = data
        self.sha256 = hashlib.sha256(self.data).hexdigest()
        try:
            self.pe = pefile.PE(data=self.data, fast_load=True)
        except pefile.PEFormatError as exc:
            raise AnalysisError(f"invalid PE image {self.path}: {exc}") from exc
        self.base = int(self.pe.OPTIONAL_HEADER.ImageBase)
        self.image_size = int(self.pe.OPTIONAL_HEADER.SizeOfImage)
        self.timestamp = int(self.pe.FILE_HEADER.TimeDateStamp)
        self.sections: dict[str, tuple[int, int, int, int]] = {}
        self._section_list: list[tuple[int, int, int, int, str]] = []
        for sec in self.pe.sections:
            name = sec.Name.rstrip(b"\x00").decode("ascii", errors="replace")
            tup = (
                int(sec.VirtualAddress),
                int(sec.Misc_VirtualSize),
                int(sec.PointerToRawData),
                int(sec.SizeOfRawData),
            )
            self.sections[name] = tup
            self._section_list.append((*tup, name))
        self._pdata_entries: list[tuple[int, int, int]] | None = None
        self._pdata_begins: list[int] | None = None

    def close(self) -> None:
        self.pe.close()

    def inventory_row(self, relative: str) -> dict[str, Any]:
        return {
            "relative": relative,
            "sha256": self.sha256,
            "size_of_image": self.image_size,
            "size_of_image_hex": hex(self.image_size),
            "timestamp": self.timestamp,
            "timestamp_hex": hex(self.timestamp),
            "file_size": len(self.data),
        }

    def section(self, name: str) -> tuple[int, bytes]:
        if name not in self.sections:
            raise AnalysisError(f"{self.path.name}: missing PE section {name}")
        va, _vs, ptr, rsz = self.sections[name]
        return va, self.data[ptr:ptr + rsz]

    def section_range(self, name: str) -> tuple[int, int]:
        if name not in self.sections:
            raise AnalysisError(f"{self.path.name}: missing PE section {name}")
        va, vs, _ptr, rsz = self.sections[name]
        return va, va + max(vs, rsz)

    def rva_to_off(self, rva: int) -> int | None:
        for va, vs, ptr, rsz, _name in self._section_list:
            if va <= rva < va + max(vs, rsz):
                off = ptr + (rva - va)
                return off if 0 <= off < len(self.data) else None
        return None

    def off_to_rva(self, off: int) -> int | None:
        for va, _vs, ptr, rsz, _name in self._section_list:
            if ptr <= off < ptr + rsz:
                return va + (off - ptr)
        return None

    def read(self, rva: int, size: int) -> bytes:
        off = self.rva_to_off(rva)
        if off is None or off + size > len(self.data):
            raise AnalysisError(f"{self.path.name}: RVA 0x{rva:x}+{size} out of bounds")
        return self.data[off:off + size]

    def u32(self, rva: int) -> int:
        return struct.unpack("<I", self.read(rva, 4))[0]

    def u64(self, rva: int) -> int:
        return struct.unpack("<Q", self.read(rva, 8))[0]

    def read_cstr(self, rva: int, limit: int = 256) -> str | None:
        off = self.rva_to_off(rva)
        if off is None:
            return None
        end = self.data.find(b"\x00", off, min(len(self.data), off + limit))
        if end < 0:
            return None
        try:
            return self.data[off:end].decode("ascii")
        except UnicodeDecodeError:
            return None

    def find_all(self, needle: bytes, section_name: str | None = None) -> list[int]:
        """Return all RVAs matching ``needle`` in the given section (or whole image)."""
        if section_name is not None:
            va, buf = self.section(section_name)
            hits: list[int] = []
            start = 0
            while True:
                idx = buf.find(needle, start)
                if idx < 0:
                    return hits
                hits.append(va + idx)
                start = idx + 1
        hits = []
        start = 0
        while True:
            idx = self.data.find(needle, start)
            if idx < 0:
                return hits
            rva = self.off_to_rva(idx)
            if rva is not None:
                hits.append(rva)
            start = idx + 1

    def pdata_entries(self) -> list[tuple[int, int, int]]:
        if self._pdata_entries is None:
            if ".pdata" not in self.sections:
                self._pdata_entries = []
                self._pdata_begins = []
            else:
                _va, raw = self.section(".pdata")
                usable = len(raw) - (len(raw) % 12)
                entries = [
                    (b, e, u)
                    for b, e, u in struct.iter_unpack("<III", raw[:usable])
                    if b and e > b
                ]
                entries.sort(key=lambda item: item[0])
                self._pdata_entries = entries
                self._pdata_begins = [b for b, _e, _u in entries]
        return self._pdata_entries

    def pdata_begins_set(self) -> set[int]:
        self.pdata_entries()
        return set(self._pdata_begins or ())

    def _unwind_root(self, b: int, e: int, u: int) -> tuple[int, int, int] | None:
        for _ in range(16):
            u_off = self.rva_to_off(u)
            if u_off is None or u_off + 4 > len(self.data):
                return None
            ver_flags, _prolog, count_codes, _ = struct.unpack_from("<BBBB", self.data, u_off)
            if not ((ver_flags >> 3) & 4):
                return (b, e, u)
            codes_padded = (count_codes + 1) & ~1
            chain_off = u_off + 4 + 2 * codes_padded
            if chain_off + 12 > len(self.data):
                return None
            b, e, u = struct.unpack_from("<III", self.data, chain_off)
        return None

    def resolve_pdata_bounds(self, rva: int) -> tuple[int, int] | None:
        entries = self.pdata_entries()
        if not entries:
            return None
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
        fn_start = root[0]
        fn_end = e
        for nb, ne, nu in entries[idx + 1:]:
            if nb != fn_end or self._unwind_root(nb, ne, nu) != root:
                break
            fn_end = ne
        # Also extend if root starts earlier and there are segments between root[0] and idx.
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

    def disasm(self, rva: int, size: int, *, detail: bool = False) -> list[Any]:
        md = _CS_DETAIL if detail else _CS_FAST
        return list(md.disasm(self.read(rva, size), rva))

    def rip_target(self, insn: Any) -> int | None:
        if "rip" not in insn.op_str:
            return None
        match = _RIP_DISP_RE.search(insn.op_str)
        if not match:
            return None
        disp = int(match.group(2), 16) * (1 if match.group(1) == "+" else -1)
        return insn.address + insn.size + disp

    def vtable_slot(self, vtable_rva: int, slot_index: int, *, label: str = "") -> int:
        va = self.u64(vtable_rva + slot_index * 8)
        rva = va - self.base
        t_begin, t_end = self.section_range(".text")
        if not (t_begin <= rva < t_end):
            ctx = f" ({label})" if label else ""
            raise AnalysisError(
                f"{self.path.name}: vtable 0x{vtable_rva:x} slot {slot_index}{ctx} "
                f"points outside .text (0x{rva:x})"
            )
        return rva

    def locate_rtti_vtable(self, class_name: str, *, offset: int = 0) -> int:
        """Resolve an MSVC x64 RTTI vtable RVA uniquely; fail loudly if missing/ambiguous."""
        needle = f".?AV{class_name}@@\x00".encode("ascii")
        name_rvas: list[int] = []
        for sec_name in (".data", ".rdata"):
            if sec_name in self.sections:
                name_rvas.extend(self.find_all(needle, sec_name))
        if not name_rvas:
            raise AnalysisError(f"{self.path.name}: RTTI type name {class_name!r} not found")

        vtable_hits: list[int] = []
        for name_rva in name_rvas:
            td_rva = name_rva - 0x10
            td_packed = struct.pack("<I", td_rva)
            for sec_name in (".rdata", ".data"):
                if sec_name not in self.sections:
                    continue
                for hit_rva in self.find_all(td_packed, sec_name):
                    col_rva = hit_rva - 0xC
                    if col_rva < 0:
                        continue
                    col_off = self.rva_to_off(col_rva)
                    if col_off is None or col_off + 16 > len(self.data):
                        continue
                    sig, col_offset, cd_offset, desc = struct.unpack_from("<IIII", self.data, col_off)
                    if sig != 1 or col_offset != offset or cd_offset != 0 or desc != td_rva:
                        continue
                    col_va = struct.pack("<Q", self.base + col_rva)
                    for vt_sec in (".rdata", ".data"):
                        if vt_sec not in self.sections:
                            continue
                        for ptr_rva in self.find_all(col_va, vt_sec):
                            vtable_hits.append(ptr_rva + 8)

        unique = sorted(set(vtable_hits))
        if not unique:
            raise AnalysisError(f"{self.path.name}: no RTTI vtable found for {class_name!r}")
        if len(unique) > 1:
            raise AnalysisError(
                f"{self.path.name}: ambiguous RTTI vtable for {class_name!r}: "
                + ", ".join(hex(v) for v in unique)
            )
        return unique[0]

    def scan_rip_xrefs(self, targets: set[int]) -> dict[int, list[int]]:
        """Single-pass scan over .text collecting RIP-relative MOV/LEA xrefs to ``targets``."""
        results: dict[int, list[int]] = {t: [] for t in targets}
        if not targets:
            return results
        tva, text = self.section(".text")
        tlen = len(text)
        for m in _RIP_MOV_LEA_RE.finditer(text):
            i = m.start()
            if i + 7 > tlen:
                continue
            disp = struct.unpack_from("<i", text, i + 3)[0]
            tgt = tva + i + 7 + disp
            if tgt in results:
                results[tgt].append(tva + i)
        return results

    def scan_direct_calls(self, callees: set[int]) -> dict[int, list[int]]:
        """Single-pass scan over .text collecting return RVAs of direct E8 calls to ``callees``."""
        results: dict[int, list[int]] = {c: [] for c in callees}
        if not callees:
            return results
        tva, text = self.section(".text")
        tlen = len(text)
        pos = 0
        while True:
            idx = text.find(b"\xe8", pos)
            if idx < 0 or idx + 5 > tlen:
                break
            rel = struct.unpack_from("<i", text, idx + 1)[0]
            tgt = tva + idx + 5 + rel
            if tgt in results:
                results[tgt].append(tva + idx + 5)
            pos = idx + 1
        return results

    def build_masked_signature(self, rva: int, length: int = 0x120) -> tuple[bytes, bytes]:
        """Build a Capstone-derived wildcard signature with 0x01/0x00 mask bytes."""
        raw = self.read(rva, length)
        mask = bytearray(b"\x01" * len(raw))
        for insn in _CS_DETAIL.disasm(raw, rva):
            offset = insn.address - rva
            for op in insn.operands:
                if op.type == capstone.x86.X86_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                    start = offset + insn.disp_offset
                    for idx in range(start, start + insn.disp_size):
                        if 0 <= idx < len(mask):
                            mask[idx] = 0
                if op.type == capstone.x86.X86_OP_IMM and insn.mnemonic in ("call", "jmp"):
                    start = offset + insn.imm_offset
                    for idx in range(start, start + insn.imm_size):
                        if 0 <= idx < len(mask):
                            mask[idx] = 0
        return raw, bytes(mask)


def _require_unique(hits: list[int], label: str) -> int:
    if len(hits) != 1:
        detail = ", ".join(hex(h) for h in hits[:6]) if hits else "none"
        raise AnalysisError(f"{label}: expected 1 unique match, found {len(hits)} ({detail})")
    return hits[0]


def _drop_update_offsets_sane(body: bytes) -> bool:
    """Offline port of native/src/dolly_scene_sandbox.cpp::drop_update_offsets_sane."""
    if len(body) < 0x450:
        return False
    needed = (0xF0, 0xFC, 0x108)
    for disp in needed:
        if struct.pack("<I", disp) not in body[:0x450]:
            return False
    h_pack = struct.pack("<I", 0x12C)
    d_pack = struct.pack("<I", 0x130)
    pos = 0
    while True:
        idx = body.find(h_pack, pos, 0x450)
        if idx < 0:
            return False
        window = body[max(0, idx - 32):min(0x450, idx + 48)]
        if d_pack in window:
            return True
        pos = idx + 1


def locate_game_clock_seconds_offline(client: PEImage) -> dict[str, int] | None:
    """Offline port of native_clock_drift_win.hpp::locate_game_clock_seconds."""
    rva_s, rdata = client.section(".rdata")
    tva, text = client.section(".text")
    tlen = len(text)
    t_begin, t_end = client.section_range(".text")

    gc_rvas: set[int] = set()
    pos = 0
    while True:
        idx = rdata.find(b"\x00game_clock\x00", pos)
        if idx < 0:
            break
        gc_rvas.add(rva_s + idx + 1)
        pos = idx + 1
    if not gc_rvas:
        return None

    xrefs: list[int] = []
    for m in _RIP_LEA_RE.finditer(text):
        i = m.start()
        if i + 7 > tlen:
            continue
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

        def vcall(a: int) -> tuple[int, int] | None:
            if a + 3 <= sz and body[a] == 0xFF and body[a + 1] == 0x50:
                return body[a + 2], a + 3
            if a + 6 <= sz and body[a] == 0xFF and body[a + 1] == 0x90:
                return u32(a + 2), a + 6
            return None

        def jcc(a: int, s_op: int, n_op: int) -> tuple[int, int] | None:
            if a + 2 <= sz and body[a] == s_op:
                dst = a + 2 + struct.unpack_from("<b", body, a + 1)[0]
                if 0 <= dst < sz:
                    return dst, a + 2
            if a + 6 <= sz and body[a] == 0x0F and body[a + 1] == n_op:
                dst = a + 6 + i32(a + 2)
                if 0 <= dst < sz:
                    return dst, a + 6
            return None

        state_off = state_min = after_ret = 0
        pro_lim = min(48, sz)
        for i in range(pro_lim - 3):
            if body[i] == 0x83 and body[i + 1] == 0x79:
                co, cm, ac = body[i + 2], struct.unpack_from("<b", body, i + 3)[0], i + 4
            elif i + 7 <= pro_lim and body[i] == 0x83 and body[i + 1] == 0xB9:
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
                    state_off, state_min, after_ret = co, cm, j + 1
                    break
            if after_ret:
                break
        if not after_ret:
            return None

        eng_ptr = tick_voff = non_demo = 0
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
            if (body[p2:p2 + 3] != b"\x48\x8b\x0d" or body[p2 + 7:p2 + 10] != b"\x48\x8b\x01"
                    or rip(p2, 7) != e1):
                continue
            vc2 = vcall(p2 + 10)
            if not vc2 or vc2[0] == vc1[0] or vc2[1] + 4 > sz or body[vc2[1]:vc2[1] + 2] != b"\x84\xc0":
                continue
            j2 = jcc(vc2[1] + 2, 0x75, 0x85)
            if not j2 or j2[0] != j1[0] or j2[1] + 16 > j1[0]:
                continue
            p4 = j2[1]
            if (body[p4:p4 + 3] != b"\x48\x8b\x0d" or body[p4 + 7:p4 + 10] != b"\x48\x8b\x01"
                    or rip(p4, 7) != e1):
                continue
            vc3 = vcall(p4 + 10)
            if not vc3 or vc3[0] in (vc1[0], vc2[0]) or j1[0] < vc3[1] + 5 or body[j1[0] - 5] != 0xE9:
                continue
            eng_ptr, tick_voff, non_demo = e1, vc3[0], j1[0]
            break
        if not non_demo or sz - non_demo < 64:
            return None

        cvar1 = cvar2 = cvar3 = cvar_fn = 0
        cvar_bool_off = mode_off = 0
        after_cvar1 = 0
        for i in range(non_demo, sz - 11):
            if body[i:i + 3] == b"\x48\x8d\x0d":
                cand = rip(i, 7)
                for j in range(i + 7, min(i + 24, sz - 4)):
                    if body[j] == 0xE8:
                        cvar1 = cand
                        cvar_fn = rip(j, 5)
                        after_cvar1 = j + 5
                        break
                if after_cvar1:
                    break
        if not after_cvar1 or not cvar1 or not cvar_fn:
            return None

        skip_brawl = pos2 = 0
        for i in range(after_cvar1, sz - 13):
            if body[i:i + 3] != b"\x48\x8b\x05":
                continue
            cand2 = rip(i, 7)
            for j in range(i + 7, min(i + 28, sz - 3)):
                if body[j] == 0x80 and body[j + 1] == 0x78 and body[j + 3] == 0x00:
                    bo, ac = body[j + 2], j + 4
                elif j + 7 <= min(i + 28, sz) and body[j] == 0x80 and body[j + 1] == 0xB8 and body[j + 6] == 0x00:
                    bo, ac = u32(j + 2), j + 7
                else:
                    continue
                je = jcc(ac, 0x74, 0x84)
                if bo and je and je[0] > je[1]:
                    cvar2, cvar_bool_off, skip_brawl, pos2 = cand2, bo, je[0], je[1]
                    break
            if skip_brawl:
                break
        if not skip_brawl or not cvar2:
            return None

        for i in range(pos2, skip_brawl - 3):
            if body[i] == 0x83 and body[i + 1] == 0x7B and body[i + 3] == 0x01:
                cm, ac = body[i + 2], i + 4
            elif i + 7 <= skip_brawl and body[i] == 0x83 and body[i + 1] == 0xBB and body[i + 6] == 0x01:
                cm, ac = u32(i + 2), i + 7
            else:
                continue
            jne = jcc(ac, 0x75, 0x85)
            if cm and jne and jne[0] == skip_brawl:
                mode_off = cm
                for k in range(jne[1], skip_brawl - 11):
                    if body[k:k + 3] == b"\x48\x8d\x0d" and body[k + 7] == 0xE8 and rip(k + 7, 5) == cvar_fn:
                        cvar3 = rip(k, 7)
                        break
                break
        if not mode_off or not cvar3:
            return None

        curtime_fn = sub_fn = start_off = 0
        saw_add = saw_sub = False
        for i in range(skip_brawl, sz - 15):
            if not (body[i] == 0x45 and body[i + 1] in (0x33, 0x31) and body[i + 2] == 0xC0):
                continue
            for j in range(i + 3, min(i + 20, sz - 7)):
                if body[j:j + 4] == b"\x48\x8b\xcb\xe8":
                    curtime_fn = rip(j + 3, 5)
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
        if not (curtime_fn and sub_fn and start_off and saw_add and saw_sub):
            return None
        if not (t_begin <= cvar_fn < t_end and t_begin <= curtime_fn < t_end and t_begin <= sub_fn < t_end):
            return None
        for ptr in (eng_ptr, cvar1, cvar2, cvar3):
            if not (0 < ptr < client.image_size):
                return None
        return {
            "fn_rva": fn_rva,
            "game_state_offset": state_off,
            "game_state_min": state_min,
            "game_mode_offset": mode_off,
            "game_start_offset": start_off,
            "cvar_bool_offset": cvar_bool_off,
            "get_playback_tick_vtable_offset": tick_voff,
            "engine_client_ptr_rva": eng_ptr,
            "get_cvar_float_fn": cvar_fn,
            "get_curtime_fn": curtime_fn,
            "sub_gametime_fn": sub_fn,
        }

    found_entry: int | None = None
    found_layout: dict[str, int] | None = None
    for xr in xrefs:
        i = xr - tva
        back = max(0, i - 16)
        for k in range(i, back + 4, -1):
            if text[k - 5] != 0xE8:
                continue
            ct = tva + k + struct.unpack_from("<i", text, k - 4)[0]
            if not (t_begin <= ct < t_end):
                continue
            bounds = client.resolve_pdata_bounds(ct)
            if bounds is None:
                continue
            fb_start, fb_end = bounds
            for j in range(fb_start - tva, fb_end - tva - 4):
                if text[j] != 0xE8:
                    continue
                cal = tva + j + 5 + struct.unpack_from("<i", text, j + 1)[0]
                if not (t_begin <= cal < t_end):
                    continue
                cb = client.resolve_pdata_bounds(cal)
                if cb is None or cb[0] != cal:
                    continue
                cand = parse_body(text[cal - tva:cb[1] - tva], cal)
                if cand is None:
                    continue
                if found_entry is not None and found_entry != cal:
                    return None
                found_entry = cal
                found_layout = cand
    return found_layout


def locate_client_gameplay_effects(
    client: PEImage,
    *,
    local_controller_fn: int | None = None,
) -> dict[str, Any]:
    """Resolve and Capstone-verify all 5 GameplayEffects symbols in client.dll."""
    tva, text = client.section(".text")
    dva, _dsec = client.section(".data")
    d_end = client.section_range(".data")[1]

    # 1. controller singleton in .data whose vtable qword is CCitadelPostProcessingController
    pp_vtable = client.locate_rtti_vtable("CCitadelPostProcessingController")
    ctrl_hits = client.find_all(struct.pack("<Q", client.base + pp_vtable), ".data")
    controller_rva = _require_unique(ctrl_hits, "gameplay_effects.controller")

    # 2. option & screen_caller via unique mov edx, 0x66ddb8aa; call option
    scr_hits = client.find_all(_GAMEPLAY_SCREEN_KEY_CALL, ".text")
    scr_ins = _require_unique(scr_hits, "gameplay_effects.screen_caller")
    rel_opt = struct.unpack_from("<i", text, scr_ins - tva + 6)[0]
    screen_caller_rva = scr_ins + 10
    option_rva = screen_caller_rva + rel_opt
    opt_insns = client.disasm(option_rva, 24)
    if (len(opt_insns) < 3 or opt_insns[0].mnemonic != "movd"
            or opt_insns[1].mnemonic != "lea" or "rip" not in opt_insns[1].op_str
            or opt_insns[2].mnemonic != "pshufd"):
        raise AnalysisError(
            f"gameplay_effects.option @ 0x{option_rva:x}: Capstone prologue mismatch"
        )

    # 3. weight function (prologue + calls local_controller_fn if provided)
    wt_candidates = client.find_all(_GAMEPLAY_WEIGHT_PROLOGUE, ".text")
    if local_controller_fn is not None:
        wt_candidates = [
            h for h in wt_candidates
            if (h + 15 + 5 + struct.unpack_from("<i", text, h - tva + 16)[0]) == local_controller_fn
        ]
    weight_rva = _require_unique(wt_candidates, "gameplay_effects.weight")
    wt_insns = client.disasm(weight_rva, 32)
    if (len(wt_insns) < 6 or wt_insns[0].mnemonic != "mov"
            or wt_insns[2].mnemonic != "sub" or wt_insns[5].mnemonic != "call"):
        raise AnalysisError(
            f"gameplay_effects.weight @ 0x{weight_rva:x}: Capstone prologue mismatch"
        )

    # 4. weight_caller: disambiguate direct callers of weight by post-call movss [rsp+...], xmm0
    callers = client.scan_direct_calls({weight_rva})[weight_rva]
    matched_callers: list[int] = []
    for ret_rva in callers:
        post = client.disasm(ret_rva, 24)
        if any(ins.mnemonic == "movss" and "xmm0" in ins.op_str and "rsp" in ins.op_str for ins in post[:4]):
            matched_callers.append(ret_rva)
    weight_caller_rva = _require_unique(matched_callers, "gameplay_effects.weight_caller")

    if not (dva <= controller_rva < d_end):
        raise AnalysisError(f"gameplay_effects.controller 0x{controller_rva:x} outside .data")

    return {
        "controller": controller_rva,
        "controller_vtable": pp_vtable,
        "weight": weight_rva,
        "weight_caller": weight_caller_rva,
        "option": option_rva,
        "screen_caller": screen_caller_rva,
    }


def locate_client_normalizers(client: PEImage) -> dict[str, int]:
    """Resolve and Capstone-verify CLightObjectDesc::Normalize + drop-shadow pair."""
    light_rva = _require_unique(
        client.find_all(_LIGHT_NORMALIZE_PROLOGUE, ".text"),
        "client_normalizers.light_normalize",
    )
    ln_insns = client.disasm(light_rva, 0x50)
    if not any(ins.mnemonic == "movss" and "[rcx + 0x24]" in ins.op_str for ins in ln_insns[:12]):
        raise AnalysisError(
            f"client_normalizers.light_normalize @ 0x{light_rva:x}: missing [rcx+0x24] read"
        )
    if not any(ins.mnemonic == "and" and "0xfffffff8" in ins.op_str for ins in ln_insns[:25]):
        raise AnalysisError(
            f"client_normalizers.light_normalize @ 0x{light_rva:x}: missing flag mask instruction"
        )

    drop_update_rva = _require_unique(
        client.find_all(_DROP_UPDATE_PROLOGUE, ".text"),
        "client_normalizers.drop_update",
    )
    if not _drop_update_offsets_sane(client.read(drop_update_rva, 0x450)):
        raise AnalysisError(
            f"client_normalizers.drop_update @ 0x{drop_update_rva:x}: "
            "CShadowDecalSceneObject field offsets (+0xF0/+0xFC/+0x108/+0x12C/+0x130) failed check"
        )

    drop_destroy_rva = _require_unique(
        client.find_all(_DROP_DESTROY_PROLOGUE, ".text"),
        "client_normalizers.drop_destroy",
    )
    return {
        "light_normalize": light_rva,
        "drop_update": drop_update_rva,
        "drop_destroy": drop_destroy_rva,
    }


def analyze_engine(engine: PEImage) -> dict[str, Any]:
    """Resolve and Capstone-verify engine2.dll layout, vtables, and ApplyClockDrift."""
    demo_table = engine.locate_rtti_vtable("CDemoPlayer")
    engine_table = engine.locate_rtti_vtable("CEngineClient")
    demo_file_table = engine.locate_rtti_vtable("CDemoFile")
    disk_buf_table = engine.locate_rtti_vtable("CDiskDemoBuffer")
    mem_buf_table = engine.locate_rtti_vtable("CRealMemoryDemoBuffer")

    tick = engine.vtable_slot(demo_table, 3, label="CDemoPlayer::GetPlaybackTick")
    playing = engine.vtable_slot(demo_table, 11, label="CDemoPlayer::IsPlayingDemo")
    paused = engine.vtable_slot(demo_table, 12, label="CDemoPlayer::IsDemoPaused")
    seeking = engine.vtable_slot(demo_table, 14, label="CDemoPlayer::IsSkipping")
    active = engine.vtable_slot(engine_table, 42, label="CEngineClient::IsPlayingDemo")
    filename = engine.vtable_slot(engine_table, 43, label="CEngineClient::GetDemoFilename")

    # Capstone-verify playing() returns a byte flag from `this`
    play_insns = engine.disasm(playing, 16)
    if not (len(play_insns) >= 2 and play_insns[0].mnemonic == "movzx" and play_insns[1].mnemonic == "ret"):
        raise AnalysisError(f"engine2.playing @ 0x{playing:x}: unexpected Capstone shape")

    # Capstone-extract demo_global from active() (CEngineClient::IsPlayingDemo):
    #   cmp qword ptr [rip + ...], 0
    #   je ...
    #   mov rcx, qword ptr [rip + disp]  -> demo_global
    #   mov rax, qword ptr [rcx]
    #   jmp qword ptr [rax + 0x58]       -> slot 11 (playing)
    act_insns = engine.disasm(active, 0x30)
    demo_global: int | None = None
    saw_slot11_jmp = False
    for ins in act_insns:
        if ins.mnemonic == "mov" and ins.op_str.startswith("rcx, qword ptr [rip"):
            tgt = engine.rip_target(ins)
            if tgt is not None:
                demo_global = tgt
        if ins.mnemonic == "jmp" and "[rax + 0x58]" in ins.op_str:
            saw_slot11_jmp = True
            break
    if demo_global is None or not saw_slot11_jmp:
        raise AnalysisError(
            f"engine2.active @ 0x{active:x}: could not Capstone-verify demo_global -> slot 11 jump"
        )

    cd_state, cd_detail = check_game_update.check_clock_drift_pattern(engine.path)
    if cd_state != "ok":
        raise AnalysisError(f"engine2.ApplyClockDrift: {cd_detail.strip() or cd_state}")

    return {
        "sha256": engine.sha256,
        "image_size": engine.image_size,
        "timestamp": engine.timestamp,
        "layout": {
            "demo_global": demo_global,
            "demo_table": demo_table,
            "engine_table": engine_table,
            "playing": playing,
            "active": active,
            "paused": paused,
            "seeking": seeking,
            "tick": tick,
            "filename": filename,
        },
        "extra_vtables": {
            "demo_file_table": demo_file_table,
            "disk_demo_buffer": disk_buf_table,
            "memory_demo_buffer": mem_buf_table,
        },
        "clock_drift": {"state": cd_state, "detail": cd_detail.strip()},
    }


def analyze_tier0(tier0: PEImage) -> dict[str, Any]:
    """Resolve and Capstone-verify tier0.dll CCvar vtable, slots, SetValue, and season2_types."""
    table = tier0.locate_rtti_vtable("CCvar")
    find_rva = tier0.vtable_slot(table, 11, label="CCvar::FindConVar")
    data_slot = 41
    data_rva = tier0.vtable_slot(table, data_slot, label="CCvar::GetConVarData")

    begins = tier0.pdata_begins_set()
    setter_hits = [
        h for h in tier0.find_all(_TIER0_SETTER_PROLOGUE, ".text")
        if h in begins
    ]
    setter_rva = _require_unique(setter_hits, "tier0.SetValue")

    # Capstone-verify SetValue reads type int16 at [r14 + 0x28] and loads the
    # type descriptor table via `lea r8, [rip + disp]` (stride 0x58).
    setter_insns = tier0.disasm(setter_rva, 0x80)
    type_table_rva: int | None = None
    saw_type_offset = False
    saw_stride_58 = False
    for ins in setter_insns:
        if ins.mnemonic == "lea" and ins.op_str.startswith("r8, [rip"):
            type_table_rva = tier0.rip_target(ins)
        if ins.mnemonic == "movsx" and "[r14 + 0x28]" in ins.op_str:
            saw_type_offset = True
        if ins.mnemonic == "imul" and "0x58" in ins.op_str:
            saw_stride_58 = True
    if type_table_rva is None or not saw_type_offset or not saw_stride_58:
        raise AnalysisError(
            f"tier0.SetValue @ 0x{setter_rva:x}: Capstone verification of type table/offsets failed"
        )

    type_names: dict[int, str] = {}
    for idx in range(16):
        ptr_va = tier0.u64(type_table_rva + idx * 0x58)
        name = tier0.read_cstr(ptr_va - tier0.base, 32)
        if name:
            type_names[idx] = name

    if (type_names.get(0) == "bool" and type_names.get(5) == "int32"
            and type_names.get(9) == "float32" and type_names.get(14) == "vector3"):
        season2_types = True
    elif (type_names.get(0) == "bool" and type_names.get(3) == "int32"
            and type_names.get(7) == "float32"):
        season2_types = False
    else:
        raise AnalysisError(
            f"tier0.season2_types: unexpected ConVar type descriptor table at 0x{type_table_rva:x}: "
            f"{type_names}"
        )

    return {
        "sha256": tier0.sha256,
        "image_size": tier0.image_size,
        "timestamp": tier0.timestamp,
        "layout": {
            "table": table,
            "setter": setter_rva,
            "find": find_rva,
            "data": data_rva,
            "data_slot": data_slot,
            "extended": True,
            "season2_types": season2_types,
        },
        "type_table_rva": type_table_rva,
        "type_names": type_names,
    }


def analyze_scenesystem(scene: PEImage) -> dict[str, Any]:
    """Resolve all 10 Map Edit RTTI vtables and verify lighting ConVars in scenesystem.dll."""
    vtables: dict[str, int] = {}
    for class_name, _const_name in MAP_EDIT_VTABLE_CLASSES:
        vtables[class_name] = scene.locate_rtti_vtable(class_name)

    scene_system_vt = scene.locate_rtti_vtable("CSceneSystem")
    scene_world_vt = scene.locate_rtti_vtable("CSceneWorld")

    _rva_s, rdata = scene.section(".rdata")
    missing_cvars = [
        name for name in MAP_EDIT_LIGHTING_CVARS
        if (b"\x00" + name.encode("ascii") + b"\x00") not in rdata
    ]
    if missing_cvars:
        raise AnalysisError(
            f"scenesystem.dll: missing Map Edit lighting ConVar string(s): {', '.join(missing_cvars)}"
        )

    return {
        "sha256": scene.sha256,
        "image_size": scene.image_size,
        "timestamp": scene.timestamp,
        "scene_system_vtable": scene_system_vt,
        "scene_world_vtable": scene_world_vt,
        "map_edit_vtables": vtables,
        "lighting_cvars_present": list(MAP_EDIT_LIGHTING_CVARS),
    }


def analyze_client(
    client: PEImage,
    *,
    renderer: PEImage | None = None,
    resource_info: dict[str, Any] | None = None,
    tier0_info: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Resolve and Capstone-verify all client.dll camera, runtime, and locator symbols."""
    tva, text = client.section(".text")
    rva_s, rdata = client.section(".rdata")
    dva, _dsec = client.section(".data")
    d_end = client.section_range(".data")[1]

    # --- 1. Camera (CViewRender + ClientModeCitadelNormal + CSource2Client) ---
    primary_vtable = client.locate_rtti_vtable("CViewRender")
    main_view_setup = client.vtable_slot(primary_vtable, 0x88 // 8, label="CViewRender::MainViewSetup")
    setup_prologue = client.read(main_view_setup, 32)
    client_mode_vtable = client.locate_rtti_vtable("ClientModeCitadelNormal")
    view_setup_delegate = client.vtable_slot(
        client_mode_vtable, 0x78 // 8, label="ClientModeCitadelNormal::OverrideView"
    )
    source2_client_vtable = client.locate_rtti_vtable("CSource2Client")
    set_globals_fn = client.vtable_slot(source2_client_vtable, 11, label="CSource2Client::SetGlobals")

    # Capstone-verify main_view_setup: delegate call [rdx + 0x78], engine_client load
    # right before virtual call [rax + 0x2c0], and revision-1 origin/angles offsets (+0x4b0/+0x4c8).
    setup_bounds = client.resolve_pdata_bounds(main_view_setup)
    setup_len = (setup_bounds[1] - setup_bounds[0]) if setup_bounds else 0x100
    setup_insns = client.disasm(main_view_setup, min(setup_len, 0x120))
    if (len(setup_insns) < 6 or setup_insns[0].mnemonic != "mov"
            or setup_insns[2].mnemonic != "push" or setup_insns[3].mnemonic != "sub"):
        raise AnalysisError(
            f"client.main_view_setup @ 0x{main_view_setup:x}: unexpected Capstone prologue"
        )
    saw_delegate_slot = False
    saw_origin_cache = False
    saw_angles_cache = False
    engine_client_candidates: list[int] = []
    last_rcx_rip: int | None = None
    for ins in setup_insns:
        if ins.mnemonic == "mov" and "[rdx + 0x78]" in ins.op_str:
            saw_delegate_slot = True
        if ins.mnemonic == "mov" and ins.op_str.startswith("rcx, qword ptr [rip"):
            last_rcx_rip = client.rip_target(ins)
        if ins.mnemonic == "call" and "[rax + 0x2c0]" in ins.op_str and last_rcx_rip is not None:
            engine_client_candidates.append(last_rcx_rip)
            last_rcx_rip = None
        if ins.mnemonic == "movsd" and "[rsi + 0x4b0]" in ins.op_str:
            saw_origin_cache = True
        if ins.mnemonic == "movsd" and "[rsi + 0x4c8]" in ins.op_str:
            saw_angles_cache = True
    if not saw_delegate_slot or not saw_origin_cache or not saw_angles_cache:
        raise AnalysisError(
            f"client.main_view_setup @ 0x{main_view_setup:x}: "
            f"camera_layout_revision=1 shape check failed "
            f"(delegate={saw_delegate_slot}, origin={saw_origin_cache}, angles={saw_angles_cache})"
        )
    engine_client = _require_unique(engine_client_candidates, "client.engine_client")

    # Capstone-verify main_view_caller: unique `call qword ptr [rax + 0x88]` followed by
    # `lea rax, [rsp + 0x70]; mov byte ptr [r14 + 0x1330], 1`.
    caller_site = _require_unique(
        client.find_all(_MAIN_VIEW_CALLER_PATTERN, ".text"),
        "client.main_view_caller",
    )
    caller_insns = client.disasm(caller_site, 24)
    if not (len(caller_insns) >= 3 and caller_insns[0].mnemonic == "call"
            and "[rax + 0x88]" in caller_insns[0].op_str):
        raise AnalysisError(f"client.main_view_caller @ 0x{caller_site:x}: Capstone mismatch")
    main_view_caller = caller_site + caller_insns[0].size

    # Capstone-verify SetGlobals -> globals pointer
    sg_insns = client.disasm(set_globals_fn, 0x50)
    saw_tick_imm = False
    globals_candidates: list[int] = []
    for ins in sg_insns:
        if ins.mnemonic == "mov" and "0x3c888889" in ins.op_str:
            saw_tick_imm = True
        if ins.mnemonic == "mov" and ins.op_str.endswith(", rdx") and "[rip" in ins.op_str:
            tgt = client.rip_target(ins)
            if tgt is not None:
                globals_candidates.append(tgt)
    if not saw_tick_imm:
        raise AnalysisError(f"client.SetGlobals @ 0x{set_globals_fn:x}: missing 0x3c888889 tick store")
    globals_rva = _require_unique(globals_candidates, "client.globals")

    # Capstone-verify view_setup_delegate writes [rdx + 0x4fc] = 1
    del_insns = client.disasm(view_setup_delegate, 0x40)
    if not any(ins.mnemonic == "mov" and "[rdx + 0x4fc], 1" in ins.op_str for ins in del_insns[:12]):
        raise AnalysisError(
            f"client.view_setup_delegate @ 0x{view_setup_delegate:x}: unexpected delegate prologue"
        )

    cam_sig, cam_mask = client.build_masked_signature(main_view_setup, 0x120)

    # --- 2. RTTI vtables across Preload, ReplayCamera, FollowTarget, AttachRuntime ---
    preload_mgr_vt = client.locate_rtti_vtable("CCitadelGameAssetPrewarmSystem")
    preload_intro_vt = client.locate_rtti_vtable("CCitadel_Hud_Hideout")
    rc_mgr_vt = client.locate_rtti_vtable("CCitadelCameraManager")
    rc_cam_vt = client.locate_rtti_vtable("CCitadel_ThirdPersonCamera")
    rc_rules_vt = client.locate_rtti_vtable("C_CitadelGameRules")
    rc_hud_vt = client.locate_rtti_vtable("CCitadel_Hud_Main")
    minimap_vt = client.locate_rtti_vtable("CHudMinimap")
    ft_controller_vt = client.locate_rtti_vtable("CCitadelPlayerController")
    ft_controller_final_vt = client.locate_rtti_vtable(
        "NetworkVar_m_PlayerDataGlobal@CCitadelPlayerController"
    )
    ft_observer_pawn_vt = client.locate_rtti_vtable("C_CitadelObserverPawn")
    ft_player_pawn_vt = client.locate_rtti_vtable("C_CitadelPlayerPawn")
    ft_familiar_vt = client.locate_rtti_vtable("CCitadelFamiliarClonePlayerPawn")
    ft_services_vt0 = client.locate_rtti_vtable("CCitadelPlayer_ObserverServices")
    ft_services_vt1 = client.locate_rtti_vtable("CPlayer_ObserverServices")
    attach_entity_vt = client.locate_rtti_vtable("CGameEntitySystem")

    # --- 3. Single-pass RIP xref scan for vtable ctors/dtors + all 20 FollowCapabilities ConVars ---
    cvar_str_to_name: dict[int, str] = {}
    all_fc_cvars = [FOLLOW_ENABLED_CVAR, FOLLOW_AIM_CVAR, OWN_HEALTH_CVAR] + [
        FOLLOW_CAPABILITY_PREFIX + s for s in FOLLOW_CAPABILITY_SUFFIXES
    ]
    for cn in all_fc_cvars:
        needle = b"\x00" + cn.encode("ascii") + b"\x00"
        idx = rdata.find(needle)
        if idx < 0:
            raise AnalysisError(f"client.FollowCapabilities: ConVar string {cn!r} not found in .rdata")
        cvar_str_to_name[rva_s + idx + 1] = cn

    xref_targets = {
        preload_intro_vt,
        rc_mgr_vt,
        rc_rules_vt,
        rc_hud_vt,
        *cvar_str_to_name.keys(),
    }
    xrefs = client.scan_rip_xrefs(xref_targets)

    # Preload.MANAGER: unique static object in .data with vtable qword == base + preload_mgr_vt
    preload_mgr = _require_unique(
        client.find_all(struct.pack("<Q", client.base + preload_mgr_vt), ".data"),
        "preload.manager",
    )

    # Preload.RESOURCE_GLOBAL: RenderHardwareConfig002 entry in .rdata interface table
    rhc_idx = rdata.find(b"\x00RenderHardwareConfig002\x00")
    if rhc_idx < 0:
        raise AnalysisError("preload.resource_global: 'RenderHardwareConfig002' string not found")
    rhc_str_va = struct.pack("<Q", client.base + rva_s + rhc_idx + 1)
    rhc_entries = client.find_all(rhc_str_va, ".rdata")
    rhc_entry = _require_unique(rhc_entries, "preload.resource_global interface table entry")
    preload_resource_global = client.u64(rhc_entry + 8) - client.base
    if not (dva <= preload_resource_global < d_end):
        raise AnalysisError(
            f"preload.resource_global 0x{preload_resource_global:x} outside .data"
        )

    # Preload.INTRO_GLOBAL: `mov [rip+disp], rsi` in CCitadel_Hud_Hideout ctor
    intro_global_hits: list[int] = []
    for xr in xrefs[preload_intro_vt]:
        for ins in client.disasm(xr, 0x80):
            if ins.mnemonic == "mov" and ins.op_str.endswith(", rsi") and "[rip" in ins.op_str:
                tgt = client.rip_target(ins)
                if tgt is not None and dva <= tgt < d_end:
                    intro_global_hits.append(tgt)
    preload_intro_global = _require_unique(sorted(set(intro_global_hits)), "preload.intro_global")

    # Renderer hardware config vtable & query slot (if rendersystemdx11.dll provided)
    preload_resource_vt: int | None = None
    preload_resource_query: int | None = None
    if renderer is not None:
        preload_resource_vt = renderer.locate_rtti_vtable("CRenderHardwareConfig")
        preload_resource_query = renderer.vtable_slot(
            preload_resource_vt, 0xC0 // 8, label="CRenderHardwareConfig::Query"
        )

    # ReplayCamera.MANAGER: atexit dtor storing CCitadelCameraManager vtable directly to global
    rc_mgr_hits: list[int] = []
    for xr in xrefs[rc_mgr_vt]:
        insns = client.disasm(xr, 0x20)
        if (len(insns) >= 2 and insns[0].mnemonic == "lea" and insns[1].mnemonic == "mov"
                and insns[1].op_str.startswith("qword ptr [rip") and insns[1].op_str.endswith(", rax")):
            tgt = client.rip_target(insns[1])
            if tgt is not None and dva <= tgt < d_end:
                rc_mgr_hits.append(tgt)
    rc_manager = _require_unique(sorted(set(rc_mgr_hits)), "replay_camera.manager")

    # ReplayCamera.RULES_GLOBAL: C_CitadelGameRules ctor calls C_GameRules base ctor which stores rbx -> RULES_GLOBAL
    rules_global_hits: list[int] = []
    for xr in xrefs[rc_rules_vt]:
        # Look backward up to 0x20 bytes for direct call to base ctor
        for ins in client.disasm(xr - 0x18, 0x18):
            if ins.mnemonic == "call" and ins.op_str.startswith("0x"):
                base_ctor = int(ins.op_str, 16)
                for bins in client.disasm(base_ctor, 0xA0):
                    if bins.mnemonic == "mov" and bins.op_str.endswith(", rbx") and "[rip" in bins.op_str:
                        tgt = client.rip_target(bins)
                        if tgt is not None and dva <= tgt < d_end:
                            rules_global_hits.append(tgt)
    rc_rules_global = _require_unique(sorted(set(rules_global_hits)), "replay_camera.rules_global")

    # ReplayCamera.HUD_ROOT: CCitadel_Hud_Main ctor stores r14 -> HUD_ROOT
    hud_root_hits: list[int] = []
    for xr in xrefs[rc_hud_vt]:
        for ins in client.disasm(xr, 0x350):
            if ins.mnemonic == "mov" and ins.op_str.endswith(", r14") and "[rip" in ins.op_str:
                tgt = client.rip_target(ins)
                if tgt is not None and dva <= tgt < d_end:
                    hud_root_hits.append(tgt)
    rc_hud_root = _require_unique(sorted(set(hud_root_hits)), "replay_camera.hud_root")

    # MinimapGuard: minimap_update, minimap_range_read, minimap_callers
    minimap_update = _require_unique(
        client.find_all(_MINIMAP_UPDATE_PREFIX, ".text"),
        "minimap.minimap_update",
    )
    mm_bounds = client.resolve_pdata_bounds(minimap_update)
    mm_len = (mm_bounds[1] - mm_bounds[0]) if mm_bounds else 0x2000
    mm_body = client.read(minimap_update, mm_len)
    rr_offsets: list[int] = []
    pos = 0
    while True:
        idx = mm_body.find(_MINIMAP_RANGE_READ_BYTES, pos)
        if idx < 0:
            break
        rr_offsets.append(minimap_update + idx)
        pos = idx + 1
    minimap_range_read = _require_unique(rr_offsets, "minimap.minimap_range_read")
    rr_insns = client.disasm(minimap_range_read, 15)
    if not (len(rr_insns) >= 3 and rr_insns[0].mnemonic == "mov"
            and "[rsi + 0x80]" in rr_insns[0].op_str and rr_insns[1].mnemonic == "divss"):
        raise AnalysisError(
            f"minimap.minimap_range_read @ 0x{minimap_range_read:x}: Capstone mismatch"
        )
    minimap_callers = sorted(client.scan_direct_calls({minimap_update})[minimap_update])
    if not minimap_callers:
        raise AnalysisError(f"minimap.minimap_callers: no direct callers to 0x{minimap_update:x}")

    # --- 4. AttachRuntime ---
    attach_init_hit = _require_unique(
        client.find_all(_ATTACH_INIT_BYTES, ".text"),
        "attach_runtime.initializer",
    )
    attach_initializer = attach_init_hit
    if client.read(attach_initializer, len(_ATTACH_INIT_BYTES)) != _ATTACH_INIT_BYTES:
        raise AnalysisError(
            f"attach_runtime.initializer bytes mismatch at 0x{attach_initializer:x}"
        )
    # Dual cross-verification of entity_global: consumer prologue + leaf setter
    cons_hit = _require_unique(
        client.find_all(_ENTITY_CONSUMER_PROLOGUE, ".text"),
        "attach_runtime.entity_global (consumer)",
    )
    cons_disp = struct.unpack_from("<i", text, cons_hit - tva + len(_ENTITY_CONSUMER_PROLOGUE))[0]
    entity_global_cons = cons_hit + len(_ENTITY_CONSUMER_PROLOGUE) + 4 + cons_disp

    leaf_hits: list[int] = []
    pos = 0
    while True:
        idx = text.find(b"\x48\x89\x11\x48\x8b\x05", pos)
        if idx < 0:
            break
        if (idx + 25 <= len(text)
                and text[idx + 10:idx + 20] == bytes.fromhex("48894108488bc148890d")
                and text[idx + 24] == 0xC3):
            d1 = struct.unpack_from("<i", text, idx + 6)[0]
            d2 = struct.unpack_from("<i", text, idx + 20)[0]
            t1 = tva + idx + 10 + d1
            t2 = tva + idx + 24 + d2
            if t1 == t2:
                leaf_hits.append(t1)
        pos = idx + 1
    entity_global_leaf = _require_unique(leaf_hits, "attach_runtime.entity_global (setter)")
    if entity_global_cons != entity_global_leaf:
        raise AnalysisError(
            f"attach_runtime.entity_global mismatch: consumer=0x{entity_global_cons:x} "
            f"vs setter=0x{entity_global_leaf:x}"
        )
    attach_entity_global = entity_global_cons

    # --- 5. FollowTarget ---
    ft_hit = _require_unique(
        client.find_all(_FOLLOW_TARGET_HELPER_PATTERN, ".text"),
        "follow_target.local_pawn_helper",
    )
    ft_fn_start = ft_hit - 9
    ft_insns = client.disasm(ft_fn_start, 0x80)
    ft_controller: int | None = None
    ft_entity_list: int | None = None
    saw_pawn_off = False
    saw_stride = False
    for ins in ft_insns:
        if ins.mnemonic == "lea" and ins.op_str.startswith("r8, [rip"):
            ft_controller = client.rip_target(ins)
        if ins.mnemonic == "mov" and ins.op_str.startswith("r9, qword ptr [rip"):
            ft_entity_list = client.rip_target(ins)
        if ins.mnemonic == "mov" and "[r8 + 0x6bc]" in ins.op_str:
            saw_pawn_off = True
        if ins.mnemonic == "imul" and "0x70" in ins.op_str:
            saw_stride = True
    if ft_controller is None or ft_entity_list is None or not saw_pawn_off or not saw_stride:
        raise AnalysisError(
            f"follow_target @ 0x{ft_fn_start:x}: Capstone verification failed "
            f"(controller={ft_controller}, entity_list={ft_entity_list}, "
            f"pawn_off={saw_pawn_off}, stride={saw_stride})"
        )

    # Locate local_controller_fn right above ft_fn_start (for GameplayEffects weight check)
    local_controller_fn: int | None = None
    for back in range(0x10, 0x40):
        cand = ft_fn_start - back
        c_insns = client.disasm(cand, 0x20)
        if (len(c_insns) >= 6 and c_insns[0].mnemonic == "xor"
                and c_insns[4].mnemonic == "lea" and client.rip_target(c_insns[4]) == ft_controller
                and c_insns[6].mnemonic == "ret"):
            local_controller_fn = cand
            break

    # Schema offset: C_BasePlayerPawn.m_pObserverServices + independent getter verification
    obs_str_idx = rdata.find(b"\x00m_pObserverServices\x00")
    if obs_str_idx < 0:
        raise AnalysisError("follow_target: 'm_pObserverServices' string not found in .rdata")
    obs_str_va = struct.pack("<Q", client.base + rva_s + obs_str_idx + 1)
    obs_rec = _require_unique(
        client.find_all(obs_str_va, ".data"),
        "follow_target.m_pObserverServices schema record",
    )
    observer_services_offset = client.u32(obs_rec + 16)
    getter_f0 = (
        bytes.fromhex("488b89") + struct.pack("<I", observer_services_offset)
        + bytes.fromhex("488b0148ffa0f0000000")
    )
    getter_100 = (
        bytes.fromhex("488b89") + struct.pack("<I", observer_services_offset)
        + bytes.fromhex("488b0148ffa000010000")
    )
    if not client.find_all(getter_f0, ".text") or not client.find_all(getter_100, ".text"):
        raise AnalysisError(
            f"follow_target.observer_services_offset 0x{observer_services_offset:x}: "
            "independent typed getters (+0xf0/+0x100) not confirmed in .text"
        )

    ft_controller_predicate = client.vtable_slot(ft_controller_vt, 0x4E8 // 8, label="CONTROLLER_PREDICATE")
    ft_observer_predicate = client.vtable_slot(ft_observer_pawn_vt, 0x500 // 8, label="OBSERVER_PREDICATE")
    ft_player_predicate = client.vtable_slot(ft_player_pawn_vt, 0x4E0 // 8, label="PLAYER_PREDICATE")
    ft_player_data_predicate = client.vtable_slot(ft_player_pawn_vt, 0xAE0 // 8, label="PLAYER_DATA_PREDICATE")
    ft_get_observer_mode = client.vtable_slot(ft_services_vt0, 0xF0 // 8, label="GET_OBSERVER_MODE")
    ft_get_observer_target = client.vtable_slot(ft_services_vt0, 0x100 // 8, label="GET_OBSERVER_TARGET")

    # --- 6. FollowCapabilities ConVarRefs ---
    fc_resolved: dict[str, int] = {}
    for str_rva, cn in cvar_str_to_name.items():
        cand_refs: set[int] = set()
        for xr in xrefs[str_rva]:
            off_in_text = xr - tva
            for delta in range(-0x20, 0x20):
                j = off_in_text + delta
                if 0 <= j and j + 7 <= len(text) and text[j:j + 3] == b"\x48\x8d\x0d":
                    d2 = struct.unpack_from("<i", text, j + 3)[0]
                    ref_rva = tva + j + 7 + d2
                    if dva <= ref_rva < d_end:
                        cand_refs.add(ref_rva)
        fc_resolved[cn] = _require_unique(sorted(cand_refs), f"follow_capabilities.{cn}")

    # --- 7. FollowAnchor ---
    fa_composition = _require_unique(
        client.find_all(_FOLLOW_COMPOSITION_PROLOGUE, ".text"),
        "follow_anchor.composition",
    )
    comp_bounds = client.resolve_pdata_bounds(fa_composition)
    if comp_bounds is None:
        raise AnalysisError(f"follow_anchor.composition @ 0x{fa_composition:x}: missing .pdata bounds")
    comp_start, comp_end = comp_bounds
    blend_candidates = set(client.find_all(_FOLLOW_BLEND_PROLOGUE, ".text"))
    if not blend_candidates:
        raise AnalysisError("follow_anchor.blend: prologue not found")
    comp_insns = client.disasm(comp_start, comp_end - comp_start)
    all_blend_calls: list[tuple[int, int, int]] = []
    for idx, ins in enumerate(comp_insns):
        if ins.mnemonic == "call" and ins.op_str.startswith("0x"):
            target = int(ins.op_str, 16)
            if target in blend_candidates:
                all_blend_calls.append((idx, target, ins.address + ins.size))
    blend_targets = sorted({target for _idx, target, _ret in all_blend_calls})
    fa_blend = _require_unique(blend_targets, "follow_anchor.blend")
    # Disambiguate the primary blend call site: preceded by `movss xmm0, [rdi + 0x158]`
    # and followed immediately by `comiss`.
    fa_caller_hits: list[int] = []
    for idx, target, ret_rva in all_blend_calls:
        if target != fa_blend:
            continue
        prev_window = comp_insns[max(0, idx - 6):idx]
        next_ins = comp_insns[idx + 1] if idx + 1 < len(comp_insns) else None
        has_blend_weight_load = any(
            p.mnemonic == "movss" and "[rdi + 0x158]" in p.op_str for p in prev_window
        )
        if has_blend_weight_load and next_ins is not None and next_ins.mnemonic == "comiss":
            fa_caller_hits.append(ret_rva)
    fa_blend_caller = _require_unique(fa_caller_hits, "follow_anchor.blend_caller")

    # --- 8. Runtime-located client tables ---
    try:
        confetti_row = confetti_offsets.scan(client.path)
    except ValueError as exc:
        raise AnalysisError(f"confetti: {exc}") from exc

    gameplay_effects = locate_client_gameplay_effects(
        client, local_controller_fn=local_controller_fn
    )
    client_normalizers = locate_client_normalizers(client)
    game_clock = locate_game_clock_seconds_offline(client)
    if game_clock is None:
        raise AnalysisError("client.GetGameClockSeconds: pattern/layout not uniquely resolved")

    return {
        "sha256": client.sha256,
        "image_size": client.image_size,
        "timestamp": client.timestamp,
        "camera": {
            "primary_vtable": primary_vtable,
            "main_view_setup": main_view_setup,
            "main_view_caller": main_view_caller,
            "globals": globals_rva,
            "engine_client": engine_client,
            "render_fraction": 0x38,
            "camera_layout_revision": 1,
            "view_setup_delegate": view_setup_delegate,
            "client_mode_vtable": client_mode_vtable,
            "set_globals": set_globals_fn,
            "setup_prologue": setup_prologue.hex(),
            "signature": cam_sig.hex(),
            "signature_mask": cam_mask.hex(),
        },
        "preload": {
            "resource_sha256": resource_info["sha256"] if resource_info else None,
            "resource_renderer_sha256": renderer.sha256 if renderer else None,
            "manager": preload_mgr,
            "manager_vtable": preload_mgr_vt,
            "resource_global": preload_resource_global,
            "resource_vtable": preload_resource_vt,
            "resource_query": preload_resource_query,
            "intro_global": preload_intro_global,
            "intro_vtable": preload_intro_vt,
        },
        "replay_camera": {
            "manager": rc_manager,
            "manager_vtable": rc_mgr_vt,
            "gameplay_camera_vtable": rc_cam_vt,
            "rules_global": rc_rules_global,
            "rules_vtable": rc_rules_vt,
            "hud_root": rc_hud_root,
            "hud_root_vtable": rc_hud_vt,
            "minimap_vtable": minimap_vt,
            "minimap_update": minimap_update,
            "minimap_callers": minimap_callers,
            "minimap_range_read": minimap_range_read,
            "minimap_update_prefix": client.read(minimap_update, 32).hex(),
            "minimap_range_read_bytes": client.read(minimap_range_read, 15).hex(),
        },
        "follow_target": {
            "controller_vtable": ft_controller_vt,
            "controller_final_vtable": ft_controller_final_vt,
            "observer_pawn_vtable": ft_observer_pawn_vt,
            "player_pawn_vtable": ft_player_pawn_vt,
            "familiar_clone_pawn_vtable": ft_familiar_vt,
            "services_vtables": [ft_services_vt0, ft_services_vt1],
            "observer_services_offset": observer_services_offset,
            "entity_list": ft_entity_list,
            "controller": ft_controller,
            "observer_predicate": ft_observer_predicate,
            "get_observer_mode": ft_get_observer_mode,
            "get_observer_target": ft_get_observer_target,
            "player_predicate": ft_player_predicate,
            "player_data_predicate": ft_player_data_predicate,
            "controller_predicate": ft_controller_predicate,
        },
        "follow_anchor": {
            "controller": ft_controller,
            "observer_base": ft_services_vt1,
            "composition": fa_composition,
            "blend": fa_blend,
            "blend_caller": fa_blend_caller,
            "rig": fc_resolved[FOLLOW_ENABLED_CVAR],
            "manager": rc_manager,
            "manager_table": rc_mgr_vt,
            "camera_table": rc_cam_vt,
            "controller_table": ft_controller_vt,
            "entity_list": ft_entity_list,
            "observer_table": ft_observer_pawn_vt,
            "services_table": ft_services_vt0,
            "pawn_table": ft_player_pawn_vt,
            "observer_services_offset": observer_services_offset,
            "local_player_table": ft_player_pawn_vt,
        },
        "attach_runtime": {
            "entity_list": ft_entity_list,
            "player_pawn_vtable": ft_player_pawn_vt,
            "familiar_clone_pawn_vtable": ft_familiar_vt,
            "initializer": attach_initializer,
            "entity_vtable": attach_entity_vt,
            "entity_global": attach_entity_global,
            "initializer_bytes": _ATTACH_INIT_BYTES.hex(),
        },
        "follow_capabilities": {
            "tier0_sha256": tier0_info["sha256"] if tier0_info else None,
            "tier0_image_size": tier0_info["image_size"] if tier0_info else None,
            "enabled_ref": fc_resolved[FOLLOW_ENABLED_CVAR],
            "follow_aim_ref": fc_resolved[FOLLOW_AIM_CVAR],
            "own_health_ref": fc_resolved[OWN_HEALTH_CVAR],
            "refs": {
                suffix: fc_resolved[FOLLOW_CAPABILITY_PREFIX + suffix]
                for suffix in FOLLOW_CAPABILITY_SUFFIXES
            },
        },
        "confetti": {
            "manager": confetti_row.manager,
            "create": confetti_row.create,
            "control": confetti_row.control,
            "transform": confetti_row.transform,
            "destroy": confetti_row.destroy,
            "release": confetti_row.release,
            "manager_bytes": confetti_row.manager_bytes.hex(),
            "release_bytes": confetti_row.release_bytes.hex(),
        },
        "gameplay_effects": gameplay_effects,
        "client_normalizers": client_normalizers,
        "game_clock_seconds": game_clock,
    }


def read_installed_depots(install_root: Path) -> dict[str, str] | None:
    """Parse ``InstalledDepots`` from ``steamapps/appmanifest_1422450.acf`` if present."""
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
        ch = text[pos]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
        pos += 1
    if depth != 0:
        return None
    block = text[header.end():pos - 1]
    depots: dict[str, str] = {}
    for dm in re.finditer(
        r'"([1-9][0-9]{0,9})"\s*\{([^{}]*)\}',
        block,
        flags=re.S | re.I,
    ):
        man = re.search(r'"manifest"\s*"([1-9][0-9]{0,19})"', dm.group(2), flags=re.I)
        if man:
            depots[dm.group(1)] = man.group(1)
    return depots or None


# ---------------------------------------------------------------------------
# ConVar diffing against docs/SUPPORTED_CAMERA_CVARS.json
# ---------------------------------------------------------------------------

def load_documented_cvars(path: Path = SUPPORTED_CVARS_PATH) -> list[str]:
    """Read all documented camera ConVar names from SUPPORTED_CAMERA_CVARS.json."""
    try:
        doc = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise AnalysisError(f"cannot read documented ConVars at {path}: {exc}") from exc
    names: list[str] = []
    framing = doc.get("framing")
    if isinstance(framing, dict):
        cmd = framing.get("command") or framing.get("name")
        if isinstance(cmd, str) and cmd:
            names.append(cmd)
    for item in doc.get("controls", []):
        if isinstance(item, dict):
            cmd = item.get("command") or item.get("name")
            if isinstance(cmd, str) and cmd:
                names.append(cmd)
    for item in doc.get("cvars", []):
        if isinstance(item, str) and item:
            names.append(item)
        elif isinstance(item, dict):
            cmd = item.get("command") or item.get("name")
            if isinstance(cmd, str) and cmd:
                names.append(cmd)
    # Deduplicate preserving order
    return list(dict.fromkeys(names))


def parse_cvar_dump(path: Path) -> set[str]:
    """Parse ConVar names from a console ``cvarlist`` dump or plain line list."""
    try:
        text = Path(path).read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        raise AnalysisError(f"cannot read cvar dump {path}: {exc}") from exc
    names: set[str] = set()
    token_re = re.compile(r"^[a-zA-Z_][a-zA-Z0-9_]{1,95}$")
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith(("-", "=", "#", "//")) or line.lower().startswith("cvar list"):
            continue
        if ":" in line:
            candidate = line.split(":", 1)[0].strip()
        else:
            candidate = line.split()[0].strip()
        if token_re.fullmatch(candidate):
            names.add(candidate)
    return names


def extract_convars_from_images(
    images: dict[str, PEImage],
    documented: Iterable[str],
    prefixes: tuple[str, ...] = CVAR_DISCOVERY_PREFIXES,
) -> tuple[dict[str, list[str]], dict[str, list[str]]]:
    """Extract documented presence and prefix-discovered ConVar strings from .rdata."""
    documented_list = list(documented)
    doc_found: dict[str, list[str]] = {}
    prefix_re = re.compile(
        rb"(?:^|\x00)((?:" + b"|".join(re.escape(p.encode("ascii")) for p in prefixes)
        + rb")[a-z0-9_]{0,80})(?=\x00)"
    )
    discovered: dict[str, list[str]] = {}

    for mod_name, image in images.items():
        if ".rdata" not in image.sections:
            continue
        _va, rdata = image.section(".rdata")
        for cn in documented_list:
            needle = b"\x00" + cn.encode("ascii") + b"\x00"
            if needle in rdata:
                doc_found.setdefault(cn, []).append(mod_name)
        for match in prefix_re.finditer(rdata):
            name = match.group(1).decode("ascii")
            mods = discovered.setdefault(name, [])
            if mod_name not in mods:
                mods.append(mod_name)
    return doc_found, discovered


def diff_convars(
    documented: list[str],
    *,
    doc_presence: dict[str, list[str]] | None = None,
    discovered: dict[str, list[str]] | None = None,
    dump_names: set[str] | None = None,
    prefixes: tuple[str, ...] = CVAR_DISCOVERY_PREFIXES,
) -> dict[str, Any]:
    """Diff documented ConVars against discovered offline .rdata strings or a cvarlist dump."""
    doc_set = set(documented)
    present: dict[str, list[str]] = {}
    removed_or_missing: list[str] = []

    if dump_names is not None:
        for cn in documented:
            if cn in dump_names:
                present[cn] = ["cvar_dump"]
            else:
                removed_or_missing.append(cn)
        new_by_prefix: dict[str, list[str]] = {}
        for prefix in prefixes:
            matches = sorted(
                name for name in dump_names
                if name.startswith(prefix) and name not in doc_set
            )
            if matches:
                new_by_prefix[prefix] = matches
    else:
        doc_presence = doc_presence or {}
        discovered = discovered or {}
        for cn in documented:
            mods = doc_presence.get(cn)
            if mods:
                present[cn] = sorted(mods)
            else:
                removed_or_missing.append(cn)
        new_by_prefix = {}
        for prefix in prefixes:
            matches = sorted(
                name for name in discovered
                if name.startswith(prefix) and name not in doc_set
            )
            if matches:
                new_by_prefix[prefix] = matches

    total_new = sum(len(v) for v in new_by_prefix.values())
    return {
        "source": "cvar_dump" if dump_names is not None else "offline_rdata",
        "documented_total": len(documented),
        "documented_present": present,
        "removed_or_missing": removed_or_missing,
        "discovered_new_by_prefix": new_by_prefix,
        "discovered_new_total": total_new,
    }


# ---------------------------------------------------------------------------
# Additive ABI 5 definitions.json emission & merge
# ---------------------------------------------------------------------------

def _hex_dict(values: dict[str, Any], *, keep_raw: set[str] = frozenset()) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for k, v in values.items():
        if v is None:
            continue
        if k in keep_raw or isinstance(v, (bool, str)):
            out[k] = v
        elif isinstance(v, int):
            out[k] = hex(v)
        elif isinstance(v, list):
            out[k] = [hex(x) if isinstance(x, int) else x for x in v]
        elif isinstance(v, dict):
            out[k] = _hex_dict(v, keep_raw=keep_raw)
        else:
            out[k] = v
    return out


def build_definitions_patch(report: dict[str, Any]) -> dict[str, Any]:
    """Build an additive ABI 5 definitions.json patch dict from an analysis report."""
    build_id = str(report["build"].get("ClientVersion") or "unknown")
    layout_label = re.sub(r"[^a-z0-9]+", "_", f"build_{build_id}".lower()).strip("_")[:24] or "analyzed"

    inv = report["modules"]
    modules_block: dict[str, dict[str, list[str]]] = {}
    for rel in dolly_definitions.MODULE_RELATIVES:
        for row in inv.values():
            if row["relative"] == rel:
                modules_block[rel] = {"accepted": [row["sha256"]]}
                break

    eng = report["engine"]
    eng_layout_row = {k: hex(v) for k, v in eng["layout"].items()}
    t0 = report["tier0"]
    t0_layout_row: dict[str, Any] = {}
    for k, v in t0["layout"].items():
        if k in ("extended", "season2_types"):
            t0_layout_row[k] = bool(v)
        elif k == "data_slot":
            t0_layout_row[k] = int(v)
        else:
            t0_layout_row[k] = hex(v)

    cli = report["client"]
    cam = cli["camera"]
    client_profile = {
        "sha256": cli["sha256"],
        "image_size": cli["image_size"],
        "main_view_setup": hex(cam["main_view_setup"]),
        "main_view_caller": hex(cam["main_view_caller"]),
        "primary_vtable": hex(cam["primary_vtable"]),
        "globals": hex(cam["globals"]),
        "engine_client": hex(cam["engine_client"]),
        "render_fraction": hex(cam["render_fraction"]),
        "camera_layout_revision": int(cam["camera_layout_revision"]),
        "view_setup_delegate": hex(cam["view_setup_delegate"]),
        "setup_prologue": cam["setup_prologue"],
        "signature": cam["signature"],
        "signature_mask": cam["signature_mask"],
    }

    editing_block: dict[str, Any] = {}
    cfg_mods: dict[str, list[str]] = {}
    for rel in dolly_definitions.EDITING_MODULE_RELATIVES:
        for row in inv.values():
            if row["relative"] == rel:
                cfg_mods[rel] = [row["sha256"]]
                break
    if cfg_mods:
        editing_block["configuration_modules"] = cfg_mods
    if report.get("installed_depots"):
        editing_block["reviewed_depots"] = [dict(report["installed_depots"])]

    runtime_profile: dict[str, Any] = {
        "client_sha256": cli["sha256"],
        "client_image_size": cli["image_size"],
        "preload": _hex_dict(cli["preload"], keep_raw={"resource_sha256", "resource_renderer_sha256"}),
        "replay_camera": _hex_dict(
            cli["replay_camera"],
            keep_raw={"minimap_update_prefix", "minimap_range_read_bytes"},
        ),
        "follow_target": _hex_dict(cli["follow_target"]),
        "follow_anchor": _hex_dict(cli["follow_anchor"]),
        "attach_runtime": _hex_dict(cli["attach_runtime"], keep_raw={"initializer_bytes"}),
        "follow_capabilities": _hex_dict(
            cli["follow_capabilities"],
            keep_raw={"tier0_sha256", "tier0_image_size"},
        ),
    }

    return {
        "format": FORMAT,
        "native_abi": NATIVE_ABI,
        "updated": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "modules": modules_block,
        "engine": {
            "layouts": {layout_label: eng_layout_row},
            "profiles": [
                {
                    "sha256": eng["sha256"],
                    "image_size": hex(eng["image_size"]),
                    "layout": layout_label,
                }
            ],
        },
        "tier0": {
            "layouts": {layout_label: t0_layout_row},
            "profiles": [
                {
                    "sha256": t0["sha256"],
                    "image_size": hex(t0["image_size"]),
                    "layout": layout_label,
                }
            ],
        },
        "client": {"profiles": [client_profile]},
        "editing": editing_block,
        **({"fog_volume": {"profiles": [dict(report["fog_volume"])]}}
           if report.get("fog_volume") else {}),
        "runtime": {"profiles": [runtime_profile]},
    }


def _norm_int(val: Any) -> int | None:
    if type(val) is int:
        return val
    if isinstance(val, str) and val.lower().startswith("0x"):
        try:
            return int(val, 16)
        except ValueError:
            return None
    return None


def _layouts_equal(a: dict[str, Any], b: dict[str, Any]) -> bool:
    if set(a) != set(b):
        return False
    for k in a:
        va, vb = a[k], b[k]
        if isinstance(va, bool) or isinstance(vb, bool):
            if bool(va) != bool(vb):
                return False
        else:
            na, nb = _norm_int(va), _norm_int(vb)
            if na is not None and nb is not None:
                if na != nb:
                    return False
            elif va != vb:
                return False
    return True


def _merge_layout_section(existing: dict[str, Any], patch: dict[str, Any]) -> dict[str, Any]:
    out = json.loads(json.dumps(existing)) if existing else {"layouts": {}, "profiles": []}
    layouts = out.setdefault("layouts", {})
    profiles = out.setdefault("profiles", [])

    name_map: dict[str, str] = {}
    for pname, playout in patch.get("layouts", {}).items():
        matched = next((ename for ename, elayout in layouts.items() if _layouts_equal(elayout, playout)), None)
        if matched is not None:
            name_map[pname] = matched
            continue
        target_name = pname
        suffix = 2
        while target_name in layouts:
            target_name = f"{pname[:21]}_{suffix}"
            suffix += 1
        layouts[target_name] = dict(playout)
        name_map[pname] = target_name

    seen_shas = {row.get("sha256") for row in profiles if isinstance(row, dict)}
    for prow in patch.get("profiles", []):
        sha = prow.get("sha256")
        if sha in seen_shas:
            continue
        mapped = dict(prow)
        if mapped.get("layout") in name_map:
            mapped["layout"] = name_map[mapped["layout"]]
        profiles.append(mapped)
        seen_shas.add(sha)
    return out


def merge_definitions(existing: dict[str, Any], patch: dict[str, Any]) -> dict[str, Any]:
    """Strictly additive, idempotent merge of an ABI 5 patch into an existing definitions dict."""
    merged = json.loads(json.dumps(existing)) if existing else {}
    merged["format"] = patch.get("format", FORMAT)
    merged["native_abi"] = max(int(merged.get("native_abi", 0)), int(patch.get("native_abi", NATIVE_ABI)))
    merged["updated"] = patch.get("updated") or datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    if "notes" not in merged:
        merged["notes"] = (
            "Additive Deadlock build definitions. Entries are appended without removing "
            "any previously shipped pin."
        )

    # modules
    mods = merged.setdefault("modules", {})
    for rel, entry in patch.get("modules", {}).items():
        dest = mods.setdefault(rel, {"accepted": []})
        accepted = dest.setdefault("accepted", [])
        for h in entry.get("accepted", []):
            if h not in accepted:
                accepted.append(h)

    # engine & tier0
    merged["engine"] = _merge_layout_section(merged.get("engine", {}), patch.get("engine", {}))
    merged["tier0"] = _merge_layout_section(merged.get("tier0", {}), patch.get("tier0", {}))

    # client.profiles
    client_block = merged.setdefault("client", {"profiles": []})
    c_profiles = client_block.setdefault("profiles", [])
    seen_clients = {row.get("sha256") for row in c_profiles if isinstance(row, dict)}
    for row in patch.get("client", {}).get("profiles", []):
        if row.get("sha256") not in seen_clients:
            c_profiles.append(json.loads(json.dumps(row)))
            seen_clients.add(row.get("sha256"))

    # editing
    editing_block = merged.setdefault("editing", {})
    patch_editing = patch.get("editing", {})
    if patch_editing.get("configuration_modules"):
        cfg_mods = editing_block.setdefault("configuration_modules", {})
        for rel, digests in patch_editing["configuration_modules"].items():
            cur = cfg_mods.get(rel)
            if isinstance(cur, str):
                cur_list = [cur]
            elif isinstance(cur, list):
                cur_list = list(cur)
            else:
                cur_list = []
            for d in (digests if isinstance(digests, list) else [digests]):
                if d not in cur_list:
                    cur_list.append(d)
            cfg_mods[rel] = cur_list
    if patch_editing.get("reviewed_depots"):
        depots_list = editing_block.setdefault("reviewed_depots", [])
        for mapping in patch_editing["reviewed_depots"]:
            if mapping not in depots_list:
                depots_list.append(dict(mapping))

    # fog_volume.profiles
    if patch.get("fog_volume", {}).get("profiles"):
        fog_block = merged.setdefault("fog_volume", {"profiles": []})
        f_profiles = fog_block.setdefault("profiles", [])
        seen_fog = {
            (row.get("client_sha256"), row.get("scenesystem_sha256"))
            for row in f_profiles if isinstance(row, dict)
        }
        for row in patch["fog_volume"]["profiles"]:
            key = (row.get("client_sha256"), row.get("scenesystem_sha256"))
            if key not in seen_fog:
                f_profiles.append(json.loads(json.dumps(row)))
                seen_fog.add(key)

    # runtime.profiles (update existing entry for the same client_sha256 in place
    # so re-running analyze_update.py --write after a resolver fix refreshes offsets)
    if patch.get("runtime", {}).get("profiles"):
        runtime_block = merged.setdefault("runtime", {"profiles": []})
        r_profiles = runtime_block.setdefault("profiles", [])
        index_by_sha = {
            row.get("client_sha256"): idx
            for idx, row in enumerate(r_profiles)
            if isinstance(row, dict)
        }
        for row in patch["runtime"]["profiles"]:
            sha = row.get("client_sha256")
            cloned = json.loads(json.dumps(row))
            if sha in index_by_sha:
                r_profiles[index_by_sha[sha]] = cloned
            else:
                index_by_sha[sha] = len(r_profiles)
                r_profiles.append(cloned)

    return merged


def write_definitions_atomic(path: Path, document: dict[str, Any]) -> None:
    """Atomically write ``document`` JSON to ``path`` using temp file + os.replace."""
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    payload = (json.dumps(document, indent=2) + "\n").encode("utf-8")
    fd, tmp_name = tempfile.mkstemp(prefix=".definitions.", suffix=".tmp", dir=str(target.parent))
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(payload)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp_path, target)
    except BaseException:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise


# ---------------------------------------------------------------------------
# Full orchestration & CLI
# ---------------------------------------------------------------------------

def analyze_install(
    game_dir: Path,
    *,
    cvar_diff: bool = True,
    cvar_dump: Path | None = None,
    supported_cvars_path: Path = SUPPORTED_CVARS_PATH,
) -> dict[str, Any]:
    """Run all offline analyses against a Deadlock install and return a structured report."""
    started = time.perf_counter()
    install_root, resolved_game_dir = check_game_update.resolve_game_dir(game_dir)
    if not resolved_game_dir.is_dir():
        raise AnalysisError(f"game directory does not exist: {resolved_game_dir}")

    steam_inf = check_game_update.read_steam_inf(resolved_game_dir)
    if not steam_inf:
        raise AnalysisError(f"missing or empty {resolved_game_dir / STEAM_INF}")

    # Load all 10 module bytes in parallel once (avoids redundant disk reads).
    def _load_mod(item: tuple[str, str]) -> tuple[str, str, PEImage]:
        key, rel = item
        mod_path = resolved_game_dir / rel
        if not mod_path.is_file():
            raise AnalysisError(f"required module missing: {mod_path}")
        return key, rel, PEImage(mod_path)

    loaded: dict[str, PEImage] = {}
    inventory: dict[str, dict[str, Any]] = {}
    try:
        with ThreadPoolExecutor(max_workers=4) as pool:
            for key, rel, image in pool.map(_load_mod, INVENTORY_MODULES):
                loaded[key] = image
                inventory[key] = image.inventory_row(rel)

        engine_res = analyze_engine(loaded["engine2"])
        tier0_res = analyze_tier0(loaded["tier0"])
        scene_res = analyze_scenesystem(loaded["scenesystem"])
        client_res = analyze_client(
            loaded["client"],
            renderer=loaded["rendersystemdx11"],
            resource_info=inventory["resourcesystem"],
            tier0_info=tier0_res,
        )
        depots = read_installed_depots(install_root)

        fog_volume_entry: dict[str, Any] | None = None
        client_ver_raw = steam_inf.get("ClientVersion", "")
        if client_ver_raw.isdigit():
            c_bytes = loaded["client"].data
            s_bytes = loaded["scenesystem"].data
            has_fog_classes = (
                b"env_volumetric_fog_volume" in c_bytes
                and b"C_EnvVolumetricFogVolume" in c_bytes
                and b"IVolumetricFog" in s_bytes
                and all(f.encode("ascii") in c_bytes for f in dolly_definitions.FOG_VOLUME_SCHEMA_FIELDS)
            )
            if has_fog_classes:
                fog_volume_entry = {
                    "build": int(client_ver_raw),
                    "client_sha256": inventory["client"]["sha256"],
                    "scenesystem_sha256": inventory["scenesystem"]["sha256"],
                    "entity_class": "env_volumetric_fog_volume",
                    "client_class": "C_EnvVolumetricFogVolume",
                    "live_verified": False,
                }

        cvar_report: dict[str, Any] | None = None
        if cvar_diff:
            documented = load_documented_cvars(supported_cvars_path)
            if cvar_dump is not None:
                cvar_report = diff_convars(documented, dump_names=parse_cvar_dump(cvar_dump))
            else:
                doc_pres, discovered = extract_convars_from_images(
                    {
                        "client.dll": loaded["client"],
                        "engine2.dll": loaded["engine2"],
                        "scenesystem.dll": loaded["scenesystem"],
                        "tier0.dll": loaded["tier0"],
                    },
                    documented,
                )
                cvar_report = diff_convars(
                    documented, doc_presence=doc_pres, discovered=discovered
                )

        elapsed = time.perf_counter() - started
        report: dict[str, Any] = {
            "install_root": str(install_root),
            "game_dir": str(resolved_game_dir),
            "elapsed_seconds": round(elapsed, 3),
            "build": {
                "ClientVersion": steam_inf.get("ClientVersion", "?"),
                "ServerVersion": steam_inf.get("ServerVersion", "?"),
                "VersionDate": steam_inf.get("VersionDate", "?"),
                "VersionTime": steam_inf.get("VersionTime", ""),
            },
            "modules": inventory,
            "client": client_res,
            "engine": engine_res,
            "tier0": tier0_res,
            "scenesystem": scene_res,
            "installed_depots": depots,
            "fog_volume": fog_volume_entry,
            "cvar_diff": cvar_report,
        }
        patch = build_definitions_patch(report)
        try:
            dolly_definitions.parse(patch, native_abi=NATIVE_ABI)
        except dolly_definitions.DefinitionsError as exc:
            raise AnalysisError(f"generated ABI {NATIVE_ABI} definitions patch failed validation: {exc}") from exc
        report["definitions_patch"] = patch
        return report
    finally:
        for img in loaded.values():
            img.close()


def format_human_report(report: dict[str, Any]) -> str:
    b = report["build"]
    lines = [
        "Deadlock offline update analysis",
        f"  install:       {report['install_root']}",
        f"  game dir:      {report['game_dir']}",
        f"  ClientVersion: {b['ClientVersion']}   ServerVersion: {b['ServerVersion']}   "
        f"VersionDate: {b['VersionDate']} {b['VersionTime']}".rstrip(),
        f"  elapsed:       {report['elapsed_seconds']:.2f}s",
        "",
        "Module inventory (10 modules):",
    ]
    for key, rel in INVENTORY_MODULES:
        m = report["modules"][key]
        lines.append(
            f"  {Path(rel).name:22s} sha256={m['sha256'][:16]}  "
            f"SizeOfImage={m['size_of_image_hex']:10s}  TimeDateStamp={m['timestamp_hex']}"
        )

    cam = report["client"]["camera"]
    att = report["client"]["attach_runtime"]
    ft = report["client"]["follow_target"]
    rc = report["client"]["replay_camera"]
    fa = report["client"]["follow_anchor"]
    cf = report["client"]["confetti"]
    gp = report["client"]["gameplay_effects"]
    cn = report["client"]["client_normalizers"]
    eng = report["engine"]["layout"]
    t0 = report["tier0"]["layout"]
    sc = report["scenesystem"]["map_edit_vtables"]

    lines += [
        "",
        "client.dll (Capstone-verified):",
        f"  Camera:          primary_vtable=0x{cam['primary_vtable']:x}  setup=0x{cam['main_view_setup']:x}  "
        f"caller=0x{cam['main_view_caller']:x}  delegate=0x{cam['view_setup_delegate']:x}",
        f"                   globals=0x{cam['globals']:x}  engine_client=0x{cam['engine_client']:x}  "
        f"render_fraction=0x{cam['render_fraction']:x}  rev={cam['camera_layout_revision']}",
        f"  AttachRuntime:   entity_vtable=0x{att['entity_vtable']:x}  initializer=0x{att['initializer']:x}  "
        f"entity_global=0x{att['entity_global']:x}",
        f"  FollowTarget:    controller_vt=0x{ft['controller_vtable']:x}  observer_vt=0x{ft['observer_pawn_vtable']:x}  "
        f"player_vt=0x{ft['player_pawn_vtable']:x}  obs_off=0x{ft['observer_services_offset']:x}",
        f"                   entity_list=0x{ft['entity_list']:x}  controller=0x{ft['controller']:x}",
        f"  ReplayCamera:    manager=0x{rc['manager']:x}  rules=0x{rc['rules_global']:x}  hud_root=0x{rc['hud_root']:x}",
        f"  MinimapGuard:    vtable=0x{rc['minimap_vtable']:x}  update=0x{rc['minimap_update']:x}  "
        f"range_read=0x{rc['minimap_range_read']:x}  callers={[hex(c) for c in rc['minimap_callers']]}",
        f"  FollowAnchor:    composition=0x{fa['composition']:x}  blend=0x{fa['blend']:x}  "
        f"blend_caller=0x{fa['blend_caller']:x}  rig=0x{fa['rig']:x}",
        f"  FollowCaps:      enabled=0x{report['client']['follow_capabilities']['enabled_ref']:x}  "
        f"follow_aim=0x{report['client']['follow_capabilities']['follow_aim_ref']:x}  "
        f"own_health=0x{report['client']['follow_capabilities']['own_health_ref']:x}  "
        f"refs={len(report['client']['follow_capabilities']['refs'])}/17",
        f"  Confetti:        manager=0x{cf['manager']:x}  create=0x{cf['create']:x}  "
        f"control=0x{cf['control']:x}  transform=0x{cf['transform']:x}  "
        f"destroy=0x{cf['destroy']:x}  release=0x{cf['release']:x}",
        f"  GameplayEffects: controller=0x{gp['controller']:x}  weight=0x{gp['weight']:x}  "
        f"weight_caller=0x{gp['weight_caller']:x}  option=0x{gp['option']:x}  "
        f"screen_caller=0x{gp['screen_caller']:x}",
        f"  Normalizers:     light_normalize=0x{cn['light_normalize']:x}  "
        f"drop_update=0x{cn['drop_update']:x}  drop_destroy=0x{cn['drop_destroy']:x}",
        f"  GameClock:       fn=0x{report['client']['game_clock_seconds']['fn_rva']:x}",
        "",
        "engine2.dll:",
        f"  EngineLayout:    demo_global=0x{eng['demo_global']:x}  demo_table=0x{eng['demo_table']:x}  "
        f"engine_table=0x{eng['engine_table']:x}",
        f"                   playing=0x{eng['playing']:x}  active=0x{eng['active']:x}  "
        f"paused=0x{eng['paused']:x}  seeking=0x{eng['seeking']:x}  "
        f"tick=0x{eng['tick']:x}  filename=0x{eng['filename']:x}",
        f"  ApplyClockDrift: {report['engine']['clock_drift']['state']} {report['engine']['clock_drift']['detail']}",
        "",
        "tier0.dll:",
        f"  CvarLayout:      table=0x{t0['table']:x}  find(11)=0x{t0['find']:x}  "
        f"data({t0['data_slot']})=0x{t0['data']:x}  setter=0x{t0['setter']:x}  "
        f"season2_types={t0['season2_types']}",
        "",
        f"scenesystem.dll ({len(sc)}/10 Map Edit RTTI vtables):",
    ]
    for cls, rva in sc.items():
        lines.append(f"  {cls:36s} 0x{rva:x}")

    lines += ["", "Steam InstalledDepots (appmanifest_1422450.acf):"]
    if report.get("installed_depots"):
        for dep, man in sorted(report["installed_depots"].items()):
            lines.append(f"  {dep}: {man}")
    else:
        lines.append("  (appmanifest_1422450.acf not found)")

    cv = report.get("cvar_diff")
    if cv is not None:
        lines += [
            "",
            f"ConVar diff vs docs/SUPPORTED_CAMERA_CVARS.json ({cv['source']}):",
            f"  documented: {len(cv['documented_present'])}/{cv['documented_total']} present",
        ]
        if cv["removed_or_missing"]:
            lines.append(
                "  WARNING REMOVED OR MISSING DOCUMENTED CVARS: "
                + ", ".join(cv["removed_or_missing"])
            )
        lines.append(f"  newly discovered matching prefixes: {cv['discovered_new_total']}")
        for prefix, names in cv["discovered_new_by_prefix"].items():
            sample = ", ".join(names[:5])
            more = f" (+{len(names) - 5} more)" if len(names) > 5 else ""
            lines.append(f"    {prefix:20s} ({len(names):3d}): {sample}{more}")

    lines += [
        "",
        f"ABI {NATIVE_ABI} definitions patch ready (use --write to merge additively into definitions.json).",
    ]
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument(
        "--game-dir",
        type=Path,
        default=None,
        help="Deadlock install root, game dir, or deadlock.exe (default: Dolly settings)",
    )
    parser.add_argument("--json", action="store_true", help="emit full JSON report to stdout")
    parser.add_argument(
        "--write",
        action="store_true",
        help="merge the ABI 5 patch additively into --definitions (atomic write)",
    )
    parser.add_argument(
        "--definitions",
        type=Path,
        default=DEFAULT_DEFINITIONS_PATH,
        help=f"target definitions.json path for --write (default: {DEFAULT_DEFINITIONS_PATH})",
    )
    parser.add_argument(
        "--no-cvar-diff",
        action="store_true",
        help="skip ConVar diffing against docs/SUPPORTED_CAMERA_CVARS.json",
    )
    parser.add_argument(
        "--cvar-dump",
        type=Path,
        default=None,
        help="optional console cvarlist dump file to diff against instead of offline .rdata",
    )
    args = parser.parse_args(argv)

    selected = args.game_dir
    if selected is None:
        from dolly.settings import load_settings
        selected = Path(load_settings().game_path)

    try:
        report = analyze_install(
            selected,
            cvar_diff=not args.no_cvar_diff,
            cvar_dump=args.cvar_dump,
        )
    except AnalysisError as exc:
        print(f"ANALYSIS FAILED: {exc}", file=sys.stderr)
        return 1

    if args.write:
        existing: dict[str, Any] = {}
        if args.definitions.is_file():
            try:
                existing = json.loads(args.definitions.read_text(encoding="utf-8"))
            except (OSError, ValueError) as exc:
                print(f"ERROR: cannot read {args.definitions}: {exc}", file=sys.stderr)
                return 2
        merged = merge_definitions(existing, report["definitions_patch"])
        try:
            dolly_definitions.parse(merged, native_abi=NATIVE_ABI)
        except dolly_definitions.DefinitionsError as exc:
            print(f"ERROR: merged ABI {NATIVE_ABI} definitions invalid: {exc}", file=sys.stderr)
            return 2
        write_definitions_atomic(args.definitions, merged)
        report["wrote_definitions"] = str(args.definitions)

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print(format_human_report(report))
        if args.write:
            print(f"Wrote merged ABI {NATIVE_ABI} definitions to {args.definitions}")

    cv = report.get("cvar_diff")
    if cv and cv["removed_or_missing"]:
        print(
            "ERROR: documented camera ConVar(s) missing from installed build: "
            + ", ".join(cv["removed_or_missing"]),
            file=sys.stderr,
        )
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
