"""Clean-room MIT Blender (4.2 LTS - 5.3) character auto-rigger for Deadlock Dolly.

Transforms raw Source 2 glTF hero armatures (120-620+ unsorted deform/helper/cloth bones)
into a clean, zero-drift animation rig with:

- Zero rest-pose pop: original Source 2 deform bones stay intact in a hidden
  ``Deform (Source 2)`` collection and are driven via exact-matrix ``MCH_BIND_*``
  children, preserving 100% of skinning weights and Stage/Replay ``bone_keyframes``.
- Full anatomical IK/FK limbs (Arms & Legs) with mathematically exact Pole Targets
  (zero elbow/knee flip), 3-stage Foot Roll (heel -> ball -> toe), and smooth IK/FK blend.
- Master Finger Curl bars (1 control per hand curls all 5 fingers naturally while keeping
  every phalanx individually tweakable in ``Fingers Detail``).
- Eye Look-At rig (master goggle target + L/R sub-targets with angular limits) and Jaw/Face.
- Automatic Twist bone preservation (``*_TWIST*``), Weapon/Prop controls, and Cloth/Hair/Wing/Tail
  FK chains cleanly separated into Blender 5.3 Bone Collections with custom wireframe widgets
  and color palettes.
- Self-registering embedded ``dolly_rig_ui.py`` 3D Viewport ``N``-panel (``Dolly Rig``) with
  one-click IK<->FK snapping, Pose Reset, Layer Toggles, Bodygroup toggles, and Hero Shader controls.
"""
from __future__ import annotations

import json
import math
import re
from typing import Any


_IGNORE_RE = re.compile(
    r"(^root_motion$|^attachworld$|^attachhand_|_iktarget$|_offset$|_twist\d*$|"
    r"_notwist$|_helper|_jnt$|_end(?:_[lr])?$|_fx(?:_[lr])?$|muzzle_|^weaponik_|^weaponhier_|"
    r"^chesthier_|^scapulaaim|aimup_|aimat_|aimintent|_target(?:_|$)|_slide$|pivot$|"
    r"^palm_[lr]$|^sole_[lr]$|^rib_inner)",
    re.IGNORECASE,
)

_WEAPON_PROP_RE = re.compile(
    r"(?:^|_)(weapon|gun|book|suitcase|umbrella|purse|holster|bag|mag|magazine|"
    r"cocking|bowtie|shield|sword|blade|bow|arrow|lantern|staff|"
    r"pistol|rifle|shotgun|turret|bomb|grenade|card|coin|object_hand|plug|lock)",
    re.IGNORECASE,
)

_CLOTH_SECONDARY_RE = re.compile(
    r"(?:^|_)(coat|hair|fur|wing|tail|earring|feather|cape|cloth|skirt|scarf|"
    r"flaps|collar|cable|hose|vine|frog|belt|ribbon|tassel|braid|ponytail|"
    r"shawl|fringe|sleeve|strap|chain|pendant|belly|surge|segment|piston|flip|page|front_cover|back_cover)",
    re.IGNORECASE,
)

_FACE_RE = re.compile(
    r"(?:^|_)(eye|brow|eyebrow|lid|eyelid|cheek|lip|mouth|nose|nostril|chin|jaw|tongue|teeth|glasses|cig)(?:_|\d|$)",
    re.IGNORECASE,
)

_FINGER_NAMES = ("thumb", "index", "middle", "ring", "pinky")


def _ensure_widget_collection(scene):
    import bpy

    col_name = "DollyRigWidgets"
    col = bpy.data.collections.get(col_name)
    if col is None:
        col = bpy.data.collections.new(col_name)
        scene.collection.children.link(col)
    col.hide_viewport = True
    col.hide_render = True
    try:
        vl = scene.view_layers[0]
        lc = vl.layer_collection.children.get(col_name)
        if lc is not None:
            lc.exclude = True
    except Exception:
        pass
    return col


def _make_wire_widget(col, name: str, verts: list[tuple[float, float, float]], edges: list[tuple[int, int]]):
    import bpy

    obj = bpy.data.objects.get(name)
    if obj is not None:
        return obj
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(verts, edges, [])
    mesh.update()
    obj = bpy.data.objects.new(name, mesh)
    obj.hide_viewport = True
    obj.hide_render = True
    col.objects.link(obj)
    return obj


def _circle_verts(radius: float, segs: int = 24, plane: str = "XZ", y_off: float = 0.0):
    verts = []
    edges = []
    for i in range(segs):
        a = (2.0 * math.pi * i) / segs
        c, s = math.cos(a) * radius, math.sin(a) * radius
        if plane == "XZ":
            verts.append((c, y_off, s))
        elif plane == "XY":
            verts.append((c, s + y_off, 0.0))
        else:
            verts.append((0.0, c + y_off, s))
        edges.append((i, (i + 1) % segs))
    return verts, edges


def _loop_edges(n: int, off: int = 0) -> list[tuple[int, int]]:
    return [(off + i, off + (i + 1) % n) for i in range(n)]


def _prism_edges(n: int = 4) -> list[tuple[int, int]]:
    return _loop_edges(n, 0) + _loop_edges(n, n) + [(i, i + n) for i in range(n)]


_WIDGET_SPECS = (
    ("pelvis", "WGT_Dolly_Pelvis", [
        (0.0, 0.0, 0.85), (0.85, 0.0, 0.0), (0.0, 0.0, -0.85), (-0.85, 0.0, 0.0),
        (0.0, 0.25, 0.55), (0.55, 0.25, 0.0), (0.0, 0.25, -0.55), (-0.55, 0.25, 0.0),
    ], _prism_edges(4)),
    ("clavicle", "WGT_Dolly_Clavicle", [
        (0.0, 0.15, 0.25), (0.0, 0.50, 0.42), (0.0, 0.90, 0.30),
        (0.0, 0.90, -0.15), (0.0, 0.50, -0.10), (0.0, 0.15, 0.0),
    ], _loop_edges(6)),
    ("cube", "WGT_Dolly_Cube", [
        (-0.58, 0.0, -0.58), (0.58, 0.0, -0.58), (0.58, 0.0, 0.58), (-0.58, 0.0, 0.58),
        (-0.58, 1.0, -0.58), (0.58, 1.0, -0.58), (0.58, 1.0, 0.58), (-0.58, 1.0, 0.58),
    ], _prism_edges(4)),
    # IK Foot Sole (flat rounded sole aligned along +Y forward, Z=0 floor)
    ("foot", "WGT_Dolly_Foot", [
        (-0.34, -0.25, 0.0), (0.34, -0.25, 0.0), (0.42, 0.35, 0.0), (0.44, 0.90, 0.0),
        (0.28, 1.18, 0.0), (-0.28, 1.18, 0.0), (-0.44, 0.90, 0.0), (-0.42, 0.35, 0.0),
        (-0.34, -0.25, 0.14), (0.34, -0.25, 0.14), (0.28, 1.18, 0.14), (-0.28, 1.18, 0.14),
    ], _loop_edges(8) + [(0, 8), (1, 9), (8, 9), (4, 10), (5, 11), (10, 11)]),
    ("foot_roll", "WGT_Dolly_FootRoll", [
        (-0.55, 0.0, 0.0), (-0.35, 0.35, 0.20), (0.0, 0.50, 0.28),
        (0.35, 0.35, 0.20), (0.55, 0.0, 0.0), (0.35, -0.25, -0.10), (-0.35, -0.25, -0.10),
    ], _loop_edges(7)),
    ("pole", "WGT_Dolly_Pole", [
        (0, 0.65, 0), (0, -0.65, 0), (0.65, 0, 0), (-0.65, 0, 0), (0, 0, 0.65), (0, 0, -0.65),
    ], [(0, 2), (0, 3), (0, 4), (0, 5), (1, 2), (1, 3), (1, 4), (1, 5), (2, 4), (4, 3), (3, 5), (5, 2)]),
    ("eye_master", "WGT_Dolly_EyeMaster", [
        (-1.25, 0.0, -0.45), (1.25, 0.0, -0.45), (1.40, 0.0, 0.0),
        (1.25, 0.0, 0.45), (-1.25, 0.0, 0.45), (-1.40, 0.0, 0.0),
    ], _loop_edges(6)),
    ("finger_curl", "WGT_Dolly_FingerCurl", [
        (-0.22, 0.0, -0.10), (0.22, 0.0, -0.10), (0.22, 1.0, -0.10), (-0.22, 1.0, -0.10),
        (-0.22, 0.0, 0.10), (0.22, 0.0, 0.10), (0.22, 1.0, 0.10), (-0.22, 1.0, 0.10),
    ], _prism_edges(4)),
    ("pin", "WGT_Dolly_Pin", [
        (0.0, 0.0, 0.0), (0.0, 0.72, 0.0), (0.18, 0.85, 0.0), (-0.18, 0.85, 0.0),
        (0.0, 0.85, 0.18), (0.0, 0.85, -0.18), (0.0, 1.02, 0.0),
    ], [(0, 1), (1, 2), (1, 3), (1, 4), (1, 5), (2, 6), (3, 6), (4, 6), (5, 6), (2, 4), (4, 3), (3, 5), (5, 2)]),
    ("prop", "WGT_Dolly_Prop", [
        (-0.75, 0.0, 0.0), (0.75, 0.0, 0.0), (0.0, 0.0, -0.75), (0.0, 0.0, 0.75), (0.0, 0.0, 0.0), (0.0, 1.0, 0.0),
        (-0.45, 0.5, -0.45), (0.45, 0.5, -0.45), (0.45, 0.5, 0.45), (-0.45, 0.5, 0.45),
    ], [(0, 1), (2, 3), (4, 5)] + _loop_edges(4, 6)),
)


