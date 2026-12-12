"""Optional Webcam MediaPipe Face Landmarker add-on for Deadlock Dolly.

Keeps Dolly's core Windows distribution lean by loading ``cv2`` and
``mediapipe`` lazily from either the active Python environment or an isolated
user add-on directory (``%LOCALAPPDATA%\\DeadlockDolly\\addons\\mediapipe_face``).

Outputs the exact same 52 Apple ARKit blendshapes + head rotation (degrees)
format used by :mod:`dolly.face_capture`, feeding directly into the shared
One-Euro filter, neutral calibration, live hero rig streaming, and RDP
Anim timeline keyframe recorder.
"""
from __future__ import annotations

import atexit
from collections import deque
from dataclasses import dataclass
import logging
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import threading
import time
from typing import Callable
import urllib.request
import weakref

from . import face_capture as fc
from .tls import default_ssl_context

LOG = logging.getLogger("dolly.webcam_face")
_ACTIVE_TRACKERS: "weakref.WeakSet[WebcamFaceTracker]" = weakref.WeakSet()


def shutdown_all_trackers() -> None:
    for tracker in list(_ACTIVE_TRACKERS):
        try:
            tracker.stop()
        except Exception:
            pass


atexit.register(shutdown_all_trackers)

MODEL_FILENAME = "face_landmarker.task"
MODEL_URL = (
    "https://storage.googleapis.com/mediapipe-models/face_landmarker/"
    "face_landmarker/float16/1/face_landmarker.task"
)
_ADDON_SUBDIR = Path("DeadlockDolly") / "addons" / "mediapipe_face"


def default_addon_dir() -> Path:
    base = os.environ.get("LOCALAPPDATA")
    if base:
        return Path(base) / _ADDON_SUBDIR
    return Path.home() / ".deadlock_dolly" / "addons" / "mediapipe_face"


def _ensure_addon_sys_path(addon_dir: Path) -> Path:
    site = addon_dir / "site-packages"
    if site.is_dir():
        site_str = str(site)
        if site_str not in sys.path:
            sys.path.insert(0, site_str)
    return site


@dataclass(frozen=True)
class AddonStatus:
    addon_dir: Path
    has_cv2: bool
    has_mediapipe: bool
    has_model: bool
    model_path: Path

    @property
    def ready(self) -> bool:
        return self.has_cv2 and self.has_mediapipe and self.has_model

    @property
    def summary(self) -> str:
        if self.ready:
            return "Webcam add-on ready (OpenCV + MediaPipe Face Landmarker)."
        missing = []
        if not self.has_cv2:
            missing.append("opencv-python-headless")
        if not self.has_mediapipe:
            missing.append("mediapipe")
        if not self.has_model:
            missing.append(MODEL_FILENAME)
        return "Webcam add-on not installed (missing: " + ", ".join(missing) + ")."


def addon_status(addon_dir: Path | None = None) -> AddonStatus:
    """Inspect whether OpenCV, MediaPipe, and ``face_landmarker.task`` are available."""
    root = Path(addon_dir) if addon_dir is not None else default_addon_dir()
    _ensure_addon_sys_path(root)
    has_cv2 = _can_import("cv2")
    has_mp = _can_import("mediapipe")
    model = root / MODEL_FILENAME
    has_model = model.is_file() and model.stat().st_size > 100_000
    return AddonStatus(
        addon_dir=root,
        has_cv2=has_cv2,
        has_mediapipe=has_mp,
        has_model=has_model,
        model_path=model,
    )


def _can_import(module_name: str) -> bool:
    try:
        __import__(module_name)
        return True
    except Exception:
        return False


def _find_installer_python() -> list[str] | None:
    """Find a Python 3.10-3.12 interpreter capable of running ``pip install``."""
    if not getattr(sys, "frozen", False) and (3, 10) <= sys.version_info[:2] <= (3, 12):
        return [sys.executable]
    py_launcher = shutil.which("py")
    if py_launcher:
        for ver in ("-3.12", "-3.11", "-3.10"):
            try:
                proc = subprocess.run(
                    [py_launcher, ver, "-c", "import pip"],
                    capture_output=True,
                    timeout=10,
                    check=False,
                )
                if proc.returncode == 0:
                    return [py_launcher, ver]
            except OSError:
                continue
    if not getattr(sys, "frozen", False):
        return [sys.executable]
    python_exe = shutil.which("python")
    if python_exe:
        return [python_exe]
    return None


