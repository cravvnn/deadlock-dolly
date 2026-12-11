"""Build-time weather shader compiler.

Compiles every shipped weather-stack HLSL entry point (native/shaders/*.hlsl) to stripped
DXBC and writes C++ sources that embed it, so DollyNative.dll creates its weather, wind,
precipitation, view, atmosphere and lens-rain shaders without compiling anything at run
time. Requests that are not embedded (precipitation looks 0..2, or every request when
embedding is off) are compiled at run time by native/src/dolly_shader_cache_win.cpp, which
computes the same canonical key (see canonical_key below) and keeps a disk cache.

Outputs, all in --out (the CMake binary dir's generated/ folder, never the source tree):
  dolly_weather_hlsl_sources_generated.hpp  canonical source bytes and their SHA-256
  dolly_weather_dxbc_generated.hpp          LZ4-packed DXBC blobs, sorted by key
  dolly_weather_dxbc_generated.cpp          hlsl_source() / find_embedded() / embedded_blobs()

The compiler is fxc.exe from the Windows SDK when found, otherwise d3dcompiler_47.dll
through ctypes; both run in parallel. Compiled objects are kept in --obj by key, so an
incremental build only recompiles entries whose source, defines or flags changed.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import ctypes
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
from dataclasses import dataclass, field
from pathlib import Path

# Must match dolly::shaders::kShaderCacheAbiVersion (native/include/dolly_shader_cache.hpp).
ABI_VERSION = 1
DOMAIN_TAG = b"DLYDXBC1"

D3DCOMPILE_ENABLE_STRICTNESS = 1 << 11
D3DCOMPILE_OPTIMIZATION_LEVEL3 = 1 << 15
STRICT_O3 = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3
O3 = D3DCOMPILE_OPTIMIZATION_LEVEL3

D3DCOMPILER_STRIP_REFLECTION_DATA = 0x1
D3DCOMPILER_STRIP_DEBUG_INFO = 0x2
D3DCOMPILER_STRIP_PRIVATE_DATA = 0x8

# Order is dolly::shaders::Source (native/include/dolly_shader_cache.hpp).
SOURCES = (
    ("EnvRender", "dolly_env_render.hlsl"),
    ("WindFluid", "dolly_wind_fluid.hlsl"),
    ("Precip", "dolly_precip.hlsl"),
    ("WeatherView", "dolly_weather_view.hlsl"),
    ("Atmosphere", "dolly_atmosphere.hlsl"),
    ("LensRain", "dolly_lens_rain.hlsl"),
)

# EnvCompositePS permutations (index = EnvShaderSelection::composite_index):
# (ENV_COAT_SOLID, ENV_COAT_WET, ENV_AIR_VOL, ENV_PLUMES).
COMPOSITE_PERMUTATIONS = (
    (0, 1, 0, 0), (0, 0, 1, 0), (1, 0, 1, 0), (0, 1, 1, 0), (1, 1, 1, 0),
    (0, 0, 1, 1), (1, 0, 1, 1), (0, 1, 1, 1), (1, 1, 1, 1),
)
SHIPPED_PRECIP_LOOK = 3  # env::kShippedPrecipitationLook


@dataclass(frozen=True)
class Request:
    name: str
    source: str
    entry: str
    target: str
    defines: tuple = ()
    flags: int = STRICT_O3


def shipped_requests() -> list[Request]:
    """Every request the runtime asks for in a shipped build (37)."""
    env = "dolly_env_render.hlsl"
    out = [Request("env/FullscreenVS", env, "FullscreenVS", "vs_5_0")]
    for index, (solid, wet, air, plumes) in enumerate(COMPOSITE_PERMUTATIONS):
        out.append(Request(f"env/EnvCompositePS/{index}", env, "EnvCompositePS", "ps_5_0",
                           (("ENV_COAT_SOLID", str(solid)), ("ENV_COAT_WET", str(wet)),
                            ("ENV_AIR_VOL", str(air)), ("ENV_PLUMES", str(plumes)))))
    for index in range(4):
        plumes, kickup = index >> 1, index & 1
        out.append(Request(f"env/EnvHalfPS/{index}", env, "EnvHalfPS", "ps_5_0",
                           (("ENV_PLUMES", str(plumes)), ("ENV_KICKUP", str(kickup)))))
    for plumes in range(2):
        out.append(Request(f"env/BakeSunCS/{plumes}", env, "BakeSunCS", "cs_5_0",
                           (("ENV_PLUMES", str(plumes)),)))
    for entry, target in (("TrailStampVS", "vs_5_0"), ("TrailStampPS", "ps_5_0"),
                          ("KickPoolPS", "ps_5_0"), ("KickFarPS", "ps_5_0")):
        out.append(Request(f"env/{entry}", env, entry, target))
    for entry in ("Curl", "Force", "Advect", "Divergence", "Jacobi", "Project", "Blend"):
        out.append(Request(f"fluid/{entry}", "dolly_wind_fluid.hlsl", entry, "cs_5_0"))
    look = (("LOOK", str(SHIPPED_PRECIP_LOOK)),)
    out.append(Request("precip/PrecipVS", "dolly_precip.hlsl", "PrecipVS", "vs_5_0", look))
    out.append(Request("precip/PrecipPS", "dolly_precip.hlsl", "PrecipPS", "ps_5_0", look))
    out.append(Request("view/BuildViewCS", "dolly_weather_view.hlsl", "BuildViewCS", "cs_5_0"))
    for entry, target in (("FullscreenVS", "vs_5_0"), ("SkyPS", "ps_5_0"), ("FogPS", "ps_5_0")):
        out.append(Request(f"atmosphere/{entry}", "dolly_atmosphere.hlsl", entry, target,
                           flags=O3))
    for entry, target in (("WaterVS", "vs_5_0"), ("WaterPS", "ps_5_0"),
                          ("CompositeVS", "vs_5_0"), ("CompositePS", "ps_5_0")):
        out.append(Request(f"lens_rain/{entry}", "dolly_lens_rain.hlsl", entry, target,
                           flags=O3))
    return out


def canonical_key(source_sha256: bytes, request: Request, abi: int = ABI_VERSION) -> bytes:
    """SHA-256 over length-prefixed fields; mirrors dolly::shaders::compute_key."""
    h = hashlib.sha256()

    def put(data: bytes) -> None:
        h.update(struct.pack("<I", len(data)))
        h.update(data)

    put(DOMAIN_TAG)
    put(struct.pack("<I", abi))
    put(source_sha256)
    put(request.entry.encode("ascii"))
    put(request.target.encode("ascii"))
    defines = sorted((name.encode("ascii"), value.encode("ascii"))
                     for name, value in request.defines)
    put(struct.pack("<I", len(defines)))
    for name, value in defines:
        put(name)
        put(value)
    put(struct.pack("<I", request.flags))
    return h.digest()


# ---- LZ4 block compression (decoded by dolly::map_grid::detail::lz4_decompress_block) ----

def lz4_compress_block(data: bytes) -> bytes:
    """Deterministic greedy LZ4 block encoder with a short hash chain."""
    n = len(data)
    out = bytearray()
    if n < 13:
        _lz4_emit_last(out, data, 0, n)
        return bytes(out)
    match_limit = n - 12   # the last match starts at least 12 bytes before the end
    end_limit = n - 5      # and the last 5 bytes are literals
    head: dict[bytes, int] = {}
    chain = [0] * n
    anchor = 0
    i = 0
    view = memoryview(data)
    while i < match_limit:
        key = data[i:i + 4]
        best_len = 0
        best_off = 0
        cand = head.get(key, -1)
        depth = 0
        while cand >= 0 and i - cand <= 65535 and depth < 8:
            if data[cand:cand + 4] == key:
                length = 4
                limit = end_limit - i
                while length < limit and data[cand + length] == data[i + length]:
                    length += 1
                if length > best_len:
                    best_len, best_off = length, i - cand
                    if length >= 128:
                        break
            nxt = chain[cand]
            cand = nxt if nxt != cand else -1
            depth += 1
        prev = head.get(key)
        chain[i] = prev if prev is not None else i
        head[key] = i
        if best_len < 4:
            i += 1
            continue
        _lz4_emit_sequence(out, view, anchor, i, best_off, best_len)
        stop = i + best_len
        i += 1
        while i < stop and i < match_limit:
            k = data[i:i + 4]
            prev = head.get(k)
            chain[i] = prev if prev is not None else i
            head[k] = i
            i += 1
        i = stop
        anchor = stop
    _lz4_emit_last(out, data, anchor, n)
    return bytes(out)


def _lz4_len(out: bytearray, value: int) -> None:
    while value >= 255:
        out.append(255)
        value -= 255
    out.append(value)


def _lz4_emit_sequence(out: bytearray, view: memoryview, anchor: int, pos: int, offset: int,
                       length: int) -> None:
    lit = pos - anchor
    ml = length - 4
    out.append((min(lit, 15) << 4) | min(ml, 15))
    if lit >= 15:
        _lz4_len(out, lit - 15)
    out += view[anchor:pos]
    out += struct.pack("<H", offset)
    if ml >= 15:
        _lz4_len(out, ml - 15)


def _lz4_emit_last(out: bytearray, data: bytes, anchor: int, n: int) -> None:
    lit = n - anchor
    out.append(min(lit, 15) << 4)
    if lit >= 15:
        _lz4_len(out, lit - 15)
    out += data[anchor:n]


def lz4_decompress_block(src: bytes, size: int) -> bytes:
    out = bytearray()
    i = 0
    while i < len(src):
        token = src[i]
        i += 1
        lit = token >> 4
        if lit == 15:
            while True:
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        out += src[i:i + lit]
        i += lit
        if i >= len(src):
            break
        offset = src[i] | (src[i + 1] << 8)
        i += 2
        ml = (token & 15) + 4
        if token & 15 == 15:
            while True:
                b = src[i]
                i += 1
                ml += b
                if b != 255:
                    break
        start = len(out) - offset
        for k in range(ml):
            out.append(out[start + k])
    if len(out) != size:
        raise ValueError("LZ4 round trip size mismatch")
    return bytes(out)


# ---- compilers ----

def find_fxc() -> Path | None:
    explicit = os.environ.get("DOLLY_FXC_PATH")
    if explicit and Path(explicit).is_file():
        return Path(explicit)
    found = shutil.which("fxc.exe") or shutil.which("fxc")
    if found:
        return Path(found)
    sdk = os.environ.get("WindowsSdkDir")
    version = os.environ.get("WindowsSDKVersion", "").strip("\\/")
    if sdk and version:
        candidate = Path(sdk) / "bin" / version / "x64" / "fxc.exe"
        if candidate.is_file():
            return candidate
    roots = [Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")),
             Path(os.environ.get("ProgramFiles", r"C:\Program Files"))]
    for root in roots:
        kits = root / "Windows Kits" / "10" / "bin"
        if not kits.is_dir():
            continue
        candidates = sorted((p for p in kits.glob("*/x64/fxc.exe") if p.is_file()),
                            key=lambda p: tuple(int(x) if x.isdigit() else 0
                                                for x in p.parent.parent.name.split(".")))
        if candidates:
            return candidates[-1]
    return None


def compile_fxc(fxc: Path, source: Path, request: Request) -> bytes:
    with tempfile.TemporaryDirectory(prefix="dolly_fxc_") as tmp:
        out = Path(tmp) / "out.cso"
        args = [str(fxc), "/nologo", "/T", request.target, "/E", request.entry]
        if request.flags & D3DCOMPILE_ENABLE_STRICTNESS:
            args.append("/Ges")
        if request.flags & D3DCOMPILE_OPTIMIZATION_LEVEL3:
            args.append("/O3")
        unknown = request.flags & ~(D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3)
        if unknown:
            raise RuntimeError(f"{request.name}: no fxc switch for compile flags 0x{unknown:x}")
        args += ["/Qstrip_reflect", "/Qstrip_debug", "/Qstrip_priv"]
        for name, value in request.defines:
            args += ["/D", f"{name}={value}"]
        args += ["/Fo", str(out), str(source)]
        result = subprocess.run(args, capture_output=True, text=True)
        if result.returncode != 0 or not out.is_file():
            raise RuntimeError(f"{request.name}: fxc failed\n{result.stdout}\n{result.stderr}")
        return out.read_bytes()


class _D3DCompiler:
    """d3dcompiler_47.dll through ctypes (D3DCompile + D3DStripShader)."""

    def __init__(self) -> None:
        self.dll = ctypes.WinDLL("d3dcompiler_47.dll")
        self.compile = self.dll.D3DCompile
        self.compile.restype = ctypes.c_long
        self.compile.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_char_p,
                                 ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p,
                                 ctypes.c_char_p, ctypes.c_uint, ctypes.c_uint,
                                 ctypes.POINTER(ctypes.c_void_p),
                                 ctypes.POINTER(ctypes.c_void_p)]
        self.strip = self.dll.D3DStripShader
        self.strip.restype = ctypes.c_long
        self.strip.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint,
                               ctypes.POINTER(ctypes.c_void_p)]

    @staticmethod
    def _blob(ptr: ctypes.c_void_p) -> bytes:
        vtbl = ctypes.cast(ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p)))[0]
        get_ptr = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(vtbl[3])
        get_size = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(vtbl[4])
        return ctypes.string_at(get_ptr(ptr), get_size(ptr))

    @staticmethod
    def _release(ptr: ctypes.c_void_p) -> None:
        if ptr:
            vtbl = ctypes.cast(ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p)))[0]
            ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vtbl[2])(ptr)

    def __call__(self, source: Path, request: Request) -> bytes:
        text = source.read_bytes()

        class Macro(ctypes.Structure):
            _fields_ = [("name", ctypes.c_char_p), ("value", ctypes.c_char_p)]

        macros = (Macro * (len(request.defines) + 1))()
        for i, (name, value) in enumerate(request.defines):
            macros[i].name = name.encode("ascii")
            macros[i].value = value.encode("ascii")
        code = ctypes.c_void_p()
        errors = ctypes.c_void_p()
        hr = self.compile(text, len(text), source.name.encode("ascii"), ctypes.addressof(macros),
                          None, request.entry.encode("ascii"), request.target.encode("ascii"),
                          request.flags, 0, ctypes.byref(code), ctypes.byref(errors))
        message = self._blob(errors).decode("utf-8", "replace") if errors else ""
        self._release(errors)
        if hr < 0 or not code:
            self._release(code)
            raise RuntimeError(f"{request.name}: D3DCompile failed (0x{hr & 0xFFFFFFFF:08x})\n"
                               f"{message}")
        raw = self._blob(code)
        stripped = ctypes.c_void_p()
        flags = (D3DCOMPILER_STRIP_REFLECTION_DATA | D3DCOMPILER_STRIP_DEBUG_INFO |
                 D3DCOMPILER_STRIP_PRIVATE_DATA)
        buffer = ctypes.create_string_buffer(raw, len(raw))
        hr = self.strip(buffer, len(raw), flags, ctypes.byref(stripped))
        self._release(code)
        if hr < 0 or not stripped:
            self._release(stripped)
            raise RuntimeError(f"{request.name}: D3DStripShader failed")
        out = self._blob(stripped)
        self._release(stripped)
        return out


# ---- generation ----

@dataclass
class Compiled:
    request: Request
    key: bytes
    dxbc: bytes
    packed: bytes = field(default=b"")


def c_bytes(data: bytes, indent: str = "    ") -> str:
    lines = []
    for i in range(0, len(data), 20):
        lines.append(indent + ",".join(str(b) for b in data[i:i + 20]) + ",")
    return "\n".join(lines) if lines else indent + "0,"


def write_if_changed(path: Path, text: str) -> None:
    data = text.replace("\r\n", "\n").encode("utf-8")
    if not path.is_file() or path.read_bytes() != data:
        path.write_bytes(data)
    else:
        os.utime(path, None)  # newer than its inputs, so the build step is up to date


def generate(shaders: Path, out: Path, obj: Path, embed: bool, jobs: int) -> dict:
    out.mkdir(parents=True, exist_ok=True)
    obj.mkdir(parents=True, exist_ok=True)
    sources: dict[str, bytes] = {}
    digests: dict[str, bytes] = {}
    for _, name in SOURCES:
        data = (shaders / name).read_bytes()
        if b"\r" in data:
            raise RuntimeError(f"{name}: weather HLSL sources must use LF line endings")
        if data.startswith(b"\xef\xbb\xbf"):
            raise RuntimeError(f"{name}: weather HLSL sources must not carry a BOM")
        sources[name] = data
        digests[name] = hashlib.sha256(data).digest()

    compiled: list[Compiled] = []
    compiler_name = "none"
    if embed:
        requests = shipped_requests()
        fxc = find_fxc()
        if fxc:
            compiler_name = f"fxc ({fxc})"
            run = lambda req: compile_fxc(fxc, shaders / req.source, req)  # noqa: E731
        elif sys.platform == "win32":
            compiler_name = "d3dcompiler_47.dll"
            d3d = _D3DCompiler()
            run = lambda req: d3d(shaders / req.source, req)  # noqa: E731
        else:
            raise RuntimeError("No HLSL compiler: install the Windows SDK (fxc.exe)")

        def build(req: Request) -> Compiled:
            key = canonical_key(digests[req.source], req)
            cached = obj / (key.hex() + ".cso")
            if cached.is_file():
                data = cached.read_bytes()
            else:
                data = run(req)
                tmp = cached.with_suffix(f".{os.getpid()}.{threading.get_ident()}.tmp")
                tmp.write_bytes(data)
                os.replace(tmp, cached)
            if len(data) < 32 or data[:4] != b"DXBC":
                cached.unlink(missing_ok=True)
                raise RuntimeError(f"{req.name}: compiled object is not DXBC")
            packed = lz4_compress_block(data)
            if lz4_decompress_block(packed, len(data)) != data:
                raise RuntimeError(f"{req.name}: LZ4 round trip failed")
            return Compiled(req, key, data, packed if len(packed) < len(data) else b"")

        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
            compiled = list(pool.map(build, requests))
        keys = [c.key for c in compiled]
        if len(set(keys)) != len(keys):
            raise RuntimeError("Two shipped shader requests share a key")
        compiled.sort(key=lambda c: c.key)

    # Sources header: canonical text and digests, in dolly::shaders::Source order.
    lines = ["// Generated by tools/compile_weather_shaders.py. Do not edit.",
             "#pragma once", "", "#include <cstdint>", "",
             "namespace dolly::shaders::generated {", ""]
    for ident, name in SOURCES:
        lines.append(f"// {name}")
        lines.append(f"inline constexpr char kSourceName{ident}[] = \"{name}\";")
        lines.append(f"inline constexpr uint32_t kSourceSize{ident} = {len(sources[name])}u;")
        lines.append(f"inline constexpr uint8_t kSourceSha{ident}[32] = {{")
        lines.append(c_bytes(digests[name]))
        lines.append("};")
        lines.append(f"inline constexpr unsigned char kSourceText{ident}[] = {{")
        lines.append(c_bytes(sources[name] + b"\0"))
        lines.append("};")
        lines.append("")
    lines.append("} // namespace dolly::shaders::generated")
    write_if_changed(out / "dolly_weather_hlsl_sources_generated.hpp", "\n".join(lines) + "\n")

    # Blobs header: one byte array per blob, in key order.
    lines = ["// Generated by tools/compile_weather_shaders.py. Do not edit.",
             f"// Compiler: {compiler_name}; {len(compiled)} embedded blobs.",
             "#pragma once", "", "#include <cstdint>", "",
             "namespace dolly::shaders::generated {", "",
             f"inline constexpr uint32_t kEmbeddedCount = {len(compiled)}u;", ""]
    for i, c in enumerate(compiled):
        stored = c.packed or c.dxbc
        lines.append(f"// {c.request.name} ({c.request.target}): {len(c.dxbc)} bytes DXBC, "
                     f"{len(stored)} stored")
        lines.append(f"inline constexpr uint8_t kBlob{i}[] = {{")
        lines.append(c_bytes(stored))
        lines.append("};")
    lines.append("")
    lines.append("} // namespace dolly::shaders::generated")
    write_if_changed(out / "dolly_weather_dxbc_generated.hpp", "\n".join(lines) + "\n")

    # Table and lookups.
    lines = ["// Generated by tools/compile_weather_shaders.py. Do not edit.",
             '#include "dolly_shader_cache.hpp"',
             '#include "dolly_weather_dxbc_generated.hpp"',
             '#include "dolly_weather_hlsl_sources_generated.hpp"', "",
             "#include <cstring>", "",
             "namespace dolly::shaders {", "namespace {", "",
             "const HlslSource kSources[] = {"]
    for ident, _ in SOURCES:
        lines.append(f"    {{generated::kSourceName{ident}, "
                     f"reinterpret_cast<const char*>(generated::kSourceText{ident}), "
                     f"generated::kSourceSize{ident}, generated::kSourceSha{ident}}},")
    lines.append("};")
    lines.append(f"static_assert(sizeof(kSources) / sizeof(kSources[0]) == "
                 f"static_cast<size_t>(Source::Count), \"one entry per dolly::shaders::Source\");")
    lines.append("")
    if compiled:
        lines.append("const EmbeddedBlob kBlobs[] = {")
        for i, c in enumerate(compiled):
            key = "{" + ",".join(str(b) for b in c.key) + "}"
            stored = c.packed or c.dxbc
            lines.append(f"    {{\"{c.request.name}\", \"{c.request.target}\", {key}, "
                         f"generated::kBlob{i}, {len(c.dxbc)}u, {len(stored)}u, "
                         f"{'true' if c.packed else 'false'}}},")
        lines.append("};")
        lines.append("constexpr size_t kBlobCount = sizeof(kBlobs) / sizeof(kBlobs[0]);")
    else:
        lines.append("const EmbeddedBlob* const kBlobs = nullptr;")
        lines.append("constexpr size_t kBlobCount = 0;")
    lines += ["", "} // namespace", "",
              "const HlslSource& hlsl_source(Source source) noexcept {",
              "    const size_t i = static_cast<size_t>(source);",
              "    return kSources[i < static_cast<size_t>(Source::Count) ? i : 0];",
              "}", "",
              "const EmbeddedBlob* embedded_blobs(size_t* count) noexcept {",
              "    if (count)",
              "        *count = kBlobCount;",
              "    return kBlobs;",
              "}", "",
              "const EmbeddedBlob* find_embedded(const uint8_t key_sha256[32]) noexcept {",
              "    if (!key_sha256)",
              "        return nullptr;",
              "    size_t lo = 0, hi = kBlobCount;",
              "    while (lo < hi) {",
              "        const size_t mid = lo + (hi - lo) / 2;",
              "        const int c = std::memcmp(kBlobs[mid].key_sha256, key_sha256, 32);",
              "        if (c == 0)",
              "            return &kBlobs[mid];",
              "        if (c < 0)",
              "            lo = mid + 1;",
              "        else",
              "            hi = mid;",
              "    }",
              "    return nullptr;",
              "}", "",
              "} // namespace dolly::shaders", ""]
    write_if_changed(out / "dolly_weather_dxbc_generated.cpp", "\n".join(lines))
    raw = sum(len(c.dxbc) for c in compiled)
    stored = sum(len(c.packed or c.dxbc) for c in compiled)
    return {"compiler": compiler_name, "blobs": len(compiled), "dxbc_bytes": raw,
            "stored_bytes": stored}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--shaders", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--obj", type=Path, required=True)
    parser.add_argument("--no-embed", action="store_true",
                        help="write the sources only; every shader compiles at run time")
    parser.add_argument("--jobs", type=int, default=min(os.cpu_count() or 4, 8))
    args = parser.parse_args(argv)
    try:
        report = generate(args.shaders, args.out, args.obj, not args.no_embed,
                          max(1, args.jobs))
    except (OSError, RuntimeError, ValueError) as error:
        print(f"compile_weather_shaders: {error}", file=sys.stderr)
        return 1
    print(f"compile_weather_shaders: {report['blobs']} blobs via {report['compiler']}, "
          f"{report['dxbc_bytes']} bytes DXBC stored in {report['stored_bytes']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
