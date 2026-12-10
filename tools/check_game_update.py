"""Report what a Deadlock update changed, before running the compatibility pipeline.

Reads the installed build id from ``game/citadel/steam.inf``, hashes the
reviewed modules against ``native/profiles/manifest.json`` plus the checked-in
``definitions.json`` feed, and reports the unlocker's ``server.dll`` against
``assets/editing/profile.json``. Prints the new build id and exactly which
modules changed, so a data-only publish and a required release are told apart
in seconds instead of guessed.

Offline only: reads files, launches nothing.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tools"))

from dolly import compatibility  # noqa: E402
from dolly import definitions  # noqa: E402
from dolly import launcher  # noqa: E402
from dolly import panorama_assets  # noqa: E402

STEAM_INF = "citadel/steam.inf"
CLIENT = "citadel/bin/win64/client.dll"
SERVER = "citadel/bin/win64/server.dll"
ENGINE = "bin/win64/engine2.dll"
TIER0 = "bin/win64/tier0.dll"
SOUNDSYSTEM = "bin/win64/soundsystem.dll"
MESHSYSTEM = "bin/win64/meshsystem.dll"

_HEX64 = re.compile(r'"([0-9a-f]{64})"')
_CLOCK_DRIFT_NEEDLE = b"[s%5d c%5d t%6.3f] ApplyClockDrift correcting %d -> %d\n\x00"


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
    """Return (install root, game dir) from an install root, exe, or game dir."""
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


def editing_server_pin() -> str | None:
    try:
        profile = json.loads((ROOT / "assets" / "editing" / "profile.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    pin = profile.get("unlocker_server_sha256")
    return pin if isinstance(pin, str) else None


def published_definitions() -> tuple[definitions.Definitions | None, str]:
    """The checked-in feed document, never the per-install cache."""
    try:
        return definitions.load(ROOT / definitions.DEFINITIONS_PATH), ""
    except definitions.DefinitionsError as error:
        return None, str(error)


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
    """Verify engine2.dll has a reviewed replay_stream profile, generated row, and matching PE proof."""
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
    """Verify engine2.dll still matches native_clock_drift_win.hpp's dynamic ApplyClockDrift locator."""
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
    for i in range(len(text) - 7):
        if text[i] in (0x48, 0x4C) and text[i + 1] == 0x8D and (text[i + 2] & 0xC7) == 0x05:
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


