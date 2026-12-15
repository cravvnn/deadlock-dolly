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

# ---------------------------------------------------------------------------
# Bone classification patterns (100% clean-room Source 2 skeleton conventions)
# ---------------------------------------------------------------------------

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


# ---------------------------------------------------------------------------
# Procedural clean wireframe custom widget library (stored in hidden collection)
# ---------------------------------------------------------------------------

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


def _build_widgets(scene) -> dict[str, Any]:
    """Create sleek, minimal wireframe custom bone shapes once per .blend file."""
    col = _ensure_widget_collection(scene)
    w: dict[str, Any] = {}

    # 1. Master Root: double ring + crisp forward compass arrow (+Y along bone = world -Y forward)
    v_root, e_root = _circle_verts(1.0, 32, "XY", 0.0)
    n0 = len(v_root)
    # Forward chevron pointing along +Y (bone axis)
    v_root.extend([
        (0.0, 1.38, 0.0), (-0.28, 1.05, 0.0), (0.28, 1.05, 0.0),
        (-1.12, 0.0, 0.0), (-0.95, 0.0, 0.0),
        (0.95, 0.0, 0.0), (1.12, 0.0, 0.0),
        (0.0, -0.95, 0.0), (0.0, -1.12, 0.0),
    ])
    e_root.extend([
        (n0 + 1, n0), (n0, n0 + 2),
        (n0 + 3, n0 + 4), (n0 + 5, n0 + 6), (n0 + 7, n0 + 8),
    ])
    w["root"] = _make_wire_widget(col, "WGT_Dolly_Root", v_root, e_root)

    # 2. COG: chamfered octagonal ring around hips with front pointer
    v_cog = []
    e_cog = []
    for i in range(8):
        a = (2.0 * math.pi * i) / 8.0 + math.pi / 8.0
        r = 1.05 if i in (1, 2, 5, 6) else 0.92
        v_cog.append((math.cos(a) * r, 0.0, math.sin(a) * r))
        e_cog.append((i, (i + 1) % 8))
    w["cog"] = _make_wire_widget(col, "WGT_Dolly_COG", v_cog, e_cog)

    # 3. Pelvis: sleek diamond saddle
    v_pel = [
        (0.0, 0.0, 0.85), (0.85, 0.0, 0.0), (0.0, 0.0, -0.85), (-0.85, 0.0, 0.0),
        (0.0, 0.25, 0.55), (0.55, 0.25, 0.0), (0.0, 0.25, -0.55), (-0.55, 0.25, 0.0),
    ]
    e_pel = [(0, 1), (1, 2), (2, 3), (3, 0), (4, 5), (5, 6), (6, 7), (7, 4), (0, 4), (1, 5), (2, 6), (3, 7)]
    w["pelvis"] = _make_wire_widget(col, "WGT_Dolly_Pelvis", v_pel, e_pel)

    # 4. Circle (Spine, Chest, Neck, FK limbs, fingers)
    vc, ec = _circle_verts(0.65, 24, "XZ", 0.5)
    w["circle"] = _make_wire_widget(col, "WGT_Dolly_Circle", vc, ec)

    # 4b. Ring at bone base (Head/Neck/Chest)
    vcb, ecb = _circle_verts(0.82, 24, "XZ", 0.15)
    w["ring_base"] = _make_wire_widget(col, "WGT_Dolly_RingBase", vcb, ecb)

    # 5. Head halo + front visor tick
    vh, eh = _circle_verts(0.85, 24, "XZ", 0.65)
    nh = len(vh)
    vh.extend([(0.0, 0.65, -1.10), (-0.20, 0.65, -0.82), (0.20, 0.65, -0.82)])
    eh.extend([(nh + 1, nh), (nh, nh + 2)])
    w["head"] = _make_wire_widget(col, "WGT_Dolly_Head", vh, eh)

    # 6. Clavicle shoulder arc
    v_cl = [
        (0.0, 0.15, 0.25), (0.0, 0.50, 0.42), (0.0, 0.90, 0.30),
        (0.0, 0.90, -0.15), (0.0, 0.50, -0.10), (0.0, 0.15, 0.0),
    ]
    e_cl = [(0, 1), (1, 2), (2, 3), (3, 4), (4, 5), (5, 0)]
    w["clavicle"] = _make_wire_widget(col, "WGT_Dolly_Clavicle", v_cl, e_cl)

    # 7. IK Hand Box (clean wireframe cube around wrist/hand)
    s = 0.58
    v_box = [
        (-s, 0.0, -s), (s, 0.0, -s), (s, 0.0, s), (-s, 0.0, s),
        (-s, 1.0, -s), (s, 1.0, -s), (s, 1.0, s), (-s, 1.0, s),
    ]
    e_box = [
        (0, 1), (1, 2), (2, 3), (3, 0),
        (4, 5), (5, 6), (6, 7), (7, 4),
        (0, 4), (1, 5), (2, 6), (3, 7),
    ]
    w["cube"] = _make_wire_widget(col, "WGT_Dolly_Cube", v_box, e_box)

    # 8. IK Foot Sole (flat rounded sole aligned along +Y forward, Z=0 floor)
    v_ft = [
        (-0.34, -0.25, 0.0), (0.34, -0.25, 0.0),
        (0.42, 0.35, 0.0), (0.44, 0.90, 0.0),
        (0.28, 1.18, 0.0), (-0.28, 1.18, 0.0),
        (-0.44, 0.90, 0.0), (-0.42, 0.35, 0.0),
        (-0.34, -0.25, 0.14), (0.34, -0.25, 0.14),
        (0.28, 1.18, 0.14), (-0.28, 1.18, 0.14),
    ]
    e_ft = [
        (0, 1), (1, 2), (2, 3), (3, 4), (4, 5), (5, 6), (6, 7), (7, 0),
        (0, 8), (1, 9), (8, 9), (4, 10), (5, 11), (10, 11),
    ]
    w["foot"] = _make_wire_widget(col, "WGT_Dolly_Foot", v_ft, e_ft)

    # 9. Foot Roll Dial (curved rocker behind heel)
    v_fr = [
        (-0.55, 0.0, 0.0), (-0.35, 0.35, 0.20), (0.0, 0.50, 0.28),
        (0.35, 0.35, 0.20), (0.55, 0.0, 0.0),
        (0.35, -0.25, -0.10), (-0.35, -0.25, -0.10),
    ]
    e_fr = [(0, 1), (1, 2), (2, 3), (3, 4), (4, 5), (5, 6), (6, 0)]
    w["foot_roll"] = _make_wire_widget(col, "WGT_Dolly_FootRoll", v_fr, e_fr)

    # 10. Pole Target 3D Octahedron Diamond
    d = 0.65
    v_p = [(0, d, 0), (0, -d, 0), (d, 0, 0), (-d, 0, 0), (0, 0, d), (0, 0, -d)]
    e_p = [
        (0, 2), (0, 3), (0, 4), (0, 5),
        (1, 2), (1, 3), (1, 4), (1, 5),
        (2, 4), (4, 3), (3, 5), (5, 2),
    ]
    w["pole"] = _make_wire_widget(col, "WGT_Dolly_Pole", v_p, e_p)

    # 11. Eye Master Goggle Frame
    v_em = [
        (-1.25, 0.0, -0.45), (1.25, 0.0, -0.45), (1.40, 0.0, 0.0),
        (1.25, 0.0, 0.45), (-1.25, 0.0, 0.45), (-1.40, 0.0, 0.0),
    ]
    e_em = [(0, 1), (1, 2), (2, 3), (3, 4), (4, 5), (5, 0)]
    w["eye_master"] = _make_wire_widget(col, "WGT_Dolly_EyeMaster", v_em, e_em)

    # 12. Eye Sub-Target Reticle
    ve, ee = _circle_verts(0.45, 16, "XZ", 0.0)
    ne = len(ve)
    ve.extend([(-0.60, 0.0, 0.0), (-0.30, 0.0, 0.0), (0.30, 0.0, 0.0), (0.60, 0.0, 0.0)])
    ee.extend([(ne, ne + 1), (ne + 2, ne + 3)])
    w["eye_sub"] = _make_wire_widget(col, "WGT_Dolly_EyeSub", ve, ee)

    # 13. Master Finger Curl Bar (sleek rounded paddle)
    v_fc = [
        (-0.22, 0.0, -0.10), (0.22, 0.0, -0.10), (0.22, 1.0, -0.10), (-0.22, 1.0, -0.10),
        (-0.22, 0.0, 0.10), (0.22, 0.0, 0.10), (0.22, 1.0, 0.10), (-0.22, 1.0, 0.10),
    ]
    e_fc = [
        (0, 1), (1, 2), (2, 3), (3, 0),
        (4, 5), (5, 6), (6, 7), (7, 4),
        (0, 4), (1, 5), (2, 6), (3, 7),
    ]
    w["finger_curl"] = _make_wire_widget(col, "WGT_Dolly_FingerCurl", v_fc, e_fc)

    # 14. Secondary Pin (Cloth / Hair / Wings / Tail)
    v_pin = [
        (0.0, 0.0, 0.0), (0.0, 0.72, 0.0),
        (0.18, 0.85, 0.0), (-0.18, 0.85, 0.0), (0.0, 0.85, 0.18), (0.0, 0.85, -0.18),
        (0.0, 1.02, 0.0),
    ]
    e_pin = [
        (0, 1), (1, 2), (1, 3), (1, 4), (1, 5),
        (2, 6), (3, 6), (4, 6), (5, 6), (2, 4), (4, 3), (3, 5), (5, 2),
    ]
    w["pin"] = _make_wire_widget(col, "WGT_Dolly_Pin", v_pin, e_pin)

    # 15. Prop / Weapon Bracket
    sp = 0.75
    v_pr = [
        (-sp, 0.0, 0.0), (sp, 0.0, 0.0), (0.0, 0.0, -sp), (0.0, 0.0, sp),
        (0.0, 0.0, 0.0), (0.0, 1.0, 0.0),
        (-sp * 0.6, 0.5, -sp * 0.6), (sp * 0.6, 0.5, -sp * 0.6),
        (sp * 0.6, 0.5, sp * 0.6), (-sp * 0.6, 0.5, sp * 0.6),
    ]
    e_pr = [(0, 1), (2, 3), (4, 5), (6, 7), (7, 8), (8, 9), (9, 6)]
    w["prop"] = _make_wire_widget(col, "WGT_Dolly_Prop", v_pr, e_pr)

    return w


