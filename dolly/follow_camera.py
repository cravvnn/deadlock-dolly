"""Validated settings for the stock spectator rig; no implicit game access.

The controller must establish replay ownership and typed capabilities before
creating a transaction. This module does not grant a camera owner or write
through the native effect allowlist.
"""
from dataclasses import dataclass
import math
import struct

PREFIX = "citadel_camera_override_"
ENABLED = "citadel_camera_overrides_enabled"
FOLLOW_AIM = "citadel_camera_spectator_auto_target_view"
# Reviewed build-6712 registration limits, not restore values.
BOUNDS = {
    "ads_fov": (20, 120), "fov": (50, 150),
    "ads_x_offset": (-400, 100), "x_offset": (-400, 100),
    "ads_y_offset": (-150, 150), "y_offset": (-150, 150),
    "ads_z_offset": (-150, 150), "z_offset": (-150, 150),
    "pivot_x_offset": (-100, 100), "pivot_y_offset": (-100, 100),
    "pivot_z_offset": (0, 200),
    "pivot_x_offset_crouching": (-100, 100),
    "pivot_y_offset_crouching": (-100, 100),
    "pivot_z_offset_crouching": (0, 200),
    "x_worst_case_offset": (-100, 100),
    "y_worst_case_offset": (-100, 100),
    "z_worst_case_offset": (-100, 100),
}
NAMES = tuple(PREFIX + suffix for suffix in BOUNDS) + (FOLLOW_AIM, ENABLED)


def validate_value(name, value):
    if name not in NAMES:
        raise ValueError("Unreviewed Game Follow setting")
    if isinstance(value, bool) or not isinstance(value, (float, int)) or not math.isfinite(value):
        raise ValueError("Game Follow settings must be finite numbers")
    low, high = (0, 1) if name in (ENABLED, FOLLOW_AIM) else BOUNDS[name[len(PREFIX):]]
    if not low <= value <= high or (name in (ENABLED, FOLLOW_AIM) and value not in (0, 1)):
        raise ValueError("Game Follow setting is outside its reviewed range: " + name)
    return float(value)


MODE_HERO_CHASE = 2
MODE_PLAYER_VIEW = 3


@dataclass(frozen=True)
class FollowSettings:
    """Camera-space height, distance behind the pivot, and shoulder to the right.

    Defaults to Deadlock's native PlayerView (mode 3) with the hero's stock
    camera rig (``custom_offsets=False``), so the camera naturally follows the
    character's movement, aim, and abilities without locking offsets. Setting
    ``custom_offsets=True`` applies custom ``distance``/``shoulder``/``height``
    overrides while keeping the chosen ``mode`` (``3`` PlayerView or ``2`` Hero
    Chase).
    """
    distance: float = 135
    shoulder: float = 34
    height: float = 0
    mode: int = MODE_PLAYER_VIEW
    custom_offsets: bool = False

    def values(self):
        if isinstance(self.mode, bool) or self.mode not in (MODE_HERO_CHASE, MODE_PLAYER_VIEW):
            raise ValueError("Game Follow mode must be PlayerView (3) or Hero Chase (2)")
        if not isinstance(self.custom_offsets, bool):
            raise ValueError("Game Follow custom_offsets must be a boolean")
        if isinstance(self.distance, bool) or not isinstance(self.distance, (int, float)) or self.distance < 0:
            raise ValueError("Game Follow distance must be nonnegative")
        # Validate UI inputs before negation can turn Boolean values into ints.
        for value in (self.shoulder, self.height):
            if isinstance(value, bool) or not isinstance(value, (int, float)):
                raise ValueError("Game Follow offsets must be numbers")
        checked = {
            PREFIX + "x_offset": -self.distance,
            PREFIX + "y_offset": -self.shoulder,
            PREFIX + "z_offset": self.height,
            FOLLOW_AIM: 1,
            ENABLED: 1 if self.custom_offsets else 0,
        }
        validated = {name: validate_value(name, value) for name, value in checked.items()}
        if not self.custom_offsets:
            return {FOLLOW_AIM: 1.0, ENABLED: 0.0}
        return validated


class FollowTransaction:
    """Save once, verify every write, and retain originals if restoration fails.

    read/write are caller-supplied typed, ownership-checked operations. Capability
    discovery belongs to the controller and must precede this transaction.
    In stock-rig mode (``custom_offsets=False``), overrides remain disabled so
    each hero's native Deadlock rig and movement offsets drive the camera.
    When custom offsets are enabled, standing and crouching share the current
    standing pivot while Follow owns the rig, ADS offsets and wall settings stay
    as found, and aimed FOV starts from the normal lens so weapon zoom is
    applied once.
    """
    def __init__(self, read, write):
        self.read = read
        self.write = write
        self.originals = {}
        self.restoring = False

    def _write_verified(self, name, value):
        self.write(name, value)
        actual = validate_value(name, self.read(name))
        if struct.pack('<f', actual) != struct.pack('<f', value):
            raise RuntimeError("Game Follow readback mismatch: " + name)

    def apply(self, settings):
        values = settings.values()
        snapshot = self.originals
        if not self.originals:
            # Finish all reads and validation before the first mutation.
            snapshot = {name: validate_value(name, self.read(name)) for name in NAMES}
        if not settings.custom_offsets:
            if not self.originals:
                self.originals = snapshot
            try:
                self._write_verified(ENABLED, 0.0)
                self._write_verified(FOLLOW_AIM, 1.0)
                for name, orig in self.originals.items():
                    if name not in (ENABLED, FOLLOW_AIM):
                        current = validate_value(name, self.read(name))
                        if struct.pack('<f', current) != struct.pack('<f', orig):
                            self._write_verified(name, orig)
            except Exception as failure:
                try:
                    self.restore()
                except Exception as restoration:
                    raise RuntimeError("Game Follow failed; original settings still need restoration") from restoration
                raise failure
            return
        normal_fov = (validate_value(PREFIX + "fov", self.read(PREFIX + "fov"))
                      if self.originals else snapshot[PREFIX + "fov"])
        try:
            values[PREFIX + "ads_fov"] = validate_value(PREFIX + "ads_fov", normal_fov)
        except ValueError as exc:
            raise ValueError("Game Follow needs a normal FOV between 50 and 120 to preserve weapon zoom.") from exc
        # The stock crouch blend can briefly pulse at slide boundaries. Keep
        # Follow's pivot fixed through it, without changing the hero's world
        # movement, aiming, collision or the native anchor correction.
        for axis in "xyz":
            standing = PREFIX + "pivot_" + axis + "_offset"
            crouching = standing + "_crouching"
            pivot = (validate_value(standing, self.read(standing))
                     if self.originals else snapshot[standing])
            values[crouching] = validate_value(crouching, pivot)
        if not self.originals:
            self.originals = snapshot
        try:
            for name, value in values.items():
                if name != ENABLED:
                    self._write_verified(name, value)
            self._write_verified(ENABLED, values[ENABLED])
        except Exception as failure:
            try:
                self.restore()
            except Exception as restoration:
                raise RuntimeError("Game Follow failed; original settings still need restoration") from restoration
            raise failure

    def restore(self):
        if not self.originals:
            return
        # Suspend overrides while restoring the complete descriptor; original
        # enable state is restored only after every other value verifies.
        self.restoring = True
        try:
            self._write_verified(ENABLED, 0)
            for name, value in self.originals.items():
                if name != ENABLED:
                    self._write_verified(name, value)
            self._write_verified(ENABLED, self.originals[ENABLED])
            self.originals.clear()
        finally:
            self.restoring = False