def _build_widgets(scene) -> dict[str, Any]:
    col = _ensure_widget_collection(scene)
    w = {k: _make_wire_widget(col, nm, vs, es) for k, nm, vs, es in _WIDGET_SPECS}
    for key, nm, rad, segs, plane, y_off, extra_v, extra_e in (
        ("root", "WGT_Dolly_Root", 1.0, 32, "XY", 0.0, [
            (0.0, 1.38, 0.0), (-0.28, 1.05, 0.0), (0.28, 1.05, 0.0),
            (-1.12, 0.0, 0.0), (-0.95, 0.0, 0.0), (0.95, 0.0, 0.0), (1.12, 0.0, 0.0),
            (0.0, -0.95, 0.0), (0.0, -1.12, 0.0),
        ], [(1, 0), (0, 2), (3, 4), (5, 6), (7, 8)]),
        ("circle", "WGT_Dolly_Circle", 0.65, 24, "XZ", 0.5, (), ()),
        ("ring_base", "WGT_Dolly_RingBase", 0.82, 24, "XZ", 0.15, (), ()),
        ("head", "WGT_Dolly_Head", 0.85, 24, "XZ", 0.65,
         [(0.0, 0.65, -1.10), (-0.20, 0.65, -0.82), (0.20, 0.65, -0.82)], [(1, 0), (0, 2)]),
        ("eye_sub", "WGT_Dolly_EyeSub", 0.45, 16, "XZ", 0.0,
         [(-0.60, 0.0, 0.0), (-0.30, 0.0, 0.0), (0.30, 0.0, 0.0), (0.60, 0.0, 0.0)], [(0, 1), (2, 3)]),
    ):
        vs, es = _circle_verts(rad, segs, plane, y_off)
        n0 = len(vs)
        vs.extend(extra_v)
        es.extend((n0 + a, n0 + b) for a, b in extra_e)
        w[key] = _make_wire_widget(col, nm, vs, es)
    v_cog = [
        (math.cos(a) * (1.05 if i in (1, 2, 5, 6) else 0.92), 0.0, math.sin(a) * (1.05 if i in (1, 2, 5, 6) else 0.92))
        for i in range(8) for a in ((2.0 * math.pi * i) / 8.0 + math.pi / 8.0,)
    ]
    w["cog"] = _make_wire_widget(col, "WGT_Dolly_COG", v_cog, _loop_edges(8))
    return w


_COLLECTION_DEFS = (
    ("Main", True),
    ("Arms IK", True),
    ("Arms FK", False),
    ("Legs IK", True),
    ("Legs FK", False),
    ("Fingers", True),
    ("Fingers Detail", False),
    ("Face & Eyes", True),
    ("Face Detail", False),
    ("Weapons & Props", True),
    ("Cloth & Hair", False),
    ("Mechanism", False),
    ("Deform (Source 2)", False),
)


def _setup_bone_collections(arm_data) -> dict[str, Any]:
    cols: dict[str, Any] = {}
    if not hasattr(arm_data, "collections"):
        return cols
    for name, vis in _COLLECTION_DEFS:
        c = arm_data.collections.get(name)
        if c is None:
            c = arm_data.collections.new(name)
        c.is_visible = vis
        cols[name] = c
    return cols


def _assign_bone_collection(arm_data, bone, col_name: str, cols: dict[str, Any]) -> None:
    if not cols or col_name not in cols:
        return
    for c in list(arm_data.collections):
        try:
            c.unassign(bone)
        except Exception:
            pass
    try:
        cols[col_name].assign(bone)
    except Exception:
        pass


def _set_bone_palette(bone, pbone, palette: str) -> None:
    for target in (bone, pbone):
        if target is not None and hasattr(target, "color") and target.color is not None:
            try:
                target.color.palette = palette
            except Exception:
                pass


def _add_prop_driver(target_struct, prop_path: str, arm_obj, prop_name: str, expr: str = "v") -> None:
    try:
        fc = target_struct.driver_add(prop_path)
        drv = fc.driver
        drv.type = "SCRIPTED" if expr != "v" else "AVERAGE"
        if expr != "v":
            drv.expression = expr
        var = drv.variables.new()
        var.name = "v"
        var.type = "SINGLE_PROP"
        tgt = var.targets[0]
        tgt.id_type = "OBJECT"
        tgt.id = arm_obj
        tgt.data_path = f'["{prop_name}"]'
    except Exception:
        pass


def _init_arm_prop(arm_obj, name: str, default: float, mn: float = 0.0, mx: float = 1.0, desc: str = "") -> None:
    arm_obj[name] = float(default)
    try:
        ui = arm_obj.id_properties_ui(name)
        ui.update(min=float(mn), max=float(mx), soft_min=float(mn), soft_max=float(mx), default=float(default))
        if desc:
            ui.update(description=desc)
    except Exception:
        pass


