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
        radius = _finite(self.radius, "Radius")
        height = _finite(self.height, "Height offset")
        if radius <= 0:
            raise ValueError("Enter a positive radius.")
        if max(abs(cx) + radius, abs(cy) + radius, abs(cz), abs(cz + height)) > AUTHORED_POSITION_LIMIT:
            raise ValueError("The circle leaves the supported camera position range.")
        angle = math.remainder(_finite(self.angle, "Start angle"), 360)
        sweep = (-1 if self.clockwise else 1) * 360 * turns
        pitch = math.degrees(math.atan2(height, radius))
        yaw_start = angle + 180
        samples = {}
        if project.keyframes:
            for name in ("aspect_ratio", "roll"):
                samples[name] = project._camera_channel_samples(name)
            if any(key.lens_scale is not None for key in project.keyframes):
                samples["lens_scale"] = project._camera_channel_samples("lens_scale")
            # Use the equivalent starting yaw nearest the shot's existing yaw.
            if project.rotation_mode == "unwrapped":
                reference = project._camera_channel_samples("yaw").evaluate(self.start)
                yaw_start = reference + math.remainder(yaw_start - reference, 360)
                if math.ulp(yaw_start) >= abs(sweep / segments):
                    raise ValueError("The existing unwrapped yaw is too large to represent this circle.")

        times = [self.start + duration * (index / segments) for index in range(segments)] + [self.end]
        if any(right <= left for left, right in pairwise(times)):
            raise ValueError("This time range is too short for the requested number of turns.")
        speed = math.radians(sweep) * radius / duration if project.interpolation == "smooth" else 0.0
        keys = []
        for index, time in enumerate(times):
            delta = sweep * ((time - self.start) / duration)
            phase = math.radians(angle + delta)
            cosine, sine = math.cos(phase), math.sin(phase)
            framing = {"roll": 0.0, "aspect_ratio": project.standard_aspect}
            framing.update((name, curve.evaluate(time)) for name, curve in samples.items())
            key = Keyframe(time, cx + radius * cosine, cy + radius * sine, cz + height,
                           pitch, yaw_start + delta, **framing)
            if project.interpolation == "smooth":
                for axis, slope in zip(("x", "y", "z"), (-speed * sine, speed * cosine, 0.0)):
                    if index == 0:
                        key.tangents[axis] = CameraTangent("broken", 0.0, slope)
                    elif index == segments:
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
        for begin, end in pairwise(times):
            for fraction in (0.25, 0.5, 0.75):
                time = begin + (end - begin) * fraction
                phase = math.radians(angle + sweep * ((time - self.start) / duration))
                expected = (self.center_x + self.radius * math.cos(phase),
                            self.center_y + self.radius * math.sin(phase), self.center_z + self.height)
                if math.dist([curve.evaluate(time) for curve in samples], expected) > self.radius * 0.01:
                    raise ValueError("The current interpolation bends this circle between keys. "
                                     "Adjust its time range or use Smooth interpolation.")
