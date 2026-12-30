"""Wave D1-3 weather realism tests: strict shader compilation and HLSL invariants."""
from __future__ import annotations

import concurrent.futures
import math
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SHADERS_DIR = ROOT / "native" / "shaders"
TOOLS_DIR = ROOT / "tools"
ENV_HLSL = SHADERS_DIR / "dolly_env_render.hlsl"
ENV_CPP = ROOT / "native" / "src" / "dolly_env_render_dx11.cpp"

if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
import compile_weather_shaders as shader_tool


def _smoothstep(edge0: float, edge1: float, x: float) -> float:
    t = max(0.0, min(1.0, (x - edge0) / (edge1 - edge0)))
    return t * t * (3.0 - 2.0 * t)


def _deposit_slope(up: float, sand: bool, edge_noise: float = 0.5) -> float:
    if sand:
        return _smoothstep(0.58, 0.92, up + (edge_noise - 0.5) * 0.14)
    return _smoothstep(0.20, 0.65, up)


def _track_left(age: float, fill_tau: float, wind_speed: float, precip_intensity: float) -> float:
    eff_rate = (
        1.0
        + 0.55 * max(0.0, min(1.0, precip_intensity - 0.5))
        + 0.45 * max(0.0, min(1.0, wind_speed / 320.0))
    )
    eff_tau = max(fill_tau, 1.0) / eff_rate
    floor_fresh = math.exp(-6.0)
    raw = (math.exp(-max(age, 0.0) / eff_tau) - floor_fresh) / (1.0 - floor_fresh)
    return max(0.0, min(1.0, raw))


def _compile_strict_no_warnings(fxc: Path, source: Path, req: shader_tool.Request) -> tuple[str, int, str]:
    with tempfile.TemporaryDirectory(prefix="dolly_d13_wx_") as tmp:
        out = Path(tmp) / "out.cso"
        args = [str(fxc), "/nologo", "/WX", "/T", req.target, "/E", req.entry]
        if req.flags & shader_tool.D3DCOMPILE_ENABLE_STRICTNESS:
            args.append("/Ges")
        if req.flags & shader_tool.D3DCOMPILE_OPTIMIZATION_LEVEL3:
            args.append("/O3")
        args += ["/Qstrip_reflect", "/Qstrip_debug", "/Qstrip_priv"]
        for name, value in req.defines:
            args += ["/D", f"{name}={value}"]
        args += ["/Fo", str(out), str(source)]
        proc = subprocess.run(args, capture_output=True, text=True)
        diag = (proc.stdout + "\n" + proc.stderr).strip()
        if proc.returncode != 0 or not out.is_file():
            return req.name, proc.returncode or 1, diag
        dxbc = out.read_bytes()
        if len(dxbc) < 32 or dxbc[:4] != b"DXBC":
            return req.name, 1, "invalid DXBC header"
        declared = struct.unpack_from("<I", dxbc, 24)[0]
        if declared != len(dxbc):
            return req.name, 1, f"DXBC length mismatch: header={declared} actual={len(dxbc)}"
        return req.name, 0, diag