DOLLY_RIG_UI_SCRIPT = r'''"""Auto-registered clean-room Dolly Character Rig sidebar (N-Panel -> Dolly Rig)."""
import json
import math
import bpy
from mathutils import Matrix, Vector


def _active_dolly_armature(context):
    obj = context.active_object
    if obj and obj.type == "ARMATURE" and obj.get("dolly_rig_version"):
        return obj
    if obj and obj.parent and obj.parent.type == "ARMATURE" and obj.parent.get("dolly_rig_version"):
        return obj.parent
    return None


def _get_rig_meta(arm):
    raw = arm.get("dolly_rig_meta")
    if not raw:
        return {}
    try:
        return json.loads(raw)
    except Exception:
        return {}


def _snap_rest_delta(arm, src_mat, src_name: str, dst_pb):
    eb_src, eb_dst = arm.data.bones[src_name], arm.data.bones[dst_pb.name]
    dst_pb.matrix = src_mat @ (eb_src.matrix_local.inverted() @ eb_dst.matrix_local)


def _snap_limb_ik_to_fk(arm, meta, limb_key: str):
    info = (meta.get("limbs") or {}).get(limb_key)
    if not info:
        return False
    pbs = arm.pose.bones
    fk_u, fk_l, fk_e = (pbs.get(info["fk"][i]) for i in range(3))
    ik_tgt, pole = pbs.get(info["ik_target"]), pbs.get(info["pole"])
    if not (fk_u and fk_l and fk_e and ik_tgt):
        return False
    mw = arm.matrix_world
    if info.get("foot_roll") and info["foot_roll"] in pbs:
        fr = pbs[info["foot_roll"]]
        fr.rotation_euler, fr.rotation_quaternion = (0.0, 0.0, 0.0), (1.0, 0.0, 0.0, 0.0)
    _snap_rest_delta(arm, fk_e.matrix, fk_e.name, ik_tgt)
    if info.get("ik_toe") and len(info["fk"]) >= 4 and info["fk"][3] in pbs and info["ik_toe"] in pbs:
        fk_t = pbs[info["fk"][3]]
        _snap_rest_delta(arm, fk_t.matrix, fk_t.name, pbs[info["ik_toe"]])
    if pole is not None:
        a, b, c = mw @ fk_u.head, mw @ fk_l.head, mw @ fk_e.head
        bend = b - (a + c) * 0.5
        if bend.length < 1e-3:
            bend = mw.to_3x3() @ fk_u.matrix.to_3x3() @ Vector((1.0, 0.0, 0.0))
        pole_dist = ((b - a).length + (c - b).length) * (0.55 if limb_key.startswith("leg_") else 0.45)
        pm = pole.matrix.copy()
        pm.translation = mw.inverted() @ (b + bend.normalized() * pole_dist)
        pole.matrix = pm
    bpy.context.view_layer.update()
    return True


def _snap_limb_fk_to_ik(arm, meta, limb_key: str):
    info = (meta.get("limbs") or {}).get(limb_key)
    if not info:
        return False
    pbs = arm.pose.bones
    mchs = [pbs.get(n) for n in info["mch"]]
    fks = [pbs.get(n) for n in info["fk"]]
    if any(x is None for x in mchs) or any(x is None for x in fks):
        return False
    for mch_pb, fk_pb in zip(mchs, fks):
        _snap_rest_delta(arm, mch_pb.matrix, mch_pb.name, fk_pb)
        bpy.context.view_layer.update()
    return True


class DOLLY_OT_rig_reset_pose(bpy.types.Operator):
    bl_idname = "dolly.rig_reset_pose"
    bl_label = "Reset Pose"
    bl_description = "Reset transforms on all visible Dolly Rig controls (or selected controls only)"
    bl_options = {"REGISTER", "UNDO"}

    selected_only: bpy.props.BoolProperty(default=False)

    def execute(self, context):
        arm = _active_dolly_armature(context)
        if not arm:
            return {"CANCELLED"}
        bones = context.selected_pose_bones if (self.selected_only and context.mode == "POSE") else arm.pose.bones
        for pb in bones:
            if not self.selected_only and not pb.name.startswith("CTRL_"):
                continue
            pb.location = (0.0, 0.0, 0.0)
            pb.rotation_quaternion = (1.0, 0.0, 0.0, 0.0)
            pb.rotation_euler = (0.0, 0.0, 0.0)
            pb.scale = (1.0, 1.0, 1.0)
        return {"FINISHED"}


class DOLLY_OT_rig_snap_limb(bpy.types.Operator):
    bl_idname = "dolly.rig_snap_limb"
    bl_label = "Snap IK / FK"
    bl_description = "Snap IK controls to FK pose or FK controls to IK pose with zero pop"
    bl_options = {"REGISTER", "UNDO"}

    limb_key: bpy.props.StringProperty()
    direction: bpy.props.EnumProperty(
        items=[("IK_TO_FK", "IK -> FK", ""), ("FK_TO_IK", "FK -> IK", "")],
        default="IK_TO_FK",
    )
    switch_after: bpy.props.BoolProperty(default=True)

    def execute(self, context):
        arm = _active_dolly_armature(context)
        if not arm:
            return {"CANCELLED"}
        meta = _get_rig_meta(arm)
        info = (meta.get("limbs") or {}).get(self.limb_key)
        if not info:
            return {"CANCELLED"}
        prop = info["ik_prop"]
        if self.direction == "IK_TO_FK":
            _snap_limb_ik_to_fk(arm, meta, self.limb_key)
            if self.switch_after:
                arm[prop] = 1.0
                col_on = "Arms IK" if self.limb_key.startswith("arm_") else "Legs IK"
                if arm.data.collections.get(col_on):
                    arm.data.collections[col_on].is_visible = True
        else:
            _snap_limb_fk_to_ik(arm, meta, self.limb_key)
            if self.switch_after:
                arm[prop] = 0.0
                col_on = "Arms FK" if self.limb_key.startswith("arm_") else "Legs FK"
                if arm.data.collections.get(col_on):
                    arm.data.collections[col_on].is_visible = True
        arm.update_tag()
        context.view_layer.update()
        return {"FINISHED"}


class DOLLY_OT_rig_toggle_pose_mode(bpy.types.Operator):
    bl_idname = "dolly.rig_toggle_pose_mode"
    bl_label = "Toggle Pose Mode"
    bl_description = "Select the Dolly Rig armature and switch cleanly between Pose Mode and Object Mode"
    bl_options = {"REGISTER", "UNDO"}

    def execute(self, context):
        arm = _active_dolly_armature(context)
        if not arm:
            return {"CANCELLED"}
        if context.mode == "POSE" and context.active_object == arm:
            bpy.ops.object.mode_set(mode="OBJECT")
        else:
            if context.mode != "OBJECT":
                bpy.ops.object.mode_set(mode="OBJECT")
            for o in list(context.selected_objects):
                o.select_set(False)
            arm.hide_viewport = False
            arm.select_set(True)
            context.view_layer.objects.active = arm
            bpy.ops.object.mode_set(mode="POSE")
        return {"FINISHED"}


class DOLLY_OT_rig_key_visible(bpy.types.Operator):
    bl_idname = "dolly.rig_key_visible"
    bl_label = "Key Visible Controls"
    bl_description = "Insert location and rotation keyframes on all visible Dolly Rig controls at the current frame"
    bl_options = {"REGISTER", "UNDO"}

    def execute(self, context):
        arm = _active_dolly_armature(context)
        if not arm:
            return {"CANCELLED"}
        frame = context.scene.frame_current
        vis_names = {b.name for c in arm.data.collections if c.is_visible for b in c.bones}
        keyed = 0
        for pb in arm.pose.bones:
            if pb.name not in vis_names or not pb.name.startswith("CTRL_"):
                continue
            if not all(pb.lock_location):
                pb.keyframe_insert(data_path="location", frame=frame)
            if not all(pb.lock_rotation):
                dp = "rotation_quaternion" if pb.rotation_mode == "QUATERNION" else "rotation_euler"
                pb.keyframe_insert(data_path=dp, frame=frame)
            keyed += 1
        self.report({"INFO"}, f"Keyframed {keyed} controls on frame {frame}")
        return {"FINISHED"}


class DOLLY_OT_rig_snap_to_game_pose(bpy.types.Operator):
    bl_idname = "dolly.rig_snap_to_game_pose"
    bl_label = "Snap Controls to Game Pose"
    bl_description = "Match all Dolly Rig FK/IK controls to the current Source 2 deform pose so you can edit it cleanly"
    bl_options = {"REGISTER", "UNDO"}

    def execute(self, context):
        arm = _active_dolly_armature(context)
        if not arm:
            return {"CANCELLED"}
        meta = _get_rig_meta(arm)
        # Temporarily evaluate pure Source 2 deform pose
        arm["dolly_rig_influence"] = 0.0
        arm.update_tag()
        context.view_layer.update()

        pbs = arm.pose.bones
        # Snapshot world-space matrices of every mapped Source 2 deform bone
        bind_map = meta.get("ctrl_to_deform") or []
        deform_mats = {}
        for item in bind_map:
            dname = item["deform"]
            if dname in pbs:
                deform_mats[dname] = pbs[dname].matrix.copy()

        for item in bind_map:
            cname, dname = item["ctrl"], item["deform"]
            if cname in pbs and dname in deform_mats:
                _snap_rest_delta(arm, deform_mats[dname], dname, pbs[cname])
                context.view_layer.update()

        # Snap IK targets & poles to match the newly snapped FK limbs
        for limb_key in (meta.get("limbs") or {}):
            _snap_limb_ik_to_fk(arm, meta, limb_key)

        arm["dolly_rig_influence"] = 1.0
        arm.update_tag()
        context.view_layer.update()
        return {"FINISHED"}


class DOLLY_OT_rig_toggle_collection(bpy.types.Operator):
    bl_idname = "dolly.rig_toggle_collection"
    bl_label = "Toggle Bone Collection"
    bl_description = "Show or hide this rig bone collection"
    bl_options = {"REGISTER", "UNDO"}

    col_name: bpy.props.StringProperty()

    def execute(self, context):
        arm = _active_dolly_armature(context)
        if not arm:
            return {"CANCELLED"}
        col = arm.data.collections.get(self.col_name)
        if col is not None:
            col.is_visible = not col.is_visible
        return {"FINISHED"}


class DOLLY_OT_rig_toggle_mesh(bpy.types.Operator):
    bl_idname = "dolly.rig_toggle_mesh"
    bl_label = "Toggle Mesh Bodygroup"
    bl_description = "Toggle viewport and render visibility for this hero mesh/accessory"
    bl_options = {"REGISTER", "UNDO"}

    obj_name: bpy.props.StringProperty()

    def execute(self, context):
        obj = bpy.data.objects.get(self.obj_name)
        if obj is None:
            return {"CANCELLED"}
        nv = not obj.hide_viewport
        obj.hide_viewport = nv
        obj.hide_render = nv
        return {"FINISHED"}


class DOLLY_PT_rig_main(bpy.types.Panel):
    bl_label = "Dolly Rig"
    bl_idname = "DOLLY_PT_rig_main"
    bl_space_type = "VIEW_3D"
    bl_region_type = "UI"
    bl_category = "Dolly Rig"

    @classmethod
    def poll(cls, context):
        return _active_dolly_armature(context) is not None

    def draw(self, context):
        layout = self.layout
        arm = _active_dolly_armature(context)
        meta = _get_rig_meta(arm)
        hero_name = meta.get("hero_name") or arm.name

        # Header & Quick Actions
        box = layout.box()
        row = box.row(align=True)
        row.label(text=f"{hero_name}", icon="ARMATURE_DATA")
        row.prop(arm, "show_in_front", text="X-Ray", toggle=True)
        in_pose = (context.mode == "POSE" and context.active_object == arm)
        box.operator(
            "dolly.rig_toggle_pose_mode",
            text="Exit Pose Mode" if in_pose else "Pose Character",
            icon="POSE_HLT",
            depress=in_pose,
        )
        row2 = box.row(align=True)
        op_all = row2.operator("dolly.rig_reset_pose", text="Reset Pose", icon="LOOP_BACK")
        op_all.selected_only = False
        op_sel = row2.operator("dolly.rig_reset_pose", text="Reset Sel", icon="RESTRICT_SELECT_OFF")
        op_sel.selected_only = True
        row2.operator("dolly.rig_key_visible", text="Key All", icon="KEY_HLT")

        # Rig Influence / Game Animation Blend
        if "dolly_rig_influence" in arm:
            anim_box = layout.box()
            anim_box.label(text="Control Rig / Animation", icon="ACTION")
            anim_box.prop(arm, '["dolly_rig_influence"]', text="Control Rig Blend", slider=True)
            anim_box.operator("dolly.rig_snap_to_game_pose", text="Snap Controls to Pose", icon="SNAP_ON")

        # Limb IK/FK Controls
        limbs = meta.get("limbs") or {}
        if limbs:
            lbox = layout.box()
            lbox.label(text="IK / FK Limbs", icon="CON_KINEMATIC")
            for label, key in (("Left Arm", "arm_L"), ("Right Arm", "arm_R"), ("Left Leg", "leg_L"), ("Right Leg", "leg_R")):
                info = limbs.get(key)
                if not info:
                    continue
                prop = info["ik_prop"]
                if prop not in arm:
                    continue
                col = lbox.column(align=True)
                r = col.row(align=True)
                r.prop(arm, f'["{prop}"]', text=f"{label} IK", slider=True)
                op1 = r.operator("dolly.rig_snap_limb", text="->IK")
                op1.limb_key = key
                op1.direction = "IK_TO_FK"
                op2 = r.operator("dolly.rig_snap_limb", text="->FK")
                op2.limb_key = key
                op2.direction = "FK_TO_IK"
                sp_prop = info.get("space_prop")
                if sp_prop and sp_prop in arm:
                    col.prop(arm, f'["{sp_prop}"]', text=f"  {label} Follow Chest", slider=True)

        pbs = arm.pose.bones
        hf_rows = [
            (pref, lbl) for pref, lbl in (("CTRL_Fingers_Curl_", "Grip"), ("CTRL_FootRoll_", "Roll"))
            if f"{pref}L" in pbs or f"{pref}R" in pbs
        ]
        if hf_rows:
            qbox = layout.box()
            qbox.label(text="Hands & Feet", icon="VIEW_PAN")
            for pref, lbl in hf_rows:
                r = qbox.row(align=True)
                for s in ("L", "R"):
                    if f"{pref}{s}" in pbs:
                        r.prop(pbs[f"{pref}{s}"], "rotation_euler", index=0, text=f"{lbl} {s}")

        he_props = [(k, lbl) for k, lbl in (("head_follow", "Head Follow Neck"), ("eye_follow_head", "Eyes Follow Head")) if k in arm]
        if he_props:
            fbox = layout.box()
            fbox.label(text="Head & Eyes", icon="HIDE_OFF")
            for k, lbl in he_props:
                fbox.prop(arm, f'["{k}"]', text=lbl, slider=True)

        # Face / Morphs (baked .vmorf_c / glTF shape keys on child meshes)
        morph_blocks = []
        for mo in arm.children:
            if mo.type != "MESH" or not mo.data or not getattr(mo.data, "shape_keys", None):
                continue
            kbs = mo.data.shape_keys.key_blocks
            if len(kbs) > 1:
                for kb in kbs[1:]:
                    morph_blocks.append(kb)
        if morph_blocks:
            mbox_f = layout.box()
            mbox_f.label(text=f"Face / Morphs ({len(morph_blocks)})", icon="SHAPEKEY_DATA")
            # Prioritize non-zero / primary FACS morphs so the sidebar stays responsive.
            ordered_morphs = sorted(
                morph_blocks,
                key=lambda kb: (0 if abs(float(kb.value)) > 1e-3 else 1, kb.name.casefold()),
            )
            for kb in ordered_morphs[:16]:
                mbox_f.prop(kb, "value", text=kb.name, slider=True)

        # Clean Bone Collection Toggles (2-column grid)
        cbox = layout.box()
        cbox.label(text="Rig Layers", icon="OUTLINER_COLLECTION")
        grid = cbox.grid_flow(row_major=True, columns=2, even_columns=True, align=True)
        for cname in (
            "Main", "Face & Eyes",
            "Arms IK", "Arms FK",
            "Legs IK", "Legs FK",
            "Fingers", "Fingers Detail",
            "Face Detail", "Weapons & Props",
            "Cloth & Hair", "Deform (Source 2)",
        ):
            bc = arm.data.collections.get(cname)
            if bc is None or len(bc.bones) == 0:
                continue
            op = grid.operator("dolly.rig_toggle_collection", text=cname, depress=bc.is_visible)
            op.col_name = cname

        # Hero Bodygroups / Accessories
        meshes = [o for o in arm.children if o.type == "MESH"]
        if len(meshes) > 1:
            mbox = layout.box()
            mbox.label(text="Meshes & Accessories", icon="MESH_DATA")
            for mo in meshes:
                short = mo.name.split(" | ", 1)[-1].rsplit(".", 1)[-1]
                r = mbox.row(align=True)
                op = r.operator(
                    "dolly.rig_toggle_mesh",
                    text=short,
                    icon="HIDE_OFF" if not mo.hide_viewport else "HIDE_ON",
                    depress=not mo.hide_viewport,
                )
                op.obj_name = mo.name

        # Hero Shader Quick Controls (Rim / No-Fresnel / Shadow Lift)
        rim_grp = bpy.data.node_groups.get(f"Dolly | {hero_name} Rim Controls")
        if rim_grp is not None:
            sbox = layout.box()
            sbox.label(text="Hero Shader Controls", icon="SHADING_RENDERED")
            for n in rim_grp.nodes:
                if n.type == "VALUE" and any(k in n.label for k in ("Rim Strength", "Shadow Lift", "Rim Wrap")):
                    lbl = n.label.split(" (", 1)[0]
                    sbox.prop(n.outputs[0], "default_value", text=lbl)


_CLASSES = (
    DOLLY_OT_rig_reset_pose,
    DOLLY_OT_rig_snap_limb,
    DOLLY_OT_rig_snap_to_game_pose,
    DOLLY_OT_rig_toggle_pose_mode,
    DOLLY_OT_rig_key_visible,
    DOLLY_OT_rig_toggle_collection,
    DOLLY_OT_rig_toggle_mesh,
    DOLLY_PT_rig_main,
)


def register():
    for cls in _CLASSES:
        try:
            bpy.utils.unregister_class(cls)
        except Exception:
            pass
        bpy.utils.register_class(cls)


def unregister():
    for cls in reversed(_CLASSES):
        try:
            bpy.utils.unregister_class(cls)
        except Exception:
            pass


if __name__ == "__main__":
    register()
'''


