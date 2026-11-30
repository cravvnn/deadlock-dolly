"""Bake a horizontal orbit into the standard editable camera keyframes."""
from __future__ import annotations

import math
from dataclasses import dataclass, replace
from itertools import pairwise

from .native_path import MAX_CAMERA_KEYS
from .path import (
    AUTHORED_POSITION_LIMIT,
    CameraTangent,
    Keyframe,
    Project,
    _finite,
    channel_value,
)

_SEGMENTS_PER_TURN = 72
_MAX_AIM_STEP = 6.0


def circle_duration(start: float, end: float) -> float:
    start = _finite(start, "Start time")
    end = _finite(end, "End time")
    if not 0 <= start < end:
        raise ValueError("Enter a non-negative start time and a later end time.")
    return end - start


@dataclass(frozen=True)
class Circle:
    start: float
    end: float
    turns: float
    center_x: float
    center_y: float
    center_z: float
    radius: float
    height: float
    angle: float
    clockwise: bool
    radius_y: float | None = None
    rotation: float = 0.0
    camera_yaw: float = 0.0
    camera_pitch: float = 0.0
    camera_roll: float = 0.0

    def camera_angles(self, dx, dy, *, yaw_reference):
        """Aim at the center with offsets, keeping yaw on the orbit's branch."""
        pitch = math.degrees(math.atan2(self.height, math.hypot(dx, dy))) + self.camera_pitch
        bearing = math.degrees(math.atan2(dy, dx)) + 180
        yaw = yaw_reference + math.remainder(bearing - yaw_reference, 360)
        return pitch, yaw + self.camera_yaw

    def _axes(self):
        radius_x = _finite(self.radius, "Radius X")
        radius_y = radius_x if self.radius_y is None else _finite(self.radius_y, "Radius Y")
        if min(radius_x, radius_y) <= 0:
            raise ValueError("Enter positive radii for both axes.")
        angle = math.radians(math.remainder(_finite(self.rotation, "Axis rotation"), 360))
        cosine, sine = math.cos(angle), math.sin(angle)
        return (radius_x * cosine, radius_x * sine), (-radius_y * sine, radius_y * cosine)

    def camera_keys(self, project: Project) -> tuple[list[Keyframe], int]:
        """Return camera keys for the edited shot and the number of replaced keys."""
        duration = circle_duration(self.start, self.end)
        turns = _finite(self.turns, "Turns")
        if turns <= 0:
            raise ValueError("Enter a positive number of turns or a positive speed.")
        before = [key for key in project.keyframes if key.time < self.start]
        after = [key for key in project.keyframes if key.time > self.end]
        replaced = len(project.keyframes) - len(before) - len(after)
        available = MAX_CAMERA_KEYS - len(before) - len(after) - 1
        required_segments = turns * _SEGMENTS_PER_TURN
        if available < 4 or required_segments > available:
            raise ValueError(f"This circle would exceed the {MAX_CAMERA_KEYS:,} camera key limit. "
                             "Use fewer turns or replace a larger range.")
        segments = max(4, math.ceil(required_segments))

        cx = _finite(self.center_x, "Center X")
        cy = _finite(self.center_y, "Center Y")
        cz = _finite(self.center_z, "Center Z")
        (ux, uy), (vx, vy) = self._axes()
        height = _finite(self.height, "Height offset")
        for label, value in (("Camera yaw", self.camera_yaw), ("Camera pitch", self.camera_pitch),
                             ("Camera roll", self.camera_roll)):
            if not -180 <= _finite(value, label) <= 180:
                raise ValueError(f"{label} offset must be between -180 and 180 degrees.")
        if max(abs(cx) + math.hypot(ux, vx), abs(cy) + math.hypot(uy, vy),
               abs(cz), abs(cz + height)) > AUTHORED_POSITION_LIMIT:
            raise ValueError("The orbit leaves the supported camera position range.")
        angle = math.remainder(_finite(self.angle, "Start angle"), 360)
        sweep = (-1 if self.clockwise else 1) * 360 * turns
        rotation = math.remainder(self.rotation, 360)
        initial_phase = math.radians(angle)
        initial_x = ux * math.cos(initial_phase) + vx * math.sin(initial_phase)
        initial_y = uy * math.cos(initial_phase) + vy * math.sin(initial_phase)
        yaw_start = angle + rotation + 180
        yaw_start += math.remainder(math.degrees(math.atan2(initial_y, initial_x)) + 180 - yaw_start, 360)
        yaw_shift = 0.0
        samples = {}
        if project.keyframes:
            samples["aspect_ratio"] = project._camera_channel_samples("aspect_ratio")
            if any(key.lens_scale is not None for key in project.keyframes):
                samples["lens_scale"] = project._camera_channel_samples("lens_scale")
            # Use the equivalent starting yaw nearest the shot's existing yaw.
            if project.rotation_mode == "unwrapped":
                reference = project._camera_channel_samples("yaw").evaluate(self.start)
                aligned_yaw = reference + math.remainder(yaw_start - reference, 360)
                yaw_shift = aligned_yaw - yaw_start
                if math.ulp(aligned_yaw) >= abs(sweep / segments):
                    raise ValueError("The existing unwrapped yaw is too large to represent this circle.")

        def sample(fraction):
            degrees = angle + sweep * fraction
            phase = math.radians(degrees)
            cosine, sine = math.cos(phase), math.sin(phase)
            dx, dy = ux * cosine + vx * sine, uy * cosine + vy * sine
            pitch, yaw = self.camera_angles(dx, dy, yaw_reference=degrees + rotation + 180)
            return fraction, cosine, sine, dx, dy, pitch, yaw

        # On narrow ellipses the viewing angle changes much faster near the
        # minor axis. Refine those intervals without increasing every step.
        knots = [sample(0.0)]
        pending = [sample(index / segments) for index in range(segments, 0, -1)]
        while pending:
            right = pending.pop()
            left = knots[-1]
            middle = sample((left[0] + right[0]) * 0.5)
            if (abs(right[-1] - left[-1]) > _MAX_AIM_STEP
                    or abs(right[-2] - left[-2]) > _MAX_AIM_STEP
                    or abs(middle[-2] - (left[-2] + right[-2]) * 0.5) > 0.3):
                if len(knots) + len(pending) >= available or not left[0] < middle[0] < right[0]:
                    raise ValueError("This orbit needs too many keys for accurate aim. Use fewer turns or a wider ellipse.")
                pending.extend((right, middle))
            else:
                knots.append(right)

        times = [self.start + duration * knot[0] for knot in knots[:-1]] + [self.end]
        if any(right <= left for left, right in pairwise(times)):
            raise ValueError("This time range is too short for the requested number of turns.")
        speed = math.radians(sweep) / duration if project.interpolation == "smooth" else 0.0
        keys = []
        for index, (time, (_, cosine, sine, dx, dy, pitch, yaw)) in enumerate(zip(times, knots)):
            framing = {"roll": self.camera_roll, "aspect_ratio": project.standard_aspect}
            framing.update((name, curve.evaluate(time)) for name, curve in samples.items())
            key = Keyframe(time, cx + dx, cy + dy, cz + height, pitch, yaw + yaw_shift, **framing)
            if project.interpolation == "smooth":
                slopes = (speed * (-ux * sine + vx * cosine), speed * (-uy * sine + vy * cosine), 0.0)
                for axis, slope in zip(("x", "y", "z"), slopes):
                    if index == 0:
                        key.tangents[axis] = CameraTangent("broken", 0.0, slope)
                    elif index == len(knots) - 1:
                        key.tangents[axis] = CameraTangent("broken", slope, 0.0)
                    else:
                        key.tangents[axis] = CameraTangent("linked", slope, slope)
            keys.append(key)
        if project.rotation_mode == "unwrapped" and after:
            # Keep later authored rotations, but join their equivalent yaw
            # branch so the camera doesn't unwind the orbit on departure.
            shift = 360.0 * round((keys[-1].yaw - channel_value(after[0], "yaw")) / 360)
            if shift:
                after = [replace(key, yaw=key.yaw + shift,
                                 curve_yaw=None if key.curve_yaw is None else key.curve_yaw + shift)
                         for key in after]
        return [*before, *keys, *after], replaced

    def check_interpolation(self, project: Project) -> None:
        """Detect when neighboring cameras pull Spline or Track off the orbit."""
        if project.interpolation not in ("spline", "track"):
            return
        samples = [project._camera_channel_samples(axis) for axis in "xyz"]
        times = [key.time for key in project.keyframes if self.start <= key.time <= self.end]
        duration = self.end - self.start
        angle = math.remainder(self.angle, 360)
        sweep = (-1 if self.clockwise else 1) * 360 * self.turns
        (ux, uy), (vx, vy) = self._axes()
        tolerance = max(math.hypot(ux, uy), math.hypot(vx, vy)) * 0.01
        for begin, end in pairwise(times):
            for fraction in (0.25, 0.5, 0.75):
                time = begin + (end - begin) * fraction
                phase = math.radians(angle + sweep * ((time - self.start) / duration))
                cosine, sine = math.cos(phase), math.sin(phase)
                expected = (self.center_x + ux * cosine + vx * sine,
                            self.center_y + uy * cosine + vy * sine, self.center_z + self.height)
                if math.dist([curve.evaluate(time) for curve in samples], expected) > tolerance:
                    raise ValueError("The current interpolation bends this circle between keys. "
                                     "Adjust its time range or use Smooth interpolation.")
