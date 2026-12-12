"""Build and inspect Dolly's x64 native bridge; never package game binaries."""
from __future__ import annotations

from datetime import datetime, timezone
import json
import os
from pathlib import Path
import platform
import re
import shutil
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from dolly import __version__
from release_files import sha256
from generate_compatibility import check_generated

BRIDGE_ABI = 4
DLL_RELATIVE = Path("bin/win64/DollyNative.dll")
AUDIO_RELATIVE = Path("bin/win64/DollyGameAudio.exe")
REPLAY_INDEX_RELATIVE = Path("bin/win64/DollyReplayIndex.exe")
REPLAY_TRACKS_RELATIVE = Path("bin/win64/DollyReplayTracks.exe")
REPLAY_SERVER_RELATIVE = Path("bin/win64/DollyReplayServer.exe")
REQUIRED_EXPORTS = {
    "CreateInterface", "DollyNativeProtocolVersion",
    "DollyAtomicExchange32", "DollyAtomicExchange64", "DollyAtomicCompareExchange32",
    "dolly_render_vmdl_thumbnail",
}
# build_info.json flag -> the ctest that must have run for it to be true.
RESULT_TESTS = {
    "native_path_tests_passed": "native_path_tests",
    "native_effect_tests_passed": "native_effect_tests",
    "native_visualization_tests_passed": "native_visualization_tests",
    "native_callback_tests_passed": "native_bridge_callback_smoke",
    "native_flight_tests_passed": "native_flight_tests",
    "native_attach_tests_passed": "native_attach_tests",
    "native_overlay_tests_passed": "native_dx11_overlay_smoke",
    "native_video_math_tests_passed": "native_video_math_tests",
    "native_video_encoder_tests_passed": "native_video_encoder_smoke",
    "native_depth_scene_tests_passed": "native_depth_scene_smoke",
}


def verify_native_dll(path: Path) -> dict:
    """Inspect PE architecture/exports without loading a DLL into Python."""
    import pefile
    image = pefile.PE(str(path), fast_load=True)
    try:
        if (image.FILE_HEADER.Machine != 0x8664
                or not image.FILE_HEADER.Characteristics & 0x2000
                or image.OPTIONAL_HEADER.Magic != 0x20B):
            raise ValueError("DollyNative.dll must be a Windows x64 PE32+ DLL")
        image.parse_data_directories([
            pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXPORT"],
            pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"],
        ])
        symbols = getattr(getattr(image, "DIRECTORY_ENTRY_EXPORT", None), "symbols", [])
        exports = {symbol.name.decode("ascii") for symbol in symbols if symbol.name}
        if not REQUIRED_EXPORTS.issubset(exports):
            raise ValueError("DollyNative.dll is missing required bridge exports")
        # The portable DLL is built with /MT: no separate Visual C++ runtime
        # installation or copying arbitrary compiler DLLs into the game folder.
        imports = sorted(entry.dll.decode("ascii")
                         for entry in getattr(image, "DIRECTORY_ENTRY_IMPORT", []))
        if any(name.lower().startswith(("vcruntime", "msvcp", "libstdc++", "libgcc"))
               for name in imports):
            raise ValueError("DollyNative.dll must use the static C/C++ runtime")
        return {"machine": "x64", "dll": True, "exports": sorted(exports),
                "import_libraries": imports}
    finally:
        image.close()