def embed_rig_ui_script(scene) -> None:
    import bpy

    name = "dolly_rig_ui.py"
    txt = bpy.data.texts.get(name)
    if txt is None:
        txt = bpy.data.texts.new(name)
    txt.clear()
    txt.write(DOLLY_RIG_UI_SCRIPT)
    txt.use_module = True
    try:
        ns: dict[str, Any] = {"__name__": "__main__"}
        exec(compile(DOLLY_RIG_UI_SCRIPT, name, "exec"), ns, ns)
    except Exception:
        pass


def _safe_vec(v, fallback):
    if v.length < 1e-5:
        return fallback.copy()
    return v.normalized()


def _create_edit_bone(ebones, name: str, head, tail, *, parent=None, roll_vec=None, deform: bool = False):
    from mathutils import Vector

    eb = ebones.new(name)
    eb.head = Vector(head)
    t = Vector(tail)
    if (t - eb.head).length < 1e-4:
        t = eb.head + Vector((0.0, 0.0, 0.08))
    eb.tail = t
    eb.use_deform = deform
    eb.use_connect = False
    if parent is not None:
        eb.parent = parent
    if roll_vec is not None and roll_vec.length > 1e-5:
        try:
            eb.align_roll(roll_vec.normalized())
        except Exception:
            pass
    return eb


def _create_bind_bone(ebones, deform_eb, parent_eb) -> str:
    bname = f"MCH_BIND_{deform_eb.name}"
    if bname in ebones:
        eb = ebones[bname]
    else:
        eb = ebones.new(bname)
    eb.head = deform_eb.head.copy()
    eb.tail = deform_eb.tail.copy()
    eb.roll = deform_eb.roll
    eb.use_deform = False
    eb.use_connect = False
    eb.parent = parent_eb
    return bname


def _setup_bone_visual(
    arm_data,
    pb,
    col_name: str,
    cols: dict[str, Any],
    palette: str,
    widget=None,
    scale: float = 1.0,
    scale_xyz=None,
    wire_width: float = 2.0,
    use_bone_size: bool = False,
):
    bone = arm_data.bones.get(pb.name)
    if bone is not None:
        _assign_bone_collection(arm_data, bone, col_name, cols)
    _set_bone_palette(bone, pb, palette)
    if widget is not None:
        pb.custom_shape = widget
        if scale_xyz is not None:
            pb.custom_shape_scale_xyz = scale_xyz
        else:
            pb.custom_shape_scale_xyz = (scale, scale, scale)
        if hasattr(pb, "custom_shape_wire_width"):
            pb.custom_shape_wire_width = wire_width
        if hasattr(pb, "use_custom_shape_bone_size"):
            pb.use_custom_shape_bone_size = bool(use_bone_size)


def _lock_pose_bone(pb, *, loc=False, rot=False, scale=True) -> None:
    if loc:
        pb.lock_location = (True, True, True)
    if rot:
        pb.lock_rotation = (True, True, True)
        pb.lock_rotation_w = True
    if scale:
        pb.lock_scale = (True, True, True)


