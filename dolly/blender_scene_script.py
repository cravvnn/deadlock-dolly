"""Clean-room MIT background Blender (4.2 LTS - 5.x) scene composer for Deadlock Dolly.

Executed via::

    blender --background --factory-startup --python blender_scene_script.py -- <manifest.json>

Imports the pre-sliced clean-room glTF 2.0 map rings (``ring1_visible.gltf``
and ``ring2_shell.gltf``), upgrades Source 2 materials for **Cycles** and
**EEVEE**, builds Deadlock's extracted ``light_environment`` sun/sky and local
map lights (``light_omni2`` / ``light_barn`` / ``light_spot``), and composes
Dolly's camera, rigged animated heroes, Stage props, and Stage lights in exact
1:1 native glTF metre parity (``(bx, by, bz) = (sy, -sx, sz) * 0.0254``).
"""
from __future__ import annotations

import json
import math
from pathlib import Path
import shutil
import sys
import time

SOURCE_METRES = 0.0254


def _parse_manifest_path(argv: list[str]) -> Path:
    if "--" not in argv:
        raise ValueError("Expected '-- <manifest.json>' arguments.")
    idx = argv.index("--")
    if idx + 1 >= len(argv):
        raise ValueError("Missing manifest JSON path after '--'.")
    return Path(argv[idx + 1]).resolve()


def _source_vec_to_native(v):
    return (float(v[1]), -float(v[0]), float(v[2]))


def _source_pos_to_native_m(pos_u):
    return (
        float(pos_u[1]) * SOURCE_METRES,
        -float(pos_u[0]) * SOURCE_METRES,
        float(pos_u[2]) * SOURCE_METRES,
    )


def _source_pyr_to_basis(pitch_deg: float, yaw_deg: float, roll_deg: float):
    pr = math.radians(pitch_deg)
    yr = math.radians(yaw_deg)
    rr = math.radians(roll_deg)
    cp, sp = math.cos(pr), math.sin(pr)
    cy, sy = math.cos(yr), math.sin(yr)
    cr, sr = math.cos(rr), math.sin(rr)
    fwd = (cp * cy, cp * sy, -sp)
    right = (sr * sp * cy + cr * sy, sr * sp * sy - cr * cy, sr * cp)
    up = (cr * sp * cy - sr * sy, cr * sp * sy + sr * cy, cr * cp)
    return fwd, right, up


def _camera_matrix_native(pos_u, pitch_deg: float, yaw_deg: float, roll_deg: float):
    from mathutils import Matrix, Vector

    fwd_s, right_s, up_s = _source_pyr_to_basis(pitch_deg, yaw_deg, roll_deg)
    fwd = _source_vec_to_native(fwd_s)
    right = _source_vec_to_native(right_s)
    up = _source_vec_to_native(up_s)
    rot = Matrix((
        (right[0], up[0], -fwd[0], 0.0),
        (right[1], up[1], -fwd[1], 0.0),
        (right[2], up[2], -fwd[2], 0.0),
        (0.0, 0.0, 0.0, 1.0),
    ))
    loc = Vector(_source_pos_to_native_m(pos_u))
    return Matrix.Translation(loc) @ rot


def _source_object_matrix_native(pos_u, pyr_deg, scale=(1.0, 1.0, 1.0)):
    from mathutils import Matrix, Vector

    loc = Vector(_source_pos_to_native_m(pos_u))
    r_s2n = Matrix.Rotation(-math.pi * 0.5, 4, "Z")
    r_n2s = Matrix.Rotation(math.pi * 0.5, 4, "Z")
    rx = Matrix.Rotation(math.radians(float(pyr_deg[2])), 4, "X")
    ry = Matrix.Rotation(math.radians(float(pyr_deg[0])), 4, "Y")
    rz = Matrix.Rotation(math.radians(float(pyr_deg[1])), 4, "Z")
    rot_native = r_s2n @ (rz @ ry @ rx) @ r_n2s
    smat = Matrix.Diagonal((float(scale[0]), float(scale[1]), float(scale[2]), 1.0))
    return Matrix.Translation(loc) @ rot_native @ smat


def _ensure_collection(scene, name: str):
    import bpy

    col = bpy.data.collections.get(name)
    if col is None:
        col = bpy.data.collections.new(name)
        scene.collection.children.link(col)
    return col


def _move_to_collection(obj, target_col) -> None:
    for col in list(obj.users_collection):
        col.objects.unlink(obj)
    target_col.objects.link(obj)


def _register_scene_prop(
    scene,
    prop_name: str,
    default_val: float,
    min_val: float,
    max_val: float,
    description: str,
) -> None:
    if prop_name not in scene:
        scene[prop_name] = float(default_val)
    try:
        ui = scene.id_properties_ui(prop_name)
        ui.update(
            min=float(min_val),
            max=float(max_val),
            soft_min=float(min_val),
            soft_max=float(max_val),
            description=description,
        )
    except Exception:
        pass


def _drive_from_scene_prop(
    target_struct,
    prop_path: str,
    scene,
    scene_prop: str,
    default_val: float,
    min_val: float,
    max_val: float,
    description: str,
) -> None:
    """Attach a zero-script Blender single-property driver from ``scene[scene_prop]``."""
    _register_scene_prop(scene, scene_prop, default_val, min_val, max_val, description)
    try:
        fc = target_struct.driver_add(prop_path)
        drv = fc.driver
        drv.type = "AVERAGE"
        var = drv.variables.new()
        var.name = "v"
        var.type = "SINGLE_PROP"
        tgt = var.targets[0]
        tgt.id_type = "SCENE"
        tgt.id = scene
        tgt.data_path = f'["{scene_prop}"]'
    except Exception:
        pass


def _configure_render_engine(scene, engine_choice: str, width: int, height: int, fps: float) -> str:
    import bpy

    version = bpy.app.version[:2]
    desired = (engine_choice or "eevee").strip().lower()
    if desired == "eevee":
        eevee_id = "BLENDER_EEVEE_NEXT" if (4, 2) <= version < (5, 0) else "BLENDER_EEVEE"
        try:
            scene.render.engine = eevee_id
        except TypeError:
            scene.render.engine = "BLENDER_EEVEE"
    else:
        scene.render.engine = "CYCLES"

    # Always configure BOTH Cycles (GPU + Viewport Denoise) and EEVEE 5.3 so switching
    # engines inside the exported .blend works cleanly with one click!
    if hasattr(scene, "cycles"):
        scene.cycles.samples = 128
        scene.cycles.preview_samples = 64
        scene.cycles.use_adaptive_sampling = True
        scene.cycles.use_preview_adaptive_sampling = True
        scene.cycles.use_denoising = True
        scene.cycles.use_preview_denoising = True
        scene.cycles.max_bounces = 8
        scene.cycles.diffuse_bounces = 4
        scene.cycles.glossy_bounces = 4
        scene.cycles.transmission_bounces = 6
        scene.cycles.transparent_max_bounces = 16
        if hasattr(scene.cycles, "volume_bounces"):
            scene.cycles.volume_bounces = 0
        if hasattr(scene.cycles, "volume_step_rate"):
            scene.cycles.volume_step_rate = 1.5
        if hasattr(scene.cycles, "volume_max_steps"):
            scene.cycles.volume_max_steps = 64
        try:
            prefs = bpy.context.preferences.addons["cycles"].preferences
            for backend in ("OPTIX", "CUDA", "HIP", "ONEAPI", "METAL"):
                try:
                    prefs.compute_device_type = backend
                    prefs.get_devices()
                    if any(d.type == backend for d in prefs.devices):
                        for d in prefs.devices:
                            d.use = True
                        scene.cycles.device = "GPU"
                        break
                except Exception:
                    continue
        except Exception:
            pass

    eevee = getattr(scene, "eevee", None)
    if eevee is not None:
        for attr, val in (
            ("use_raytracing", True),
            ("use_shadows", True),
            ("use_shadow_jitter_viewport", True),
            ("shadow_pool_size", "1024"),
            ("shadow_resolution_scale", 1.0),
            ("taa_render_samples", 64),
            ("taa_samples", 16),
            # Deadlock maps already carry 1:1 baked Source 2 SH2 diffuse GI; use screen-space
            # Fast GI in AMBIENT_OCCLUSION mode so vehicles, curbs, and heroes get crisp contact
            # grounding without bright skybox color bleeding underneath dark chassis overhangs.
            ("use_fast_gi", True),
            ("fast_gi_method", "AMBIENT_OCCLUSION"),
            ("fast_gi_thickness_near", 0.85),
            ("fast_gi_distance", 12.0),
            ("use_overscan", True),
            ("overscan_size", 5.0),
            ("volumetric_start", 0.5),
            ("volumetric_end", 150.0),
            ("volumetric_samples", 64),
            ("volumetric_tile_size", "8"),
            ("use_volumetric_shadows", False),
        ):
            if hasattr(eevee, attr):
                try:
                    setattr(eevee, attr, val)
                except Exception:
                    pass
        rto = getattr(eevee, "ray_tracing_options", None)
        if rto is not None:
            for attr, val in (
                ("screen_trace_thickness", 0.85),
                ("screen_trace_quality", 0.50),
                ("trace_max_roughness", 0.78),
            ):
                if hasattr(rto, attr):
                    try:
                        setattr(rto, attr, val)
                    except Exception:
                        pass

    scene.render.resolution_x = max(64, int(width))
    scene.render.resolution_y = max(64, int(height))
    scene.render.resolution_percentage = 100
    fps_int = max(1, int(round(fps)))
    scene.render.fps = fps_int
    scene.render.fps_base = float(fps_int) / max(1.0, float(fps))

    # Use Standard (identity linear->sRGB OETF) because Dolly's compositor applies Deadlock's
    # exact 7-parameter Hable Filmic curve (from basepostprocess_deadlock.vpost_c) before output.
    # Artists can toggle dolly_use_deadlock_tonemap=0 and switch View Transform back to AgX anytime.
    for vt in ("Standard", "AgX", "Filmic"):
        try:
            scene.view_settings.view_transform = vt
            break
        except TypeError:
            continue
    try:
        scene.view_settings.look = "None"
        scene.view_settings.exposure = 0.0
        scene.view_settings.gamma = 1.0
    except Exception:
        pass
    return scene.render.engine


def _create_hable_filmic_compositor_group():
    """Build Deadlock's exact 7-parameter Hable Filmic tonemap node group (basepostprocess_deadlock.vpost_c).

    Parameters dumped verbatim from ``postprocessing/basepostprocess_deadlock.vpost_c``:
        ExposureBias = 0.8992
        A (ShoulderStrength) = 0.3538, B (LinearStrength) = 0.3258, C (LinearAngle) = 0.2528
        D (ToeStrength) = 0.6966, E (ToeNum) = 0.0, F (ToeDenom) = 0.7819, W (WhitePoint) = 3.9996
        WhiteScale = 1 / H(W) = 1.253515
    With E == 0: ``H(x) = (x * (A*x + C*B)) / (x * (A*x + B) + D*F) * WhiteScale``.
    """
    import bpy

    name = "Dolly | Hable Filmic Tonemap"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing
    ng = bpy.data.node_groups.new(name, "CompositorNodeTree")
    ng.interface.new_socket(name="Image", in_out="INPUT", socket_type="NodeSocketColor")
    exp_in = ng.interface.new_socket(name="Exposure", in_out="INPUT", socket_type="NodeSocketFloat")
    exp_in.default_value = 2.90
    fac_in = ng.interface.new_socket(name="Enable", in_out="INPUT", socket_type="NodeSocketFloat")
    fac_in.default_value = 1.0
    ng.interface.new_socket(name="Image", in_out="OUTPUT", socket_type="NodeSocketColor")

    nodes, links = ng.nodes, ng.links
    inp = nodes.new("NodeGroupInput")
    inp.location = (-780, 0)
    out = nodes.new("NodeGroupOutput")
    out.location = (760, 0)

    def _v(op, a, b=None, loc=(0, 0)):
        n = nodes.new("ShaderNodeVectorMath")
        n.operation = op
        n.location = loc
        if hasattr(a, "node"):
            links.new(a, n.inputs[0])
        else:
            n.inputs[0].default_value = a
        if b is not None:
            if op == "SCALE":
                if hasattr(b, "node"):
                    links.new(b, n.inputs[3])
                else:
                    n.inputs[3].default_value = float(b)
            else:
                if hasattr(b, "node"):
                    links.new(b, n.inputs[1])
                else:
                    n.inputs[1].default_value = b
        return n.outputs["Vector"]

    # Clamp negative scene radiance to >= 0 before rational polynomial.
    x_pos = _v("MAXIMUM", inp.outputs["Image"], (0.0, 0.0, 0.0), (-580, 40))

    # Effective linear pre-exposure = Exposure * 0.8992 (basepostprocess_deadlock ExposureBias).
    exp_mul = nodes.new("ShaderNodeMath")
    exp_mul.operation = "MULTIPLY"
    exp_mul.inputs[1].default_value = 0.8992
    exp_mul.location = (-580, -140)
    links.new(inp.outputs["Exposure"], exp_mul.inputs[0])

    xe = _v("SCALE", x_pos, exp_mul.outputs[0], (-400, 40))
    ax = _v("SCALE", xe, 0.3538, (-220, 120))

    # Numerator: xe * (A*xe + C*B)  with C*B = 0.2528 * 0.3258 = 0.08236224
    ax_cb = _v("ADD", ax, (0.08236224, 0.08236224, 0.08236224), (-40, 200))
    num = _v("MULTIPLY", xe, ax_cb, (140, 200))

    # Denominator: xe * (A*xe + B) + D*F  with B = 0.3258, D*F = 0.6966 * 0.7819 = 0.54467154
    ax_b = _v("ADD", ax, (0.3258, 0.3258, 0.3258), (-40, -20))
    xe_axb = _v("MULTIPLY", xe, ax_b, (140, -20))
    den = _v("ADD", xe_axb, (0.54467154, 0.54467154, 0.54467154), (300, -20))

    # Ratio * WhiteScale(1.253515), clamped to [0, 1].
    ratio = _v("DIVIDE", num, den, (440, 100))
    scaled = _v("SCALE", ratio, 1.253515, (560, 100))
    clamped_hi = _v("MINIMUM", scaled, (1.0, 1.0, 1.0), (560, -80))
    clamped = _v("MAXIMUM", clamped_hi, (0.0, 0.0, 0.0), (560, -220))

    # 1-click bypass toggle (Enable=1 -> Deadlock Hable Filmic, Enable=0 -> raw linear for AgX).
    mix_en = nodes.new("ShaderNodeMix")
    mix_en.data_type = "RGBA"
    mix_en.location = (640, 0)
    links.new(inp.outputs["Enable"], mix_en.inputs[0])
    links.new(inp.outputs["Image"], mix_en.inputs[6])
    links.new(clamped, mix_en.inputs[7])
    links.new(mix_en.outputs[2], out.inputs["Image"])
    return ng


def _setup_deadlock_compositor(scene, env: dict) -> bool:
    """Wire Blender 5.3 Compositor: sky-safe env_cubemap_fog Mist + Bloom + Vignette + Deadlock Hable Filmic."""
    import bpy

    try:
        if not hasattr(scene, "compositing_node_group"):
            return False
        if scene.view_layers:
            scene.view_layers[0].use_pass_mist = True
        if scene.world is not None and hasattr(scene.world, "mist_settings"):
            ms = scene.world.mist_settings
            fog_start_u = float(env.get("fog_start_u", 1000.0) or 1000.0)
            fog_end_u = float(env.get("fog_end_u", 27000.0) or 27000.0)
            ms.start = max(12.0, fog_start_u * SOURCE_METRES)
            ms.depth = max(160.0, min(700.0, max(0.0, fog_end_u - fog_start_u) * SOURCE_METRES))
            ms.falloff = "LINEAR"

        ng = bpy.data.node_groups.new("Dolly | Deadlock PostProcess", "CompositorNodeTree")
        ng.interface.new_socket(name="Image", in_out="OUTPUT", socket_type="NodeSocketColor")
        scene.compositing_node_group = ng
        scene.render.use_compositing = True
        nodes, links = ng.nodes, ng.links

        rl = nodes.new("CompositorNodeRLayers")
        rl.location = (-680, 0)

        out = nodes.new("NodeGroupOutput")
        out.location = (860, 0)

        # 1. Sky-safe Deadlock env_cubemap_fog atmospheric distance haze (NEVER washes out the skybox!).
        fog_src = rl.outputs["Image"]
        if "Mist" in rl.outputs:
            sky_col = env.get("sky_color", [0.06, 0.14, 0.28])
            is_winter = "winter" in str(env.get("sky_name") or "").casefold()
            if is_winter:
                # Deep sapphire winter atmospheric haze matching env_cubemap_fog on dl_midtown_winter_01.
                fog_rgb = (0.045, 0.085, 0.195, 1.0)
            else:
                fog_rgb = (
                    max(0.02, min(0.55, float(sky_col[0]) * 0.42 + 0.03)),
                    max(0.02, min(0.55, float(sky_col[1]) * 0.42 + 0.04)),
                    max(0.02, min(0.65, float(sky_col[2]) * 0.48 + 0.06)),
                    1.0,
                )
            # Gate Mist with (Mist < 0.995) so background sky pixels (Mist == 1.0) keep 100% pure skybox!
            sky_gate = nodes.new("ShaderNodeMath")
            sky_gate.operation = "LESS_THAN"
            sky_gate.inputs[1].default_value = 0.995
            sky_gate.location = (-460, -160)
            links.new(rl.outputs["Mist"], sky_gate.inputs[0])

            mist_geom = nodes.new("ShaderNodeMath")
            mist_geom.operation = "MULTIPLY"
            mist_geom.location = (-300, -160)
            links.new(rl.outputs["Mist"], mist_geom.inputs[0])
            links.new(sky_gate.outputs[0], mist_geom.inputs[1])

            fog_str = nodes.new("ShaderNodeValue")
            fog_str.outputs[0].default_value = 0.24
            fog_str.location = (-460, -320)
            _drive_from_scene_prop(
                fog_str.outputs[0],
                "default_value",
                scene,
                "dolly_fog_strength",
                0.24,
                0.0,
                1.0,
                "Deadlock atmospheric distance fog strength (sky-safe env_cubemap_fog mist)",
            )
            fog_mul = nodes.new("ShaderNodeMath")
            fog_mul.operation = "MULTIPLY"
            fog_mul.use_clamp = True
            fog_mul.location = (-140, -180)
            links.new(mist_geom.outputs[0], fog_mul.inputs[0])
            links.new(fog_str.outputs[0], fog_mul.inputs[1])

            fog_mix = nodes.new("ShaderNodeMix")
            fog_mix.data_type = "RGBA"
            fog_mix.inputs[7].default_value = fog_rgb
            fog_mix.location = (40, 0)
            links.new(fog_mul.outputs[0], fog_mix.inputs[0])
            links.new(rl.outputs["Image"], fog_mix.inputs[6])
            fog_src = fog_mix.outputs[2]

        # 2. Exact Source 2 post-processing order (basepostprocess_deadlock.vpost_c):
        #    Exposure(mix(1, 2.90, use_deadlock_tonemap)) -> Dual-Stage Additive HDR Bloom
        #    (Core + Wide Atmospheric Veil matching m_flBlurWeight=[0, 0.07, 0.18, 0.30, 0.45])
        #    -> 7-parameter Hable Filmic Tonemap (with Exposure=1.0 internally).
        exp_src = fog_src
        try:
            exp_val_n = nodes.new("ShaderNodeValue")
            exp_val_n.outputs[0].default_value = 2.92
            exp_val_n.location = (120, -200)
            _drive_from_scene_prop(
                exp_val_n.outputs[0],
                "default_value",
                scene,
                "dolly_tonemap_exposure",
                2.92,
                0.1,
                8.0,
                "Deadlock Hable Filmic linear exposure multiplier (2.92 calibrated to Midtown)",
            )
            tm_en_n = nodes.new("ShaderNodeValue")
            tm_en_n.outputs[0].default_value = 1.0
            tm_en_n.location = (120, -340)
            _drive_from_scene_prop(
                tm_en_n.outputs[0],
                "default_value",
                scene,
                "dolly_use_deadlock_tonemap",
                1.0,
                0.0,
                1.0,
                "1.0 = exact Deadlock Hable Filmic curve (Standard view transform); 0.0 = raw linear for AgX",
            )
            eff_exp = nodes.new("ShaderNodeMix")
            eff_exp.data_type = "FLOAT"
            eff_exp.inputs["A"].default_value = 1.0
            eff_exp.location = (240, -240)
            links.new(tm_en_n.outputs[0], eff_exp.inputs["Factor"])
            links.new(exp_val_n.outputs[0], eff_exp.inputs["B"])

            exp_sc = nodes.new("ShaderNodeVectorMath")
            exp_sc.operation = "SCALE"
            exp_sc.label = "Pre-Bloom Exposure"
            exp_sc.location = (240, 0)
            links.new(fog_src, exp_sc.inputs[0])
            links.new(eff_exp.outputs["Result"], exp_sc.inputs[3])

            # Artist-editable linear White Balance (Temperature warm/cool + Tint green/magenta)
            # applied in linear scene-referred space BEFORE Bloom and Hable Filmic (identical in EEVEE & Cycles).
            wb_temp = nodes.new("ShaderNodeValue")
            wb_temp.label = "White Balance Temp"
            wb_temp.outputs[0].default_value = 0.05
            wb_temp.location = (240, -480)
            _drive_from_scene_prop(
                wb_temp.outputs[0],
                "default_value",
                scene,
                "dolly_white_balance_temp",
                0.05,
                -1.0,
                1.0,
                "Deadlock linear white balance temperature (-1 cool blue, 0 neutral, +1 warm amber)",
            )
            wb_tint = nodes.new("ShaderNodeValue")
            wb_tint.label = "White Balance Tint"
            wb_tint.outputs[0].default_value = 0.0
            wb_tint.location = (240, -600)
            _drive_from_scene_prop(
                wb_tint.outputs[0],
                "default_value",
                scene,
                "dolly_white_balance_tint",
                0.0,
                -1.0,
                1.0,
                "Deadlock linear white balance tint (-1 green, 0 neutral, +1 magenta)",
            )
            wb_r0 = nodes.new("ShaderNodeMath")
            wb_r0.operation = "MULTIPLY_ADD"
            wb_r0.inputs[1].default_value = 0.18
            wb_r0.inputs[2].default_value = 1.0
            wb_r0.location = (380, -440)
            links.new(wb_temp.outputs[0], wb_r0.inputs[0])
            wb_r = nodes.new("ShaderNodeMath")
            wb_r.operation = "MULTIPLY_ADD"
            wb_r.inputs[1].default_value = 0.09
            wb_r.location = (520, -440)
            links.new(wb_tint.outputs[0], wb_r.inputs[0])
            links.new(wb_r0.outputs[0], wb_r.inputs[2])

            wb_g = nodes.new("ShaderNodeMath")
            wb_g.operation = "MULTIPLY_ADD"
            wb_g.inputs[1].default_value = -0.14
            wb_g.inputs[2].default_value = 1.0
            wb_g.location = (520, -560)
            links.new(wb_tint.outputs[0], wb_g.inputs[0])

            wb_b0 = nodes.new("ShaderNodeMath")
            wb_b0.operation = "MULTIPLY_ADD"
            wb_b0.inputs[1].default_value = -0.18
            wb_b0.inputs[2].default_value = 1.0
            wb_b0.location = (380, -680)
            links.new(wb_temp.outputs[0], wb_b0.inputs[0])
            wb_b = nodes.new("ShaderNodeMath")
            wb_b.operation = "MULTIPLY_ADD"
            wb_b.inputs[1].default_value = 0.09
            wb_b.location = (520, -680)
            links.new(wb_tint.outputs[0], wb_b.inputs[0])
            links.new(wb_b0.outputs[0], wb_b.inputs[2])

            wb_vec = nodes.new("ShaderNodeCombineXYZ")
            wb_vec.location = (660, -560)
            links.new(wb_r.outputs[0], wb_vec.inputs["X"])
            links.new(wb_g.outputs[0], wb_vec.inputs["Y"])
            links.new(wb_b.outputs[0], wb_vec.inputs["Z"])

            wb_mul = nodes.new("ShaderNodeVectorMath")
            wb_mul.operation = "MULTIPLY"
            wb_mul.label = "Deadlock White Balance"
            wb_mul.location = (310, 0)
            links.new(exp_sc.outputs["Vector"], wb_mul.inputs[0])
            links.new(wb_vec.outputs["Vector"], wb_mul.inputs[1])
            exp_src = wb_mul.outputs["Vector"]
        except Exception:
            tm_en_n = None
            exp_src = fog_src

        bloom_src = exp_src
        try:
            bloom_val_n = nodes.new("ShaderNodeValue")
            bloom_val_n.outputs[0].default_value = 0.15
            bloom_val_n.location = (340, -200)
            _drive_from_scene_prop(
                bloom_val_n.outputs[0],
                "default_value",
                scene,
                "dolly_bloom_strength",
                0.15,
                0.0,
                1.5,
                "Deadlock Bloom glow intensity on emissive signs, windows, and abilities",
            )
            # Stage 1: Tight/mid neon & lamp core bloom (Threshold=1.55 stays cleanly above snow & lit floors).
            glare = nodes.new("CompositorNodeGlare")
            glare.label = "Deadlock Bloom Core"
            glare.location = (380, 0)
            for gtype in ("Bloom", "Fog Glow"):
                try:
                    glare.inputs["Type"].default_value = gtype
                    break
                except Exception:
                    continue
            if "Threshold" in glare.inputs:
                glare.inputs["Threshold"].default_value = 1.55
            if "Smoothness" in glare.inputs:
                glare.inputs["Smoothness"].default_value = 0.18
            if "Strength" in glare.inputs:
                links.new(bloom_val_n.outputs[0], glare.inputs["Strength"])
            if "Size" in glare.inputs:
                glare.inputs["Size"].default_value = 0.54
            links.new(exp_src, glare.inputs["Image"])

            # Stage 2: Wide atmospheric sign & lamp veil (mirrors m_flBlurWeight[3..4] = 75% on HDR emissives).
            veil_str = nodes.new("ShaderNodeMath")
            veil_str.operation = "MULTIPLY"
            veil_str.inputs[1].default_value = 0.80
            veil_str.location = (460, -200)
            links.new(bloom_val_n.outputs[0], veil_str.inputs[0])

            glare_wide = nodes.new("CompositorNodeGlare")
            glare_wide.label = "Deadlock Atmospheric Veil"
            glare_wide.location = (540, 0)
            for gtype in ("Bloom", "Fog Glow"):
                try:
                    glare_wide.inputs["Type"].default_value = gtype
                    break
                except Exception:
                    continue
            if "Threshold" in glare_wide.inputs:
                glare_wide.inputs["Threshold"].default_value = 2.05
            if "Smoothness" in glare_wide.inputs:
                glare_wide.inputs["Smoothness"].default_value = 0.18
            if "Strength" in glare_wide.inputs:
                links.new(veil_str.outputs[0], glare_wide.inputs["Strength"])
            if "Size" in glare_wide.inputs:
                glare_wide.inputs["Size"].default_value = 0.84
            links.new(glare.outputs["Image"], glare_wide.inputs["Image"])
            bloom_src = glare_wide.outputs["Image"]
        except Exception:
            bloom_src = exp_src

        # 3. Exact Deadlock 7-parameter Hable Filmic Tonemap (with 1-click toggle back to AgX).
        tm_src = bloom_src
        try:
            hable_ng = _create_hable_filmic_compositor_group()
            hable = nodes.new("CompositorNodeGroup")
            hable.node_tree = hable_ng
            hable.name = "Dolly | Hable Filmic"
            hable.location = (700, 0)
            hable.inputs["Exposure"].default_value = 1.0
            hable.inputs["Enable"].default_value = 1.0
            if tm_en_n is not None:
                links.new(tm_en_n.outputs[0], hable.inputs["Enable"])
            links.new(bloom_src, hable.inputs["Image"])
            tm_src = hable.outputs["Image"]
        except Exception:
            tm_src = bloom_src

        # 4. Subtle Deadlock basepostprocess_deadlock.vpost_c radial vignette (Radius=0.44, Feather=0.61).
        final_src = tm_src
        try:
            em = nodes.new("CompositorNodeEllipseMask")
            em.location = (220, -280)
            em.inputs["Position"].default_value = (0.5, 0.5)
            em.inputs["Size"].default_value = (0.86, 0.86)
            vb = nodes.new("CompositorNodeBlur")
            vb.location = (400, -280)
            vb.inputs["Size"].default_value = (260.0, 260.0)
            links.new(em.outputs["Mask"], vb.inputs["Image"])

            v_inv = nodes.new("ShaderNodeMath")
            v_inv.operation = "SUBTRACT"
            v_inv.inputs[0].default_value = 1.0
            v_inv.use_clamp = True
            v_inv.location = (540, -280)
            links.new(vb.outputs["Image"], v_inv.inputs[1])

            v_str = nodes.new("ShaderNodeValue")
            v_str.outputs[0].default_value = 0.18
            v_str.location = (400, -440)
            _drive_from_scene_prop(
                v_str.outputs[0],
                "default_value",
                scene,
                "dolly_vignette_strength",
                0.18,
                0.0,
                1.0,
                "Deadlock radial edge vignette darkening strength (basepostprocess_deadlock.vpost_c)",
            )
            v_fac = nodes.new("ShaderNodeMath")
            v_fac.operation = "MULTIPLY"
            v_fac.use_clamp = True
            v_fac.location = (660, -280)
            links.new(v_inv.outputs[0], v_fac.inputs[0])
            links.new(v_str.outputs[0], v_fac.inputs[1])

            v_mix = nodes.new("ShaderNodeMix")
            v_mix.data_type = "RGBA"
            v_mix.inputs[7].default_value = (0.0, 0.0, 0.0, 1.0)
            v_mix.location = (680, 0)
            links.new(v_fac.outputs[0], v_mix.inputs[0])
            links.new(tm_src, v_mix.inputs[6])
            final_src = v_mix.outputs[2]
        except Exception:
            final_src = tm_src

        links.new(final_src, out.inputs["Image"])
        return True
    except Exception:
        return False


def _setup_world_and_map_lights(scene, env: dict, map_lights_col, cam_spec: dict | None = None) -> tuple[int, bool]:
    """Build Deadlock's calibrated sky HDRI world shader, indoor probe IBL, Sun, and physical map lights."""
    import bpy
    from mathutils import Vector

    world = scene.world
    if world is None:
        world = bpy.data.worlds.new("DollyWorld")
        scene.world = world
    world.use_nodes = True
    nt = world.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputWorld")
    out.location = (820, 0)
    bg_ibl = nt.nodes.new("ShaderNodeBackground")
    bg_ibl.label = "Sky Diffuse IBL"
    bg_ibl.location = (180, 160)
    bg_glossy = nt.nodes.new("ShaderNodeBackground")
    bg_glossy.label = "Sky Glossy Reflection"
    bg_glossy.location = (180, 0)
    bg_cam = nt.nodes.new("ShaderNodeBackground")
    bg_cam.label = "Visible Skybox"
    bg_cam.location = (180, -160)

    sky_col = env.get("sky_color", [0.38, 0.52, 0.74])
    sky_int = float(env.get("sky_intensity", 0.8) or 0.8)
    skybox_exr = str(env.get("skybox_exr") or "")
    sky_tint = env.get("sky_tint", [1.0, 1.0, 1.0])
    sky_yaw = float(env.get("sky_yaw", 0.0) or 0.0)
    sky_bright_scale = float(env.get("sky_brightness_scale", 1.0) or 1.0)
    sky_exp_bias = float(env.get("sky_exposure_bias", 0.0) or 0.0)
    sun_dir_src = env.get("sun_direction_source", [-0.5, 0.5, 0.707])
    sun_dir_native = Vector(_source_vec_to_native(sun_dir_src)).normalized()

    # Physical sky scale from Source 2 env_sky brightnessscale * 2^g_flBrightnessExposureBias.
    sky_phys_scale = max(0.15, min(6.0, sky_bright_scale * (2.0 ** max(-6.0, min(6.0, sky_exp_bias)))))
    sky_tint_lin = (
        max(0.0, min(2.0, float(sky_tint[0]))),
        max(0.0, min(2.0, float(sky_tint[1]))),
        max(0.0, min(2.0, float(sky_tint[2]))),
        1.0,
    )

    skybox_loaded = False
    sky_col_sock = None
    if skybox_exr and Path(skybox_exr).is_file():
        try:
            tex_coord = nt.nodes.new("ShaderNodeTexCoord")
            tex_coord.location = (-840, 120)
            mapping = nt.nodes.new("ShaderNodeMapping")
            mapping.location = (-640, 120)
            # Align Source 2 skybox cubemap (+X at u=0, -Y front at u=0.25) to Blender world + env_sky yaw:
            # Z rotation = (-90 - sky_yaw) degrees.
            mapping.inputs["Rotation"].default_value = (0.0, 0.0, math.radians(-90.0 - sky_yaw))
            env_tex = nt.nodes.new("ShaderNodeTexEnvironment")
            env_tex.location = (-400, 120)
            sky_img = bpy.data.images.load(skybox_exr, check_existing=True)
            try:
                sky_img.colorspace_settings.name = "Linear Rec.709" if skybox_exr.lower().endswith(".exr") else "sRGB"
            except TypeError:
                pass
            env_tex.image = sky_img
            nt.links.new(tex_coord.outputs["Generated"], mapping.inputs["Vector"])
            nt.links.new(mapping.outputs["Vector"], env_tex.inputs["Vector"])
            sky_col_sock = env_tex.outputs["Color"]
            if any(abs(c - 1.0) > 0.01 for c in sky_tint_lin[:3]):
                tint_mul = nt.nodes.new("ShaderNodeMix")
                tint_mul.data_type = "RGBA"
                tint_mul.blend_type = "MULTIPLY"
                tint_mul.inputs[0].default_value = 1.0
                tint_mul.inputs[7].default_value = sky_tint_lin
                tint_mul.location = (-120, 120)
                nt.links.new(sky_col_sock, tint_mul.inputs[6])
                sky_col_sock = tint_mul.outputs[2]
            nt.links.new(sky_col_sock, bg_ibl.inputs["Color"])
            nt.links.new(sky_col_sock, bg_glossy.inputs["Color"])
            nt.links.new(sky_col_sock, bg_cam.inputs["Color"])
            # 3-way Light Path split calibrated for Deadlock's Hable Filmic tonemapper:
            #  - Diffuse IBL (~0.72x): grounds un-lightmapped alley props & trucks inside dark street canyons.
            #  - Glossy reflection (~1.95x): crisp gleam on metals, chrome, brass, and glossy vehicles without
            #    washing out grazing dielectric snow or painted corrugated metal.
            #  - Camera ray (~2.05x): preserves rich deep sapphire Deadlock winter/night sky & moon without clipping.
            bg_ibl.inputs["Strength"].default_value = max(0.45, min(2.2, sky_phys_scale * 0.72))
            bg_glossy.inputs["Strength"].default_value = max(1.15, min(4.2, sky_phys_scale * 1.95))
            bg_cam.inputs["Strength"].default_value = max(1.15, min(4.0, sky_phys_scale * 2.05))
            skybox_loaded = True
        except Exception:
            skybox_loaded = False

    # Detect if the camera starts inside an enclosed indoor env_combined_light_probe_volume:
    # if so, drive Diffuse & Glossy World IBL from that indoor probe's warm EXR instead of leaking
    # bright outdoor blue winter sky through ceilings and walls (while keeping bg_cam on skybox!).
    active_indoor_probe = None
    cam_samples = (cam_spec or {}).get("samples") or []
    if cam_samples and len(cam_samples) <= 2:
        c0 = cam_samples[0].get("position") or [0.0, 0.0, 0.0]
        cx0, cy0, cz0 = float(c0[0]), float(c0[1]), float(c0[2])
        for pr in (env.get("active_probes") or []):
            exr_p = str(pr.get("exr_path") or "")
            if not exr_p or not Path(exr_p).is_file():
                continue
            ox, oy, oz = [float(v) for v in (pr.get("origin") or [0.0, 0.0, 0.0])[:3]]
            bmin = [float(v) for v in (pr.get("box_mins") or [-256.0, -256.0, -256.0])[:3]]
            bmax = [float(v) for v in (pr.get("box_maxs") or [256.0, 256.0, 256.0])[:3]]
            in_box = (
                (ox + bmin[0]) <= cx0 <= (ox + bmax[0])
                and (oy + bmin[1]) <= cy0 <= (oy + bmax[1])
                and (oz + bmin[2]) <= cz0 <= (oz + bmax[2])
            )
            ilevel = int(pr.get("indoor_level", 0))
            max_span = max(bmax[0] - bmin[0], bmax[1] - bmin[1])
            is_enclosed = (ilevel >= 1) or (max_span <= 3600.0 and (oz + bmax[2]) <= 900.0)
            if in_box and is_enclosed:
                active_indoor_probe = pr
                break

    if active_indoor_probe is not None:
        try:
            in_img = bpy.data.images.load(str(active_indoor_probe["exr_path"]), check_existing=True)
            try:
                in_img.colorspace_settings.name = "Linear Rec.709"
            except TypeError:
                pass
            in_tc = nt.nodes.new("ShaderNodeTexCoord")
            in_tc.location = (-840, -220)
            in_mp = nt.nodes.new("ShaderNodeMapping")
            in_mp.inputs["Rotation"].default_value = (0.0, 0.0, math.radians(-90.0))
            in_mp.location = (-640, -220)
            in_env = nt.nodes.new("ShaderNodeTexEnvironment")
            in_env.image = in_img
            in_env.location = (-400, -220)
            nt.links.new(in_tc.outputs["Generated"], in_mp.inputs["Vector"])
            nt.links.new(in_mp.outputs["Vector"], in_env.inputs["Vector"])
            nt.links.new(in_env.outputs["Color"], bg_ibl.inputs["Color"])
            nt.links.new(in_env.outputs["Color"], bg_glossy.inputs["Color"])
            bg_ibl.inputs["Strength"].default_value = 0.42
            bg_glossy.inputs["Strength"].default_value = 1.35
        except Exception:
            active_indoor_probe = None

    if not skybox_loaded:
        try:
            sky = nt.nodes.new("ShaderNodeTexSky")
            sky.location = (-440, 120)
            if hasattr(sky, "sky_type"):
                sky.sky_type = "NISHITA"
            if hasattr(sky, "sun_elevation"):
                sky.sun_elevation = math.asin(max(-0.99, min(0.99, sun_dir_native.z)))
            if hasattr(sky, "sun_rotation"):
                sky.sun_rotation = math.atan2(sun_dir_native.x, sun_dir_native.y)
            if hasattr(sky, "sun_disc"):
                sky.sun_disc = False
            mix = nt.nodes.new("ShaderNodeMix")
            mix.data_type = "RGBA"
            mix.location = (-120, 40)
            mix.inputs[0].default_value = 0.6
            mix.inputs[6].default_value = (float(sky_col[0]), float(sky_col[1]), float(sky_col[2]), 1.0)
            nt.links.new(sky.outputs[0], mix.inputs[7])
            nt.links.new(mix.outputs[2], bg_ibl.inputs["Color"])
            nt.links.new(mix.outputs[2], bg_glossy.inputs["Color"])
            nt.links.new(mix.outputs[2], bg_cam.inputs["Color"])
            bg_ibl.inputs["Strength"].default_value = max(0.75, min(2.2, sky_int * 1.25))
            bg_glossy.inputs["Strength"].default_value = max(1.25, min(3.4, sky_int * 1.90))
            bg_cam.inputs["Strength"].default_value = max(1.40, min(3.8, sky_int * 2.20))
        except Exception:
            col4 = (float(sky_col[0]), float(sky_col[1]), float(sky_col[2]), 1.0)
            bg_ibl.inputs["Color"].default_value = col4
            bg_glossy.inputs["Color"].default_value = col4
            bg_cam.inputs["Color"].default_value = col4
            bg_ibl.inputs["Strength"].default_value = max(0.75, min(2.2, sky_int * 1.25))
            bg_glossy.inputs["Strength"].default_value = max(1.25, min(3.4, sky_int * 1.90))
            bg_cam.inputs["Strength"].default_value = max(1.40, min(3.8, sky_int * 2.20))

    lpath = nt.nodes.new("ShaderNodeLightPath")
    lpath.location = (180, 360)
    # Keep Cycles World diffuse IBL to primary bounce only (Diffuse Depth < 1) so Cycles never
    # double-bounces sky indirect GI on top of Source 2 sh2_dc lightmaps inside open cathedrals.
    sky_bg_zero = nt.nodes.new("ShaderNodeBackground")
    sky_bg_zero.inputs["Color"].default_value = (0.0, 0.0, 0.0, 1.0)
    sky_bg_zero.inputs["Strength"].default_value = 0.0
    sky_bg_zero.location = (180, -40)
    sky_bounced = nt.nodes.new("ShaderNodeMath")
    sky_bounced.operation = "GREATER_THAN"
    sky_bounced.inputs[1].default_value = 0.5
    sky_bounced.location = (300, 260)
    nt.links.new(lpath.outputs["Diffuse Depth"], sky_bounced.inputs[0])
    mix_ibl_direct = nt.nodes.new("ShaderNodeMixShader")
    mix_ibl_direct.location = (320, 40)
    nt.links.new(sky_bounced.outputs[0], mix_ibl_direct.inputs["Fac"])
    nt.links.new(bg_ibl.outputs["Background"], mix_ibl_direct.inputs[1])
    nt.links.new(sky_bg_zero.outputs["Background"], mix_ibl_direct.inputs[2])
    mix_gloss = nt.nodes.new("ShaderNodeMixShader")
    mix_gloss.location = (480, 100)
    nt.links.new(lpath.outputs["Is Glossy Ray"], mix_gloss.inputs["Fac"])
    nt.links.new(mix_ibl_direct.outputs["Shader"], mix_gloss.inputs[1])
    nt.links.new(bg_glossy.outputs["Background"], mix_gloss.inputs[2])
    mix_world = nt.nodes.new("ShaderNodeMixShader")
    mix_world.location = (620, 40)
    nt.links.new(lpath.outputs["Is Camera Ray"], mix_world.inputs["Fac"])
    nt.links.new(mix_gloss.outputs["Shader"], mix_world.inputs[1])
    nt.links.new(bg_cam.outputs["Background"], mix_world.inputs[2])
    nt.links.new(mix_world.outputs["Shader"], out.inputs["Surface"])
    if hasattr(world, "cycles_visibility") and hasattr(world.cycles_visibility, "volume_scatter"):
        # Keep localized env_volumetric_fog_volume boxes driven by Source 2 fog=1/2 VolLights
        # instead of letting the outdoor HDRI skybox over-scatter inside Cycles alley/indoor fog.
        world.cycles_visibility.volume_scatter = False

    sky_ibl_default = float(bg_ibl.inputs["Strength"].default_value)
    _drive_from_scene_prop(
        bg_ibl.inputs["Strength"],
        "default_value",
        scene,
        "dolly_sky_strength",
        sky_ibl_default,
        0.0,
        10.0,
        "Deadlock skybox HDRI ambient IBL lighting strength",
    )
    sky_glossy_default = float(bg_glossy.inputs["Strength"].default_value)
    _drive_from_scene_prop(
        bg_glossy.inputs["Strength"],
        "default_value",
        scene,
        "dolly_sky_glossy_strength",
        sky_glossy_default,
        0.0,
        12.0,
        "Deadlock skybox glossy/metallic reflection IBL strength",
    )
    sky_cam_default = float(bg_cam.inputs["Strength"].default_value)
    _drive_from_scene_prop(
        bg_cam.inputs["Strength"],
        "default_value",
        scene,
        "dolly_sky_visible_strength",
        sky_cam_default,
        0.0,
        10.0,
        "Deadlock visible skybox backdrop brightness",
    )

    # Primary Sun light matching light_environment.
    # Winter Midtown authors brightness=0.0 / castshadows=0 (overcast sky IBL + baked SH2),
    # so we use a gentle, wide 45-deg overhead sky key (energy 0.45) that grounds heroes/props
    # with subtle contact shadows without blowing out un-lightmapped alley props or casting harsh streaks.
    sun_data = bpy.data.lights.new("DollyMap | Sun", type="SUN")
    sun_col = env.get("sun_color", [1.0, 0.94, 0.86])
    sun_data.color = (float(sun_col[0]), float(sun_col[1]), float(sun_col[2]))
    raw_sun_bright = float(env.get("sun_brightness", 0.0) or 0.0)
    is_overcast = raw_sun_bright <= 0.05
    if is_overcast:
        sun_default = 0.06 if active_indoor_probe is not None else 0.45
        sun_data.angle = math.radians(45.0)
        if hasattr(sun_data, "use_shadow"):
            sun_data.use_shadow = True
    else:
        sun_default = max(1.8, min(8.0, raw_sun_bright * 2.4))
        sun_data.angle = math.radians(3.0)
        if hasattr(sun_data, "use_shadow"):
            sun_data.use_shadow = True
    sun_data.energy = sun_default
    if hasattr(sun_data, "volume_factor"):
        sun_data.volume_factor = 0.0
    if hasattr(sun_data, "shadow_maximum_resolution"):
        sun_data.shadow_maximum_resolution = 0.04
    _drive_from_scene_prop(
        sun_data,
        "energy",
        scene,
        "dolly_map_sun_energy",
        sun_default,
        0.0,
        20.0,
        "Deadlock light_environment Sun intensity",
    )
    sun_obj = bpy.data.objects.new("DollyMap | Sun", sun_data)
    sun_obj.rotation_mode = "QUATERNION"
    if is_overcast:
        # Steep overhead overcast angle grounds heroes/vehicles softly without casting building walls.
        overcast_dir = Vector((0.12, -0.15, 0.98)).normalized()
        sun_obj.rotation_quaternion = (-overcast_dir).to_track_quat("-Z", "Y")
    else:
        sun_obj.rotation_quaternion = (-sun_dir_native).to_track_quat("-Z", "Y")
    sun_obj.location = (0.0, 0.0, 80.0)
    if hasattr(sun_obj, "visible_volume_scatter"):
        sun_obj.visible_volume_scatter = False
    map_lights_col.objects.link(sun_obj)

    built = 1
    dyn_shadow_count = 0
    baked_shadow_count = 0
    for idx, lspec in enumerate(env.get("active_lights") or []):
        cn = str(lspec.get("classname", "light_omni2")).lower()
        raw_dl = lspec.get("directlight")
        if raw_dl is not None and int(raw_dl) == 0:
            # Source 2 directlight=0 lights are bounce-only / direct-disabled (already in sh2_dc).
            continue
        directlight = int(raw_dl) if raw_dl is not None else 1
        is_dynamic = directlight in {2, 3}
        size_m = lspec.get("size_m") or [0.25, 0.25]
        sx = max(0.05, float(size_m[0]) if len(size_m) >= 1 else 0.25)
        sy = max(0.05, float(size_m[1]) if len(size_m) >= 2 else sx)
        # Large collimated Source 2 light_barn arena floodlights (e.g. 27m East Park / 41m Base lights)
        # map to Blender AREA lights with tight spread instead of narrow point-source cones.
        is_large_barn = (cn == "light_barn") and (max(sx, sy) >= 4.0)
        is_spot = (cn in {"light_spot", "light_barn"}) and not is_large_barn
        is_rect = (cn in {"light_rect", "light_ortho"}) or is_large_barn
        kind = "AREA" if is_rect else ("SPOT" if is_spot else "POINT")
        lname = f"MapLight | {cn}_{idx}"
        ldata = bpy.data.lights.new(lname, type=kind)
        col = lspec.get("color", [1.0, 0.95, 0.9])
        ldata.color = (float(col[0]), float(col[1]), float(col[2]))

        # Physically calibrated Blender watts from Source 2 lumens:
        # - directlight=1 (Baked): already in sh2_dc; keep capped at 32..850 W for props & specular glints.
        # - directlight=2/3 (Dynamic/Stationary): direct light is NOT in sh2_dc; preserve true arena energy!
        lumens = float(lspec.get("lumens", 0.0) or 0.0)
        bright = float(lspec.get("brightness", 1.0) or 1.0)
        if is_dynamic:
            watts = (lumens * 0.85) if lumens > 10.0 else (bright * 480.0)
            ldata.energy = max(48.0, min(68000.0, watts))
        else:
            watts = (lumens * 42.0 / 683.0) if lumens > 10.0 else (bright * 85.0)
            ldata.energy = max(32.0, min(850.0, watts))
            # Baked streetlamps/shop lights are diffuse-capped because their diffuse GI lives in sh2_dc,
            # while a modest 1.40x specular factor keeps crisp glints on vehicles and metals.
            if hasattr(ldata, "specular_factor"):
                ldata.specular_factor = 1.40
        if kind == "SPOT":
            ldata.spot_size = math.radians(max(12.0, min(168.0, float(lspec.get("outer_angle", 90.0)))))
            ldata.spot_blend = max(0.05, min(1.0, float(lspec.get("spot_blend", 0.45))))
            if hasattr(ldata, "shadow_soft_size"):
                ldata.shadow_soft_size = max(0.10, min(1.5, sx))
        elif kind == "AREA":
            raw_shape = lspec.get("area_shape", 0)
            if isinstance(raw_shape, int):
                shape = "ELLIPSE" if raw_shape == 1 else "RECTANGLE"
            else:
                shape = str(raw_shape).upper()
            if hasattr(ldata, "shape") and shape in {"SQUARE", "RECTANGLE", "DISK", "ELLIPSE"}:
                ldata.shape = shape
            max_sz = 48.0 if is_large_barn else 12.0
            ldata.size = max(0.15, min(max_sz, sx))
            if hasattr(ldata, "size_y") and shape in {"RECTANGLE", "ELLIPSE"}:
                ldata.size_y = max(0.15, min(max_sz, sy))
            if is_large_barn and hasattr(ldata, "spread"):
                # Keep default 180 deg hemisphere spread so Cycles 5.3 and EEVEE 5.3 integrate
                # identical radiant flux (narrow AREA.spread renormalizes 6x brighter in Cycles only).
                ldata.spread = math.radians(180.0)
        else:
            if hasattr(ldata, "shadow_soft_size"):
                ldata.shadow_soft_size = max(0.12, min(1.5, sx))
        range_u = float(lspec.get("range_u", 0.0) or 0.0)
        if range_u > 32.0 and hasattr(ldata, "use_custom_distance"):
            ldata.use_custom_distance = True
            if is_dynamic:
                # Source 2 light_barn range_u is measured from the barndoor frustum front, so give
                # stationary arena floodlights a 1.35x cutoff reach without flooding adjacent lanes.
                ldata.cutoff_distance = max(12.0, min(320.0, range_u * SOURCE_METRES * 1.35))
            else:
                ldata.cutoff_distance = max(4.0, min(80.0, range_u * SOURCE_METRES))
        # Cycles ignores EEVEE's cutoff_distance and bounces diffuse GI 4x on top of sh2_dc.
        # Wire a lightweight Cycles light node tree enforcing smooth range attenuation and
        # direct-only diffuse evaluation (Diffuse Depth < 1) for 1:1 EEVEE <-> Cycles parity.
        try:
            ldata.use_nodes = True
            lnt = ldata.node_tree
            lnt.nodes.clear()
            l_out = lnt.nodes.new("ShaderNodeOutputLight")
            l_out.location = (360, 0)
            l_em = lnt.nodes.new("ShaderNodeEmission")
            l_em.inputs["Color"].default_value = (1.0, 1.0, 1.0, 1.0)
            l_em.location = (160, 0)
            l_lp = lnt.nodes.new("ShaderNodeLightPath")
            l_lp.location = (-360, 120)
            l_d0 = lnt.nodes.new("ShaderNodeMath")
            l_d0.operation = "LESS_THAN"
            l_d0.inputs[1].default_value = 0.5
            l_d0.location = (-120, 140)
            lnt.links.new(l_lp.outputs["Diffuse Depth"], l_d0.inputs[0])
            if getattr(ldata, "use_custom_distance", False) and float(getattr(ldata, "cutoff_distance", 0.0)) > 0.5:
                cd_val = float(ldata.cutoff_distance)
                l_mr = lnt.nodes.new("ShaderNodeMapRange")
                l_mr.interpolation_type = "SMOOTHSTEP"
                l_mr.clamp = True
                l_mr.inputs["From Min"].default_value = cd_val * 0.65
                l_mr.inputs["From Max"].default_value = cd_val
                l_mr.inputs["To Min"].default_value = 1.0
                l_mr.inputs["To Max"].default_value = 0.0
                l_mr.location = (-120, -60)
                lnt.links.new(l_lp.outputs["Ray Length"], l_mr.inputs["Value"])
                l_mul = lnt.nodes.new("ShaderNodeMath")
                l_mul.operation = "MULTIPLY"
                l_mul.location = (20, 40)
                lnt.links.new(l_d0.outputs[0], l_mul.inputs[0])
                lnt.links.new(l_mr.outputs["Result"], l_mul.inputs[1])
                lnt.links.new(l_mul.outputs[0], l_em.inputs["Strength"])
            else:
                lnt.links.new(l_d0.outputs[0], l_em.inputs["Strength"])
            lnt.links.new(l_em.outputs["Emission"], l_out.inputs["Surface"])
        except Exception:
            pass
        if hasattr(ldata, "volume_factor"):
            # Volumetric scattering is driven exclusively by dedicated fog=1/2 volumetric lights
            # so non-fog diffuse/arena lights never wash out localized env_volumetric_fog_volume boxes.
            ldata.volume_factor = 0.0
        if hasattr(ldata, "shadow_maximum_resolution"):
            # Prevent huge 40m arena floodlights from requesting 1mm shadow texels and overflowing
            # EEVEE 5.3's 4096-page virtual shadow map pool.
            ldata.shadow_maximum_resolution = 0.16 if is_large_barn else 0.08
        if hasattr(ldata, "use_shadow"):
            # Cap EEVEE shadow-casting lights cleanly (<=4 dynamic + <=2 baked) so virtual shadow
            # map tiles stay well inside the 4096-page budget with zero dropped contact shadows.
            wants_sh = bool(lspec.get("cast_shadows", True))
            if wants_sh and is_dynamic and dyn_shadow_count < 4:
                ldata.use_shadow = True
                dyn_shadow_count += 1
            elif wants_sh and (not is_dynamic) and baked_shadow_count < 2:
                ldata.use_shadow = True
                baked_shadow_count += 1
            else:
                ldata.use_shadow = False

        lobj = bpy.data.objects.new(lname, ldata)
        if hasattr(lobj, "visible_volume_scatter"):
            lobj.visible_volume_scatter = False
        ang = lspec.get("angles", [0.0, 0.0, 0.0])
        lobj.matrix_world = _camera_matrix_native(
            lspec.get("origin", [0.0, 0.0, 0.0]),
            float(ang[0]),
            float(ang[1]),
            float(ang[2]),
        )
        map_lights_col.objects.link(lobj)
        built += 1

    # Attach optional baked indoor HDRI probe Worlds (use_fake_user=True) so animators can switch
    # between the map's outdoor skybox and local indoor radiance probes in one click.
    for pidx, pr in enumerate(env.get("active_probes") or []):
        exr_p = str(pr.get("exr_path") or "")
        if not exr_p or not Path(exr_p).is_file():
            continue
        try:
            aidx = int(pr.get("array_index", pidx))
            ilevel = int(pr.get("indoor_level", 0))
            pw = bpy.data.worlds.new(f"DollyProbe | Cubemap_{aidx}_L{ilevel}")
            pw.use_fake_user = True
            pw.use_nodes = True
            pnt = pw.node_tree
            pnt.nodes.clear()
            p_out = pnt.nodes.new("ShaderNodeOutputWorld")
            p_out.location = (420, 0)
            p_bg = pnt.nodes.new("ShaderNodeBackground")
            p_bg.inputs["Strength"].default_value = 1.15
            p_bg.location = (180, 0)
            p_tc = pnt.nodes.new("ShaderNodeTexCoord")
            p_tc.location = (-520, 0)
            p_mp = pnt.nodes.new("ShaderNodeMapping")
            p_mp.inputs["Rotation"].default_value = (0.0, 0.0, math.radians(-90.0))
            p_mp.location = (-320, 0)
            p_env = pnt.nodes.new("ShaderNodeTexEnvironment")
            p_env.location = (-80, 0)
            p_img = bpy.data.images.load(exr_p, check_existing=True)
            try:
                p_img.colorspace_settings.name = "Linear Rec.709"
            except TypeError:
                pass
            p_env.image = p_img
            pnt.links.new(p_tc.outputs["Generated"], p_mp.inputs["Vector"])
            pnt.links.new(p_mp.outputs["Vector"], p_env.inputs["Vector"])
            pnt.links.new(p_env.outputs["Color"], p_bg.inputs["Color"])
            pnt.links.new(p_bg.outputs["Background"], p_out.inputs["Surface"])

            # Also place a local EEVEE sphere reflection probe inside the map for localized metallic reflections.
            if pidx < 3 and hasattr(bpy.data, "lightprobes"):
                origin = pr.get("origin") or [0.0, 0.0, 0.0]
                bmin = pr.get("box_mins") or [-256.0, -256.0, -256.0]
                bmax = pr.get("box_maxs") or [256.0, 256.0, 256.0]
                span_m = max(
                    float(bmax[0]) - float(bmin[0]),
                    float(bmax[1]) - float(bmin[1]),
                    float(bmax[2]) - float(bmin[2]),
                ) * SOURCE_METRES
                if 2.0 <= span_m <= 90.0:
                    try:
                        lp_data = bpy.data.lightprobes.new(f"DollyProbe | Sphere_{aidx}", "SPHERE")
                        if hasattr(lp_data, "influence_distance"):
                            lp_data.influence_distance = max(3.0, min(45.0, span_m * 0.55))
                        if hasattr(lp_data, "falloff"):
                            lp_data.falloff = 0.25
                        lp_obj = bpy.data.objects.new(f"DollyProbe | Sphere_{aidx}", lp_data)
                        lp_obj.location = Vector(_source_pos_to_native_m(origin))
                        map_lights_col.objects.link(lp_obj)
                    except Exception:
                        pass
        except Exception:
            continue

    return built, (active_indoor_probe is not None)


def _create_atmosphere_controls_group(scene):
    """Shared unlocked controls for Source 2 volumetric fog volumes and streetlamp light glows."""
    import bpy

    name = "Dolly | Atmosphere Controls"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing

    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    group.interface.new_socket(name="Volumetric Fog Density", in_out="OUTPUT", socket_type="NodeSocketFloat")
    group.interface.new_socket(name="Light Glow Strength", in_out="OUTPUT", socket_type="NodeSocketFloat")

    out = group.nodes.new("NodeGroupOutput")
    out.location = (280, 0)

    fog_v = group.nodes.new("ShaderNodeValue")
    fog_v.label = "Volumetric Fog Density"
    fog_v.outputs[0].default_value = 1.0
    fog_v.location = (-80, 80)
    _drive_from_scene_prop(
        fog_v.outputs[0],
        "default_value",
        scene,
        "dolly_volumetric_fog_density",
        1.0,
        0.0,
        4.0,
        "Global multiplier for Source 2 env_volumetric_fog_volume density (0 = off)",
    )
    group.links.new(fog_v.outputs[0], out.inputs["Volumetric Fog Density"])

    glow_v = group.nodes.new("ShaderNodeValue")
    glow_v.label = "Light Glow Strength"
    glow_v.outputs[0].default_value = 1.0
    glow_v.location = (-80, -80)
    _drive_from_scene_prop(
        glow_v.outputs[0],
        "default_value",
        scene,
        "dolly_light_glow_strength",
        1.0,
        0.0,
        4.0,
        "Global multiplier for Source 2 street_light_glow_01/02 atmospheric sprites (0 = off)",
    )
    group.links.new(glow_v.outputs[0], out.inputs["Light Glow Strength"])
    return group


def _create_volumetric_fog_volume_group(atmo_ctrl):
    """Clean-room reusable ``Dolly | Volumetric Fog Volume`` shader with smooth Object-space edge fade."""
    import bpy

    name = "Dolly | Volumetric Fog Volume"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing

    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    for sname, stype, dval in (
        ("Base Density", "NodeSocketFloat", 0.012),
        ("Tint Color", "NodeSocketColor", (1.0, 1.0, 1.0, 1.0)),
        ("Is Ellipsoid", "NodeSocketFloat", 0.0),
        ("Anisotropy", "NodeSocketFloat", 0.25),
    ):
        sk = group.interface.new_socket(name=sname, in_out="INPUT", socket_type=stype)
        sk.default_value = dval
    group.interface.new_socket(name="Volume", in_out="OUTPUT", socket_type="NodeSocketShader")

    nt = group
    inp = nt.nodes.new("NodeGroupInput")
    inp.location = (-920, 0)
    out = nt.nodes.new("NodeGroupOutput")
    out.location = (640, 0)

    ctrl = nt.nodes.new("ShaderNodeGroup")
    ctrl.node_tree = atmo_ctrl
    ctrl.location = (-680, -280)

    tc = nt.nodes.new("ShaderNodeTexCoord")
    tc.location = (-920, 260)

    # Box distance: Chebyshev max(|x|, |y|, |z|) in unit-cube Object space [-1..1].
    vabs = nt.nodes.new("ShaderNodeVectorMath")
    vabs.operation = "ABSOLUTE"
    vabs.location = (-700, 320)
    nt.links.new(tc.outputs["Object"], vabs.inputs[0])
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    sep.location = (-520, 320)
    nt.links.new(vabs.outputs["Vector"], sep.inputs[0])
    m_xy = nt.nodes.new("ShaderNodeMath")
    m_xy.operation = "MAXIMUM"
    m_xy.location = (-340, 360)
    nt.links.new(sep.outputs["X"], m_xy.inputs[0])
    nt.links.new(sep.outputs["Y"], m_xy.inputs[1])
    box_d = nt.nodes.new("ShaderNodeMath")
    box_d.operation = "MAXIMUM"
    box_d.location = (-180, 320)
    nt.links.new(m_xy.outputs[0], box_d.inputs[0])
    nt.links.new(sep.outputs["Z"], box_d.inputs[1])

    # Ellipsoid distance: Euclidean length in unit-sphere Object space.
    ell_d = nt.nodes.new("ShaderNodeVectorMath")
    ell_d.operation = "LENGTH"
    ell_d.location = (-520, 140)
    nt.links.new(tc.outputs["Object"], ell_d.inputs[0])

    dist_mix = nt.nodes.new("ShaderNodeMix")
    dist_mix.data_type = "FLOAT"
    dist_mix.location = (0, 240)
    nt.links.new(inp.outputs["Is Ellipsoid"], dist_mix.inputs["Factor"])
    nt.links.new(box_d.outputs[0], dist_mix.inputs["A"])
    nt.links.new(ell_d.outputs["Value"], dist_mix.inputs["B"])

    fade = nt.nodes.new("ShaderNodeMapRange")
    fade.interpolation_type = "SMOOTHSTEP"
    fade.clamp = True
    fade.inputs["From Min"].default_value = 0.15
    fade.inputs["From Max"].default_value = 1.0
    fade.inputs["To Min"].default_value = 1.0
    fade.inputs["To Max"].default_value = 0.0
    fade.location = (160, 240)
    nt.links.new(dist_mix.outputs["Result"], fade.inputs["Value"])

    d_base = nt.nodes.new("ShaderNodeMath")
    d_base.operation = "MULTIPLY"
    d_base.location = (0, -80)
    nt.links.new(inp.outputs["Base Density"], d_base.inputs[0])
    nt.links.new(ctrl.outputs["Volumetric Fog Density"], d_base.inputs[1])

    d_final = nt.nodes.new("ShaderNodeMath")
    d_final.operation = "MULTIPLY"
    d_final.location = (200, 40)
    nt.links.new(d_base.outputs[0], d_final.inputs[0])
    nt.links.new(fade.outputs["Result"], d_final.inputs[1])

    pv = nt.nodes.new("ShaderNodeVolumePrincipled")
    pv.inputs["Emission Strength"].default_value = 0.0
    pv.location = (380, 0)
    nt.links.new(inp.outputs["Tint Color"], pv.inputs["Color"])
    nt.links.new(d_final.outputs[0], pv.inputs["Density"])
    nt.links.new(inp.outputs["Anisotropy"], pv.inputs["Anisotropy"])
    nt.links.new(pv.outputs["Volume"], out.inputs["Volume"])
    return group


def _create_light_glow_sprite_group(atmo_ctrl):
    """Clean-room reusable ``Dolly | Light Glow Sprite`` pure-additive shader for lamp halos & beams."""
    import bpy

    name = "Dolly | Light Glow Sprite"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing

    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    for sname, stype, dval in (
        ("Glow Color", "NodeSocketColor", (0.4, 0.7, 1.0, 1.0)),
        ("Strength", "NodeSocketFloat", 0.75),
        ("Is Beam", "NodeSocketFloat", 0.0),
    ):
        sk = group.interface.new_socket(name=sname, in_out="INPUT", socket_type=stype)
        sk.default_value = dval
    group.interface.new_socket(name="Shader", in_out="OUTPUT", socket_type="NodeSocketShader")

    nt = group
    inp = nt.nodes.new("NodeGroupInput")
    inp.location = (-1080, 0)
    out = nt.nodes.new("NodeGroupOutput")
    out.location = (820, 0)

    ctrl = nt.nodes.new("ShaderNodeGroup")
    ctrl.node_tree = atmo_ctrl
    ctrl.location = (-860, -340)

    tc = nt.nodes.new("ShaderNodeTexCoord")
    tc.location = (-1080, 260)
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    sep.location = (-880, 260)
    nt.links.new(tc.outputs["UV"], sep.inputs[0])

    # Centered UV coords in [-1..1]
    ux = nt.nodes.new("ShaderNodeMath")
    ux.operation = "MULTIPLY_ADD"
    ux.inputs[1].default_value = 2.0
    ux.inputs[2].default_value = -1.0
    ux.location = (-680, 360)
    nt.links.new(sep.outputs["X"], ux.inputs[0])
    uy = nt.nodes.new("ShaderNodeMath")
    uy.operation = "MULTIPLY_ADD"
    uy.inputs[1].default_value = 2.0
    uy.inputs[2].default_value = -1.0
    uy.location = (-680, 200)
    nt.links.new(sep.outputs["Y"], uy.inputs[0])

    ux2 = nt.nodes.new("ShaderNodeMath")
    ux2.operation = "MULTIPLY"
    ux2.location = (-500, 360)
    nt.links.new(ux.outputs[0], ux2.inputs[0])
    nt.links.new(ux.outputs[0], ux2.inputs[1])
    uy2 = nt.nodes.new("ShaderNodeMath")
    uy2.operation = "MULTIPLY"
    uy2.location = (-500, 200)
    nt.links.new(uy.outputs[0], uy2.inputs[0])
    nt.links.new(uy.outputs[0], uy2.inputs[1])

    q2 = nt.nodes.new("ShaderNodeMath")
    q2.operation = "ADD"
    q2.location = (-320, 260)
    nt.links.new(ux2.outputs[0], q2.inputs[0])
    nt.links.new(uy2.outputs[0], q2.inputs[1])

    # Radial halo profile (street_light_glow_02)
    rad_neg = nt.nodes.new("ShaderNodeMath")
    rad_neg.operation = "MULTIPLY"
    rad_neg.inputs[1].default_value = -5.2
    rad_neg.location = (-140, 320)
    nt.links.new(q2.outputs[0], rad_neg.inputs[0])
    rad_exp = nt.nodes.new("ShaderNodeMath")
    rad_exp.operation = "EXPONENT"
    rad_exp.location = (20, 320)
    nt.links.new(rad_neg.outputs[0], rad_exp.inputs[0])

    # Downward streetlamp cone + bulb core profile (street_light_glow_01)
    dy = nt.nodes.new("ShaderNodeMath")
    dy.operation = "SUBTRACT"
    dy.inputs[1].default_value = 0.80
    dy.location = (-680, -20)
    nt.links.new(sep.outputs["Y"], dy.inputs[0])
    dy_s = nt.nodes.new("ShaderNodeMath")
    dy_s.operation = "MULTIPLY"
    dy_s.inputs[1].default_value = 1.65
    dy_s.location = (-500, -20)
    nt.links.new(dy.outputs[0], dy_s.inputs[0])
    dy2 = nt.nodes.new("ShaderNodeMath")
    dy2.operation = "MULTIPLY"
    dy2.location = (-340, -20)
    nt.links.new(dy_s.outputs[0], dy2.inputs[0])
    nt.links.new(dy_s.outputs[0], dy2.inputs[1])
    b_r2 = nt.nodes.new("ShaderNodeMath")
    b_r2.operation = "ADD"
    b_r2.location = (-180, -20)
    nt.links.new(ux2.outputs[0], b_r2.inputs[0])
    nt.links.new(dy2.outputs[0], b_r2.inputs[1])
    b_neg = nt.nodes.new("ShaderNodeMath")
    b_neg.operation = "MULTIPLY"
    b_neg.inputs[1].default_value = -3.8
    b_neg.location = (-20, -20)
    nt.links.new(b_r2.outputs[0], b_neg.inputs[0])
    b_core = nt.nodes.new("ShaderNodeMath")
    b_core.operation = "EXPONENT"
    b_core.location = (120, -20)
    nt.links.new(b_neg.outputs[0], b_core.inputs[0])

    v_fade = nt.nodes.new("ShaderNodeMapRange")
    v_fade.interpolation_type = "SMOOTHSTEP"
    v_fade.clamp = True
    v_fade.inputs["From Min"].default_value = 0.0
    v_fade.inputs["From Max"].default_value = 0.82
    v_fade.location = (-340, -220)
    nt.links.new(sep.outputs["Y"], v_fade.inputs["Value"])
    x_neg = nt.nodes.new("ShaderNodeMath")
    x_neg.operation = "MULTIPLY"
    x_neg.inputs[1].default_value = -5.0
    x_neg.location = (-340, -400)
    nt.links.new(ux2.outputs[0], x_neg.inputs[0])
    x_exp = nt.nodes.new("ShaderNodeMath")
    x_exp.operation = "EXPONENT"
    x_exp.location = (-180, -400)
    nt.links.new(x_neg.outputs[0], x_exp.inputs[0])
    cone_m = nt.nodes.new("ShaderNodeMath")
    cone_m.operation = "MULTIPLY"
    cone_m.location = (-20, -260)
    nt.links.new(v_fade.outputs["Result"], cone_m.inputs[0])
    nt.links.new(x_exp.outputs[0], cone_m.inputs[1])
    cone_s = nt.nodes.new("ShaderNodeMath")
    cone_s.operation = "MULTIPLY"
    cone_s.inputs[1].default_value = 0.36
    cone_s.location = (120, -260)
    nt.links.new(cone_m.outputs[0], cone_s.inputs[0])
    b_tot = nt.nodes.new("ShaderNodeMath")
    b_tot.operation = "ADD"
    b_tot.location = (260, -120)
    nt.links.new(b_core.outputs[0], b_tot.inputs[0])
    nt.links.new(cone_s.outputs[0], b_tot.inputs[1])

    shape_mix = nt.nodes.new("ShaderNodeMix")
    shape_mix.data_type = "FLOAT"
    shape_mix.location = (340, 120)
    nt.links.new(inp.outputs["Is Beam"], shape_mix.inputs["Factor"])
    nt.links.new(rad_exp.outputs[0], shape_mix.inputs["A"])
    nt.links.new(b_tot.outputs[0], shape_mix.inputs["B"])

    # Soft UV-border mask guarantees quad edges are 100% invisible.
    qmask = nt.nodes.new("ShaderNodeMapRange")
    qmask.interpolation_type = "SMOOTHSTEP"
    qmask.clamp = True
    qmask.inputs["From Min"].default_value = 0.45
    qmask.inputs["From Max"].default_value = 1.0
    qmask.inputs["To Min"].default_value = 1.0
    qmask.inputs["To Max"].default_value = 0.0
    qmask.location = (160, 240)
    nt.links.new(q2.outputs[0], qmask.inputs["Value"])

    f_masked = nt.nodes.new("ShaderNodeMath")
    f_masked.operation = "MULTIPLY"
    f_masked.location = (480, 160)
    nt.links.new(shape_mix.outputs["Result"], f_masked.inputs[0])
    nt.links.new(qmask.outputs["Result"], f_masked.inputs[1])

    s_gain = nt.nodes.new("ShaderNodeMath")
    s_gain.operation = "MULTIPLY"
    s_gain.location = (340, -280)
    nt.links.new(inp.outputs["Strength"], s_gain.inputs[0])
    nt.links.new(ctrl.outputs["Light Glow Strength"], s_gain.inputs[1])

    em_str = nt.nodes.new("ShaderNodeMath")
    em_str.operation = "MULTIPLY"
    em_str.location = (560, 0)
    nt.links.new(f_masked.outputs[0], em_str.inputs[0])
    nt.links.new(s_gain.outputs[0], em_str.inputs[1])

    tr = nt.nodes.new("ShaderNodeBsdfTransparent")
    tr.location = (480, 320)
    em = nt.nodes.new("ShaderNodeEmission")
    em.location = (560, -180)
    nt.links.new(inp.outputs["Glow Color"], em.inputs["Color"])
    nt.links.new(em_str.outputs[0], em.inputs["Strength"])

    add = nt.nodes.new("ShaderNodeAddShader")
    add.location = (680, 40)
    nt.links.new(tr.outputs["BSDF"], add.inputs[0])
    nt.links.new(em.outputs["Emission"], add.inputs[1])
    nt.links.new(add.outputs["Shader"], out.inputs["Shader"])
    return group


def _setup_volumetric_atmosphere(scene, env: dict, cam_obj, map_col) -> dict:
    """Spawn BVH-occluded Source 2 ``env_volumetric_fog_volume`` boxes, ``fog=1/2`` volumetric lights,
    and camera-facing depth-occluded ``street_light_glow_01/02`` additive halos/beams."""
    import bmesh
    import bpy
    from mathutils import Euler, Vector

    fvs = env.get("active_fog_volumes") or []
    vls = env.get("active_volumetric_lights") or []
    glows = env.get("active_glow_sprites") or []
    if not fvs and not vls and not glows:
        return {"vol_fog_volumes": 0, "vol_lights": 0, "light_glow_sprites": 0}

    atmo_ctrl = _create_atmosphere_controls_group(scene)
    fog_grp = _create_volumetric_fog_volume_group(atmo_ctrl)
    glow_grp = _create_light_glow_sprite_group(atmo_ctrl)

    # Sample camera positions across the shot for conservative BVH occlusion checks so we never
    # spawn hidden behind-wall fog volumes or glow sprites on static or moving cameras.
    cam_pts: list[Vector] = []
    if cam_obj is not None:
        f_start, f_end = int(scene.frame_start), int(scene.frame_end)
        frames = [f_start] if f_end <= f_start else sorted({f_start, (f_start + f_end) // 2, f_end})
        for fr in frames:
            scene.frame_set(fr)
            cam_pts.append(cam_obj.matrix_world.translation.copy())
        scene.frame_set(f_start)
    bpy.context.view_layer.update()
    dg = bpy.context.evaluated_depsgraph_get() if cam_pts else None

    def _point_visible(target: Vector, margin_m: float = 1.5) -> bool:
        if not cam_pts or dg is None:
            return True
        for cp in cam_pts:
            vec = target - cp
            dist = vec.length
            if dist <= max(margin_m, 2.0):
                return True
            ok, loc, _nrm, _fi, _ho, _mat = scene.ray_cast(dg, cp, vec / dist, distance=max(0.1, dist - margin_m))
            if not ok:
                return True
        return False

    fog_col = _ensure_collection(scene, "DollyVolumetricFog") if (fvs or vls) else None
    glow_col = _ensure_collection(scene, "DollyLightGlows") if glows else None

    fv_built = 0
    for idx, fv in enumerate(fvs):
        org = fv.get("origin") or [0.0, 0.0, 0.0]
        ang = fv.get("angles") or [0.0, 0.0, 0.0]
        bmin = fv.get("box_mins") or [-256.0, -256.0, -256.0]
        bmax = fv.get("box_maxs") or [256.0, 256.0, 256.0]
        yaw_r = math.radians(float(ang[1]))
        off_x = 0.5 * (float(bmin[0]) + float(bmax[0]))
        off_y = 0.5 * (float(bmin[1]) + float(bmax[1]))
        off_z = 0.5 * (float(bmin[2]) + float(bmax[2]))
        cy, sy = math.cos(yaw_r), math.sin(yaw_r)
        c_src = (
            float(org[0]) + off_x * cy - off_y * sy,
            float(org[1]) + off_x * sy + off_y * cy,
            float(org[2]) + off_z,
        )
        c_nat = Vector(_source_pos_to_native_m(c_src))
        half_nat = Vector((
            max(0.5, 0.5 * abs(float(bmax[1]) - float(bmin[1])) * SOURCE_METRES),
            max(0.5, 0.5 * abs(float(bmax[0]) - float(bmin[0])) * SOURCE_METRES),
            max(0.5, 0.5 * abs(float(bmax[2]) - float(bmin[2])) * SOURCE_METRES),
        ))
        # Conservative occlusion test: keep volume if camera is inside it OR center/face probes are visible.
        probes_v = (
            c_nat,
            c_nat + Vector((half_nat.x * 0.65, 0.0, 0.0)),
            c_nat - Vector((half_nat.x * 0.65, 0.0, 0.0)),
            c_nat + Vector((0.0, half_nat.y * 0.65, 0.0)),
            c_nat - Vector((0.0, half_nat.y * 0.65, 0.0)),
            c_nat + Vector((0.0, 0.0, half_nat.z * 0.65)),
        )
        cam_inside = any(
            abs(cp.x - c_nat.x) <= half_nat.x + 1.0
            and abs(cp.y - c_nat.y) <= half_nat.y + 1.0
            and abs(cp.z - c_nat.z) <= half_nat.z + 1.0
            for cp in cam_pts
        )
        if not cam_inside and not any(_point_visible(pt, margin_m=2.0) for pt in probes_v):
            continue

        bm = bmesh.new()
        bmesh.ops.create_cube(bm, size=2.0)
        me = bpy.data.meshes.new(f"DollyFogVol | {idx}")
        bm.to_mesh(me)
        bm.free()
        obj = bpy.data.objects.new(f"DollyFogVol | {fv.get('name') or idx}", me)
        obj.location = c_nat
        obj.rotation_euler = Euler((0.0, 0.0, yaw_r), "XYZ")
        obj.scale = (half_nat.x, half_nat.y, half_nat.z)
        obj.display_type = "WIRE"
        obj.visible_shadow = False
        obj.visible_diffuse = False
        obj.visible_glossy = False
        obj.visible_transmission = False
        obj.visible_camera = True
        if hasattr(obj, "visible_volume_scatter"):
            obj.visible_volume_scatter = True

        fstr = max(0.001, float(fv.get("fog_strength", 0.1) or 0.1))
        # Optical depth tau = density * span: keep local doorway/archway boxes (<=16m) vivid while
        # scaling giant 100m-250m arena/sky godray volumes inversely by span so they stay airy.
        max_half_m = max(half_nat.x, half_nat.y, half_nat.z)
        span_scale = min(1.0, 16.0 / max(16.0, max_half_m))
        dens = max(0.0055, min(0.028, 0.022 * (fstr ** 0.50))) * (span_scale ** 0.80)
        tint = fv.get("tint_color") or [1.0, 1.0, 1.0]
        tint4 = (float(tint[0]), float(tint[1]), float(tint[2]), 1.0) if fv.get("override_tint") else (1.0, 1.0, 1.0, 1.0)
        mat = bpy.data.materials.new(f"DollyFogVol | Mat_{idx}")
        mat.use_nodes = True
        nt = mat.node_tree
        nt.nodes.clear()
        m_out = nt.nodes.new("ShaderNodeOutputMaterial")
        m_out.location = (280, 0)
        grp_n = nt.nodes.new("ShaderNodeGroup")
        grp_n.node_tree = fog_grp
        grp_n.location = (0, 0)
        grp_n.inputs["Base Density"].default_value = dens
        grp_n.inputs["Tint Color"].default_value = tint4
        grp_n.inputs["Is Ellipsoid"].default_value = 1.0 if int(fv.get("shape", 0) or 0) == 1 else 0.0
        grp_n.inputs["Anisotropy"].default_value = 0.25
        nt.links.new(grp_n.outputs["Volume"], m_out.inputs["Volume"])
        obj.data.materials.append(mat)
        fog_col.objects.link(obj)
        fv_built += 1

    vl_built = 0
    if fv_built > 0 and fog_col is not None:
        for idx, vl in enumerate(vls):
            cn = str(vl.get("classname", "light_omni2")).lower()
            kind = "SPOT" if cn in {"light_barn", "light_spot"} else "POINT"
            ld = bpy.data.lights.new(f"VolLight | {cn}_{idx}", type=kind)
            col = vl.get("color") or [1.0, 0.95, 0.9]
            ld.color = (float(col[0]), float(col[1]), float(col[2]))
            lum = max(10.0, float(vl.get("lumens", 0.0) or 0.0))
            fstr = float(vl.get("fog_strength", 0.0) or 0.0)
            f_mult = max(0.12, min(14.0, 2.0 ** max(-3.1, min(3.8, fstr))))
            ld.energy = max(12.0, min(28000.0, lum * 0.68 * f_mult))
            if hasattr(ld, "diffuse_factor"):
                ld.diffuse_factor = 0.0
            if hasattr(ld, "specular_factor"):
                ld.specular_factor = 0.0
            if hasattr(ld, "transmission_factor"):
                ld.transmission_factor = 0.0
            if hasattr(ld, "volume_factor"):
                ld.volume_factor = 1.0
            if hasattr(ld, "shadow_soft_size"):
                # Non-zero radius eliminates 1/r^2 volumetric point-singularity fireflies in Cycles.
                ld.shadow_soft_size = 0.65
            if hasattr(ld, "use_shadow"):
                ld.use_shadow = False
            if kind == "SPOT":
                ld.spot_size = math.radians(max(45.0, min(150.0, float(vl.get("outer_angle", 105.0) or 105.0))))
                ld.spot_blend = 0.70
            rng_m = max(4.0, float(vl.get("range_u", 512.0) or 512.0) * SOURCE_METRES)
            if hasattr(ld, "use_custom_distance"):
                ld.use_custom_distance = True
                ld.cutoff_distance = min(55.0, rng_m * 1.25)
            lo = bpy.data.objects.new(f"VolLight | {cn}_{idx}", ld)
            # Cycles uses Object ray visibility (not Light.diffuse_factor) so isolate VolLight
            # strictly to Volume Scatter rays for 1:1 EEVEE <-> Cycles parity.
            lo.visible_camera = False
            lo.visible_diffuse = False
            lo.visible_glossy = False
            lo.visible_transmission = False
            if hasattr(lo, "visible_volume_scatter"):
                lo.visible_volume_scatter = True
            ang = vl.get("angles") or [0.0, 0.0, 0.0]
            lo.matrix_world = _camera_matrix_native(
                vl.get("origin") or [0.0, 0.0, 0.0],
                float(ang[0]),
                float(ang[1]),
                float(ang[2]),
            )
            fog_col.objects.link(lo)
            vl_built += 1

    glow_built = 0
    if glow_col is not None and cam_obj is not None:
        for idx, gs in enumerate(glows):
            org = gs.get("origin") or [0.0, 0.0, 0.0]
            p_nat = Vector(_source_pos_to_native_m(org))
            is_beam = bool(gs.get("is_beam", False))
            # Occlusion check against map walls/buildings (test bulb origin and lower beam midpoint).
            if not _point_visible(p_nat, margin_m=1.5) and not (
                is_beam and _point_visible(p_nat + Vector((0.0, 0.0, -2.0)), margin_m=1.5)
            ):
                continue

            bm = bmesh.new()
            bmesh.ops.create_grid(bm, x_segments=1, y_segments=1, size=1.0)
            uv_l = bm.loops.layers.uv.new("UVMap")
            for face in bm.faces:
                for loop in face.loops:
                    loop[uv_l].uv = ((loop.vert.co.x + 1.0) * 0.5, (loop.vert.co.y + 1.0) * 0.5)
            me = bpy.data.meshes.new(f"DollyGlow | {idx}")
            bm.to_mesh(me)
            bm.free()
            go = bpy.data.objects.new(f"DollyGlow | {gs.get('effect') or idx}", me)
            go.location = p_nat + (Vector((0.0, 0.0, -4.2)) if is_beam else Vector((0.0, 0.0, 0.0)))
            go.scale = (2.3, 4.8, 1.0) if is_beam else (2.8, 2.8, 1.0)
            go.visible_camera = True
            go.visible_shadow = False
            go.visible_diffuse = False
            go.visible_glossy = False
            go.visible_transmission = False
            if hasattr(go, "visible_volume_scatter"):
                go.visible_volume_scatter = False
            tr = go.constraints.new("TRACK_TO")
            tr.target = cam_obj
            tr.track_axis = "TRACK_Z"
            tr.up_axis = "UP_Y"

            raw_t = gs.get("tint_color") or [0.6, 0.7, 0.9]
            mx = max(max(float(c) for c in raw_t[:3]), 0.05)
            col_lin = tuple(_srgb_to_linear(min(1.0, float(c) / mx * 0.96 + 0.02)) for c in raw_t[:3])
            mat = bpy.data.materials.new(f"DollyGlow | Mat_{idx}")
            mat.use_nodes = True
            if hasattr(mat, "surface_render_method"):
                try:
                    # BLENDED is required in EEVEE 4.2-5.3 for smooth additive Transparent+Emission sprites.
                    mat.surface_render_method = "BLENDED"
                except Exception:
                    pass
            if hasattr(mat, "use_transparency_overlap"):
                try:
                    mat.use_transparency_overlap = False
                except Exception:
                    pass
            nt = mat.node_tree
            nt.nodes.clear()
            m_out = nt.nodes.new("ShaderNodeOutputMaterial")
            m_out.location = (280, 0)
            grp_n = nt.nodes.new("ShaderNodeGroup")
            grp_n.node_tree = glow_grp
            grp_n.location = (0, 0)
            grp_n.inputs["Glow Color"].default_value = (col_lin[0], col_lin[1], col_lin[2], 1.0)
            grp_n.inputs["Strength"].default_value = 0.30 if is_beam else 0.36
            grp_n.inputs["Is Beam"].default_value = 1.0 if is_beam else 0.0
            nt.links.new(grp_n.outputs["Shader"], m_out.inputs["Surface"])
            go.data.materials.append(mat)
            glow_col.objects.link(go)
            glow_built += 1

    return {
        "vol_fog_volumes": fv_built,
        "vol_lights": vl_built,
        "light_glow_sprites": glow_built,
    }


def _srgb_to_linear(c: float) -> float:
    c = max(0.0, min(1.0, float(c)))
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def _build_vtex_png_index(world_dir: Path | None, map_texture_max_size: int = 0) -> dict[str, Path]:
    """Index all extracted map PNGs under ``world_dir`` by stem, preferring 1K cache copies."""
    if world_dir is None or not world_dir.is_dir():
        return {}
    index: dict[str, Path] = {}
    # Load base PNGs (e.g. world_dir/maps/dl_midtown/*.png) first, checking only paths relative to world_dir.
    for p in world_dir.rglob("*.png"):
        try:
            rel_parts = p.relative_to(world_dir).parts
        except ValueError:
            rel_parts = p.parts
        if (
            not any(part.startswith("_texcache_") for part in rel_parts)
            and not any(part.casefold() == "lightmaps" for part in rel_parts)
        ):
            index.setdefault(p.stem.casefold(), p)
    # Override with pre-resized 1K cache PNGs when available.
    if map_texture_max_size > 0:
        cache_dir = world_dir / f"_texcache_{map_texture_max_size}"
        if cache_dir.is_dir():
            for p in cache_dir.rglob("*.png"):
                index[p.stem.casefold()] = p
    return index


def _find_vtex_png(
    world_dir: Path | None,
    vtex_path: str,
    map_texture_max_size: int = 0,
    vtex_index: dict[str, Path] | None = None,
) -> Path | None:
    if not vtex_path or "default_" in vtex_path.casefold():
        return None
    stem = Path(vtex_path).stem.casefold()
    if vtex_index is not None:
        return vtex_index.get(stem)
    if world_dir is None:
        return None
    fname = Path(vtex_path).stem + ".png"
    if map_texture_max_size > 0:
        cached = world_dir / f"_texcache_{map_texture_max_size}" / fname
        if cached.is_file():
            return cached
    cand = world_dir / fname
    return cand if cand.is_file() else None


def _upgrade_source2_materials(
    objects,
    *,
    pack_images: bool = False,
    world_dir: Path | None = None,
    map_texture_max_size: int = 0,
) -> dict:
    """Clean-room Source 2 -> Cycles/EEVEE material upgrade using glTF extras.vmat."""
    import bpy

    visited = set()
    decal_mats = set()
    vtex_index = _build_vtex_png_index(world_dir, map_texture_max_size)
    stats = {"blend_wired": 0, "parallax_wired": 0, "overlay_wired": 0, "tint_wired": 0}

    # Pre-scan all meshes so we know the EXACT COLOR_1 blend-weight attribute name for each material.
    # Source 2 environment_blend.vfx stores blend weights in _TEXCOORD_4 (exported as COLOR_1),
    # NEVER in COLOR_0 (which is vertex tint = white [1,1,1] on most building walls!).
    mat_blend_attr: dict[int, str] = {}
    for obj in objects:
        if obj.type != "MESH" or not obj.data:
            continue
        col_attrs = getattr(obj.data, "color_attributes", None)
        if not col_attrs:
            continue
        b_idx = obj.data.get("dolly_blend_weights_col") if hasattr(obj.data, "get") else None
        if b_idx is None:
            b_idx = 1 if len(col_attrs) >= 2 else None
        if b_idx is not None and 0 < int(b_idx) < len(col_attrs):
            attr_name = col_attrs[int(b_idx)].name
            for slot in obj.material_slots:
                if slot.material is not None:
                    mat_blend_attr.setdefault(slot.material.as_pointer(), attr_name)

    packed_alpha_cache: dict[int, bool] = {}
    for obj in objects:
        if obj.type != "MESH" or not obj.data:
            continue
        for slot in obj.material_slots:
            mat = slot.material
            if mat is None or mat.as_pointer() in visited:
                continue
            visited.add(mat.as_pointer())
            if not mat.use_nodes or not mat.node_tree:
                continue
            nt = mat.node_tree
            vmat = mat.get("vmat") if hasattr(mat, "get") else None
            shader_name = ""
            int_params = {}
            float_params = {}
            vec_params = {}
            tex_params = {}
            if isinstance(vmat, dict) or hasattr(vmat, "to_dict"):
                vd = vmat.to_dict() if hasattr(vmat, "to_dict") else dict(vmat)
                shader_name = str(vd.get("ShaderName", "")).casefold()
                if isinstance(vd.get("IntParams"), dict):
                    int_params = vd["IntParams"]
                if isinstance(vd.get("FloatParams"), dict):
                    float_params = vd["FloatParams"]
                if isinstance(vd.get("VectorParams"), dict):
                    vec_params = vd["VectorParams"]
                if isinstance(vd.get("TextureParams"), dict):
                    tex_params = vd["TextureParams"]

            mat_low = mat.name.casefold()
            is_blend = "environment_blend" in shader_name
            is_parallax = "parallax" in shader_name
            is_simple = "environment_simple" in shader_name
            is_overlay = ("overlay" in shader_name) or ("decal" in shader_name) or ("_overlay" in mat_low)
            is_translucent = bool(int_params.get("F_TRANSLUCENT"))
            has_vmat = bool(shader_name or int_params or float_params or vec_params or tex_params)
            # In Source 2 Midtown, genuinely transparent glass explicitly sets F_TRANSLUCENT or F_GLASS.
            # Non-translucent "glass" materials (vehicle windshields, newspaper boxes, emissive lamp globes,
            # flat opaque window panes) stay 100% opaque with glossy clearcoat reflections.
            is_glass = (
                is_translucent or bool(int_params.get("F_GLASS"))
                if has_vmat
                else ("glass" in mat_low)
            )
            is_opaque_glass = ("glass" in mat_low) and not is_glass and not is_parallax
            is_emissive_lamp_glass = is_opaque_glass and bool(int_params.get("F_SELF_ILLUM"))
            is_alpha_cut = bool(int_params.get("F_ALPHA_TEST")) or any(
                tok in mat_low for tok in ("foliage", "leaf", "leaves", "vine", "ivy", "fence", "chainlink", "grate")
            )

            bsdf = next((n for n in nt.nodes if n.type == "BSDF_PRINCIPLED"), None)
            base_tex = None
            base_socket = None
            if bsdf is not None:
                bc = bsdf.inputs.get("Base Color")
                if bc is not None and bc.is_linked:
                    base_socket = bc.links[0].from_socket
                    src_node = bc.links[0].from_node
                    if src_node.type == "TEX_IMAGE":
                        base_tex = src_node

            # Collect all image nodes feeding Base Color or Emission Color so albedo filenames like
            # wood_rough_01_color or metal_trim_color are NEVER wrongly forced to Non-Color!
            color_tex_ptrs: set[int] = set()
            if bsdf is not None:
                for col_sock_name in ("Base Color", "Emission Color"):
                    cs_in = bsdf.inputs.get(col_sock_name)
                    if cs_in is not None and cs_in.is_linked:
                        stk = [cs_in.links[0].from_node]
                        seen_c: set[int] = set()
                        while stk:
                            cur = stk.pop()
                            if cur.as_pointer() in seen_c:
                                continue
                            seen_c.add(cur.as_pointer())
                            if cur.type == "TEX_IMAGE":
                                color_tex_ptrs.add(cur.as_pointer())
                            elif cur.type in {"MIX", "MIX_RGB", "HUE_SAT", "BRIGHTCONTRAST", "GAMMA"}:
                                for cin in cur.inputs:
                                    if cin.type == "RGBA" and cin.is_linked:
                                        stk.append(cin.links[0].from_node)

            for node in nt.nodes:
                if node.type == "TEX_IMAGE" and node.image is not None:
                    img_low = node.image.name.casefold()
                    is_color_slot = (
                        node.as_pointer() in color_tex_ptrs
                        or node.label in {"BASE COLOR", "EMISSIVE"}
                        or any(ct in img_low for ct in ("_color", "albedo", "diffuse"))
                    )
                    if not is_color_slot and any(
                        tok in img_low for tok in ("normal", "_nrm", "_orm", "rough", "metal", "ao", "mask", "disp")
                    ):
                        try:
                            node.image.colorspace_settings.name = "Non-Color"
                        except TypeError:
                            pass
                    if pack_images and not node.image.packed_file:
                        try:
                            node.image.pack()
                        except Exception:
                            pass

            if bsdf is not None:
                bc = bsdf.inputs.get("Base Color")

                # 0b. Source 2 F_LAYER{N}_BIPLANAR world-space Box projection (prevents UV striping on
                #     curved brick archways & tunnels like brick_wall_indus_03e_blend!).
                _biplanar_coords: dict[int, object] = {}

                def _apply_biplanar_if_enabled(tex_node, layer_idx: int) -> None:
                    if tex_node is None or not int_params.get(f"F_LAYER{layer_idx}_BIPLANAR"):
                        return
                    if tex_node.image is not None and tex_node.image.size[0] <= 2 and tex_node.image.size[1] <= 2:
                        return
                    coord_sock = _biplanar_coords.get(layer_idx)
                    if coord_sock is None:
                        geom_bp = nt.nodes.new("ShaderNodeNewGeometry")
                        geom_bp.location = (-1160, 260 - layer_idx * 160)
                        sc_vec = vec_params.get(f"g_vTexCoordScale{layer_idx}")
                        sx = float(sc_vec[0]) if isinstance(sc_vec, (list, tuple)) and len(sc_vec) >= 1 and abs(float(sc_vec[0])) > 1e-4 else 1.0
                        sy = float(sc_vec[1]) if isinstance(sc_vec, (list, tuple)) and len(sc_vec) >= 2 and abs(float(sc_vec[1])) > 1e-4 else sx
                        # Source 2 standard architectural biplanar tile = 128 Hammer units = 3.2512 metres.
                        inv_tile = 1.0 / (128.0 * SOURCE_METRES)
                        mul_bp = nt.nodes.new("ShaderNodeVectorMath")
                        mul_bp.operation = "MULTIPLY"
                        mul_bp.inputs[1].default_value = (sx * inv_tile, sx * inv_tile, sy * inv_tile)
                        mul_bp.location = (-960, 260 - layer_idx * 160)
                        nt.links.new(geom_bp.outputs["Position"], mul_bp.inputs[0])
                        coord_sock = mul_bp.outputs["Vector"]
                        _biplanar_coords[layer_idx] = coord_sock
                    tex_node.projection = "BOX"
                    tex_node.projection_blend = 0.20
                    nt.links.new(coord_sock, tex_node.inputs["Vector"])

                if int_params.get("F_LAYER1_BIPLANAR"):
                    for n_l1 in nt.nodes:
                        if n_l1.type == "TEX_IMAGE" and n_l1.image is not None and not n_l1.inputs["Vector"].is_linked:
                            _apply_biplanar_if_enabled(n_l1, 1)

                # 1. Clean-room environment_blend.vfx (Layer 1 + Layer 2 + Layer 3) using verified
                #    COLOR_1 blend weights (Source 2 _TEXCOORD_4), NEVER COLOR_0 (vertex tint)!
                #    Missing COLOR_1 evaluates to (0,0,0) in Blender, keeping 100% Layer 1 + instance tint.
                blend_attr_name = mat_blend_attr.get(mat.as_pointer())
                if is_blend and bc is not None and base_socket is not None and world_dir is not None and blend_attr_name:
                    c1_path = str(tex_params.get("g_tColor1") or "")
                    c1_stem = Path(c1_path).stem.casefold()
                    vcol_node = None
                    sep_vc_node = None

                    def _get_blend_channels():
                        nonlocal vcol_node, sep_vc_node
                        if sep_vc_node is None:
                            vcol_node = nt.nodes.new("ShaderNodeAttribute")
                            vcol_node.attribute_name = blend_attr_name
                            vcol_node.location = (-780, 480)
                            sep_vc_node = nt.nodes.new("ShaderNodeSeparateColor")
                            sep_vc_node.location = (-580, 480)
                            nt.links.new(vcol_node.outputs["Color"], sep_vc_node.inputs["Color"])
                        return sep_vc_node

                    def _apply_layer_grade(col_sock, layer_idx: int, y_off: int):
                        """Apply Source 2 layer-specific ACSB (sat/val) + g_vColorTintN (linear)."""
                        out_s = col_sock
                        acsb_n = vec_params.get(f"g_vAlbedoContrastSaturationBrightness{layer_idx}")
                        if isinstance(acsb_n, (list, tuple)) and len(acsb_n) >= 3:
                            sat_n = max(0.0, min(2.0, float(acsb_n[1])))
                            bri_n = max(0.15, min(2.0, float(acsb_n[2])))
                            if abs(sat_n - 1.0) > 0.03 or abs(bri_n - 1.0) > 0.03:
                                hsv_n = nt.nodes.new("ShaderNodeHueSaturation")
                                hsv_n.inputs["Saturation"].default_value = sat_n
                                hsv_n.inputs["Value"].default_value = bri_n
                                hsv_n.location = (-360, y_off)
                                nt.links.new(out_s, hsv_n.inputs["Color"])
                                out_s = hsv_n.outputs["Color"]
                        tint_n = vec_params.get(f"g_vColorTint{layer_idx}")
                        if isinstance(tint_n, (list, tuple)) and len(tint_n) >= 3:
                            tr, tg, tb = float(tint_n[0]), float(tint_n[1]), float(tint_n[2])
                            if max(tr, tg, tb) > 0.02 and min(tr, tg, tb) < 0.98 and max(tr, tg, tb) <= 1.01:
                                mul_n = nt.nodes.new("ShaderNodeMix")
                                mul_n.data_type = "RGBA"
                                mul_n.blend_type = "MULTIPLY"
                                mul_n.inputs[0].default_value = 1.0
                                mul_n.inputs[7].default_value = (
                                    _srgb_to_linear(tr), _srgb_to_linear(tg), _srgb_to_linear(tb), 1.0
                                )
                                mul_n.location = (-220, y_off)
                                nt.links.new(out_s, mul_n.inputs[6])
                                out_s = mul_n.outputs[2]
                        return out_s

                    def _blend_factor_with_reveal(vcol_chan_sock, reveal_key: str, y_off: int):
                        """Modulate clamped COLOR_1 blend weight by Source 2 g_tRevealMask height map."""
                        cl_node = nt.nodes.new("ShaderNodeClamp")
                        cl_node.location = (-360, y_off)
                        nt.links.new(vcol_chan_sock, cl_node.inputs["Value"])
                        fac_sock = cl_node.outputs["Result"]
                        rev_png = _find_vtex_png(
                            world_dir, str(tex_params.get(reveal_key) or ""), map_texture_max_size, vtex_index
                        )
                        if rev_png is not None:
                            try:
                                r_img = bpy.data.images.load(str(rev_png), check_existing=True)
                                try:
                                    r_img.colorspace_settings.name = "Non-Color"
                                except TypeError:
                                    pass
                                r_tex = nt.nodes.new("ShaderNodeTexImage")
                                r_tex.image = r_img
                                r_tex.location = (-560, y_off + 140)
                                _apply_biplanar_if_enabled(r_tex, 2 if reveal_key.endswith("2") else 3)
                                # lo = (1 - reveal) * 0.65, hi = lo + 0.35 -> MapRange(vcol, lo, hi, 0, 1, clamp=True)
                                # Guarantees vcol==0 -> 0 and vcol==1 -> 1 while snapping transitions to mortar/cobble edges.
                                lo_ma = nt.nodes.new("ShaderNodeMath")
                                lo_ma.operation = "MULTIPLY_ADD"
                                lo_ma.inputs[1].default_value = -0.65
                                lo_ma.inputs[2].default_value = 0.65
                                lo_ma.location = (-360, y_off + 140)
                                nt.links.new(r_tex.outputs["Color"], lo_ma.inputs[0])
                                hi_add = nt.nodes.new("ShaderNodeMath")
                                hi_add.operation = "ADD"
                                hi_add.inputs[1].default_value = 0.35
                                hi_add.location = (-220, y_off + 140)
                                nt.links.new(lo_ma.outputs[0], hi_add.inputs[0])
                                hb_mr = nt.nodes.new("ShaderNodeMapRange")
                                hb_mr.clamp = True
                                hb_mr.location = (-220, y_off)
                                nt.links.new(fac_sock, hb_mr.inputs["Value"])
                                nt.links.new(lo_ma.outputs[0], hb_mr.inputs["From Min"])
                                nt.links.new(hi_add.outputs[0], hb_mr.inputs["From Max"])
                                fac_sock = hb_mr.outputs["Result"]
                            except Exception:
                                pass
                        return fac_sock

                    c2_path = str(tex_params.get("g_tColor2") or "")
                    c2_png = _find_vtex_png(world_dir, c2_path, map_texture_max_size, vtex_index)
                    c2_differs_grade = (
                        vec_params.get("g_vAlbedoContrastSaturationBrightness2")
                        != vec_params.get("g_vAlbedoContrastSaturationBrightness1")
                        or vec_params.get("g_vColorTint2") is not None
                    )
                    fac2_sock = None
                    if c2_png is not None and (Path(c2_path).stem.casefold() != c1_stem or c2_differs_grade):
                        try:
                            c2_img = bpy.data.images.load(str(c2_png), check_existing=True)
                            tex2 = nt.nodes.new("ShaderNodeTexImage")
                            tex2.image = c2_img
                            tex2.location = (-560, 260)
                            _apply_biplanar_if_enabled(tex2, 2)
                            sep_vc = _get_blend_channels()
                            fac2 = _blend_factor_with_reveal(sep_vc.outputs["Red"], "g_tRevealMask2", 480)
                            fac2_sock = fac2
                            c2_graded = _apply_layer_grade(tex2.outputs["Color"], 2, 260)
                            mix_blend = nt.nodes.new("ShaderNodeMix")
                            mix_blend.data_type = "RGBA"
                            mix_blend.location = (-120, 220)
                            nt.links.new(fac2, mix_blend.inputs[0])
                            nt.links.new(base_socket, mix_blend.inputs[6])
                            nt.links.new(c2_graded, mix_blend.inputs[7])
                            nt.links.new(mix_blend.outputs[2], bc)
                            base_socket = mix_blend.outputs[2]
                            stats["blend_wired"] += 1
                        except Exception:
                            pass

                    # Blend Layer 2 normal map into BSDF Normal when distinct from Layer 1 normal.
                    if fac2_sock is not None:
                        n1_stem = Path(str(tex_params.get("g_tNormalRoughness1") or "")).stem.casefold()
                        n2_path = str(tex_params.get("g_tNormalRoughness2") or "")
                        n2_png = _find_vtex_png(world_dir, n2_path, map_texture_max_size, vtex_index)
                        nrm_in = bsdf.inputs.get("Normal")
                        if (
                            n2_png is not None
                            and Path(n2_path).stem.casefold() != n1_stem
                            and nrm_in is not None
                            and nrm_in.is_linked
                        ):
                            try:
                                n2_img = bpy.data.images.load(str(n2_png), check_existing=True)
                                try:
                                    n2_img.colorspace_settings.name = "Non-Color"
                                except TypeError:
                                    pass
                                n2_tex = nt.nodes.new("ShaderNodeTexImage")
                                n2_tex.image = n2_img
                                n2_tex.location = (-560, -240)
                                _apply_biplanar_if_enabled(n2_tex, 2)
                                n2_map = nt.nodes.new("ShaderNodeNormalMap")
                                n2_map.location = (-320, -240)
                                nt.links.new(n2_tex.outputs["Color"], n2_map.inputs["Color"])
                                n_mix = nt.nodes.new("ShaderNodeMix")
                                n_mix.data_type = "VECTOR"
                                n_mix.location = (-120, -240)
                                nt.links.new(fac2_sock, n_mix.inputs["Factor"])
                                nt.links.new(nrm_in.links[0].from_socket, n_mix.inputs["A"])
                                nt.links.new(n2_map.outputs["Normal"], n_mix.inputs["B"])
                                nt.links.new(n_mix.outputs["Result"], nrm_in)
                            except Exception:
                                pass

                    c3_path = str(tex_params.get("g_tColor3") or "")
                    c3_png = _find_vtex_png(world_dir, c3_path, map_texture_max_size, vtex_index)
                    c3_differs_grade = (
                        vec_params.get("g_vAlbedoContrastSaturationBrightness3") is not None
                        or vec_params.get("g_vColorTint3") is not None
                    )
                    if c3_png is not None and (
                        Path(c3_path).stem.casefold() not in {c1_stem, Path(c2_path).stem.casefold()}
                        or c3_differs_grade
                    ):
                        try:
                            c3_img = bpy.data.images.load(str(c3_png), check_existing=True)
                            tex3 = nt.nodes.new("ShaderNodeTexImage")
                            tex3.image = c3_img
                            tex3.location = (-560, 40)
                            _apply_biplanar_if_enabled(tex3, 3)
                            sep_vc3 = _get_blend_channels()
                            fac3 = _blend_factor_with_reveal(sep_vc3.outputs["Green"], "g_tRevealMask3", 340)
                            c3_graded = _apply_layer_grade(tex3.outputs["Color"], 3, 40)
                            mix3 = nt.nodes.new("ShaderNodeMix")
                            mix3.data_type = "RGBA"
                            mix3.location = (-20, 220)
                            nt.links.new(fac3, mix3.inputs[0])
                            nt.links.new(base_socket, mix3.inputs[6])
                            nt.links.new(c3_graded, mix3.inputs[7])
                            nt.links.new(mix3.outputs[2], bc)
                            base_socket = mix3.outputs[2]
                        except Exception:
                            pass

                    # 1b. Source 2 F_UV_OVERLAY (g_tColorOverlay masked by COLOR_1.Blue / UV1, 253 mats).
                    if bool(int_params.get("F_UV_OVERLAY")) and bc is not None and base_socket is not None:
                        uv_ov_png = _find_vtex_png(
                            world_dir, str(tex_params.get("g_tColorOverlay") or ""), map_texture_max_size, vtex_index
                        )
                        if uv_ov_png is not None:
                            try:
                                uvo_img = bpy.data.images.load(str(uv_ov_png), check_existing=True)
                                uvo_tex = nt.nodes.new("ShaderNodeTexImage")
                                uvo_tex.image = uvo_img
                                uvo_tex.location = (-560, -40)
                                if bool(int_params.get("g_bUseSecondaryUvForOverlay")) and len(obj.data.uv_layers) >= 2:
                                    uvo_uv = nt.nodes.new("ShaderNodeUVMap")
                                    uvo_uv.uv_map = obj.data.uv_layers[1].name
                                    uvo_uv.location = (-780, -40)
                                    nt.links.new(uvo_uv.outputs["UV"], uvo_tex.inputs["Vector"])
                                sep_ov = _get_blend_channels()
                                ov_str = float(float_params.get("g_flOverlayStrength1") or 0.45)
                                ov_str = max(0.0, min(1.0, ov_str))
                                ov_mul = nt.nodes.new("ShaderNodeMath")
                                ov_mul.operation = "MULTIPLY"
                                ov_mul.use_clamp = True
                                ov_mul.inputs[1].default_value = ov_str
                                ov_mul.location = (-340, -40)
                                nt.links.new(sep_ov.outputs["Blue"], ov_mul.inputs[0])
                                ov_mix = nt.nodes.new("ShaderNodeMix")
                                ov_mix.data_type = "RGBA"
                                ov_mix.blend_type = "OVERLAY"
                                ov_mix.location = (-20, 140)
                                nt.links.new(ov_mul.outputs[0], ov_mix.inputs[0])
                                nt.links.new(base_socket, ov_mix.inputs[6])
                                nt.links.new(uvo_tex.outputs["Color"], ov_mix.inputs[7])
                                nt.links.new(ov_mix.outputs[2], bc)
                                base_socket = ov_mix.outputs[2]
                            except Exception:
                                pass

                # 1c. Source 2 F_WORLD_OVERLAY (world-space box-projected grime/weathering, 822 mats).
                if (
                    bool(int_params.get("F_WORLD_OVERLAY"))
                    and bc is not None
                    and base_socket is not None
                    and world_dir is not None
                    and not is_parallax
                ):
                    wov_png = _find_vtex_png(
                        world_dir, str(tex_params.get("g_tColorWorldOverlay") or ""), map_texture_max_size, vtex_index
                    )
                    if wov_png is not None:
                        try:
                            wov_img = bpy.data.images.load(str(wov_png), check_existing=True)
                            wov_tiling_u = float(float_params.get("g_flWorldOverlayTiling") or 720.0)
                            wov_inv_m = 1.0 / max(1.0, wov_tiling_u * SOURCE_METRES)
                            wov_str = float(float_params.get("g_flWorldOverlayStrength1") or 0.55)
                            wov_str = max(0.0, min(1.0, wov_str)) * 0.55
                            if wov_str > 0.02:
                                w_geom = nt.nodes.new("ShaderNodeNewGeometry")
                                w_geom.location = (-780, -340)
                                w_sc = nt.nodes.new("ShaderNodeVectorMath")
                                w_sc.operation = "SCALE"
                                w_sc.inputs[3].default_value = wov_inv_m
                                w_sc.location = (-600, -340)
                                nt.links.new(w_geom.outputs["Position"], w_sc.inputs[0])
                                w_tex = nt.nodes.new("ShaderNodeTexImage")
                                w_tex.image = wov_img
                                w_tex.projection = "BOX"
                                w_tex.projection_blend = 0.25
                                w_tex.location = (-400, -340)
                                nt.links.new(w_sc.outputs["Vector"], w_tex.inputs["Vector"])
                                w_mix = nt.nodes.new("ShaderNodeMix")
                                w_mix.data_type = "RGBA"
                                w_mix.blend_type = "OVERLAY"
                                w_mix.inputs[0].default_value = wov_str
                                w_mix.location = (-120, 120)
                                nt.links.new(base_socket, w_mix.inputs[6])
                                nt.links.new(w_tex.outputs["Color"], w_mix.inputs[7])
                                nt.links.new(w_mix.outputs[2], bc)
                                base_socket = w_mix.outputs[2]
                        except Exception:
                            pass

                # 2. Clean-room 3-layer environment_parallax_layered.vfx interior windows:
                #    Layer 3 (back) -> Layer 2 (mid via g_tMask2) -> Layer 1 (frosted glass via g_tMask).
                #    Emissive mask lives in g_tColor2.Alpha & g_tColor3.Alpha (0.0 on _unlit, >0 on lit!).
                if is_parallax and bc is not None:
                    is_window_off = ("_off" in mat_low) or ("backdrop" in mat_low)
                    c2_png = _find_vtex_png(
                        world_dir, str(tex_params.get("g_tColor2") or ""), map_texture_max_size, vtex_index
                    )
                    c3_png = _find_vtex_png(
                        world_dir, str(tex_params.get("g_tColor3") or ""), map_texture_max_size, vtex_index
                    )
                    mask1_png = _find_vtex_png(
                        world_dir, str(tex_params.get("g_tMask") or ""), map_texture_max_size, vtex_index
                    )
                    mask2_png = _find_vtex_png(
                        world_dir, str(tex_params.get("g_tMask2") or ""), map_texture_max_size, vtex_index
                    )

                    def _make_tint_em(tex_node, level: float, tint_vec, y_loc: int):
                        if level <= 0.005:
                            return None
                        # Emission = tex.Color * tex.Alpha * linear(tint) * level
                        tr, tg, tb = 1.0, 1.0, 1.0
                        if isinstance(tint_vec, (list, tuple)) and len(tint_vec) >= 3:
                            tr, tg, tb = float(tint_vec[0]), float(tint_vec[1]), float(tint_vec[2])
                        lin_t = (_srgb_to_linear(tr) * level, _srgb_to_linear(tg) * level, _srgb_to_linear(tb) * level)
                        m_a = nt.nodes.new("ShaderNodeVectorMath")
                        m_a.operation = "SCALE"
                        m_a.location = (-360, y_loc)
                        nt.links.new(tex_node.outputs["Color"], m_a.inputs[0])
                        nt.links.new(tex_node.outputs["Alpha"], m_a.inputs[3])
                        m_t = nt.nodes.new("ShaderNodeVectorMath")
                        m_t.operation = "MULTIPLY"
                        m_t.inputs[1].default_value = lin_t
                        m_t.location = (-200, y_loc)
                        nt.links.new(m_a.outputs["Vector"], m_t.inputs[0])
                        return m_t.outputs["Vector"]

                    uv1_node = None
                    if len(obj.data.uv_layers) >= 2:
                        uv1_node = nt.nodes.new("ShaderNodeUVMap")
                        uv1_node.uv_map = obj.data.uv_layers[1].name
                        uv1_node.location = (-820, -140)

                    l2_tex = None
                    l3_tex = None
                    if c2_png is not None and not is_window_off:
                        try:
                            l2_tex = nt.nodes.new("ShaderNodeTexImage")
                            l2_tex.image = bpy.data.images.load(str(c2_png), check_existing=True)
                            l2_tex.location = (-580, -80)
                            if bool(int_params.get("g_bLayer2UseSecondaryUV")) and uv1_node is not None:
                                nt.links.new(uv1_node.outputs["UV"], l2_tex.inputs["Vector"])
                        except Exception:
                            l2_tex = None
                    if c3_png is not None and not is_window_off:
                        try:
                            l3_tex = nt.nodes.new("ShaderNodeTexImage")
                            l3_tex.image = bpy.data.images.load(str(c3_png), check_existing=True)
                            l3_tex.location = (-580, -340)
                            if bool(int_params.get("g_bLayer3UseSecondaryUV")) and uv1_node is not None:
                                nt.links.new(uv1_node.outputs["UV"], l3_tex.inputs["Vector"])
                        except Exception:
                            l3_tex = None

                    em_lvl2 = float(float_params.get("g_flEmissiveLevel2") or 0.0)
                    em_lvl3 = float(float_params.get("g_flEmissiveLevel3") or 0.0)
                    # Honor authored zero self-illum masks (e.g. glass_shop_01_unlit has TextureSelfIllumMask2=[0,0,0,0]).
                    m2_const = vec_params.get("TextureSelfIllumMask2")
                    if isinstance(m2_const, (list, tuple)) and len(m2_const) >= 3 and max(float(v) for v in m2_const[:3]) < 0.01:
                        em_lvl2 = 0.0
                    m3_const = vec_params.get("TextureLayer3SelfIllumMask")
                    if isinstance(m3_const, (list, tuple)) and len(m3_const) >= 3 and max(float(v) for v in m3_const[:3]) < 0.01:
                        em_lvl3 = 0.0
                    l2_em = _make_tint_em(l2_tex, em_lvl2, vec_params.get("g_vEmissiveTint2"), -160) if l2_tex else None
                    l3_em = _make_tint_em(l3_tex, em_lvl3, vec_params.get("g_vEmissiveTint3"), -400) if l3_tex else None

                    # Composite Layer 2 over Layer 3 via g_tMask2 (fallback 0.5 if mask2 absent).
                    m2_sock = None
                    if mask2_png is not None and l2_tex is not None and l3_tex is not None:
                        try:
                            m2_img = bpy.data.images.load(str(mask2_png), check_existing=True)
                            try:
                                m2_img.colorspace_settings.name = "Non-Color"
                            except TypeError:
                                pass
                            m2_tex = nt.nodes.new("ShaderNodeTexImage")
                            m2_tex.image = m2_img
                            m2_tex.location = (-580, -560)
                            if bool(int_params.get("g_bLayer2UseSecondaryUV")) and uv1_node is not None:
                                nt.links.new(uv1_node.outputs["UV"], m2_tex.inputs["Vector"])
                            m2_sock = m2_tex.outputs["Color"]
                        except Exception:
                            m2_sock = None

                    int_col_sock = None
                    if l2_tex is not None and l3_tex is not None:
                        m_int = nt.nodes.new("ShaderNodeMix")
                        m_int.data_type = "RGBA"
                        m_int.inputs[0].default_value = 0.65
                        m_int.location = (-40, -100)
                        if m2_sock is not None:
                            nt.links.new(m2_sock, m_int.inputs[0])
                        nt.links.new(l3_tex.outputs["Color"], m_int.inputs[6])
                        nt.links.new(l2_tex.outputs["Color"], m_int.inputs[7])
                        int_col_sock = m_int.outputs[2]
                    elif l2_tex is not None:
                        int_col_sock = l2_tex.outputs["Color"]
                    elif l3_tex is not None:
                        int_col_sock = l3_tex.outputs["Color"]

                    int_em_sock = None
                    if l2_em is not None and l3_em is not None:
                        me_int = nt.nodes.new("ShaderNodeMix")
                        me_int.data_type = "RGBA"
                        me_int.inputs[0].default_value = 0.65
                        me_int.location = (-40, -280)
                        if m2_sock is not None:
                            nt.links.new(m2_sock, me_int.inputs[0])
                        nt.links.new(l3_em, me_int.inputs[6])
                        nt.links.new(l2_em, me_int.inputs[7])
                        int_em_sock = me_int.outputs[2]
                    elif l2_em is not None:
                        int_em_sock = l2_em
                    elif l3_em is not None:
                        int_em_sock = l3_em

                    # Layer 1 front frosted glass mask: g_tMask == Layer 1 opacity, (1 - g_tMask) == interior transmit!
                    m1_sock = None
                    if mask1_png is not None:
                        try:
                            m1_img = bpy.data.images.load(str(mask1_png), check_existing=True)
                            try:
                                m1_img.colorspace_settings.name = "Non-Color"
                            except TypeError:
                                pass
                            m1_tex = nt.nodes.new("ShaderNodeTexImage")
                            m1_tex.image = m1_img
                            m1_tex.location = (-580, 180)
                            m1_sock = m1_tex.outputs["Color"]
                        except Exception:
                            m1_sock = None

                    if int_col_sock is not None and base_socket is not None:
                        mix_win = nt.nodes.new("ShaderNodeMix")
                        mix_win.data_type = "RGBA"
                        mix_win.inputs[0].default_value = 0.25
                        mix_win.location = (120, 80)
                        if m1_sock is not None:
                            nt.links.new(m1_sock, mix_win.inputs[0])
                        nt.links.new(int_col_sock, mix_win.inputs[6])
                        nt.links.new(base_socket, mix_win.inputs[7])
                        nt.links.new(mix_win.outputs[2], bc)
                        base_socket = mix_win.outputs[2]

                    em_col = bsdf.inputs.get("Emission Color")
                    em_str = bsdf.inputs.get("Emission Strength")
                    if em_col is not None and em_str is not None:
                        if is_window_off or int_em_sock is None:
                            em_str.default_value = 0.0
                        else:
                            bloom_amt = float(float_params.get("g_flOverrideBloomAmount1") or 1.0)
                            # Calibrated parallax interior brightness (avoids both +28 dL blowout and -26 dL dim windows).
                            em_boost = max(0.65, min(1.35, 0.72 + (0.08 * bloom_amt if bool(int_params.get("F_OVERRIDE_BLOOM_AMOUNT")) else 0.0)))
                            if m1_sock is not None:
                                inv_m1 = nt.nodes.new("ShaderNodeMath")
                                inv_m1.operation = "SUBTRACT"
                                inv_m1.inputs[0].default_value = 1.0
                                inv_m1.use_clamp = True
                                inv_m1.location = (-40, 120)
                                nt.links.new(m1_sock, inv_m1.inputs[1])
                                em_vis = nt.nodes.new("ShaderNodeVectorMath")
                                em_vis.operation = "SCALE"
                                em_vis.location = (140, -240)
                                nt.links.new(int_em_sock, em_vis.inputs[0])
                                nt.links.new(inv_m1.outputs[0], em_vis.inputs[3])
                                nt.links.new(em_vis.outputs["Vector"], em_col)
                            else:
                                nt.links.new(int_em_sock, em_col)
                            em_str.default_value = em_boost
                    if "backdrop" not in mat_low:
                        coat = bsdf.inputs.get("Coat Weight")
                        if coat is not None:
                            coat.default_value = 0.45
                        ior = bsdf.inputs.get("IOR")
                        if ior is not None:
                            ior.default_value = 1.52
                        rough = bsdf.inputs.get("Roughness")
                        if rough is not None and not rough.is_linked:
                            rough.default_value = 0.06
                    stats["parallax_wired"] += 1

                # 3. Source 2 Albedo Contrast/Saturation/Brightness (dark wet asphalt, stone values).
                if bc is not None and base_socket is not None and not is_parallax:
                    acsb = vec_params.get("g_vAlbedoContrastSaturationBrightness1")
                    if isinstance(acsb, (list, tuple)) and len(acsb) >= 3:
                        sat_v = max(0.0, min(2.0, float(acsb[1])))
                        bri_v = max(0.15, min(2.0, float(acsb[2])))
                        if abs(sat_v - 1.0) > 0.03 or abs(bri_v - 1.0) > 0.03:
                            hsv = nt.nodes.new("ShaderNodeHueSaturation")
                            hsv.inputs["Saturation"].default_value = sat_v
                            hsv.inputs["Value"].default_value = bri_v
                            hsv.location = (-160, 260)
                            nt.links.new(base_socket, hsv.inputs["Color"])
                            nt.links.new(hsv.outputs["Color"], bc)
                            base_socket = hsv.outputs["Color"]

                # 4. Source 2 g_tAmbientOcclusion multiply on pbr.vfx props when present.
                if bc is not None and base_socket is not None and world_dir is not None and not is_parallax:
                    ao_png = _find_vtex_png(
                        world_dir, str(tex_params.get("g_tAmbientOcclusion") or ""), map_texture_max_size, vtex_index
                    )
                    if ao_png is not None:
                        try:
                            ao_img = bpy.data.images.load(str(ao_png), check_existing=True)
                            try:
                                ao_img.colorspace_settings.name = "Non-Color"
                            except TypeError:
                                pass
                            ao_tex = nt.nodes.new("ShaderNodeTexImage")
                            ao_tex.image = ao_img
                            ao_tex.location = (-360, 320)
                            ao_mul = nt.nodes.new("ShaderNodeMix")
                            ao_mul.data_type = "RGBA"
                            ao_mul.blend_type = "MULTIPLY"
                            ao_mul.inputs[0].default_value = 0.85
                            ao_mul.location = (-140, 220)
                            nt.links.new(base_socket, ao_mul.inputs[6])
                            nt.links.new(ao_tex.outputs["Color"], ao_mul.inputs[7])
                            nt.links.new(ao_mul.outputs[2], bc)
                            base_socket = ao_mul.outputs[2]
                        except Exception:
                            pass

                # 5. Apply non-white Source 2 g_vColorTint / g_vColorTint1 (masked by g_tTintMask when present!).
                if bc is not None and base_socket is not None and not is_parallax:
                    tint = vec_params.get("g_vColorTint1") or vec_params.get("g_vColorTint")
                    if isinstance(tint, (list, tuple)) and len(tint) >= 3:
                        tr, tg, tb = float(tint[0]), float(tint[1]), float(tint[2])
                        tmask_raw = str(tex_params.get("g_tTintMask1") or tex_params.get("g_tTintMask") or "")
                        tmask_png = (
                            _find_vtex_png(world_dir, tmask_raw, map_texture_max_size, vtex_index)
                            if tmask_raw and "default_" not in tmask_raw.casefold()
                            else None
                        )
                        tmask_vec = vec_params.get("TextureTintMask1") or vec_params.get("TextureTintMask")
                        tmask_disabled = (
                            bool(int_params.get("F_TINT_MASK"))
                            and tmask_png is None
                            and isinstance(tmask_vec, (list, tuple))
                            and len(tmask_vec) >= 3
                            and max(float(v) for v in tmask_vec[:3]) < 0.01
                        )
                        if (
                            not tmask_disabled
                            and max(tr, tg, tb) > 0.02
                            and min(tr, tg, tb) < 0.98
                            and max(tr, tg, tb) <= 1.01
                        ):
                            mul = nt.nodes.new("ShaderNodeMix")
                            mul.data_type = "RGBA"
                            mul.blend_type = "MULTIPLY"
                            mul.inputs[0].default_value = 1.0
                            mul.inputs[7].default_value = (
                                _srgb_to_linear(tr), _srgb_to_linear(tg), _srgb_to_linear(tb), 1.0
                            )
                            mul.location = (-100, 180)
                            if tmask_png is not None:
                                try:
                                    tm_img = bpy.data.images.load(str(tmask_png), check_existing=True)
                                    try:
                                        tm_img.colorspace_settings.name = "Non-Color"
                                    except TypeError:
                                        pass
                                    tm_tex = nt.nodes.new("ShaderNodeTexImage")
                                    tm_tex.image = tm_img
                                    tm_tex.location = (-360, 120)
                                    nt.links.new(tm_tex.outputs["Color"], mul.inputs[0])
                                except Exception:
                                    pass
                            nt.links.new(base_socket, mul.inputs[6])
                            nt.links.new(mul.outputs[2], bc)
                            base_socket = mul.outputs[2]
                            stats["tint_wired"] += 1

                # 6. Source 2 g_vLayerRoughnessContrastBrightness1, g_vLayerMetalnessContrastBrightness1,
                #    environment_simple.vfx PBR defaults, and F_CLEAR_COAT:
                #    preserve crisp gloss on bare metals, vehicles, brass, gold, chrome (Min=0.05, full rb)
                #    while keeping masonry/tarmac/wood (Min=0.24) and painted dielectric metal (Min=0.22) satin.
                is_matte_ground = any(
                    tok in mat_low
                    for tok in (
                        "asphalt", "cobble", "sidewalk", "concrete", "brick", "stone",
                        "plaster", "stucco", "dirt", "soil", "mud", "wood", "plank",
                        "snow", "pavement", "tarmac", "road", "ground", "roof",
                    )
                )
                is_painted_metal = "metal_painted" in mat_low
                rough = bsdf.inputs.get("Roughness")
                rcb = vec_params.get("g_vLayerRoughnessContrastBrightness1")
                if rough is not None and isinstance(rcb, (list, tuple)) and len(rcb) >= 2 and not is_glass and not is_parallax:
                    rc = float(rcb[0])
                    rb = float(rcb[1]) * (0.55 if (is_matte_ground or is_painted_metal) else 1.0)
                    r_min = 0.24 if is_matte_ground else (0.22 if is_painted_metal else 0.05)
                    if abs(rc - 1.0) > 0.03 or abs(rb) > 0.03:
                        if rough.is_linked:
                            r_src = rough.links[0].from_socket
                            r_ma = nt.nodes.new("ShaderNodeMath")
                            r_ma.operation = "MULTIPLY_ADD"
                            r_ma.inputs[1].default_value = rc
                            r_ma.inputs[2].default_value = 0.5 * (1.0 - rc) + rb
                            r_ma.location = (-160, -80)
                            nt.links.new(r_src, r_ma.inputs[0])
                            r_cl = nt.nodes.new("ShaderNodeClamp")
                            r_cl.inputs["Min"].default_value = r_min
                            r_cl.inputs["Max"].default_value = 0.96
                            r_cl.location = (0, -80)
                            nt.links.new(r_ma.outputs[0], r_cl.inputs["Value"])
                            nt.links.new(r_cl.outputs["Result"], rough)
                        else:
                            r_val = (float(rough.default_value) - 0.5) * rc + 0.5 + rb
                            rough.default_value = max(r_min, min(0.96, r_val))
                        stats["roughness_tuned"] = stats.get("roughness_tuned", 0) + 1

                # 6a. Source 2 environment_simple.vfx omits roughnessFactor/ORM in glTF so Blender imports
                #     1.0 flat chalk (and 0.0 Metallic on simple_metal_a despite PhysicsSurfaceProperties=metal).
                #     Restore authentic metallic/enamel/satin roughness defaults for simple_metal & painted props.
                met_in = bsdf.inputs.get("Metallic")
                coat_w = bsdf.inputs.get("Coat Weight")
                coat_r = bsdf.inputs.get("Coat Roughness")
                coat_ior = bsdf.inputs.get("Coat IOR")
                if is_simple and not is_parallax:
                    if "simple_metal" in mat_low:
                        if met_in is not None and not met_in.is_linked:
                            met_in.default_value = 0.88
                        if rough is not None and not rough.is_linked:
                            rough.default_value = 0.28
                    elif "simple_prop_painted" in mat_low:
                        if met_in is not None and not met_in.is_linked:
                            met_in.default_value = 0.12
                        if rough is not None and not rough.is_linked:
                            rough.default_value = 0.18
                        if coat_w is not None:
                            coat_w.default_value = 0.65
                        if coat_r is not None:
                            coat_r.default_value = 0.06
                        if coat_ior is not None:
                            coat_ior.default_value = 1.50
                    elif rough is not None and not rough.is_linked and float(rough.default_value) >= 0.95:
                        rough.default_value = 0.72 if "wood" in mat_low else 0.55

                # 6b. Source 2 g_vLayerMetalnessContrastBrightness1 on non-ground metallic props (e.g. vechicle_bus_metal).
                mcb = vec_params.get("g_vLayerMetalnessContrastBrightness1")
                if (
                    met_in is not None
                    and isinstance(mcb, (list, tuple))
                    and len(mcb) >= 2
                    and not is_matte_ground
                    and not is_parallax
                ):
                    mc, mb = float(mcb[0]), float(mcb[1])
                    if abs(mc - 1.0) > 0.03 or abs(mb) > 0.03:
                        if met_in.is_linked:
                            m_src = met_in.links[0].from_socket
                            m_ma = nt.nodes.new("ShaderNodeMath")
                            m_ma.operation = "MULTIPLY_ADD"
                            m_ma.inputs[1].default_value = mc
                            m_ma.inputs[2].default_value = 0.5 * (1.0 - mc) + mb
                            m_ma.use_clamp = True
                            m_ma.location = (-120, 40)
                            nt.links.new(m_src, m_ma.inputs[0])
                            nt.links.new(m_ma.outputs[0], met_in)
                        else:
                            m_val = (float(met_in.default_value) - 0.5) * mc + 0.5 + mb
                            met_in.default_value = max(0.0, min(1.0, m_val))
                        stats["metalness_tuned"] = stats.get("metalness_tuned", 0) + 1

                # 6c. Source 2 F_CLEAR_COAT (e.g. classic_car_02_remodel) + opaque glossy glass
                #     (vehicle windshields, newspaper boxes, emissive lamp globes).
                if bool(int_params.get("F_CLEAR_COAT")) and not is_parallax:
                    cc_vec = vec_params.get("TextureClearCoatRoughness1") or vec_params.get("TextureClearCoatRoughness")
                    cc_rough = (
                        max(0.03, min(0.45, float(cc_vec[0])))
                        if isinstance(cc_vec, (list, tuple)) and len(cc_vec) >= 1
                        else 0.08
                    )
                    if coat_w is not None:
                        coat_w.default_value = 1.0
                    if coat_r is not None:
                        coat_r.default_value = cc_rough
                    if coat_ior is not None:
                        coat_ior.default_value = 1.50
                    stats["clearcoat_wired"] = stats.get("clearcoat_wired", 0) + 1
                elif is_opaque_glass and any(
                    tok in mat_low for tok in ("car_", "truck_", "vehicle", "vechicle", "taxi", "bus")
                ):
                    if coat_w is not None:
                        coat_w.default_value = 1.0
                    if coat_r is not None:
                        coat_r.default_value = 0.05
                    if coat_ior is not None:
                        coat_ior.default_value = 1.50
                elif is_emissive_lamp_glass:
                    if coat_w is not None:
                        coat_w.default_value = 0.75
                    if coat_r is not None:
                        coat_r.default_value = 0.08
                elif is_opaque_glass:
                    if coat_w is not None:
                        coat_w.default_value = 1.0
                    if coat_r is not None:
                        coat_r.default_value = 0.05
                    if coat_ior is not None:
                        coat_ior.default_value = 1.50

                # 7. Exact Source 2 pbr.vfx F_SELF_ILLUM reconstruction:
                #      Emission = SelfIllumMask * mix(1, BaseColor, g_flSelfIllumAlbedoFactor1)
                #                 * SelfIllumTint * g_flSelfIllumScale1
                #    - When F_SELF_ILLUM == 1, default_mask is the authored 1.0 white full-surface mask
                #      used by Midtown neon signs (broadway_sign_generic_01) & streetlamps
                #      (broadway_lamp_illum_01, street_lamp_illum_01) unless TextureSelfIllumMask1 == 0!
                #    - When F_SELF_ILLUM == 0, default_mask / default_selfillum are suppressed cleanly.
                em_str = bsdf.inputs.get("Emission Strength")
                em_col = bsdf.inputs.get("Emission Color")
                if not is_parallax and em_str is not None and em_col is not None:
                    em_img_name = ""
                    if em_col.is_linked:
                        src_em = em_col.links[0].from_node
                        if src_em.type == "TEX_IMAGE" and src_em.image is not None:
                            em_img_name = src_em.image.name.casefold()
                    self_illum_on = bool(int_params.get("F_SELF_ILLUM"))
                    tsm_vec = vec_params.get("TextureSelfIllumMask1") or vec_params.get("TextureSelfIllumMask")
                    const_mask_zero = (
                        isinstance(tsm_vec, (list, tuple))
                        and len(tsm_vec) >= 3
                        and max(float(v) for v in tsm_vec[:3]) < 0.01
                    )
                    is_default_mask = any(
                        tok in em_img_name
                        for tok in ("default_mask", "default_selfillum", "default_tga", "default_white", "default_color")
                    )
                    if self_illum_on:
                        raw_scale = float_params.get("g_flSelfIllumScale1")
                        if raw_scale is None:
                            raw_scale = float_params.get("g_flSelfIllumScale")
                        if raw_scale is None:
                            raw_scale = 1.5
                        scale = float(raw_scale)
                        if scale <= 0.0 or (const_mask_zero and (is_default_mask or not em_col.is_linked)):
                            em_str.default_value = 0.0
                        else:
                            bloom_boost = 1.0
                            if bool(int_params.get("F_OVERRIDE_BLOOM_AMOUNT")):
                                b_amt = float(float_params.get("g_flOverrideBloomAmount1") or 1.0)
                                if b_amt > 1.0:
                                    bloom_boost = min(3.6, 0.85 + 0.40 * b_amt)
                            em_str.default_value = max(0.0, min(12.0, scale * bloom_boost))
                            em_sock = em_col.links[0].from_socket if em_col.is_linked else None
                            # Multiply by Base Color according to g_flSelfIllumAlbedoFactor1 (colored neon signs!).
                            raw_alb_f = float_params.get("g_flSelfIllumAlbedoFactor1")
                            if raw_alb_f is None:
                                raw_alb_f = float_params.get("g_flSelfIllumAlbedoFactor")
                            alb_f = max(0.0, min(1.0, float(raw_alb_f))) if raw_alb_f is not None else 0.0
                            if alb_f > 0.02 and base_socket is not None:
                                alb_src = base_socket
                                if alb_f < 0.98:
                                    alb_mix = nt.nodes.new("ShaderNodeMix")
                                    alb_mix.data_type = "RGBA"
                                    alb_mix.inputs[0].default_value = alb_f
                                    alb_mix.inputs[6].default_value = (1.0, 1.0, 1.0, 1.0)
                                    alb_mix.location = (-260, -340)
                                    nt.links.new(base_socket, alb_mix.inputs[7])
                                    alb_src = alb_mix.outputs[2]
                                if em_sock is not None and not is_default_mask:
                                    alb_mul = nt.nodes.new("ShaderNodeMix")
                                    alb_mul.data_type = "RGBA"
                                    alb_mul.blend_type = "MULTIPLY"
                                    alb_mul.inputs[0].default_value = 1.0
                                    alb_mul.location = (-180, -340)
                                    nt.links.new(em_sock, alb_mul.inputs[6])
                                    nt.links.new(alb_src, alb_mul.inputs[7])
                                    em_sock = alb_mul.outputs[2]
                                else:
                                    # Solid white default_mask (or unlinked) -> emission color IS Base Color!
                                    em_sock = alb_src
                            elif em_sock is None:
                                # Solid unlinked self-illum with alb_f == 0: keep solid Emission Color default.
                                pass

                            si_tint = vec_params.get("g_vSelfIllumTint1") or vec_params.get("g_vSelfIllumTint")
                            if isinstance(si_tint, (list, tuple)) and len(si_tint) >= 3:
                                sr, sg, sb = float(si_tint[0]), float(si_tint[1]), float(si_tint[2])
                                if max(sr, sg, sb) > 0.02 and min(sr, sg, sb) < 0.98:
                                    lin_tint = (_srgb_to_linear(sr), _srgb_to_linear(sg), _srgb_to_linear(sb), 1.0)
                                    if em_sock is not None:
                                        si_mul = nt.nodes.new("ShaderNodeMix")
                                        si_mul.data_type = "RGBA"
                                        si_mul.blend_type = "MULTIPLY"
                                        si_mul.inputs[0].default_value = 1.0
                                        si_mul.inputs[7].default_value = lin_tint
                                        si_mul.location = (-80, -340)
                                        nt.links.new(em_sock, si_mul.inputs[6])
                                        em_sock = si_mul.outputs[2]
                                    else:
                                        em_col.default_value = (
                                            float(em_col.default_value[0]) * lin_tint[0],
                                            float(em_col.default_value[1]) * lin_tint[1],
                                            float(em_col.default_value[2]) * lin_tint[2],
                                            1.0,
                                        )
                            if em_sock is not None:
                                nt.links.new(em_sock, em_col)
                    else:
                        # Handle Source 2 environment_blend / environment_layer g_fLayerSelfIllumScale1
                        # (Sapphire Base glowing blue obelisk glyphs, Broadway signs, Exchange Clock, mushrooms).
                        layer_si1 = float(float_params.get("g_fLayerSelfIllumScale1") or 0.0)
                        ov_si_scale = float(float_params.get("g_flSelfIllumScale") or 0.0)
                        if layer_si1 > 0.08 and world_dir is not None and not is_overlay:
                            p1_raw = str(tex_params.get("g_tPacked1") or "")
                            p1_png = (
                                _find_vtex_png(world_dir, p1_raw, map_texture_max_size, vtex_index)
                                if p1_raw and "default_" not in p1_raw.casefold()
                                else None
                            )
                            if p1_png is not None:
                                try:
                                    p1_img = bpy.data.images.load(str(p1_png), check_existing=True)
                                    try:
                                        p1_img.colorspace_settings.name = "Non-Color"
                                    except TypeError:
                                        pass
                                    # In Source 2 g_tPacked1, RGBA packs SelfIllum in Alpha (R=G=B=1); single-channel PNGs use Color.
                                    img_ptr = p1_img.as_pointer()
                                    use_alpha_ch = packed_alpha_cache.get(img_ptr)
                                    if use_alpha_ch is None:
                                        use_alpha_ch = False
                                        if getattr(p1_img, "channels", 0) >= 4 and p1_img.size[0] > 0:
                                            import numpy as np

                                            px_arr = np.empty(len(p1_img.pixels), dtype=np.float32)
                                            p1_img.pixels.foreach_get(px_arr)
                                            use_alpha_ch = bool(float(px_arr[3::4].min()) < 0.98)
                                        packed_alpha_cache[img_ptr] = use_alpha_ch
                                    p1_tex = nt.nodes.new("ShaderNodeTexImage")
                                    p1_tex.image = p1_img
                                    p1_tex.location = (-440, -360)
                                    if use_alpha_ch:
                                        mask_sock = p1_tex.outputs["Alpha"]
                                    else:
                                        # Single-channel red-packed masks (e.g. trade_booth_screen_mask_png:
                                        # R=mask, G=0, B=0, A=1) lose 79% luminance if Color is implicitly
                                        # converted to RGB luma; SeparateColor.Red works for both red-only
                                        # and grayscale masks!
                                        sep_p1 = nt.nodes.new("ShaderNodeSeparateColor")
                                        sep_p1.location = (-280, -360)
                                        nt.links.new(p1_tex.outputs["Color"], sep_p1.inputs["Color"])
                                        mask_sock = sep_p1.outputs["Red"]
                                    ltint = vec_params.get("g_vLayerSelfIllumTint1")
                                    if isinstance(ltint, (list, tuple)) and len(ltint) >= 3 and max(float(v) for v in ltint[:3]) > 0.02:
                                        lt_lin = (
                                            _srgb_to_linear(float(ltint[0])),
                                            _srgb_to_linear(float(ltint[1])),
                                            _srgb_to_linear(float(ltint[2])),
                                            1.0,
                                        )
                                        em_sc = nt.nodes.new("ShaderNodeVectorMath")
                                        em_sc.operation = "SCALE"
                                        em_sc.inputs[0].default_value = lt_lin[:3]
                                        em_sc.location = (-160, -360)
                                        nt.links.new(mask_sock, em_sc.inputs[3])
                                        nt.links.new(em_sc.outputs["Vector"], em_col)
                                    elif base_socket is not None:
                                        em_sc = nt.nodes.new("ShaderNodeVectorMath")
                                        em_sc.operation = "SCALE"
                                        em_sc.location = (-160, -360)
                                        nt.links.new(base_socket, em_sc.inputs[0])
                                        nt.links.new(mask_sock, em_sc.inputs[3])
                                        nt.links.new(em_sc.outputs["Vector"], em_col)
                                    else:
                                        nt.links.new(mask_sock, em_col)
                                    if use_alpha_ch:
                                        em_str.default_value = max(0.35, min(6.5, layer_si1))
                                    else:
                                        # Single-channel red-packed emissive screens (e.g. trade_booth_screen)
                                        # scale slightly higher in Source 2's HDR bloom curve than unboosted 1.0x.
                                        em_str.default_value = max(0.35, min(6.5, layer_si1 * 1.85))
                                except Exception:
                                    em_str.default_value = 0.0
                            else:
                                em_str.default_value = 0.0
                        # Handle citadel_overlay.vfx g_tSelfIllumTintMask (344 signage overlays) when active.
                        elif is_overlay and ov_si_scale > 0.05 and not const_mask_zero and base_socket is not None:
                            sitm_png = _find_vtex_png(
                                world_dir, str(tex_params.get("g_tSelfIllumTintMask") or ""), map_texture_max_size, vtex_index
                            )
                            ov_em_sock = None
                            if sitm_png is not None:
                                try:
                                    sm_img = bpy.data.images.load(str(sitm_png), check_existing=True)
                                    try:
                                        sm_img.colorspace_settings.name = "Non-Color"
                                    except TypeError:
                                        pass
                                    sm_tex = nt.nodes.new("ShaderNodeTexImage")
                                    sm_tex.image = sm_img
                                    sm_tex.location = (-360, -340)
                                    sm_mul = nt.nodes.new("ShaderNodeMix")
                                    sm_mul.data_type = "RGBA"
                                    sm_mul.blend_type = "MULTIPLY"
                                    sm_mul.inputs[0].default_value = 1.0
                                    sm_mul.location = (-160, -340)
                                    nt.links.new(base_socket, sm_mul.inputs[6])
                                    nt.links.new(sm_tex.outputs["Color"], sm_mul.inputs[7])
                                    ov_em_sock = sm_mul.outputs[2]
                                except Exception:
                                    ov_em_sock = None
                            elif (
                                isinstance(tsm_vec, (list, tuple))
                                and len(tsm_vec) >= 3
                                and max(float(v) for v in tsm_vec[:3]) >= 0.5
                            ):
                                ov_em_sock = base_socket
                            if ov_em_sock is not None:
                                ov_si_tint = vec_params.get("g_vSelfIllumTint") or vec_params.get("g_vSelfIllumTint1")
                                if isinstance(ov_si_tint, (list, tuple)) and len(ov_si_tint) >= 3:
                                    sr, sg, sb = float(ov_si_tint[0]), float(ov_si_tint[1]), float(ov_si_tint[2])
                                    if max(sr, sg, sb) > 0.02 and min(sr, sg, sb) < 0.98:
                                        st_mul = nt.nodes.new("ShaderNodeMix")
                                        st_mul.data_type = "RGBA"
                                        st_mul.blend_type = "MULTIPLY"
                                        st_mul.inputs[0].default_value = 1.0
                                        st_mul.inputs[7].default_value = (
                                            _srgb_to_linear(sr), _srgb_to_linear(sg), _srgb_to_linear(sb), 1.0
                                        )
                                        st_mul.location = (-60, -340)
                                        nt.links.new(ov_em_sock, st_mul.inputs[6])
                                        ov_em_sock = st_mul.outputs[2]
                                nt.links.new(ov_em_sock, em_col)
                                em_str.default_value = max(0.0, min(6.0, ov_si_scale))
                            else:
                                em_str.default_value = 0.0
                        elif is_default_mask or (not em_col.is_linked) or float(em_str.default_value) <= 0.01:
                            em_str.default_value = 0.0
                        # Else: genuine non-placeholder emissive texture with em_str > 0.01 is preserved as authored.

                # 7a. Source 2 cosmic_veil.vfx (Deadlock translucent one-way doorway veils: park archways,
                #     Secret Shop underpass, Amber & Sapphire Base portals). Without this, Blender imports
                #     cosmic_veil as a 100% opaque bright grey/white wall blocking doorways!
                if "cosmic_veil" in shader_name or "cosmic_veil" in mat_low:
                    out_v = next((n for n in nt.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output), None)
                    if out_v is not None:
                        lp_v = nt.nodes.new("ShaderNodeLightPath")
                        lp_v.location = (-240, 260)
                        tr_v = nt.nodes.new("ShaderNodeBsdfTransparent")
                        tr_v.location = (60, 120)
                        em_v = nt.nodes.new("ShaderNodeEmission")
                        em_v.inputs["Color"].default_value = (0.045, 0.038, 0.115, 1.0)
                        em_v.inputs["Strength"].default_value = 0.85
                        em_v.location = (60, -80)
                        fac_v = nt.nodes.new("ShaderNodeMath")
                        fac_v.operation = "MULTIPLY"
                        fac_v.use_clamp = True
                        fac_v.location = (60, 260)
                        nt.links.new(lp_v.outputs["Is Camera Ray"], fac_v.inputs[0])
                        veil_mask_png = (
                            _find_vtex_png(world_dir, str(tex_params.get("g_tMasks") or ""), map_texture_max_size, vtex_index)
                            if world_dir is not None
                            else None
                        )
                        if veil_mask_png is not None:
                            try:
                                vm_img = bpy.data.images.load(str(veil_mask_png), check_existing=True)
                                try:
                                    vm_img.colorspace_settings.name = "Non-Color"
                                except TypeError:
                                    pass
                                vm_tex = nt.nodes.new("ShaderNodeTexImage")
                                vm_tex.image = vm_img
                                vm_tex.location = (-460, 40)
                                vm_ma = nt.nodes.new("ShaderNodeMath")
                                vm_ma.operation = "MULTIPLY_ADD"
                                vm_ma.inputs[1].default_value = 0.16
                                vm_ma.inputs[2].default_value = 0.06
                                vm_ma.use_clamp = True
                                vm_ma.location = (-180, 40)
                                nt.links.new(vm_tex.outputs["Color"], vm_ma.inputs[0])
                                nt.links.new(vm_ma.outputs[0], fac_v.inputs[1])
                            except Exception:
                                fac_v.inputs[1].default_value = 0.12
                        else:
                            fac_v.inputs[1].default_value = 0.12
                        mix_v = nt.nodes.new("ShaderNodeMixShader")
                        mix_v.location = (280, 100)
                        nt.links.new(fac_v.outputs[0], mix_v.inputs["Fac"])
                        nt.links.new(tr_v.outputs["BSDF"], mix_v.inputs[1])
                        nt.links.new(em_v.outputs["Emission"], mix_v.inputs[2])
                        nt.links.new(mix_v.outputs["Shader"], out_v.inputs["Surface"])
                        if hasattr(mat, "surface_render_method"):
                            try:
                                mat.surface_render_method = "BLENDED"
                            except Exception:
                                pass
                        if hasattr(mat, "use_backface_culling"):
                            mat.use_backface_culling = False
                        decal_mats.add(mat.as_pointer())
                        continue

                # 7b. Source 2 F_UNLIT / F_ADDITIVE_BLEND (flames, energy beams, hero glass shells, void interiors).
                if (bool(int_params.get("F_UNLIT")) or bool(int_params.get("F_ADDITIVE_BLEND"))) and not is_parallax:
                    out_n = next((n for n in nt.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output), None)
                    if out_n is not None:
                        is_add_b = bool(int_params.get("F_ADDITIVE_BLEND"))
                        op_scale = (
                            float(float_params["g_flOpacityScale1"])
                            if float_params.get("g_flOpacityScale1") is not None
                            else 1.0
                        )
                        angle_pow = (
                            float(float_params["g_flAlphaAnglePower1"])
                            if float_params.get("g_flAlphaAnglePower1") is not None
                            else 0.0
                        )
                        is_si_add = bool(int_params.get("F_SELF_ILLUM"))
                        unlit_scale_raw = float_params.get("g_flUnlitAdditiveScale1")
                        if unlit_scale_raw is not None:
                            add_scale = max(0.0, min(10.0, float(unlit_scale_raw) * op_scale))
                        elif is_add_b:
                            # Additive hero glass/glow shells (e.g. Dynamo glass dome, Infernus ember aura).
                            add_scale = max(0.0, min(6.0, op_scale * (1.25 if is_si_add else 0.42)))
                        else:
                            add_scale = 1.0

                        # Check for intentional pure-black unlit voids (e.g. prof_dynamo_void g_vColorTint1=[0,0,0]).
                        ct_u = vec_params.get("g_vColorTint1") or vec_params.get("g_vColorTint")
                        tc_u = vec_params.get("TextureColor1") or vec_params.get("TextureColor")
                        is_black_void = (
                            not is_add_b
                            and (
                                (isinstance(ct_u, (list, tuple)) and len(ct_u) >= 3 and max(float(v) for v in ct_u[:3]) < 0.005)
                                or (isinstance(tc_u, (list, tuple)) and len(tc_u) >= 3 and max(float(v) for v in tc_u[:3]) < 0.005)
                            )
                        )

                        em_u = nt.nodes.new("ShaderNodeEmission")
                        em_u.location = (220, -360)
                        if is_black_void:
                            em_u.inputs["Color"].default_value = (0.0, 0.0, 0.0, 1.0)
                            em_u.inputs["Strength"].default_value = 0.0
                        else:
                            col_src = base_socket
                            if is_add_b and is_si_add:
                                si_t = vec_params.get("g_vSelfIllumTint1") or vec_params.get("g_vSelfIllumTint")
                                if isinstance(si_t, (list, tuple)) and len(si_t) >= 3 and max(float(v) for v in si_t[:3]) > 0.02:
                                    lin_st = (
                                        _srgb_to_linear(float(si_t[0])),
                                        _srgb_to_linear(float(si_t[1])),
                                        _srgb_to_linear(float(si_t[2])),
                                        1.0,
                                    )
                                    if col_src is not None:
                                        tm_u = nt.nodes.new("ShaderNodeMix")
                                        tm_u.data_type = "RGBA"
                                        tm_u.blend_type = "MULTIPLY"
                                        tm_u.inputs[0].default_value = 1.0
                                        tm_u.inputs[7].default_value = lin_st
                                        tm_u.location = (40, -360)
                                        nt.links.new(col_src, tm_u.inputs[6])
                                        col_src = tm_u.outputs[2]
                                    else:
                                        em_u.inputs["Color"].default_value = lin_st
                            if col_src is not None:
                                nt.links.new(col_src, em_u.inputs["Color"])
                            elif bc is not None:
                                em_u.inputs["Color"].default_value = tuple(bc.default_value)

                            # Honor Source 2 grazing Fresnel power (g_flAlphaAnglePower1 < 0) & texture alpha!
                            str_sock = None
                            if is_add_b and angle_pow < -0.05:
                                geom_a = nt.nodes.new("ShaderNodeNewGeometry")
                                geom_a.location = (-360, -560)
                                dot_a = nt.nodes.new("ShaderNodeVectorMath")
                                dot_a.operation = "DOT_PRODUCT"
                                dot_a.location = (-180, -560)
                                nt.links.new(geom_a.outputs["Normal"], dot_a.inputs[0])
                                nt.links.new(geom_a.outputs["Incoming"], dot_a.inputs[1])
                                abs_a = nt.nodes.new("ShaderNodeMath")
                                abs_a.operation = "ABSOLUTE"
                                abs_a.location = (-20, -560)
                                nt.links.new(dot_a.outputs["Value"], abs_a.inputs[0])
                                inv_a = nt.nodes.new("ShaderNodeMath")
                                inv_a.operation = "SUBTRACT"
                                inv_a.inputs[0].default_value = 1.0
                                inv_a.use_clamp = True
                                inv_a.location = (120, -560)
                                nt.links.new(abs_a.outputs[0], inv_a.inputs[1])
                                pow_a = nt.nodes.new("ShaderNodeMath")
                                pow_a.operation = "POWER"
                                pow_a.inputs[1].default_value = max(0.25, min(6.0, abs(angle_pow)))
                                pow_a.use_clamp = True
                                pow_a.location = (260, -560)
                                nt.links.new(inv_a.outputs[0], pow_a.inputs[0])
                                sc_a = nt.nodes.new("ShaderNodeMath")
                                sc_a.operation = "MULTIPLY"
                                sc_a.inputs[1].default_value = add_scale
                                sc_a.location = (420, -560)
                                nt.links.new(pow_a.outputs[0], sc_a.inputs[0])
                                str_sock = sc_a.outputs[0]

                            if is_add_b and base_tex is not None and bool(int_params.get("F_TRANSLUCENT")):
                                tt_u = vec_params.get("TextureTranslucency1")
                                const_opaque_t = (
                                    isinstance(tt_u, (list, tuple))
                                    and len(tt_u) >= 3
                                    and min(float(v) for v in tt_u[:3]) >= 0.99
                                )
                                if not const_opaque_t:
                                    am_u = nt.nodes.new("ShaderNodeMath")
                                    am_u.operation = "MULTIPLY"
                                    am_u.location = (560, -520)
                                    nt.links.new(base_tex.outputs["Alpha"], am_u.inputs[0])
                                    if str_sock is not None:
                                        nt.links.new(str_sock, am_u.inputs[1])
                                    else:
                                        am_u.inputs[1].default_value = add_scale
                                    str_sock = am_u.outputs[0]

                            if str_sock is not None:
                                nt.links.new(str_sock, em_u.inputs["Strength"])
                            else:
                                em_u.inputs["Strength"].default_value = add_scale

                        if is_add_b:
                            tr_u = nt.nodes.new("ShaderNodeBsdfTransparent")
                            tr_u.location = (220, -220)
                            add_u = nt.nodes.new("ShaderNodeAddShader")
                            add_u.location = (420, -280)
                            nt.links.new(tr_u.outputs["BSDF"], add_u.inputs[0])
                            nt.links.new(em_u.outputs["Emission"], add_u.inputs[1])
                            nt.links.new(add_u.outputs["Shader"], out_n.inputs["Surface"])
                            if hasattr(mat, "surface_render_method"):
                                try:
                                    mat.surface_render_method = "BLENDED"
                                except Exception:
                                    pass
                            decal_mats.add(mat.as_pointer())
                        else:
                            nt.links.new(em_u.outputs["Emission"], out_n.inputs["Surface"])

                # Avoid wet-plastic sheen on unlinked matte concrete/brick (unless tuned by Source 2 RCB).
                if (
                    rough is not None
                    and not rough.is_linked
                    and rough.default_value < 0.12
                    and not is_glass
                    and not is_parallax
                    and not (isinstance(rcb, (list, tuple)) and len(rcb) >= 2 and float(rcb[1]) < -0.1)
                ):
                    rough.default_value = 0.65

                # 8. Wire decal / overlay (with Source 2 translucency input/output remap + DITHERED alpha!),
                #    foliage alpha-cut, and glass alpha.
                def _find_color_tex_node():
                    if base_tex is not None:
                        return base_tex
                    # First walk upstream through Mix / HueSat wrappers on Base Color to locate the true g_tColor node.
                    if bc is not None and bc.is_linked:
                        stack = [bc.links[0].from_node]
                        seen_n = set()
                        while stack:
                            cur = stack.pop()
                            if cur.as_pointer() in seen_n:
                                continue
                            seen_n.add(cur.as_pointer())
                            if cur.type == "TEX_IMAGE" and cur.image is not None:
                                return cur
                            if cur.type in {"MIX", "MIX_RGB", "HUE_SAT"}:
                                for inp_s in cur.inputs:
                                    if inp_s.type == "RGBA" and inp_s.is_linked:
                                        stack.append(inp_s.links[0].from_node)
                    color_vtex = str(tex_params.get("g_tColor") or tex_params.get("g_tColor1") or "")
                    color_stem = Path(color_vtex).stem.casefold() if color_vtex else ""
                    tex_nodes = [n for n in nt.nodes if n.type == "TEX_IMAGE" and n.image is not None]
                    if color_stem:
                        hit = next(
                            (
                                n for n in tex_nodes
                                if color_stem in (n.image.name + " " + (n.image.filepath or "")).casefold()
                            ),
                            None,
                        )
                        if hit is not None:
                            return hit
                    return next(
                        (
                            n for n in tex_nodes
                            if not any(
                                tok in (n.image.name + " " + (n.image.filepath or "")).casefold()
                                for tok in (
                                    "normal", "_nrm", "_orm", "_ao", "occlusion",
                                    "tintmask", "selfillum", "default_mask", "_mask",
                                )
                            )
                        ),
                        None,
                    )

                def _enable_dithered_alpha():
                    if hasattr(mat, "surface_render_method"):
                        try:
                            mat.surface_render_method = "DITHERED"
                        except Exception:
                            pass
                    elif hasattr(mat, "blend_method"):
                        try:
                            mat.blend_method = "BLEND"
                        except Exception:
                            pass

                alpha_in = bsdf.inputs.get("Alpha")
                if is_overlay:
                    decal_mats.add(mat.as_pointer())
                    ov_tex = _find_color_tex_node()
                    if alpha_in is not None:
                        a_sock = (
                            alpha_in.links[0].from_socket
                            if alpha_in.is_linked
                            else (ov_tex.outputs["Alpha"] if ov_tex is not None else None)
                        )
                        if a_sock is not None:
                            ir = vec_params.get("g_vColorTranslucencyInputRange")
                            or_ = vec_params.get("g_vColorTranslucencyOutputRange")
                            if (
                                isinstance(ir, (list, tuple)) and len(ir) >= 2
                                and isinstance(or_, (list, tuple)) and len(or_) >= 2
                            ):
                                fmin = max(0.0, min(1.0, float(ir[0])))
                                fmax = max(0.0, min(1.0, float(ir[1])))
                                tmin = max(0.0, min(1.0, float(or_[0])))
                                tmax = max(0.0, min(1.0, float(or_[1])))
                                if abs(fmax - fmin) > 1e-6 and (fmin != 0.0 or fmax != 1.0 or tmin != 0.0 or tmax != 1.0):
                                    remap = nt.nodes.new("ShaderNodeMapRange")
                                    remap.clamp = True
                                    remap.inputs["From Min"].default_value = fmin
                                    remap.inputs["From Max"].default_value = fmax
                                    remap.inputs["To Min"].default_value = tmin
                                    remap.inputs["To Max"].default_value = tmax
                                    remap.location = (-120, -180)
                                    nt.links.new(a_sock, remap.inputs["Value"])
                                    a_sock = remap.outputs["Result"]
                            if not alpha_in.is_linked or alpha_in.links[0].from_socket != a_sock:
                                nt.links.new(a_sock, alpha_in)
                    _enable_dithered_alpha()
                    stats["overlay_wired"] += 1
                elif is_alpha_cut:
                    cut_tex = _find_color_tex_node()
                    a_boost = float(float_params.get("g_flAlphaBoostStrength1") or 0.0)
                    a_ref = max(0.05, min(0.95, float(float_params.get("g_flAlphaTestReference1") or 0.5)))
                    if alpha_in is not None and cut_tex is not None:
                        if a_boost >= 5.0:
                            # Source 2 foliage alpha-to-coverage boost (e.g. park_tree_leaves_01 boost=20)
                            # so sparse leaf cards stay lush rather than vanishing into bare twigs.
                            boost_mr = nt.nodes.new("ShaderNodeMapRange")
                            boost_mr.clamp = True
                            boost_mr.inputs["From Min"].default_value = a_ref * 0.25
                            boost_mr.inputs["From Max"].default_value = a_ref * 0.80
                            boost_mr.inputs["To Min"].default_value = 0.0
                            boost_mr.inputs["To Max"].default_value = 1.0
                            boost_mr.location = (-120, -180)
                            nt.links.new(cut_tex.outputs["Alpha"], boost_mr.inputs["Value"])
                            nt.links.new(boost_mr.outputs["Result"], alpha_in)
                        elif not alpha_in.is_linked:
                            nt.links.new(cut_tex.outputs["Alpha"], alpha_in)
                    _enable_dithered_alpha()
                elif is_glass and not is_parallax and not bool(int_params.get("F_ADDITIVE_BLEND")):
                    glass_mask_png = _find_vtex_png(
                        world_dir, str(tex_params.get("g_tGlass") or ""), map_texture_max_size, vtex_index
                    )
                    if glass_mask_png is not None and alpha_in is not None:
                        try:
                            gm_img = bpy.data.images.load(str(glass_mask_png), check_existing=True)
                            try:
                                gm_img.colorspace_settings.name = "Non-Color"
                            except TypeError:
                                pass
                            gm_tex = nt.nodes.new("ShaderNodeTexImage")
                            gm_tex.image = gm_img
                            gm_tex.location = (-360, -220)
                            gm_mr = nt.nodes.new("ShaderNodeMapRange")
                            gm_mr.clamp = True
                            gm_mr.inputs["To Min"].default_value = 1.0
                            gm_mr.inputs["To Max"].default_value = 0.22
                            gm_mr.location = (-140, -220)
                            nt.links.new(gm_tex.outputs["Color"], gm_mr.inputs["Value"])
                            nt.links.new(gm_mr.outputs["Result"], alpha_in)
                        except Exception:
                            pass
                    else:
                        glass_tex = _find_color_tex_node()
                        if alpha_in is not None and not alpha_in.is_linked:
                            if glass_tex is not None:
                                nt.links.new(glass_tex.outputs["Alpha"], alpha_in)
                            else:
                                alpha_in.default_value = 0.25
                    _enable_dithered_alpha()
                    coat = bsdf.inputs.get("Coat Weight")
                    if coat is not None:
                        coat.default_value = 1.0
                    if rough is not None and not rough.is_linked:
                        rough.default_value = 0.06

                # 9. Cycles-safe single-sided backface culling on Source 2 map walls: Cycles ignores
                #    mat.use_backface_culling, so tight indoor cameras (e.g. Secret Shop underpass) would
                #    otherwise hit back-facing wall triangles. Restricting transparency to Is Camera Ray *
                #    Backfacing matches Source 2 & EEVEE while keeping shadows and diffuse GI 100% solid.
                if (
                    world_dir is not None
                    and getattr(mat, "use_backface_culling", False)
                    and not bool(int_params.get("F_RENDER_BACKFACES"))
                    and not is_alpha_cut
                    and not is_glass
                    and not is_overlay
                ):
                    out_bf = next((n for n in nt.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output), None)
                    if out_bf is not None and out_bf.inputs["Surface"].is_linked:
                        orig_surf = out_bf.inputs["Surface"].links[0].from_socket
                        bf_geom = nt.nodes.new("ShaderNodeNewGeometry")
                        bf_geom.location = (180, 340)
                        bf_lp = nt.nodes.new("ShaderNodeLightPath")
                        bf_lp.location = (180, 500)
                        bf_mul = nt.nodes.new("ShaderNodeMath")
                        bf_mul.operation = "MULTIPLY"
                        bf_mul.use_clamp = True
                        bf_mul.location = (360, 420)
                        nt.links.new(bf_lp.outputs["Is Camera Ray"], bf_mul.inputs[0])
                        nt.links.new(bf_geom.outputs["Backfacing"], bf_mul.inputs[1])
                        bf_tr = nt.nodes.new("ShaderNodeBsdfTransparent")
                        bf_tr.location = (360, 260)
                        bf_mix = nt.nodes.new("ShaderNodeMixShader")
                        bf_mix.label = "Single-Sided Backface Cull"
                        bf_mix.location = (540, 240)
                        nt.links.new(bf_mul.outputs[0], bf_mix.inputs["Fac"])
                        nt.links.new(orig_surf, bf_mix.inputs[1])
                        nt.links.new(bf_tr.outputs["BSDF"], bf_mix.inputs[2])
                        nt.links.new(bf_mix.outputs["Shader"], out_bf.inputs["Surface"])
                        out_bf.location = (740, 240)

        if obj.material_slots and all(
            s.material is not None and s.material.as_pointer() in decal_mats for s in obj.material_slots
        ):
            obj.visible_shadow = False

    return stats


def _import_map_ring(
    gltf_path: str,
    target_col,
    *,
    shadow_shell: bool = False,
    world_dir: Path | None = None,
    map_texture_max_size: int = 0,
) -> tuple[int, dict]:
    import bpy

    if not gltf_path or not Path(gltf_path).is_file():
        return 0, {}
    before = set(bpy.data.objects)
    bpy.ops.import_scene.gltf(filepath=str(gltf_path))
    imported = [obj for obj in bpy.data.objects if obj not in before]
    shader_stats = _upgrade_source2_materials(
        imported,
        pack_images=False,
        world_dir=world_dir,
        map_texture_max_size=map_texture_max_size,
    )

    mesh_count = 0
    for obj in imported:
        _move_to_collection(obj, target_col)
        if obj.type == "MESH":
            mesh_count += 1
        if shadow_shell:
            obj.visible_camera = False
            obj.visible_shadow = True
            obj.visible_glossy = True
            obj.visible_diffuse = True
            obj.visible_transmission = True
            obj.hide_viewport = True
    return mesh_count, shader_stats


def _externalize_map_assets(world_dir: Path, output_blend: Path, map_slug: str, map_images: list) -> int:
    """Unpack/copy ONLY kept map images into DollyMapAssets/<slug>/ beside the .blend."""
    import bpy

    assets_dir = output_blend.parent / "DollyMapAssets" / map_slug
    assets_dir.mkdir(parents=True, exist_ok=True)
    copied = 0
    world_res = world_dir.resolve()

    for img in map_images:
        if img.name.startswith("Dolly | "):
            continue
        raw_path = img.filepath or ""
        src = None
        if raw_path:
            try:
                cand = Path(bpy.path.abspath(raw_path)).resolve()
                if cand.is_file():
                    src = cand
            except OSError:
                src = None

        if src is not None:
            if src.is_relative_to(world_res):
                rel = src.relative_to(world_res)
                if rel.parts and rel.parts[0].startswith("_texcache_"):
                    rel = Path(*rel.parts[1:]) if len(rel.parts) > 1 else Path(src.name)
            else:
                rel = Path(src.name)
            dst = assets_dir / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            if not dst.is_file() or dst.stat().st_size != src.stat().st_size:
                shutil.copy2(src, dst)
                copied += 1
            if img.packed_file is not None:
                try:
                    img.unpack(method="REMOVE")
                except Exception:
                    pass
            img.filepath = "//" + dst.relative_to(output_blend.parent).as_posix()
        elif img.packed_file is not None:
            # Unpack glTF-packed image directly to DollyMapAssets so .blend stays lean.
            safe_name = Path(img.name).name
            if not safe_name.lower().endswith((".png", ".exr", ".jpg", ".jpeg", ".tga")):
                safe_name += ".png"
            dst = assets_dir / safe_name
            if not dst.is_file():
                dst.write_bytes(img.packed_file.data)
                copied += 1
            try:
                img.unpack(method="REMOVE")
                img.filepath = "//" + dst.relative_to(output_blend.parent).as_posix()
            except Exception:
                pass
    return copied


def _build_camera(scene, cam_spec: dict, cam_col):
    import bpy

    cam_data = bpy.data.cameras.new("DollyCamera")
    cam_data.sensor_fit = "HORIZONTAL"
    cam_data.sensor_width = 36.0
    cam_data.clip_start = 0.05
    cam_data.clip_end = 1500.0
    cam_obj = bpy.data.objects.new("DollyCamera", cam_data)
    cam_col.objects.link(cam_obj)
    scene.camera = cam_obj

    samples = cam_spec.get("samples") or []
    if not samples:
        cam_obj.matrix_world = _camera_matrix_native((0.0, 0.0, 120.0), 0.0, 0.0, 0.0)
        return cam_obj

    first_frame = int(samples[0].get("frame", 0))
    last_frame = int(samples[-1].get("frame", first_frame))
    scene.frame_start = first_frame
    scene.frame_end = max(first_frame, last_frame)

    dof_any = any(bool(s.get("dof_enabled")) for s in samples)
    if dof_any:
        cam_data.dof.use_dof = True

    cam_obj.rotation_mode = "QUATERNION"
    for sample in samples:
        frame = int(sample.get("frame", 0))
        mat = _camera_matrix_native(
            sample["position"],
            float(sample.get("pitch", 0.0)),
            float(sample.get("yaw", 0.0)),
            float(sample.get("roll", 0.0)),
        )
        loc, rot, _ = mat.decompose()
        cam_obj.location = loc
        cam_obj.rotation_quaternion = rot
        cam_obj.keyframe_insert(data_path="location", frame=frame)
        cam_obj.keyframe_insert(data_path="rotation_quaternion", frame=frame)

        hfov = max(5.0, min(170.0, float(sample.get("fov", 75.0))))
        cam_data.lens = cam_data.sensor_width / (2.0 * math.tan(math.radians(hfov) * 0.5))
        cam_data.keyframe_insert(data_path="lens", frame=frame)

        if dof_any:
            focus_m = max(0.05, float(sample.get("focus_distance_u", 256.0)) * SOURCE_METRES)
            fstop = max(0.5, min(64.0, float(sample.get("fstop", 4.0))))
            cam_data.dof.focus_distance = focus_m
            cam_data.dof.aperture_fstop = fstop
            cam_data.dof.keyframe_insert(data_path="focus_distance", frame=frame)
            cam_data.dof.keyframe_insert(data_path="aperture_fstop", frame=frame)

    return cam_obj


def _create_baked_light_control_group(
    scene,
    default_mix: float = 0.85,
    default_gain: float = 1.15,
    default_snow: float = 0.0,
):
    """Shared control node group driven by Scene Properties -> Custom Properties."""
    import bpy

    name = "Dolly | Baked Light Mix"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing
    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    group.interface.new_socket(name="Baked Mix", in_out="OUTPUT", socket_type="NodeSocketFloat")
    group.interface.new_socket(name="Baked Gain", in_out="OUTPUT", socket_type="NodeSocketFloat")
    group.interface.new_socket(name="Winter Snow", in_out="OUTPUT", socket_type="NodeSocketFloat")
    nodes, links = group.nodes, group.links
    out = nodes.new("NodeGroupOutput")
    out.location = (360, 0)

    mix_val = nodes.new("ShaderNodeValue")
    mix_val.label = "Baked Light Mix (0=Live, 1=Game)"
    mix_val.outputs[0].default_value = float(default_mix)
    mix_val.location = (-160, 120)
    _drive_from_scene_prop(
        mix_val.outputs[0],
        "default_value",
        scene,
        "dolly_baked_light_mix",
        default_mix,
        0.0,
        1.0,
        "Blend between live Cycles/EEVEE lighting (0.0) and 1:1 Source 2 baked SH2 lightmaps (1.0)",
    )
    mix_clamp = nodes.new("ShaderNodeClamp")
    mix_clamp.location = (80, 120)
    links.new(mix_val.outputs[0], mix_clamp.inputs["Value"])

    gain_val = nodes.new("ShaderNodeValue")
    gain_val.label = "Baked Light Gain"
    gain_val.outputs[0].default_value = float(default_gain)
    gain_val.location = (-160, -40)
    _drive_from_scene_prop(
        gain_val.outputs[0],
        "default_value",
        scene,
        "dolly_baked_light_gain",
        default_gain,
        0.0,
        4.0,
        "Exposure multiplier for Source 2 baked SH2 irradiance",
    )

    snow_val = nodes.new("ShaderNodeValue")
    snow_val.label = "Winter Snow Coverage"
    snow_val.outputs[0].default_value = float(default_snow)
    snow_val.location = (-160, -200)
    _drive_from_scene_prop(
        snow_val.outputs[0],
        "default_value",
        scene,
        "dolly_winter_snow",
        default_snow,
        0.0,
        1.0,
        "Deadlock citadel_snow coverage on sky-exposed upward surfaces (0=Off, 1=Winter)",
    )
    snow_clamp = nodes.new("ShaderNodeClamp")
    snow_clamp.location = (80, -200)
    links.new(snow_val.outputs[0], snow_clamp.inputs["Value"])

    links.new(mix_clamp.outputs["Result"], out.inputs["Baked Mix"])
    links.new(gain_val.outputs[0], out.inputs["Baked Gain"])
    links.new(snow_clamp.outputs["Result"], out.inputs["Winter Snow"])
    return group


def _bake_snow_sky_heightmap(
    scene,
    map_col,
    cam_spec: dict,
    *,
    res: int = 256,
    world_dir: Path | None = None,
) -> dict | None:
    """Load prebaked full-map 1024x1024 unculled roof sky-occlusion heightmap (or bake BVH fallback).

    Every roof, cathedral vault, bridge deck, awning, and indoor ceiling blocks snow cleanly underneath
    while open outdoor streets, sidewalks, curbs, and vehicle roofs receive winter snow.
    """
    import bpy
    import tempfile
    from mathutils import Vector

    # 1. Prefer the cached 1024x1024 unculled world roof heightmap baked by blender_map_builder so
    #    off-screen cathedral ceilings (Sapphire & Amber Bases) and bridges block snow 100% accurately!
    if world_dir is not None:
        for cand_res in (1024, 512):
            h_png = world_dir / f"snow_skyheight_{cand_res}.png"
            h_json = world_dir / f"snow_skyheight_{cand_res}.json"
            if h_png.is_file() and h_json.is_file():
                try:
                    meta = json.loads(h_json.read_text(encoding="utf-8"))
                    img = bpy.data.images.load(str(h_png), check_existing=False)
                    img.name = "Dolly | Snow SkyHeight"
                    try:
                        img.colorspace_settings.name = "Non-Color"
                    except TypeError:
                        pass
                    try:
                        img.pack()
                    except Exception:
                        pass
                    return {
                        "image": img,
                        "x0": float(meta["x0"]),
                        "dx": float(meta["dx"]),
                        "y0": float(meta["y0"]),
                        "dy": float(meta["dy"]),
                        "z0": float(meta["z0"]),
                        "dz": float(meta["dz"]),
                    }
                except Exception:
                    pass

    skip_tokens = (
        "overlay", "decal", "glass", "parallax", "sky", "nosnowocclusion",
        "wire", "cable", "foliage", "leaf", "leaves", "tree", "shrub", "bush",
        "stringlight", "zipline", "vine", "ivy",
    )
    hidden: list = []
    xs: list[float] = []
    ys: list[float] = []
    zs: list[float] = []
    for obj in list(map_col.all_objects):
        if obj.type != "MESH" or not obj.data:
            continue
        low_name = obj.name.casefold()
        mat_names = " ".join((s.material.name.casefold() for s in obj.material_slots if s.material is not None))
        if any(tok in low_name or tok in mat_names for tok in skip_tokens):
            if not obj.hide_viewport:
                obj.hide_viewport = True
                hidden.append(obj)
            continue
        for corner in obj.bound_box:
            w = obj.matrix_world @ Vector(corner)
            xs.append(float(w.x))
            ys.append(float(w.y))
            zs.append(float(w.z))

    if not xs:
        for obj in hidden:
            obj.hide_viewport = False
        return None

    map_x0, map_x1 = min(xs), max(xs)
    map_y0, map_y1 = min(ys), max(ys)
    z0, z1 = min(zs) - 2.0, max(zs) + 2.0
    dz = max(1.0, z1 - z0)

    # Focus the 256x256 heightmap tightly around active cameras (+/- 75m) for crisp awning/bridge edges.
    cam_xs, cam_ys = [], []
    for s in (cam_spec.get("samples") or []):
        p = _source_pos_to_native_m(s["position"])
        cam_xs.append(p[0])
        cam_ys.append(p[1])
    if cam_xs:
        x0 = max(map_x0, min(cam_xs) - 75.0)
        x1 = min(map_x1, max(cam_xs) + 75.0)
        y0 = max(map_y0, min(cam_ys) - 75.0)
        y1 = min(map_y1, max(cam_ys) + 75.0)
        if x1 - x0 < 10.0:
            x0, x1 = map_x0, map_x1
        if y1 - y0 < 10.0:
            y0, y1 = map_y0, map_y1
    else:
        x0, x1, y0, y1 = map_x0, map_x1, map_y0, map_y1

    dx = max(1.0, x1 - x0)
    dy = max(1.0, y1 - y0)
    z_top = z1 + 12.0

    bpy.context.view_layer.update()
    dg = bpy.context.evaluated_depsgraph_get()
    down = Vector((0.0, 0.0, -1.0))
    pixels = [0.0] * (res * res * 4)
    step_x = dx / float(res)
    step_y = dy / float(res)
    inv_dz = 1.0 / dz
    try:
        for iy in range(res):
            wy = y0 + (iy + 0.5) * step_y
            row_off = iy * res * 4
            for ix in range(res):
                wx = x0 + (ix + 0.5) * step_x
                ok, loc, _nrm, _idx, _obj, _mat = scene.ray_cast(dg, Vector((wx, wy, z_top)), down)
                p_idx = row_off + ix * 4
                if ok:
                    nv = max(0.0, min(1.0, (float(loc.z) - z0) * inv_dz))
                    pixels[p_idx] = nv
                    pixels[p_idx + 1] = nv
                    pixels[p_idx + 2] = nv
                pixels[p_idx + 3] = 1.0
    finally:
        for obj in hidden:
            obj.hide_viewport = False
        bpy.context.view_layer.update()

    # Save to a temporary OpenEXR and reload as a file-backed image before pack(); Blender cannot
    # pack GENERATED float_buffer images directly with default PNG format (they reload as all-zeros!).
    tmp_img = bpy.data.images.new("Dolly | Snow SkyHeight Tmp", width=res, height=res, alpha=False, float_buffer=True)
    tmp_img.pixels.foreach_set(pixels)
    img = tmp_img
    try:
        with tempfile.TemporaryDirectory() as td:
            exr_p = Path(td) / "snow_skyheight.exr"
            tmp_img.file_format = "OPEN_EXR"
            tmp_img.filepath_raw = str(exr_p)
            tmp_img.save()
            bpy.data.images.remove(tmp_img)
            img = bpy.data.images.load(str(exr_p), check_existing=False)
            img.name = "Dolly | Snow SkyHeight"
            try:
                img.colorspace_settings.name = "Non-Color"
            except TypeError:
                pass
            img.pack()
    except Exception:
        img.name = "Dolly | Snow SkyHeight"
        try:
            img.colorspace_settings.name = "Non-Color"
        except TypeError:
            pass
    return {"image": img, "x0": x0, "dx": dx, "y0": y0, "dy": dy, "z0": z0, "dz": dz}


def _create_winter_snow_group(ctrl_group, sky_height_info: dict | None):
    """Build reusable ``Dolly | Winter Snow`` shader group matching Deadlock ``citadel_snow.vmat_c``.

    Verbatim parameters from ``materials/dev/citadel_snow.vmat_c``:
        TextureColor = [0.619608, 0.701961, 0.952941] sRGB -> (0.3419, 0.4508, 0.8963) linear
        TextureSlushColor = [0.298039, 0.345098, 0.419608] sRGB -> (0.0723, 0.0976, 0.1470) linear
        TextureSlushRoughness = 0.0784, g_flNormalConeAngle = 53.15 deg (cos = 0.60)
    """
    import bpy

    name = "Dolly | Winter Snow"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing
    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    group.interface.new_socket(name="Albedo", in_out="INPUT", socket_type="NodeSocketColor")
    r_in = group.interface.new_socket(name="Roughness", in_out="INPUT", socket_type="NodeSocketFloat")
    r_in.default_value = 0.5
    m_in = group.interface.new_socket(name="Metallic", in_out="INPUT", socket_type="NodeSocketFloat")
    m_in.default_value = 0.0
    group.interface.new_socket(name="Albedo", in_out="OUTPUT", socket_type="NodeSocketColor")
    group.interface.new_socket(name="Roughness", in_out="OUTPUT", socket_type="NodeSocketFloat")
    group.interface.new_socket(name="Metallic", in_out="OUTPUT", socket_type="NodeSocketFloat")
    group.interface.new_socket(name="Snow Factor", in_out="OUTPUT", socket_type="NodeSocketFloat")

    nodes, links = group.nodes, group.links
    inp = nodes.new("NodeGroupInput")
    inp.location = (-920, 0)
    out = nodes.new("NodeGroupOutput")
    out.location = (820, 0)

    ctrl = nodes.new("ShaderNodeGroup")
    ctrl.node_tree = ctrl_group
    ctrl.location = (-920, -280)

    geom = nodes.new("ShaderNodeNewGeometry")
    geom.location = (-920, 260)
    sep_n = nodes.new("ShaderNodeSeparateXYZ")
    sep_n.location = (-720, 260)
    links.new(geom.outputs["Normal"], sep_n.inputs[0])

    # Slope cone: g_flNormalConeAngle = 53.15 deg -> cos(53.15) = 0.60.
    up_mr = nodes.new("ShaderNodeMapRange")
    up_mr.clamp = True
    up_mr.inputs["From Min"].default_value = 0.58
    up_mr.inputs["From Max"].default_value = 0.78
    up_mr.location = (-520, 260)
    links.new(sep_n.outputs["Z"], up_mr.inputs["Value"])

    # Soft macro snow drift modulation (g_flModulationScale = 517 u = 13.1 m -> scale 0.085).
    noise = nodes.new("ShaderNodeTexNoise")
    noise.inputs["Scale"].default_value = 0.085
    noise.inputs["Detail"].default_value = 5.0
    noise.inputs["Roughness"].default_value = 0.60
    noise.location = (-720, 460)
    links.new(geom.outputs["Position"], noise.inputs["Vector"])
    n_mr = nodes.new("ShaderNodeMapRange")
    n_mr.clamp = True
    n_mr.inputs["From Min"].default_value = 0.22
    n_mr.inputs["From Max"].default_value = 0.68
    n_mr.inputs["To Min"].default_value = 0.80
    n_mr.inputs["To Max"].default_value = 1.0
    n_mr.location = (-520, 460)
    links.new(noise.outputs["Fac"], n_mr.inputs["Value"])

    sn_base = nodes.new("ShaderNodeMath")
    sn_base.operation = "MULTIPLY"
    sn_base.location = (-320, 320)
    links.new(up_mr.outputs["Result"], sn_base.inputs[0])
    links.new(n_mr.outputs["Result"], sn_base.inputs[1])
    sn_vis_sock = sn_base.outputs[0]

    # Top-down sky-occlusion test from baked Dolly | Snow SkyHeight (blocks roofs, awnings, bridges, indoors!).
    # Uses Closest sampling + subtle 0.22m 2D organic noise jitter so tall roof cliffs NEVER bleed
    # snowless holes across adjacent open sidewalks via bilinear height interpolation.
    if sky_height_info is not None and sky_height_info.get("image") is not None:
        jit_noise = nodes.new("ShaderNodeTexNoise")
        jit_noise.inputs["Scale"].default_value = 1.6
        jit_noise.inputs["Detail"].default_value = 2.0
        jit_noise.location = (-920, -560)
        links.new(geom.outputs["Position"], jit_noise.inputs["Vector"])
        jit_sub = nodes.new("ShaderNodeVectorMath")
        jit_sub.operation = "SUBTRACT"
        jit_sub.inputs[1].default_value = (0.5, 0.5, 0.5)
        jit_sub.location = (-780, -640)
        links.new(jit_noise.outputs["Color"], jit_sub.inputs[0])
        jit_sc = nodes.new("ShaderNodeVectorMath")
        jit_sc.operation = "MULTIPLY"
        jit_sc.inputs[1].default_value = (0.44, 0.44, 0.0)
        jit_sc.location = (-640, -640)
        links.new(jit_sub.outputs["Vector"], jit_sc.inputs[0])
        jit_pos = nodes.new("ShaderNodeVectorMath")
        jit_pos.operation = "ADD"
        jit_pos.location = (-720, -480)
        links.new(geom.outputs["Position"], jit_pos.inputs[0])
        links.new(jit_sc.outputs["Vector"], jit_pos.inputs[1])

        sep_p = nodes.new("ShaderNodeSeparateXYZ")
        sep_p.location = (-580, -480)
        links.new(jit_pos.outputs["Vector"], sep_p.inputs[0])
        sep_pz = nodes.new("ShaderNodeSeparateXYZ")
        sep_pz.location = (-580, -340)
        links.new(geom.outputs["Position"], sep_pz.inputs[0])

        u_mr = nodes.new("ShaderNodeMapRange")
        u_mr.clamp = False
        u_mr.inputs["From Min"].default_value = float(sky_height_info["x0"])
        u_mr.inputs["From Max"].default_value = float(sky_height_info["x0"] + sky_height_info["dx"])
        u_mr.location = (-440, -420)
        links.new(sep_p.outputs["X"], u_mr.inputs["Value"])

        v_mr = nodes.new("ShaderNodeMapRange")
        v_mr.clamp = False
        v_mr.inputs["From Min"].default_value = float(sky_height_info["y0"])
        v_mr.inputs["From Max"].default_value = float(sky_height_info["y0"] + sky_height_info["dy"])
        v_mr.location = (-440, -600)
        links.new(sep_p.outputs["Y"], v_mr.inputs["Value"])

        uv_comb = nodes.new("ShaderNodeCombineXYZ")
        uv_comb.location = (-280, -500)
        links.new(u_mr.outputs["Result"], uv_comb.inputs["X"])
        links.new(v_mr.outputs["Result"], uv_comb.inputs["Y"])

        h_tex = nodes.new("ShaderNodeTexImage")
        h_tex.name = "Dolly | Snow SkyHeight"
        h_tex.image = sky_height_info["image"]
        h_tex.interpolation = "Closest"
        h_tex.extension = "EXTEND"
        h_tex.location = (-140, -500)
        links.new(uv_comb.outputs["Vector"], h_tex.inputs["Vector"])

        sky_z = nodes.new("ShaderNodeMath")
        sky_z.operation = "MULTIPLY_ADD"
        sky_z.inputs[1].default_value = float(sky_height_info["dz"])
        sky_z.inputs[2].default_value = float(sky_height_info["z0"])
        sky_z.location = (100, -500)
        links.new(h_tex.outputs["Color"], sky_z.inputs[0])

        occ_depth = nodes.new("ShaderNodeMath")
        occ_depth.operation = "SUBTRACT"
        occ_depth.location = (260, -500)
        links.new(sky_z.outputs[0], occ_depth.inputs[0])
        links.new(sep_pz.outputs["Z"], occ_depth.inputs[1])

        sky_vis = nodes.new("ShaderNodeMapRange")
        sky_vis.clamp = True
        sky_vis.inputs["From Min"].default_value = 0.35
        sky_vis.inputs["From Max"].default_value = 0.95
        sky_vis.inputs["To Min"].default_value = 1.0
        sky_vis.inputs["To Max"].default_value = 0.0
        sky_vis.location = (420, -500)
        links.new(occ_depth.outputs[0], sky_vis.inputs["Value"])

        sn_occ = nodes.new("ShaderNodeMath")
        sn_occ.operation = "MULTIPLY"
        sn_occ.location = (-140, 320)
        links.new(sn_base.outputs[0], sn_occ.inputs[0])
        links.new(sky_vis.outputs["Result"], sn_occ.inputs[1])
        sn_vis_sock = sn_occ.outputs[0]

        # Exclude Midtown Amber & Sapphire Patron Base interior courtyards (|Source Y| >= 5350u -> |bx| >= 136m)
        # where Deadlock keeps the Patron ritual platforms & approach stairs warm/clean with zero snow.
        if float(sky_height_info.get("dx", 0.0)) > 240.0:
            bx_abs = nodes.new("ShaderNodeMath")
            bx_abs.operation = "ABSOLUTE"
            bx_abs.location = (260, -320)
            links.new(sep_pz.outputs["X"], bx_abs.inputs[0])
            base_mask = nodes.new("ShaderNodeMapRange")
            base_mask.clamp = True
            base_mask.inputs["From Min"].default_value = 136.0
            base_mask.inputs["From Max"].default_value = 144.0
            base_mask.inputs["To Min"].default_value = 1.0
            base_mask.inputs["To Max"].default_value = 0.0
            base_mask.location = (420, -320)
            links.new(bx_abs.outputs[0], base_mask.inputs["Value"])
            sn_base_excl = nodes.new("ShaderNodeMath")
            sn_base_excl.operation = "MULTIPLY"
            sn_base_excl.location = (-40, 320)
            links.new(sn_vis_sock, sn_base_excl.inputs[0])
            links.new(base_mask.outputs["Result"], sn_base_excl.inputs[1])
            sn_vis_sock = sn_base_excl.outputs[0]

    sn_fac = nodes.new("ShaderNodeMath")
    sn_fac.operation = "MULTIPLY"
    sn_fac.use_clamp = True
    sn_fac.location = (40, 320)
    links.new(sn_vis_sock, sn_fac.inputs[0])
    links.new(ctrl.outputs["Winter Snow"], sn_fac.inputs[1])

    slush_mask = nodes.new("ShaderNodeMapRange")
    slush_mask.clamp = True
    slush_mask.inputs["From Min"].default_value = 0.06
    slush_mask.inputs["From Max"].default_value = 0.35
    slush_mask.location = (200, 180)
    links.new(sn_fac.outputs[0], slush_mask.inputs["Value"])

    snow_core = nodes.new("ShaderNodeMapRange")
    snow_core.clamp = True
    snow_core.inputs["From Min"].default_value = 0.28
    snow_core.inputs["From Max"].default_value = 0.72
    snow_core.location = (200, 360)
    links.new(sn_fac.outputs[0], snow_core.inputs["Value"])

    # Balanced crisp winter snow linear albedo calibrated directly against Midtown Broadway,
    # West Lane, East Lane, and Amber Base snow:
    #   Slush: [0.298039, 0.345098, 0.419608] sRGB -> (0.0723, 0.0976, 0.1470) linear
    #   Snow:  calibrated crisp icy-blue winter snow -> (0.390, 0.480, 0.820) linear
    slush_col = nodes.new("ShaderNodeMix")
    slush_col.data_type = "RGBA"
    slush_col.inputs[7].default_value = (0.0723, 0.0976, 0.1470, 1.0)
    slush_col.location = (400, 160)
    links.new(slush_mask.outputs["Result"], slush_col.inputs[0])
    links.new(inp.outputs["Albedo"], slush_col.inputs[6])

    snow_col = nodes.new("ShaderNodeMix")
    snow_col.data_type = "RGBA"
    snow_col.inputs[7].default_value = (0.455, 0.515, 0.835, 1.0)
    snow_col.location = (600, 200)
    links.new(snow_core.outputs["Result"], snow_col.inputs[0])
    links.new(slush_col.outputs[2], snow_col.inputs[6])

    r_slush = nodes.new("ShaderNodeMix")
    r_slush.data_type = "FLOAT"
    r_slush.inputs["B"].default_value = 0.08
    r_slush.location = (400, -40)
    links.new(slush_mask.outputs["Result"], r_slush.inputs["Factor"])
    links.new(inp.outputs["Roughness"], r_slush.inputs["A"])

    r_snow = nodes.new("ShaderNodeMix")
    r_snow.data_type = "FLOAT"
    r_snow.inputs["B"].default_value = 0.78
    r_snow.location = (600, -40)
    links.new(snow_core.outputs["Result"], r_snow.inputs["Factor"])
    links.new(r_slush.outputs["Result"], r_snow.inputs["A"])

    m_snow = nodes.new("ShaderNodeMix")
    m_snow.data_type = "FLOAT"
    m_snow.inputs["B"].default_value = 0.0
    m_snow.location = (600, -220)
    links.new(snow_core.outputs["Result"], m_snow.inputs["Factor"])
    links.new(inp.outputs["Metallic"], m_snow.inputs["A"])

    links.new(snow_col.outputs[2], out.inputs["Albedo"])
    links.new(r_snow.outputs["Result"], out.inputs["Roughness"])
    links.new(m_snow.outputs["Result"], out.inputs["Metallic"])
    links.new(snow_core.outputs["Result"], out.inputs["Snow Factor"])
    return group


def _load_lightmap_exr(lightmap_dc_exr: str, max_size: int = 0):
    """Load Source 2 baked irradiance EXR (native 8K half-float by default to avoid island bleed)."""
    import bpy

    src = Path(lightmap_dc_exr)
    if not src.is_file():
        return None, (0, 0)
    target = src
    if max_size > 0:
        cached = src.with_name(f"{src.stem}_{max_size}.exr")
        if cached.is_file() and cached.stat().st_size > 0:
            target = cached
        else:
            raw_img = bpy.data.images.load(str(src), check_existing=False)
            w, h = int(raw_img.size[0]), int(raw_img.size[1])
            if max(w, h) > max_size:
                scale = float(max_size) / float(max(w, h))
                nw = max(64, int(round(w * scale)))
                nh = max(64, int(round(h * scale)))
                raw_img.scale(nw, nh)
                raw_img.file_format = "OPEN_EXR"
                raw_img.filepath_raw = str(cached)
                raw_img.save()
                bpy.data.images.remove(raw_img)
                if cached.is_file() and cached.stat().st_size > 0:
                    target = cached
            else:
                if hasattr(raw_img, "use_half_precision"):
                    raw_img.use_half_precision = True
                try:
                    raw_img.colorspace_settings.name = "Linear Rec.709"
                except TypeError:
                    pass
                return raw_img, (w, h)

    dc_img = bpy.data.images.load(str(target), check_existing=True)
    if hasattr(dc_img, "use_half_precision"):
        dc_img.use_half_precision = True
    try:
        dc_img.colorspace_settings.name = "Linear Rec.709"
    except TypeError:
        pass
    return dc_img, (int(dc_img.size[0]), int(dc_img.size[1]))


def _load_lightmap_lum_png(lightmap_lum_png: str, max_size: int = 0):
    """Load Source 2 SH2 directional luminance PNG (native 8K by default for crisp normal relief)."""
    import bpy

    if not lightmap_lum_png:
        return None
    src = Path(lightmap_lum_png)
    if not src.is_file():
        return None
    target = src
    if max_size > 0:
        cached = src.with_name(f"{src.stem}_{max_size}.png")
        if cached.is_file() and cached.stat().st_size > 0:
            target = cached
        else:
            raw_img = bpy.data.images.load(str(src), check_existing=False)
            w, h = int(raw_img.size[0]), int(raw_img.size[1])
            if max(w, h) > max_size:
                scale = float(max_size) / float(max(w, h))
                raw_img.scale(max(64, int(round(w * scale))), max(64, int(round(h * scale))))
                raw_img.file_format = "PNG"
                raw_img.filepath_raw = str(cached)
                raw_img.save()
                bpy.data.images.remove(raw_img)
                if cached.is_file() and cached.stat().st_size > 0:
                    target = cached
            else:
                try:
                    raw_img.colorspace_settings.name = "Non-Color"
                except TypeError:
                    pass
                return raw_img
    img = bpy.data.images.load(str(target), check_existing=True)
    try:
        img.colorspace_settings.name = "Non-Color"
    except TypeError:
        pass
    return img


def _create_source2_baked_sh2_group(ctrl_group, *, has_lum: bool = True):
    """Clean-room reusable ``Dolly | Source 2 BakedSH2`` lightmap integrator node group.

    Replaces ~30 loose math nodes per map material with a single clean node in the Shading tab:
      - Evaluates Source 2 directional SH2 irradiance (DC + optional LUM normal dot)
      - Keeps live Specular, Glossy, Coat, and mirror Metallic reflections intact
      - Uses single linear ``(1 - Metallic)`` attenuation (plus wide-lobe rough-metal SH2 bounce)
      - Auto-falls back to live BSDF on unbaked black texels (``max(DC.rgb) < 0.004``)
      - Preserves existing ``F_SELF_ILLUM`` emission additively
    """
    import bpy

    name = "Dolly | Source 2 BakedSH2" if has_lum else "Dolly | Source 2 BakedSH2 (DC)"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing

    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    for sname, stype, dval in (
        ("Albedo", "NodeSocketColor", (0.5, 0.5, 0.5, 1.0)),
        ("Roughness", "NodeSocketFloat", 0.5),
        ("Metallic", "NodeSocketFloat", 0.0),
        ("Normal", "NodeSocketVector", (0.0, 0.0, 0.0)),
        ("SH2 DC", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0)),
        ("SH2 LUM", "NodeSocketColor", (0.5, 0.5, 1.0, 1.0)),
        ("Orig Emission", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0)),
        ("Orig Emission Strength", "NodeSocketFloat", 0.0),
    ):
        sk = group.interface.new_socket(name=sname, in_out="INPUT", socket_type=stype)
        sk.default_value = dval
    group.interface.new_socket(name="Base Color", in_out="OUTPUT", socket_type="NodeSocketColor")
    group.interface.new_socket(name="Emission Color", in_out="OUTPUT", socket_type="NodeSocketColor")
    group.interface.new_socket(name="Emission Strength", in_out="OUTPUT", socket_type="NodeSocketFloat")

    nt = group
    inp = nt.nodes.new("NodeGroupInput")
    inp.location = (-1320, 0)
    out = nt.nodes.new("NodeGroupOutput")
    out.location = (1380, 0)

    ctrl = nt.nodes.new("ShaderNodeGroup")
    ctrl.node_tree = ctrl_group
    ctrl.location = (-1040, -520)

    # Resolve Normal (fallback to Geometry.Normal when caller leaves Normal unlinked 0-vector).
    geom = nt.nodes.new("ShaderNodeNewGeometry")
    geom.location = (-1040, -180)
    n_len = nt.nodes.new("ShaderNodeVectorMath")
    n_len.operation = "LENGTH"
    n_len.location = (-860, -120)
    nt.links.new(inp.outputs["Normal"], n_len.inputs[0])
    has_n = nt.nodes.new("ShaderNodeMath")
    has_n.operation = "GREATER_THAN"
    has_n.inputs[1].default_value = 0.001
    has_n.location = (-680, -120)
    nt.links.new(n_len.outputs["Value"], has_n.inputs[0])
    n_sel = nt.nodes.new("ShaderNodeMix")
    n_sel.data_type = "VECTOR"
    n_sel.location = (-500, -120)
    nt.links.new(has_n.outputs[0], n_sel.inputs["Factor"])
    nt.links.new(geom.outputs["Normal"], n_sel.inputs["A"])
    nt.links.new(inp.outputs["Normal"], n_sel.inputs["B"])
    nrm_sock = n_sel.outputs["Result"]

    if has_lum:
        s2 = nt.nodes.new("ShaderNodeVectorMath")
        s2.operation = "SCALE"
        s2.inputs[3].default_value = 2.0
        s2.location = (-860, -380)
        nt.links.new(inp.outputs["SH2 LUM"], s2.inputs[0])

        sub1 = nt.nodes.new("ShaderNodeVectorMath")
        sub1.operation = "SUBTRACT"
        sub1.inputs[1].default_value = (1.0, 1.0, 1.0)
        sub1.location = (-680, -380)
        nt.links.new(s2.outputs["Vector"], sub1.inputs[0])

        sep_l = nt.nodes.new("ShaderNodeSeparateXYZ")
        sep_l.location = (-500, -380)
        nt.links.new(sub1.outputs["Vector"], sep_l.inputs[0])

        neg_x = nt.nodes.new("ShaderNodeMath")
        neg_x.operation = "MULTIPLY"
        neg_x.inputs[1].default_value = -1.0
        neg_x.location = (-320, -340)
        nt.links.new(sep_l.outputs["X"], neg_x.inputs[0])

        comb_dir = nt.nodes.new("ShaderNodeCombineXYZ")
        comb_dir.location = (-160, -380)
        nt.links.new(neg_x.outputs[0], comb_dir.inputs["X"])
        nt.links.new(sep_l.outputs["Z"], comb_dir.inputs["Y"])
        nt.links.new(sep_l.outputs["Y"], comb_dir.inputs["Z"])

        ndot = nt.nodes.new("ShaderNodeVectorMath")
        ndot.operation = "DOT_PRODUCT"
        ndot.location = (20, -340)
        nt.links.new(comb_dir.outputs["Vector"], ndot.inputs[0])
        nt.links.new(nrm_sock, ndot.inputs[1])

        sh_ma = nt.nodes.new("ShaderNodeMath")
        sh_ma.operation = "MULTIPLY_ADD"
        sh_ma.inputs[1].default_value = 0.5641896
        sh_ma.inputs[2].default_value = 0.2820948
        sh_ma.location = (180, -340)
        nt.links.new(ndot.outputs["Value"], sh_ma.inputs[0])

        sh_cl = nt.nodes.new("ShaderNodeMath")
        sh_cl.operation = "MAXIMUM"
        sh_cl.inputs[1].default_value = 0.04
        sh_cl.location = (340, -340)
        nt.links.new(sh_ma.outputs[0], sh_cl.inputs[0])

        sh_gain = nt.nodes.new("ShaderNodeMath")
        sh_gain.operation = "MULTIPLY"
        sh_gain.location = (500, -340)
        nt.links.new(sh_cl.outputs[0], sh_gain.inputs[0])
        nt.links.new(ctrl.outputs["Baked Gain"], sh_gain.inputs[1])
        irrad_scale_sock = sh_gain.outputs[0]
    else:
        sh0 = nt.nodes.new("ShaderNodeMath")
        sh0.operation = "MULTIPLY"
        sh0.inputs[0].default_value = 0.2820948
        sh0.location = (500, -340)
        nt.links.new(ctrl.outputs["Baked Gain"], sh0.inputs[1])
        irrad_scale_sock = sh0.outputs[0]

    irrad = nt.nodes.new("ShaderNodeVectorMath")
    irrad.operation = "SCALE"
    irrad.location = (660, -240)
    nt.links.new(inp.outputs["SH2 DC"], irrad.inputs[0])
    nt.links.new(irrad_scale_sock, irrad.inputs[3])

    # Diffuse + brushed-metal wide-lobe SH2 weight: max(1 - Metallic, Metallic * Roughness^2 * 0.65).
    one_m = nt.nodes.new("ShaderNodeMath")
    one_m.operation = "SUBTRACT"
    one_m.inputs[0].default_value = 1.0
    one_m.use_clamp = True
    one_m.location = (180, -560)
    nt.links.new(inp.outputs["Metallic"], one_m.inputs[1])

    r_sq = nt.nodes.new("ShaderNodeMath")
    r_sq.operation = "MULTIPLY"
    r_sq.location = (180, -720)
    nt.links.new(inp.outputs["Roughness"], r_sq.inputs[0])
    nt.links.new(inp.outputs["Roughness"], r_sq.inputs[1])

    rm_b = nt.nodes.new("ShaderNodeMath")
    rm_b.operation = "MULTIPLY"
    rm_b.location = (340, -720)
    nt.links.new(inp.outputs["Metallic"], rm_b.inputs[0])
    nt.links.new(r_sq.outputs[0], rm_b.inputs[1])

    rm_s = nt.nodes.new("ShaderNodeMath")
    rm_s.operation = "MULTIPLY"
    rm_s.inputs[1].default_value = 0.65
    rm_s.location = (500, -720)
    nt.links.new(rm_b.outputs[0], rm_s.inputs[0])

    sh2_w = nt.nodes.new("ShaderNodeMath")
    sh2_w.operation = "MAXIMUM"
    sh2_w.use_clamp = True
    sh2_w.location = (660, -560)
    nt.links.new(one_m.outputs[0], sh2_w.inputs[0])
    nt.links.new(rm_s.outputs[0], sh2_w.inputs[1])

    irrad_d = nt.nodes.new("ShaderNodeVectorMath")
    irrad_d.operation = "SCALE"
    irrad_d.location = (820, -280)
    nt.links.new(irrad.outputs["Vector"], irrad_d.inputs[0])
    nt.links.new(sh2_w.outputs[0], irrad_d.inputs[3])

    albedo_mul = nt.nodes.new("ShaderNodeMix")
    albedo_mul.data_type = "RGBA"
    albedo_mul.blend_type = "MULTIPLY"
    albedo_mul.inputs[0].default_value = 1.0
    albedo_mul.location = (980, -220)
    nt.links.new(inp.outputs["Albedo"], albedo_mul.inputs[6])
    nt.links.new(irrad_d.outputs["Vector"], albedo_mul.inputs[7])

    # Auto-fallback for unbaked black texels in sh2_dc (max(DC.rgb) < 0.004 -> live BSDF).
    sep_dc = nt.nodes.new("ShaderNodeSeparateColor")
    sep_dc.location = (-860, 220)
    nt.links.new(inp.outputs["SH2 DC"], sep_dc.inputs["Color"])
    dc_rg = nt.nodes.new("ShaderNodeMath")
    dc_rg.operation = "MAXIMUM"
    dc_rg.location = (-680, 220)
    nt.links.new(sep_dc.outputs["Red"], dc_rg.inputs[0])
    nt.links.new(sep_dc.outputs["Green"], dc_rg.inputs[1])
    dc_max = nt.nodes.new("ShaderNodeMath")
    dc_max.operation = "MAXIMUM"
    dc_max.location = (-500, 220)
    nt.links.new(dc_rg.outputs[0], dc_max.inputs[0])
    nt.links.new(sep_dc.outputs["Blue"], dc_max.inputs[1])
    dc_valid = nt.nodes.new("ShaderNodeMapRange")
    dc_valid.clamp = True
    dc_valid.inputs["From Min"].default_value = 0.004
    dc_valid.inputs["From Max"].default_value = 0.028
    dc_valid.inputs["To Min"].default_value = 0.0
    dc_valid.inputs["To Max"].default_value = 1.0
    dc_valid.location = (-320, 220)
    nt.links.new(dc_max.outputs[0], dc_valid.inputs["Value"])

    eff_mix_0 = nt.nodes.new("ShaderNodeMath")
    eff_mix_0.operation = "MULTIPLY"
    eff_mix_0.use_clamp = True
    eff_mix_0.location = (500, 180)
    nt.links.new(ctrl.outputs["Baked Mix"], eff_mix_0.inputs[0])
    nt.links.new(dc_valid.outputs["Result"], eff_mix_0.inputs[1])

    eff_mix = nt.nodes.new("ShaderNodeMath")
    eff_mix.operation = "MULTIPLY"
    eff_mix.use_clamp = True
    eff_mix.location = (660, 180)
    nt.links.new(eff_mix_0.outputs[0], eff_mix.inputs[0])
    nt.links.new(one_m.outputs[0], eff_mix.inputs[1])

    # Low-DC pixels (e.g. East Lane Park snow where direct illumination comes from stationary
    # directlight=3 floodlights instead of sh2_dc) keep stronger live diffuse (0.48) while
    # richly baked areas (DC >= 0.28) keep 0.20 live diffuse so baked lightmaps never double-light.
    dc_atten = nt.nodes.new("ShaderNodeMapRange")
    dc_atten.clamp = True
    dc_atten.inputs["From Min"].default_value = 0.04
    dc_atten.inputs["From Max"].default_value = 0.28
    dc_atten.inputs["To Min"].default_value = -0.52
    dc_atten.inputs["To Max"].default_value = -0.74
    dc_atten.location = (660, 340)
    nt.links.new(dc_max.outputs[0], dc_atten.inputs["Value"])

    live_diff_scale = nt.nodes.new("ShaderNodeMath")
    live_diff_scale.operation = "MULTIPLY_ADD"
    live_diff_scale.inputs[2].default_value = 1.0
    live_diff_scale.use_clamp = True
    live_diff_scale.location = (820, 180)
    nt.links.new(eff_mix.outputs[0], live_diff_scale.inputs[0])
    nt.links.new(dc_atten.outputs["Result"], live_diff_scale.inputs[1])

    live_f0_scale = nt.nodes.new("ShaderNodeMix")
    live_f0_scale.data_type = "FLOAT"
    live_f0_scale.inputs["B"].default_value = 1.0
    live_f0_scale.location = (980, 180)
    nt.links.new(inp.outputs["Metallic"], live_f0_scale.inputs["Factor"])
    nt.links.new(live_diff_scale.outputs[0], live_f0_scale.inputs["A"])

    bc_att = nt.nodes.new("ShaderNodeVectorMath")
    bc_att.operation = "SCALE"
    bc_att.location = (1160, 180)
    nt.links.new(inp.outputs["Albedo"], bc_att.inputs[0])
    nt.links.new(live_f0_scale.outputs["Result"], bc_att.inputs[3])
    nt.links.new(bc_att.outputs["Vector"], out.inputs["Base Color"])

    baked_em_raw = nt.nodes.new("ShaderNodeVectorMath")
    baked_em_raw.operation = "SCALE"
    baked_em_raw.location = (940, -400)
    nt.links.new(albedo_mul.outputs[2], baked_em_raw.inputs[0])
    nt.links.new(eff_mix_0.outputs[0], baked_em_raw.inputs[3])

    # Gate baked lightmap emission to camera & glossy rays plus subtle 0.25x 1st-bounce diffuse
    # so Cycles un-lightmapped props/heroes still pick up snow/wall bounce without multi-bounce GI blowout.
    lp_sh2 = nt.nodes.new("ShaderNodeLightPath")
    lp_sh2.location = (760, -720)
    lp_d1 = nt.nodes.new("ShaderNodeMath")
    lp_d1.operation = "LESS_THAN"
    lp_d1.inputs[1].default_value = 1.5
    lp_d1.location = (860, -820)
    nt.links.new(lp_sh2.outputs["Diffuse Depth"], lp_d1.inputs[0])
    lp_diff_b = nt.nodes.new("ShaderNodeMath")
    lp_diff_b.operation = "MULTIPLY"
    lp_diff_b.location = (940, -820)
    nt.links.new(lp_sh2.outputs["Is Diffuse Ray"], lp_diff_b.inputs[0])
    nt.links.new(lp_d1.outputs[0], lp_diff_b.inputs[1])
    lp_diff_s = nt.nodes.new("ShaderNodeMath")
    lp_diff_s.operation = "MULTIPLY"
    lp_diff_s.inputs[1].default_value = 0.25
    lp_diff_s.location = (1020, -820)
    nt.links.new(lp_diff_b.outputs[0], lp_diff_s.inputs[0])
    lp_gl_d = nt.nodes.new("ShaderNodeMath")
    lp_gl_d.operation = "MAXIMUM"
    lp_gl_d.location = (960, -740)
    nt.links.new(lp_sh2.outputs["Is Glossy Ray"], lp_gl_d.inputs[0])
    nt.links.new(lp_diff_s.outputs[0], lp_gl_d.inputs[1])
    lp_sh2_vis = nt.nodes.new("ShaderNodeMath")
    lp_sh2_vis.operation = "MAXIMUM"
    lp_sh2_vis.location = (1040, -680)
    nt.links.new(lp_sh2.outputs["Is Camera Ray"], lp_sh2_vis.inputs[0])
    nt.links.new(lp_gl_d.outputs[0], lp_sh2_vis.inputs[1])
    baked_em = nt.nodes.new("ShaderNodeVectorMath")
    baked_em.operation = "SCALE"
    baked_em.location = (1060, -400)
    nt.links.new(baked_em_raw.outputs["Vector"], baked_em.inputs[0])
    nt.links.new(lp_sh2_vis.outputs[0], baked_em.inputs[3])

    orig_em_scaled = nt.nodes.new("ShaderNodeVectorMath")
    orig_em_scaled.operation = "SCALE"
    orig_em_scaled.location = (1000, -580)
    nt.links.new(inp.outputs["Orig Emission"], orig_em_scaled.inputs[0])
    nt.links.new(inp.outputs["Orig Emission Strength"], orig_em_scaled.inputs[3])

    em_sum = nt.nodes.new("ShaderNodeVectorMath")
    em_sum.operation = "ADD"
    em_sum.location = (1180, -440)
    nt.links.new(baked_em.outputs["Vector"], em_sum.inputs[0])
    nt.links.new(orig_em_scaled.outputs["Vector"], em_sum.inputs[1])
    nt.links.new(em_sum.outputs["Vector"], out.inputs["Emission Color"])

    one_const = nt.nodes.new("ShaderNodeValue")
    one_const.outputs[0].default_value = 1.0
    one_const.location = (1180, -620)
    nt.links.new(one_const.outputs[0], out.inputs["Emission Strength"])
    return group


def _snap_floating_overlays_to_walls(scene, map_col) -> int:
    """Snap Source 2 ``citadel_overlay.vfx`` graffiti/decals that float 0.015-0.52m off walls flush.

    Source 2's world export places some wall graffiti overlays ~0.394m in front of their wall/booth
    meshes (relying on runtime depth-buffer projection). Raycasting each vertex along its reversed
    normal against non-overlay map meshes snaps floating graffiti flush at 4mm (zero floating, zero
    z-fighting) without disturbing decals already flush (<15mm) or freestanding signs (>52cm).
    """
    import bpy
    from mathutils import Vector

    overlay_objs = []
    for obj in list(map_col.all_objects):
        if obj.type != "MESH" or not obj.data or not obj.material_slots or len(obj.data.vertices) == 0:
            continue
        is_ov = False
        for s in obj.material_slots:
            mat = s.material
            if mat is None:
                continue
            v = mat.get("vmat") if hasattr(mat, "get") else None
            sh = ""
            if isinstance(v, dict) or hasattr(v, "to_dict"):
                vd = v.to_dict() if hasattr(v, "to_dict") else dict(v)
                sh = str(vd.get("ShaderName", "")).casefold()
            ml = mat.name.casefold()
            if "overlay" in sh or "decal" in sh or "graffiti" in ml:
                is_ov = True
                break
        if is_ov:
            overlay_objs.append(obj)

    if not overlay_objs:
        return 0

    prev_hidden = [o.hide_viewport for o in overlay_objs]
    for o in overlay_objs:
        o.hide_viewport = True
    bpy.context.view_layer.update()
    depsgraph = bpy.context.evaluated_depsgraph_get()

    snapped_meshes = 0
    for obj in overlay_objs:
        me = obj.data
        mw = obj.matrix_world
        inv_mw = mw.inverted()
        rot_3 = mw.to_3x3()
        hits_per_v: list[tuple[int, float, Vector, Vector]] = []
        missed_v: list[tuple[int, Vector, Vector]] = []
        for idx_v, v in enumerate(me.vertices):
            wn = rot_3 @ v.normal
            if wn.length < 1e-4:
                continue
            wn.normalize()
            wp = mw @ v.co
            ok, loc, hit_nrm, _fi, hit_obj, _mat = scene.ray_cast(
                depsgraph, wp + wn * 0.02, -wn, distance=0.55
            )
            if ok and hit_obj is not None:
                dist = (loc - wp).length
                if 0.015 <= dist <= 0.52:
                    hn = hit_nrm.normalized() if hit_nrm.length > 1e-4 else wn
                    if hn.dot(wn) < 0.0:
                        hn = -hn
                    hits_per_v.append((idx_v, dist, loc, hn))
            else:
                missed_v.append((idx_v, wp, wn))
        if not hits_per_v:
            continue
        for idx_v, _dist, loc, hn in hits_per_v:
            me.vertices[idx_v].co = inv_mw @ (loc + hn * 0.004)
        # Vertices overhanging an archway/doorway inherit the mesh's median wall-snap offset so flat
        # graffiti quads stay flush and never slant across cutouts!
        if missed_v:
            dists_sorted = sorted(h[1] for h in hits_per_v)
            med_dist = dists_sorted[len(dists_sorted) // 2]
            shift = max(0.0, med_dist - 0.004)
            for idx_v, wp, wn in missed_v:
                me.vertices[idx_v].co = inv_mw @ (wp - wn * shift)
        me.update()
        snapped_meshes += 1

    for o, was_h in zip(overlay_objs, prev_hidden):
        o.hide_viewport = was_h
    bpy.context.view_layer.update()
    return snapped_meshes


def _verify_indoor_probe_sky_occlusion(
    scene,
    map_col,
    is_indoor_shot: bool,
    *,
    world_dir: Path | None = None,
) -> bool:
    """Confirm an indoor probe shot truly has a solid roof overhead (not an outdoor park under trees).

    Outdoor courtyards like East Lane Park sit inside compact light-probe volumes beneath tree canopies;
    if upward sky rays (ignoring foliage/wires/overlays) hit open sky, restore the bright outdoor skybox
    HDRI on World Diffuse & Glossy IBL so outdoor snow & foliage match in-game brightness.
    Consults the cached 1024x1024 unculled roof sky-heightmap first so frustum-culled cathedral vaults
    (e.g. Sapphire Base Approach) stay strictly indoor.
    """
    import bpy
    from mathutils import Vector

    if not is_indoor_shot or scene.camera is None:
        return is_indoor_shot

    cam_pos = scene.camera.matrix_world.translation
    # 1. Check the unculled full-map roof heightmap first (handles frustum-culled cathedral roofs!).
    if world_dir is not None:
        for cand_res in (1024, 512):
            h_png = world_dir / f"snow_skyheight_{cand_res}.png"
            h_json = world_dir / f"snow_skyheight_{cand_res}.json"
            if h_png.is_file() and h_json.is_file():
                try:
                    import numpy as np

                    meta = json.loads(h_json.read_text(encoding="utf-8"))
                    u = (float(cam_pos.x) - float(meta["x0"])) / max(1e-4, float(meta["dx"]))
                    v = (float(cam_pos.y) - float(meta["y0"])) / max(1e-4, float(meta["dy"]))
                    if 0.0 <= u <= 1.0 and 0.0 <= v <= 1.0:
                        tmp_h = bpy.data.images.load(str(h_png), check_existing=False)
                        try:
                            try:
                                tmp_h.colorspace_settings.name = "Non-Color"
                            except TypeError:
                                pass
                            rw, rh = int(tmp_h.size[0]), int(tmp_h.size[1])
                            if rw > 0 and rh > 0:
                                px = np.empty(rw * rh * 4, dtype=np.float32)
                                tmp_h.pixels.foreach_get(px)
                                ix = max(0, min(rw - 1, int(u * rw)))
                                iy = max(0, min(rh - 1, int(v * rh)))
                                sky_z = float(meta["z0"]) + float(px[(iy * rw + ix) * 4]) * float(meta["dz"])
                                if (sky_z - float(cam_pos.z)) > 2.0:
                                    return True
                        finally:
                            bpy.data.images.remove(tmp_h)
                except Exception:
                    pass
                break

    skip_tokens = (
        "overlay", "decal", "glass", "parallax", "sky", "wire", "cable",
        "foliage", "leaf", "leaves", "tree", "shrub", "bush", "stringlight", "zipline",
    )
    hidden = []
    for o in list(map_col.all_objects):
        if o.type != "MESH" or not o.data or o.hide_viewport:
            continue
        nm = o.name.casefold()
        ms = " ".join(s.material.name.casefold() for s in o.material_slots if s.material is not None)
        if any(t in nm or t in ms for t in skip_tokens):
            o.hide_viewport = True
            hidden.append(o)

    bpy.context.view_layer.update()
    dg = bpy.context.evaluated_depsgraph_get()
    dirs = (
        Vector((0.0, 0.0, 1.0)),
        Vector((0.20, 0.0, 0.98)).normalized(),
        Vector((-0.20, 0.0, 0.98)).normalized(),
        Vector((0.0, 0.20, 0.98)).normalized(),
        Vector((0.0, -0.20, 0.98)).normalized(),
    )
    zenith_open = False
    open_sky_hits = 0
    try:
        for i_d, d in enumerate(dirs):
            ok, _loc, _nrm, _fi, _ho, _mat = scene.ray_cast(dg, cam_pos + d * 0.25, d, distance=160.0)
            if not ok:
                if i_d == 0:
                    zenith_open = True
                open_sky_hits += 1
    finally:
        for o in hidden:
            o.hide_viewport = False
        bpy.context.view_layer.update()

    # Require ALL 5 upward rays (zenith + 11.5 deg cone) to see open sky with zero roof hits so
    # roofed underpasses with frustum-culled overhead decks (like Secret Shop) stay strictly indoor.
    if not zenith_open or open_sky_hits < 5:
        return True

    # Outdoor courtyard falsely tagged as indoor probe: restore World Diffuse/Glossy IBL to skybox!
    world = scene.world
    if world is not None and world.use_nodes and world.node_tree:
        nt = world.node_tree
        bg_ibl = next((n for n in nt.nodes if n.type == "BACKGROUND" and n.label == "Sky Diffuse IBL"), None)
        bg_glossy = next((n for n in nt.nodes if n.type == "BACKGROUND" and n.label == "Sky Glossy Reflection"), None)
        bg_cam = next((n for n in nt.nodes if n.type == "BACKGROUND" and n.label == "Visible Skybox"), None)
        if bg_cam is not None and bg_cam.inputs["Color"].is_linked:
            sky_sock = bg_cam.inputs["Color"].links[0].from_socket
            if bg_ibl is not None:
                nt.links.new(sky_sock, bg_ibl.inputs["Color"])
                bg_ibl.inputs["Strength"].default_value = 0.85
                scene["dolly_sky_strength"] = 0.85
            if bg_glossy is not None:
                nt.links.new(sky_sock, bg_glossy.inputs["Color"])
                bg_glossy.inputs["Strength"].default_value = 1.95
                scene["dolly_sky_glossy_strength"] = 1.95
    return False


def _create_local_light_probe_group(ctrl_group):
    """Clean-room reusable ``Dolly | Local Light Probe`` group for un-lightmapped map props & decals.

    Mirrors Source 2's ``env_combined_light_probe_volume`` bounce on dynamic/static props that lack
    UV2 lightmaps (Curiosity Shop stalls, Secret Shop, wall graffiti, park shrubs, water towers):
    driven by the same ``dolly_baked_light_mix`` and ``dolly_baked_light_gain`` sliders, preserving
    metallic reflections and existing ``F_SELF_ILLUM`` emission additively.
    """
    import bpy

    name = "Dolly | Local Light Probe"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing

    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    for sname, stype, dval in (
        ("Albedo", "NodeSocketColor", (0.5, 0.5, 0.5, 1.0)),
        ("Metallic", "NodeSocketFloat", 0.0),
        ("Roughness", "NodeSocketFloat", 0.5),
        ("Probe DC", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0)),
        ("Orig Emission", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0)),
        ("Orig Emission Strength", "NodeSocketFloat", 0.0),
    ):
        sk = group.interface.new_socket(name=sname, in_out="INPUT", socket_type=stype)
        sk.default_value = dval
    group.interface.new_socket(name="Base Color", in_out="OUTPUT", socket_type="NodeSocketColor")
    group.interface.new_socket(name="Emission Color", in_out="OUTPUT", socket_type="NodeSocketColor")
    group.interface.new_socket(name="Emission Strength", in_out="OUTPUT", socket_type="NodeSocketFloat")

    nt = group
    inp = nt.nodes.new("NodeGroupInput")
    inp.location = (-920, 0)
    out = nt.nodes.new("NodeGroupOutput")
    out.location = (860, 0)

    ctrl = nt.nodes.new("ShaderNodeGroup")
    ctrl.node_tree = ctrl_group
    ctrl.location = (-680, -300)

    one_m = nt.nodes.new("ShaderNodeMath")
    one_m.operation = "SUBTRACT"
    one_m.inputs[0].default_value = 1.0
    one_m.use_clamp = True
    one_m.location = (-420, -140)
    nt.links.new(inp.outputs["Metallic"], one_m.inputs[1])

    # Brushed/weathered metals (Roughness >= 0.35) pick up wide-lobe local street bounce
    # (Metallic * Roughness^2 * 0.55) while mirror chrome stays crisp specular reflection.
    r_sq = nt.nodes.new("ShaderNodeMath")
    r_sq.operation = "MULTIPLY"
    r_sq.location = (-620, -480)
    nt.links.new(inp.outputs["Roughness"], r_sq.inputs[0])
    nt.links.new(inp.outputs["Roughness"], r_sq.inputs[1])

    rm_b = nt.nodes.new("ShaderNodeMath")
    rm_b.operation = "MULTIPLY"
    rm_b.location = (-460, -480)
    nt.links.new(inp.outputs["Metallic"], rm_b.inputs[0])
    nt.links.new(r_sq.outputs[0], rm_b.inputs[1])

    rm_s = nt.nodes.new("ShaderNodeMath")
    rm_s.operation = "MULTIPLY"
    rm_s.inputs[1].default_value = 0.55
    rm_s.location = (-300, -480)
    nt.links.new(rm_b.outputs[0], rm_s.inputs[0])

    sh2_w = nt.nodes.new("ShaderNodeMath")
    sh2_w.operation = "MAXIMUM"
    sh2_w.use_clamp = True
    sh2_w.location = (-160, -400)
    nt.links.new(one_m.outputs[0], sh2_w.inputs[0])
    nt.links.new(rm_s.outputs[0], sh2_w.inputs[1])

    # Probe irradiance = Probe_DC * Y00(0.282095) * Baked_Gain * 1.50 * sh2_w * Baked_Mix.
    g_mul = nt.nodes.new("ShaderNodeMath")
    g_mul.operation = "MULTIPLY"
    g_mul.inputs[1].default_value = 0.2820948 * 1.50
    g_mul.location = (-420, -340)
    nt.links.new(ctrl.outputs["Baked Gain"], g_mul.inputs[0])

    w1 = nt.nodes.new("ShaderNodeMath")
    w1.operation = "MULTIPLY"
    w1.location = (-220, -260)
    nt.links.new(g_mul.outputs[0], w1.inputs[0])
    nt.links.new(sh2_w.outputs[0], w1.inputs[1])

    w2 = nt.nodes.new("ShaderNodeMath")
    w2.operation = "MULTIPLY"
    w2.location = (-40, -260)
    nt.links.new(w1.outputs[0], w2.inputs[0])
    nt.links.new(ctrl.outputs["Baked Mix"], w2.inputs[1])

    irrad = nt.nodes.new("ShaderNodeVectorMath")
    irrad.operation = "SCALE"
    irrad.location = (160, -220)
    nt.links.new(inp.outputs["Probe DC"], irrad.inputs[0])
    nt.links.new(w2.outputs[0], irrad.inputs[3])

    alb_mul = nt.nodes.new("ShaderNodeMix")
    alb_mul.data_type = "RGBA"
    alb_mul.blend_type = "MULTIPLY"
    alb_mul.inputs[0].default_value = 1.0
    alb_mul.location = (360, -180)
    nt.links.new(inp.outputs["Albedo"], alb_mul.inputs[6])
    nt.links.new(irrad.outputs["Vector"], alb_mul.inputs[7])

    orig_em = nt.nodes.new("ShaderNodeVectorMath")
    orig_em.operation = "SCALE"
    orig_em.location = (360, -380)
    nt.links.new(inp.outputs["Orig Emission"], orig_em.inputs[0])
    nt.links.new(inp.outputs["Orig Emission Strength"], orig_em.inputs[3])

    lp_pr = nt.nodes.new("ShaderNodeLightPath")
    lp_pr.location = (220, -560)
    lp_pr_vis = nt.nodes.new("ShaderNodeMath")
    lp_pr_vis.operation = "MAXIMUM"
    lp_pr_vis.location = (360, -560)
    nt.links.new(lp_pr.outputs["Is Camera Ray"], lp_pr_vis.inputs[0])
    nt.links.new(lp_pr.outputs["Is Glossy Ray"], lp_pr_vis.inputs[1])
    probe_em = nt.nodes.new("ShaderNodeVectorMath")
    probe_em.operation = "SCALE"
    probe_em.location = (470, -180)
    nt.links.new(alb_mul.outputs[2], probe_em.inputs[0])
    nt.links.new(lp_pr_vis.outputs[0], probe_em.inputs[3])

    em_sum = nt.nodes.new("ShaderNodeVectorMath")
    em_sum.operation = "ADD"
    em_sum.location = (580, -240)
    nt.links.new(probe_em.outputs["Vector"], em_sum.inputs[0])
    nt.links.new(orig_em.outputs["Vector"], em_sum.inputs[1])
    nt.links.new(em_sum.outputs["Vector"], out.inputs["Emission Color"])

    # Attenuate live dielectric diffuse slightly (1 - 0.55 * mix * (1 - Metallic)) to avoid double-lighting.
    m_mix = nt.nodes.new("ShaderNodeMath")
    m_mix.operation = "MULTIPLY"
    m_mix.location = (-40, 140)
    nt.links.new(ctrl.outputs["Baked Mix"], m_mix.inputs[0])
    nt.links.new(one_m.outputs[0], m_mix.inputs[1])

    live_s = nt.nodes.new("ShaderNodeMath")
    live_s.operation = "MULTIPLY_ADD"
    live_s.inputs[1].default_value = -0.55
    live_s.inputs[2].default_value = 1.0
    live_s.use_clamp = True
    live_s.location = (160, 140)
    nt.links.new(m_mix.outputs[0], live_s.inputs[0])

    f0_s = nt.nodes.new("ShaderNodeMix")
    f0_s.data_type = "FLOAT"
    f0_s.inputs["B"].default_value = 1.0
    f0_s.location = (360, 140)
    nt.links.new(inp.outputs["Metallic"], f0_s.inputs["Factor"])
    nt.links.new(live_s.outputs[0], f0_s.inputs["A"])

    bc_att = nt.nodes.new("ShaderNodeVectorMath")
    bc_att.operation = "SCALE"
    bc_att.location = (580, 140)
    nt.links.new(inp.outputs["Albedo"], bc_att.inputs[0])
    nt.links.new(f0_s.outputs["Result"], bc_att.inputs[3])
    nt.links.new(bc_att.outputs["Vector"], out.inputs["Base Color"])

    one_v = nt.nodes.new("ShaderNodeValue")
    one_v.outputs[0].default_value = 1.0
    one_v.location = (580, -420)
    nt.links.new(one_v.outputs[0], out.inputs["Emission Strength"])
    return group


def _apply_local_sh2_probes_to_unlightmapped(
    scene,
    map_col,
    dc_img,
    ctrl_group,
    snow_group,
    *,
    default_snow: float = 0.0,
) -> int:
    """Transfer local Source 2 SH2 lightmap irradiance onto un-lightmapped map props & wall overlays,
    and softly blend sky-exposed outdoor ground sigils/road-paint under winter snow."""
    import bpy
    from mathutils import Vector
    import numpy as np

    w, h = int(dc_img.size[0]), int(dc_img.size[1])
    if w <= 0 or h <= 0:
        return 0
    dc_pix = np.empty(w * h * 4, dtype=np.float32)
    dc_img.pixels.foreach_get(dc_pix)
    dc_pix = dc_pix.reshape(h, w, 4)[:, :, :3]

    probe_group = _create_local_light_probe_group(ctrl_group)
    skip_probe = ("glass", "parallax", "sky", "cosmic_veil", "water", "neon")

    unlm_objs = []
    for obj in list(map_col.all_objects):
        if obj.type != "MESH" or not obj.data or len(obj.data.polygons) == 0:
            continue
        if len(obj.data.uv_layers) >= 3:
            continue
        if not obj.material_slots or all(s.material is None for s in obj.material_slots):
            continue
        unlm_objs.append(obj)

    if not unlm_objs:
        return 0

    # Temporarily hide un-lightmapped objects so probe rays hit lightmapped BakedSH2 walls/floors cleanly!
    prev_hidden = [o.hide_viewport for o in unlm_objs]
    for o in unlm_objs:
        o.hide_viewport = True
    bpy.context.view_layer.update()
    dg = bpy.context.evaluated_depsgraph_get()

    inv_mats: dict[int, object] = {}

    def _sample_hit_dc(hit_obj, face_idx: int, hit_loc: Vector):
        if hit_obj is None or hit_obj.type != "MESH" or not hit_obj.data:
            return None
        me_h = hit_obj.data
        if len(me_h.uv_layers) < 3 or face_idx < 0 or face_idx >= len(me_h.polygons):
            return None
        poly = me_h.polygons[face_idx]
        ptr = hit_obj.as_pointer()
        inv_m = inv_mats.get(ptr)
        if inv_m is None:
            inv_m = hit_obj.matrix_world.inverted()
            inv_mats[ptr] = inv_m
        lp = inv_m @ hit_loc
        uv_layer = me_h.uv_layers[2].data
        # Inverse-distance weighted UV2 interpolation across polygon corners (fast & works on tris/quads).
        u_sum, v_sum, w_sum = 0.0, 0.0, 0.0
        for li in poly.loop_indices:
            vi = me_h.loops[li].vertex_index
            dist = (me_h.vertices[vi].co - lp).length
            wt = 1.0 / max(dist, 1e-4)
            uv = uv_layer[li].uv
            u_sum += float(uv[0]) * wt
            v_sum += float(uv[1]) * wt
            w_sum += wt
        if w_sum <= 0.0:
            return None
        u = max(0.0, min(1.0, u_sum / w_sum))
        v = max(0.0, min(1.0, v_sum / w_sum))
        px = int(u * (w - 1))
        py = int(v * (h - 1))
        rgb = dc_pix[py, px]
        if float(rgb.max()) < 0.005:
            return None
        return (float(rgb[0]), float(rgb[1]), float(rgb[2]))

    probed_count = 0
    probed_mat_cache: dict[tuple[int, bool, bool], object] = {}
    cardinal_dirs = (
        Vector((0.0, 0.0, -1.0)),
        Vector((0.0, 0.0, 1.0)),
        Vector((1.0, 0.0, 0.0)),
        Vector((-1.0, 0.0, 0.0)),
        Vector((0.0, 1.0, 0.0)),
        Vector((0.0, -1.0, 0.0)),
    )

    try:
        for obj in unlm_objs:
            me = obj.data
            mw = obj.matrix_world
            rot3 = mw.to_3x3()
            n_polys = len(me.polygons)
            step = max(1, n_polys // 10)
            samples_rgb: list[tuple[float, float, float]] = []
            nz_sum = 0.0
            nz_cnt = 0
            for pi in range(0, n_polys, step):
                p = me.polygons[pi]
                wc = mw @ p.center
                wn = rot3 @ p.normal
                if wn.length > 1e-4:
                    wn.normalize()
                    nz_sum += float(wn.z)
                    nz_cnt += 1
                    # First probe directly behind surface (ideal for wall graffiti & floor overlays!).
                    ok, loc, _hn, fi, ho, _m = scene.ray_cast(dg, wc + wn * 0.04, -wn, distance=10.0)
                    if ok:
                        s_rgb = _sample_hit_dc(ho, fi, loc)
                        if s_rgb is not None:
                            samples_rgb.append(s_rgb)
                if len(samples_rgb) < 16:
                    for cd in cardinal_dirs:
                        ok, loc, _hn, fi, ho, _m = scene.ray_cast(dg, wc + Vector((0.0, 0.0, 0.08)), cd, distance=10.0)
                        if ok:
                            s_rgb = _sample_hit_dc(ho, fi, loc)
                            if s_rgb is not None:
                                samples_rgb.append(s_rgb)
                                if len(samples_rgb) >= 16:
                                    break

            mean_nz = (nz_sum / nz_cnt) if nz_cnt > 0 else 0.0
            probe_rgb = None
            if samples_rgb:
                arr = np.array(samples_rgb, dtype=np.float32)
                p75 = np.percentile(arr, 75.0, axis=0)
                probe_rgb = (
                    max(0.015, min(6.0, float(p75[0]))),
                    max(0.015, min(6.0, float(p75[1]))),
                    max(0.015, min(6.0, float(p75[2]))),
                    1.0,
                )

            if probe_rgb is not None:
                obj["dolly_probe_dc"] = (float(probe_rgb[0]), float(probe_rgb[1]), float(probe_rgb[2]))

            wired_any = False
            for slot in obj.material_slots:
                mat = slot.material
                if mat is None or not mat.use_nodes or not mat.node_tree:
                    continue
                if " | BakedSH2" in mat.name or " | LocalProbe" in mat.name:
                    continue
                ml = mat.name.casefold()
                vmat_u = mat.get("vmat") if hasattr(mat, "get") else None
                sh_u = ""
                if isinstance(vmat_u, dict) or hasattr(vmat_u, "to_dict"):
                    vd_u = vmat_u.to_dict() if hasattr(vmat_u, "to_dict") else dict(vmat_u)
                    sh_u = str(vd_u.get("ShaderName", "")).casefold()
                if any(tok in ml or tok in sh_u for tok in skip_probe):
                    continue

                is_overlay_u = ("overlay" in sh_u) or ("decal" in sh_u) or any(
                    tok in ml for tok in ("sigil", "graffiti", "overlay", "road_paint")
                )
                is_ground_overlay = is_overlay_u and mean_nz > 0.70 and default_snow > 0.01
                has_probe = probe_rgb is not None
                if not is_ground_overlay and not has_probe:
                    continue

                # Reuse one shared probed material per base material and read spatial Probe DC per object
                # via ShaderNodeAttribute(OBJECT, "dolly_probe_dc") — avoids 1,500+ shader clones & RAM spikes!
                cache_key = (mat.as_pointer(), bool(is_ground_overlay), bool(has_probe))
                cached_pmat = probed_mat_cache.get(cache_key)
                if cached_pmat is not None:
                    slot.material = cached_pmat
                    wired_any = True
                    continue

                pmat = mat.copy()
                pmat.name = mat.name + (" | LocalProbeSnow" if is_ground_overlay else " | LocalProbe")
                nt = pmat.node_tree
                bsdf = next((n for n in nt.nodes if n.type == "BSDF_PRINCIPLED"), None)
                if bsdf is None:
                    bpy.data.materials.remove(pmat)
                    continue

                slot_wired = False
                # 1. Sky-exposed outdoor ground overlays (sigil_circle_02, sigil_markings_04, road paint):
                #    gently fade Alpha under winter snow so the BakedSH2 snow floor underneath shines
                #    cleanly through (while Classic no-snow mode reveals 100% of the markings!).
                if is_ground_overlay:
                    alpha_u = bsdf.inputs.get("Alpha")
                    if alpha_u is not None:
                        sn_ov = nt.nodes.new("ShaderNodeGroup")
                        sn_ov.label = "Dolly | Snow Overlay Fade"
                        sn_ov.node_tree = snow_group
                        sn_ov.location = (-140, -340)
                        fade_ma = nt.nodes.new("ShaderNodeMath")
                        fade_ma.operation = "MULTIPLY_ADD"
                        fade_ma.inputs[1].default_value = -0.82
                        fade_ma.inputs[2].default_value = 1.0
                        fade_ma.use_clamp = True
                        fade_ma.location = (80, -340)
                        nt.links.new(sn_ov.outputs["Snow Factor"], fade_ma.inputs[0])
                        a_mul = nt.nodes.new("ShaderNodeMath")
                        a_mul.operation = "MULTIPLY"
                        a_mul.use_clamp = True
                        a_mul.location = (240, -340)
                        if alpha_u.is_linked:
                            nt.links.new(alpha_u.links[0].from_socket, a_mul.inputs[0])
                        else:
                            a_mul.inputs[0].default_value = float(alpha_u.default_value)
                        nt.links.new(fade_ma.outputs[0], a_mul.inputs[1])
                        nt.links.new(a_mul.outputs[0], alpha_u)
                        slot_wired = True

                # 2. Wire Local SH2 Light Probe bounce for un-lightmapped props & overlays!
                if has_probe:
                    bc = bsdf.inputs.get("Base Color")
                    met_in = bsdf.inputs.get("Metallic")
                    rgh_in = bsdf.inputs.get("Roughness")
                    em_col_in = bsdf.inputs.get("Emission Color")
                    em_str_in = bsdf.inputs.get("Emission Strength")
                    if bc is not None and em_col_in is not None and em_str_in is not None:
                        attr_dc = nt.nodes.new("ShaderNodeAttribute")
                        attr_dc.attribute_type = "OBJECT"
                        attr_dc.attribute_name = "dolly_probe_dc"
                        attr_dc.label = "Object SH2 Probe DC"
                        attr_dc.location = (-140, -140)
                        pr_node = nt.nodes.new("ShaderNodeGroup")
                        pr_node.name = "Dolly | Local Light Probe"
                        pr_node.label = "Dolly | Local Light Probe"
                        pr_node.node_tree = probe_group
                        pr_node.width = 220
                        pr_node.location = (120, -120)
                        if bc.is_linked:
                            nt.links.new(bc.links[0].from_socket, pr_node.inputs["Albedo"])
                        else:
                            pr_node.inputs["Albedo"].default_value = tuple(bc.default_value)
                        if met_in is not None:
                            if met_in.is_linked:
                                nt.links.new(met_in.links[0].from_socket, pr_node.inputs["Metallic"])
                            else:
                                pr_node.inputs["Metallic"].default_value = float(met_in.default_value)
                        if rgh_in is not None:
                            if rgh_in.is_linked:
                                nt.links.new(rgh_in.links[0].from_socket, pr_node.inputs["Roughness"])
                            else:
                                pr_node.inputs["Roughness"].default_value = float(rgh_in.default_value)
                        nt.links.new(attr_dc.outputs["Color"], pr_node.inputs["Probe DC"])

                        em_str_val = float(em_str_in.default_value)
                        has_orig_em = em_str_val > 0.01 and (
                            em_col_in.is_linked or max(float(c) for c in em_col_in.default_value[:3]) > 0.01
                        )
                        if has_orig_em:
                            if em_col_in.is_linked:
                                nt.links.new(em_col_in.links[0].from_socket, pr_node.inputs["Orig Emission"])
                            else:
                                pr_node.inputs["Orig Emission"].default_value = tuple(em_col_in.default_value)
                            pr_node.inputs["Orig Emission Strength"].default_value = em_str_val

                        nt.links.new(pr_node.outputs["Base Color"], bc)
                        nt.links.new(pr_node.outputs["Emission Color"], em_col_in)
                        nt.links.new(pr_node.outputs["Emission Strength"], em_str_in)
                        slot_wired = True

                if slot_wired:
                    probed_mat_cache[cache_key] = pmat
                    slot.material = pmat
                    wired_any = True
                else:
                    bpy.data.materials.remove(pmat)
            if wired_any:
                probed_count += 1
    finally:
        del dc_pix
        for o, was_h in zip(unlm_objs, prev_hidden):
            o.hide_viewport = was_h
        bpy.context.view_layer.update()

    return probed_count


def _apply_source2_baked_lightmaps(
    scene,
    map_col,
    lightmap_dc_exr: str,
    lightmap_lum_png: str = "",
    *,
    lightmap_max_size: int = 0,
    default_snow: float = 0.0,
    cam_spec: dict | None = None,
    world_dir: Path | None = None,
) -> tuple[int, list[int]]:
    """Wire Source 2 directional SH2 irradiance (DC + LUM) and sky-occluded winter snow onto map meshes."""
    import bpy

    if not lightmap_dc_exr or not Path(lightmap_dc_exr).is_file():
        return 0, [0, 0]
    dc_img, lm_res = _load_lightmap_exr(lightmap_dc_exr, max_size=lightmap_max_size)
    if dc_img is None:
        return 0, [0, 0]
    lum_img = _load_lightmap_lum_png(lightmap_lum_png, max_size=lightmap_max_size)

    ctrl_group = _create_baked_light_control_group(
        scene, default_mix=0.88, default_gain=1.50, default_snow=default_snow
    )
    sky_height_info = (
        _bake_snow_sky_heightmap(scene, map_col, cam_spec or {}, res=256, world_dir=world_dir)
        if default_snow > 0.01
        else None
    )
    snow_group = _create_winter_snow_group(ctrl_group, sky_height_info)
    sh2_group = _create_source2_baked_sh2_group(ctrl_group, has_lum=lum_img is not None)
    lm_mat_cache = {}
    applied_meshes = 0

    for obj in list(map_col.all_objects):
        if obj.type != "MESH" or not obj.data:
            continue
        if len(obj.data.uv_layers) < 3:
            continue
        lm_uv_name = obj.data.uv_layers[2].name
        mesh_wired = False
        for slot in obj.material_slots:
            mat = slot.material
            if mat is None or not mat.use_nodes or not mat.node_tree:
                continue
            mat_low = mat.name.casefold()
            vmat_lm = mat.get("vmat") if hasattr(mat, "get") else None
            sh_low = ""
            ip_lm = {}
            if isinstance(vmat_lm, dict) or hasattr(vmat_lm, "to_dict"):
                vd_lm = vmat_lm.to_dict() if hasattr(vmat_lm, "to_dict") else dict(vmat_lm)
                sh_low = str(vd_lm.get("ShaderName", "")).casefold()
                if isinstance(vd_lm.get("IntParams"), dict):
                    ip_lm = vd_lm["IntParams"]
            if any(tok in mat_low for tok in ("overlay", "decal", "glass", "parallax", "sky")) or any(
                tok in sh_low for tok in ("overlay", "decal", "parallax", "cosmic_veil", "sky")
            ):
                continue
            key = (mat.as_pointer(), lm_uv_name)
            if key in lm_mat_cache:
                slot.material = lm_mat_cache[key]
                mesh_wired = True
                continue

            nt_src = mat.node_tree
            bsdf_src = next((n for n in nt_src.nodes if n.type == "BSDF_PRINCIPLED"), None)
            out_src = next((n for n in nt_src.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output), None)
            if bsdf_src is None or out_src is None:
                continue
            alpha_in = bsdf_src.inputs.get("Alpha")
            has_alpha = alpha_in is not None and (alpha_in.is_linked or float(alpha_in.default_value) < 0.99)
            is_alpha_tested = bool(ip_lm.get("F_ALPHA_TEST"))
            # Allow alpha-tested foliage/garlands (e.g. hideout_winter_fir_leaves) that have UV2 lightmaps,
            # while still skipping translucent/blended surfaces!
            if has_alpha and not is_alpha_tested:
                continue
            is_foliage_mat = is_alpha_tested or any(
                tok in mat_low for tok in ("foliage", "leaf", "leaves", "fir_", "mistletoe", "stringlight", "berry", "berries")
            )

            lm_mat = mat.copy()
            lm_mat.name = mat.name + " | BakedSH2"
            nt = lm_mat.node_tree
            bsdf = nt.nodes[bsdf_src.name]
            out_node = nt.nodes[out_src.name]
            surf_in = out_node.inputs["Surface"]
            if not surf_in.is_linked:
                continue

            uv_node = nt.nodes.new("ShaderNodeUVMap")
            uv_node.uv_map = lm_uv_name
            uv_node.location = (-740, -440)

            dc_tex = nt.nodes.new("ShaderNodeTexImage")
            dc_tex.name = "Dolly | Lightmap SH2 DC"
            dc_tex.image = dc_img
            dc_tex.interpolation = "Linear"
            dc_tex.extension = "EXTEND"
            dc_tex.location = (-500, -340)
            nt.links.new(uv_node.outputs["UV"], dc_tex.inputs["Vector"])

            lum_tex = None
            if lum_img is not None:
                lum_tex = nt.nodes.new("ShaderNodeTexImage")
                lum_tex.name = "Dolly | Lightmap SH2 LUM"
                lum_tex.image = lum_img
                lum_tex.interpolation = "Linear"
                lum_tex.extension = "EXTEND"
                lum_tex.location = (-500, -600)
                nt.links.new(uv_node.outputs["UV"], lum_tex.inputs["Vector"])

            # Deadlock citadel_snow.vmat sky-occluded winter snow on upward-facing outdoor surfaces
            # (skip on alpha-tested foliage/garlands so wreaths stay crisp pine green!).
            bc = bsdf.inputs.get("Base Color")
            alb_sock = bc.links[0].from_socket if (bc is not None and bc.is_linked) else None
            r_in = bsdf.inputs.get("Roughness")
            met_in = bsdf.inputs.get("Metallic")
            nrm_in = bsdf.inputs.get("Normal")

            if not is_foliage_mat:
                snow_node = nt.nodes.new("ShaderNodeGroup")
                snow_node.label = "Dolly | Winter Snow"
                snow_node.node_tree = snow_group
                snow_node.location = (-160, -140)
                if alb_sock is not None:
                    nt.links.new(alb_sock, snow_node.inputs["Albedo"])
                elif bc is not None:
                    snow_node.inputs["Albedo"].default_value = tuple(bc.default_value)
                else:
                    snow_node.inputs["Albedo"].default_value = (0.5, 0.5, 0.5, 1.0)
                if r_in is not None:
                    if r_in.is_linked:
                        nt.links.new(r_in.links[0].from_socket, snow_node.inputs["Roughness"])
                    else:
                        snow_node.inputs["Roughness"].default_value = float(r_in.default_value)
                    nt.links.new(snow_node.outputs["Roughness"], r_in)
                rough_snow_sock = snow_node.outputs["Roughness"]
                if met_in is not None:
                    if met_in.is_linked:
                        nt.links.new(met_in.links[0].from_socket, snow_node.inputs["Metallic"])
                    else:
                        snow_node.inputs["Metallic"].default_value = float(met_in.default_value)
                    nt.links.new(snow_node.outputs["Metallic"], met_in)
                met_snow_sock = snow_node.outputs["Metallic"]
                snow_alb_sock = snow_node.outputs["Albedo"]
            else:
                snow_alb_sock = alb_sock
                rough_snow_sock = r_in.links[0].from_socket if (r_in is not None and r_in.is_linked) else None
                met_snow_sock = met_in.links[0].from_socket if (met_in is not None and met_in.is_linked) else None

            # Single clean reusable Dolly | Source 2 BakedSH2 node (replaces ~30 loose math nodes!).
            sh2_node = nt.nodes.new("ShaderNodeGroup")
            sh2_node.name = "Dolly | Source 2 BakedSH2"
            sh2_node.label = "Dolly | Source 2 BakedSH2"
            sh2_node.node_tree = sh2_group
            sh2_node.width = 230
            sh2_node.location = (120, -340)

            if snow_alb_sock is not None:
                nt.links.new(snow_alb_sock, sh2_node.inputs["Albedo"])
            elif bc is not None:
                sh2_node.inputs["Albedo"].default_value = tuple(bc.default_value)
            if rough_snow_sock is not None:
                nt.links.new(rough_snow_sock, sh2_node.inputs["Roughness"])
            elif r_in is not None:
                sh2_node.inputs["Roughness"].default_value = float(r_in.default_value)
            if met_snow_sock is not None:
                nt.links.new(met_snow_sock, sh2_node.inputs["Metallic"])
            elif met_in is not None:
                sh2_node.inputs["Metallic"].default_value = float(met_in.default_value)
            if nrm_in is not None and nrm_in.is_linked:
                nt.links.new(nrm_in.links[0].from_socket, sh2_node.inputs["Normal"])
            nt.links.new(dc_tex.outputs["Color"], sh2_node.inputs["SH2 DC"])
            if lum_tex is not None:
                nt.links.new(lum_tex.outputs["Color"], sh2_node.inputs["SH2 LUM"])

            em_col_in = bsdf.inputs.get("Emission Color")
            em_str_in = bsdf.inputs.get("Emission Strength")
            if em_col_in is not None and em_str_in is not None:
                em_strength_val = float(em_str_in.default_value)
                has_orig_em = em_strength_val > 0.01 and (
                    em_col_in.is_linked or max(float(c) for c in em_col_in.default_value[:3]) > 0.01
                )
                if has_orig_em:
                    if em_col_in.is_linked:
                        nt.links.new(em_col_in.links[0].from_socket, sh2_node.inputs["Orig Emission"])
                    else:
                        sh2_node.inputs["Orig Emission"].default_value = tuple(em_col_in.default_value)
                    sh2_node.inputs["Orig Emission Strength"].default_value = em_strength_val
                if bc is not None:
                    nt.links.new(sh2_node.outputs["Base Color"], bc)
                nt.links.new(sh2_node.outputs["Emission Color"], em_col_in)
                nt.links.new(sh2_node.outputs["Emission Strength"], em_str_in)
            elif bc is not None and snow_alb_sock is not None:
                nt.links.new(snow_alb_sock, bc)

            lm_mat_cache[key] = lm_mat
            slot.material = lm_mat
            mesh_wired = True
        if mesh_wired:
            applied_meshes += 1

    # Also apply sky-occluded winter snow onto outdoor opaque un-lightmapped props (taxis, trucks, barriers).
    # Skip alpha-blended decals/overlays (citadel_overlay.vfx like sigil_markings_04) so they blend cleanly
    # over the baked-lightmap snow floor underneath instead of turning opaque sky-lit blue!
    if default_snow > 0.01:
        unlm_visited = set()
        skip_unlm = (
            "glass", "parallax", "sky", "cosmic_veil", "neon", "sign", "foliage", "leaf", "leaves",
            "wire", "cable", "water", "overlay", "decal", "sigil", "graffiti", "poster",
        )
        for obj in list(map_col.all_objects):
            if obj.type != "MESH" or not obj.data:
                continue
            for slot in obj.material_slots:
                mat = slot.material
                if mat is None or mat.as_pointer() in unlm_visited or " | BakedSH2" in mat.name:
                    continue
                unlm_visited.add(mat.as_pointer())
                if not mat.use_nodes or not mat.node_tree:
                    continue
                ml = mat.name.casefold()
                vmat_u = mat.get("vmat") if hasattr(mat, "get") else None
                sh_u = ""
                if isinstance(vmat_u, dict) or hasattr(vmat_u, "to_dict"):
                    vd_u = vmat_u.to_dict() if hasattr(vmat_u, "to_dict") else dict(vmat_u)
                    sh_u = str(vd_u.get("ShaderName", "")).casefold()
                if any(tok in ml or tok in sh_u for tok in skip_unlm):
                    continue
                nt = mat.node_tree
                bsdf = next((n for n in nt.nodes if n.type == "BSDF_PRINCIPLED"), None)
                if bsdf is None:
                    continue
                alpha_u = bsdf.inputs.get("Alpha")
                if alpha_u is not None and (alpha_u.is_linked or float(alpha_u.default_value) < 0.99):
                    continue
                em_str_in = bsdf.inputs.get("Emission Strength")
                if em_str_in is not None and float(em_str_in.default_value) > 0.05:
                    continue
                bc = bsdf.inputs.get("Base Color")
                r_in = bsdf.inputs.get("Roughness")
                met_in = bsdf.inputs.get("Metallic")
                if bc is None:
                    continue
                sn = nt.nodes.new("ShaderNodeGroup")
                sn.node_tree = snow_group
                sn.location = (220, 120)
                if bc.is_linked:
                    nt.links.new(bc.links[0].from_socket, sn.inputs["Albedo"])
                else:
                    sn.inputs["Albedo"].default_value = tuple(bc.default_value)
                nt.links.new(sn.outputs["Albedo"], bc)
                if r_in is not None:
                    if r_in.is_linked:
                        nt.links.new(r_in.links[0].from_socket, sn.inputs["Roughness"])
                    else:
                        sn.inputs["Roughness"].default_value = float(r_in.default_value)
                    nt.links.new(sn.outputs["Roughness"], r_in)
                if met_in is not None:
                    if met_in.is_linked:
                        nt.links.new(met_in.links[0].from_socket, sn.inputs["Metallic"])
                    else:
                        sn.inputs["Metallic"].default_value = float(met_in.default_value)
                    nt.links.new(sn.outputs["Metallic"], met_in)

    # Transfer local Source 2 SH2 lightmap irradiance onto un-lightmapped props & wall overlays,
    # and softly blend sky-exposed outdoor ground sigils/road-paint under winter snow!
    _apply_local_sh2_probes_to_unlightmapped(
        scene,
        map_col,
        dc_img,
        ctrl_group,
        snow_group,
        default_snow=default_snow,
    )

    return applied_meshes, [lm_res[0], lm_res[1]]


def _create_hero_specular_gate_group():
    """Clean-room Valve no_specular_at_full_roughness gate for Cycles Principled Specular IOR Level."""
    import bpy

    name = "Dolly | Hero Specular Gate"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing
    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    r_in = group.interface.new_socket(name="Roughness", in_out="INPUT", socket_type="NodeSocketFloat")
    r_in.default_value = 0.5
    group.interface.new_socket(name="Specular IOR Level", in_out="OUTPUT", socket_type="NodeSocketFloat")
    nodes, links = group.nodes, group.links
    inp = nodes.new("NodeGroupInput")
    inp.location = (-420, 0)
    out = nodes.new("NodeGroupOutput")
    out.location = (420, 0)
    r_sub = nodes.new("ShaderNodeMath")
    r_sub.operation = "SUBTRACT"
    r_sub.inputs[1].default_value = 0.9960784
    r_sub.location = (-200, 0)
    links.new(inp.outputs["Roughness"], r_sub.inputs[0])
    r_gate = nodes.new("ShaderNodeMath")
    r_gate.operation = "MULTIPLY_ADD"
    r_gate.inputs[1].default_value = -255.0
    r_gate.inputs[2].default_value = 1.0
    r_gate.use_clamp = True
    r_gate.location = (0, 0)
    links.new(r_sub.outputs[0], r_gate.inputs[0])
    r_half = nodes.new("ShaderNodeMath")
    r_half.operation = "MULTIPLY"
    r_half.inputs[1].default_value = 0.5
    r_half.location = (200, 0)
    links.new(r_gate.outputs[0], r_half.inputs[0])
    links.new(r_half.outputs[0], out.inputs["Specular IOR Level"])
    return group


def _create_hero_rim_controls_group(
    hero_name: str | None = None,
    *,
    rim_strength: float = 0.0,
    rim_falloff: float = 4.4,
    rim_wrap: float = 0.22,
    direct_rim_boost: float = 0.12,
    npr_sharpness: float = 0.45,
    shadow_softness: float = 0.30,
    shadow_lift: float = 0.94,
    env_tint: tuple[float, float, float] = (1.05, 0.96, 1.00),
):
    """Artist-friendly per-hero Rim & NPR master control card (9 clean sliders, zero math clutter).

    Shared across every material of a hero so tweaking any slider updates the entire character live
    in the Shading tab (click the gold control node and press Tab), while unplugging any wire on
    ``Dolly | Deadlock Hero NPR`` unlocks instant per-material overrides.
    """
    import bpy

    label = (str(hero_name).strip() if hero_name else "Hero") or "Hero"
    name = f"Dolly | {label} Rim Controls"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing

    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    for sname, stype in (
        ("Rim Color", "NodeSocketColor"),
        ("Rim Strength", "NodeSocketFloat"),
        ("Rim Falloff", "NodeSocketFloat"),
        ("Rim Wrap", "NodeSocketFloat"),
        ("Direct Rim Boost", "NodeSocketFloat"),
        ("NPR Sharpness", "NodeSocketFloat"),
        ("Shadow Softness", "NodeSocketFloat"),
        ("Shadow Lift", "NodeSocketFloat"),
        ("Environment Tint", "NodeSocketColor"),
    ):
        group.interface.new_socket(name=sname, in_out="OUTPUT", socket_type=stype)

    nodes, links = group.nodes, group.links
    out = nodes.new("NodeGroupOutput")
    out.location = (380, 0)

    fr_rim = nodes.new("NodeFrame")
    fr_rim.label = "1. Rim Light (Whole Character)"
    fr_rim.use_custom_color = True
    fr_rim.color = (0.18, 0.28, 0.38)

    fr_npr = nodes.new("NodeFrame")
    fr_npr.label = "2. Deadlock NPR Shading"
    fr_npr.use_custom_color = True
    fr_npr.color = (0.24, 0.22, 0.32)

    col_n = nodes.new("ShaderNodeRGB")
    col_n.label = "Rim Color (Crisp Silhouette Default)"
    col_n.outputs[0].default_value = (0.96, 0.96, 0.98, 1.0)
    col_n.location = (-260, 340)
    col_n.parent = fr_rim
    links.new(col_n.outputs[0], out.inputs["Rim Color"])

    rim_sliders = (
        ("Rim Strength", "Rim Strength (0 = Off / No Fresnel, 0.22 = Rim)", rim_strength, 110),
        ("Rim Falloff", "Rim Falloff (Lower = Wider, Higher = Tighter)", rim_falloff, -10),
        ("Rim Wrap", "Rim Wrap (0 = Top Only, 0.22 = Deadlock, 1 = 360)", rim_wrap, -130),
        ("Direct Rim Boost", "Direct Light Rim Kick", direct_rim_boost, -250),
    )
    for sock_name, lbl, dval, y_pos in rim_sliders:
        v = nodes.new("ShaderNodeValue")
        v.label = lbl
        v.outputs[0].default_value = float(dval)
        v.width = 240
        v.location = (-260, y_pos)
        v.parent = fr_rim
        links.new(v.outputs[0], out.inputs[sock_name])

    npr_sliders = (
        ("NPR Sharpness", "NPR Sharpness (0 = Soft, 0.45 = Deadlock, 0.9 = Cel)", npr_sharpness, 220),
        ("Shadow Softness", "Cast Shadow Edge Softness", shadow_softness, 100),
        ("Shadow Lift", "NPR Exposure & Fill Strength", shadow_lift, -20),
    )
    for sock_name, lbl, dval, y_pos in npr_sliders:
        v = nodes.new("ShaderNodeValue")
        v.label = lbl
        v.outputs[0].default_value = float(dval)
        v.width = 240
        v.location = (40, y_pos)
        v.parent = fr_npr
        links.new(v.outputs[0], out.inputs[sock_name])

    env_n = nodes.new("ShaderNodeRGB")
    env_n.label = "Environment Tint (Local Map SH2 Bounce)"
    env_n.outputs[0].default_value = (
        float(env_tint[0]),
        float(env_tint[1]),
        float(env_tint[2]),
        1.0,
    )
    env_n.location = (40, -240)
    env_n.parent = fr_npr
    links.new(env_n.outputs[0], out.inputs["Environment Tint"])

    return group


def _create_hero_colored_ao_group():
    """Clean-room Jimenez multi-bounce colored AO polynomial for stylized Deadlock hero crevices."""
    import bpy

    name = "Dolly | Hero Colored AO"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing
    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    group.interface.new_socket(name="Albedo", in_out="INPUT", socket_type="NodeSocketColor")
    ao_in = group.interface.new_socket(name="Material AO", in_out="INPUT", socket_type="NodeSocketFloat")
    ao_in.default_value = 1.0
    amt_in = group.interface.new_socket(name="AO Amount", in_out="INPUT", socket_type="NodeSocketFloat")
    amt_in.default_value = 0.60
    group.interface.new_socket(name="Color", in_out="OUTPUT", socket_type="NodeSocketColor")

    nodes, links = group.nodes, group.links
    inp = nodes.new("NodeGroupInput")
    inp.location = (-980, 0)
    out = nodes.new("NodeGroupOutput")
    out.location = (820, 0)
    _col_y: dict[int, float] = {}

    def _put(n, col: int):
        y = _col_y.get(col, 240.0)
        n.location = (-740 + col * 210, y)
        _col_y[col] = y - 160.0
        return n

    def _m(op, a, b=None, c=None, *, clamp=False, col: int = 0):
        n = _put(nodes.new("ShaderNodeMath"), col)
        n.operation = op
        n.use_clamp = bool(clamp)
        for idx_i, val in enumerate((a, b, c)):
            if val is None:
                continue
            if hasattr(val, "node"):
                links.new(val, n.inputs[idx_i])
            else:
                n.inputs[idx_i].default_value = float(val)
        return n.outputs[0]

    def _v(op, a, b=None, *, col: int = 2):
        n = _put(nodes.new("ShaderNodeVectorMath"), col)
        n.operation = op
        if hasattr(a, "node"):
            links.new(a, n.inputs[0])
        else:
            n.inputs[0].default_value = a
        if b is not None:
            idx = 3 if op == "SCALE" else 1
            if hasattr(b, "node"):
                links.new(b, n.inputs[idx])
            else:
                n.inputs[idx].default_value = b
        return n.outputs["Vector"]

    c = inp.outputs["Albedo"]
    a = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Material AO"], col=0), col=1)
    a2 = _m("MULTIPLY", a, a, col=1)
    a3 = _m("MULTIPLY", a2, a, col=1)

    # Multi-bounce colored AO: ((2.0404*c - 0.3324)*a^3 - (4.7951*c - 0.6417)*a^2 + (2.7552*c + 0.6903)*a)
    t1 = _v("SCALE", _v("SUBTRACT", _v("SCALE", c, 2.0404, col=2), (0.3324, 0.3324, 0.3324), col=3), a3, col=4)
    t2 = _v("SCALE", _v("SUBTRACT", _v("SCALE", c, 4.7951, col=2), (0.6417, 0.6417, 0.6417), col=3), a2, col=4)
    t3 = _v("SCALE", _v("ADD", _v("SCALE", c, 2.7552, col=2), (0.6903, 0.6903, 0.6903), col=3), a, col=4)
    poly = _v("MINIMUM", (1.0, 1.0, 1.0), _v("MAXIMUM", (0.0, 0.0, 0.0), _v("ADD", _v("SUBTRACT", t1, t2, col=5), t3, col=5), col=5), col=5)

    ao_mix = _put(nodes.new("ShaderNodeMix"), 6)
    ao_mix.data_type = "RGBA"
    ao_mix.inputs[6].default_value = (1.0, 1.0, 1.0, 1.0)
    links.new(_m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["AO Amount"], col=0), col=1), ao_mix.inputs[0])
    links.new(poly, ao_mix.inputs[7])

    mul = _put(nodes.new("ShaderNodeMix"), 6)
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs[0].default_value = 1.0
    links.new(c, mul.inputs[6])
    links.new(ao_mix.outputs[2], mul.inputs[7])
    links.new(mul.outputs[2], out.inputs["Color"])
    return group


def _create_hero_npr_rim_group():
    """Clean-room Deadlock Hero NPR soft white wrap-around Fresnel rim highlight (Cycles + EEVEE)."""
    import bpy

    name = "Dolly | Hero NPR Rim"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing
    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    group.interface.new_socket(name="Base Color", in_out="INPUT", socket_type="NodeSocketColor")
    group.interface.new_socket(name="Normal", in_out="INPUT", socket_type="NodeSocketVector")
    col_s = group.interface.new_socket(name="Rim Color", in_out="INPUT", socket_type="NodeSocketColor")
    col_s.default_value = (0.96, 0.96, 0.98, 1.0)
    str_s = group.interface.new_socket(name="Strength", in_out="INPUT", socket_type="NodeSocketFloat")
    str_s.default_value = 0.22
    str_s.min_value = 0.0
    str_s.max_value = 2.0
    fall_s = group.interface.new_socket(name="Falloff", in_out="INPUT", socket_type="NodeSocketFloat")
    fall_s.default_value = 4.4
    fall_s.min_value = 1.0
    fall_s.max_value = 6.0
    wrap_s = group.interface.new_socket(name="Wrap", in_out="INPUT", socket_type="NodeSocketFloat")
    wrap_s.default_value = 0.22
    wrap_s.min_value = 0.0
    wrap_s.max_value = 1.0
    ao_sock = group.interface.new_socket(name="Material AO", in_out="INPUT", socket_type="NodeSocketFloat")
    ao_sock.default_value = 1.0
    lf_sock = group.interface.new_socket(name="Light Factor", in_out="INPUT", socket_type="NodeSocketFloat")
    lf_sock.default_value = 1.0
    group.interface.new_socket(name="Rim Color", in_out="OUTPUT", socket_type="NodeSocketColor")
    nodes, links = group.nodes, group.links
    inp = nodes.new("NodeGroupInput")
    inp.location = (-1040, 0)
    out = nodes.new("NodeGroupOutput")
    out.location = (1180, 0)

    geom = nodes.new("ShaderNodeNewGeometry")
    geom.location = (-820, 260)
    # Fall back cleanly to Geometry Normal if caller leaves Normal unlinked (0,0,0).
    n_len = nodes.new("ShaderNodeVectorMath")
    n_len.operation = "LENGTH"
    n_len.location = (-820, 40)
    links.new(inp.outputs["Normal"], n_len.inputs[0])
    has_n = nodes.new("ShaderNodeMath")
    has_n.operation = "GREATER_THAN"
    has_n.inputs[1].default_value = 0.001
    has_n.location = (-620, 40)
    links.new(n_len.outputs["Value"], has_n.inputs[0])
    n_sel = nodes.new("ShaderNodeMix")
    n_sel.data_type = "VECTOR"
    n_sel.location = (-420, 140)
    links.new(has_n.outputs[0], n_sel.inputs["Factor"])
    links.new(geom.outputs["Normal"], n_sel.inputs["A"])
    links.new(inp.outputs["Normal"], n_sel.inputs["B"])
    n_norm = nodes.new("ShaderNodeVectorMath")
    n_norm.operation = "NORMALIZE"
    n_norm.location = (-220, 140)
    links.new(n_sel.outputs["Result"], n_norm.inputs[0])

    dot = nodes.new("ShaderNodeVectorMath")
    dot.operation = "DOT_PRODUCT"
    dot.location = (-20, 240)
    links.new(n_norm.outputs["Vector"], dot.inputs[0])
    links.new(geom.outputs["Incoming"], dot.inputs[1])

    # True grazing Fresnel: pow(saturate(1 - max(0, dot(N, V))), Falloff) so the soft white rim
    # surrounds the entire character silhouette cleanly (0 at center, soft luminous halo at edges).
    ndotv = nodes.new("ShaderNodeMath")
    ndotv.operation = "MAXIMUM"
    ndotv.inputs[1].default_value = 0.0
    ndotv.location = (160, 240)
    links.new(dot.outputs["Value"], ndotv.inputs[0])

    inv_nv = nodes.new("ShaderNodeMath")
    inv_nv.operation = "SUBTRACT"
    inv_nv.inputs[0].default_value = 1.0
    inv_nv.use_clamp = True
    inv_nv.location = (340, 240)
    links.new(ndotv.outputs[0], inv_nv.inputs[1])

    fall_cl = nodes.new("ShaderNodeMath")
    fall_cl.operation = "MAXIMUM"
    fall_cl.inputs[1].default_value = 1.0
    fall_cl.location = (340, 60)
    links.new(inp.outputs["Falloff"], fall_cl.inputs[0])
    pw = nodes.new("ShaderNodeMath")
    pw.operation = "POWER"
    pw.location = (520, 200)
    links.new(inv_nv.outputs[0], pw.inputs[0])
    links.new(fall_cl.outputs[0], pw.inputs[1])

    # Full-silhouette vertical wrap: strong on crown/shoulders (1.0), lush on side silhouettes (~0.78),
    # gently tapered on deep undersides (Wrap, default 0.38) so the rim surrounds the character cleanly.
    sep = nodes.new("ShaderNodeSeparateXYZ")
    sep.location = (-20, -40)
    links.new(n_norm.outputs["Vector"], sep.inputs[0])
    up_map = nodes.new("ShaderNodeMapRange")
    up_map.interpolation_type = "SMOOTHSTEP"
    up_map.clamp = True
    up_map.inputs["From Min"].default_value = -0.85
    up_map.inputs["From Max"].default_value = 0.65
    up_map.inputs["To Max"].default_value = 1.0
    up_map.location = (160, -80)
    links.new(sep.outputs["Z"], up_map.inputs["Value"])
    links.new(inp.outputs["Wrap"], up_map.inputs["To Min"])

    # Soft crevice gating: suppresses false glow inside deep armpit/collar crevices while preserving silhouette edges.
    ao_gate = nodes.new("ShaderNodeMath")
    ao_gate.operation = "MULTIPLY_ADD"
    ao_gate.inputs[1].default_value = 0.75
    ao_gate.inputs[2].default_value = 0.25
    ao_gate.use_clamp = True
    ao_gate.location = (160, -320)
    links.new(inp.outputs["Material AO"], ao_gate.inputs[0])

    fac = pw.outputs[0]
    for m_idx, mult_sock in enumerate((
        up_map.outputs["Result"],
        ao_gate.outputs[0],
        inp.outputs["Strength"],
        inp.outputs["Light Factor"],
    )):
        m_n = nodes.new("ShaderNodeMath")
        m_n.operation = "MULTIPLY"
        m_n.location = (700, 220 - m_idx * 120)
        links.new(fac, m_n.inputs[0])
        links.new(mult_sock, m_n.inputs[1])
        fac = m_n.outputs[0]

    # Calibrated Deadlock tight silhouette rim gain (crisp edge accent without washing out front cloth).
    rim_gain = nodes.new("ShaderNodeMath")
    rim_gain.operation = "MULTIPLY"
    rim_gain.inputs[1].default_value = 0.24
    rim_gain.location = (880, 120)
    links.new(fac, rim_gain.inputs[0])

    # Blend 88% Rim Color (soft cool-white default) with 12% albedo so dark cloth/hair pops cleanly!
    tint = nodes.new("ShaderNodeMix")
    tint.data_type = "RGBA"
    tint.inputs[0].default_value = 0.88
    tint.location = (700, -300)
    links.new(inp.outputs["Base Color"], tint.inputs[6])
    links.new(inp.outputs["Rim Color"], tint.inputs[7])

    scale = nodes.new("ShaderNodeVectorMath")
    scale.operation = "SCALE"
    scale.location = (1020, 0)
    links.new(tint.outputs[2], scale.inputs[0])
    links.new(rim_gain.outputs[0], scale.inputs[3])
    links.new(scale.outputs["Vector"], out.inputs["Rim Color"])
    return group


def _has_blender53_light_nodes() -> bool:
    import bpy

    return all(
        hasattr(bpy.types, name)
        for name in (
            "ShaderNodeLightAccumulation",
            "ShaderNodeLightEvaluation",
            "ShaderNodeLightInfo",
            "ShaderNodeShadowRaycast",
        )
    )


def _create_hero_npr_eevee53_per_light_group(colored_ao_group, rim_group):
    """Clean-room MIT Blender 5.3 native per-light Deadlock Hero NPR shader group.

    Uses EEVEE 5.3's native per-light material lighting nodes (``ShaderNodeLightAccumulation``,
    ``ShaderNodeLightEvaluation``, ``ShaderNodeLightInfo``, ``ShaderNodeShadowRaycast``) instead of
    screen-flattened ``ShaderToRGB``:
      - Evaluates every Sun, Point, Spot, and Area light individually in GPU loop (zero hue wash!)
      - Exact per-light attenuation via ``LightEvaluation(DIFFUSE, Normal=L).Factor`` (zero division)
      - Crisp painterly per-light terminator (``NPR Sharpness``) + per-light ``ShadowRaycast``
      - Warm subsurface transmissive band right along each light's shadow edge (``Transmissive Color``)
      - Per-light GGX glossy highlights gated by ``no_specular_at_full_roughness`` & ``Highlight Tint``
      - Per-light directional backlit silhouette rim + soft ambient hemisphere & rough-metal bounce
      - Full Self-Illumination & Alpha support
    """
    import bpy

    name = "Dolly | Deadlock Hero NPR"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing

    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    has_panels = hasattr(group.interface, "new_panel")
    p_rim = group.interface.new_panel("Rim Light", default_closed=False) if has_panels else None
    p_npr = group.interface.new_panel("Deadlock NPR Shading", default_closed=False) if has_panels else None
    p_surf = group.interface.new_panel("Surface Inputs", default_closed=True) if has_panels else None

    def _add_sock(sname, stype, dval, parent, vmin=None, vmax=None):
        kw = {"parent": parent} if parent is not None else {}
        sk = group.interface.new_socket(name=sname, in_out="INPUT", socket_type=stype, **kw)
        sk.default_value = dval
        if vmin is not None and hasattr(sk, "min_value"):
            sk.min_value = float(vmin)
        if vmax is not None and hasattr(sk, "max_value"):
            sk.max_value = float(vmax)
        return sk

    # 1. Rim Light drawer (open by default — front & center in the Shading tab!)
    _add_sock("Rim Color", "NodeSocketColor", (0.96, 0.96, 0.98, 1.0), p_rim)
    _add_sock("Rim Strength", "NodeSocketFloat", 0.22, p_rim, 0.0, 2.0)
    _add_sock("Rim Falloff", "NodeSocketFloat", 4.4, p_rim, 1.0, 6.0)
    _add_sock("Rim Wrap", "NodeSocketFloat", 0.22, p_rim, 0.0, 1.0)
    _add_sock("Direct Rim Boost", "NodeSocketFloat", 0.12, p_rim, 0.0, 1.5)

    # 2. Deadlock NPR Shading drawer (open by default)
    _add_sock("NPR Sharpness", "NodeSocketFloat", 0.45, p_npr, 0.0, 0.92)
    _add_sock("Shadow Softness", "NodeSocketFloat", 0.30, p_npr, 0.0, 2.0)
    _add_sock("Shadow Lift", "NodeSocketFloat", 0.94, p_npr, 0.0, 1.5)
    _add_sock("Environment Tint", "NodeSocketColor", (1.05, 0.96, 1.00, 1.0), p_npr)
    _add_sock("Transmissive Color", "NodeSocketColor", (0.42, 0.16, 0.14, 1.0), p_npr)
    _add_sock("Transmissive Strength", "NodeSocketFloat", 0.0, p_npr, 0.0, 1.5)

    # 3. Surface Inputs drawer (collapsed by default so texture sockets stay tidy!)
    _add_sock("Base Color", "NodeSocketColor", (0.8, 0.8, 0.8, 1.0), p_surf)
    _add_sock("Normal", "NodeSocketVector", (0.0, 0.0, 0.0), p_surf)
    _add_sock("Roughness", "NodeSocketFloat", 0.5, p_surf, 0.0, 1.0)
    _add_sock("Metallic", "NodeSocketFloat", 0.0, p_surf, 0.0, 1.0)
    _add_sock("Material AO", "NodeSocketFloat", 1.0, p_surf, 0.0, 1.0)
    _add_sock("AO Amount", "NodeSocketFloat", 0.60, p_surf, 0.0, 1.0)
    _add_sock("Highlight Tint", "NodeSocketColor", (1.0, 1.0, 1.0, 1.0), p_surf)
    _add_sock("Alpha", "NodeSocketFloat", 1.0, p_surf, 0.0, 1.0)
    _add_sock("Emission Color", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0), p_surf)
    _add_sock("Emission Strength", "NodeSocketFloat", 0.0, p_surf, 0.0, 20.0)
    group.interface.new_socket(name="Shader", in_out="OUTPUT", socket_type="NodeSocketShader")

    nodes, links = group.nodes, group.links
    inp = nodes.new("NodeGroupInput")
    inp.location = (-2100, 0)
    out = nodes.new("NodeGroupOutput")
    out.location = (2200, 0)

    # Clean labeled frames + automatic non-overlapping column layout inside the group.
    def _mk_frame(label: str, color: tuple[float, float, float]):
        fr = nodes.new("NodeFrame")
        fr.label = label
        fr.use_custom_color = True
        fr.color = color
        return fr

    fr_in = _mk_frame("1. Normals, Roughness & Colored AO", (0.18, 0.22, 0.28))
    fr_lit = _mk_frame("2. Blender 5.3 Per-Light NPR & Shadows", (0.24, 0.20, 0.30))
    fr_sss = _mk_frame("3. Subsurface Shadow Terminator", (0.30, 0.18, 0.18))
    fr_spec = _mk_frame("4. Per-Light GGX Specular", (0.20, 0.26, 0.24))
    fr_rim = _mk_frame("5. Per-Light Soft White Rim", (0.16, 0.28, 0.38))
    fr_amb = _mk_frame("6. Ambient Fill, Wrap Rim & Output", (0.20, 0.22, 0.26))

    _sec = [fr_in, -1720.0, 820.0, 0]

    def _set_sec(fr, x0: float, y0: float):
        _sec[0], _sec[1], _sec[2], _sec[3] = fr, x0, y0, 0

    def _place(n):
        idx = _sec[3]
        _sec[3] = idx + 1
        col = idx // 5
        row = idx % 5
        n.location = (_sec[1] + col * 210.0, _sec[2] - row * 175.0)
        n.parent = _sec[0]
        return n

    def _m(op, a, b=None, c=None, *, clamp=False):
        n = _place(nodes.new("ShaderNodeMath"))
        n.operation = op
        n.use_clamp = bool(clamp)
        for idx_i, val in enumerate((a, b, c)):
            if val is None:
                continue
            if hasattr(val, "node"):
                links.new(val, n.inputs[idx_i])
            else:
                n.inputs[idx_i].default_value = float(val)
        return n.outputs[0]

    def _v(op, a, b=None):
        n = _place(nodes.new("ShaderNodeVectorMath"))
        n.operation = op
        if hasattr(a, "node"):
            links.new(a, n.inputs[0])
        else:
            n.inputs[0].default_value = a
        if b is not None:
            idx = 3 if op == "SCALE" else 1
            if hasattr(b, "node"):
                links.new(b, n.inputs[idx])
            else:
                n.inputs[idx].default_value = b
        return n.outputs["Value" if op in {"DOT_PRODUCT", "LENGTH"} else "Vector"]

    _set_sec(fr_in, -1760.0, 820.0)
    geom = _place(nodes.new("ShaderNodeNewGeometry"))
    # Resolve Normal (fallback cleanly to Geometry.Normal when unlinked 0-vector).
    has_n = _m("GREATER_THAN", _v("LENGTH", inp.outputs["Normal"]), 0.001)
    n_sel = _place(nodes.new("ShaderNodeMix"))
    n_sel.data_type = "VECTOR"
    links.new(has_n, n_sel.inputs["Factor"])
    links.new(geom.outputs["Normal"], n_sel.inputs["A"])
    links.new(inp.outputs["Normal"], n_sel.inputs["B"])
    n_unit = _v("NORMALIZE", n_sel.outputs["Result"])

    # 1. Jimenez Multi-Bounce Colored AO on Albedo (kept full for shadows/crevices, softened on lit front!).
    cao = _place(nodes.new("ShaderNodeGroup"))
    cao.node_tree = colored_ao_group
    links.new(inp.outputs["Base Color"], cao.inputs["Albedo"])
    links.new(inp.outputs["Material AO"], cao.inputs["Material AO"])
    links.new(inp.outputs["AO Amount"], cao.inputs["AO Amount"])
    albedo_ao = cao.outputs["Color"]

    clean_alb = _place(nodes.new("ShaderNodeMix"))
    clean_alb.data_type = "RGBA"
    clean_alb.inputs[0].default_value = 0.22
    links.new(inp.outputs["Base Color"], clean_alb.inputs[6])
    links.new(albedo_ao, clean_alb.inputs[7])
    albedo_lit = clean_alb.outputs[2]

    rough = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Roughness"]))
    metal = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Metallic"]))
    ao_c = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Material AO"]))
    spec_gate = _m("ADD", _m("MULTIPLY", _m("SUBTRACT", rough, 0.9960784), -255.0), 1.0, clamp=True)
    diff_w = _m("SUBTRACT", 1.0, metal, clamp=True)
    # Keep metallic conductors (e.g. Seven's weathered bronze pauldrons/gun, Dynamo's brushed chest)
    # richly grounded instead of collapsing into bright dielectric clay at high roughness!
    metal_lobe_w = _m("MULTIPLY", metal, _m("MULTIPLY_ADD", rough, 0.22, 0.28))
    total_diff_w = _m("MAXIMUM", diff_w, metal_lobe_w, clamp=True)

    # 2. Native Blender 5.3 Per-Light Evaluation (runs in EEVEE's native GPU light loop!).
    _set_sec(fr_lit, -760.0, 960.0)
    ev_d = _place(nodes.new("ShaderNodeLightEvaluation"))
    ev_d.mode = "DIFFUSE"
    links.new(geom.outputs["Position"], ev_d.inputs["Position"])
    links.new(n_unit, ev_d.inputs["Normal"])

    # Pass Light Direction L itself as Normal to recover exact distance + spot-cone + area attenuation!
    ev_atten = _place(nodes.new("ShaderNodeLightEvaluation"))
    ev_atten.mode = "DIFFUSE"
    links.new(geom.outputs["Position"], ev_atten.inputs["Position"])
    links.new(ev_d.outputs["Direction"], ev_atten.inputs["Normal"])

    ev_g = _place(nodes.new("ShaderNodeLightEvaluation"))
    ev_g.mode = "GLOSSY"
    links.new(geom.outputs["Position"], ev_g.inputs["Position"])
    links.new(n_unit, ev_g.inputs["Normal"])
    links.new(rough, ev_g.inputs["Roughness"])

    l_info = _place(nodes.new("ShaderNodeLightInfo"))
    shd = _place(nodes.new("ShaderNodeShadowRaycast"))
    links.new(geom.outputs["Position"], shd.inputs["Position"])
    links.new(inp.outputs["Shadow Softness"], shd.inputs["Softness"])

    # Per-light crisp shadow visibility (smoothstep around 0.5 scaled by NPR Sharpness).
    sep_shd = _place(nodes.new("ShaderNodeSeparateColor"))
    links.new(shd.outputs["Color"], sep_shd.inputs["Color"])
    shd_luma = _m(
        "ADD",
        _m("ADD", _m("MULTIPLY", sep_shd.outputs["Red"], 0.2126), _m("MULTIPLY", sep_shd.outputs["Green"], 0.7152)),
        _m("MULTIPLY", sep_shd.outputs["Blue"], 0.0722),
    )
    sharp = _m("MINIMUM", 0.94, _m("MAXIMUM", 0.0, inp.outputs["NPR Sharpness"]))
    shd_hw = _m("MAXIMUM", 0.04, _m("MULTIPLY", 0.45, _m("SUBTRACT", 1.0, sharp)))
    shd_mr = _place(nodes.new("ShaderNodeMapRange"))
    shd_mr.interpolation_type = "SMOOTHSTEP"
    shd_mr.clamp = True
    links.new(shd_luma, shd_mr.inputs["Value"])
    links.new(_m("SUBTRACT", 0.50, shd_hw), shd_mr.inputs["From Min"])
    links.new(_m("ADD", 0.50, shd_hw), shd_mr.inputs["From Max"])
    shd_crisp = shd_mr.outputs["Result"]

    # Per-light signed N dot L -> crisp Deadlock painterly terminator ramp!
    ndotl = _v("DOT_PRODUCT", n_unit, ev_d.outputs["Direction"])
    term_hw = _m("MAXIMUM", 0.02, _m("MULTIPLY", 0.48, _m("SUBTRACT", 1.0, sharp)))
    term_mr = _place(nodes.new("ShaderNodeMapRange"))
    term_mr.interpolation_type = "SMOOTHSTEP"
    term_mr.clamp = True
    links.new(ndotl, term_mr.inputs["Value"])
    links.new(_m("SUBTRACT", 0.06, term_hw), term_mr.inputs["From Min"])
    links.new(_m("ADD", 0.06, term_hw), term_mr.inputs["From Max"])
    npr_form = term_mr.outputs["Result"]

    # Base per-light radiance = LightInfo.Color * LightInfo.Power * ev_atten.Factor.
    light_rgb_pow = _v("SCALE", l_info.outputs["Color"], l_info.outputs["Power"])
    light_irrad = _v("SCALE", light_rgb_pow, ev_atten.outputs["Factor"])

    # Direct live-scene light contribution (moderated so cool dusk sky/sun accents directional form
    # without overpowering Deadlock's exposure-controlled hero key).
    lit_mask = _m("MULTIPLY", npr_form, shd_crisp)
    shd_floor_mix = _place(nodes.new("ShaderNodeMix"))
    shd_floor_mix.data_type = "RGBA"
    shd_floor_mix.inputs[6].default_value = (0.10, 0.09, 0.10, 1.0)
    shd_floor_mix.inputs[7].default_value = (0.34, 0.33, 0.32, 1.0)
    links.new(lit_mask, shd_floor_mix.inputs[0])
    direct_diff_light = _v("SCALE", _v("MULTIPLY", light_irrad, shd_floor_mix.outputs[2]), total_diff_w)

    # 3. Per-Light Warm Transmissive Subsurface Terminator Band (Deadlock's signature warm shadow edge!).
    # Peaks cleanly right along the shadow terminator: 4 * npr_form * (1 - npr_form).
    _set_sec(fr_sss, -760.0, -80.0)
    sss_bell = _m("MULTIPLY", 4.0, _m("MULTIPLY", npr_form, _m("SUBTRACT", 1.0, npr_form)))
    sss_w = _m(
        "MULTIPLY",
        _m("MULTIPLY", sss_bell, inp.outputs["Transmissive Strength"]),
        _m("MULTIPLY", _m("MULTIPLY_ADD", shd_crisp, 0.70, 0.30), diff_w),
    )
    direct_trans_light = _v("SCALE", light_irrad, sss_w)
    trans_tint_col = _v("MULTIPLY", albedo_ao, inp.outputs["Transmissive Color"])

    # 4. Per-Light GGX Specular + Crisp Stepped Per-Light Directional Rim Highlight!
    _set_sec(fr_spec, 160.0, -80.0)
    sep_c = _place(nodes.new("ShaderNodeSeparateColor"))
    links.new(albedo_ao, sep_c.inputs["Color"])
    max_c = _m("MAXIMUM", _m("MAXIMUM", sep_c.outputs["Red"], sep_c.outputs["Green"]), sep_c.outputs["Blue"])
    f0_boost = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.35, _m("MULTIPLY_ADD", max_c, 12.0, 0.35)))
    f0_mix = _place(nodes.new("ShaderNodeMix"))
    f0_mix.data_type = "RGBA"
    f0_mix.inputs[6].default_value = (0.045, 0.045, 0.045, 1.0)
    links.new(metal, f0_mix.inputs[0])
    links.new(albedo_lit, f0_mix.inputs[7])
    f0 = _v("SCALE", f0_mix.outputs[2], f0_boost)

    ndotv = _m("MAXIMUM", 0.0, _v("DOT_PRODUCT", n_unit, geom.outputs["Incoming"]))
    spec_ao = _m(
        "ADD",
        _m("SUBTRACT", _m("POWER", _m("MAXIMUM", 0.001, _m("ADD", ndotv, ao_c)), _m("MAXIMUM", 0.01, _m("MULTIPLY", rough, rough))), 1.0),
        ao_c,
        clamp=True,
    )
    spec_w = _m("MULTIPLY", _m("MULTIPLY", ev_g.outputs["Factor"], shd_crisp), _m("MULTIPLY", spec_gate, spec_ao))
    direct_spec_light = _v("MULTIPLY", _v("SCALE", light_rgb_pow, spec_w), inp.outputs["Highlight Tint"])

    # 5. Per-light soft-white Deadlock NPR directional rim (accumulated in its own LightAccumulation with
    # soft-white Diffuse Color so dark coats/skirts/hair get crisp white rim kicks instead of being
    # crushed by dark albedo!).
    _set_sec(fr_rim, 440.0, 960.0)
    one_minus_nv = _m("SUBTRACT", 1.0, ndotv, clamp=True)
    rim_fresnel = _m("POWER", one_minus_nv, _m("MAXIMUM", 1.0, inp.outputs["Rim Falloff"]))
    rim_dir_mr = _place(nodes.new("ShaderNodeMapRange"))
    rim_dir_mr.interpolation_type = "SMOOTHSTEP"
    rim_dir_mr.clamp = True
    rim_dir_mr.inputs["From Min"].default_value = -0.25
    rim_dir_mr.inputs["From Max"].default_value = 0.40
    links.new(ndotl, rim_dir_mr.inputs["Value"])
    ao_rim_gate = _m("MULTIPLY_ADD", ao_c, 0.75, 0.25, clamp=True)
    rim_w = _m(
        "MULTIPLY",
        _m("MULTIPLY", rim_fresnel, rim_dir_mr.outputs["Result"]),
        _m("MULTIPLY", _m("MULTIPLY", _m("MULTIPLY_ADD", shd_crisp, 0.75, 0.25), ao_rim_gate), _m("MULTIPLY", inp.outputs["Rim Strength"], inp.outputs["Direct Rim Boost"])),
    )
    direct_rim_light = _v("SCALE", light_irrad, rim_w)

    rim_tint_mix = _place(nodes.new("ShaderNodeMix"))
    rim_tint_mix.data_type = "RGBA"
    rim_tint_mix.inputs[0].default_value = 0.86
    links.new(albedo_ao, rim_tint_mix.inputs[6])
    links.new(inp.outputs["Rim Color"], rim_tint_mix.inputs[7])

    acc = nodes.new("ShaderNodeLightAccumulation")
    acc.location = (1280, 420)
    acc.parent = fr_amb
    links.new(direct_diff_light, acc.inputs["Diffuse Light"])
    links.new(albedo_lit, acc.inputs["Diffuse Color"])
    links.new(direct_spec_light, acc.inputs["Glossy Light"])
    links.new(f0, acc.inputs["Glossy Color"])
    links.new(direct_trans_light, acc.inputs["Transmission Light"])
    links.new(trans_tint_col, acc.inputs["Transmission Color"])

    acc_rim = nodes.new("ShaderNodeLightAccumulation")
    acc_rim.location = (1280, 120)
    acc_rim.parent = fr_amb
    links.new(direct_rim_light, acc_rim.inputs["Diffuse Light"])
    links.new(rim_tint_mix.outputs[2], acc_rim.inputs["Diffuse Color"])

    # 6. Exposure-Normalized Camera-Weighted Primary NPR Key + Local SH2 Environment Tint + Tight Wrap Rim
    _set_sec(fr_amb, 1180.0, -240.0)
    l_mix = _place(nodes.new("ShaderNodeMix"))
    l_mix.data_type = "VECTOR"
    l_mix.inputs["Factor"].default_value = 0.50
    l_mix.inputs["A"].default_value = (0.20, -0.25, 0.94)
    links.new(geom.outputs["Incoming"], l_mix.inputs["B"])
    l_npr = _v("NORMALIZE", l_mix.outputs["Result"])
    ndotl_npr = _v("DOT_PRODUCT", n_unit, l_npr)

    hemi_mr = _place(nodes.new("ShaderNodeMapRange"))
    hemi_mr.interpolation_type = "SMOOTHSTEP"
    hemi_mr.clamp = True
    hemi_mr.inputs["From Min"].default_value = -0.68
    hemi_mr.inputs["From Max"].default_value = 0.72
    links.new(ndotl_npr, hemi_mr.inputs["Value"])

    sh_tinted = _v("MULTIPLY", (0.56, 0.52, 0.54), inp.outputs["Environment Tint"])
    lit_tinted = _v("MULTIPLY", (1.46, 1.38, 1.24), inp.outputs["Environment Tint"])
    hemi_col = _place(nodes.new("ShaderNodeMix"))
    hemi_col.data_type = "RGBA"
    links.new(hemi_mr.outputs["Result"], hemi_col.inputs[0])
    links.new(sh_tinted, hemi_col.inputs[6])
    links.new(lit_tinted, hemi_col.inputs[7])

    # Keep rich Jimenez Colored AO in shadows/crevices while using clean uncrushed albedo on lit faces!
    alb_lit_mix = _place(nodes.new("ShaderNodeMix"))
    alb_lit_mix.data_type = "RGBA"
    links.new(hemi_mr.outputs["Result"], alb_lit_mix.inputs[0])
    links.new(albedo_ao, alb_lit_mix.inputs[6])
    links.new(albedo_lit, alb_lit_mix.inputs[7])

    amb_scale = _m("MULTIPLY", inp.outputs["Shadow Lift"], total_diff_w)
    amb_diff_rgb = _v("SCALE", _v("MULTIPLY", alb_lit_mix.outputs[2], hemi_col.outputs[2]), amb_scale)

    # Full-silhouette soft white Deadlock character wrap rim (hair, cheeks, shoulders, sleeves, coat, skirt).
    sky_rim = _place(nodes.new("ShaderNodeGroup"))
    sky_rim.node_tree = rim_group
    links.new(albedo_ao, sky_rim.inputs["Base Color"])
    links.new(n_unit, sky_rim.inputs["Normal"])
    links.new(inp.outputs["Rim Color"], sky_rim.inputs["Rim Color"])
    links.new(inp.outputs["Rim Strength"], sky_rim.inputs["Strength"])
    links.new(inp.outputs["Rim Falloff"], sky_rim.inputs["Falloff"])
    links.new(inp.outputs["Rim Wrap"], sky_rim.inputs["Wrap"])
    links.new(ao_c, sky_rim.inputs["Material AO"])
    sky_rim.inputs["Light Factor"].default_value = 0.92

    # Ambient metallic IBL specular reflection for EEVEE 5.3 (keeps gold badges, helmets & brass crisp!).
    neg_inc = _v("SCALE", geom.outputs["Incoming"], -1.0)
    refl_v = _v("REFLECT", neg_inc, n_unit)
    refl_sep = _place(nodes.new("ShaderNodeSeparateXYZ"))
    links.new(refl_v, refl_sep.inputs[0])
    refl_mr = _place(nodes.new("ShaderNodeMapRange"))
    refl_mr.interpolation_type = "SMOOTHSTEP"
    refl_mr.clamp = True
    refl_mr.inputs["From Min"].default_value = -0.35
    refl_mr.inputs["From Max"].default_value = 0.70
    refl_mr.inputs["To Min"].default_value = 0.28
    refl_mr.inputs["To Max"].default_value = 1.65
    links.new(refl_sep.outputs["Z"], refl_mr.inputs["Value"])
    met_r_att = _m("MULTIPLY_ADD", rough, -0.62, 1.0, clamp=True)
    met_ibl_w = _m("MULTIPLY", _m("MULTIPLY", metal, met_r_att), _m("MULTIPLY", refl_mr.outputs["Result"], _m("MULTIPLY", ao_c, 0.72)))
    met_ibl_rgb = _v("SCALE", _v("MULTIPLY", f0, inp.outputs["Environment Tint"]), met_ibl_w)

    em_out = _v("SCALE", inp.outputs["Emission Color"], inp.outputs["Emission Strength"])
    amb_total_rgb = _v("ADD", _v("ADD", _v("ADD", amb_diff_rgb, met_ibl_rgb), sky_rim.outputs["Rim Color"]), em_out)

    amb_em = nodes.new("ShaderNodeEmission")
    amb_em.inputs["Strength"].default_value = 1.0
    amb_em.location = (1560, -160)
    amb_em.parent = fr_amb
    links.new(amb_total_rgb, amb_em.inputs["Color"])

    add_direct = nodes.new("ShaderNodeAddShader")
    add_direct.location = (1560, 260)
    add_direct.parent = fr_amb
    links.new(acc.outputs["Shader"], add_direct.inputs[0])
    links.new(acc_rim.outputs["Shader"], add_direct.inputs[1])

    add_sh = nodes.new("ShaderNodeAddShader")
    add_sh.location = (1760, 120)
    add_sh.parent = fr_amb
    links.new(add_direct.outputs["Shader"], add_sh.inputs[0])
    links.new(amb_em.outputs["Emission"], add_sh.inputs[1])

    trans_sh = nodes.new("ShaderNodeBsdfTransparent")
    trans_sh.location = (1760, -80)
    trans_sh.parent = fr_amb
    mix_alpha = nodes.new("ShaderNodeMixShader")
    mix_alpha.location = (1960, 40)
    mix_alpha.parent = fr_amb
    links.new(inp.outputs["Alpha"], mix_alpha.inputs["Fac"])
    links.new(trans_sh.outputs["BSDF"], mix_alpha.inputs[1])
    links.new(add_sh.outputs["Shader"], mix_alpha.inputs[2])
    links.new(mix_alpha.outputs["Shader"], out.inputs["Shader"])
    return group


def _create_hero_npr_eevee_group(colored_ao_group, rim_group):
    """Clean-room MIT Deadlock Hero NPR shader group for Blender EEVEE (5.3 native or 4.2-5.2 fallback)."""
    if _has_blender53_light_nodes():
        return _create_hero_npr_eevee53_per_light_group(colored_ao_group, rim_group)
    import bpy

    name = "Dolly | Deadlock Hero NPR"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing

    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    for sname, stype, dval in (
        ("Base Color", "NodeSocketColor", (0.8, 0.8, 0.8, 1.0)),
        ("Normal", "NodeSocketVector", (0.0, 0.0, 0.0)),
        ("Roughness", "NodeSocketFloat", 0.5),
        ("Metallic", "NodeSocketFloat", 0.0),
        ("Material AO", "NodeSocketFloat", 1.0),
        ("AO Amount", "NodeSocketFloat", 0.60),
        ("Alpha", "NodeSocketFloat", 1.0),
        ("Emission Color", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0)),
        ("Emission Strength", "NodeSocketFloat", 0.0),
        ("NPR Sharpness", "NodeSocketFloat", 0.32),
        ("Shadow Lift", "NodeSocketFloat", 0.46),
        ("Rim Strength", "NodeSocketFloat", 0.88),
        ("Rim Falloff", "NodeSocketFloat", 1.80),
    ):
        sk = group.interface.new_socket(name=sname, in_out="INPUT", socket_type=stype)
        sk.default_value = dval
    group.interface.new_socket(name="Shader", in_out="OUTPUT", socket_type="NodeSocketShader")

    nodes, links = group.nodes, group.links
    inp = nodes.new("NodeGroupInput")
    inp.location = (-1200, 0)
    out = nodes.new("NodeGroupOutput")
    out.location = (1200, 0)

    def _m(op, a, b=None, c=None, *, clamp=False):
        n = nodes.new("ShaderNodeMath")
        n.operation = op
        n.use_clamp = bool(clamp)
        for idx_i, val in enumerate((a, b, c)):
            if val is None:
                continue
            if hasattr(val, "node"):
                links.new(val, n.inputs[idx_i])
            else:
                n.inputs[idx_i].default_value = float(val)
        return n.outputs[0]

    def _v(op, a, b=None):
        n = nodes.new("ShaderNodeVectorMath")
        n.operation = op
        if hasattr(a, "node"):
            links.new(a, n.inputs[0])
        else:
            n.inputs[0].default_value = a
        if b is not None:
            idx = 3 if op == "SCALE" else 1
            if hasattr(b, "node"):
                links.new(b, n.inputs[idx])
            else:
                n.inputs[idx].default_value = b
        return n.outputs["Value" if op in {"DOT_PRODUCT", "LENGTH"} else "Vector"]

    geom = nodes.new("ShaderNodeNewGeometry")
    # Resolve Normal (fallback to Geometry.Normal if unlinked 0-vector).
    has_n = _m("GREATER_THAN", _v("LENGTH", inp.outputs["Normal"]), 0.001)
    n_sel = nodes.new("ShaderNodeMix")
    n_sel.data_type = "VECTOR"
    links.new(has_n, n_sel.inputs["Factor"])
    links.new(geom.outputs["Normal"], n_sel.inputs["A"])
    links.new(inp.outputs["Normal"], n_sel.inputs["B"])
    n_unit = _v("NORMALIZE", n_sel.outputs["Result"])

    # 1. Jimenez Multi-Bounce Colored AO on Albedo.
    cao = nodes.new("ShaderNodeGroup")
    cao.node_tree = colored_ao_group
    links.new(inp.outputs["Base Color"], cao.inputs["Albedo"])
    links.new(inp.outputs["Material AO"], cao.inputs["Material AO"])
    links.new(inp.outputs["AO Amount"], cao.inputs["AO Amount"])
    albedo_ao = cao.outputs["Color"]

    # 2. Capture full real-time scene diffuse irradiance (map lights, shadows, sky HDRI, Fast GI).
    diff_bsdf = nodes.new("ShaderNodeBsdfDiffuse")
    diff_bsdf.inputs["Color"].default_value = (1.0, 1.0, 1.0, 1.0)
    links.new(n_unit, diff_bsdf.inputs["Normal"])
    diff_rgb = nodes.new("ShaderNodeShaderToRGB")
    links.new(diff_bsdf.outputs["BSDF"], diff_rgb.inputs["Shader"])
    l_diff = diff_rgb.outputs["Color"]

    # 3. Luminance & light chromaticity preservation + Deadlock hero-readability exposure lift + S-curve.
    # Deadlock lifts hero diffuse illumination slightly above street ambient so heroes always read crisply
    # in overcast alleys without the S-curve crushing shadow midtones (e.g. Haze / Abrams' front coat).
    lum = _m("MAXIMUM", 0.0, _v("DOT_PRODUCT", l_diff, (0.2126, 0.7152, 0.0722)))
    lum_safe = _m("MAXIMUM", lum, 0.0005)
    light_hue = _v("MINIMUM", (3.0, 3.0, 3.0), _v("SCALE", l_diff, _m("DIVIDE", 1.0, lum_safe)))

    lum_hero = _m("MULTIPLY", lum, 2.75)
    sharp = _m("MINIMUM", 0.85, _m("MAXIMUM", 0.0, inp.outputs["NPR Sharpness"]))
    exp_s = _m("DIVIDE", 1.0, _m("MAXIMUM", 0.12, _m("SUBTRACT", 1.0, sharp)))
    level = _m("MULTIPLY", lum_hero, 1.0, clamp=True)
    edge = _m("MINIMUM", level, _m("SUBTRACT", 1.0, level))
    curve = _m("MULTIPLY", 0.5, _m("POWER", _m("MAXIMUM", 0.0, _m("MULTIPLY", 2.0, edge)), exp_s))
    is_hi = _m("GREATER_THAN", level, 0.5)
    shaped = _m("ADD", curve, _m("MULTIPLY", is_hi, _m("SUBTRACT", 1.0, _m("MULTIPLY", 2.0, curve))))

    # Blend 72% natural lifted linear diffuse + 28% sharpness-shaped diffuse so dark street canyons never
    # crush hero midtones (Abrams coat/trousers, Seven jumpsuit), while preserving Deadlock's NPR terminator!
    hdr_excess = _m("MAXIMUM", 0.0, _m("SUBTRACT", lum_hero, 1.0))
    lit_lum = _m("ADD", _m("ADD", _m("MULTIPLY", lum_hero, 0.72), _m("MULTIPLY", shaped, 0.28)), _m("MULTIPLY", hdr_excess, 0.65))
    lit_irrad = _v("SCALE", light_hue, lit_lum)

    # 4. Wrapped hemisphere bounce fill (bright cool-lavender sky top / soft snow-bounce bottom).
    sep_hn = nodes.new("ShaderNodeSeparateXYZ")
    links.new(n_unit, sep_hn.inputs[0])
    hemi_mr = nodes.new("ShaderNodeMapRange")
    hemi_mr.clamp = True
    hemi_mr.inputs["From Min"].default_value = -0.65
    hemi_mr.inputs["From Max"].default_value = 0.75
    links.new(sep_hn.outputs["Z"], hemi_mr.inputs["Value"])
    hemi_col = nodes.new("ShaderNodeMix")
    hemi_col.data_type = "RGBA"
    hemi_col.inputs[6].default_value = (0.36, 0.39, 0.55, 1.0)
    hemi_col.inputs[7].default_value = (0.64, 0.72, 0.90, 1.0)
    links.new(hemi_mr.outputs["Result"], hemi_col.inputs[0])

    ao_fill = _m("MULTIPLY_ADD", inp.outputs["Material AO"], 0.65, 0.35)
    shd_w = _m("MULTIPLY_ADD", shaped, -0.55, 1.0, clamp=True)
    shd_scale = _m("MULTIPLY", inp.outputs["Shadow Lift"], _m("MULTIPLY", ao_fill, shd_w))
    shadow_irrad = _v("SCALE", hemi_col.outputs[2], shd_scale)
    final_irrad = _v("ADD", lit_irrad, shadow_irrad)

    # 5. Deadlock no_specular_at_full_roughness gate + dielectric/rough-metallic energy split.
    # Rough hero conductors (e.g. Seven's weathered brass helmet/pauldrons, Abrams' revolver) receive
    # wide-lobe hemisphere irradiance bounce (metal * (0.48 + 0.50 * rough)) so they never collapse black
    # in EEVEE ShaderToRGB!
    rough = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Roughness"]))
    metal = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Metallic"]))
    spec_gate = _m("ADD", _m("MULTIPLY", _m("SUBTRACT", rough, 0.9960784), -255.0), 1.0, clamp=True)
    diff_w = _m("SUBTRACT", 1.0, _m("MULTIPLY", metal, spec_gate), clamp=True)
    metal_lobe_w = _m("MULTIPLY", metal, _m("MULTIPLY_ADD", rough, 0.50, 0.48))
    total_irrad_w = _m("MAXIMUM", diff_w, metal_lobe_w, clamp=True)
    # Soft pastel shadow veil matching Deadlock hero readability (lifts dark navy/blue cloth subtly).
    albedo_veil = nodes.new("ShaderNodeMix")
    albedo_veil.data_type = "RGBA"
    albedo_veil.inputs[7].default_value = (0.46, 0.49, 0.58, 1.0)
    veil_f = _m("MULTIPLY", 0.14, _m("SUBTRACT", 1.0, _m("MULTIPLY", metal, 0.85), clamp=True))
    links.new(veil_f, albedo_veil.inputs[0])
    links.new(albedo_ao, albedo_veil.inputs[6])
    diff_out = _v("SCALE", _v("MULTIPLY", albedo_veil.outputs[2], final_irrad), total_irrad_w)

    # 6. Glossy / Metallic F0 capture with Specular AO & dark-leather specular floor (>= 0.35).
    sep_c = nodes.new("ShaderNodeSeparateColor")
    links.new(albedo_ao, sep_c.inputs["Color"])
    max_c = _m("MAXIMUM", _m("MAXIMUM", sep_c.outputs["Red"], sep_c.outputs["Green"]), sep_c.outputs["Blue"])
    f0_boost = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.35, _m("MULTIPLY_ADD", max_c, 12.0, 0.35)))
    f0_mix = nodes.new("ShaderNodeMix")
    f0_mix.data_type = "RGBA"
    f0_mix.inputs[6].default_value = (0.045, 0.045, 0.045, 1.0)
    links.new(metal, f0_mix.inputs[0])
    links.new(albedo_ao, f0_mix.inputs[7])
    f0 = _v("SCALE", f0_mix.outputs[2], f0_boost)

    ndotv = _m("MAXIMUM", 0.0, _v("DOT_PRODUCT", n_unit, geom.outputs["Incoming"]))
    ao_c = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Material AO"]))
    spec_ao = _m(
        "ADD",
        _m("SUBTRACT", _m("POWER", _m("MAXIMUM", 0.001, _m("ADD", ndotv, ao_c)), _m("MAXIMUM", 0.01, _m("MULTIPLY", rough, rough))), 1.0),
        ao_c,
        clamp=True,
    )
    gloss_bsdf = nodes.new("ShaderNodeBsdfGlossy")
    links.new(f0, gloss_bsdf.inputs["Color"])
    links.new(rough, gloss_bsdf.inputs["Roughness"])
    links.new(n_unit, gloss_bsdf.inputs["Normal"])
    gloss_rgb = nodes.new("ShaderNodeShaderToRGB")
    links.new(gloss_bsdf.outputs["BSDF"], gloss_rgb.inputs["Shader"])
    spec_out = _v("SCALE", gloss_rgb.outputs["Color"], _m("MULTIPLY", spec_gate, spec_ao))

    # 7. Deadlock wrapped upward-biased Fresnel rim modulated by local light level.
    rim_lf = _m("MINIMUM", 1.45, _m("MAXIMUM", 0.35, _m("MULTIPLY_ADD", lum, 0.55, 0.42)))
    rim_n = nodes.new("ShaderNodeGroup")
    rim_n.node_tree = rim_group
    links.new(albedo_ao, rim_n.inputs["Base Color"])
    links.new(n_unit, rim_n.inputs["Normal"])
    links.new(inp.outputs["Rim Strength"], rim_n.inputs["Strength"])
    links.new(inp.outputs["Rim Falloff"], rim_n.inputs["Falloff"])
    links.new(ao_c, rim_n.inputs["Material AO"])
    links.new(rim_lf, rim_n.inputs["Light Factor"])

    # 8. Self-illumination + total shaded emission + Alpha transparency support.
    em_out = _v("SCALE", inp.outputs["Emission Color"], inp.outputs["Emission Strength"])
    total_rgb = _v("ADD", _v("ADD", _v("ADD", diff_out, spec_out), rim_n.outputs["Rim Color"]), em_out)

    em_sh = nodes.new("ShaderNodeEmission")
    em_sh.inputs["Strength"].default_value = 1.0
    links.new(total_rgb, em_sh.inputs["Color"])

    trans_sh = nodes.new("ShaderNodeBsdfTransparent")
    mix_alpha = nodes.new("ShaderNodeMixShader")
    links.new(inp.outputs["Alpha"], mix_alpha.inputs["Fac"])
    links.new(trans_sh.outputs["BSDF"], mix_alpha.inputs[1])
    links.new(em_sh.outputs["Emission"], mix_alpha.inputs[2])
    links.new(mix_alpha.outputs["Shader"], out.inputs["Shader"])
    return group


def _find_gltf_orm_ao_socket(nt):
    """Locate the Red (Ambient Occlusion) output of glTF's packed _orm Separate Color node."""
    for node in nt.nodes:
        if node.type == "SEPARATE_COLOR":
            col_in = node.inputs.get("Color")
            if col_in is not None and col_in.is_linked:
                src = col_in.links[0].from_node
                if src.type == "TEX_IMAGE" and src.image is not None and "_orm" in src.image.name.casefold():
                    return node.outputs.get("Red")
    return None


def _get_or_create_hero_outline_material(tint_srgb: tuple[float, float, float]):
    """Build shadow-safe backface-culled Deadlock ink outline material tinted by ``g_vSolidOutlineTint1``."""
    import bpy

    r = max(0.0, min(1.0, float(tint_srgb[0])))
    g = max(0.0, min(1.0, float(tint_srgb[1])))
    b = max(0.0, min(1.0, float(tint_srgb[2])))
    key = f"Dolly | Hero Outline {int(r*255):02x}{int(g*255):02x}{int(b*255):02x}"
    existing = bpy.data.materials.get(key)
    if existing is not None:
        return existing
    mat = bpy.data.materials.new(key)
    mat.use_nodes = True
    if hasattr(mat, "use_backface_culling"):
        mat.use_backface_culling = True
    if hasattr(mat, "use_backface_culling_shadow"):
        mat.use_backface_culling_shadow = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    out.location = (520, 0)
    lp = nt.nodes.new("ShaderNodeLightPath")
    lp.location = (-360, 200)
    geom = nt.nodes.new("ShaderNodeNewGeometry")
    geom.location = (-360, -20)
    front_face = nt.nodes.new("ShaderNodeMath")
    front_face.operation = "SUBTRACT"
    front_face.inputs[0].default_value = 1.0
    front_face.use_clamp = True
    front_face.location = (-160, 20)
    nt.links.new(geom.outputs["Backfacing"], front_face.inputs[1])
    cam_front = nt.nodes.new("ShaderNodeMath")
    cam_front.operation = "MULTIPLY"
    cam_front.use_clamp = True
    cam_front.location = (40, 140)
    nt.links.new(lp.outputs["Is Camera Ray"], cam_front.inputs[0])
    nt.links.new(front_face.outputs[0], cam_front.inputs[1])
    tr = nt.nodes.new("ShaderNodeBsdfTransparent")
    tr.location = (40, -80)
    em = nt.nodes.new("ShaderNodeEmission")
    # Darken g_vSolidOutlineTint1 into Deadlock's deep ink charcoal range (never glowing neon red!).
    em.inputs["Color"].default_value = (
        0.004 + _srgb_to_linear(r) * 0.10,
        0.004 + _srgb_to_linear(g) * 0.10,
        0.008 + _srgb_to_linear(b) * 0.12,
        1.0,
    )
    em.inputs["Strength"].default_value = 1.0
    em.location = (40, -220)
    # Visible ONLY to front-facing camera rays (works in BOTH EEVEE 5.3 and Cycles 5.3; Cycles ignores
    # mat.use_backface_culling so without (1 - Backfacing) the Solidify shell covers the hero in black!).
    mix = nt.nodes.new("ShaderNodeMixShader")
    mix.location = (280, 0)
    nt.links.new(cam_front.outputs[0], mix.inputs["Fac"])
    nt.links.new(tr.outputs["BSDF"], mix.inputs[1])
    nt.links.new(em.outputs["Emission"], mix.inputs[2])
    nt.links.new(mix.outputs["Shader"], out.inputs["Surface"])
    return mat


def _create_hero_npr_cycles_fill_group():
    """Clean-room MIT Cycles hero NPR exposure-normalized wrap fill & rim compositor group.

    Matches EEVEE 5.3's camera-weighted primary NPR key + local SH2 ``Environment Tint`` while
    preserving Cycles' live Principled BSDF glossy/shadows and exact Alpha transparency.
    """
    import bpy

    name = "Dolly | Deadlock Hero NPR (Cycles)"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing

    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    group.interface.new_socket(name="Principled Shader", in_out="INPUT", socket_type="NodeSocketShader")
    group.interface.new_socket(name="Rim Color", in_out="INPUT", socket_type="NodeSocketColor")
    group.interface.new_socket(name="Base Color", in_out="INPUT", socket_type="NodeSocketColor")
    group.interface.new_socket(name="AO Color", in_out="INPUT", socket_type="NodeSocketColor")
    group.interface.new_socket(name="Normal", in_out="INPUT", socket_type="NodeSocketVector")
    met_s = group.interface.new_socket(name="Metallic", in_out="INPUT", socket_type="NodeSocketFloat")
    met_s.default_value = 0.0
    et_s = group.interface.new_socket(name="Environment Tint", in_out="INPUT", socket_type="NodeSocketColor")
    et_s.default_value = (1.05, 0.96, 1.00, 1.0)
    sl_s = group.interface.new_socket(name="Shadow Lift", in_out="INPUT", socket_type="NodeSocketFloat")
    sl_s.default_value = 0.94
    al_s = group.interface.new_socket(name="Alpha", in_out="INPUT", socket_type="NodeSocketFloat")
    al_s.default_value = 1.0
    en_s = group.interface.new_socket(name="Enable NPR Fill", in_out="INPUT", socket_type="NodeSocketFloat")
    en_s.default_value = 1.0
    group.interface.new_socket(name="Shader", in_out="OUTPUT", socket_type="NodeSocketShader")

    nodes, links = group.nodes, group.links
    inp = nodes.new("NodeGroupInput")
    inp.location = (-1040, 0)
    out = nodes.new("NodeGroupOutput")
    out.location = (1180, 0)

    geom = nodes.new("ShaderNodeNewGeometry")
    geom.location = (-820, 260)
    n_len = nodes.new("ShaderNodeVectorMath")
    n_len.operation = "LENGTH"
    n_len.location = (-820, 40)
    links.new(inp.outputs["Normal"], n_len.inputs[0])
    has_n = nodes.new("ShaderNodeMath")
    has_n.operation = "GREATER_THAN"
    has_n.inputs[1].default_value = 0.001
    has_n.location = (-640, 40)
    links.new(n_len.outputs["Value"], has_n.inputs[0])
    n_sel = nodes.new("ShaderNodeMix")
    n_sel.data_type = "VECTOR"
    n_sel.location = (-460, 140)
    links.new(has_n.outputs[0], n_sel.inputs["Factor"])
    links.new(geom.outputs["Normal"], n_sel.inputs["A"])
    links.new(inp.outputs["Normal"], n_sel.inputs["B"])
    n_unit = nodes.new("ShaderNodeVectorMath")
    n_unit.operation = "NORMALIZE"
    n_unit.location = (-280, 140)
    links.new(n_sel.outputs["Result"], n_unit.inputs[0])

    # Camera-weighted upper-front NPR key matching EEVEE 5.3's Deadlock Hero NPR direction.
    l_mix = nodes.new("ShaderNodeMix")
    l_mix.data_type = "VECTOR"
    l_mix.inputs["Factor"].default_value = 0.50
    l_mix.inputs["A"].default_value = (0.20, -0.25, 0.94)
    l_mix.location = (-460, -140)
    links.new(geom.outputs["Incoming"], l_mix.inputs["B"])
    l_norm = nodes.new("ShaderNodeVectorMath")
    l_norm.operation = "NORMALIZE"
    l_norm.location = (-280, -140)
    links.new(l_mix.outputs["Result"], l_norm.inputs[0])

    dot = nodes.new("ShaderNodeVectorMath")
    dot.operation = "DOT_PRODUCT"
    dot.location = (-100, 20)
    links.new(n_unit.outputs["Vector"], dot.inputs[0])
    links.new(l_norm.outputs["Vector"], dot.inputs[1])

    mr = nodes.new("ShaderNodeMapRange")
    mr.interpolation_type = "SMOOTHSTEP"
    mr.clamp = True
    mr.inputs["From Min"].default_value = -0.68
    mr.inputs["From Max"].default_value = 0.72
    mr.location = (80, 20)
    links.new(dot.outputs["Value"], mr.inputs["Value"])

    # Calibrated Cycles wrap key (0.52..1.18 * EnvTint) paired with live Principled BSDF for 1:1 EEVEE parity.
    sh_c = nodes.new("ShaderNodeVectorMath")
    sh_c.operation = "MULTIPLY"
    sh_c.inputs[0].default_value = (0.44, 0.41, 0.42)
    sh_c.location = (80, -240)
    links.new(inp.outputs["Environment Tint"], sh_c.inputs[1])

    lit_c = nodes.new("ShaderNodeVectorMath")
    lit_c.operation = "MULTIPLY"
    lit_c.inputs[0].default_value = (1.12, 1.06, 0.96)
    lit_c.location = (80, -400)
    links.new(inp.outputs["Environment Tint"], lit_c.inputs[1])

    key_mix = nodes.new("ShaderNodeMix")
    key_mix.data_type = "RGBA"
    key_mix.location = (280, -220)
    links.new(mr.outputs["Result"], key_mix.inputs[0])
    links.new(sh_c.outputs["Vector"], key_mix.inputs[6])
    links.new(lit_c.outputs["Vector"], key_mix.inputs[7])

    # Use AO Color in shadows and clean Base Color on lit front faces.
    alb_mix = nodes.new("ShaderNodeMix")
    alb_mix.data_type = "RGBA"
    alb_mix.location = (280, 40)
    links.new(mr.outputs["Result"], alb_mix.inputs[0])
    links.new(inp.outputs["AO Color"], alb_mix.inputs[6])
    links.new(inp.outputs["Base Color"], alb_mix.inputs[7])

    fill_rgb = nodes.new("ShaderNodeVectorMath")
    fill_rgb.operation = "MULTIPLY"
    fill_rgb.location = (480, -80)
    links.new(alb_mix.outputs[2], fill_rgb.inputs[0])
    links.new(key_mix.outputs[2], fill_rgb.inputs[1])

    fill_gate = nodes.new("ShaderNodeMath")
    fill_gate.operation = "MULTIPLY"
    fill_gate.location = (480, -280)
    links.new(inp.outputs["Shadow Lift"], fill_gate.inputs[0])
    links.new(inp.outputs["Enable NPR Fill"], fill_gate.inputs[1])

    # Attenuate diffuse NPR wrap on Metallic=1 conductors (0.38x) so metallic hero armor/weapons rely
    # on Cycles' physical glossy reflections instead of washing out pale or turning too dark!
    met_att = nodes.new("ShaderNodeMath")
    met_att.operation = "MULTIPLY_ADD"
    met_att.inputs[1].default_value = -0.62
    met_att.inputs[2].default_value = 1.0
    met_att.use_clamp = True
    met_att.location = (480, -440)
    links.new(inp.outputs["Metallic"], met_att.inputs[0])

    fill_gate_m = nodes.new("ShaderNodeMath")
    fill_gate_m.operation = "MULTIPLY"
    fill_gate_m.location = (580, -340)
    links.new(fill_gate.outputs[0], fill_gate_m.inputs[0])
    links.new(met_att.outputs[0], fill_gate_m.inputs[1])

    fill_scaled = nodes.new("ShaderNodeVectorMath")
    fill_scaled.operation = "SCALE"
    fill_scaled.location = (660, -120)
    links.new(fill_rgb.outputs["Vector"], fill_scaled.inputs[0])
    links.new(fill_gate_m.outputs[0], fill_scaled.inputs[3])

    total_em = nodes.new("ShaderNodeVectorMath")
    total_em.operation = "ADD"
    total_em.location = (820, -120)
    links.new(fill_scaled.outputs["Vector"], total_em.inputs[0])
    links.new(inp.outputs["Rim Color"], total_em.inputs[1])

    # Gate stylized NPR fill/rim emission to Camera + Glossy rays only so heroes keep their exact
    # stylized look and reflections in Cycles without radiating fake diffuse light into their own cast shadow!
    lp_c = nodes.new("ShaderNodeLightPath")
    lp_c.location = (660, -340)
    vis_cg = nodes.new("ShaderNodeMath")
    vis_cg.operation = "MAXIMUM"
    vis_cg.use_clamp = True
    vis_cg.location = (820, -340)
    links.new(lp_c.outputs["Is Camera Ray"], vis_cg.inputs[0])
    links.new(lp_c.outputs["Is Glossy Ray"], vis_cg.inputs[1])

    em_str = nodes.new("ShaderNodeMath")
    em_str.operation = "MULTIPLY"
    em_str.location = (880, -240)
    links.new(inp.outputs["Alpha"], em_str.inputs[0])
    links.new(vis_cg.outputs[0], em_str.inputs[1])

    em_n = nodes.new("ShaderNodeEmission")
    em_n.location = (960, -120)
    links.new(total_em.outputs["Vector"], em_n.inputs["Color"])
    links.new(em_str.outputs[0], em_n.inputs["Strength"])

    add_sh = nodes.new("ShaderNodeAddShader")
    add_sh.location = (1040, 40)
    links.new(inp.outputs["Principled Shader"], add_sh.inputs[0])
    links.new(em_n.outputs["Emission"], add_sh.inputs[1])
    links.new(add_sh.outputs["Shader"], out.inputs["Shader"])
    return group


def _sample_hero_sh2_env_tint(scene, map_col, pos_native, *, lightmap_dc_exr: str = "") -> tuple[float, float, float]:
    """Sample local Source 2 Baked SH2 irradiance around a hero to drive warm/cool Environment Tint."""
    import bpy
    from mathutils import Vector
    import numpy as np

    default_tint = (1.05, 0.96, 1.00)
    if map_col is None or pos_native is None:
        return default_tint
    dc_img = next(
        (img for img in bpy.data.images if "sh2_dc" in img.name.casefold() and img.size[0] > 0),
        None,
    )
    loaded_temp = False
    if dc_img is None and lightmap_dc_exr and Path(lightmap_dc_exr).is_file():
        try:
            dc_img = bpy.data.images.load(str(lightmap_dc_exr), check_existing=False)
            loaded_temp = True
        except Exception:
            dc_img = None
    if dc_img is None or dc_img.size[0] <= 0:
        return default_tint
    try:
        w, h = int(dc_img.size[0]), int(dc_img.size[1])
        pix = np.empty(w * h * 4, dtype=np.float32)
        dc_img.pixels.foreach_get(pix)
        pix = pix.reshape(h, w, 4)[:, :, :3]
        if loaded_temp:
            bpy.data.images.remove(dc_img)
            dc_img = None
        dg = bpy.context.evaluated_depsgraph_get()
        origin = Vector((float(pos_native[0]), float(pos_native[1]), float(pos_native[2])))
        samples = []
        probe_rays = [
            (origin + Vector((dx, dy, 1.6)), Vector((0.0, 0.0, -1.0)), 8.0)
            for dx, dy in ((0.0, 2.0), (0.0, -2.0), (2.0, 0.0), (-2.0, 0.0), (1.5, 1.5), (-1.5, -1.5))
        ]
        # Also sample surrounding walls at chest height so indoor rooms & neon alleys bleed color cleanly!
        chest = origin + Vector((0.0, 0.0, 1.25))
        for dx, dy in ((1.0, 0.0), (-1.0, 0.0), (0.0, 1.0), (0.0, -1.0)):
            probe_rays.append((chest, Vector((dx, dy, 0.0)), 6.0))
        for pt, direction, dist in probe_rays:
            ok, _loc, _nrm, fi, ho, _m = scene.ray_cast(dg, pt, direction, distance=dist)
            if ok and ho is not None and ho.type == "MESH" and ho.data and len(ho.data.uv_layers) >= 3:
                poly = ho.data.polygons[fi]
                uvl = ho.data.uv_layers[2].data
                uvs = [uvl[li].uv for li in poly.loop_indices]
                if not uvs:
                    continue
                u = max(0.0, min(1.0, sum(float(uv[0]) for uv in uvs) / len(uvs)))
                v = max(0.0, min(1.0, sum(float(uv[1]) for uv in uvs) / len(uvs)))
                rgb = pix[int(v * (h - 1)), int(u * (w - 1))]
                if float(rgb.max()) > 0.01:
                    samples.append(rgb)
        if not samples:
            return default_tint
        med = np.median(np.stack(samples, axis=0), axis=0)
        lum = max(0.01, float(0.2126 * med[0] + 0.7152 * med[1] + 0.0722 * med[2]))
        norm = med / lum
        return (
            round(max(0.75, min(1.30, float(norm[0]) * 0.55 + 1.04 * 0.45)), 4),
            round(max(0.75, min(1.30, float(norm[1]) * 0.55 + 0.99 * 0.45)), 4),
            round(max(0.75, min(1.30, float(norm[2]) * 0.55 + 0.95 * 0.45)), 4),
        )
    except Exception:
        if loaded_temp and dc_img is not None:
            try:
                bpy.data.images.remove(dc_img)
            except Exception:
                pass
        return default_tint


def _apply_hero_npr_shader(
    scene,
    objects,
    *,
    rim_strength: float = 0.0,
    hero_name: str | None = None,
    env_tint: tuple[float, float, float] = (1.05, 0.96, 1.00),
) -> dict:
    """Attach clean-room MIT ``Dolly | Deadlock Hero NPR`` dual-engine shader and outlines to all heroes.

    Every hero material gets a clean, artist-friendly 3-frame Shading tab layout with zero purple
    driver locks:
      - ``1. Source 2 Textures`` (left): neatly stacked glTF / Source 2 maps.
      - ``2. Deadlock Hero NPR (EEVEE 5.3)`` (top-center, teal): a gold per-hero
        ``Dolly | <Hero> Rim Controls`` card (Tab -> 9 clean sliders updating the whole hero at once;
        unplug any wire on ``Dolly | Deadlock Hero NPR`` for per-material overrides) ->
        ``Dolly | Deadlock Hero NPR`` (collapsible ``Rim Light`` / ``Deadlock NPR Shading`` drawers) ->
        ``OutputMaterial(target='EEVEE')``.
      - ``3. Cycles Fallback`` (bottom-center): matched Principled BSDF + ``Dolly | Hero NPR Rim`` +
        ``Dolly | Deadlock Hero NPR (Cycles)`` -> ``OutputMaterial(target='CYCLES')``.
    Opaque hero meshes (unless ``F_DISABLE_NPR_OUTLINE == 1``) also get a non-destructive
    ``Dolly | NPR Outline`` Solidify inverted-hull ink outline driven by ``dolly_hero_outline_width``.
    """
    import bpy

    colored_ao_group = _create_hero_colored_ao_group()
    rim_group = _create_hero_npr_rim_group()
    spec_gate_group = _create_hero_specular_gate_group()
    hero_npr_group = _create_hero_npr_eevee_group(colored_ao_group, rim_group)
    hero_npr_cycles_group = _create_hero_npr_cycles_fill_group()
    is_eevee53 = "Shadow Softness" in {s.name for s in hero_npr_group.interface.items_tree if getattr(s, "in_out", None) == "INPUT"}
    rim_ctrl_group = _create_hero_rim_controls_group(
        hero_name=hero_name,
        rim_strength=float(rim_strength),
        rim_falloff=4.4,
        rim_wrap=0.22,
        direct_rim_boost=0.12,
        npr_sharpness=0.45 if is_eevee53 else 0.32,
        shadow_softness=0.30,
        shadow_lift=0.80 if is_eevee53 else 0.42,
        env_tint=env_tint,
    )
    visited = set()
    wired_cycles = 0
    wired_eevee = 0
    outlined_meshes = 0
    mat_outline_info: dict[int, tuple[bool, tuple[float, float, float]]] = {}

    # Fix Source2Viewer glTF COLOR_0 gamma mismatch on hero F_VERTEX_COLOR meshes:
    # Source 2 stores sRGB bytes in COLOR_0 (e.g. Geist fur shawl 0.231, Pocket hair 0.16),
    # which Blender's glTF importer treats as linear (making them ~5.4x too bright).
    for obj in objects:
        if obj.type != "MESH" or not obj.data or obj.data.get("_dolly_vc_linearized"):
            continue
        ca = obj.data.color_attributes.get("Color")
        if ca is not None and len(ca.data) > 0:
            try:
                import numpy as np
                n_items = len(ca.data)
                buf = np.empty(n_items * 4, dtype=np.float32)
                ca.data.foreach_get("color", buf)
                rgb = buf.reshape(n_items, 4)[:, :3]
                lin = np.where(rgb <= 0.04045, rgb / 12.92, np.power(np.maximum((rgb + 0.055) / 1.055, 0.0), 2.4))
                buf.reshape(n_items, 4)[:, :3] = lin
                ca.data.foreach_set("color", buf)
                obj.data["_dolly_vc_linearized"] = 1
            except Exception:
                pass

    for obj in objects:
        if obj.type != "MESH" or not obj.data:
            continue
        for slot in obj.material_slots:
            mat = slot.material
            if mat is None or mat.as_pointer() in visited or not mat.use_nodes or not mat.node_tree:
                continue
            visited.add(mat.as_pointer())
            nt = mat.node_tree
            bsdf = next((n for n in nt.nodes if n.type == "BSDF_PRINCIPLED"), None)
            out_node = next((n for n in nt.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output), None)
            if bsdf is None or out_node is None or not out_node.inputs["Surface"].is_linked:
                continue
            live_sh = out_node.inputs["Surface"].links[0].from_socket

            # Extract hero Material AO, Rim Light Mask/Tint, Transmissive tint, Highlight tint, and Outline tint.
            ao_socket = _find_gltf_orm_ao_socket(nt)
            ao_amount = 0.60
            trans_tint_lin = (0.42, 0.16, 0.14, 1.0)
            has_trans_col = False
            hi_tint_lin = (1.0, 1.0, 1.0, 1.0)
            outline_disable = False
            outline_tint_srgb = (0.055, 0.018, 0.018)
            is_trans_smoke = any(k in mat.name.casefold() for k in ("smoke", "glow", "fx"))
            rim_mask = 0.0 if is_trans_smoke else 1.0
            rim_mat_tint = None
            vmat_h = mat.get("vmat") if hasattr(mat, "get") else None
            if isinstance(vmat_h, dict) or hasattr(vmat_h, "to_dict"):
                vd_h = vmat_h.to_dict() if hasattr(vmat_h, "to_dict") else dict(vmat_h)
                ip_h = vd_h.get("IntParams") if isinstance(vd_h.get("IntParams"), dict) else {}
                # Preserve pure additive translucent glass/flame shells (e.g. Dynamo glass dome, Infernus
                # ember auras) and pure unlit voids (e.g. Dynamo cosmic void) directly as authored!
                if bool(ip_h.get("F_ADDITIVE_BLEND")) or bool(ip_h.get("F_UNLIT")):
                    mat_outline_info[mat.as_pointer()] = (True, outline_tint_srgb)
                    continue
                fp_h = vd_h.get("FloatParams") if isinstance(vd_h.get("FloatParams"), dict) else {}
                vp_h = vd_h.get("VectorParams") if isinstance(vd_h.get("VectorParams"), dict) else {}
                tp_h = vd_h.get("TextureParams") if isinstance(vd_h.get("TextureParams"), dict) else {}
                if fp_h.get("g_flTexelAOAmount1") is not None:
                    ao_amount = max(0.0, min(1.0, float(fp_h["g_flTexelAOAmount1"])))
                is_trans_smoke = is_trans_smoke or bool(ip_h.get("F_TRANSLUCENT")) or bool(ip_h.get("F_ADDITIVE_BLEND"))
                outline_disable = bool(ip_h.get("F_DISABLE_NPR_OUTLINE")) or bool(ip_h.get("F_ALPHA_TEST")) or is_trans_smoke
                if is_trans_smoke:
                    rim_mask = 0.0
                else:
                    rm_vec = vp_h.get("TextureRimLightMask1")
                    if isinstance(rm_vec, (list, tuple)) and len(rm_vec) >= 1:
                        rim_mask = max(0.0, min(1.0, float(rm_vec[0])))
                    rt_vec = vp_h.get("g_vNPRRimLightTint1")
                    if isinstance(rt_vec, (list, tuple)) and len(rt_vec) >= 3:
                        rt_r, rt_g, rt_b = float(rt_vec[0]), float(rt_vec[1]), float(rt_vec[2])
                        if max(rt_r, rt_g, rt_b) > 0.02 and min(rt_r, rt_g, rt_b) < 0.98:
                            rim_mat_tint = (
                                _srgb_to_linear(rt_r),
                                _srgb_to_linear(rt_g),
                                _srgb_to_linear(rt_b),
                                1.0,
                            )
                t_vec = vp_h.get("TextureNprTramsissiveColor1") or vp_h.get("g_vNprTransmissiveColor1")
                if isinstance(t_vec, (list, tuple)) and len(t_vec) >= 3 and max(float(v) for v in t_vec[:3]) > 0.01:
                    has_trans_col = True
                    trans_tint_lin = (
                        _srgb_to_linear(float(t_vec[0])),
                        _srgb_to_linear(float(t_vec[1])),
                        _srgb_to_linear(float(t_vec[2])),
                        1.0,
                    )
                t_tex = str(tp_h.get("g_tNprTransmissiveColor") or "").casefold()
                if t_tex and "black" not in t_tex and "default_" not in t_tex:
                    has_trans_col = True
                ht_vec = vp_h.get("g_vHighlightTint1")
                ht_bri = (
                    float(fp_h["g_flHighlightTintBrightness1"])
                    if fp_h.get("g_flHighlightTintBrightness1") is not None
                    else 1.0
                )
                if isinstance(ht_vec, (list, tuple)) and len(ht_vec) >= 3:
                    hi_tint_lin = (
                        _srgb_to_linear(float(ht_vec[0])) * ht_bri,
                        _srgb_to_linear(float(ht_vec[1])) * ht_bri,
                        _srgb_to_linear(float(ht_vec[2])) * ht_bri,
                        1.0,
                    )
                elif abs(ht_bri - 1.0) > 0.02:
                    hi_tint_lin = (ht_bri, ht_bri, ht_bri, 1.0)
                ol_vec = vp_h.get("g_vSolidOutlineTint1")
                if isinstance(ol_vec, (list, tuple)) and len(ol_vec) >= 3:
                    outline_tint_srgb = (float(ol_vec[0]), float(ol_vec[1]), float(ol_vec[2]))
            ao_amount *= 0.68
            mat_outline_info[mat.as_pointer()] = (outline_disable, outline_tint_srgb)

            bc = bsdf.inputs.get("Base Color")
            orig_bc_socket = bc.links[0].from_socket if (bc is not None and bc.is_linked) else None
            orig_bc_val = tuple(bc.default_value) if bc is not None else (0.8, 0.8, 0.8, 1.0)
            nrm_in = bsdf.inputs.get("Normal")
            nrm_socket = nrm_in.links[0].from_socket if (nrm_in is not None and nrm_in.is_linked) else None
            rough_in = bsdf.inputs.get("Roughness")
            rough_socket = rough_in.links[0].from_socket if (rough_in is not None and rough_in.is_linked) else None
            met_in = bsdf.inputs.get("Metallic")
            met_socket = met_in.links[0].from_socket if (met_in is not None and met_in.is_linked) else None
            alpha_in = bsdf.inputs.get("Alpha")
            alpha_socket = alpha_in.links[0].from_socket if (alpha_in is not None and alpha_in.is_linked) else None
            em_col_in = bsdf.inputs.get("Emission Color")
            em_str_in = bsdf.inputs.get("Emission Strength")

            # Organize existing texture/source nodes cleanly into a left-column frame.
            fr_tex = nt.nodes.new("NodeFrame")
            fr_tex.label = "1. Source 2 Textures"
            fr_tex.use_custom_color = True
            fr_tex.color = (0.18, 0.20, 0.24)

            fr_eevee = nt.nodes.new("NodeFrame")
            fr_eevee.label = "2. Deadlock Hero NPR (EEVEE 5.3)"
            fr_eevee.use_custom_color = True
            fr_eevee.color = (0.14, 0.28, 0.34)

            fr_cyc = nt.nodes.new("NodeFrame")
            fr_cyc.label = "3. Cycles Fallback"
            fr_cyc.use_custom_color = True
            fr_cyc.color = (0.20, 0.20, 0.22)

            existing_tex_nodes = [
                n for n in list(nt.nodes)
                if n not in {bsdf, out_node, fr_tex, fr_eevee, fr_cyc} and n.type != "FRAME"
            ]
            img_nodes = [n for n in existing_tex_nodes if n.type == "TEX_IMAGE"]
            util_nodes = [n for n in existing_tex_nodes if n.type != "TEX_IMAGE"]
            for idx_i, n_img in enumerate(img_nodes):
                n_img.location = (-1080, 560 - idx_i * 290)
                n_img.parent = fr_tex
            for idx_u, n_ut in enumerate(util_nodes):
                n_ut.location = (-740, 440 - idx_u * 210)
                n_ut.parent = fr_tex

            # Shared per-hero Rim & NPR Master control card (gold highlight, top-center).
            rim_ctrl = nt.nodes.new("ShaderNodeGroup")
            rim_ctrl.name = "Hero Rim Controls"
            rim_ctrl.label = f"{rim_ctrl_group.name} (Tab to Edit Whole Hero)"
            rim_ctrl.node_tree = rim_ctrl_group
            rim_ctrl.use_custom_color = True
            rim_ctrl.color = (0.48, 0.36, 0.14)
            rim_ctrl.width = 250
            rim_ctrl.location = (-260, 440)
            rim_ctrl.parent = fr_eevee

            # Resolve per-material rim strength & tint (honors TextureRimLightMask1 & g_vNPRRimLightTint1).
            rim_strength_socket = rim_ctrl.outputs["Rim Strength"]
            if rim_mask <= 0.001:
                rim_strength_socket = None
            elif rim_mask < 0.99:
                rm_mul = nt.nodes.new("ShaderNodeMath")
                rm_mul.operation = "MULTIPLY"
                rm_mul.inputs[1].default_value = rim_mask
                rm_mul.location = (-40, 620)
                rm_mul.parent = fr_eevee
                nt.links.new(rim_ctrl.outputs["Rim Strength"], rm_mul.inputs[0])
                rim_strength_socket = rm_mul.outputs[0]

            rim_color_socket = rim_ctrl.outputs["Rim Color"]
            if rim_mat_tint is not None:
                rt_mul = nt.nodes.new("ShaderNodeMix")
                rt_mul.data_type = "RGBA"
                rt_mul.blend_type = "MULTIPLY"
                rt_mul.inputs[0].default_value = 0.65
                rt_mul.inputs[7].default_value = rim_mat_tint
                rt_mul.location = (-40, 740)
                rt_mul.parent = fr_eevee
                nt.links.new(rim_ctrl.outputs["Rim Color"], rt_mul.inputs[6])
                rim_color_socket = rt_mul.outputs[2]

            # 2. EEVEE target (front & center!): Clean-room Dolly | Deadlock Hero NPR shader group.
            npr = nt.nodes.new("ShaderNodeGroup")
            npr.name = "Dolly | Deadlock Hero NPR"
            npr.label = "Dolly | Deadlock Hero NPR"
            npr.node_tree = hero_npr_group
            npr.width = 270
            npr.location = (120, 480)
            npr.parent = fr_eevee

            out_eevee = nt.nodes.new("ShaderNodeOutputMaterial")
            out_eevee.target = "EEVEE"
            out_eevee.label = "Material Output (EEVEE)"
            out_eevee.location = (490, 480)
            out_eevee.parent = fr_eevee

            if orig_bc_socket is not None:
                nt.links.new(orig_bc_socket, npr.inputs["Base Color"])
            else:
                npr.inputs["Base Color"].default_value = orig_bc_val
            if nrm_socket is not None:
                nt.links.new(nrm_socket, npr.inputs["Normal"])
            if rough_socket is not None:
                nt.links.new(rough_socket, npr.inputs["Roughness"])
            elif rough_in is not None:
                npr.inputs["Roughness"].default_value = float(rough_in.default_value)
            if met_socket is not None:
                nt.links.new(met_socket, npr.inputs["Metallic"])
            elif met_in is not None:
                npr.inputs["Metallic"].default_value = float(met_in.default_value)
            if ao_socket is not None:
                nt.links.new(ao_socket, npr.inputs["Material AO"])
            npr.inputs["AO Amount"].default_value = ao_amount
            if alpha_socket is not None:
                nt.links.new(alpha_socket, npr.inputs["Alpha"])
            elif alpha_in is not None:
                npr.inputs["Alpha"].default_value = float(alpha_in.default_value)
            if em_col_in is not None and em_str_in is not None and float(em_str_in.default_value) > 0.01:
                if em_col_in.is_linked:
                    nt.links.new(em_col_in.links[0].from_socket, npr.inputs["Emission Color"])
                else:
                    npr.inputs["Emission Color"].default_value = tuple(em_col_in.default_value)
                npr.inputs["Emission Strength"].default_value = float(em_str_in.default_value) * 1.45

            if "Transmissive Color" in npr.inputs:
                npr.inputs["Transmissive Color"].default_value = trans_tint_lin
            if "Highlight Tint" in npr.inputs:
                npr.inputs["Highlight Tint"].default_value = hi_tint_lin
            if "Transmissive Strength" in npr.inputs:
                npr.inputs["Transmissive Strength"].default_value = 0.22 if has_trans_col else 0.0

            # Link unlocked per-hero Rim Controls -> NPR shader (unplug any socket for per-material override!).
            for ctrl_sock in (
                "Rim Falloff",
                "Rim Wrap",
                "Direct Rim Boost",
                "NPR Sharpness",
                "Shadow Softness",
                "Shadow Lift",
                "Environment Tint",
            ):
                if ctrl_sock in npr.inputs and ctrl_sock in rim_ctrl.outputs:
                    nt.links.new(rim_ctrl.outputs[ctrl_sock], npr.inputs[ctrl_sock])
            if "Rim Color" in npr.inputs:
                nt.links.new(rim_color_socket, npr.inputs["Rim Color"])
            if "Rim Strength" in npr.inputs:
                if rim_strength_socket is not None:
                    nt.links.new(rim_strength_socket, npr.inputs["Rim Strength"])
                else:
                    npr.inputs["Rim Strength"].default_value = 0.0

            nt.links.new(npr.outputs["Shader"], out_eevee.inputs["Surface"])
            wired_eevee += 1

            # 3. CYCLES target (neatly tucked underneath in gray frame, matching EEVEE 5.3 1:1!).
            bsdf.location = (120, -240)
            bsdf.parent = fr_cyc

            cycles_bc_socket = orig_bc_socket
            if ao_socket is not None and bc is not None and ao_amount > 0.01:
                cao_cyc = nt.nodes.new("ShaderNodeGroup")
                cao_cyc.label = "Hero Colored AO"
                cao_cyc.node_tree = colored_ao_group
                cao_cyc.inputs["AO Amount"].default_value = ao_amount
                cao_cyc.location = (-220, -180)
                cao_cyc.parent = fr_cyc
                if orig_bc_socket is not None:
                    nt.links.new(orig_bc_socket, cao_cyc.inputs["Albedo"])
                else:
                    cao_cyc.inputs["Albedo"].default_value = orig_bc_val
                nt.links.new(ao_socket, cao_cyc.inputs["Material AO"])
                nt.links.new(cao_cyc.outputs["Color"], bc)
                cycles_bc_socket = cao_cyc.outputs["Color"]

            # Apply Valve's no_specular_at_full_roughness gate cleanly via reusable group node.
            spec_ior_in = bsdf.inputs.get("Specular IOR Level")
            if spec_ior_in is not None and not spec_ior_in.is_linked:
                if rough_socket is not None:
                    sg_node = nt.nodes.new("ShaderNodeGroup")
                    sg_node.label = "Specular Gate"
                    sg_node.node_tree = spec_gate_group
                    sg_node.location = (-220, -370)
                    sg_node.parent = fr_cyc
                    nt.links.new(rough_socket, sg_node.inputs["Roughness"])
                    nt.links.new(sg_node.outputs["Specular IOR Level"], spec_ior_in)
                elif rough_in is not None and float(rough_in.default_value) >= 0.996:
                    spec_ior_in.default_value = 0.0

            # Soft Deadlock cloth/skin grazing sheen for Cycles.
            sheen_w = bsdf.inputs.get("Sheen Weight")
            if sheen_w is not None and not sheen_w.is_linked:
                sheen_w.default_value = 0.18
            sheen_r = bsdf.inputs.get("Sheen Roughness")
            if sheen_r is not None and not sheen_r.is_linked:
                sheen_r.default_value = 0.55

            rim = nt.nodes.new("ShaderNodeGroup")
            rim.label = "Hero NPR Rim (Cycles)"
            rim.node_tree = rim_group
            rim.inputs["Light Factor"].default_value = 0.92
            rim.location = (120, -760)
            rim.parent = fr_cyc
            nt.links.new(rim_color_socket, rim.inputs["Rim Color"])
            if rim_strength_socket is not None:
                nt.links.new(rim_strength_socket, rim.inputs["Strength"])
            else:
                rim.inputs["Strength"].default_value = 0.0
            nt.links.new(rim_ctrl.outputs["Rim Falloff"], rim.inputs["Falloff"])
            nt.links.new(rim_ctrl.outputs["Rim Wrap"], rim.inputs["Wrap"])
            if cycles_bc_socket is not None:
                nt.links.new(cycles_bc_socket, rim.inputs["Base Color"])
            else:
                rim.inputs["Base Color"].default_value = orig_bc_val
            if nrm_socket is not None:
                nt.links.new(nrm_socket, rim.inputs["Normal"])
            if ao_socket is not None:
                nt.links.new(ao_socket, rim.inputs["Material AO"])

            cyc_npr = nt.nodes.new("ShaderNodeGroup")
            cyc_npr.name = "Dolly | Deadlock Hero NPR (Cycles)"
            cyc_npr.label = "Dolly | Deadlock Hero NPR (Cycles)"
            cyc_npr.node_tree = hero_npr_cycles_group
            cyc_npr.width = 250
            cyc_npr.location = (460, -440)
            cyc_npr.parent = fr_cyc
            nt.links.new(live_sh, cyc_npr.inputs["Principled Shader"])
            nt.links.new(rim.outputs["Rim Color"], cyc_npr.inputs["Rim Color"])
            if orig_bc_socket is not None:
                nt.links.new(orig_bc_socket, cyc_npr.inputs["Base Color"])
            else:
                cyc_npr.inputs["Base Color"].default_value = orig_bc_val
            if cycles_bc_socket is not None:
                nt.links.new(cycles_bc_socket, cyc_npr.inputs["AO Color"])
            else:
                cyc_npr.inputs["AO Color"].default_value = orig_bc_val
            if nrm_socket is not None:
                nt.links.new(nrm_socket, cyc_npr.inputs["Normal"])
            if met_socket is not None:
                nt.links.new(met_socket, cyc_npr.inputs["Metallic"])
            elif met_in is not None:
                cyc_npr.inputs["Metallic"].default_value = float(met_in.default_value)
            nt.links.new(rim_ctrl.outputs["Environment Tint"], cyc_npr.inputs["Environment Tint"])
            nt.links.new(rim_ctrl.outputs["Shadow Lift"], cyc_npr.inputs["Shadow Lift"])
            if alpha_socket is not None:
                nt.links.new(alpha_socket, cyc_npr.inputs["Alpha"])
            elif alpha_in is not None:
                cyc_npr.inputs["Alpha"].default_value = float(alpha_in.default_value)
            cyc_npr.inputs["Enable NPR Fill"].default_value = 0.0 if is_trans_smoke else 1.0

            nt.links.new(cyc_npr.outputs["Shader"], out_node.inputs["Surface"])
            out_node.target = "CYCLES"
            out_node.label = "Material Output (Cycles)"
            out_node.location = (760, -440)
            out_node.parent = fr_cyc
            wired_cycles += 1

        # 3. Non-destructive Deadlock inverted-hull Solidify ink outline on opaque visible hero meshes.
        if (
            not obj.hide_render
            and not obj.get("dolly_hidden_default_bodygroup")
            and obj.material_slots
            and "Dolly | NPR Outline" not in obj.modifiers
        ):
            prim_mat = next((s.material for s in obj.material_slots if s.material is not None), None)
            if prim_mat is not None:
                ol_disabled, ol_tint = mat_outline_info.get(prim_mat.as_pointer(), (True, (0.055, 0.018, 0.018)))
                is_alpha_mesh = any(
                    tok in (obj.name + " " + prim_mat.name).casefold()
                    for tok in ("smoke", "hair_card", "eyelash", "glass", "visor", "eye", "fx", "particle")
                )
                if not ol_disabled and not is_alpha_mesh and len(obj.data.polygons) > 12:
                    ol_mat = _get_or_create_hero_outline_material(ol_tint)
                    ol_slot_idx = len(obj.data.materials)
                    obj.data.materials.append(ol_mat)
                    mod = obj.modifiers.new(name="Dolly | NPR Outline", type="SOLIDIFY")
                    mod.thickness = 0.0012
                    mod.offset = 1.0
                    mod.use_flip_normals = True
                    mod.use_rim = False
                    mod.use_even_offset = False
                    if hasattr(mod, "thickness_clamp"):
                        mod.thickness_clamp = 0.25
                    mod.material_offset = ol_slot_idx
                    _drive_from_scene_prop(
                        mod,
                        "thickness",
                        scene,
                        "dolly_hero_outline_width",
                        0.0012,
                        0.0,
                        0.015,
                        "Deadlock hero inverted-hull ink outline width in metres (0.0=Off, 0.0012=Deadlock, 0.005=Bold)",
                    )
                    outlined_meshes += 1

    return {"hero_npr_cycles": wired_cycles, "hero_npr_eevee53": wired_eevee, "hero_npr_outlines": outlined_meshes}


def _strip_gltf_bone_helpers(raw_imported: list) -> list:
    """Remove Blender's glTF importer default bone-shape Icosphere helpers (``glTF_not_exported``)."""
    import bpy

    cleaned = []
    for obj in raw_imported:
        in_not_exported = any(c.name == "glTF_not_exported" for c in getattr(obj, "users_collection", ()))
        is_gltf_ico = (
            obj.type == "MESH"
            and obj.name.startswith("Icosphere")
            and (in_not_exported or not getattr(obj.data, "materials", None))
        )
        if in_not_exported or is_gltf_ico:
            try:
                bpy.data.objects.remove(obj, do_unlink=True)
            except Exception:
                pass
            continue
        cleaned.append(obj)
    gne_col = bpy.data.collections.get("glTF_not_exported")
    if gne_col is not None and len(gne_col.objects) == 0:
        try:
            bpy.data.collections.remove(gne_col)
        except Exception:
            pass
    return cleaned


def _import_hero_rig_module():
    """Import sibling ``blender_hero_rig`` whether run via package import or ``blender --python``."""
    try:
        from . import blender_hero_rig  # type: ignore[no-redef]
        return blender_hero_rig
    except Exception:
        here = str(Path(__file__).resolve().parent)
        if here not in sys.path:
            sys.path.insert(0, here)
        import blender_hero_rig  # type: ignore[import-not-found]
        return blender_hero_rig


def _build_heroes(scene, heroes: list[dict], heroes_col, *, map_col=None, lightmap_dc_exr: str = "") -> tuple[int, dict]:
    import bpy
    from mathutils import Quaternion, Vector

    built = 0
    npr_totals = {"hero_npr_cycles": 0, "hero_npr_eevee53": 0, "hero_hidden_bodygroups": 0, "hero_rigs": 0}
    for hero in heroes:
        name = str(hero.get("name") or f"Hero_{built + 1}")
        glb = hero.get("glb_path")
        root = bpy.data.objects.new(f"Dolly | {name}", None)
        root.empty_display_type = "ARROWS"
        root.empty_display_size = 0.4
        heroes_col.objects.link(root)

        # Compute hero world transform first so we can sample local Source 2 SH2 irradiance around the hero!
        root.rotation_mode = "QUATERNION"
        root_keys = hero.get("root_keyframes") or []
        if root_keys:
            first_mat = None
            for idx_rk, rk in enumerate(root_keys):
                frame = int(rk.get("frame", 0))
                mat = _source_object_matrix_native(
                    rk["position"],
                    rk.get("angles", [0.0, 0.0, 0.0]),
                    rk.get("scale", [1.0, 1.0, 1.0]),
                )
                if idx_rk == 0:
                    first_mat = mat
                loc, rot, scl = mat.decompose()
                root.location = loc
                root.rotation_quaternion = rot
                root.scale = scl
                root.keyframe_insert(data_path="location", frame=frame)
                root.keyframe_insert(data_path="rotation_quaternion", frame=frame)
                root.keyframe_insert(data_path="scale", frame=frame)
            hero_pos_native = first_mat.to_translation() if first_mat is not None else root.location
        else:
            mat = _source_object_matrix_native(
                hero.get("position", [0.0, 0.0, 0.0]),
                hero.get("angles", [0.0, 0.0, 0.0]),
                hero.get("scale", [1.0, 1.0, 1.0]),
            )
            loc, rot, scl = mat.decompose()
            root.location = loc
            root.rotation_quaternion = rot
            root.scale = scl
            hero_pos_native = loc

        env_tint = _sample_hero_sh2_env_tint(scene, map_col, hero_pos_native, lightmap_dc_exr=lightmap_dc_exr)

        armature_obj = None
        if glb and Path(glb).is_file():
            before = set(bpy.data.objects)
            bpy.ops.import_scene.gltf(filepath=str(glb))
            imported = _strip_gltf_bone_helpers([obj for obj in bpy.data.objects if obj not in before])
            for obj in imported:
                if obj.type == "MESH" and (
                    obj.get("dolly_hidden_default_bodygroup")
                    or obj.name.casefold().endswith(".skeleton")
                ):
                    obj.hide_viewport = True
                    obj.hide_render = True
                    npr_totals["hero_hidden_bodygroups"] += 1
            _upgrade_source2_materials(imported, pack_images=True)
            st = _apply_hero_npr_shader(scene, imported, rim_strength=0.0, hero_name=name, env_tint=env_tint)
            npr_totals["hero_npr_cycles"] += st["hero_npr_cycles"]
            npr_totals["hero_npr_eevee53"] += st["hero_npr_eevee53"]
            for obj in imported:
                _move_to_collection(obj, heroes_col)
                if obj.parent is None:
                    obj.parent = root
                if obj.type == "MESH":
                    if not obj.hide_render:
                        obj.visible_shadow = True
                    # Tidy raw VPK paths in the Outliner (e.g. "models\...\atlas_detective.vmdl_c.body_standard" -> "Abrams | body_standard")
                    if ".vmdl_c." in obj.name:
                        short_m = obj.name.split(".vmdl_c.", 1)[1]
                        obj.name = f"{name} | {short_m}"
                if obj.type == "ARMATURE" and armature_obj is None:
                    armature_obj = obj
                    armature_obj.name = f"DollyRig | {name}"
                    if armature_obj.data is not None:
                        armature_obj.data.name = f"DollyRig | {name}"

        bone_tracks = hero.get("bone_keyframes") or {}
        if armature_obj is not None and bone_tracks:
            lookup = {pb.name.casefold(): pb for pb in armature_obj.pose.bones}
            for bone_name, keys in bone_tracks.items():
                pb = lookup.get(str(bone_name).casefold())
                if pb is None:
                    continue
                pb.rotation_mode = "QUATERNION"
                for bk in keys:
                    frame = int(bk.get("frame", 0))
                    quat = bk.get("quat_wxyz")
                    if quat and len(quat) == 4:
                        q = Quaternion((float(quat[0]), float(quat[1]), float(quat[2]), float(quat[3])))
                        if q.length > 1e-6:
                            q.normalize()
                            pb.rotation_quaternion = q
                            pb.keyframe_insert(data_path="rotation_quaternion", frame=frame)
                    pos = bk.get("pos_u")
                    if pos and len(pos) == 3:
                        pb.location = Vector((
                            float(pos[0]) * SOURCE_METRES,
                            float(pos[1]) * SOURCE_METRES,
                            float(pos[2]) * SOURCE_METRES,
                        ))
                        pb.keyframe_insert(data_path="location", frame=frame)

        if armature_obj is not None:
            try:
                rig_mod = _import_hero_rig_module()
                rig_st = rig_mod.build_hero_control_rig(
                    scene,
                    armature_obj,
                    hero_name=name,
                    has_baked_animation=bool(bone_tracks),
                )
                if rig_st.get("rigged"):
                    npr_totals["hero_rigs"] += 1
            except Exception as exc:
                print(f"[DollyRig] Warning: auto-rig skipped for {name}: {exc}")

        built += 1
    return built, npr_totals


def _build_stage_props(props: list[dict], props_col) -> int:
    import bpy

    built = 0
    for idx, prop in enumerate(props):
        glb = prop.get("glb_path")
        if not glb or not Path(glb).is_file():
            continue
        name = str(prop.get("name") or f"Prop_{idx + 1}")
        root = bpy.data.objects.new(f"DollyProp | {name}", None)
        root.matrix_world = _source_object_matrix_native(
            prop.get("position", [0.0, 0.0, 0.0]),
            prop.get("angles", [0.0, 0.0, 0.0]),
            prop.get("scale", [1.0, 1.0, 1.0]),
        )
        props_col.objects.link(root)
        before = set(bpy.data.objects)
        bpy.ops.import_scene.gltf(filepath=str(glb))
        imported = _strip_gltf_bone_helpers([obj for obj in bpy.data.objects if obj not in before])
        _upgrade_source2_materials(imported, pack_images=True)
        for obj in imported:
            _move_to_collection(obj, props_col)
            if obj.parent is None:
                obj.parent = root
            if obj.type == "MESH" and not obj.hide_render:
                obj.visible_shadow = True
        built += 1
    return built


def _drive_from_light_prop(target_struct, prop_path: str, light_data, data_path: str) -> None:
    """Attach a zero-script Blender single-property driver from a Light datablock property."""
    try:
        fc = target_struct.driver_add(prop_path)
        drv = fc.driver
        drv.type = "AVERAGE"
        var = drv.variables.new()
        var.name = "v"
        var.type = "SINGLE_PROP"
        tgt = var.targets[0]
        tgt.id_type = "LIGHT"
        tgt.id = light_data
        tgt.data_path = data_path
    except Exception:
        pass


def _drive_from_obj_transform(target_struct, prop_path: str, obj, transform_type: str) -> None:
    """Attach a zero-script Blender world-space transform driver from an Object."""
    try:
        fc = target_struct.driver_add(prop_path)
        drv = fc.driver
        drv.type = "AVERAGE"
        var = drv.variables.new()
        var.name = "v"
        var.type = "TRANSFORMS"
        tgt = var.targets[0]
        tgt.id = obj
        tgt.transform_type = transform_type
        tgt.transform_space = "WORLD_SPACE"
    except Exception:
        pass


def _sample_actors_floor_sh2_dc(
    scene,
    map_col,
    actor_bases_native: list,
    *,
    lightmap_dc_exr: str = "",
) -> tuple[float, float, float] | None:
    """Sample median Source 2 ``sh2_dc`` irradiance directly on the map floor under spawned actors."""
    import bpy
    from mathutils import Vector
    import numpy as np

    if map_col is None or not actor_bases_native:
        return None
    dc_img = next(
        (img for img in bpy.data.images if "sh2_dc" in img.name.casefold() and img.size[0] > 0),
        None,
    )
    loaded_temp = False
    if dc_img is None and lightmap_dc_exr and Path(lightmap_dc_exr).is_file():
        try:
            dc_img = bpy.data.images.load(str(lightmap_dc_exr), check_existing=False)
            loaded_temp = True
        except Exception:
            dc_img = None
    if dc_img is None or dc_img.size[0] <= 0:
        return None
    try:
        w, h = int(dc_img.size[0]), int(dc_img.size[1])
        pix = np.empty(w * h * 4, dtype=np.float32)
        dc_img.pixels.foreach_get(pix)
        pix = pix.reshape(h, w, 4)[:, :, :3]
        if loaded_temp:
            bpy.data.images.remove(dc_img)
            dc_img = None

        dg = bpy.context.evaluated_depsgraph_get()
        samples = []
        offsets = ((0.0, 0.0), (0.8, 0.0), (-0.8, 0.0), (0.0, 0.8), (0.0, -0.8))
        for base in actor_bases_native[:12]:
            orig = Vector((float(base[0]), float(base[1]), float(base[2])))
            for dx, dy in offsets:
                ok, _loc, _nrm, fi, ho, _m = scene.ray_cast(
                    dg, orig + Vector((dx, dy, 1.4)), Vector((0.0, 0.0, -1.0)), distance=6.0
                )
                if ok and ho is not None and ho.type == "MESH" and ho.data and len(ho.data.uv_layers) >= 3:
                    poly = ho.data.polygons[fi]
                    uvl = ho.data.uv_layers[2].data
                    uvs = [uvl[li].uv for li in poly.loop_indices]
                    if not uvs:
                        continue
                    u = max(0.0, min(1.0, sum(float(uv[0]) for uv in uvs) / len(uvs)))
                    v = max(0.0, min(1.0, sum(float(uv[1]) for uv in uvs) / len(uvs)))
                    rgb = pix[int(v * (h - 1)), int(u * (w - 1))]
                    if float(rgb.max()) > 0.01:
                        samples.append(rgb)
        if not samples:
            return None
        med = np.median(np.stack(samples, axis=0), axis=0)
        return (float(med[0]), float(med[1]), float(med[2]))
    except Exception:
        if loaded_temp and dc_img is not None:
            try:
                bpy.data.images.remove(dc_img)
            except Exception:
                pass
        return None


def _create_actor_shadow_subtractor_group(
    spot_obj,
    spot_data,
    ldir_toward_light,
    spot_deg: float,
    spot_blend: float,
):
    """Build reusable ``Dolly | Actor Shadow Subtractor`` group for baked map surfaces.

    Subtracts the exact unshadowed analytical diffuse irradiance of ``Dolly | Actor Shadow Light``
    from ``Baked Emission`` (clamped at 0). Unshadowed pixels cancel to zero net change, while
    pixels blocked by ``DollyHeroes`` or ``DollyProps`` cast soft, silhouette-exact live shadows in
    both EEVEE 5.3 and Cycles 5.3 without brightening dark rooms or double-shadowing static map roofs.
    """
    import bpy

    name = "Dolly | Actor Shadow Subtractor"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        bpy.data.node_groups.remove(existing)

    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    for sname, stype, dval in (
        ("Base Color", "NodeSocketColor", (0.5, 0.5, 0.5, 1.0)),
        ("Metallic", "NodeSocketFloat", 0.0),
        ("Normal", "NodeSocketVector", (0.0, 0.0, 1.0)),
        ("Baked Emission", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0)),
    ):
        sk = group.interface.new_socket(name=sname, in_out="INPUT", socket_type=stype)
        sk.default_value = dval
    group.interface.new_socket(name="Emission Color", in_out="OUTPUT", socket_type="NodeSocketColor")

    nt = group
    inp = nt.nodes.new("NodeGroupInput")
    inp.location = (-1180, 0)
    out = nt.nodes.new("NodeGroupOutput")
    out.location = (1180, 0)

    geom = nt.nodes.new("ShaderNodeNewGeometry")
    geom.location = (-1180, -320)

    # Zero-script drivers keep world position, power, and color synced whenever the artist edits the light.
    spos = nt.nodes.new("ShaderNodeCombineXYZ")
    spos.label = "Actor Shadow Light Pos"
    spos.location = (-940, -180)
    spos.inputs["X"].default_value = float(spot_obj.location.x)
    spos.inputs["Y"].default_value = float(spot_obj.location.y)
    spos.inputs["Z"].default_value = float(spot_obj.location.z)
    _drive_from_obj_transform(spos.inputs["X"], "default_value", spot_obj, "LOC_X")
    _drive_from_obj_transform(spos.inputs["Y"], "default_value", spot_obj, "LOC_Y")
    _drive_from_obj_transform(spos.inputs["Z"], "default_value", spot_obj, "LOC_Z")

    spow = nt.nodes.new("ShaderNodeValue")
    spow.label = "Actor Shadow Power (W)"
    spow.location = (-940, -460)
    spow.outputs[0].default_value = float(spot_data.energy)
    _drive_from_light_prop(spow.outputs[0], "default_value", spot_data, "energy")

    scol = nt.nodes.new("ShaderNodeCombineColor")
    scol.label = "Actor Shadow Color"
    scol.location = (-940, 220)
    scol.inputs["Red"].default_value = float(spot_data.color[0])
    scol.inputs["Green"].default_value = float(spot_data.color[1])
    scol.inputs["Blue"].default_value = float(spot_data.color[2])
    _drive_from_light_prop(scol.inputs["Red"], "default_value", spot_data, "color[0]")
    _drive_from_light_prop(scol.inputs["Green"], "default_value", spot_data, "color[1]")
    _drive_from_light_prop(scol.inputs["Blue"], "default_value", spot_data, "color[2]")

    # V = spot_pos - P; d2 = max(1.0, dot(V, V)); L = normalize(V)
    v_node = nt.nodes.new("ShaderNodeVectorMath")
    v_node.operation = "SUBTRACT"
    v_node.location = (-720, -240)
    nt.links.new(spos.outputs["Vector"], v_node.inputs[0])
    nt.links.new(geom.outputs["Position"], v_node.inputs[1])

    d2_node = nt.nodes.new("ShaderNodeVectorMath")
    d2_node.operation = "DOT_PRODUCT"
    d2_node.location = (-520, -340)
    nt.links.new(v_node.outputs["Vector"], d2_node.inputs[0])
    nt.links.new(v_node.outputs["Vector"], d2_node.inputs[1])

    d2_safe = nt.nodes.new("ShaderNodeMath")
    d2_safe.operation = "MAXIMUM"
    d2_safe.inputs[1].default_value = 1.0
    d2_safe.location = (-340, -340)
    nt.links.new(d2_node.outputs["Value"], d2_safe.inputs[0])

    l_node = nt.nodes.new("ShaderNodeVectorMath")
    l_node.operation = "NORMALIZE"
    l_node.location = (-520, -140)
    nt.links.new(v_node.outputs["Vector"], l_node.inputs[0])

    # Analytical Blender SPOT cone falloff: smoothstep(cos_outer, cos_inner, dot(L, ldir))
    cos_outer = math.cos(math.radians(spot_deg) * 0.5)
    cos_inner = cos_outer + spot_blend * (1.0 - cos_outer)
    cos_a = nt.nodes.new("ShaderNodeVectorMath")
    cos_a.operation = "DOT_PRODUCT"
    cos_a.location = (-340, -120)
    nt.links.new(l_node.outputs["Vector"], cos_a.inputs[0])
    cos_a.inputs[1].default_value = (
        float(ldir_toward_light.x),
        float(ldir_toward_light.y),
        float(ldir_toward_light.z),
    )

    att = nt.nodes.new("ShaderNodeMapRange")
    att.interpolation_type = "SMOOTHSTEP"
    att.clamp = True
    att.inputs["From Min"].default_value = cos_outer
    att.inputs["From Max"].default_value = max(cos_outer + 1e-4, cos_inner)
    att.location = (-140, -120)
    nt.links.new(cos_a.outputs["Value"], att.inputs["Value"])

    # ndotl = max(0, dot(N, L))
    ndotl = nt.nodes.new("ShaderNodeVectorMath")
    ndotl.operation = "DOT_PRODUCT"
    ndotl.location = (-340, 60)
    nt.links.new(inp.outputs["Normal"], ndotl.inputs[0])
    nt.links.new(l_node.outputs["Vector"], ndotl.inputs[1])

    ndotl_pos = nt.nodes.new("ShaderNodeMath")
    ndotl_pos.operation = "MAXIMUM"
    ndotl_pos.inputs[1].default_value = 0.0
    ndotl_pos.location = (-140, 60)
    nt.links.new(ndotl.outputs["Value"], ndotl_pos.inputs[0])

    one_m = nt.nodes.new("ShaderNodeMath")
    one_m.operation = "SUBTRACT"
    one_m.inputs[0].default_value = 1.0
    one_m.use_clamp = True
    one_m.location = (-140, 220)
    nt.links.new(inp.outputs["Metallic"], one_m.inputs[1])

    # Diffuse Principled reflectance coeff: 0.96 / (4 * pi^2) * power / d2
    coeff = nt.nodes.new("ShaderNodeMath")
    coeff.operation = "MULTIPLY"
    coeff.inputs[1].default_value = 0.96 / (4.0 * math.pi * math.pi)
    coeff.location = (-340, -480)
    nt.links.new(spow.outputs[0], coeff.inputs[0])

    inv_d2 = nt.nodes.new("ShaderNodeMath")
    inv_d2.operation = "DIVIDE"
    inv_d2.location = (-140, -400)
    nt.links.new(coeff.outputs[0], inv_d2.inputs[0])
    nt.links.new(d2_safe.outputs[0], inv_d2.inputs[1])

    m1 = nt.nodes.new("ShaderNodeMath")
    m1.operation = "MULTIPLY"
    m1.location = (80, -240)
    nt.links.new(inv_d2.outputs[0], m1.inputs[0])
    nt.links.new(att.outputs["Result"], m1.inputs[1])

    m2 = nt.nodes.new("ShaderNodeMath")
    m2.operation = "MULTIPLY"
    m2.location = (260, -140)
    nt.links.new(m1.outputs[0], m2.inputs[0])
    nt.links.new(ndotl_pos.outputs[0], m2.inputs[1])

    m3 = nt.nodes.new("ShaderNodeMath")
    m3.operation = "MULTIPLY"
    m3.location = (440, -40)
    nt.links.new(m2.outputs[0], m3.inputs[0])
    nt.links.new(one_m.outputs[0], m3.inputs[1])

    col_mul = nt.nodes.new("ShaderNodeVectorMath")
    col_mul.operation = "MULTIPLY"
    col_mul.location = (440, 180)
    nt.links.new(inp.outputs["Base Color"], col_mul.inputs[0])
    nt.links.new(scol.outputs["Color"], col_mul.inputs[1])

    delta_l = nt.nodes.new("ShaderNodeVectorMath")
    delta_l.operation = "SCALE"
    delta_l.location = (640, 80)
    nt.links.new(col_mul.outputs["Vector"], delta_l.inputs[0])
    nt.links.new(m3.outputs[0], delta_l.inputs[3])

    sub_em = nt.nodes.new("ShaderNodeVectorMath")
    sub_em.operation = "SUBTRACT"
    sub_em.location = (820, 40)
    nt.links.new(inp.outputs["Baked Emission"], sub_em.inputs[0])
    nt.links.new(delta_l.outputs["Vector"], sub_em.inputs[1])

    clamp_em = nt.nodes.new("ShaderNodeVectorMath")
    clamp_em.operation = "MAXIMUM"
    clamp_em.inputs[1].default_value = (0.0, 0.0, 0.0)
    clamp_em.location = (1000, 40)
    nt.links.new(sub_em.outputs["Vector"], clamp_em.inputs[0])
    nt.links.new(clamp_em.outputs["Vector"], out.inputs["Emission Color"])
    return group


def _setup_actor_shadow_casting(
    scene,
    env: dict,
    *,
    map_col,
    heroes_col,
    props_col,
    map_lights_col,
    is_indoor_shot: bool = False,
    lightmap_dc_exr: str = "",
) -> dict:
    """Enable live dynamic shadows from ``DollyHeroes`` and ``DollyProps`` onto baked map floors.

    Source 2 baked SH2 lightmaps emit ~70-88% of floor illumination via ``Emission`` so live Blender
    lights alone cannot carve shadows under spawned heroes or Stage props. Adding a shadow-linked
    localized ``SPOT`` light (``blocker_collection = DollyShadowCasters`` linking ``DollyHeroes`` and
    ``DollyProps``, ``receiver_collection = DollyMap``) paired with exact analytical subtraction inside
    ``Dolly | Source 2 BakedSH2`` and ``Dolly | Local Light Probe`` produces crisp, soft, real-time
    shadows in BOTH EEVEE 5.3 and Cycles 5.3 with zero unshadowed map drift and zero shadow-pool overflow.
    """
    import bpy
    from mathutils import Vector

    if map_col is None:
        return {"actor_shadow_light": False, "actor_shadow_casters": 0}

    caster_meshes = []
    for col in (heroes_col, props_col):
        if col is None:
            continue
        for o in col.all_objects:
            if o.type == "MESH" and not o.hide_render and o.data and len(o.data.vertices) > 0:
                o.visible_shadow = True
                caster_meshes.append(o)

    if not caster_meshes:
        return {"actor_shadow_light": False, "actor_shadow_casters": 0}

    # Only wire BakedSH2/Probe radiometric subtraction when lightmapped/probed map groups exist.
    baked_groups = [
        bpy.data.node_groups.get(gname)
        for gname in ("Dolly | Source 2 BakedSH2", "Dolly | Source 2 BakedSH2 (DC)", "Dolly | Local Light Probe")
    ]
    baked_groups = [g for g in baked_groups if g is not None]
    if not baked_groups:
        return {"actor_shadow_light": False, "actor_shadow_casters": len(caster_meshes)}

    # Sample bounding box union across start/mid/end frames so moving heroes/props stay inside the cone.
    f_start = int(scene.frame_start)
    f_end = int(scene.frame_end)
    sample_frames = sorted({f_start, (f_start + f_end) // 2, f_end}) if f_end > f_start else [f_start]
    pts: list[Vector] = []
    actor_bases: list[Vector] = []
    for fr in sample_frames:
        scene.frame_set(fr)
        bpy.context.view_layer.update()
        for o in caster_meshes:
            mw = o.matrix_world
            bpts = [mw @ Vector(b) for b in o.bound_box]
            pts.extend(bpts)
            if fr == f_start and bpts:
                cx = 0.5 * (min(p.x for p in bpts) + max(p.x for p in bpts))
                cy = 0.5 * (min(p.y for p in bpts) + max(p.y for p in bpts))
                cz = min(p.z for p in bpts)
                actor_bases.append(Vector((cx, cy, cz)))
    scene.frame_set(f_start)
    bpy.context.view_layer.update()

    if not pts:
        return {"actor_shadow_light": False, "actor_shadow_casters": 0}

    cmin = Vector((min(p.x for p in pts), min(p.y for p in pts), min(p.z for p in pts)))
    cmax = Vector((max(p.x for p in pts), max(p.y for p in pts), max(p.z for p in pts)))
    center = Vector((0.5 * (cmin.x + cmax.x), 0.5 * (cmin.y + cmax.y), cmin.z))
    radius_xy = max(1.8, math.hypot(cmax.x - cmin.x, cmax.y - cmin.y) * 0.5)
    height_span = max(2.0, cmax.z - cmin.z)

    # Choose shadow direction: real sun direction on sunny maps; steep overcast overhead on winter/cloudy maps.
    raw_sun_bright = float(env.get("sun_brightness", 0.0) or 0.0)
    ldir = Vector((0.08, -0.06, 0.995)).normalized()
    if raw_sun_bright > 0.05 and not is_indoor_shot:
        raw_sdir = env.get("sun_direction_source")
        if raw_sdir and len(raw_sdir) >= 3:
            sv = Vector(_source_vec_to_native(raw_sdir))
            if sv.length > 1e-4:
                sv.normalize()
                if sv.z < 0.45:
                    sv.z = 0.45
                    sv.normalize()
                ldir = sv

    # Auto-calibrate irradiance & color from the actual floor SH2_DC under the spawned actors so
    # delta_L stays strictly below Baked Emission on every RGB channel (zero unshadowed bright halo!).
    baked_gain = float(scene.get("dolly_baked_light_gain", 1.0))
    baked_mix = float(scene.get("dolly_baked_light_mix", 0.88))
    floor_dc = _sample_actors_floor_sh2_dc(scene, map_col, actor_bases, lightmap_dc_exr=lightmap_dc_exr)
    if floor_dc is not None:
        baked_em_f = [c * 0.2820948 * 1.50 * baked_gain * baked_mix for c in floor_dc]
        target_rgb = [c * 8.4 for c in baked_em_f]
        peak = max(target_rgb)
        max_e = 0.78 if is_indoor_shot else 1.15
        e_floor = max(0.42, min(max_e, peak))
        if peak > 1e-4:
            lcolor = tuple(max(0.58, min(1.0, c / peak)) for c in target_rgb)
        else:
            lcolor = (1.0, 0.90, 0.78) if is_indoor_shot else (0.76, 0.80, 1.0)
    else:
        e_floor = 0.65 if is_indoor_shot else 0.95
        lcolor = (1.0, 0.90, 0.78) if is_indoor_shot else (0.76, 0.80, 1.0)

    # Create non-duplicated DollyShadowCasters container linking DollyHeroes & DollyProps.
    casters_col = bpy.data.collections.get("DollyShadowCasters")
    if casters_col is None:
        casters_col = bpy.data.collections.new("DollyShadowCasters")
    for sub_col in (heroes_col, props_col):
        if sub_col is not None and sub_col.name not in casters_col.children:
            casters_col.children.link(sub_col)

    spot_deg = 56.0
    spot_blend = 0.35
    dist = max(20.0, min(85.0, radius_xy * 2.6 + height_span * 1.5))
    spot_pos = center + ldir * dist
    power_w = e_floor * 4.0 * math.pi * (dist ** 2)
    soft_radius = max(0.85, min(2.2, dist * 0.052))

    ld = bpy.data.lights.new("Dolly | Actor Shadow Light", type="SPOT")
    ld.energy = power_w
    ld.color = lcolor
    ld.spot_size = math.radians(spot_deg)
    ld.spot_blend = spot_blend
    ld.shadow_soft_size = soft_radius
    if hasattr(ld, "use_shadow"):
        ld.use_shadow = True
    if hasattr(ld, "specular_factor"):
        ld.specular_factor = 0.0
    if hasattr(ld, "volume_factor"):
        ld.volume_factor = 0.0
    if hasattr(ld, "shadow_maximum_resolution"):
        ld.shadow_maximum_resolution = max(0.012, min(0.04, dist * 0.00075))

    lo = bpy.data.objects.new("Dolly | Actor Shadow Light", ld)
    lo.rotation_mode = "QUATERNION"
    lo.rotation_quaternion = (-ldir).to_track_quat("-Z", "Y")
    lo.location = spot_pos
    if hasattr(lo, "visible_volume_scatter"):
        lo.visible_volume_scatter = False
    (map_lights_col or scene.collection).objects.link(lo)
    if hasattr(lo, "light_linking"):
        lo.light_linking.blocker_collection = casters_col
        lo.light_linking.receiver_collection = map_col

    sub_grp = _create_actor_shadow_subtractor_group(lo, ld, ldir, spot_deg, spot_blend)

    # Wire the single compact Dolly | Actor Shadow Subtractor node into BakedSH2 & Local Light Probe.
    for grp in baked_groups:
        nt = grp
        out = next((n for n in nt.nodes if n.type == "GROUP_OUTPUT"), None)
        inp = next((n for n in nt.nodes if n.type == "GROUP_INPUT"), None)
        if out is None or inp is None:
            continue
        bc_in = out.inputs.get("Base Color")
        em_in = out.inputs.get("Emission Color")
        if not bc_in or not bc_in.is_linked or not em_in or not em_in.is_linked:
            continue
        bc_sock = bc_in.links[0].from_socket
        em_sock = em_in.links[0].from_socket
        em_sum_node = em_sock.node
        if em_sum_node.type == "VECT_MATH" and em_sum_node.operation == "ADD" and em_sum_node.inputs[0].is_linked:
            baked_em_sock = em_sum_node.inputs[0].links[0].from_socket
            target_em_input = em_sum_node.inputs[0]
        else:
            baked_em_sock = em_sock
            target_em_input = em_in

        # Resolve surface normal (use Normal input if non-zero, otherwise Geometry.Normal).
        geom = next((n for n in nt.nodes if n.type == "NEW_GEOMETRY"), None)
        if geom is None:
            geom = nt.nodes.new("ShaderNodeNewGeometry")
            geom.location = (640, -760)
        n_sock = geom.outputs["Normal"]
        if "Normal" in inp.outputs:
            n_len = nt.nodes.new("ShaderNodeVectorMath")
            n_len.operation = "LENGTH"
            n_len.location = (640, -640)
            nt.links.new(inp.outputs["Normal"], n_len.inputs[0])
            has_n = nt.nodes.new("ShaderNodeMath")
            has_n.operation = "GREATER_THAN"
            has_n.inputs[1].default_value = 0.001
            has_n.location = (800, -640)
            nt.links.new(n_len.outputs["Value"], has_n.inputs[0])
            nsel = nt.nodes.new("ShaderNodeMix")
            nsel.data_type = "VECTOR"
            nsel.location = (960, -680)
            nt.links.new(has_n.outputs[0], nsel.inputs["Factor"])
            nt.links.new(geom.outputs["Normal"], nsel.inputs["A"])
            nt.links.new(inp.outputs["Normal"], nsel.inputs["B"])
            n_sock = nsel.outputs["Result"]

        sub_node = nt.nodes.new("ShaderNodeGroup")
        sub_node.name = "Dolly | Actor Shadow Subtractor"
        sub_node.label = "Dolly | Actor Shadow Subtractor"
        sub_node.node_tree = sub_grp
        sub_node.location = (1080, -320)
        nt.links.new(bc_sock, sub_node.inputs["Base Color"])
        if "Metallic" in inp.outputs:
            nt.links.new(inp.outputs["Metallic"], sub_node.inputs["Metallic"])
        nt.links.new(n_sock, sub_node.inputs["Normal"])
        nt.links.new(baked_em_sock, sub_node.inputs["Baked Emission"])
        nt.links.new(sub_node.outputs["Emission Color"], target_em_input)

    return {
        "actor_shadow_light": True,
        "actor_shadow_irradiance": round(e_floor, 3),
        "actor_shadow_casters": len(caster_meshes),
    }


def _build_stage_lights(lights: list[dict], lights_col) -> int:
    import bpy

    built = 0
    for idx, lspec in enumerate(lights):
        kind = str(lspec.get("kind", "POINT")).upper()
        if kind not in {"POINT", "SPOT", "AREA", "SUN"}:
            kind = "POINT"
        name = str(lspec.get("name") or f"Light_{idx + 1}")
        ldata = bpy.data.lights.new(f"DollyLight | {name}", type=kind)
        col = lspec.get("color", [1.0, 1.0, 1.0])
        ldata.color = (float(col[0]), float(col[1]), float(col[2]))
        ldata.energy = max(0.0, float(lspec.get("energy", 100.0)))
        if kind == "SPOT":
            ldata.spot_size = math.radians(max(5.0, min(175.0, float(lspec.get("spot_angle_deg", 60.0)))))
            ldata.spot_blend = max(0.0, min(1.0, float(lspec.get("spot_blend", 0.25))))
        lobj = bpy.data.objects.new(f"DollyLight | {name}", ldata)
        lobj.matrix_world = _camera_matrix_native(
            lspec.get("position", [0.0, 0.0, 80.0]),
            float(lspec.get("pitch", 0.0)),
            float(lspec.get("yaw", 0.0)),
            float(lspec.get("roll", 0.0)),
        )
        lights_col.objects.link(lobj)
        built += 1
    return built


def _occlusion_cull_map(
    scene,
    map_col,
    shell_col,
    cam_obj,
    actor_positions_source: list,
    sun_dir_source: list | tuple | None = None,
    *,
    voxel_m: float = 4.0,
    shadow_voxel_m: float = 8.0,
    near_keep_m: float = 20.0,
    far_m: float = 260.0,
) -> dict:
    """C++ BVH raycast occlusion culler with lightweight untextured off-screen sun-blocker capture."""
    import bmesh
    import bpy
    from mathutils import Vector
    import numpy as np

    started = time.monotonic()
    map_objs = [o for o in list(map_col.all_objects) if o.type == "MESH" and o.data and len(o.data.polygons) > 0]
    if not map_objs or cam_obj is None:
        return {"occlusion_culled": False}

    # Temporarily hide coplanar decals/overlays/glass/cosmic_veil/foliage from blocking visibility rays so
    # surfaces and alleys directly behind windows, doorway veils, vines, and fences stay visible.
    temp_hidden = []
    for o in map_objs:
        if o.material_slots and all(
            s.material is not None and any(
                tok in s.material.name.casefold()
                for tok in (
                    "overlay", "decal", "glass", "cosmic_veil", "veil",
                    "foliage", "leaf", "leaves", "vine", "ivy", "wire", "cable",
                )
            )
            for s in o.material_slots
        ):
            o.hide_viewport = True
            temp_hidden.append(o)

    f_start = int(scene.frame_start)
    f_end = int(scene.frame_end)
    if f_end > f_start:
        n_frames = min(8, (f_end - f_start) + 1)
        sample_frames = sorted({int(round(f_start + i * (f_end - f_start) / max(1, n_frames - 1))) for i in range(n_frames)})
    else:
        sample_frames = [f_start]

    sun_dir = None
    if sun_dir_source and len(sun_dir_source) >= 3:
        sv = Vector(_source_vec_to_native(sun_dir_source))
        if sv.length > 1e-4:
            sun_dir = sv.normalized()

    hit_voxels: set[tuple[int, int, int]] = set()
    shadow_voxels: set[tuple[int, int, int]] = set()
    cam_points: list[np.ndarray] = []
    inv_vox = 1.0 / float(voxel_m)
    inv_shd = 1.0 / float(shadow_voxel_m)

    for fi, frame_idx in enumerate(sample_frames):
        scene.frame_set(frame_idx)
        depsgraph = bpy.context.evaluated_depsgraph_get()
        cmat = cam_obj.matrix_world
        cpos = cmat.translation
        cam_points.append(np.array([cpos.x, cpos.y, cpos.z], dtype=np.float32))
        vframe = [cmat @ Vector(v) for v in cam_obj.data.view_frame(scene=scene)]
        tr, br, bl, tl = vframe[0], vframe[1], vframe[2], vframe[3]
        right = (cmat.to_3x3() @ Vector((1.0, 0.0, 0.0))).normalized()
        up = (cmat.to_3x3() @ Vector((0.0, 1.0, 0.0))).normalized()
        fwd = (cmat.to_3x3() @ Vector((0.0, 0.0, -1.0))).normalized()

        # Primary view + camera wiggle probes on first/last frame for safe Blender editing headroom.
        probes: list[tuple[Vector, int, int, bool]] = [(Vector((0.0, 0.0, 0.0)), 160, 90, True)]
        if fi == 0 or fi == len(sample_frames) - 1:
            probes.extend([
                (right * 2.0, 64, 36, False),
                (-right * 2.0, 64, 36, False),
                (up * 1.5, 64, 36, False),
                (fwd * 3.0, 64, 36, False),
            ])

        for off, w, h, trace_sun in probes:
            o_pos = cpos + off
            for y in range(h):
                v = (y + 0.5) / h
                left_p = tl.lerp(bl, v)
                right_p = tr.lerp(br, v)
                for x in range(w):
                    u = (x + 0.5) / w
                    pt = left_p.lerp(right_p, u) + off
                    direction = (pt - o_pos).normalized()
                    ok, loc, nrm, _fidx, hit_obj, _mat = scene.ray_cast(depsgraph, o_pos, direction, distance=far_m)
                    if ok and hit_obj is not None:
                        hit_voxels.add((
                            int(math.floor(loc.x * inv_vox)),
                            int(math.floor(loc.y * inv_vox)),
                            int(math.floor(loc.z * inv_vox)),
                        ))
                        # Cast a sparse sun-shadow ray every 3rd pixel to catch off-screen shadow casters.
                        if trace_sun and sun_dir is not None and (x % 3 == 0) and (y % 3 == 0):
                            s_orig = loc + nrm * 0.12
                            s_ok, s_loc, _sn, _sf, s_obj, _sm = scene.ray_cast(
                                depsgraph, s_orig, sun_dir, distance=220.0
                            )
                            if s_ok and s_obj is not None:
                                shadow_voxels.add((
                                    int(math.floor(s_loc.x * inv_shd)),
                                    int(math.floor(s_loc.y * inv_shd)),
                                    int(math.floor(s_loc.z * inv_shd)),
                                ))

    for o in temp_hidden:
        o.hide_viewport = False

    if not hit_voxels:
        return {"occlusion_culled": False}

    bias = 32768
    stride = 65536

    def _pack_dilated(vset: set[tuple[int, int, int]]) -> np.ndarray:
        dil: set[tuple[int, int, int]] = set()
        for vx, vy, vz in vset:
            for dx in (-1, 0, 1):
                for dy in (-1, 0, 1):
                    for dz in (-1, 0, 1):
                        dil.add((vx + dx, vy + dy, vz + dz))
        arr = np.array(
            [((vx + bias) * stride + (vy + bias)) * stride + (vz + bias) for vx, vy, vz in dil],
            dtype=np.int64,
        )
        arr.sort()
        return arr

    dilated_keys = _pack_dilated(hit_voxels)
    shadow_keys = _pack_dilated(shadow_voxels) if shadow_voxels else np.empty(0, dtype=np.int64)

    keep_centers = list(cam_points)
    for ap in actor_positions_source or []:
        if len(ap) >= 3:
            keep_centers.append(np.array(_source_pos_to_native_m(ap), dtype=np.float32))
    near_r2 = float(near_keep_m) ** 2

    polys_before = 0
    polys_after = 0
    objs_removed = 0
    shd_verts_list: list[np.ndarray] = []
    shd_faces_list: list[np.ndarray] = []
    shd_voff = 0

    for o in map_objs:
        mesh = o.data
        n = len(mesh.polygons)
        polys_before += n
        centers = np.empty(n * 3, dtype=np.float32)
        mesh.polygons.foreach_get("center", centers)
        centers = centers.reshape(n, 3)

        nv_m = len(mesh.vertices)
        vco = np.empty(nv_m * 3, dtype=np.float32)
        mesh.vertices.foreach_get("co", vco)
        vco = vco.reshape(nv_m, 3)

        # Keep a polygon if its centroid OR ANY of its vertices is within near_keep_m
        # or inside a dilated visible voxel (eliminates giant-triangle street cutouts!).
        vert_keep = np.zeros(nv_m, dtype=bool)
        for pt in keep_centers:
            vdiff = vco - pt
            vert_keep |= (np.sum(vdiff * vdiff, axis=1) <= near_r2)
        vrem = np.flatnonzero(~vert_keep)
        if vrem.size > 0:
            vvox = np.floor(vco[vrem] * inv_vox).astype(np.int64)
            vkeys = ((vvox[:, 0] + bias) * stride + (vvox[:, 1] + bias)) * stride + (vvox[:, 2] + bias)
            vpos = np.searchsorted(dilated_keys, vkeys)
            vpos_c = np.minimum(vpos, dilated_keys.size - 1)
            vert_keep[vrem[(vpos < dilated_keys.size) & (dilated_keys[vpos_c] == vkeys)]] = True

        lstart = np.empty(n, dtype=np.int32)
        ltotal = np.empty(n, dtype=np.int32)
        mesh.polygons.foreach_get("loop_start", lstart)
        mesh.polygons.foreach_get("loop_total", ltotal)
        lverts = np.empty(len(mesh.loops), dtype=np.int32)
        mesh.loops.foreach_get("vertex_index", lverts)

        keep = np.zeros(n, dtype=bool)
        # Fast vectorized vertex check for triangles (99.9%+ of glTF rebatched faces).
        is_tri = (ltotal == 3)
        if np.any(is_tri):
            ls_tri = lstart[is_tri]
            keep[is_tri] = vert_keep[lverts[ls_tri]] | vert_keep[lverts[ls_tri + 1]] | vert_keep[lverts[ls_tri + 2]]
        if not np.all(is_tri):
            for fi_p in np.flatnonzero(~is_tri):
                s0 = int(lstart[fi_p])
                s1 = s0 + int(ltotal[fi_p])
                if np.any(vert_keep[lverts[s0:s1]]):
                    keep[fi_p] = True

        for pt in keep_centers:
            diff = centers - pt
            keep |= (np.sum(diff * diff, axis=1) <= near_r2)

        rem_idx = np.flatnonzero(~keep)
        if rem_idx.size > 0:
            vox = np.floor(centers[rem_idx] * inv_vox).astype(np.int64)
            keys = ((vox[:, 0] + bias) * stride + (vox[:, 1] + bias)) * stride + (vox[:, 2] + bias)
            pos = np.searchsorted(dilated_keys, keys)
            pos_clamped = np.minimum(pos, dilated_keys.size - 1)
            hit_mask = (pos < dilated_keys.size) & (dilated_keys[pos_clamped] == keys)
            keep[rem_idx[hit_mask]] = True

        # Capture off-screen sun-shadow blocker faces into a single lightweight untextured mesh.
        dead_idx = np.flatnonzero(~keep)
        if dead_idx.size > 0 and shadow_keys.size > 0 and shell_col is not None:
            svox = np.floor(centers[dead_idx] * inv_shd).astype(np.int64)
            skeys = ((svox[:, 0] + bias) * stride + (svox[:, 1] + bias)) * stride + (svox[:, 2] + bias)
            spos = np.searchsorted(shadow_keys, skeys)
            spos_c = np.minimum(spos, shadow_keys.size - 1)
            smask = (spos < shadow_keys.size) & (shadow_keys[spos_c] == skeys)
            shd_face_ids = dead_idx[smask]
            if shd_face_ids.size > 0:
                tri_ids = shd_face_ids[ltotal[shd_face_ids] == 3]
                if tri_ids.size > 0:
                    ls = lstart[tri_ids]
                    tri_vi = np.stack([lverts[ls], lverts[ls + 1], lverts[ls + 2]], axis=1)
                    used_v, inv_v = np.unique(tri_vi.ravel(), return_inverse=True)
                    shd_verts_list.append(vco[used_v])
                    shd_faces_list.append(inv_v.reshape(-1, 3).astype(np.int32) + shd_voff)
                    shd_voff += used_v.size

        kept_n = int(np.sum(keep))
        if kept_n == 0:
            bpy.data.objects.remove(o, do_unlink=True)
            objs_removed += 1
        elif kept_n < n:
            bm = bmesh.new()
            bm.from_mesh(mesh)
            bm.faces.ensure_lookup_table()
            dead_faces = [bm.faces[int(i)] for i in dead_idx]
            bmesh.ops.delete(bm, geom=dead_faces, context="FACES")
            bm.to_mesh(mesh)
            bm.free()
            mesh.update()
            polys_after += len(mesh.polygons)
        else:
            polys_after += n

    shadow_blocker_polys = 0
    if shd_verts_list and shell_col is not None:
        all_sv = np.concatenate(shd_verts_list, axis=0)
        all_sf = np.concatenate(shd_faces_list, axis=0)
        shadow_blocker_polys = int(all_sf.shape[0])
        shd_mesh = bpy.data.meshes.new("DollyShadowShell | SunBlockers")
        shd_mesh.from_pydata(all_sv.tolist(), [], all_sf.tolist())
        shd_mesh.update()
        shd_obj = bpy.data.objects.new("DollyShadowShell | SunBlockers", shd_mesh)
        shd_obj.visible_camera = False
        shd_obj.visible_shadow = True
        # Keep glossy off so voxel-sliced sun blockers never mirror in EEVEE screen-space reflections.
        shd_obj.visible_glossy = False
        shd_obj.visible_diffuse = True
        shd_obj.visible_transmission = False
        # Keep hide_viewport=False so off-screen skyscraper shadows render in BOTH live Viewport
        # and F12 Render; BOUNDS + hide_select keeps it out of the way in Solid view!
        shd_obj.hide_viewport = False
        shd_obj.hide_select = True
        shd_obj.display_type = "BOUNDS"
        shell_col.objects.link(shd_obj)

    # Purge orphaned meshes, materials, and map images from deleted occluded chunks!
    try:
        bpy.data.orphans_purge(do_local_ids=True, do_linked_ids=True, do_recursive=True)
    except Exception:
        pass

    return {
        "occlusion_culled": True,
        "occlusion_s": round(time.monotonic() - started, 2),
        "occlusion_polys_before": polys_before,
        "occlusion_polys_after": polys_after,
        "occlusion_objs_removed": objs_removed,
        "shadow_blocker_polys": shadow_blocker_polys,
    }


def assemble_scene(manifest_path: Path) -> dict:
    import bpy

    started = time.monotonic()
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    output_blend = Path(manifest["output_blend"]).resolve()
    output_blend.parent.mkdir(parents=True, exist_ok=True)

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene

    cam_spec = manifest.get("camera") or {}
    width = int(cam_spec.get("width", 1920))
    height = int(cam_spec.get("height", 1080))
    fps = float(cam_spec.get("fps", 60.0))

    engine_used = _configure_render_engine(scene, manifest.get("render_engine", "cycles"), width, height, fps)

    cam_col = _ensure_collection(scene, "DollyCamera")
    heroes_col = _ensure_collection(scene, "DollyHeroes")
    props_col = _ensure_collection(scene, "DollyProps")
    lights_col = _ensure_collection(scene, "DollyLights")
    map_lights_col = _ensure_collection(scene, "DollyMapLights")
    map_col = _ensure_collection(scene, "DollyMap")
    shell_col = _ensure_collection(scene, "DollyShadowShell")

    world_dir_str = manifest.get("world_dir") or ""
    world_dir_path = Path(world_dir_str) if world_dir_str and Path(world_dir_str).is_dir() else None
    lightmap_max_size = int(manifest.get("lightmap_max_size", 0))
    map_tex_max_size = int(manifest.get("map_texture_max_size", 1024))

    _build_camera(scene, cam_spec, cam_col)
    env_cfg = manifest.get("environment") or {}
    map_lights_built, is_indoor_shot = _setup_world_and_map_lights(scene, env_cfg, map_lights_col, cam_spec=cam_spec)
    compositor_ready = _setup_deadlock_compositor(scene, env_cfg)
    ring1_meshes, r1_shader_stats = _import_map_ring(
        manifest.get("ring1_gltf") or "",
        map_col,
        shadow_shell=False,
        world_dir=world_dir_path,
        map_texture_max_size=map_tex_max_size,
    )
    ring2_meshes, _ = _import_map_ring(
        manifest.get("ring2_gltf") or "",
        shell_col,
        shadow_shell=True,
        world_dir=world_dir_path,
        map_texture_max_size=map_tex_max_size,
    )

    # C++ BVH raycast occlusion culling (drops hidden interiors & behind-wall geometry before saving!).
    env_cfg = manifest.get("environment") or {}
    occ_stats = {}
    if manifest.get("occlusion_cull") and ring1_meshes > 0:
        occ_stats = _occlusion_cull_map(
            scene,
            map_col,
            shell_col,
            scene.camera,
            manifest.get("actor_positions_source") or [],
            sun_dir_source=env_cfg.get("sun_direction_source"),
        )
        ring1_meshes = sum(1 for o in map_col.all_objects if o.type == "MESH")
        ring2_meshes = sum(1 for o in shell_col.all_objects if o.type == "MESH")

    # Confirm indoor probe shots actually have a roof overhead (prevents outdoor parks like East Lane
    # from using dark indoor cubemap IBL when standing under trees).
    if ring1_meshes > 0:
        is_indoor_shot = _verify_indoor_probe_sky_occlusion(
            scene, map_col, is_indoor_shot, world_dir=world_dir_path
        )

    # Snap floating Source 2 citadel_overlay.vfx graffiti/decals flush onto solid walls behind them.
    overlays_snapped = _snap_floating_overlays_to_walls(scene, map_col) if ring1_meshes > 0 else 0

    # Wire verified Source 2 directional SH2 baked lightmaps (DC + LUM normal modulation)
    # and sky-occluded citadel_snow.vmat winter snow (enabled on outdoor winter shots after
    # _verify_indoor_probe_sky_occlusion confirms open sky overhead, keeping roofed interiors dry!).
    is_winter_map = (
        not is_indoor_shot
        and (
            "winter" in str(env_cfg.get("sky_name") or "").casefold()
            or "winter" in str(env_cfg.get("skybox_exr") or "").casefold()
        )
    )
    lightmapped_meshes, lightmap_res = _apply_source2_baked_lightmaps(
        scene,
        map_col,
        str(env_cfg.get("lightmap_dc_exr") or ""),
        str(env_cfg.get("lightmap_lum_png") or ""),
        lightmap_max_size=lightmap_max_size,
        default_snow=1.0 if is_winter_map else 0.0,
        cam_spec=cam_spec,
        world_dir=world_dir_path,
    )

    # Spawn BVH-occluded Source 2 volumetric fog volumes, fog=1/2 volumetric lights, and
    # depth-occluded streetlamp glow sprites AFTER occlusion culling & lightmap wiring.
    atmo_stats = _setup_volumetric_atmosphere(scene, env_cfg, scene.camera, map_col) if ring1_meshes > 0 else {}

    # Externalize ONLY surviving map images into DollyMapAssets/ before importing packed hero/prop assets!
    map_images = list(bpy.data.images)
    copied_assets = 0
    if world_dir_path is not None and map_images and (ring1_meshes or ring2_meshes):
        copied_assets = _externalize_map_assets(
            world_dir_path, output_blend, str(manifest.get("map_slug") or "map"), map_images
        )

    heroes_built, hero_npr_stats = _build_heroes(
        scene,
        manifest.get("heroes") or [],
        heroes_col,
        map_col=map_col,
        lightmap_dc_exr=str(env_cfg.get("lightmap_dc_exr") or ""),
    )
    props_built = _build_stage_props(manifest.get("props") or [], props_col)
    stage_lights_built = _build_stage_lights(manifest.get("lights") or [], lights_col)
    actor_shadow_stats = _setup_actor_shadow_casting(
        scene,
        env_cfg,
        map_col=map_col,
        heroes_col=heroes_col,
        props_col=props_col,
        map_lights_col=map_lights_col,
        is_indoor_shot=is_indoor_shot,
        lightmap_dc_exr=str(env_cfg.get("lightmap_dc_exr") or ""),
    )

    scene.frame_set(scene.frame_start)
    bpy.ops.wm.save_as_mainfile(filepath=str(output_blend), compress=True, relative_remap=False)

    # Verify external //DollyMapAssets/ images resolve cleanly AFTER saving the .blend base dir.
    for img in bpy.data.images:
        if img.packed_file is None and img.size[0] == 0 and img.filepath:
            try:
                img.reload()
            except Exception:
                pass

    map_mesh_objs = [o for o in map_col.all_objects if o.type == "MESH"]
    total_polys = sum(len(o.data.polygons) for o in map_mesh_objs)
    total_verts = sum(len(o.data.vertices) for o in map_mesh_objs)
    parity_audit = {
        "total_materials": len(bpy.data.materials),
        "total_images": len(bpy.data.images),
        "packed_images": sum(1 for i in bpy.data.images if i.packed_file is not None),
        "external_images": sum(1 for i in bpy.data.images if i.packed_file is None),
        "zero_size_images": sum(1 for i in bpy.data.images if i.size[0] == 0),
        "map_polygons": total_polys,
        "map_vertices": total_verts,
        "lightmap_resolution": lightmap_res,
        "meshes_with_color0": sum(1 for o in map_mesh_objs if o.data.color_attributes),
        "meshes_with_uv1": sum(1 for o in map_mesh_objs if len(o.data.uv_layers) >= 2),
        "meshes_with_lightmap_uv": sum(1 for o in map_mesh_objs if len(o.data.uv_layers) >= 3),
        "lightmapped_meshes_wired": lightmapped_meshes,
        "skybox_hdri_loaded": bool(env_cfg.get("skybox_exr")),
        "lightmap_dc_loaded": bool(env_cfg.get("lightmap_dc_exr")),
        "compositor_postprocess": bool(compositor_ready),
        **atmo_stats,
        **hero_npr_stats,
        **actor_shadow_stats,
        **occ_stats,
        **r1_shader_stats,
    }

    # Optional preview render(s) for automated visual verification.
    preview_render = manifest.get("preview_render_path")
    if preview_render:
        scene.render.filepath = str(preview_render)
        scene.render.image_settings.file_format = "PNG"
        if scene.render.engine == "CYCLES" and hasattr(scene, "cycles"):
            scene.cycles.samples = int(manifest.get("preview_samples", 32))
        scene.render.resolution_x = int(manifest.get("preview_width", 960))
        scene.render.resolution_y = int(manifest.get("preview_height", 540))
        bpy.ops.render.render(write_still=True)

    report = {
        "status": "ok",
        "output_blend": str(output_blend),
        "blender_version": list(bpy.app.version),
        "render_engine": engine_used,
        "heroes": heroes_built,
        "props": props_built,
        "lights": stage_lights_built + map_lights_built,
        "map_ring1_objects": ring1_meshes,
        "map_ring2_shadow_shell_objects": ring2_meshes,
        "copied_map_assets": copied_assets,
        "parity_audit": parity_audit,
        "frame_start": int(scene.frame_start),
        "frame_end": int(scene.frame_end),
        "seconds": round(time.monotonic() - started, 3),
    }
    report_path = manifest.get("report_path")
    if report_path:
        Path(report_path).write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return report


def main(argv: list[str] | None = None) -> int:
    manifest_path = _parse_manifest_path(list(sys.argv if argv is None else argv))
    report = assemble_scene(manifest_path)
    print("DOLLY_BLENDER_EXPORT_OK " + json.dumps(report), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