def runtime_files(root: Path) -> tuple[list[tuple[Path, Path]], dict]:
    """Return an explicit runtime allowlist, rejecting missing/stale metadata."""
    native = Path(root) / "native"
    dll = native / DLL_RELATIVE
    recorder = native / AUDIO_RELATIVE
    metadata = native / "build_info.json"
    confetti_pack = native / "assets/confetti/pak01_dir.vpk"
    ui_override_pack = native / "assets/ui/pak02_dir.vpk"
    for path in (dll, recorder, metadata, confetti_pack, ui_override_pack):
        if not path.is_file() or path.is_symlink():
            raise ValueError(f"Missing or unsafe native runtime file: {path.name}")
    info = json.loads(metadata.read_text(encoding="utf-8"))
    if (not isinstance(info, dict) or type(info.get("abi")) is not int
            or info.get("abi") != BRIDGE_ABI):
        raise ValueError("Native build metadata has an unsupported bridge ABI")
    if info.get("sha256") != sha256(dll):
        raise ValueError("Native bridge does not match its build metadata hash")
    if info.get("game_audio_sha256") != sha256(recorder):
        raise ValueError("Game audio recorder does not match its build metadata hash")
    report = verify_native_dll(dll)
    files = [(dll, DLL_RELATIVE), (recorder, AUDIO_RELATIVE),
             (metadata, Path("build_info.json")),
             (confetti_pack, Path("assets/confetti/pak01_dir.vpk")),
             (ui_override_pack, Path("assets/ui/pak02_dir.vpk"))]
    # Optional append-only capability: older validated packages still work,
    # and new packages that declare the reader must ship its exact binary.
    if info.get('replay_index_sha256'):
        reader = native / REPLAY_INDEX_RELATIVE
        if not reader.is_file() or reader.is_symlink() or sha256(reader) != info['replay_index_sha256']:
            raise ValueError('Replay reader does not match its build metadata hash')
        files.append((reader, REPLAY_INDEX_RELATIVE))
        notice = native / 'replay_index/THIRD_PARTY_NOTICES.txt'
        if not notice.is_file():
            raise ValueError('Replay reader license notice is missing')
        files.append((notice, Path('replay_index/THIRD_PARTY_NOTICES.txt')))
    # Hero tracks read from the replay (s2replay): optional and append-only like the reader.
    if info.get('replay_tracks_sha256'):
        tracks = native / REPLAY_TRACKS_RELATIVE
        if not tracks.is_file() or tracks.is_symlink() or sha256(tracks) != info['replay_tracks_sha256']:
            raise ValueError('Replay track reader does not match its build metadata hash')
        files.append((tracks, REPLAY_TRACKS_RELATIVE))
        notice = native / 'replay_tracks/THIRD_PARTY_NOTICES.txt'
        if not notice.is_file():
            raise ValueError('Replay track reader license notice is missing')
        files.append((notice, Path('replay_tracks/THIRD_PARTY_NOTICES.txt')))
    # The Fast Replay Engine's live replay server: optional and append-only like the readers.
    if info.get('replay_server_sha256'):
        server = native / REPLAY_SERVER_RELATIVE
        if not server.is_file() or server.is_symlink() or sha256(server) != info['replay_server_sha256']:
            raise ValueError('Replay server does not match its build metadata hash')
        files.append((server, REPLAY_SERVER_RELATIVE))
        notice = native / 'replay_server/THIRD_PARTY_NOTICES.txt'
        if not notice.is_file():
            raise ValueError('Replay server license notice is missing')
        files.append((notice, Path('replay_server/THIRD_PARTY_NOTICES.txt')))
    for profile in sorted((native / "profiles").glob("*.json")):
        if not profile.is_file() or profile.is_symlink():
            raise ValueError("Unsafe native build profile")
        if not isinstance(json.loads(profile.read_text(encoding="utf-8")), dict):
            raise ValueError("Native build profile must be a JSON object")
        files.append((profile, Path("profiles") / profile.name))
    return files, report


def copy_native_runtime(root: Path, destination: Path) -> dict:
    """Copy Dolly's verified DLL, particle pack, metadata and profiles."""
    files, report = runtime_files(root)
    destination = Path(destination)
    for source, relative in files:
        target = destination / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
        if sha256(target) != sha256(source):
            raise RuntimeError("The native runtime changed during packaging")
    expected = {relative.as_posix() for _, relative in files}
    actual = {path.relative_to(destination).as_posix()
              for path in destination.rglob("*") if path.is_file()}
    if actual != expected:
        raise RuntimeError("Unexpected files in the packaged native runtime")
    return report


def reject_game_binaries(bundle: Path) -> None:
    if any(path.name.lower() in {"client.dll", "engine2.dll", "tier0.dll"}
           for path in Path(bundle).rglob("*") if path.is_file()):
        raise RuntimeError("Game client.dll/engine2.dll/tier0.dll must never enter a Dolly release")


def declared_tests(cmake_lists: str) -> set[str]:
    """Every add_test name in native/CMakeLists.txt, expanding foreach items."""
    loops: list[tuple[str, list[str]]] = []
    names: set[str] = set()
    for line in cmake_lists.splitlines():
        line = line.split("#", 1)[0].strip()
        loop = re.match(r"foreach\((\w+)\s+IN\s+ITEMS\s+([^)]*)\)", line)
        if loop:
            loops.append((loop.group(1), loop.group(2).split()))
            continue
        if line.startswith("endforeach"):
            loops.pop()
            continue
        test = re.match(r"add_test\(NAME\s+(\S+)", line)
        if not test:
            continue
        expanded = [test.group(1).rstrip(")")]
        for variable, items in loops:
            expanded = [name.replace("${%s}" % variable, item)
                        for name in expanded for item in items]
        if any("${" in name for name in expanded):
            raise ValueError(f"Cannot resolve native test name {test.group(1)}")
        names.update(expanded)
    return names


