"""Scene-layer isolation and matte post-processing shared by the controller.

The scene-class keep-lists, the matte cvar list and their methods moved verbatim
out of the controller into a mixin so this layer/matte domain owns its own module
while remaining on the Controller instance. No behavior change.
"""
from __future__ import annotations

import math

from .convar_response import read_cvar_value
from .path import format_cvar_value


class LayerModesMixin:
    LAYER_MODES = {
        "world": {"keep": ("AggregateDesc", "BarnLight", "OmniLight",
                           "LightProbeVolume", "Default", "MeshBuilderObject",
                           "ZipLineRopeSegment", "InstancedMesh", "EnvMap", "Skybox"),
                  "optional_keep": ("DirectionalLight", "projectedDecal")},
        "players": {"keep": ("SkinnedObject",)},
        "effects": {"keep": ("ParticleSystem",)},
        "sky": {"keep": ("Skybox",), "optional_keep": ("EnvMap",)},
    }

    def scene_classes(self):
        output = self._request("sc_showclasses")
        classes = []
        for line in str(output).splitlines():
            name = line.strip().split()[0] if line.strip() else ""
            if name:
                classes.append(name)
        if not classes:
            raise RuntimeError("The game did not list its scene classes; layer export is unavailable.")
        return classes

    def apply_layer_mode(self, mode, *, hide_shadows=False):
        if mode not in self.LAYER_MODES:
            raise ValueError("Unknown layer mode: " + str(mode))
        classes = self.scene_classes()
        spec = self.LAYER_MODES[mode]
        keep = set(spec["keep"])
        missing = sorted(keep - set(classes))
        if missing:
            raise RuntimeError("The game no longer reports the scene classes needed for the "
                               + mode + " layer: " + ", ".join(missing))
        keep.update(spec.get("optional_keep", ()))
        targets = [name for name in classes if name not in keep]
        self._layer_modes_clean_session = None
        self._layer_hidden = set(targets) | set(self._layer_hidden or ())
        failures = []
        for name in classes:
            try:
                self._request("sc_setclassflags " + name + " 0")
            except (RuntimeError, ValueError, OSError) as exc:
                failures.append(name + " reset (" + str(exc) + ")")
        for name in targets:
            try:
                self._request("sc_setclassflags " + name + " 8")
            except (RuntimeError, ValueError, OSError) as exc:
                failures.append(name + " (" + str(exc) + ")")
        if failures:
            raise RuntimeError("Could not hide scene classes for the " + mode + " layer: "
                               + ", ".join(failures))
        self._layer_hidden = set(targets)
        if mode == "world" and hide_shadows:
            self.begin_world_shadow_hide()
        else:
            self.end_world_shadow_hide()
        if getattr(self, "_healthbars_hidden", True) is False:
            self.begin_overhead_bars_suppression()
        return {"mode": mode, "hidden": targets, "classes": classes,
                "hide_shadows": bool(mode == "world" and hide_shadows)}

    def reset_layer_modes(self):
        pending = getattr(self, "_layer_hidden", None)
        session = getattr(self, "_session", None)
        complete = True
        if pending is None:
            if (session is not None
                    and getattr(self, "_layer_modes_clean_session", None) is session
                    and not getattr(self, "_world_shadow_restore", None)
                    and not getattr(self, "_world_shadow_cheats_owned", False)
                    and not getattr(self, "_snow_cvar_restore", None)
                    and not getattr(self, "_overhead_bars_layer_restore", None)):
                return
            if session is not None and getattr(self, "_layer_modes_clean_session", None) is session:
                classes = []
            else:
                try:
                    classes = self.scene_classes()
                except (RuntimeError, ValueError, OSError):
                    classes = []
                    complete = False
        else:
            classes = sorted(pending)
        failures = []
        for name in classes:
            try:
                self._request("sc_setclassflags " + name + " 0")
            except (RuntimeError, ValueError, OSError) as exc:
                failures.append(name + " (" + str(exc) + ")")
        class_err = (RuntimeError("Could not restore scene classes: " + ", ".join(failures))
                     if failures else None)
        if class_err is None:
            self._layer_hidden = None
        first_err = class_err
        for restore_fn in (self.end_world_shadow_hide, self.end_snow_suppression,
                           self.end_overhead_bars_suppression):
            try:
                restore_fn()
            except Exception as exc:  # noqa: BLE001
                if first_err is None:
                    first_err = exc
        if first_err is not None:
            raise first_err
        if complete and session is not None:
            self._layer_modes_clean_session = session

    # Screen post-processing that contaminates black/white matte passes.
    # Bloom spills over the layer and the forced white clear; eye-adaptation
    # (auto-exposure) otherwise drifts in opposite directions between black and
    # white passes and corrupts the derived alpha. Tonemapping itself stays on
    # so the white clear stays white while mat_tonemap_force_rate=0 locks exposure.
    MATTE_CVARS = (
        "r_effects_bloom",
        "r_post_bloom",
        "r_post_bloom_strength",
        "mat_tonemap_force_rate",
    )

    # Deadlock winter-map screen/footstep snow contaminates isolated Players,
    # NPCs, and Effects passes when snow is active (stock default -1 or 1).
    SNOW_SUPPRESS_CVARS = (
        "r_citadel_snow",
        "citadel_snow_footstep_material_enable",
    )

    WORLD_SHADOW_CVARS = ("r_shadows",)

    # World-space unit status overlays (floating health bars & player names)
    # draw outside sc_setclassflags scene classes and must stay hidden on
    # auxiliary non-Color export passes even when enabled on Color views.
    OVERHEAD_BARS_SUPPRESS_CVARS = (
        "citadel_unit_status_enabled",
        "citadel_unit_status_min_distance_scale",
        "citadel_unit_status_max_distance_scale",
    )

    def _begin_zeroed_cvars(self, attr: str, names: tuple[str, ...], *, only_nonzero: bool = False):
        if getattr(self, attr, None) is not None:
            return
        saved = {}
        for name in names:
            try:
                output = self._request(name)
                val = float(read_cvar_value(name, output))
                if only_nonzero and abs(val) < 1e-6:
                    continue
                saved[name] = output
            except (RuntimeError, ValueError, OSError, TypeError):
                continue
        setattr(self, attr, saved)
        commands = [name + " 0" for name in saved]
        if commands:
            self._request("; ".join(commands))

    def _end_zeroed_cvars(self, attr: str, label: str):
        saved = getattr(self, attr, None)
        if not saved:
            setattr(self, attr, None)
            return
        commands = []
        for name, output in saved.items():
            try:
                value = read_cvar_value(name, output)
                commands.append(name + " " + format_cvar_value(value))
            except (ValueError, TypeError) as exc:
                raise RuntimeError(f"Could not read the saved {label} setting for " + name) from exc
        if commands:
            self._request("; ".join(commands))
        for name, output in saved.items():
            expected = float(read_cvar_value(name, output))
            actual = float(read_cvar_value(name, self._request(name)))
            if not math.isfinite(actual) or not math.isclose(actual, expected, rel_tol=1e-6, abs_tol=1e-6):
                raise RuntimeError(f"Could not restore the {label} setting for " + name + "; use Stop / restore to retry")
        setattr(self, attr, None)

    def begin_snow_suppression(self):
        """Suppress winter snow during isolated Players/NPCs/Effects passes if active."""
        self._begin_zeroed_cvars("_snow_cvar_restore", self.SNOW_SUPPRESS_CVARS, only_nonzero=True)

    def end_snow_suppression(self):
        self._end_zeroed_cvars("_snow_cvar_restore", "snow")

    def begin_overhead_bars_suppression(self):
        """Suppress floating overhead health bars & player names during non-Color passes."""
        self._begin_zeroed_cvars("_overhead_bars_layer_restore", self.OVERHEAD_BARS_SUPPRESS_CVARS,
                                 only_nonzero=True)

    def end_overhead_bars_suppression(self):
        self._end_zeroed_cvars("_overhead_bars_layer_restore", "overhead health bars")

    def begin_world_shadow_hide(self):
        """Suppress dynamic shadows during a shadowless World clean plate pass."""
        if getattr(self, "_world_shadow_restore", None) is not None:
            return
        cheats_owned = False
        try:
            cheats_out = self._request("sv_cheats")
            cheats_val = float(read_cvar_value("sv_cheats", cheats_out))
            if abs(cheats_val) < 1e-6:
                self._request("sv_cheats 1")
                cheats_owned = True
                self._world_shadow_cheats_owned = True
        except (RuntimeError, ValueError, OSError, TypeError):
            cheats_owned = False
        try:
            self._begin_zeroed_cvars("_world_shadow_restore", self.WORLD_SHADOW_CVARS, only_nonzero=True)
        except Exception:
            if cheats_owned:
                try:
                    self._request("sv_cheats 0")
                except (RuntimeError, ValueError, OSError):
                    pass
                self._world_shadow_cheats_owned = False
            raise
        if not getattr(self, "_world_shadow_restore", None) and cheats_owned:
            try:
                self._request("sv_cheats 0")
            except (RuntimeError, ValueError, OSError):
                pass
            self._world_shadow_cheats_owned = False

    def end_world_shadow_hide(self):
        restore_err = None
        try:
            self._end_zeroed_cvars("_world_shadow_restore", "world shadow")
        except Exception as exc:  # noqa: BLE001
            restore_err = exc
        if getattr(self, "_world_shadow_cheats_owned", False):
            try:
                self._request("sv_cheats 0")
                self._world_shadow_cheats_owned = False
            except (RuntimeError, ValueError, OSError) as exc:
                if restore_err is None:
                    restore_err = RuntimeError("Could not restore sv_cheats after world shadow pass: " + str(exc))
        if restore_err is not None:
            raise restore_err

    def begin_matte_layer(self):
        self._begin_zeroed_cvars("_matte_cvar_restore", self.MATTE_CVARS, only_nonzero=False)
        self.begin_snow_suppression()
        self.begin_overhead_bars_suppression()

    def end_matte_layer(self):
        matte_err = None
        try:
            self._end_zeroed_cvars("_matte_cvar_restore", "matte")
        except Exception as exc:  # noqa: BLE001
            matte_err = exc
        for restore_fn in (self.end_snow_suppression, self.end_overhead_bars_suppression):
            try:
                restore_fn()
            except Exception as exc:  # noqa: BLE001
                if matte_err is None:
                    matte_err = exc
        if matte_err is not None:
            raise matte_err

    def mark_aov_classes_hidden(self, class_names):
        names = [str(name) for name in class_names if name]
        if not names:
            return
        self._layer_modes_clean_session = None
        self._layer_hidden = set(getattr(self, "_layer_hidden", None) or ()) | set(names)

    def restore_aov_classes(self, class_names):
        remaining = []
        errors = []
        hidden = getattr(self, "_layer_hidden", None)
        for name in sorted(set(class_names)):
            try:
                self._request("sc_setclassflags " + name + " 0")
                if hidden is not None:
                    hidden.discard(name)
            except (RuntimeError, ValueError, OSError) as exc:
                remaining.append(name)
                errors.append(f"{name} ({exc})")
        if hidden is not None and not hidden:
            self._layer_hidden = None
        return remaining, errors

    def aov_pass_session(self):
        session = getattr(self, "_aov_pass_session", None)
        if session is None:
            from .aov_export import AovPassSession
            session = AovPassSession(
                request=self._request,
                scene_classes_fn=self.scene_classes,
                mark_classes_dirty_fn=self.mark_aov_classes_hidden,
                restore_classes_fn=self.restore_aov_classes,
            )
            self._aov_pass_session = session
        return session