def _download_model(destination: Path) -> None:
    destination.parent.mkdir(parents=True, exist_ok=True)
    tmp = destination.with_suffix(".task.part")
    try:
        with urllib.request.urlopen(MODEL_URL, timeout=60, context=default_ssl_context()) as resp:
            data = resp.read()
        if len(data) < 100_000:
            raise RuntimeError("Downloaded face_landmarker.task was unexpectedly small")
        tmp.write_bytes(data)
        tmp.replace(destination)
    finally:
        if tmp.exists():
            try:
                tmp.unlink()
            except OSError:
                pass


def install_webcam_addon(
    addon_dir: Path | None = None,
    *,
    on_progress: Callable[[str], None] | None = None,
) -> AddonStatus:
    """Install optional MediaPipe + OpenCV packages and model into ``addon_dir``."""
    root = Path(addon_dir) if addon_dir is not None else default_addon_dir()
    root.mkdir(parents=True, exist_ok=True)
    site = root / "site-packages"
    status = addon_status(root)
    if status.ready:
        return status

    def _note(msg: str) -> None:
        if on_progress is not None:
            on_progress(msg)

    if not (status.has_cv2 and status.has_mediapipe):
        py_cmd = _find_installer_python()
        if py_cmd is None:
            raise RuntimeError(
                "Could not find Python 3.10-3.12 with pip to install the optional Webcam add-on. "
                "Install Python 3.12 or install mediapipe + opencv-python-headless into:\n"
                f"{site}"
            )
        site.mkdir(parents=True, exist_ok=True)
        _note("Installing mediapipe and opencv-python-headless into Dolly add-on folder...")
        proc = subprocess.run(
            [*py_cmd, "-m", "pip", "install", "--upgrade", "--target", str(site),
             "mediapipe", "opencv-python-headless"],
            capture_output=True,
            text=True,
            timeout=300,
            check=False,
        )
        if proc.returncode != 0:
            tail = (proc.stderr or proc.stdout or "").strip().splitlines()[-8:]
            raise RuntimeError("Webcam add-on pip install failed:\n" + "\n".join(tail))

    if not status.has_model:
        _note("Downloading MediaPipe face_landmarker.task (~3.7 MB)...")
        _download_model(root / MODEL_FILENAME)

    _ensure_addon_sys_path(root)
    final = addon_status(root)
    if not final.ready:
        raise RuntimeError(f"Webcam add-on install finished incomplete: {final.summary}")
    _note("Webcam add-on installed and ready.")
    return final


PREVIEW_WIDTH = 160
PREVIEW_HEIGHT = 120


def rgb_to_ppm(width: int, height: int, rgb_bytes: bytes) -> bytes:
    """Encode packed 8-bit RGB bytes as a PPM (P6) image for native ``tk.PhotoImage``."""
    if width <= 0 or height <= 0 or len(rgb_bytes) != width * height * 3:
        raise ValueError("Invalid RGB preview buffer dimensions")
    return f"P6\n{width} {height}\n255\n".encode("ascii") + rgb_bytes


def matrix_to_head_pose(matrix_4x4) -> dict[str, float]:
    """Extract 6-DoF head rotation (degrees) and translation (cm) from a 4x4 facial transform.

    MediaPipe's facial transformation matrix stores rotation in ``[0..2][0..2]`` and
    camera-space translation in column 3 (``+X`` right, ``+Y`` up, ``-Z`` away from camera,
    in centimeters).
    """
    try:
        r00 = float(matrix_4x4[0][0])
        r10 = float(matrix_4x4[1][0])
        r20 = float(matrix_4x4[2][0])
        r21 = float(matrix_4x4[2][1])
        r22 = float(matrix_4x4[2][2])
    except (IndexError, TypeError, ValueError):
        return {}
    if not all(math.isfinite(v) for v in (r00, r10, r20, r21, r22)):
        return {}
    sy = math.sqrt(r00 * r00 + r10 * r10)
    if sy > 1e-6:
        pitch = math.degrees(math.atan2(r21, r22))
        yaw = math.degrees(math.atan2(-r20, sy))
        roll = math.degrees(math.atan2(r10, r00))
    else:
        pitch = math.degrees(math.atan2(-float(matrix_4x4[1][2]), float(matrix_4x4[1][1])))
        yaw = math.degrees(math.atan2(-r20, sy))
        roll = 0.0
    pose: dict[str, float] = {
        "headPitch": max(-60.0, min(60.0, pitch)),
        "headYaw": max(-80.0, min(80.0, yaw)),
        "headRoll": max(-60.0, min(60.0, roll)),
    }
    try:
        tx = float(matrix_4x4[0][3])
        ty = float(matrix_4x4[1][3])
        tz = float(matrix_4x4[2][3])
        if all(math.isfinite(v) for v in (tx, ty, tz)):
            pose["headX"] = max(-200.0, min(200.0, tx))
            pose["headY"] = max(-200.0, min(200.0, ty))
            pose["headZ"] = max(-300.0, min(300.0, tz))
    except (IndexError, TypeError, ValueError):
        pass
    return pose