class WeatherD13ShaderCompilation(unittest.TestCase):
    def test_compile_all_shipped_permutations_clean_dxbc_zero_warnings(self):
        requests = shader_tool.shipped_requests()
        self.assertGreaterEqual(len(requests), 30)

        with tempfile.TemporaryDirectory(prefix="dolly_d13_build_") as tmp:
            out_dir = Path(tmp) / "out"
            obj_dir = Path(tmp) / "obj"
            cmd = [
                sys.executable,
                str(TOOLS_DIR / "compile_weather_shaders.py"),
                "--shaders",
                str(SHADERS_DIR),
                "--out",
                str(out_dir),
                "--obj",
                str(obj_dir),
            ]
            proc = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(
                proc.returncode,
                0,
                f"compile_weather_shaders.py failed:\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}",
            )
            self.assertEqual(proc.stderr.strip(), "", f"unexpected stderr:\n{proc.stderr}")
            self.assertNotIn("warning", proc.stdout.lower())

            dxbc_hpp = out_dir / "dolly_weather_dxbc_generated.hpp"
            dxbc_cpp = out_dir / "dolly_weather_dxbc_generated.cpp"
            hlsl_hpp = out_dir / "dolly_weather_hlsl_sources_generated.hpp"
            for generated in (dxbc_hpp, dxbc_cpp, hlsl_hpp):
                self.assertTrue(generated.is_file(), f"missing generated file {generated.name}")
                self.assertGreater(generated.stat().st_size, 128)

            self.assertIn(f"kEmbeddedCount = {len(requests)}u;", dxbc_hpp.read_text(encoding="utf-8"))

            cso_files = sorted(obj_dir.glob("*.cso"))
            self.assertEqual(len(cso_files), len(requests))
            for cso in cso_files:
                data = cso.read_bytes()
                self.assertGreaterEqual(len(data), 32, f"{cso.name} truncated")
                self.assertEqual(data[:4], b"DXBC", f"{cso.name} missing DXBC magic")
                declared_size = struct.unpack_from("<I", data, 24)[0]
                self.assertEqual(declared_size, len(data), f"{cso.name} DXBC size mismatch")

        # Verify strict /WX zero-warning compilation for every env and wind-fluid shader entry.
        fxc = shader_tool.find_fxc()
        if fxc is not None:
            env_and_fluid = [
                r for r in requests
                if r.source in ("dolly_env_render.hlsl", "dolly_wind_fluid.hlsl")
            ]
            jobs = min(os.cpu_count() or 4, 8)
            with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
                results = list(
                    pool.map(
                        lambda req: _compile_strict_no_warnings(fxc, SHADERS_DIR / req.source, req),
                        env_and_fluid,
                    )
                )
            failures = [(name, diag) for name, rc, diag in results if rc != 0 or "warning" in diag.lower()]
            self.assertEqual(
                failures,
                [],
                "STRICT_O3 /WX shader warnings or errors:\n"
                + "\n".join(f"  {name}: {diag}" for name, diag in failures),
            )