def check_native_pin_surfaces(game_dir: Path, root: Path = ROOT) -> list[tuple[str, str, str, str]]:
    """Audit per-build native feature pins outside manifest.json.

    Returns rows of ``(label, module_name, state, detail)`` where ``state`` is
    ``ok``, ``n/a``, ``STALE``, or ``ERROR``.
    """
    rows: list[tuple[str, str, str, str]] = []
    client_path = game_dir / CLIENT
    engine_path = game_dir / ENGINE
    tier0_path = game_dir / TIER0
    sound_path = game_dir / SOUNDSYSTEM
    mesh_path = game_dir / MESHSYSTEM

    client_hash = compatibility.hash_file(client_path) if client_path.is_file() else None
    engine_hash = compatibility.hash_file(engine_path) if engine_path.is_file() else None
    tier0_hash = compatibility.hash_file(tier0_path) if tier0_path.is_file() else None
    sound_hash = compatibility.hash_file(sound_path) if sound_path.is_file() else None
    mesh_hash = compatibility.hash_file(mesh_path) if mesh_path.is_file() else None

    # 1. Replay stream profile + PE read_header_fn proof.
    rs_state, rs_detail = check_replay_stream(engine_path, root=root)
    rows.append(("Replay stream (engine.replay_stream)", "engine2.dll", rs_state, rs_detail))

    # 2. Demo clock drift guard dynamic pattern.
    cd_state, cd_detail = check_clock_drift_pattern(engine_path)
    rows.append(("Clock drift guard (native_clock_drift_win.hpp)", "engine2.dll", cd_state, cd_detail))

    # 3. Engine layout & movie audio pins in bridge_win.cpp.
    bridge_hashes = _cpp_hashes(root / "native" / "src" / "bridge_win.cpp")
    if engine_hash is None:
        rows.append(("Engine layout / movie audio (bridge_win.cpp)", "engine2.dll", "n/a", ""))
    elif engine_hash in bridge_hashes:
        rows.append(("Engine layout / movie audio (bridge_win.cpp)", "engine2.dll", "ok", ""))
    else:
        rows.append(("Engine layout / movie audio (bridge_win.cpp)", "engine2.dll", "STALE",
                     f"  <- {engine_hash[:16]} missing from bridge_win.cpp"))

    # 4. Reconstructed audio sound profile (dolly_sound_compat_generated.hpp + bridge_win.cpp).
    sound_gen_hashes = _cpp_hashes(root / "native" / "src" / "dolly_sound_compat_generated.hpp")
    if sound_hash is None:
        rows.append(("Sound capture (dolly_sound_compat_generated.hpp)", "soundsystem.dll", "n/a", ""))
    elif sound_hash in sound_gen_hashes and sound_hash in bridge_hashes:
        rows.append(("Sound capture (dolly_sound_compat_generated.hpp)", "soundsystem.dll", "ok", ""))
    else:
        missing_in = []
        if sound_hash not in sound_gen_hashes:
            missing_in.append("dolly_sound_compat_generated.hpp")
        if sound_hash not in bridge_hashes:
            missing_in.append("bridge_win.cpp")
        rows.append(("Sound capture (dolly_sound_compat_generated.hpp)", "soundsystem.dll", "STALE",
                     f"  <- {sound_hash[:16]} missing from {', '.join(missing_in)}"))

    # 5. Native effects Tier0 CVar setter (native_effects_win.hpp / bridge_win.cpp).
    effects_hashes = _cpp_hashes(root / "native" / "src" / "native_effects_win.hpp") | bridge_hashes
    if tier0_hash is None:
        rows.append(("Native effects CVar setter (native_effects_win.hpp)", "tier0.dll", "n/a", ""))
    elif tier0_hash in effects_hashes:
        rows.append(("Native effects CVar setter (native_effects_win.hpp)", "tier0.dll", "ok", ""))
    else:
        rows.append(("Native effects CVar setter (native_effects_win.hpp)", "tier0.dll", "STALE",
                     f"  <- {tier0_hash[:16]} missing from native_effects_win.hpp"))

    # 6. Gameplay effects client table (native_gameplay_effects_win.hpp).
    gp_hashes = _cpp_hashes(root / "native" / "src" / "native_gameplay_effects_win.hpp")
    if client_hash is None:
        rows.append(("Gameplay effects table (native_gameplay_effects_win.hpp)", "client.dll", "n/a", ""))
    elif client_hash in gp_hashes:
        rows.append(("Gameplay effects table (native_gameplay_effects_win.hpp)", "client.dll", "ok", ""))
    else:
        rows.append(("Gameplay effects table (native_gameplay_effects_win.hpp)", "client.dll", "STALE",
                     f"  <- {client_hash[:16]} missing from native_gameplay_effects_win.hpp"))

    # 7. Scene Sandbox client normalizer & drop shadows (kClientNormalizers).
    sandbox_cpp = root / "native" / "src" / "dolly_scene_sandbox_runtime_win.cpp"
    norm_hashes = _cpp_hashes(sandbox_cpp, block_pattern=r"kClientNormalizers\[\]\s*=\s*\{.*?\};")
    if client_hash is None:
        rows.append(("Scene Sandbox light/shadow pins (kClientNormalizers)", "client.dll", "n/a", ""))
    elif client_hash in norm_hashes:
        rows.append(("Scene Sandbox light/shadow pins (kClientNormalizers)", "client.dll", "ok", ""))
    else:
        rows.append(("Scene Sandbox light/shadow pins (kClientNormalizers)", "client.dll", "STALE",
                     f"  <- {client_hash[:16]} missing from kClientNormalizers"))

    # 8. Scene Sandbox face morphs (kMeshSystemSha256s on meshsystem.dll).
    mesh_hashes = _cpp_hashes(sandbox_cpp, block_pattern=r"kMeshSystemSha256s\[\]\s*=\s*\{.*?\};")
    if mesh_hash is None:
        rows.append(("Scene Sandbox face morphs (kMeshSystemSha256s)", "meshsystem.dll", "n/a", ""))
    elif mesh_hash in mesh_hashes:
        rows.append(("Scene Sandbox face morphs (kMeshSystemSha256s)", "meshsystem.dll", "ok", ""))
    else:
        rows.append(("Scene Sandbox face morphs (kMeshSystemSha256s)", "meshsystem.dll", "STALE",
                     f"  <- {mesh_hash[:16]} missing from kMeshSystemSha256s"))

    return rows


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game-dir", type=Path, default=None,
                        help="Deadlock install root, game dir, or deadlock.exe (default: Dolly settings)")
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

    server_path = game_dir / SERVER
    server_hash = compatibility.hash_file(server_path) if server_path.is_file() else None
    server_pin = editing_server_pin()
    server_state = ("MISSING" if server_hash is None else
                    "KNOWN" if server_hash == server_pin else "CHANGED")

    # The confetti/particle table is a separate compatibility surface: it is not
    # in the module manifest, so a stale table would silently disable particles.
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
            else:
                particle_state = "STALE"
                particle_detail = f"  <- derive create 0x{row.create:x}"
        except ValueError as error:
            particle_state = "ERROR"
            particle_detail = f"  <- {error}"

    native_surfaces = check_native_pin_surfaces(game_dir)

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
    print("Unlocker target:")
    print(f"  {server_state:8s} server.dll             "
          f"{(server_hash or 'n/a')[:16]}  pin={(server_pin or 'n/a')[:16]}")
    print()
    print("Confetti/particle table (native/src/dolly_confetti.cpp kBuilds):")
    print(f"  {particle_state:8s} client.dll             {particle_detail}")
    print()
    print("Native feature pins (replay stream, clock guard, audio, effects, sandbox):")
    for label, mod_name, state, detail in native_surfaces:
        print(f"  {state:8s} {mod_name:22s} {label}{detail}")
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
    if server_state == "CHANGED":
        blockers.append("server.dll changed, so the bundled cvar unlocker must be rebuilt")
    if particle_state in ("STALE", "ERROR"):
        blockers.append("the confetti/particle table is stale")
    if panorama_state == "CHANGED":
        blockers.append("stock Panorama UI changed, so pak02_dir.vpk and STOCK_UI_SHA256 must be refreshed")
    for label, _mod_name, state, _detail in native_surfaces:
        if state in ("STALE", "ERROR"):
            blockers.append(f"{label} is {state.lower()}")

    if blockers:
        print("SUMMARY: Dolly release required - " + "; ".join(blockers) + ".")
        if camera_changed or other_changed:
            print("         Run the update pipeline so that release also carries the reviewed data.")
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
    if published_only:
        print("SUMMARY: covered by published definitions; no Dolly rebuild needed.")
        return 0
    print(f"SUMMARY: build {client_version} matches a reviewed Dolly profile; no update needed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