def matrix_to_head_degrees(matrix_4x4) -> dict[str, float]:
    """Extract ``(headPitch, headYaw, headRoll)`` in degrees from a 4x4 facial transform."""
    pose = matrix_to_head_pose(matrix_4x4)
    if not pose:
        return {}
    return {k: pose[k] for k in ("headPitch", "headYaw", "headRoll") if k in pose}


def _open_video_capture(cv2, camera_index: int):
    """Open webcam trying DSHOW -> MSMF -> default backends with low-latency settings."""
    backends: list[int] = []
    if os.name == "nt":
        for attr in ("CAP_DSHOW", "CAP_MSMF", "CAP_ANY"):
            val = getattr(cv2, attr, None)
            if val is not None and val not in backends:
                backends.append(int(val))
    if not backends:
        backends = [0]
    for backend in backends:
        cap = None
        try:
            cap = cv2.VideoCapture(camera_index, backend)
            if cap is not None and cap.isOpened():
                # Configure fast 640x480 @ 30fps and 1-frame buffer to eliminate webcam lag.
                try:
                    cap.set(getattr(cv2, "CAP_PROP_BUFFERSIZE", 38), 1)
                    cap.set(getattr(cv2, "CAP_PROP_FRAME_WIDTH", 3), 640)
                    cap.set(getattr(cv2, "CAP_PROP_FRAME_HEIGHT", 4), 480)
                    cap.set(getattr(cv2, "CAP_PROP_FPS", 5), 30)
                except Exception:
                    pass
                return cap
        except Exception:
            pass
        if cap is not None:
            try:
                cap.release()
            except Exception:
                pass
    return None


def extract_mediapipe_blendshapes(categories) -> dict[str, float]:
    """Convert MediaPipe FaceLandmarker blendshape categories to ARKit 52 dict."""
    out: dict[str, float] = {}
    lookup = {name.casefold(): name for name in fc.ARKIT_52}
    for cat in categories or ():
        name = getattr(cat, "category_name", "") or ""
        score = getattr(cat, "score", 0.0)
        canonical = lookup.get(name.casefold())
        if canonical is not None and isinstance(score, (int, float)) and math.isfinite(float(score)):
            out[canonical] = max(0.0, min(1.0, float(score)))
    return out