def build_hero_control_rig(
    scene,
    arm_obj,
    *,
    hero_name: str = "Hero",
    has_baked_animation: bool = False,
) -> dict[str, Any]:
    import bpy
    from mathutils import Vector

    if arm_obj is None or arm_obj.type != "ARMATURE" or not arm_obj.data:
        return {"rigged": False}

    arm_data = arm_obj.data
    if arm_obj.get("dolly_rig_version"):
        return {"rigged": True, "already_rigged": True}

    view_layer = bpy.context.view_layer
    prev_active = view_layer.objects.active
    prev_selected = list(bpy.context.selected_objects)
    for o in prev_selected:
        try:
            o.select_set(False)
        except Exception:
            pass
    arm_obj.hide_viewport = False
    arm_obj.select_set(True)
    view_layer.objects.active = arm_obj

    widgets = _build_widgets(scene)
    cols = _setup_bone_collections(arm_data)

    _init_arm_prop(
        arm_obj,
        "dolly_rig_influence",
        0.0 if has_baked_animation else 1.0,
        0.0,
        1.0,
        "1.0 = Pose with Dolly Control Rig; 0.0 = Play imported Deadlock Stage/Replay animation",
    )
    _init_arm_prop(arm_obj, "head_follow", 1.0, 0.0, 1.0, "1.0 = Head rotates with Neck; 0.0 = Head stays level with Root")
    _init_arm_prop(arm_obj, "eye_follow_head", 1.0, 0.0, 1.0, "1.0 = Eye Target follows Head; 0.0 = Eye Target stays locked in World")

    arm_obj.show_in_front = True
    arm_data.display_type = "WIRE"

    orig_names = [b.name for b in arm_data.bones]
    orig_set = set(orig_names)
    orig_lower = {b.name.casefold(): b.name for b in arm_data.bones}

    def _find(*candidates: str) -> str | None:
        for c in candidates:
            hit = orig_lower.get(c.casefold())
            if hit:
                return hit
        return None

    b_pelvis = _find("pelvis", "hips", "bip_pelvis")
    if b_pelvis is None:
        # Non-standard prop/turret armature without pelvis: just tidy collections & wire display
        for b in arm_data.bones:
            _assign_bone_collection(arm_data, b, "Main", cols)
        arm_obj["dolly_rig_version"] = 1
        arm_obj["dolly_rig_meta"] = json.dumps({"hero_name": hero_name, "limbs": {}, "ctrl_to_deform": []})
        embed_rig_ui_script(scene)
        return {"rigged": True, "minimal": True, "controls": len(orig_names)}

    b_spines = []
    for i in range(6):
        sp = _find(f"spine_{i}", f"bip_spine_{i}")
        if sp:
            b_spines.append(sp)
    b_neck = _find("neck_0", "neck", "bip_neck")
    b_head = _find("head", "bip_head")
    b_jaw = _find("jaw_0", "jaw")
    b_eye_l = _find("eye_0_L", "eye_L")
    b_eye_r = _find("eye_0_R", "eye_R")

    bind_pairs: list[tuple[str, str]] = []
    ctrl_to_deform: list[dict[str, str]] = []
    visual_specs: list[tuple[str, str, str, str | None, float, Any, bool]] = []
    lock_specs: list[tuple[str, bool, bool, bool]] = []
    limb_meta: dict[str, Any] = {}
    finger_curl_links: list[tuple[str, str, float]] = []
    twist_specs: list[tuple[str, str, str, float]] = []
    driven_deforms: set[str] = set()
    eye_setup: dict[str, Any] = {}
    head_follow_bones: dict[str, str] = {}
    arm_ik_space_bones: list[tuple[str, str, str, str]] = []
    foot_roll_specs: list[dict[str, str]] = []
    ik_limb_specs: list[dict[str, Any]] = []
    fk_ik_blend_specs: list[tuple[str, str, str, str]] = []

    def _register_visual(bname: str, col_name: str, palette: str, wgt_key: str | None = None, scale: float = 1.0, scale_xyz=None, use_bone_size: bool = False):
        visual_specs.append((bname, col_name, palette, wgt_key, scale, scale_xyz, use_bone_size))

    def _bind_deform(ebones, deform_name: str, driver_eb, ctrl_name_for_snap: str | None = None):
        if not deform_name or deform_name not in ebones or deform_name in driven_deforms:
            return
        d_eb = ebones[deform_name]
        bname = _create_bind_bone(ebones, d_eb, driver_eb)
        bind_pairs.append((deform_name, bname))
        driven_deforms.add(deform_name)
        _register_visual(bname, "Mechanism", "THEME10", None, 1.0, None)
        if ctrl_name_for_snap:
            ctrl_to_deform.append({"ctrl": ctrl_name_for_snap, "deform": deform_name})

    bpy.ops.object.mode_set(mode="EDIT")
    ebones = arm_data.edit_bones
    v_z = Vector((0.0, 0.0, 1.0))
    v_ny = Vector((0.0, -1.0, 0.0))

    def _add_bone(
        name: str, head, tail, *, parent=None, roll_vec=None, col: str = "Mechanism", pal: str = "THEME10",
        wgt: str | None = None, scale: float = 1.0, use_bone_size: bool = False,
        lock: tuple[bool, bool, bool] | None = None, bind: str | None = None, snap: str | None = None,
        connect: bool = False,
    ):
        eb = _create_edit_bone(ebones, name, head, tail, parent=parent, roll_vec=roll_vec)
        if connect:
            eb.use_connect = True
        _register_visual(name, col, pal, wgt, scale, None, use_bone_size)
        if lock is not None:
            lock_specs.append((name, *lock))
        if bind is not None:
            _bind_deform(ebones, bind, eb, snap)
        return eb

    # Align roll so +X points along x_target -> IK pole_angle = 0.0 is mathematically exact (Z = X x Y).
    def _roll_for_x_along(head_pt, tail_pt, x_target, fallback=None):
        by = _safe_vec(tail_pt - head_pt, Vector((0.0, 0.0, -1.0)))
        return _safe_vec(x_target.cross(by), fallback or v_z)

    pelvis_h = ebones[b_pelvis].head.copy()
    head_h = ebones[b_head].head.copy() if b_head else (pelvis_h + Vector((0.0, 0.0, 0.85)))
    u = max(1.1, head_h.z + 0.25) / 2.35

    eb_root = _add_bone("CTRL_Root", Vector((0.0, 0.0, 0.0)), Vector((0.0, -0.55 * u, 0.0)), roll_vec=v_z, col="Main", pal="THEME09", wgt="root", scale=0.62 * u)
    eb_cog = _add_bone("CTRL_COG", pelvis_h, pelvis_h + Vector((0.0, 0.0, 0.28 * u)), parent=eb_root, roll_vec=v_ny, col="Main", pal="THEME09", wgt="cog", scale=0.42 * u, lock=(False, False, True))
    eb_pelvis = _add_bone("CTRL_Pelvis", pelvis_h, pelvis_h + Vector((0.0, 0.0, -0.18 * u)), parent=eb_cog, roll_vec=v_ny, col="Main", pal="THEME09", wgt="pelvis", scale=0.30 * u, lock=(False, False, True), bind=b_pelvis, snap="CTRL_Pelvis")

    prev_spine_eb = eb_cog
    for idx, sp_name in enumerate(b_spines):
        sp_h = ebones[sp_name].head.copy()
        if idx + 1 < len(b_spines):
            sp_t = ebones[b_spines[idx + 1]].head.copy()
        elif b_neck:
            sp_t = ebones[b_neck].head.copy()
        elif b_head:
            sp_t = ebones[b_head].head.copy()
        else:
            sp_t = sp_h + Vector((0.0, 0.0, 0.20 * u))
        is_chest = (idx == len(b_spines) - 1)
        cname = "CTRL_Chest" if is_chest else f"CTRL_Spine_{idx}"
        prev_spine_eb = _add_bone(
            cname, sp_h, sp_t, parent=prev_spine_eb, roll_vec=v_ny, col="Main", pal="THEME09",
            wgt="ring_base" if is_chest else "circle", scale=(0.44 if is_chest else 0.38) * u,
            lock=(True, False, True), bind=sp_name, snap=cname,
        )
    eb_chest = prev_spine_eb

    eb_neck = eb_chest
    if b_neck:
        nk_h = ebones[b_neck].head.copy()
        nk_t = ebones[b_head].head.copy() if b_head else (nk_h + Vector((0.0, 0.0, 0.16 * u)))
        eb_neck = _add_bone("CTRL_Neck", nk_h, nk_t, parent=eb_chest, roll_vec=v_ny, col="Main", pal="THEME09", wgt="circle", scale=0.19 * u, lock=(True, False, True), bind=b_neck, snap="CTRL_Neck")

    eb_head = eb_neck
    if b_head:
        hd_h = ebones[b_head].head.copy()
        hd_t = hd_h + Vector((0.0, 0.0, 0.28 * u))
        # Rest-matched child of CTRL_Neck avoids drift at rest even on sloped necks.
        _add_bone("MCH_Head_FollowTarget", hd_h, hd_t, parent=eb_neck, roll_vec=v_ny)
        eb_head_par = _add_bone("MCH_Head_Parent", hd_h, hd_t, parent=eb_root, roll_vec=v_ny)
        head_follow_bones = {"mch": "MCH_Head_Parent", "target": "MCH_Head_FollowTarget"}
        eb_head = _add_bone("CTRL_Head", hd_h, hd_t, parent=eb_head_par, roll_vec=v_ny, col="Main", pal="THEME09", wgt="head", scale=0.28 * u, lock=(True, False, True), bind=b_head, snap="CTRL_Head")

    if b_eye_l and b_eye_r and b_head:
        el_h, er_h = ebones[b_eye_l].head.copy(), ebones[b_eye_r].head.copy()
        tgt_dist = max(0.45, 0.55 * u)
        tgt_center = (el_h + er_h) * 0.5 + Vector((0.0, -tgt_dist, 0.0))
        eb_eye_par = _add_bone("MCH_Eyes_Parent", tgt_center, tgt_center + Vector((0.0, -0.10 * u, 0.0)), parent=eb_root, roll_vec=v_z)
        eb_eyes_tgt = _add_bone("CTRL_Eyes_Target", tgt_center, tgt_center + Vector((0.0, -0.09 * u, 0.0)), parent=eb_eye_par, roll_vec=v_z, col="Face & Eyes", pal="THEME06", wgt="eye_master", scale=0.11 * u, lock=(False, True, True))
        eye_sub_info = []
        for side, eb_def_name, epos, pal in (("L", b_eye_l, el_h, "THEME04"), ("R", b_eye_r, er_h, "THEME01")):
            sub_pos = epos + Vector((0.0, -tgt_dist, 0.0))
            _add_bone(f"CTRL_Eye_{side}", sub_pos, sub_pos + Vector((0.0, -0.05 * u, 0.0)), parent=eb_eyes_tgt, roll_vec=v_z, col="Face & Eyes", pal=pal, wgt="eye_sub", scale=0.055 * u, lock=(False, True, True))
            _add_bone(f"MCH_Eye_{side}", epos, epos + Vector((0.0, -0.08 * u, 0.0)), parent=eb_head, roll_vec=v_z, bind=eb_def_name)
            eye_sub_info.append((f"MCH_Eye_{side}", f"CTRL_Eye_{side}"))
        eye_setup = {"parent_mch": "MCH_Eyes_Parent", "head_ctrl": eb_head.name, "subs": eye_sub_info}

    if b_jaw and b_head:
        jw_h = ebones[b_jaw].head.copy()
        _add_bone("CTRL_Jaw", jw_h, jw_h + Vector((0.0, -0.10 * u, -0.05 * u)), parent=eb_head, roll_vec=v_z, col="Face & Eyes", pal="THEME06", wgt="circle", scale=0.09 * u, lock=(True, False, True), bind=b_jaw, snap="CTRL_Jaw")

    hand_mch_by_side: dict[str, Any] = {}
    lower_arm_mch_by_side: dict[str, Any] = {}
    upper_arm_mch_by_side: dict[str, Any] = {}

    for side in ("L", "R"):
        pal_side, sign = ("THEME04", 1.0) if side == "L" else ("THEME01", -1.0)
        b_clav = _find(f"clavicle_{side}", f"bip_collar_{side}")
        b_up = _find(f"arm_upper_{side}", f"bip_upperArm_{side}")
        b_lo = _find(f"arm_lower_{side}", f"bip_lowerArm_{side}")
        b_hd = _find(f"hand_{side}", f"bip_hand_{side}")
        if not (b_up and b_lo and b_hd):
            continue

        ik_prop, sp_prop = f"arm_ik_{side}", f"arm_ik_follow_{side}"
        _init_arm_prop(arm_obj, ik_prop, 1.0, 0.0, 1.0, f"1.0 = {side} Arm IK; 0.0 = {side} Arm FK")
        _init_arm_prop(arm_obj, sp_prop, 0.0, 0.0, 1.0, f"1.0 = {side} IK Hand follows Chest; 0.0 = World/Root")

        eb_clav = eb_chest
        if b_clav:
            eb_clav = _add_bone(
                f"CTRL_Clavicle_{side}", ebones[b_clav].head.copy(), ebones[b_up].head.copy(),
                parent=eb_chest, roll_vec=v_z, col="Arms IK", pal=pal_side, wgt="clavicle", scale=0.85,
                use_bone_size=True, lock=(True, False, True), bind=b_clav, snap=f"CTRL_Clavicle_{side}",
            )

        p_a, p_b, p_c = ebones[b_up].head.copy(), ebones[b_lo].head.copy(), ebones[b_hd].head.copy()
        b_mid0 = _find(f"finger_middle_0_{side}", f"finger_index_0_{side}")
        fb_hdir = _safe_vec(p_c - p_b, Vector((sign, 0.0, -0.3)))
        hand_dir = _safe_vec(ebones[b_mid0].head - p_c, fb_hdir) if b_mid0 else fb_hdir
        hand_len = max(0.10 * u, min(0.22 * u, (p_c - p_b).length * 0.40))
        p_d = p_c + hand_dir * hand_len

        bend = p_b - (p_a + p_c) * 0.5
        bend_dir = (bend if bend.length >= 0.015 else Vector((0.0, 1.0, 0.0))).normalized()
        limb_len = (p_b - p_a).length + (p_c - p_b).length
        r_up, r_lo, r_hd = _roll_for_x_along(p_a, p_b, bend_dir), _roll_for_x_along(p_b, p_c, bend_dir), _roll_for_x_along(p_c, p_d, bend_dir)

        eb_fk_u = _add_bone(f"CTRL_UpperArm_FK_{side}", p_a, p_b, parent=eb_clav, roll_vec=r_up, col="Arms FK", pal=pal_side, wgt="circle", scale=0.16 * u, lock=(True, False, True))
        eb_fk_l = _add_bone(f"CTRL_LowerArm_FK_{side}", p_b, p_c, parent=eb_fk_u, roll_vec=r_lo, col="Arms FK", pal=pal_side, wgt="circle", scale=0.14 * u, lock=(True, False, True))
        eb_fk_h = _add_bone(f"CTRL_Hand_FK_{side}", p_c, p_d, parent=eb_fk_l, roll_vec=r_hd, col="Arms FK", pal=pal_side, wgt="circle", scale=0.12 * u, lock=(True, False, True))

        eb_ik_u = _add_bone(f"MCH_UpperArm_IK_{side}", p_a, p_b, parent=eb_clav, roll_vec=r_up)
        eb_ik_l = _add_bone(f"MCH_LowerArm_IK_{side}", p_b, p_c, parent=eb_ik_u, roll_vec=r_lo, connect=True)
        eb_ik_sp = _add_bone(f"MCH_Hand_IK_Space_{side}", p_c, p_d, parent=eb_root, roll_vec=r_hd)
        arm_ik_space_bones.append((eb_ik_sp.name, eb_root.name, eb_chest.name, sp_prop))
        eb_ik_h = _add_bone(f"CTRL_Hand_IK_{side}", p_c, p_d, parent=eb_ik_sp, roll_vec=r_hd, col="Arms IK", pal="THEME03", wgt="cube", scale=0.15 * u, lock=(False, False, True))

        pole_pos = p_b + bend_dir * (limb_len * 0.45)
        eb_pole = _add_bone(f"CTRL_Elbow_Pole_{side}", pole_pos, pole_pos + Vector((0.0, 0.09 * u, 0.0)), parent=eb_root, roll_vec=v_z, col="Arms IK", pal="THEME03", wgt="pole", scale=0.09 * u, lock=(False, True, True))

        eb_mch_u = _add_bone(f"MCH_UpperArm_{side}", p_a, p_b, parent=eb_clav, roll_vec=r_up, bind=b_up, snap=eb_fk_u.name)
        eb_mch_l = _add_bone(f"MCH_LowerArm_{side}", p_b, p_c, parent=eb_mch_u, roll_vec=r_lo, bind=b_lo, snap=eb_fk_l.name)
        eb_mch_h = _add_bone(f"MCH_Hand_{side}", p_c, p_d, parent=eb_mch_l, roll_vec=r_hd, bind=b_hd, snap=eb_fk_h.name)

        hand_mch_by_side[side], lower_arm_mch_by_side[side], upper_arm_mch_by_side[side] = eb_mch_h, eb_mch_l, eb_mch_u
        ik_limb_specs.append({"ik_bone": eb_ik_l.name, "ik_target": eb_ik_h.name, "pole": eb_pole.name, "pole_angle": 0.0, "chain_count": 2})
        fk_ik_blend_specs.extend([(eb_mch_u.name, eb_fk_u.name, eb_ik_u.name, ik_prop), (eb_mch_l.name, eb_fk_l.name, eb_ik_l.name, ik_prop), (eb_mch_h.name, eb_fk_h.name, eb_ik_h.name, ik_prop)])
        limb_meta[f"arm_{side}"] = {
            "ik_prop": ik_prop, "space_prop": sp_prop,
            "fk": [eb_fk_u.name, eb_fk_l.name, eb_fk_h.name], "mch": [eb_mch_u.name, eb_mch_l.name, eb_mch_h.name],
            "ik_target": eb_ik_h.name, "pole": eb_pole.name,
        }

        finger_chains_found = 0
        b_idx0, b_pnk0 = _find(f"finger_index_0_{side}"), _find(f"finger_pinky_0_{side}")
        if b_idx0 and b_pnk0:
            across_palm = _safe_vec(ebones[b_pnk0].head - ebones[b_idx0].head, Vector((0.0, 1.0, 0.0)))
            palm_normal = _safe_vec(hand_dir.cross(across_palm), Vector((-sign, 0.0, 0.0)))
            if palm_normal.dot(Vector((-sign, 0.0, 0.0))) < 0.0:
                palm_normal = -palm_normal
        else:
            palm_normal = Vector((-sign, 0.0, 0.0))

        curl_pos = p_c + hand_dir * (hand_len * 0.55) - palm_normal * (0.09 * u)
        eb_curl = _add_bone(f"CTRL_Fingers_Curl_{side}", curl_pos, curl_pos + hand_dir * (0.11 * u), parent=eb_mch_h, roll_vec=palm_normal, col="Fingers", pal=pal_side, wgt="finger_curl", scale=1.0, use_bone_size=True, lock=(True, False, False))

        for fname in _FINGER_NAMES:
            segs = [(sfx, bn) for sfx in ("meta", "0", "1", "2") if (bn := _find(f"finger_{fname}_{sfx}_{side}"))]
            if not segs:
                continue
            finger_chains_found += 1
            prev_f_eb = eb_mch_h
            for s_idx, (sfx, bn) in enumerate(segs):
                fh = ebones[bn].head.copy()
                if s_idx + 1 < len(segs):
                    ft = ebones[segs[s_idx + 1][1]].head.copy()
                else:
                    prev_dir = _safe_vec(fh - ebones[segs[s_idx - 1][1]].head, hand_dir) if s_idx > 0 else hand_dir
                    ft = fh + prev_dir * (0.032 * u)
                curl_z = _safe_vec(palm_normal, Vector((-sign, 0.0, 0.0)))
                if fname == "thumb":
                    curl_z = _safe_vec(palm_normal + Vector((0.0, -0.65, 0.0)), palm_normal)
                fc_name = f"CTRL_Finger_{fname}_{sfx}_{side}"
                prev_f_eb = _add_bone(fc_name, fh, ft, parent=prev_f_eb, roll_vec=curl_z, col="Fingers Detail", pal=pal_side, wgt="circle", scale=0.025 * u, lock=(True, False, True), bind=bn, snap=fc_name)
                if sfx in ("0", "1", "2"):
                    w_curl = 0.45 if fname == "thumb" else (0.70 if sfx == "0" else (1.0 if sfx == "1" else 0.85))
                    finger_curl_links.append((fc_name, eb_curl.name, w_curl))

        if finger_chains_found == 0:
            ebones.remove(eb_curl)
            visual_specs[:] = [v for v in visual_specs if v[0] != f"CTRL_Fingers_Curl_{side}"]

    thigh_mch_by_side: dict[str, Any] = {}
    leg_fb = Vector((1.0, 0.0, 0.0))
    for side in ("L", "R"):
        pal_side = "THEME04" if side == "L" else "THEME01"
        b_th = _find(f"leg_upper_{side}", f"bip_hip_{side}")
        b_sh = _find(f"leg_lower_{side}", f"bip_knee_{side}")
        b_an = _find(f"ankle_{side}", f"foot_{side}", f"bip_foot_{side}")
        b_bl = _find(f"ball_{side}", f"toe_{side}", f"bip_toe_{side}")
        if not (b_th and b_sh and b_an):
            continue

        ik_prop = f"leg_ik_{side}"
        _init_arm_prop(arm_obj, ik_prop, 1.0, 0.0, 1.0, f"1.0 = {side} Leg IK; 0.0 = {side} Leg FK")

        p_a, p_b, p_c = ebones[b_th].head.copy(), ebones[b_sh].head.copy(), ebones[b_an].head.copy()
        p_ball = ebones[b_bl].head.copy() if b_bl else (p_c + Vector((0.0, -0.16 * u, -p_c.z + 0.04 * u)))
        foot_fwd = _safe_vec(Vector((p_ball.x - p_c.x, p_ball.y - p_c.y, 0.0)), v_ny)
        p_toe_tip = Vector((p_ball.x, p_ball.y, 0.0)) + foot_fwd * (0.10 * u)
        p_heel = Vector((p_c.x, p_c.y, 0.0)) - foot_fwd * (0.08 * u)

        bend = p_b - (p_a + p_c) * 0.5
        bend_dir = (bend if bend.length >= 0.015 else v_ny).normalized()
        leg_len = (p_b - p_a).length + (p_c - p_b).length
        r_th, r_sh, r_ft = _roll_for_x_along(p_a, p_b, bend_dir, leg_fb), _roll_for_x_along(p_b, p_c, bend_dir, leg_fb), v_z

        eb_fk_t = _add_bone(f"CTRL_Thigh_FK_{side}", p_a, p_b, parent=eb_pelvis, roll_vec=r_th, col="Legs FK", pal=pal_side, wgt="circle", scale=0.22 * u, lock=(True, False, True))
        eb_fk_s = _add_bone(f"CTRL_Shin_FK_{side}", p_b, p_c, parent=eb_fk_t, roll_vec=r_sh, col="Legs FK", pal=pal_side, wgt="circle", scale=0.18 * u, lock=(True, False, True))
        eb_fk_f = _add_bone(f"CTRL_Foot_FK_{side}", p_c, p_ball, parent=eb_fk_s, roll_vec=r_ft, col="Legs FK", pal=pal_side, wgt="circle", scale=0.14 * u, lock=(True, False, True))
        eb_fk_toe = _add_bone(f"CTRL_Toe_FK_{side}", p_ball, p_ball + foot_fwd * (0.10 * u), parent=eb_fk_f, roll_vec=r_ft, col="Legs FK", pal=pal_side, wgt="circle", scale=0.10 * u, lock=(True, False, True)) if b_bl else None

        foot_base = Vector((p_c.x, p_c.y, 0.0))
        foot_span = max(0.24 * u, (p_toe_tip - p_heel).length)
        eb_ik_foot = _add_bone(f"CTRL_Foot_IK_{side}", foot_base, foot_base + foot_fwd * foot_span, parent=eb_root, roll_vec=v_z, col="Legs IK", pal="THEME03", wgt="foot", scale=1.0, use_bone_size=True, lock=(False, False, True))
        roll_pos = p_heel - foot_fwd * (0.06 * u) + Vector((0.0, 0.0, 0.08 * u))
        eb_froll = _add_bone(f"CTRL_FootRoll_{side}", roll_pos, roll_pos + foot_fwd * (0.12 * u), parent=eb_ik_foot, roll_vec=v_z, col="Legs IK", pal="THEME03", wgt="foot_roll", scale=0.13 * u, lock=(True, False, True))

        eb_heel = _add_bone(f"MCH_Heel_Pivot_{side}", p_heel, p_heel + foot_fwd * (0.10 * u), parent=eb_ik_foot, roll_vec=v_z)
        eb_toetip = _add_bone(f"MCH_ToeTip_Pivot_{side}", p_toe_tip, p_toe_tip + foot_fwd * (0.08 * u), parent=eb_heel, roll_vec=v_z)
        eb_ball_piv = _add_bone(f"MCH_Ball_Pivot_{side}", p_ball, p_ball - foot_fwd * (0.10 * u), parent=eb_toetip, roll_vec=v_z)
        eb_ank_tgt = _add_bone(f"MCH_Ankle_IK_Target_{side}", p_c, p_ball, parent=eb_ball_piv, roll_vec=r_ft)
        eb_ik_toe = _add_bone(f"CTRL_Toe_IK_{side}", p_ball, p_ball + foot_fwd * (0.10 * u), parent=eb_toetip, roll_vec=r_ft, col="Legs IK", pal="THEME03", wgt="circle", scale=0.085 * u, lock=(True, False, True)) if b_bl else None
        foot_roll_specs.append({"ctrl": eb_froll.name, "heel": eb_heel.name, "toetip": eb_toetip.name, "ball": eb_ball_piv.name})

        eb_ik_t = _add_bone(f"MCH_Thigh_IK_{side}", p_a, p_b, parent=eb_pelvis, roll_vec=r_th)
        eb_ik_s = _add_bone(f"MCH_Shin_IK_{side}", p_b, p_c, parent=eb_ik_t, roll_vec=r_sh, connect=True)
        pole_pos = p_b + bend_dir * (leg_len * 0.55)
        eb_pole = _add_bone(f"CTRL_Knee_Pole_{side}", pole_pos, pole_pos + Vector((0.0, -0.10 * u, 0.0)), parent=eb_root, roll_vec=v_z, col="Legs IK", pal="THEME03", wgt="pole", scale=0.11 * u, lock=(False, True, True))

        eb_mch_t = _add_bone(f"MCH_Thigh_{side}", p_a, p_b, parent=eb_pelvis, roll_vec=r_th, bind=b_th, snap=eb_fk_t.name)
        eb_mch_s = _add_bone(f"MCH_Shin_{side}", p_b, p_c, parent=eb_mch_t, roll_vec=r_sh, bind=b_sh, snap=eb_fk_s.name)
        eb_mch_f = _add_bone(f"MCH_Foot_{side}", p_c, p_ball, parent=eb_mch_s, roll_vec=r_ft, bind=b_an, snap=eb_fk_f.name)
        eb_mch_toe = _add_bone(f"MCH_Toe_{side}", p_ball, p_ball + foot_fwd * (0.10 * u), parent=eb_mch_f, roll_vec=r_ft, bind=b_bl, snap=eb_fk_toe.name) if (b_bl and eb_fk_toe) else None

        thigh_mch_by_side[side] = eb_mch_t
        ik_limb_specs.append({"ik_bone": eb_ik_s.name, "ik_target": eb_ank_tgt.name, "pole": eb_pole.name, "pole_angle": 0.0, "chain_count": 2})
        fk_ik_blend_specs.extend([(eb_mch_t.name, eb_fk_t.name, eb_ik_t.name, ik_prop), (eb_mch_s.name, eb_fk_s.name, eb_ik_s.name, ik_prop), (eb_mch_f.name, eb_fk_f.name, eb_ank_tgt.name, ik_prop)])
        if eb_mch_toe and eb_fk_toe and eb_ik_toe:
            fk_ik_blend_specs.append((eb_mch_toe.name, eb_fk_toe.name, eb_ik_toe.name, ik_prop))
        limb_meta[f"leg_{side}"] = {
            "ik_prop": ik_prop,
            "fk": [eb_fk_t.name, eb_fk_s.name, eb_fk_f.name] + ([eb_fk_toe.name] if eb_fk_toe else []),
            "mch": [eb_mch_t.name, eb_mch_s.name, eb_mch_f.name] + ([eb_mch_toe.name] if eb_mch_toe else []),
            "ik_target": eb_ik_foot.name, "ik_toe": eb_ik_toe.name if eb_ik_toe else "",
            "foot_roll": eb_froll.name, "pole": eb_pole.name,
        }

    for oname in orig_names:
        if oname in driven_deforms or "_twist" not in oname.casefold():
            continue
        low = oname.casefold()
        side = "L" if low.endswith("_l_twist") or "_l_twist" in low else ("R" if "_r_twist" in low else "")
        base_mch = None
        child_mch = None
        weight = 0.50
        if "arm_lower" in low and side in lower_arm_mch_by_side:
            base_mch = lower_arm_mch_by_side[side]
            child_mch = hand_mch_by_side.get(side)
            weight = 0.55 if "twist1" in low else 0.35
        elif "arm_upper" in low and side in upper_arm_mch_by_side:
            base_mch = upper_arm_mch_by_side[side]
            weight = 0.0
        elif "leg_upper" in low and side in thigh_mch_by_side:
            base_mch = thigh_mch_by_side[side]
            weight = 0.0
        elif "neck" in low and b_neck:
            base_mch = eb_neck
            child_mch = eb_head
            weight = 0.50
        if base_mch is not None:
            tw_eb = ebones[oname]
            mch_tw = _create_edit_bone(
                ebones, f"MCH_TWIST_{oname}",
                tw_eb.head.copy(), tw_eb.tail.copy(),
                parent=base_mch,
            )
            mch_tw.roll = tw_eb.roll
            _register_visual(mch_tw.name, "Mechanism", "THEME10", None, 1.0, None)
            _bind_deform(ebones, oname, mch_tw, None)
            if child_mch is not None and weight > 0.01:
                twist_specs.append((mch_tw.name, base_mch.name, child_mch.name, weight))

    deform_to_driver: dict[str, Any] = {}
    for dname, bname in bind_pairs:
        if bname in ebones and ebones[bname].parent is not None:
            deform_to_driver[dname] = ebones[bname].parent

    def _depth(bname: str) -> int:
        d = 0
        cur = ebones.get(bname)
        while cur is not None and cur.parent is not None and d < 64:
            cur = cur.parent
            d += 1
        return d

    remaining = [n for n in orig_names if n not in driven_deforms and not _IGNORE_RE.search(n)]
    remaining.sort(key=_depth)

    weapon_count = 0
    cloth_count = 0
    face_extra_count = 0

    for oname in remaining:
        eb_orig = ebones.get(oname)
        if eb_orig is None:
            continue
        low = oname.casefold()
        is_weapon = bool(_WEAPON_PROP_RE.search(low))
        is_face = bool(_FACE_RE.search(low)) and not is_weapon
        is_cloth = bool(_CLOTH_SECONDARY_RE.search(low)) and not is_weapon and not is_face

        par_orig_name = eb_orig.parent.name if eb_orig.parent is not None else None
        if not (is_weapon or is_face or is_cloth):
            if par_orig_name and par_orig_name in deform_to_driver:
                pdrv_name = deform_to_driver[par_orig_name].name
                if pdrv_name.startswith("CTRL_Prop_"):
                    is_weapon = True
                elif pdrv_name.startswith("CTRL_Sec_"):
                    is_cloth = True
                elif pdrv_name.startswith("CTRL_Face_"):
                    is_face = True
            if not (is_weapon or is_face or is_cloth):
                continue

        par_driver = eb_root
        cur_p = eb_orig.parent
        while cur_p is not None:
            if cur_p.name in deform_to_driver:
                par_driver = deform_to_driver[cur_p.name]
                break
            cur_p = cur_p.parent

        kids = [c for c in eb_orig.children if c.name in orig_set and not _IGNORE_RE.search(c.name)]
        head_pt = eb_orig.head.copy()
        if kids:
            avg_k = sum((k.head for k in kids), Vector((0.0, 0.0, 0.0))) / len(kids)
            if (avg_k - head_pt).length >= 0.015:
                tail_pt = avg_k
            else:
                tail_pt = head_pt + Vector((0.0, -0.07 * u, 0.0))
        else:
            fallback_len = 0.14 * u if is_weapon else (0.05 * u if is_face else 0.09 * u)
            if eb_orig.parent is not None and (head_pt - eb_orig.parent.head).length >= 0.015:
                tail_pt = head_pt + (head_pt - eb_orig.parent.head).normalized() * fallback_len
            else:
                tail_pt = head_pt + Vector((0.0, -fallback_len, 0.0))

        if is_weapon:
            is_sub_prop = par_driver.name.startswith("CTRL_Prop_")
            cname = f"CTRL_Prop_{oname}"
            if is_sub_prop:
                col_n, pal, wgt, sc = "Cloth & Hair", "THEME02", "pin", 0.08 * u
                cloth_count += 1
            else:
                col_n, pal, wgt, sc = "Weapons & Props", "THEME02", "prop", 0.13 * u
                weapon_count += 1
        elif is_face:
            cname = f"CTRL_Face_{oname}"
            col_n, pal, wgt, sc = "Face Detail", "THEME06", "circle", 0.035 * u
            face_extra_count += 1
        else:
            cname = f"CTRL_Sec_{oname}"
            col_n, pal, wgt, sc = "Cloth & Hair", "THEME07", "pin", 0.09 * u
            cloth_count += 1

        if cname in ebones:
            continue
        deform_to_driver[oname] = _add_bone(
            cname, head_pt, tail_pt, parent=par_driver, col=col_n, pal=pal, wgt=wgt, scale=sc,
            lock=(not is_weapon, False, True), bind=oname, snap=cname,
        )

    bpy.ops.object.mode_set(mode="POSE")
    pbones = arm_obj.pose.bones

    for oname in orig_names:
        b = arm_data.bones.get(oname)
        if b is not None:
            _assign_bone_collection(arm_data, b, "Deform (Source 2)", cols)
            _set_bone_palette(b, pbones.get(oname), "THEME10")

    # Apply Bone Collections, Theme Colors, Custom Wireframe Shapes & Transform Locks
    for bname, col_n, pal, wgt_key, sc, sc_xyz, use_bsz in visual_specs:
        pb = pbones.get(bname)
        if pb is None:
            continue
        pb.rotation_mode = "XYZ" if bname.startswith(("CTRL_FootRoll_", "CTRL_Fingers_Curl_", "CTRL_Finger_")) else "QUATERNION"
        _setup_bone_visual(
            arm_data, pb, col_n, cols, pal,
            widget=widgets.get(wgt_key) if wgt_key else None,
            scale=sc, scale_xyz=sc_xyz, use_bone_size=use_bsz,
        )
    for bname, lk_l, lk_r, lk_s in lock_specs:
        pb = pbones.get(bname)
        if pb is not None:
            _lock_pose_bone(pb, loc=lk_l, rot=lk_r, scale=lk_s)

    def _add_constraint(pb, kind: str, subtarget: str | None = None, **props):
        c = pb.constraints.new(kind)
        if subtarget is not None:
            c.target = arm_obj
            c.subtarget = subtarget
        for k, v in props.items():
            setattr(c, k, v)
        return c

    if head_follow_bones:
        hp = pbones.get(head_follow_bones["mch"])
        if hp is not None:
            _add_constraint(hp, "COPY_LOCATION", head_follow_bones["target"])
            c_rot = _add_constraint(hp, "COPY_ROTATION", head_follow_bones["target"])
            _add_prop_driver(c_rot, "influence", arm_obj, "head_follow")

    if eye_setup:
        ep = pbones.get(eye_setup["parent_mch"])
        if ep is not None:
            c_ch = _add_constraint(
                ep, "CHILD_OF", eye_setup["head_ctrl"],
                inverse_matrix=arm_data.bones[eye_setup["head_ctrl"]].matrix_local.inverted(),
            )
            _add_prop_driver(c_ch, "influence", arm_obj, "eye_follow_head")
        for mch_eye_n, sub_tgt_n in eye_setup.get("subs") or []:
            me = pbones.get(mch_eye_n)
            if me is None:
                continue
            _add_constraint(me, "DAMPED_TRACK", sub_tgt_n, track_axis="TRACK_Y")
            _add_constraint(
                me, "LIMIT_ROTATION", owner_space="LOCAL",
                use_limit_x=True, min_x=math.radians(-28.0), max_x=math.radians(28.0),
                use_limit_z=True, min_z=math.radians(-38.0), max_z=math.radians(38.0),
                use_limit_y=True, min_y=0.0, max_y=0.0,
            )

    for mch_sp, _root_b, chest_b, sp_prop in arm_ik_space_bones:
        pb_sp = pbones.get(mch_sp)
        if pb_sp is not None:
            c_ch = _add_constraint(
                pb_sp, "CHILD_OF", chest_b,
                inverse_matrix=arm_data.bones[chest_b].matrix_local.inverted(),
            )
            _add_prop_driver(c_ch, "influence", arm_obj, sp_prop)

    for fr in foot_roll_specs:
        c_name = fr["ctrl"]
        for key, invert_x, max_deg in (("heel", True, 60.0), ("ball", False, 45.0)):
            pb_p = pbones.get(fr[key])
            if pb_p is not None:
                _add_constraint(
                    pb_p, "COPY_ROTATION", c_name, use_x=True, use_y=False, use_z=False,
                    invert_x=invert_x, target_space="LOCAL", owner_space="LOCAL",
                )
                _add_constraint(
                    pb_p, "LIMIT_ROTATION", owner_space="LOCAL",
                    use_limit_x=True, min_x=0.0, max_x=math.radians(max_deg),
                )
        pb_t = pbones.get(fr["toetip"])
        if pb_t is not None:
            _add_constraint(
                pb_t, "TRANSFORM", c_name, target_space="LOCAL", owner_space="LOCAL",
                map_from="ROTATION", map_to="ROTATION",
                from_min_x_rot=math.radians(40.0), from_max_x_rot=math.radians(90.0),
                to_min_x_rot=0.0, to_max_x_rot=math.radians(-50.0),
            )

    for spec in ik_limb_specs:
        pb_ik = pbones.get(spec["ik_bone"])
        if pb_ik is not None:
            _add_constraint(
                pb_ik, "IK", spec["ik_target"], pole_target=arm_obj,
                pole_subtarget=spec["pole"], pole_angle=float(spec["pole_angle"]),
                chain_count=int(spec["chain_count"]),
            )

    for mch_n, fk_n, ik_n, ik_prop in fk_ik_blend_specs:
        pb_m = pbones.get(mch_n)
        if pb_m is not None:
            _add_constraint(pb_m, "COPY_TRANSFORMS", fk_n, name="Dolly_FK", influence=1.0)
            c_ik = _add_constraint(pb_m, "COPY_TRANSFORMS", ik_n, name="Dolly_IK")
            _add_prop_driver(c_ik, "influence", arm_obj, ik_prop)

    for f_ctrl, curl_ctrl, w_curl in finger_curl_links:
        pb_f = pbones.get(f_ctrl)
        if pb_f is not None:
            _add_constraint(
                pb_f, "COPY_ROTATION", curl_ctrl, name="Dolly_MasterCurl",
                use_x=True, use_y=False, use_z=False, mix_mode="ADD",
                target_space="LOCAL", owner_space="LOCAL", influence=float(w_curl),
            )

    for tw_mch, _base_mch, child_mch, tw_w in twist_specs:
        pb_tw = pbones.get(tw_mch)
        if pb_tw is not None:
            _add_constraint(
                pb_tw, "COPY_ROTATION", child_mch, name="Dolly_Twist",
                use_x=False, use_y=True, use_z=False,
                target_space="LOCAL", owner_space="LOCAL", influence=float(tw_w),
            )

    for dname, bname in bind_pairs:
        pb_d = pbones.get(dname)
        if pb_d is not None:
            c_ct = _add_constraint(
                pb_d, "COPY_TRANSFORMS", bname, name="Dolly_ControlRig",
                mix_mode="REPLACE", target_space="WORLD", owner_space="WORLD",
            )
            _add_prop_driver(c_ct, "influence", arm_obj, "dolly_rig_influence")

    for c in list(arm_data.collections):
        if c.name not in cols and len(c.bones) == 0:
            try:
                arm_data.collections.remove(c)
            except Exception:
                pass

    meta = {
        "hero_name": hero_name,
        "limbs": limb_meta,
        "ctrl_to_deform": ctrl_to_deform,
        "has_eyes": bool(eye_setup),
        "has_jaw": bool(b_jaw),
        "weapons": weapon_count,
        "cloth_chains": cloth_count,
    }
    arm_obj["dolly_rig_version"] = 1
    arm_obj["dolly_rig_meta"] = json.dumps(meta, separators=(",", ":"))

    bpy.ops.object.mode_set(mode="OBJECT")
    arm_obj.select_set(False)
    for o in prev_selected:
        try:
            o.select_set(True)
        except Exception:
            pass
    if prev_active is not None:
        try:
            view_layer.objects.active = prev_active
        except Exception:
            pass

    embed_rig_ui_script(scene)

    ctrl_count = sum(1 for b in arm_data.bones if b.name.startswith("CTRL_"))
    return {
        "rigged": True,
        "hero_name": hero_name,
        "source_bones": len(orig_names),
        "controls": ctrl_count,
        "driven_deforms": len(driven_deforms),
        "limbs": sorted(limb_meta.keys()),
        "has_eyes": bool(eye_setup),
        "has_jaw": bool(b_jaw),
        "weapons": weapon_count,
        "cloth_chains": cloth_count,
        "face_extra": face_extra_count,
    }