def registered_tests(build: Path, root: Path) -> set[str]:
    listing = subprocess.run(
        ["ctest", "--test-dir", str(build), "-C", "Release", "--show-only=json-v1"],
        cwd=root, capture_output=True, text=True, check=True)
    return {test["name"] for test in json.loads(listing.stdout).get("tests", [])}


def test_results(declared: set[str], registered: set[str], skipped: list[str]) -> dict:
    """Derive build_info result flags from the tests that actually ran."""
    unknown = registered - declared
    if unknown:
        raise RuntimeError("Unrecognised native tests: " + ", ".join(sorted(unknown)))
    if not set(RESULT_TESTS.values()) <= declared:
        raise RuntimeError("A native result test is no longer declared in CMakeLists.txt")
    # A declared test CMake did not register (CI omits the video tests) did not
    # run, so record it as skipped rather than passing.
    skipped = list(skipped) + sorted(declared - registered - set(skipped))
    ran = registered - set(skipped)
    flags = {flag: test in ran for flag, test in RESULT_TESTS.items()}
    return {**flags, "skipped_tests": skipped, "full_suite_complete": not skipped}


def check_ui_generated(root: Path) -> None:
    """Refuse UI token headers or desktop art that drifted from their generators."""
    import build_ui_art
    import generate_ui_tokens
    src = Path(root) / "native" / "src"
    for header, text in ((src / generate_ui_tokens.HEADER.name, generate_ui_tokens.render()),
                         (src / generate_ui_tokens.RAIL_HEADER.name, generate_ui_tokens.render_rail())):
        if not header.is_file() or header.read_text(encoding="utf-8") != text:
            raise RuntimeError(f"{header.name} is out of date; run tools/generate_ui_tokens.py")
    problems = build_ui_art.verify(Path(root) / "assets" / "ui")
    if problems:
        raise RuntimeError("Desktop UI art drift: " + "; ".join(problems))


