"""Project-persisted Cinema HDR EXR & AOV export profile (Schema v29, default-omitted)."""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Any, Mapping

from . import media_wire as wire, shutter

NORMAL_MODES = ("off", "normal_ws", "depth_geometric")
EXR_COMPRESSIONS = ("zip", "zips", "piz", "none")
HDR_TAP_MODES = ("auto", "tap_a", "tap_b")
SHUTTER_PROFILES = shutter.PROFILES
ODT_MODES = shutter.ODT_MODES
LUT_SHAPERS = shutter.LUT_SHAPERS


@dataclass(frozen=True)
class AovProfile:
    beauty_hdr: bool = False
    players_hdr: bool = False
    normal_mode: str = "off"
    emission: bool = False
    shadows: bool = False
    include_ao_in_shadows: bool = False
    compression: str = "zip"
    multipart: bool = False
    tap_mode: str = "auto"
    crypto_hero: bool = False
    crypto_object: bool = False
    crypto_material: bool = False
    shutter_linear: bool = False
    shutter_profile: str = "box"
    shutter_centered: bool = False
    odt_mode: str = "deadlock"
    lut_shaper: str = "srgb"

    def validate(self) -> AovProfile:
        for field_name in ("beauty_hdr", "players_hdr", "emission", "shadows",
                           "include_ao_in_shadows", "multipart",
                           "crypto_hero", "crypto_object", "crypto_material",
                           "shutter_linear", "shutter_centered"):
            if type(getattr(self, field_name)) is not bool:
                raise ValueError(f"AOV option {field_name} must be a boolean")
        if self.normal_mode not in NORMAL_MODES:
            raise ValueError(f"Unsupported normal_mode: {self.normal_mode!r}")
        if self.compression not in EXR_COMPRESSIONS:
            raise ValueError(f"Unsupported EXR compression: {self.compression!r}")
        if self.tap_mode not in HDR_TAP_MODES:
            raise ValueError(f"Unsupported HDR tap_mode: {self.tap_mode!r}")
        if self.shutter_profile not in SHUTTER_PROFILES:
            raise ValueError(f"Unsupported shutter_profile: {self.shutter_profile!r}")
        if self.odt_mode not in ODT_MODES:
            raise ValueError(f"Unsupported odt_mode: {self.odt_mode!r}")
        if self.lut_shaper not in LUT_SHAPERS:
            raise ValueError(f"Unsupported lut_shaper: {self.lut_shaper!r}")
        return self

    def is_default(self) -> bool:
        return self == AOV_PROFILE_DEFAULT

    def has_cinema_craft_fields(self) -> bool:
        return (
            self.any_crypto()
            or self.shutter_linear
            or self.shutter_profile != "box"
            or self.shutter_centered
            or self.odt_mode != "deadlock"
            or self.lut_shaper != "srgb"
        )

    def any_crypto(self) -> bool:
        return self.crypto_hero or self.crypto_object or self.crypto_material

    def crypto_mask(self) -> int:
        mask = 0
        if self.crypto_hero:
            mask |= wire.AOV_CRYPTO_HERO
        if self.crypto_object:
            mask |= wire.AOV_CRYPTO_OBJECT
        if self.crypto_material:
            mask |= wire.AOV_CRYPTO_MATERIAL
        return mask

    def any_enabled(self) -> bool:
        return (
            self.beauty_hdr
            or self.players_hdr
            or self.normal_mode != "off"
            or self.emission
            or self.shadows
            or self.any_crypto()
        )

    def needs_hdr_tap(self) -> bool:
        return (
            self.beauty_hdr
            or self.normal_mode == "normal_ws"
            or self.emission
            or self.shadows
        )

    def needs_depth_exr(self) -> bool:
        return self.normal_mode == "depth_geometric"

    def needs_players_capture(self) -> bool:
        return self.players_hdr

    def needs_python_exr(self) -> bool:
        """Return True when Python exr_io reads or writes any EXR for this profile."""
        return (
            self.players_hdr
            or self.normal_mode == "depth_geometric"
            or self.emission
            or self.shadows
            or self.multipart
        )

    def effective_passes(self) -> tuple[str, ...]:
        """Return ordered AOV pass identifiers produced by this profile."""
        passes: list[str] = []
        if self.beauty_hdr or self.shadows:
            passes.append("beauty_hdr")
        if self.players_hdr:
            passes.append("players_hdr")
        if self.normal_mode == "normal_ws":
            passes.append("normal_ws")
        elif self.normal_mode == "depth_geometric":
            passes.append("normal_depth")
        if self.emission:
            passes.append("emission")
        if self.shadows:
            passes.append("shadows")
        if self.any_crypto():
            passes.append("cryptomatte")
        return tuple(passes)

    def to_dict(self) -> dict[str, Any]:
        self.validate()
        out = {
            "beauty_hdr": self.beauty_hdr,
            "players_hdr": self.players_hdr,
            "normal_mode": self.normal_mode,
            "emission": self.emission,
            "shadows": self.shadows,
            "include_ao_in_shadows": self.include_ao_in_shadows,
            "compression": self.compression,
            "multipart": self.multipart,
            "tap_mode": self.tap_mode,
        }
        if self.crypto_hero:
            out["crypto_hero"] = True
        if self.crypto_object:
            out["crypto_object"] = True
        if self.crypto_material:
            out["crypto_material"] = True
        if self.shutter_linear:
            out["shutter_linear"] = True
        if self.shutter_profile != "box":
            out["shutter_profile"] = self.shutter_profile
        if self.shutter_centered:
            out["shutter_centered"] = True
        if self.odt_mode != "deadlock":
            out["odt_mode"] = self.odt_mode
        if self.lut_shaper != "srgb":
            out["lut_shaper"] = self.lut_shaper
        return out

    @classmethod
    def from_dict(cls, data: Mapping[str, Any] | None) -> AovProfile:
        if data is None:
            return AOV_PROFILE_DEFAULT
        if not isinstance(data, Mapping):
            raise ValueError("aov_profile must be a JSON object")
        allowed = {
            "beauty_hdr", "players_hdr", "normal_mode", "emission", "shadows",
            "include_ao_in_shadows", "compression", "multipart", "tap_mode",
            "crypto_hero", "crypto_object", "crypto_material",
            "shutter_linear", "shutter_profile", "shutter_centered",
            "odt_mode", "lut_shaper",
        }
        extra = sorted(set(data.keys()) - allowed)
        if extra:
            raise ValueError("Unknown aov_profile fields: " + ", ".join(extra))
        return cls(
            beauty_hdr=bool(data.get("beauty_hdr", False)),
            players_hdr=bool(data.get("players_hdr", False)),
            normal_mode=str(data.get("normal_mode", "off")),
            emission=bool(data.get("emission", False)),
            shadows=bool(data.get("shadows", False)),
            include_ao_in_shadows=bool(data.get("include_ao_in_shadows", False)),
            compression=str(data.get("compression", "zip")).lower(),
            multipart=bool(data.get("multipart", False)),
            tap_mode=str(data.get("tap_mode", "auto")).lower(),
            crypto_hero=bool(data.get("crypto_hero", False)),
            crypto_object=bool(data.get("crypto_object", False)),
            crypto_material=bool(data.get("crypto_material", False)),
            shutter_linear=bool(data.get("shutter_linear", False)),
            shutter_profile=str(data.get("shutter_profile", "box")).lower(),
            shutter_centered=bool(data.get("shutter_centered", False)),
            odt_mode=str(data.get("odt_mode", "deadlock")).lower(),
            lut_shaper=str(data.get("lut_shaper", "srgb")).lower(),
        ).validate()

    def _shutter_wire_flags(self, *, pre_tonemap_post_fx: bool = False) -> int:
        extra = 0
        if self.shutter_linear:
            extra |= wire.AOV_FLAG_LINEAR_SHUTTER
        if self.shutter_centered:
            extra |= wire.AOV_FLAG_CENTERED_SHUTTER
        if pre_tonemap_post_fx:
            extra |= wire.AOV_FLAG_PRE_TONEMAP_POST_FX
        return extra

    def shutter_aov_dict(self, *, pre_tonemap_post_fx: bool = False) -> dict[str, Any]:
        """Build a zero-EXR DLYAOV01 block carrying shutter profile/centered/linear/ODT."""
        self.validate()
        flags = self._shutter_wire_flags(pre_tonemap_post_fx=pre_tonemap_post_fx)
        if self.shutter_linear:
            flags |= wire.AOV_FLAG_REQUIRE_HDR_PROOF
        return {
            "aov_mask": 0,
            "flags": flags,
            "tap_mode": self.tap_mode,
            "compression": self.compression,
            "exposure_scale": 0.0,
            "tile_size": 0,
            "shutter_profile": self.shutter_profile,
            "odt_mode": self.odt_mode,
            "lut_shaper": self.lut_shaper,
            "crypto_ranks": 0,
            "aov_dir": "",
        }

    def media_aov_dict(
        self,
        pass_kind: str,
        aov_dir: str | Path,
        *,
        exposure_scale: float = 0.0,
        tile_size: int = 0,
        pre_tonemap_post_fx: bool = False,
    ) -> dict[str, Any]:
        """Build the DLYAOV01 wire dictionary for a single native capture pass."""
        self.validate()
        crypto_ranks = 0
        if pass_kind == "beauty_hdr":
            mask = wire.AOV_BEAUTY_HDR | self.crypto_mask()
            flags = wire.AOV_FLAG_REQUIRE_HDR_PROOF | wire.AOV_FLAG_WRITE_EXPOSURE_META
            crypto_ranks = 6 if self.any_crypto() else 0
        elif pass_kind == "cryptomatte":
            mask = self.crypto_mask()
            if not mask:
                raise ValueError("Cryptomatte pass requires at least one Cryptomatte layer")
            flags = 0
            crypto_ranks = 6
        elif pass_kind == "normal_ws":
            mask = wire.AOV_NORMAL_WS
            flags = wire.AOV_FLAG_DECODE_NORMAL_WS
        elif pass_kind == "emission":
            mask = wire.AOV_EMISSION
            flags = wire.AOV_FLAG_WRITE_EXPOSURE_META
        elif pass_kind == "unshadowed":
            mask = wire.AOV_SHADOWS
            flags = wire.AOV_FLAG_REQUIRE_HDR_PROOF | wire.AOV_FLAG_WRITE_EXPOSURE_META
        else:
            raise ValueError(f"Unsupported native AOV pass kind: {pass_kind!r}")
        flags |= self._shutter_wire_flags(pre_tonemap_post_fx=pre_tonemap_post_fx)
        return {
            "aov_mask": mask,
            "flags": flags,
            "tap_mode": self.tap_mode,
            "compression": self.compression,
            "exposure_scale": float(exposure_scale),
            "tile_size": int(tile_size),
            "shutter_profile": self.shutter_profile,
            "odt_mode": self.odt_mode,
            "lut_shaper": self.lut_shaper,
            "crypto_ranks": crypto_ranks,
            "aov_dir": str(Path(aov_dir).resolve()),
        }


AOV_PROFILE_DEFAULT = AovProfile()