class WebcamFaceTracker:
    """Threaded webcam tracker producing the same live interface as LiveLinkFaceReceiver."""

    def __init__(
        self,
        config: fc.FaceCaptureConfig | None = None,
        *,
        camera_index: int = 0,
        addon_dir: Path | None = None,
        on_frame: Callable[[dict, dict, float], None] | None = None,
    ):
        self.config = config or fc.FaceCaptureConfig()
        self.camera_index = max(0, int(camera_index))
        self.addon_dir = Path(addon_dir) if addon_dir is not None else default_addon_dir()
        self._on_frame = on_frame
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None
        self._filters: dict[str, fc.OneEuroFilter] = {}
        self._neutral_bs: dict[str, float] = {}
        self._neutral_he: dict[str, float] = {}
        self._raw_bs: dict[str, float] = {}
        self._raw_he: dict[str, float] = {}
        self._smoothed_he: dict[str, float] = {}
        self._latest_pose: dict = {}
        self._latest_facs24: dict = {}
        self._latest_preview_ppm: bytes | None = None
        self._face_detected: bool = False
        self._stats = fc.FaceCaptureStats()
        self._recording = False
        self._recorded_samples: list[tuple[float, dict]] = []
        self._fps_times: deque[float] = deque()
        self._error: str = ""

    @property
    def last_error(self) -> str:
        with self._lock:
            return self._error

    def start(self) -> None:
        if self._thread is not None and self._thread.is_alive():
            return
        status = addon_status(self.addon_dir)
        if not status.ready:
            raise RuntimeError(status.summary)
        self._stop.clear()
        with self._lock:
            self._error = ""
        self._thread = threading.Thread(target=self._run, name="dolly-webcam-face", daemon=True)
        self._thread.start()
        _ACTIVE_TRACKERS.add(self)

    def stop(self) -> None:
        self._stop.set()
        _ACTIVE_TRACKERS.discard(self)
        thread = self._thread
        self._thread = None
        if thread is not None and thread.is_alive():
            thread.join(timeout=2.0)

    def calibrate_neutral(self) -> None:
        with self._lock:
            self._neutral_bs = dict(self._raw_bs)
            self._neutral_he = dict(self._raw_he)
            self._filters.clear()
            self._stats.calibrated = True

    def clear_calibration(self) -> None:
        with self._lock:
            self._neutral_bs.clear()
            self._neutral_he.clear()
            self._filters.clear()
            self._stats.calibrated = False

    def start_recording(self) -> None:
        with self._lock:
            self._recorded_samples = []
            self._recording = True

    def stop_recording(self) -> list[tuple[float, dict]]:
        with self._lock:
            self._recording = False
            samples = list(self._recorded_samples)
            self._recorded_samples = []
            return samples

    def head_xyz_cm(self) -> tuple[float, float, float]:
        """Calibrated, smoothed 3D head delta (x, y, z) in centimeters."""
        with self._lock:
            return (
                float(self._smoothed_he.get("headX", 0.0)),
                float(self._smoothed_he.get("headY", 0.0)),
                float(self._smoothed_he.get("headZ", 0.0)),
            )

    def latest_preview_ppm(self) -> tuple[bytes | None, bool]:
        """Return ``(ppm_bytes, face_detected)`` for the live webcam preview thumbnail."""
        with self._lock:
            return self._latest_preview_ppm, self._face_detected

    def snapshot(self) -> tuple[dict, dict, fc.FaceCaptureStats]:
        with self._lock:
            return (
                dict(self._latest_pose),
                dict(self._latest_facs24),
                fc.FaceCaptureStats(**self._stats.__dict__),
            )

    def _ingest_frame(self, raw_bs: dict[str, float], raw_he: dict[str, float], ts: float) -> None:
        cb = self._on_frame
        with self._lock:
            self._raw_bs = dict(raw_bs)
            self._raw_he = dict(raw_he)
            smoothed_bs: dict[str, float] = {}
            for name, val in raw_bs.items():
                zeroed = max(0.0, min(1.0, val - self._neutral_bs.get(name, 0.0)))
                flt = self._filters.get(name)
                if flt is None:
                    flt = fc.OneEuroFilter(self.config.smoothing_min_cutoff, self.config.smoothing_beta)
                    self._filters[name] = flt
                smoothed_bs[name] = max(0.0, min(1.0, flt.filter(zeroed, ts)))
            smoothed_he: dict[str, float] = {}
            for name, val in raw_he.items():
                if name in fc.ARKIT_HEAD_TRANSLATION and name not in self._neutral_he:
                    # Auto-anchor 3D head XYZ resting origin on the first detected face frame.
                    self._neutral_he[name] = val
                zeroed = val - self._neutral_he.get(name, 0.0)
                flt = self._filters.get(name)
                if flt is None:
                    flt = fc.OneEuroFilter(self.config.smoothing_min_cutoff, self.config.smoothing_beta)
                    self._filters[name] = flt
                smoothed_he[name] = flt.filter(zeroed, ts)
            self._smoothed_he = smoothed_he

            pose = fc.arkit_to_rig_pose(
                smoothed_bs,
                smoothed_he,
                gain=self.config.gain,
                head_gain=self.config.head_gain,
                eye_gain=self.config.eye_gain,
                head_xyz_gain=self.config.head_xyz_gain,
                drive_head=self.config.drive_head,
                drive_head_xyz=self.config.drive_head_xyz,
                head_xyz_mode=self.config.head_xyz_mode,
                drive_eyes=self.config.drive_eyes,
                drive_morphs=self.config.drive_morphs,
                deadzone=self.config.deadzone,
            )
            facs24 = fc.arkit_to_facs24(smoothed_bs)
            self._latest_pose = pose
            self._latest_facs24 = facs24
            self._stats.packets_received += 1
            self._stats.last_sender = f"webcam:{self.camera_index}"
            self._stats.last_packet_time = ts
            self._fps_times.append(ts)
            cutoff = ts - 1.0
            while self._fps_times and self._fps_times[0] < cutoff:
                self._fps_times.popleft()
            self._stats.fps = float(len(self._fps_times))
            if self._recording and len(self._recorded_samples) < fc.MAX_RECORDED_SAMPLES:
                self._recorded_samples.append((ts, pose))

        if cb is not None:
            try:
                cb(pose, facs24, ts)
            except Exception:
                LOG.debug("WebcamFaceTracker callback failed", exc_info=True)

    def _run(self) -> None:
        _ensure_addon_sys_path(self.addon_dir)
        cap = None
        landmarker = None
        try:
            import cv2
            import mediapipe as mp
            from mediapipe.tasks import python as mp_python
            from mediapipe.tasks.python import vision as mp_vision

            options = mp_vision.FaceLandmarkerOptions(
                base_options=mp_python.BaseOptions(
                    model_asset_path=str(self.addon_dir / MODEL_FILENAME)
                ),
                running_mode=mp_vision.RunningMode.VIDEO,
                output_face_blendshapes=True,
                output_facial_transformation_matrixes=True,
                num_faces=1,
            )
            landmarker = mp_vision.FaceLandmarker.create_from_options(options)
            cap = _open_video_capture(cv2, self.camera_index)
            if not cap or not cap.isOpened():
                with self._lock:
                    self._error = (
                        f"Could not open webcam {self.camera_index}. "
                        "Check camera permissions or try another camera index."
                    )
                return
            t0 = time.monotonic()
            last_ms = -1
            last_preview_t = 0.0
            while not self._stop.is_set():
                ok, frame_bgr = cap.read()
                if not ok or frame_bgr is None:
                    time.sleep(0.01)
                    continue
                if self.config.mirror:
                    frame_bgr = cv2.flip(frame_bgr, 1)
                frame_rgb = cv2.cvtColor(frame_bgr, cv2.COLOR_BGR2RGB)
                mp_img = mp.Image(image_format=mp.ImageFormat.SRGB, data=frame_rgb)
                now = time.monotonic()
                ts_ms = int((now - t0) * 1000.0)
                if ts_ms <= last_ms:
                    ts_ms = last_ms + 1
                last_ms = ts_ms
                result = landmarker.detect_for_video(mp_img, ts_ms)
                detected = bool(result.face_blendshapes)
                if now - last_preview_t >= 0.066:
                    try:
                        thumb = cv2.resize(frame_rgb, (PREVIEW_WIDTH, PREVIEW_HEIGHT),
                                           interpolation=cv2.INTER_AREA)
                        ppm = rgb_to_ppm(PREVIEW_WIDTH, PREVIEW_HEIGHT, thumb.tobytes())
                        with self._lock:
                            self._latest_preview_ppm = ppm
                            self._face_detected = detected
                        last_preview_t = now
                    except Exception:
                        pass
                if detected:
                    raw_bs = extract_mediapipe_blendshapes(result.face_blendshapes[0])
                    raw_he = (
                        matrix_to_head_pose(result.facial_transformation_matrixes[0])
                        if result.facial_transformation_matrixes
                        else {}
                    )
                    self._ingest_frame(raw_bs, raw_he, now)
                else:
                    with self._lock:
                        self._face_detected = False
        except Exception as exc:
            LOG.warning("WebcamFaceTracker stopped with error", exc_info=True)
            with self._lock:
                self._error = str(exc)
        finally:
            if cap is not None:
                try:
                    cap.release()
                except Exception:
                    pass
            if landmarker is not None:
                try:
                    landmarker.close()
                except Exception:
                    pass
            _ACTIVE_TRACKERS.discard(self)


__all__ = [
    "AddonStatus",
    "MODEL_FILENAME",
    "MODEL_URL",
    "PREVIEW_HEIGHT",
    "PREVIEW_WIDTH",
    "WebcamFaceTracker",
    "addon_status",
    "default_addon_dir",
    "extract_mediapipe_blendshapes",
    "install_webcam_addon",
    "matrix_to_head_degrees",
    "matrix_to_head_pose",
    "rgb_to_ppm",
    "shutdown_all_trackers",
]