def build_native(root: Path = ROOT) -> dict:
    if (sys.platform != "win32" or struct.calcsize("P") != 8
            or platform.machine().lower() not in {"amd64", "x86_64"}):
        raise RuntimeError("Build DollyNative.dll on Windows x64 using Visual Studio 2022")
    root = Path(root)
    # Refuse stale/unreviewed generated data before deleting the last good DLL.
    check_generated(root)
    check_ui_generated(root)
    native = root / "native"
    generator = os.environ.get("DOLLY_CMAKE_GENERATOR", "Visual Studio 17 2022").strip() or "Visual Studio 17 2022"
    use_ninja = generator.lower() == "ninja"
    build = root / "build" / ("native-ninja" if use_ninja else "native-msvc")
    checks = root / "build" / "checks"
    checks.mkdir(parents=True, exist_ok=True)
    # Explicitly bound build workers. Bare --parallel can leave hundreds of
    # reusable worker processes on machines reporting an inflated CPU count.
    jobs = int(os.environ.get("DOLLY_BUILD_JOBS", "2"))
    if not 1 <= jobs <= 32:
        raise ValueError("DOLLY_BUILD_JOBS must be between 1 and 32")
    test_jobs = int(os.environ.get("DOLLY_TEST_JOBS", "1"))
    if not 1 <= test_jobs <= 32:
        raise ValueError("DOLLY_TEST_JOBS must be between 1 and 32")
    compiler_launcher = os.environ.get("DOLLY_COMPILER_LAUNCHER", "").strip()
    metadata = native / "build_info.json"
    metadata.unlink(missing_ok=True)
    # Force a relink. A shared library left from an earlier build can carry a
    # timestamp that makes MSBuild treat the target as up to date even after the
    # generated compat header changed, shipping a DLL whose compiled hash table
    # disagrees with the manifest. Removing it guarantees the link runs.
    (native / DLL_RELATIVE).unlink(missing_ok=True)
    ctest = ["ctest", "--test-dir", str(build), "-C", "Release", "--output-on-failure",
             "--no-tests=error"]
    if test_jobs > 1:
        ctest += ["--parallel", str(test_jobs)]
    # The H.264 encoder smoke test needs a machine that can sustain 120 FPS
    # Media Foundation encoding. CI skips it (see native/CMakeLists.txt); a local
    # builder can opt out the same way for machines that cannot.
    skipped_tests = []
    if os.environ.get("DOLLY_SKIP_VIDEO_SMOKE") == "1":
        skipped_tests.append("native_video_encoder_smoke")
    # Explicit local exception after a machine watchdog fault. Never report a
    # skipped graphics check as passing; preserve the omission in the bundle.
    if os.environ.get("DOLLY_SKIP_DEPTH_SCENE_SMOKE") == "1":
        skipped_tests.append("native_depth_scene_smoke")
    # These WARP checks request the optional D3D11 debug layer. A desktop
    # without Windows Graphics Tools cannot create that debug device.
    if os.environ.get("DOLLY_SKIP_PLAYER_MATTE_SMOKE") == "1":
        skipped_tests.append("native_player_matte_pass_tests")
    if os.environ.get("DOLLY_SKIP_PLAYER_VERTEX_GUARD_SMOKE") == "1":
        skipped_tests.append("native_player_vertex_guard_tests")
    if skipped_tests:
        ctest += ["-E", "^(" + "|".join(skipped_tests) + ")$"]
    if use_ninja:
        configure_cmd = [
            "cmake", "-S", str(native), "-B", str(build), "-G", "Ninja",
            "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl",
            "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=ON",
            # The weather shader generator runs on this interpreter, not whatever is on PATH.
            f"-DPython3_EXECUTABLE={sys.executable}",
        ]
        build_cmd = ["cmake", "--build", str(build), "--parallel", str(jobs)]
    else:
        configure_cmd = [
            "cmake", "-S", str(native), "-B", str(build), "-G", generator,
            "-A", "x64", "-DBUILD_TESTING=ON",
            # The weather shader generator runs on this interpreter, not whatever is on PATH.
            f"-DPython3_EXECUTABLE={sys.executable}",
        ]
        build_cmd = ["cmake", "--build", str(build), "--config", "Release", "--parallel", str(jobs),
                     "--", "/nodeReuse:false"]
    if compiler_launcher:
        configure_cmd += [
            f"-DCMAKE_C_COMPILER_LAUNCHER={compiler_launcher}",
            f"-DCMAKE_CXX_COMPILER_LAUNCHER={compiler_launcher}",
        ]
    commands = [configure_cmd, build_cmd]
    print("Building and testing the native x64 camera bridge...", flush=True)
    with (checks / "native-build.log").open("w", encoding="utf-8") as log:
        for command in commands:
            subprocess.run(command, cwd=root, stdout=log, stderr=subprocess.STDOUT, check=True)
        results = test_results(
            declared_tests((native / "CMakeLists.txt").read_text(encoding="utf-8")),
            registered_tests(build, root), skipped_tests)
        subprocess.run(ctest, cwd=root, stdout=log, stderr=subprocess.STDOUT, check=True)
    dll = native / DLL_RELATIVE
    recorder = native / AUDIO_RELATIVE
    report = verify_native_dll(dll)
    if not recorder.is_file():
        raise RuntimeError("The game audio recorder did not build")
    info = {"abi": BRIDGE_ABI, "version": __version__, "sha256": sha256(dll),
            "game_audio_sha256": sha256(recorder),
            "built_utc": datetime.now(timezone.utc).isoformat(),
            "compiler": "Visual Studio 17 2022", "configuration": "Release",
            "runtime": "static", **results,
            "reshade_game_runtime_verified": False,
            "game_runtime_verified": False, "pe": report}
    reader = native / REPLAY_INDEX_RELATIVE
    if reader.is_file():
        info['replay_index_sha256'] = sha256(reader)
    tracks = native / REPLAY_TRACKS_RELATIVE
    if tracks.is_file():
        info['replay_tracks_sha256'] = sha256(tracks)
    server = native / REPLAY_SERVER_RELATIVE
    if server.is_file():
        info['replay_server_sha256'] = sha256(server)
    metadata.write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
    return info


if __name__ == "__main__":
    try:
        from build_desktop import isolate_build
        status = isolate_build()
        if status is not None:
            raise SystemExit(status)
        build_native()
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
        print(f"Native build failed: {error}", file=sys.stderr)
        raise SystemExit(1)