# ---------------------------------------------------------------------------
# Blender 5.3 Bone Collection & Color Helpers
# ---------------------------------------------------------------------------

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
    """Create clean Blender 4.2+/5.3 Bone Collections on the armature."""
    cols: dict[str, Any] = {}
    if not hasattr(arm_data, "collections"):
        return cols
    # Clear default unnamed collection after moving bones later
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
    # Remove from any existing collections first so every bone lives in exactly one clean layer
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
    """Apply Blender 4.2+/5.3 native Bone Color palette cleanly on both Bone and PoseBone."""
    for target in (bone, pbone):
        if target is not None and hasattr(target, "color") and target.color is not None:
            try:
                target.color.palette = palette
            except Exception:
                pass


def _add_prop_driver(target_struct, prop_path: str, arm_obj, prop_name: str, expr: str = "v") -> None:
    """Attach a driver reading a custom property on the armature Object."""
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


# ---------------------------------------------------------------------------
# Embedded Self-Registering Blender 5.3 N-Panel UI (`Dolly Rig`)
# ---------------------------------------------------------------------------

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


def _set_pbone_world_matrix(arm, pb, world_mat):
    """Set a PoseBone's matrix cleanly in armature space (preserves rotation mode)."""
    local_mat = arm.matrix_world.inverted() @ world_mat
    pb.matrix = local_mat


def _snap_limb_ik_to_fk(arm, meta, limb_key: str):
    info = (meta.get("limbs") or {}).get(limb_key)
    if not info:
        return False
    pbs = arm.pose.bones
    fk_u = pbs.get(info["fk"][0])
    fk_l = pbs.get(info["fk"][1])
    fk_e = pbs.get(info["fk"][2])
    ik_tgt = pbs.get(info["ik_target"])
    pole = pbs.get(info["pole"])
    if not (fk_u and fk_l and fk_e and ik_tgt):
        return False
    mw = arm.matrix_world
    # 1. Reset Foot Roll first if leg
    if info.get("foot_roll") and info["foot_roll"] in pbs:
        fr = pbs[info["foot_roll"]]
        fr.rotation_euler = (0.0, 0.0, 0.0)
        fr.rotation_quaternion = (1.0, 0.0, 0.0, 0.0)
    # 2. Snap IK effector to FK hand/foot rest-aligned world matrix
    # Compute delta between FK end and IK target rest matrices so orientation matches 1:1
    eb_fk = arm.data.bones[fk_e.name]
    eb_ik = arm.data.bones[ik_tgt.name]
    rest_delta = eb_fk.matrix_local.inverted() @ eb_ik.matrix_local
    ik_tgt.matrix = fk_e.matrix @ rest_delta
    if info.get("ik_toe") and len(info["fk"]) >= 4 and info["fk"][3] in pbs and info["ik_toe"] in pbs:
        fk_t = pbs[info["fk"][3]]
        ik_t = pbs[info["ik_toe"]]
        eb_ft = arm.data.bones[fk_t.name]
        eb_it = arm.data.bones[ik_t.name]
        ik_t.matrix = fk_t.matrix @ (eb_ft.matrix_local.inverted() @ eb_it.matrix_local)
    # 3. Snap Pole Target along true FK bend plane (zero elbow/knee pop!)
    if pole is not None:
        a = mw @ fk_u.head
        b = mw @ fk_l.head
        c = mw @ fk_e.head
        mid = (a + c) * 0.5
        bend = b - mid
        limb_len = (b - a).length + (c - b).length
        if bend.length < 1e-3:
            # Straight limb fallback: use FK upper bone's local +X axis (aligned to bend direction!)
            bend = (mw.to_3x3() @ fk_u.matrix.to_3x3() @ Vector((1.0, 0.0, 0.0)))
        bend_dir = bend.normalized()
        pole_dist = limb_len * (0.55 if limb_key.startswith("leg_") else 0.45)
        pole_world = b + bend_dir * pole_dist
        pm = pole.matrix.copy()
        pm.translation = mw.inverted() @ pole_world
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
        eb_m = arm.data.bones[mch_pb.name]
        eb_f = arm.data.bones[fk_pb.name]
        fk_pb.matrix = mch_pb.matrix @ (eb_m.matrix_local.inverted() @ eb_f.matrix_local)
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

        # Snap spine, head, clavicles, FK limbs, fingers, weapons, secondary chains in hierarchy order
        for item in bind_map:
            cname = item["ctrl"]
            dname = item["deform"]
            if cname not in pbs or dname not in deform_mats:
                continue
            c_pb = pbs[cname]
            eb_c = arm.data.bones[cname]
            eb_d = arm.data.bones[dname]
            c_pb.matrix = deform_mats[dname] @ (eb_d.matrix_local.inverted() @ eb_c.matrix_local)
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

        # Quick Hand Grip (Fist) & Foot Roll Sliders (directly synced to viewport widgets!)
        pbs = arm.pose.bones
        has_grip = ("CTRL_Fingers_Curl_L" in pbs) or ("CTRL_Fingers_Curl_R" in pbs)
        has_froll = ("CTRL_FootRoll_L" in pbs) or ("CTRL_FootRoll_R" in pbs)
        if has_grip or has_froll:
            qbox = layout.box()
            qbox.label(text="Hands & Feet", icon="VIEW_PAN")
            if has_grip:
                gr = qbox.row(align=True)
                if "CTRL_Fingers_Curl_L" in pbs:
                    gr.prop(pbs["CTRL_Fingers_Curl_L"], "rotation_euler", index=0, text="Grip L")
                if "CTRL_Fingers_Curl_R" in pbs:
                    gr.prop(pbs["CTRL_Fingers_Curl_R"], "rotation_euler", index=0, text="Grip R")
            if has_froll:
                fr = qbox.row(align=True)
                if "CTRL_FootRoll_L" in pbs:
                    fr.prop(pbs["CTRL_FootRoll_L"], "rotation_euler", index=0, text="Roll L")
                if "CTRL_FootRoll_R" in pbs:
                    fr.prop(pbs["CTRL_FootRoll_R"], "rotation_euler", index=0, text="Roll R")

        # Head & Eyes Follow
        if "head_follow" in arm or "eye_follow_head" in arm:
            fbox = layout.box()
            fbox.label(text="Head & Eyes", icon="HIDE_OFF")
            if "head_follow" in arm:
                fbox.prop(arm, '["head_follow"]', text="Head Follow Neck", slider=True)
            if "eye_follow_head" in arm:
                fbox.prop(arm, '["eye_follow_head"]', text="Eyes Follow Head", slider=True)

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
    """Embed and register the clean-room ``Dolly Rig`` N-panel inside the .blend file."""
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


