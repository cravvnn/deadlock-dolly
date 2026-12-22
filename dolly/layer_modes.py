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

    def apply_layer_mode(self, mode):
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
        return {"mode": mode, "hidden": targets, "classes": classes}

    def reset_layer_modes(self):
        pending = getattr(self, "_layer_hidden", None)
        session = getattr(self, "_session", None)
        complete = True
        if pending is None:
            if session is not None and getattr(self, "_layer_modes_clean_session", None) is session:
                return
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
        if failures:
            raise RuntimeError("Could not restore scene classes: " + ", ".join(failures))
        self._layer_hidden = None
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

    def begin_matte_layer(self):
        if getattr(self, "_matte_cvar_restore", None) is not None:
            return
        saved = {}
        for name in self.MATTE_CVARS:
            try:
                output = self._request(name)
                read_cvar_value(name, output)
                saved[name] = output
            except (RuntimeError, ValueError, OSError):
                continue
        commands = [name + " 0" for name in saved]
        self._matte_cvar_restore = saved
        if commands:
            self._request("; ".join(commands))

    def end_matte_layer(self):
        saved = getattr(self, "_matte_cvar_restore", None)
        if not saved:
            self._matte_cvar_restore = None
            return
        commands = []
        for name, output in saved.items():
            try:
                value = read_cvar_value(name, output)
                commands.append(name + " " + format_cvar_value(value))
            except (ValueError, TypeError) as exc:
                raise RuntimeError("Could not read the saved matte setting for " + name) from exc
        if commands:
            self._request("; ".join(commands))
        for name, output in saved.items():
            expected = float(read_cvar_value(name, output))
            actual = float(read_cvar_value(name, self._request(name)))
            if not math.isfinite(actual) or not math.isclose(actual, expected, rel_tol=1e-6, abs_tol=1e-6):
                raise RuntimeError("Could not restore the matte setting for " + name + "; use Stop / restore to retry")
        self._matte_cvar_restore = None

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