class WeatherD13HlslInvariants(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.hlsl_bytes = ENV_HLSL.read_bytes()
        cls.hlsl = cls.hlsl_bytes.decode("utf-8")
        cls.cpp = ENV_CPP.read_text(encoding="utf-8")

    def test_line_endings_no_bom_no_em_dash_and_mit_attribution(self):
        self.assertNotIn(b"\r", self.hlsl_bytes, "HLSL must use LF line endings")
        self.assertFalse(self.hlsl_bytes.startswith(b"\xef\xbb\xbf"), "HLSL must not have UTF-8 BOM")
        self.assertNotIn("\u2014", self.hlsl, "no em dashes in HLSL")
        self.assertNotIn("\u2014", self.cpp, "no em dashes in C++")
        self.assertIn("MIT License", self.hlsl)
        self.assertIn("Copyright (c) 2026 Wockstajit", self.hlsl)
        self.assertIn("PR #243", self.hlsl)
        self.assertIn("PR #243", self.cpp)

    def test_preserves_wave_d0_registers_and_permutation_defines(self):
        self.assertIn("float2 DepthTexelCenter(float2 px)", self.hlsl)
        self.assertIn("float3 SurfacePointAt(float2 px, float3 center, float3 normal)", self.hlsl)
        self.assertIn("DepthTexelCenter(px)", self.hlsl)
        self.assertIn("SurfacePointAt(px, atPos, rawNormal)", self.hlsl)
        self.assertIn("cbuffer EnvConstants : register(b0)", self.hlsl)
        self.assertIn("RWTexture3D<float> sunBakeOut : register(u0)", self.hlsl)
        for slot in range(18):
            self.assertRegex(self.hlsl, rf"register\(t{slot}\)", f"missing register t{slot}")
        for macro in ("ENV_COAT_SOLID", "ENV_COAT_WET", "ENV_AIR_VOL", "ENV_PLUMES", "ENV_KICKUP"):
            self.assertIn(f"#ifndef {macro}", self.hlsl)

    def test_surface_classification_and_deposit_slope_present(self):
        self.assertIn("float DepositSlope(float up, bool sand, float edgeNoise)", self.hlsl)
        self.assertIn("smoothstep(0.58, 0.92,", self.hlsl)
        self.assertIn("smoothstep(0.20, 0.65, up)", self.hlsl)
        self.assertIn("SurfaceClass ClassifyCoatingSurface(", self.hlsl)
        for sym in ("isGround", "isProp", "isHighRoof", "CoatingFloorHeight", "SampleFloorBelowSmooth"):
            self.assertIn(sym, self.hlsl)

    def test_low_cap_wall_drift_corner_probe_and_banked_normals(self):
        self.assertNotIn("float BankHeight(", self.hlsl, "old tall 16 HU wall-smear BankHeight must be removed")
        self.assertIn("WallDriftResult ComputeWallDrift(", self.hlsl)
        self.assertIn("float wallH = lerp(1.5, sand ? 4.0 : 5.0, broad)", self.hlsl)
        self.assertIn("float propH = lerp(sand ? 5.0 : 7.0, sand ? 14.0 : 18.0, broad)", self.hlsl)
        self.assertIn("outDir * 130.0", self.hlsl)
        self.assertIn("propSpots *= smoothstep(0.06, 0.24, surfNormal.z);", self.hlsl)
        self.assertIn("void ScreenSpaceCornerProbe(", self.hlsl)
        self.assertIn("lerp(1.0, 0.48, convexEdge)", self.hlsl)
        self.assertIn("float3 BankedDriftNormal(", self.hlsl)
        self.assertIn("float3 FloorWallGradient(", self.hlsl)
        self.assertIn("float2 DriftWindRipples(", self.hlsl)

    def test_rain_impulse_coalesce_17tap_soaked_and_runoff_streaks(self):
        self.assertNotIn("float2 RippleSlope(", self.hlsl, "old uniform RippleSlope should be replaced")
        self.assertIn("float2 RainImpulse(float2 uv, float footprint, float time)", self.hlsl)
        self.assertIn("footprint < 0.6", self.hlsl)
        self.assertIn("< 0.68) continue;", self.hlsl)
        self.assertIn("0.14 * sin(2.0 * ang + s1)", self.hlsl)
        self.assertIn("0.11 * sin(3.0 * ang - s2)", self.hlsl)
        self.assertIn("0.07 * cos(5.0 * ang + s1 * 1.7)", self.hlsl)
        self.assertIn("arcBreak", self.hlsl)
        self.assertIn("float RainDropCoalesce(float3 p, float localWet, float clumpBias, float dist)", self.hlsl)
        self.assertIn("localWet > 0.02 && localWet < 0.90 && dist < 700.0", self.hlsl)
        self.assertIn("float SoakedOpenAt(float3 p)", self.hlsl)
        self.assertIn("kSoakTaps[16]", self.hlsl)
        self.assertIn("float3 RainRunoffStreaks(", self.hlsl)

    def test_wind_wall_pull_and_track_refill_decay(self):
        self.assertIn("float4 WindAt(float3 p)", self.hlsl)
        self.assertIn("air.w > 0.01", self.hlsl)
        self.assertIn("24.0 * gridWindow.zw", self.hlsl)
        self.assertIn("float4 air = WindAt(q);", self.hlsl)
        self.assertIn("float4 localAir = WindAt(surfPos);", self.hlsl)
        self.assertIn("float TrackLeft(float age, float fillTau, float windSpeed, float precipIntensity)", self.hlsl)
        self.assertIn("TrackLeft(age, trailInfo.y, coatingInfo.z, styleA.y)", self.hlsl)
        self.assertIn("TrackLeft(rimAge * 1.35, trailInfo.y, coatingInfo.z, styleA.y)", self.hlsl)

    def test_deposit_slope_and_track_left_math_properties(self):
        # Vertical step risers and walls receive zero top deposit for both snow and sand.
        self.assertEqual(_deposit_slope(0.0, sand=False), 0.0)
        self.assertEqual(_deposit_slope(0.0, sand=True), 0.0)
        # Horizontal stair treads and flat ledges receive full deposit.
        self.assertEqual(_deposit_slope(1.0, sand=False), 1.0)
        self.assertEqual(_deposit_slope(1.0, sand=True), 1.0)
        # Sand sheds steeper slopes (~34 deg, nz ~= 0.56) where snow still clings.
        self.assertEqual(_deposit_slope(0.55, sand=True), 0.0)
        self.assertGreater(_deposit_slope(0.55, sand=False), 0.8)

        # Fresh tracks start at 1.0, decay monotonically over time, and refill faster in heavier storms.
        self.assertAlmostEqual(_track_left(0.0, 120.0, 0.0, 0.5), 1.0, places=6)
        calm_30s = _track_left(30.0, 120.0, 40.0, 0.5)
        blizzard_30s = _track_left(30.0, 120.0, 320.0, 1.5)
        self.assertLess(calm_30s, 1.0)
        self.assertGreater(calm_30s, 0.0)
        self.assertLess(blizzard_30s, calm_30s)
        self.assertEqual(_track_left(1000.0, 120.0, 180.0, 1.0), 0.0)

    def test_cpp_cbuffer_alignment_assertion_intact(self):
        self.assertIn("static_assert(sizeof(EnvConstants) % 16 == 0", self.cpp)


if __name__ == "__main__":
    unittest.main()