# ---------------------------------------------------------------------------
# Core Clean-Room Auto-Rigger
# ---------------------------------------------------------------------------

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
    """Create a zero-drift ``MCH_BIND_<deform>`` bone with identical Edit-mode matrix to ``deform_eb``."""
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
    """Upgrade a Source 2 glTF hero armature into a clean, artist-friendly Blender 5.3 control rig.

    Returns a summary dict with counts of generated controls, limbs, fingers, eyes, and chains.
    """
    import bpy
    from mathutils import Vector

    if arm_obj is None or arm_obj.type != "ARMATURE" or not arm_obj.data:
        return {"rigged": False}

    arm_data = arm_obj.data
    if arm_obj.get("dolly_rig_version"):
        return {"rigged": True, "already_rigged": True}

    # Ensure clean object selection & active armature for Edit Mode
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

    # Custom properties for smooth animation/rig switching & IK/FK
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

    # Collect original Source 2 bone snapshot
    orig_names = [b.name for b in arm_data.bones]
    orig_set = set(orig_names)
    orig_lower = {b.name.casefold(): b.name for b in arm_data.bones}

    def _find(*candidates: str) -> str | None:
        for c in candidates:
            hit = orig_lower.get(c.casefold())
            if hit:
                return hit
        return None

    # Core bone discovery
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

    # Tracking metadata & pending Pose-mode wiring
    bind_pairs: list[tuple[str, str]] = []  # (deform_name, bind_bone_name)
    ctrl_to_deform: list[dict[str, str]] = []
    visual_specs: list[tuple[str, str, str, str | None, float, Any, bool]] = []  # (bone, col, palette, wgt_key, scale, scale_xyz, use_bone_size)
    lock_specs: list[tuple[str, bool, bool, bool]] = []  # (bone, loc, rot, scale)
    limb_meta: dict[str, Any] = {}
    finger_curl_links: list[tuple[str, str, float]] = []  # (finger_ctrl, curl_ctrl, weight)
    twist_specs: list[tuple[str, str, str, float]] = []  # (twist_deform, base_mch, child_mch, weight)
    driven_deforms: set[str] = set()
    eye_setup: dict[str, Any] = {}
    head_follow_bones: dict[str, str] = {}
    arm_ik_space_bones: list[tuple[str, str, str, str]] = []  # (mch_parent, root_bone, chest_bone, prop_name)
    foot_roll_specs: list[dict[str, str]] = []
    ik_limb_specs: list[dict[str, Any]] = []
    fk_ik_blend_specs: list[tuple[str, str, str, str]] = []  # (mch, fk, ik, prop_name)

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

    # Enter EDIT MODE to build clean anatomical control & mechanism bones
    bpy.ops.object.mode_set(mode="EDIT")
    ebones = arm_data.edit_bones

    # Measure character height for proportional widget sizing
    pelvis_h = ebones[b_pelvis].head.copy()
    head_h = ebones[b_head].head.copy() if b_head else (pelvis_h + Vector((0.0, 0.0, 0.85)))
    char_h = max(1.1, head_h.z + 0.25)
    u = char_h / 2.35  # Normalized hero scale (~1.0 for Mina/Geist, ~1.25 for Abrams, ~0.9 for Ivy)

    # 1. Master Root & COG & Pelvis
    eb_root = _create_edit_bone(
        ebones, "CTRL_Root",
        Vector((0.0, 0.0, 0.0)),
        Vector((0.0, -0.55 * u, 0.0)),
        roll_vec=Vector((0.0, 0.0, 1.0)),
    )
    _register_visual("CTRL_Root", "Main", "THEME09", "root", 0.62 * u, None, False)

    eb_cog = _create_edit_bone(
        ebones, "CTRL_COG",
        pelvis_h,
        pelvis_h + Vector((0.0, 0.0, 0.28 * u)),
        parent=eb_root,
        roll_vec=Vector((0.0, -1.0, 0.0)),
    )
    _register_visual("CTRL_COG", "Main", "THEME09", "cog", 0.42 * u, None, False)
    lock_specs.append(("CTRL_COG", False, False, True))

    eb_pelvis = _create_edit_bone(
        ebones, "CTRL_Pelvis",
        pelvis_h,
        pelvis_h + Vector((0.0, 0.0, -0.18 * u)),
        parent=eb_cog,
        roll_vec=Vector((0.0, -1.0, 0.0)),
    )
    _register_visual("CTRL_Pelvis", "Main", "THEME09", "pelvis", 0.30 * u, None, False)
    lock_specs.append(("CTRL_Pelvis", False, False, True))
    _bind_deform(ebones, b_pelvis, eb_pelvis, "CTRL_Pelvis")

    # 2. Spine Chain -> Chest -> Neck -> Head
    prev_spine_eb = eb_cog
    spine_ctrl_ebs = []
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
        eb_sp = _create_edit_bone(
            ebones, cname, sp_h, sp_t,
            parent=prev_spine_eb,
            roll_vec=Vector((0.0, -1.0, 0.0)),
        )
        _register_visual(cname, "Main", "THEME09", "ring_base" if is_chest else "circle", (0.44 if is_chest else 0.38) * u, None, False)
        lock_specs.append((cname, True, False, True))
        _bind_deform(ebones, sp_name, eb_sp, cname)
        prev_spine_eb = eb_sp
        spine_ctrl_ebs.append(eb_sp)

    eb_chest = prev_spine_eb

    eb_neck = eb_chest
    if b_neck:
        nk_h = ebones[b_neck].head.copy()
        nk_t = ebones[b_head].head.copy() if b_head else (nk_h + Vector((0.0, 0.0, 0.16 * u)))
        eb_neck = _create_edit_bone(
            ebones, "CTRL_Neck", nk_h, nk_t,
            parent=eb_chest,
            roll_vec=Vector((0.0, -1.0, 0.0)),
        )
        _register_visual("CTRL_Neck", "Main", "THEME09", "circle", 0.19 * u, None, False)
        lock_specs.append(("CTRL_Neck", True, False, True))
        _bind_deform(ebones, b_neck, eb_neck, "CTRL_Neck")

    eb_head = eb_neck
    if b_head:
        hd_h = ebones[b_head].head.copy()
        hd_t = hd_h + Vector((0.0, 0.0, 0.28 * u))
        # Head Follow mechanism: rest-matched child of CTRL_Neck gives 0.00 deg drift at rest even on sloped necks!
        eb_head_tgt = _create_edit_bone(
            ebones, "MCH_Head_FollowTarget", hd_h, hd_t,
            parent=eb_neck,
            roll_vec=Vector((0.0, -1.0, 0.0)),
        )
        _register_visual("MCH_Head_FollowTarget", "Mechanism", "THEME10", None, 1.0, None)
        eb_head_par = _create_edit_bone(
            ebones, "MCH_Head_Parent", hd_h, hd_t,
            parent=eb_root,
            roll_vec=Vector((0.0, -1.0, 0.0)),
        )
        _register_visual("MCH_Head_Parent", "Mechanism", "THEME10", None, 1.0, None)
        head_follow_bones = {"mch": "MCH_Head_Parent", "target": "MCH_Head_FollowTarget"}

        eb_head = _create_edit_bone(
            ebones, "CTRL_Head", hd_h, hd_t,
            parent=eb_head_par,
            roll_vec=Vector((0.0, -1.0, 0.0)),
        )
        _register_visual("CTRL_Head", "Main", "THEME09", "head", 0.28 * u, None, False)
        lock_specs.append(("CTRL_Head", True, False, True))
        _bind_deform(ebones, b_head, eb_head, "CTRL_Head")

    # 3. Eyes Look-At & Jaw
    if b_eye_l and b_eye_r and b_head:
        el_h = ebones[b_eye_l].head.copy()
        er_h = ebones[b_eye_r].head.copy()
        eye_mid = (el_h + er_h) * 0.5
        eye_sep = max(0.04, (el_h - er_h).length)
        tgt_dist = max(0.45, 0.55 * u)
        tgt_center = eye_mid + Vector((0.0, -tgt_dist, 0.0))

        eb_eye_par = _create_edit_bone(
            ebones, "MCH_Eyes_Parent", tgt_center, tgt_center + Vector((0.0, -0.10 * u, 0.0)),
            parent=eb_root, roll_vec=Vector((0.0, 0.0, 1.0)),
        )
        _register_visual("MCH_Eyes_Parent", "Mechanism", "THEME10", None, 1.0, None)

        eb_eyes_tgt = _create_edit_bone(
            ebones, "CTRL_Eyes_Target", tgt_center, tgt_center + Vector((0.0, -0.09 * u, 0.0)),
            parent=eb_eye_par, roll_vec=Vector((0.0, 0.0, 1.0)),
        )
        _register_visual("CTRL_Eyes_Target", "Face & Eyes", "THEME06", "eye_master", 0.11 * u, None, False)
        lock_specs.append(("CTRL_Eyes_Target", False, True, True))

        eye_sub_info = []
        for side, eb_def_name, epos, pal in (("L", b_eye_l, el_h, "THEME04"), ("R", b_eye_r, er_h, "THEME01")):
            sub_pos = epos + Vector((0.0, -tgt_dist, 0.0))
            eb_sub = _create_edit_bone(
                ebones, f"CTRL_Eye_{side}", sub_pos, sub_pos + Vector((0.0, -0.05 * u, 0.0)),
                parent=eb_eyes_tgt, roll_vec=Vector((0.0, 0.0, 1.0)),
            )
            _register_visual(f"CTRL_Eye_{side}", "Face & Eyes", pal, "eye_sub", 0.055 * u, None, False)
            lock_specs.append((f"CTRL_Eye_{side}", False, True, True))

            eb_mch_eye = _create_edit_bone(
                ebones, f"MCH_Eye_{side}", epos, epos + Vector((0.0, -0.08 * u, 0.0)),
                parent=eb_head, roll_vec=Vector((0.0, 0.0, 1.0)),
            )
            _register_visual(f"MCH_Eye_{side}", "Mechanism", "THEME10", None, 1.0, None)
            _bind_deform(ebones, eb_def_name, eb_mch_eye, None)
            eye_sub_info.append((f"MCH_Eye_{side}", f"CTRL_Eye_{side}"))
        eye_setup = {"parent_mch": "MCH_Eyes_Parent", "head_ctrl": eb_head.name, "subs": eye_sub_info}

    if b_jaw and b_head:
        jw_h = ebones[b_jaw].head.copy()
        jw_t = jw_h + Vector((0.0, -0.10 * u, -0.05 * u))
        eb_jaw = _create_edit_bone(
            ebones, "CTRL_Jaw", jw_h, jw_t,
            parent=eb_head, roll_vec=Vector((0.0, 0.0, 1.0)),
        )
        _register_visual("CTRL_Jaw", "Face & Eyes", "THEME06", "circle", 0.09 * u, None, False)
        lock_specs.append(("CTRL_Jaw", True, False, True))
        _bind_deform(ebones, b_jaw, eb_jaw, "CTRL_Jaw")

    # 4. Arms L/R (Clavicle + Full IK/FK + Exact Pole Target + Twist + Fingers)
    hand_mch_by_side: dict[str, Any] = {}
    lower_arm_mch_by_side: dict[str, Any] = {}
    upper_arm_mch_by_side: dict[str, Any] = {}

    for side in ("L", "R"):
        pal_side = "THEME04" if side == "L" else "THEME01"
        sign = 1.0 if side == "L" else -1.0
        b_clav = _find(f"clavicle_{side}", f"bip_collar_{side}")
        b_up = _find(f"arm_upper_{side}", f"bip_upperArm_{side}")
        b_lo = _find(f"arm_lower_{side}", f"bip_lowerArm_{side}")
        b_hd = _find(f"hand_{side}", f"bip_hand_{side}")
        if not (b_up and b_lo and b_hd):
            continue

        ik_prop = f"arm_ik_{side}"
        sp_prop = f"arm_ik_follow_{side}"
        _init_arm_prop(arm_obj, ik_prop, 1.0, 0.0, 1.0, f"1.0 = {side} Arm IK; 0.0 = {side} Arm FK")
        _init_arm_prop(arm_obj, sp_prop, 0.0, 0.0, 1.0, f"1.0 = {side} IK Hand follows Chest; 0.0 = World/Root")

        eb_clav = eb_chest
        if b_clav:
            cl_h = ebones[b_clav].head.copy()
            cl_t = ebones[b_up].head.copy()
            eb_clav = _create_edit_bone(
                ebones, f"CTRL_Clavicle_{side}", cl_h, cl_t,
                parent=eb_chest, roll_vec=Vector((0.0, 0.0, 1.0)),
            )
            _register_visual(f"CTRL_Clavicle_{side}", "Arms IK", pal_side, "clavicle", 0.85, None, True)
            lock_specs.append((f"CTRL_Clavicle_{side}", True, False, True))
            _bind_deform(ebones, b_clav, eb_clav, f"CTRL_Clavicle_{side}")

        p_a = ebones[b_up].head.copy()
        p_b = ebones[b_lo].head.copy()
        p_c = ebones[b_hd].head.copy()
        # Estimate hand tip from middle/index finger base if available, else extend forearm vector
        b_mid0 = _find(f"finger_middle_0_{side}", f"finger_index_0_{side}")
        if b_mid0:
            hand_dir = _safe_vec(ebones[b_mid0].head - p_c, _safe_vec(p_c - p_b, Vector((sign, 0.0, -0.3))))
        else:
            hand_dir = _safe_vec(p_c - p_b, Vector((sign, 0.0, -0.3)))
        hand_len = max(0.10 * u, min(0.22 * u, (p_c - p_b).length * 0.40))
        p_d = p_c + hand_dir * hand_len

        # True anatomical elbow bend vector (points backward +Y in Deadlock!)
        mid_ac = (p_a + p_c) * 0.5
        bend = p_b - mid_ac
        if bend.length < 0.015:
            bend = Vector((0.0, 1.0, 0.0))
        bend_dir = bend.normalized()
        limb_len = (p_b - p_a).length + (p_c - p_b).length

        # Align roll so +X points along bend_dir -> IK pole_angle = 0.0 is mathematically exact!
        # In Blender right-handed bone space (X, Y, Z), Z = X x Y, so align_roll(bend_dir.cross(by))
        # puts +Z along (bend_dir x by), making +X = Y x Z = +bend_dir (zero elbow pop at rest!).
        def _roll_for_x_along(head_pt, tail_pt, x_target):
            by = _safe_vec(tail_pt - head_pt, Vector((0.0, 0.0, -1.0)))
            return _safe_vec(x_target.cross(by), Vector((0.0, 0.0, 1.0)))

        r_up = _roll_for_x_along(p_a, p_b, bend_dir)
        r_lo = _roll_for_x_along(p_b, p_c, bend_dir)
        r_hd = _roll_for_x_along(p_c, p_d, bend_dir)

        # FK Chain
        eb_fk_u = _create_edit_bone(ebones, f"CTRL_UpperArm_FK_{side}", p_a, p_b, parent=eb_clav, roll_vec=r_up)
        eb_fk_l = _create_edit_bone(ebones, f"CTRL_LowerArm_FK_{side}", p_b, p_c, parent=eb_fk_u, roll_vec=r_lo)
        eb_fk_h = _create_edit_bone(ebones, f"CTRL_Hand_FK_{side}", p_c, p_d, parent=eb_fk_l, roll_vec=r_hd)
        for nm, sc in ((eb_fk_u.name, 0.16 * u), (eb_fk_l.name, 0.14 * u), (eb_fk_h.name, 0.12 * u)):
            _register_visual(nm, "Arms FK", pal_side, "circle", sc, None, False)
            lock_specs.append((nm, True, False, True))

        # IK Chain (MCH) + IK Hand Control + Pole Target
        eb_ik_u = _create_edit_bone(ebones, f"MCH_UpperArm_IK_{side}", p_a, p_b, parent=eb_clav, roll_vec=r_up)
        eb_ik_l = _create_edit_bone(ebones, f"MCH_LowerArm_IK_{side}", p_b, p_c, parent=eb_ik_u, roll_vec=r_lo)
        eb_ik_l.use_connect = True
        _register_visual(eb_ik_u.name, "Mechanism", "THEME10", None, 1.0, None)
        _register_visual(eb_ik_l.name, "Mechanism", "THEME10", None, 1.0, None)

        eb_ik_sp = _create_edit_bone(ebones, f"MCH_Hand_IK_Space_{side}", p_c, p_d, parent=eb_root, roll_vec=r_hd)
        _register_visual(eb_ik_sp.name, "Mechanism", "THEME10", None, 1.0, None)
        arm_ik_space_bones.append((eb_ik_sp.name, eb_root.name, eb_chest.name, sp_prop))

        eb_ik_h = _create_edit_bone(ebones, f"CTRL_Hand_IK_{side}", p_c, p_d, parent=eb_ik_sp, roll_vec=r_hd)
        _register_visual(eb_ik_h.name, "Arms IK", "THEME03", "cube", 0.15 * u, None, False)
        lock_specs.append((eb_ik_h.name, False, False, True))

        pole_pos = p_b + bend_dir * (limb_len * 0.45)
        eb_pole = _create_edit_bone(
            ebones, f"CTRL_Elbow_Pole_{side}", pole_pos, pole_pos + Vector((0.0, 0.09 * u, 0.0)),
            parent=eb_root, roll_vec=Vector((0.0, 0.0, 1.0)),
        )
        _register_visual(eb_pole.name, "Arms IK", "THEME03", "pole", 0.09 * u, None, False)
        lock_specs.append((eb_pole.name, False, True, True))

        # Result Mechanism Chain (blends FK -> IK cleanly, drives MCH_BIND_* -> Source 2 deform bones!)
        eb_mch_u = _create_edit_bone(ebones, f"MCH_UpperArm_{side}", p_a, p_b, parent=eb_clav, roll_vec=r_up)
        eb_mch_l = _create_edit_bone(ebones, f"MCH_LowerArm_{side}", p_b, p_c, parent=eb_mch_u, roll_vec=r_lo)
        eb_mch_h = _create_edit_bone(ebones, f"MCH_Hand_{side}", p_c, p_d, parent=eb_mch_l, roll_vec=r_hd)
        for nm in (eb_mch_u.name, eb_mch_l.name, eb_mch_h.name):
            _register_visual(nm, "Mechanism", "THEME10", None, 1.0, None)

        _bind_deform(ebones, b_up, eb_mch_u, eb_fk_u.name)
        _bind_deform(ebones, b_lo, eb_mch_l, eb_fk_l.name)
        _bind_deform(ebones, b_hd, eb_mch_h, eb_fk_h.name)

        hand_mch_by_side[side] = eb_mch_h
        lower_arm_mch_by_side[side] = eb_mch_l
        upper_arm_mch_by_side[side] = eb_mch_u

        ik_limb_specs.append({
            "ik_bone": eb_ik_l.name,
            "ik_target": eb_ik_h.name,
            "pole": eb_pole.name,
            "pole_angle": 0.0,
            "chain_count": 2,
        })
        fk_ik_blend_specs.append((eb_mch_u.name, eb_fk_u.name, eb_ik_u.name, ik_prop))
        fk_ik_blend_specs.append((eb_mch_l.name, eb_fk_l.name, eb_ik_l.name, ik_prop))
        fk_ik_blend_specs.append((eb_mch_h.name, eb_fk_h.name, eb_ik_h.name, ik_prop))

        limb_meta[f"arm_{side}"] = {
            "ik_prop": ik_prop,
            "space_prop": sp_prop,
            "fk": [eb_fk_u.name, eb_fk_l.name, eb_fk_h.name],
            "mch": [eb_mch_u.name, eb_mch_l.name, eb_mch_h.name],
            "ik_target": eb_ik_h.name,
            "pole": eb_pole.name,
        }

        # 4b. Fingers + Master Finger Curl Bar for this hand!
        finger_chains_found = 0
        # Estimate inward curl axis from thumb vs pinky/index plane
        p_idx0 = ebones[_find(f"finger_index_0_{side}")].head.copy() if _find(f"finger_index_0_{side}") else None
        p_pnk0 = ebones[_find(f"finger_pinky_0_{side}")].head.copy() if _find(f"finger_pinky_0_{side}") else None
        if p_idx0 and p_pnk0:
            across_palm = _safe_vec(p_pnk0 - p_idx0, Vector((0.0, 1.0, 0.0)))
            # Palm normal points inward toward body (-sign * X roughly)
            palm_normal = _safe_vec(hand_dir.cross(across_palm), Vector((-sign, 0.0, 0.0)))
            if palm_normal.dot(Vector((-sign, 0.0, 0.0))) < 0.0:
                palm_normal = -palm_normal
        else:
            palm_normal = Vector((-sign, 0.0, 0.0))

        # Place sleek Master Finger Curl bar hovering just off the back/side of the hand
        curl_pos = p_c + hand_dir * (hand_len * 0.55) - palm_normal * (0.09 * u)
        eb_curl = _create_edit_bone(
            ebones, f"CTRL_Fingers_Curl_{side}",
            curl_pos, curl_pos + hand_dir * (0.11 * u),
            parent=eb_mch_h,
            roll_vec=palm_normal,
        )
        _register_visual(eb_curl.name, "Fingers", pal_side, "finger_curl", 1.0, None, True)
        lock_specs.append((eb_curl.name, True, False, False))

        for fname in _FINGER_NAMES:
            segs = []
            for sfx in ("meta", "0", "1", "2"):
                bn = _find(f"finger_{fname}_{sfx}_{side}")
                if bn:
                    segs.append((sfx, bn))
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
                # Align +X along inward curl axis: cross(finger_dir, palm_normal)
                f_dir = _safe_vec(ft - fh, hand_dir)
                curl_z = _safe_vec(palm_normal, Vector((-sign, 0.0, 0.0)))
                if fname == "thumb":
                    # Thumb curls roughly 60 deg rotated inward toward palm
                    curl_z = _safe_vec(palm_normal + Vector((0.0, -0.65, 0.0)), palm_normal)
                fc_name = f"CTRL_Finger_{fname}_{sfx}_{side}"
                eb_f = _create_edit_bone(ebones, fc_name, fh, ft, parent=prev_f_eb, roll_vec=curl_z)
                _register_visual(fc_name, "Fingers Detail", pal_side, "circle", 0.025 * u, None, False)
                lock_specs.append((fc_name, True, False, True))
                _bind_deform(ebones, bn, eb_f, fc_name)
                if sfx in ("0", "1", "2"):
                    w_curl = 0.45 if fname == "thumb" else (0.70 if sfx == "0" else (1.0 if sfx == "1" else 0.85))
                    finger_curl_links.append((fc_name, eb_curl.name, w_curl))
                prev_f_eb = eb_f

        if finger_chains_found == 0:
            ebones.remove(eb_curl)
            visual_specs[:] = [v for v in visual_specs if v[0] != f"CTRL_Fingers_Curl_{side}"]

    # 5. Legs L/R (Full IK/FK + Exact Knee Pole + 3-Stage Foot Roll!)
    thigh_mch_by_side: dict[str, Any] = {}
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

        p_a = ebones[b_th].head.copy()
        p_b = ebones[b_sh].head.copy()
        p_c = ebones[b_an].head.copy()
        p_ball = ebones[b_bl].head.copy() if b_bl else (p_c + Vector((0.0, -0.16 * u, -p_c.z + 0.04 * u)))
        foot_fwd = _safe_vec(Vector((p_ball.x - p_c.x, p_ball.y - p_c.y, 0.0)), Vector((0.0, -1.0, 0.0)))
        p_toe_tip = Vector((p_ball.x, p_ball.y, 0.0)) + foot_fwd * (0.10 * u)
        p_heel = Vector((p_c.x, p_c.y, 0.0)) - foot_fwd * (0.08 * u)

        # True anatomical knee bend vector (points forward -Y in Deadlock!)
        mid_ac = (p_a + p_c) * 0.5
        bend = p_b - mid_ac
        if bend.length < 0.015:
            bend = Vector((0.0, -1.0, 0.0))
        bend_dir = bend.normalized()
        leg_len = (p_b - p_a).length + (p_c - p_b).length

        def _roll_leg_x(head_pt, tail_pt, x_target):
            by = _safe_vec(tail_pt - head_pt, Vector((0.0, 0.0, -1.0)))
            return _safe_vec(x_target.cross(by), Vector((1.0, 0.0, 0.0)))

        r_th = _roll_leg_x(p_a, p_b, bend_dir)
        r_sh = _roll_leg_x(p_b, p_c, bend_dir)
        r_ft = Vector((0.0, 0.0, 1.0))

        # FK Chain
        eb_fk_t = _create_edit_bone(ebones, f"CTRL_Thigh_FK_{side}", p_a, p_b, parent=eb_pelvis, roll_vec=r_th)
        eb_fk_s = _create_edit_bone(ebones, f"CTRL_Shin_FK_{side}", p_b, p_c, parent=eb_fk_t, roll_vec=r_sh)
        eb_fk_f = _create_edit_bone(ebones, f"CTRL_Foot_FK_{side}", p_c, p_ball, parent=eb_fk_s, roll_vec=r_ft)
        eb_fk_toe = None
        if b_bl:
            eb_fk_toe = _create_edit_bone(ebones, f"CTRL_Toe_FK_{side}", p_ball, p_ball + foot_fwd * (0.10 * u), parent=eb_fk_f, roll_vec=r_ft)
        for nm, sc in [(eb_fk_t.name, 0.22 * u), (eb_fk_s.name, 0.18 * u), (eb_fk_f.name, 0.14 * u)] + ([(eb_fk_toe.name, 0.10 * u)] if eb_fk_toe else []):
            _register_visual(nm, "Legs FK", pal_side, "circle", sc, None, False)
            lock_specs.append((nm, True, False, True))

        # IK Foot Master + 3-Stage Foot Roll Mechanism (Heel -> ToeTip -> Ball -> Ankle Target)
        foot_base = Vector((p_c.x, p_c.y, 0.0))
        foot_span = max(0.24 * u, (p_toe_tip - p_heel).length)
        eb_ik_foot = _create_edit_bone(
            ebones, f"CTRL_Foot_IK_{side}",
            foot_base, foot_base + foot_fwd * foot_span,
            parent=eb_root, roll_vec=Vector((0.0, 0.0, 1.0)),
        )
        _register_visual(eb_ik_foot.name, "Legs IK", "THEME03", "foot", 1.0, None, True)
        lock_specs.append((eb_ik_foot.name, False, False, True))

        roll_pos = p_heel - foot_fwd * (0.06 * u) + Vector((0.0, 0.0, 0.08 * u))
        eb_froll = _create_edit_bone(
            ebones, f"CTRL_FootRoll_{side}",
            roll_pos, roll_pos + foot_fwd * (0.12 * u),
            parent=eb_ik_foot, roll_vec=Vector((0.0, 0.0, 1.0)),
        )
        _register_visual(eb_froll.name, "Legs IK", "THEME03", "foot_roll", 0.13 * u, None, False)
        lock_specs.append((eb_froll.name, True, False, True))

        eb_heel = _create_edit_bone(
            ebones, f"MCH_Heel_Pivot_{side}", p_heel, p_heel + foot_fwd * (0.10 * u),
            parent=eb_ik_foot, roll_vec=Vector((0.0, 0.0, 1.0)),
        )
        eb_toetip = _create_edit_bone(
            ebones, f"MCH_ToeTip_Pivot_{side}", p_toe_tip, p_toe_tip + foot_fwd * (0.08 * u),
            parent=eb_heel, roll_vec=Vector((0.0, 0.0, 1.0)),
        )
        eb_ball_piv = _create_edit_bone(
            ebones, f"MCH_Ball_Pivot_{side}", p_ball, p_ball - foot_fwd * (0.10 * u),
            parent=eb_toetip, roll_vec=Vector((0.0, 0.0, 1.0)),
        )
        eb_ank_tgt = _create_edit_bone(
            ebones, f"MCH_Ankle_IK_Target_{side}", p_c, p_ball,
            parent=eb_ball_piv, roll_vec=r_ft,
        )
        for nm in (eb_heel.name, eb_toetip.name, eb_ball_piv.name, eb_ank_tgt.name):
            _register_visual(nm, "Mechanism", "THEME10", None, 1.0, None)

        eb_ik_toe = None
        if b_bl:
            eb_ik_toe = _create_edit_bone(
                ebones, f"CTRL_Toe_IK_{side}", p_ball, p_ball + foot_fwd * (0.10 * u),
                parent=eb_toetip, roll_vec=r_ft,
            )
            _register_visual(eb_ik_toe.name, "Legs IK", "THEME03", "circle", 0.085 * u, None, False)
            lock_specs.append((eb_ik_toe.name, True, False, True))

        foot_roll_specs.append({
            "ctrl": eb_froll.name,
            "heel": eb_heel.name,
            "toetip": eb_toetip.name,
            "ball": eb_ball_piv.name,
        })

        # IK Leg Chain + Knee Pole Target
        eb_ik_t = _create_edit_bone(ebones, f"MCH_Thigh_IK_{side}", p_a, p_b, parent=eb_pelvis, roll_vec=r_th)
        eb_ik_s = _create_edit_bone(ebones, f"MCH_Shin_IK_{side}", p_b, p_c, parent=eb_ik_t, roll_vec=r_sh)
        eb_ik_s.use_connect = True
        _register_visual(eb_ik_t.name, "Mechanism", "THEME10", None, 1.0, None)
        _register_visual(eb_ik_s.name, "Mechanism", "THEME10", None, 1.0, None)

        pole_pos = p_b + bend_dir * (leg_len * 0.55)
        eb_pole = _create_edit_bone(
            ebones, f"CTRL_Knee_Pole_{side}", pole_pos, pole_pos + Vector((0.0, -0.10 * u, 0.0)),
            parent=eb_root, roll_vec=Vector((0.0, 0.0, 1.0)),
        )
        _register_visual(eb_pole.name, "Legs IK", "THEME03", "pole", 0.11 * u, None, False)
        lock_specs.append((eb_pole.name, False, True, True))

        # Result Mechanism Chain
        eb_mch_t = _create_edit_bone(ebones, f"MCH_Thigh_{side}", p_a, p_b, parent=eb_pelvis, roll_vec=r_th)
        eb_mch_s = _create_edit_bone(ebones, f"MCH_Shin_{side}", p_b, p_c, parent=eb_mch_t, roll_vec=r_sh)
        eb_mch_f = _create_edit_bone(ebones, f"MCH_Foot_{side}", p_c, p_ball, parent=eb_mch_s, roll_vec=r_ft)
        eb_mch_toe = None
        if b_bl:
            eb_mch_toe = _create_edit_bone(ebones, f"MCH_Toe_{side}", p_ball, p_ball + foot_fwd * (0.10 * u), parent=eb_mch_f, roll_vec=r_ft)
        for nm in [eb_mch_t.name, eb_mch_s.name, eb_mch_f.name] + ([eb_mch_toe.name] if eb_mch_toe else []):
            _register_visual(nm, "Mechanism", "THEME10", None, 1.0, None)

        _bind_deform(ebones, b_th, eb_mch_t, eb_fk_t.name)
        _bind_deform(ebones, b_sh, eb_mch_s, eb_fk_s.name)
        _bind_deform(ebones, b_an, eb_mch_f, eb_fk_f.name)
        if b_bl and eb_mch_toe and eb_fk_toe:
            _bind_deform(ebones, b_bl, eb_mch_toe, eb_fk_toe.name)

        thigh_mch_by_side[side] = eb_mch_t

        ik_limb_specs.append({
            "ik_bone": eb_ik_s.name,
            "ik_target": eb_ank_tgt.name,
            "pole": eb_pole.name,
            "pole_angle": 0.0,
            "chain_count": 2,
        })
        fk_ik_blend_specs.append((eb_mch_t.name, eb_fk_t.name, eb_ik_t.name, ik_prop))
        fk_ik_blend_specs.append((eb_mch_s.name, eb_fk_s.name, eb_ik_s.name, ik_prop))
        fk_ik_blend_specs.append((eb_mch_f.name, eb_fk_f.name, eb_ank_tgt.name, ik_prop))
        if eb_mch_toe and eb_fk_toe and eb_ik_toe:
            fk_ik_blend_specs.append((eb_mch_toe.name, eb_fk_toe.name, eb_ik_toe.name, ik_prop))

        limb_meta[f"leg_{side}"] = {
            "ik_prop": ik_prop,
            "fk": [eb_fk_t.name, eb_fk_s.name, eb_fk_f.name] + ([eb_fk_toe.name] if eb_fk_toe else []),
            "mch": [eb_mch_t.name, eb_mch_s.name, eb_mch_f.name] + ([eb_mch_toe.name] if eb_mch_toe else []),
            "ik_target": eb_ik_foot.name,
            "ik_toe": eb_ik_toe.name if eb_ik_toe else "",
            "foot_roll": eb_froll.name,
            "pole": eb_pole.name,
        }

    # 6. Automatic Twist Bone Preservation (*_TWIST*)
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
            weight = 0.0  # Follows upper arm cleanly without pinching shoulder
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

    # 7. Secondary Controls: Weapons/Props, Extra Face Bones, and Cloth/Hair/Wings/Tail FK Chains!
    # Map each already-driven deform bone to its driver edit bone so secondary chains attach to the right parent.
    deform_to_driver: dict[str, Any] = {}
    for dname, bname in bind_pairs:
        if bname in ebones and ebones[bname].parent is not None:
            deform_to_driver[dname] = ebones[bname].parent

    # Process remaining Source 2 bones in topological (parent-before-child) order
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
        # Classify layer
        is_weapon = bool(_WEAPON_PROP_RE.search(low))
        is_face = bool(_FACE_RE.search(low)) and not is_weapon
        is_cloth = bool(_CLOTH_SECONDARY_RE.search(low)) and not is_weapon and not is_face

        # Check if parent is head or already a face/weapon/cloth control
        par_orig_name = eb_orig.parent.name if eb_orig.parent is not None else None
        if not (is_weapon or is_face or is_cloth):
            # Inherit category if child of a categorized secondary bone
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

        # Find nearest driven ancestor to parent our new control cleanly into the rig hierarchy
        par_driver = eb_root
        cur_p = eb_orig.parent
        while cur_p is not None:
            if cur_p.name in deform_to_driver:
                par_driver = deform_to_driver[cur_p.name]
                break
            cur_p = cur_p.parent

        # Determine clean tail pointing toward primary child (or short anatomical stub)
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
            # Keep only primary weapon/prop root controls in visible Weapons & Props; tuck child sub-parts
            # (e.g. book pages, gun barrels/triggers, purse straps) cleanly into Cloth & Hair.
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
        eb_sec = _create_edit_bone(ebones, cname, head_pt, tail_pt, parent=par_driver)
        _register_visual(cname, col_n, pal, wgt, sc, None, False)
        lock_specs.append((cname, not is_weapon, False, True))
        _bind_deform(ebones, oname, eb_sec, cname)
        deform_to_driver[oname] = eb_sec

    # Leave Edit Mode -> configure all Pose-mode constraints, drivers, collections, colors & custom shapes!
    bpy.ops.object.mode_set(mode="POSE")
    pbones = arm_obj.pose.bones

    # Move ALL original Source 2 deform bones into hidden Deform (Source 2) collection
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

    # Wire Head Follow (exact rest-matched location + blended rotation from MCH_Head_FollowTarget)
    if head_follow_bones:
        hp = pbones.get(head_follow_bones["mch"])
        if hp is not None:
            c_loc = hp.constraints.new("COPY_LOCATION")
            c_loc.target = arm_obj
            c_loc.subtarget = head_follow_bones["target"]
            c_rot = hp.constraints.new("COPY_ROTATION")
            c_rot.target = arm_obj
            c_rot.subtarget = head_follow_bones["target"]
            _add_prop_driver(c_rot, "influence", arm_obj, "head_follow")

    # Wire Eye Look-At constraints & Head-Follow parent
    if eye_setup:
        ep = pbones.get(eye_setup["parent_mch"])
        if ep is not None:
            c_co = ep.constraints.new("COPY_TRANSFORMS")
            c_co.target = arm_obj
            c_co.subtarget = eye_setup["head_ctrl"]
            # Use CHILD_OF-equivalent offset via Copy Location + Copy Rotation? Better: Child Of with exact inverse!
            ep.constraints.remove(c_co)
            c_ch = ep.constraints.new("CHILD_OF")
            c_ch.target = arm_obj
            c_ch.subtarget = eye_setup["head_ctrl"]
            eb_head_mat = arm_data.bones[eye_setup["head_ctrl"]].matrix_local
            c_ch.inverse_matrix = eb_head_mat.inverted()
            _add_prop_driver(c_ch, "influence", arm_obj, "eye_follow_head")
        for mch_eye_n, sub_tgt_n in eye_setup.get("subs") or []:
            me = pbones.get(mch_eye_n)
            if me is None:
                continue
            c_dt = me.constraints.new("DAMPED_TRACK")
            c_dt.target = arm_obj
            c_dt.subtarget = sub_tgt_n
            c_dt.track_axis = "TRACK_Y"
            c_lim = me.constraints.new("LIMIT_ROTATION")
            c_lim.owner_space = "LOCAL"
            c_lim.use_limit_x = True
            c_lim.min_x = math.radians(-28.0)
            c_lim.max_x = math.radians(28.0)
            c_lim.use_limit_z = True
            c_lim.min_z = math.radians(-38.0)
            c_lim.max_z = math.radians(38.0)
            c_lim.use_limit_y = True
            c_lim.min_y = 0.0
            c_lim.max_y = 0.0

    # Wire IK Hand Space (World/Root vs Chest follow)
    for mch_sp, _root_b, chest_b, sp_prop in arm_ik_space_bones:
        pb_sp = pbones.get(mch_sp)
        if pb_sp is None:
            continue
        c_ch = pb_sp.constraints.new("CHILD_OF")
        c_ch.target = arm_obj
        c_ch.subtarget = chest_b
        c_ch.inverse_matrix = arm_data.bones[chest_b].matrix_local.inverted()
        _add_prop_driver(c_ch, "influence", arm_obj, sp_prop)

    # Wire 3-Stage Foot Roll constraints (rotate CTRL_FootRoll on local X:
    # -X = heel strike lifts toe, +X 0..40 deg = ball roll lifts heel, +X 40..90 deg = toe tip roll!)
    for fr in foot_roll_specs:
        c_name = fr["ctrl"]
        # 1. Heel pivot (+Y = foot_fwd, +Z = up, +X = right): -X tilts forward toe UP around heel!
        pb_h = pbones.get(fr["heel"])
        if pb_h is not None:
            cr = pb_h.constraints.new("COPY_ROTATION")
            cr.target = arm_obj
            cr.subtarget = c_name
            cr.use_x, cr.use_y, cr.use_z = True, False, False
            cr.invert_x = True
            cr.target_space = "LOCAL"
            cr.owner_space = "LOCAL"
            lm = pb_h.constraints.new("LIMIT_ROTATION")
            lm.owner_space = "LOCAL"
            lm.use_limit_x = True
            lm.min_x = 0.0
            lm.max_x = math.radians(60.0)
        # 2. Ball pivot (+Y = -foot_fwd pointing back toward ankle, +Z = up): +X lifts ankle/heel UP!
        pb_b = pbones.get(fr["ball"])
        if pb_b is not None:
            cr = pb_b.constraints.new("COPY_ROTATION")
            cr.target = arm_obj
            cr.subtarget = c_name
            cr.use_x, cr.use_y, cr.use_z = True, False, False
            cr.target_space = "LOCAL"
            cr.owner_space = "LOCAL"
            lm = pb_b.constraints.new("LIMIT_ROTATION")
            lm.owner_space = "LOCAL"
            lm.use_limit_x = True
            lm.min_x = 0.0
            lm.max_x = math.radians(45.0)
        # 3. Toe-tip pivot (+Y = foot_fwd, +Z = up): +X 40..90 deg lifts entire foot onto toe tip (-X)!
        pb_t = pbones.get(fr["toetip"])
        if pb_t is not None:
            tr = pb_t.constraints.new("TRANSFORM")
            tr.target = arm_obj
            tr.subtarget = c_name
            tr.target_space = "LOCAL"
            tr.owner_space = "LOCAL"
            tr.map_from = "ROTATION"
            tr.map_to = "ROTATION"
            tr.from_min_x_rot = math.radians(40.0)
            tr.from_max_x_rot = math.radians(90.0)
            tr.to_min_x_rot = 0.0
            tr.to_max_x_rot = math.radians(-50.0)

    # Wire IK Solvers on Arms & Legs
    for spec in ik_limb_specs:
        pb_ik = pbones.get(spec["ik_bone"])
        if pb_ik is None:
            continue
        c_ik = pb_ik.constraints.new("IK")
        c_ik.target = arm_obj
        c_ik.subtarget = spec["ik_target"]
        c_ik.pole_target = arm_obj
        c_ik.pole_subtarget = spec["pole"]
        c_ik.pole_angle = float(spec["pole_angle"])
        c_ik.chain_count = int(spec["chain_count"])

    # Wire smooth FK -> IK blending on Result MCH chains
    for mch_n, fk_n, ik_n, ik_prop in fk_ik_blend_specs:
        pb_m = pbones.get(mch_n)
        if pb_m is None:
            continue
        c_fk = pb_m.constraints.new("COPY_TRANSFORMS")
        c_fk.name = "Dolly_FK"
        c_fk.target = arm_obj
        c_fk.subtarget = fk_n
        c_fk.influence = 1.0
        c_ik = pb_m.constraints.new("COPY_TRANSFORMS")
        c_ik.name = "Dolly_IK"
        c_ik.target = arm_obj
        c_ik.subtarget = ik_n
        _add_prop_driver(c_ik, "influence", arm_obj, ik_prop)

    # Wire Master Finger Curl (additive Local X rotation -> natural fist/grip, individual pose stays editable!)
    for f_ctrl, curl_ctrl, w_curl in finger_curl_links:
        pb_f = pbones.get(f_ctrl)
        if pb_f is None:
            continue
        c_cr = pb_f.constraints.new("COPY_ROTATION")
        c_cr.name = "Dolly_MasterCurl"
        c_cr.target = arm_obj
        c_cr.subtarget = curl_ctrl
        c_cr.use_x, c_cr.use_y, c_cr.use_z = True, False, False
        c_cr.mix_mode = "ADD"
        c_cr.target_space = "LOCAL"
        c_cr.owner_space = "LOCAL"
        c_cr.influence = float(w_curl)

    # Wire Twist Bone Damped Rotation Follow (local Y twist)
    for tw_mch, _base_mch, child_mch, tw_w in twist_specs:
        pb_tw = pbones.get(tw_mch)
        if pb_tw is None:
            continue
        c_tw = pb_tw.constraints.new("COPY_ROTATION")
        c_tw.name = "Dolly_Twist"
        c_tw.target = arm_obj
        c_tw.subtarget = child_mch
        c_tw.use_x, c_tw.use_y, c_tw.use_z = False, True, False
        c_tw.target_space = "LOCAL"
        c_tw.owner_space = "LOCAL"
        c_tw.influence = float(tw_w)

    # Wire Zero-Drift Deform Binding (`COPY_TRANSFORMS` from exact-matrix `MCH_BIND_*`, driven by `dolly_rig_influence`)
    for dname, bname in bind_pairs:
        pb_d = pbones.get(dname)
        if pb_d is None:
            continue
        c_ct = pb_d.constraints.new("COPY_TRANSFORMS")
        c_ct.name = "Dolly_ControlRig"
        c_ct.target = arm_obj
        c_ct.subtarget = bname
        c_ct.mix_mode = "REPLACE"
        c_ct.target_space = "WORLD"
        c_ct.owner_space = "WORLD"
        _add_prop_driver(c_ct, "influence", arm_obj, "dolly_rig_influence")

    # Remove any leftover empty default unnamed glTF Bone Collection
    for c in list(arm_data.collections):
        if c.name not in cols and len(c.bones) == 0:
            try:
                arm_data.collections.remove(c)
            except Exception:
                pass

    # Store clean JSON metadata for embedded N-panel UI & IK<->FK snapping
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

    # Return to Object Mode & restore selection cleanly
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
