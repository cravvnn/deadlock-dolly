"""Hero and NPC idle-pose presets for the Scene sandbox rig.

Source data: the ``idle_pose`` block of DeadlockRigs' ``rigdata/<slug>.json``
(https://github.com/Sirsyorrz/deadlockrigs, by Sirsyorzz, reused with the
author's permission; see CREDITS.md). Each entry is one bone of the first frame
of the hero's stand idle clip, written by ``tools/rig.py`` there as Blender
pose-bone channels::

    [loc.x, loc.y, loc.z, quat.w, quat.x, quat.y, quat.z, scale.x, scale.y, scale.z]

What those numbers mean (checked against the clip itself, see ``verify``):

* ``location`` / ``rotation_quaternion`` are ``matrix_basis``: the delta from
  the bone's rest frame, in the bone's own local axes. Blender's glTF importer
  keeps Source2Viewer's bone-local axes, and Source2Viewer keeps the model's
  Source bone-local axes, so for an untouched bone the delta is directly the
  Source bone-local delta ``D = bind_local^-1 * clip_local``. The quaternion is
  stored w first; the translation is in metres (Source units * 0.0254).
* Right-side bones whose rest frame is not the mirror of the left one were
  turned by DeadlockRigs' ``mirror.py`` (``rest' = rest @ C`` with
  ``C = R_right^T F R_left F``, F the left/right mirror) so their keys were
  stored as ``C^-1 D C``. Those are turned back here: ``D = C D' C^-1``,
  ``t = C t'``.
* Face bones (the head's children) and ``$cloth`` bones are not in the data;
  they keep their bind pose.

The result is stored as each listed bone's absolute bone-local transform
(quaternion x, y, z, w and position in Source units), i.e. exactly what the
game's clip poses, so the native runtime only has to swap bind locals.

Commands (``convert`` and ``verify`` read the local game files offline, they
never start Deadlock)::

    py -3.12 tools/rig_presets.py convert --rigdata DIR --heroes heroes.json \
        --pak pak01_dir.vpk --s2v Source2Viewer-CLI.exe
    py -3.12 tools/rig_presets.py verify --rigdata DIR --heroes heroes.json \
        --pak pak01_dir.vpk --s2v Source2Viewer-CLI.exe --slug haze --clip-glb haze.glb
    py -3.12 tools/rig_presets.py fixture ... --slug haze --clip-glb haze.glb \
        --out native/tests/rig_preset_reference.inc [--append]
    py -3.12 tools/rig_presets.py header [--check]
"""
from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
import re
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
ASSET = ROOT / "assets" / "rig_presets" / "idle_poses.json"
HEADER = ROOT / "native" / "src" / "dolly_rig_presets_generated.hpp"
FORMAT = 1
METRES_PER_UNIT = 0.0254
# Only stock character folders can become Scene sandbox rig rows
# (dolly.object_model.CHARACTER_PREFIXES); other models are skipped.
CHARACTER_PREFIXES = ("models/heroes/", "models/heroes_wip/", "models/heroes_staging/",
                      "models/npc/", "models/npc_units/")
TURN_TOLERANCE = 1e-3
MAX_BONES = 400
MAX_NAME = 63


# ----- quaternion / matrix helpers (x, y, z, w) -------------------------------

def qmul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by,
            aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw,
            aw * bw - ax * bx - ay * by - az * bz)


def qconj(q):
    return (-q[0], -q[1], -q[2], q[3])


def qnorm(q):
    length = math.sqrt(sum(c * c for c in q))
    if not length > 1e-12:
        raise ValueError("degenerate quaternion")
    return tuple(c / length for c in q)


def qrot(q, v):
    x, y, z, w = q
    tx = 2 * (y * v[2] - z * v[1])
    ty = 2 * (z * v[0] - x * v[2])
    tz = 2 * (x * v[1] - y * v[0])
    return (v[0] + w * tx + (y * tz - z * ty),
            v[1] + w * ty + (z * tx - x * tz),
            v[2] + w * tz + (x * ty - y * tx))


def q2m(q):
    x, y, z, w = q
    return ((1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)),
            (2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)),
            (2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)))


def m2q(m):
    trace = m[0][0] + m[1][1] + m[2][2]
    if trace > 0:
        s = math.sqrt(trace + 1) * 2
        q = ((m[2][1] - m[1][2]) / s, (m[0][2] - m[2][0]) / s, (m[1][0] - m[0][1]) / s, s / 4)
    elif m[0][0] >= m[1][1] and m[0][0] >= m[2][2]:
        s = math.sqrt(1 + m[0][0] - m[1][1] - m[2][2]) * 2
        q = (s / 4, (m[0][1] + m[1][0]) / s, (m[0][2] + m[2][0]) / s, (m[2][1] - m[1][2]) / s)
    elif m[1][1] >= m[2][2]:
        s = math.sqrt(1 + m[1][1] - m[0][0] - m[2][2]) * 2
        q = ((m[0][1] + m[1][0]) / s, s / 4, (m[1][2] + m[2][1]) / s, (m[0][2] - m[2][0]) / s)
    else:
        s = math.sqrt(1 + m[2][2] - m[0][0] - m[1][1]) * 2
        q = ((m[0][2] + m[2][0]) / s, (m[1][2] + m[2][1]) / s, s / 4, (m[1][0] - m[0][1]) / s)
    return qnorm(q)


def mmul(a, b):
    return tuple(tuple(sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3))
                 for i in range(3))


def mtrans(a):
    return tuple(tuple(a[j][i] for j in range(3)) for i in range(3))


def mvec(a, v):
    return tuple(sum(a[i][k] * v[k] for k in range(3)) for i in range(3))


# ----- skeleton --------------------------------------------------------------

def _array_text(text: str, key: str) -> str:
    """The bracketed KV3 array after ``key =`` (nested brackets matched)."""
    at = re.search(r"\b" + re.escape(key) + r"\s*=\s*\[", text)
    if not at:
        raise ValueError(f"skeleton dump has no {key}")
    start = at.end() - 1
    depth = 0
    quoted = False
    for index in range(start, len(text)):
        char = text[index]
        if char == '"':
            quoted = not quoted
        elif not quoted and char == "[":
            depth += 1
        elif not quoted and char == "]":
            depth -= 1
            if depth == 0:
                return text[start + 1:index]
    raise ValueError(f"unterminated {key}")


_NUMBER = re.compile(r"-?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?")


def parse_skeleton(text: str) -> dict:
    """Bone names, parents and bind locals from a Source2Viewer ``-b DATA`` dump."""
    at = text.find("m_modelSkeleton")
    if at < 0:
        raise ValueError("dump has no m_modelSkeleton")
    text = text[at:]
    names = re.findall(r'"([^"]*)"', _array_text(text, "m_boneName"))
    parents = [int(v) for v in _NUMBER.findall(_array_text(text, "m_nParent"))]
    positions = [float(v) for v in _NUMBER.findall(_array_text(text, "m_bonePosParent"))]
    rotations = [float(v) for v in _NUMBER.findall(_array_text(text, "m_boneRotParent"))]
    scales = [float(v) for v in _NUMBER.findall(_array_text(text, "m_boneScaleParent"))]
    count = len(names)
    if not (count and len(parents) == count and len(positions) == 3 * count and
            len(rotations) == 4 * count and len(scales) == count):
        raise ValueError("skeleton arrays disagree")
    for index, parent in enumerate(parents):
        if not -1 <= parent < index:
            raise ValueError("skeleton parents must precede children")
    return {
        "names": names,
        "parents": parents,
        "positions": [tuple(positions[3 * i:3 * i + 3]) for i in range(count)],
        "rotations": [qnorm(tuple(rotations[4 * i:4 * i + 4])) for i in range(count)],
        "scales": scales,
    }


def model_rotations(skeleton: dict) -> list:
    """Every bone's bind rotation in model space."""
    out = []
    for index, parent in enumerate(skeleton["parents"]):
        local = skeleton["rotations"][index]
        out.append(local if parent < 0 else qnorm(qmul(out[parent], local)))
    return out


# Source model space is +X forward, +Y left, +Z up: the model mirror flips Y.
# Blender's FLIP_X on the bone side is a flip of the bone-local X axis, and
# bone-local axes are Source's own (see the module docstring).
MODEL_MIRROR = ((1.0, 0.0, 0.0), (0.0, -1.0, 0.0), (0.0, 0.0, 1.0))
LOCAL_MIRROR = ((-1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0))


def mirror_turns(skeleton: dict) -> dict:
    """DeadlockRigs mirror.turns(): right bone -> 3x3 turn C (rest' = rest @ C).

    There ``C = R_right^T FLIP_X R_left FLIP_X`` with Blender armature-space
    rest rotations. Blender's armature X is the model's left/right axis, so the
    first flip is the Source model mirror (Y) and the second, applied in the
    bone's local axes, stays a flip of local X.
    """
    world = [q2m(q) for q in model_rotations(skeleton)]
    index = {name: i for i, name in enumerate(skeleton["names"])}
    turns = {}
    for name, left in index.items():
        right_name = re.sub(r"_L(_|$)", r"_R\1", name)
        if right_name == name or right_name not in index:
            continue
        c = mmul(mmul(mmul(mtrans(world[index[right_name]]), MODEL_MIRROR), world[left]),
                 LOCAL_MIRROR)
        if max(abs(c[i][j] - (i == j)) for i in range(3) for j in range(3)) > TURN_TOLERANCE:
            turns[right_name] = c
    return turns


def convert_bones(skeleton: dict, bones: dict) -> tuple[dict, list]:
    """Absolute bone-local idle transforms ``{name: (q, t)}`` and skipped names."""
    turns = mirror_turns(skeleton)
    index = {name: i for i, name in enumerate(skeleton["names"])}
    out = {}
    skipped = []
    for name, values in sorted(bones.items()):
        if name not in index or len(name) > MAX_NAME or name.startswith("$") or \
                not isinstance(values, list) or len(values) != 10 or \
                not all(isinstance(v, (int, float)) and math.isfinite(v) for v in values):
            skipped.append(name)
            continue
        t = tuple(float(v) / METRES_PER_UNIT for v in values[0:3])
        q = qnorm((values[4], values[5], values[6], values[3]))
        turn = turns.get(name)
        if turn is not None:
            c = m2q(turn)
            q = qnorm(qmul(qmul(c, q), qconj(c)))
            t = mvec(turn, t)
        bone = index[name]
        bind_q = skeleton["rotations"][bone]
        bind_t = skeleton["positions"][bone]
        scale = skeleton["scales"][bone]
        offset = qrot(bind_q, tuple(v * scale for v in t))
        local_q = qnorm(qmul(bind_q, q))
        if local_q[3] < 0:
            local_q = tuple(-c for c in local_q)
        local_t = tuple(bind_t[i] + offset[i] for i in range(3))
        out[name] = (local_q, local_t)
    return out, skipped


# ----- game access (offline) -------------------------------------------------

def dump_skeleton(s2v: Path, pak: Path, model: str) -> dict:
    result = subprocess.run([str(s2v), "-i", str(pak), "-f", model + "_c", "-b", "DATA"],
                            capture_output=True, text=True, encoding="utf-8",
                            errors="replace", timeout=300, check=False)
    if result.returncode != 0 or "m_modelSkeleton" not in result.stdout:
        raise ValueError(f"Source2Viewer could not dump {model}")
    return parse_skeleton(result.stdout)


def _heroes(path: Path) -> dict:
    rows = json.loads(path.read_text(encoding="utf-8"))
    return {row["slug"]: row for row in rows if isinstance(row, dict) and "slug" in row}


def convert(args) -> int:
    heroes = _heroes(Path(args.heroes))
    presets = []
    total = 0
    for path in sorted(Path(args.rigdata).glob("*.json")):
        slug = path.stem
        idle = json.loads(path.read_text(encoding="utf-8")).get("idle_pose")
        hero = heroes.get(slug)
        if not idle or not hero or not isinstance(idle.get("bones"), dict):
            print(f"skip {slug}: no idle pose")
            continue
        model = str(hero.get("model", "")).replace("\\", "/").lower()
        if not model.endswith(".vmdl") or not model.startswith(CHARACTER_PREFIXES):
            print(f"skip {slug}: {model} is not a sandbox character")
            continue
        skeleton = dump_skeleton(Path(args.s2v), Path(args.pak), model)
        bones, skipped = convert_bones(skeleton, idle["bones"])
        if not bones or len(bones) > MAX_BONES:
            print(f"skip {slug}: {len(bones)} usable bones")
            continue
        total += len(bones)
        presets.append({
            "slug": slug,
            "model": model,
            "clip": str(idle.get("clip", "")),
            "bones": {name: [round(v, 5) for v in q] + [round(v, 3) for v in t]
                      for name, (q, t) in bones.items()},
        })
        print(f"{slug}: {len(bones)} bones" + (f", skipped {skipped}" if skipped else ""))
    document = {
        "format": FORMAT,
        "source": "Sirsyorrz/deadlockrigs rigdata/*.json idle_pose (by Sirsyorzz, used with "
                  "permission)",
        "commit": args.commit,
        "layout": "bone: [qx, qy, qz, qw, px, py, pz], absolute bone-local, Source units",
        "presets": presets,
    }
    write_asset(document, Path(args.out) if args.out else ASSET)
    print(f"{len(presets)} presets, {total} bones")
    return 0


def write_asset(document: dict, path: Path) -> None:
    """One preset per block and one bone per line: reviewable, stable diffs."""
    lines = ["{"]
    for key in ("format", "source", "commit", "layout"):
        lines.append(f"  {json.dumps(key)}: {json.dumps(document[key])},")
    lines.append('  "presets": [')
    for p_index, preset in enumerate(document["presets"]):
        lines.append("    {")
        for key in ("slug", "model", "clip"):
            lines.append(f"      {json.dumps(key)}: {json.dumps(preset[key])},")
        lines.append('      "bones": {')
        items = list(preset["bones"].items())
        for b_index, (name, values) in enumerate(items):
            comma = "," if b_index + 1 < len(items) else ""
            lines.append(f"        {json.dumps(name)}: "
                         f"[{', '.join(_number(v) for v in values)}]{comma}")
        lines.append("      }")
        lines.append("    }" + ("," if p_index + 1 < len(document["presets"]) else ""))
    lines.append("  ]")
    lines.append("}")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")


def _number(value: float) -> str:
    text = repr(float(value))
    if text in ("-0.0", "0.0"):
        return "0"
    return text[:-2] if text.endswith(".0") else text


# ----- verification against the clip (offline) ---------------------------------

def _glb(path: Path):
    data = path.read_bytes()
    _magic, _version, length = struct.unpack_from("<4sII", data, 0)
    offset, document, binary = 12, None, None
    while offset < length:
        size, kind = struct.unpack_from("<II", data, offset)
        chunk = data[offset + 8:offset + 8 + size]
        offset += 8 + size
        if kind == 0x4E4F534A:
            document = json.loads(chunk)
        else:
            binary = chunk
    return document, binary


def _accessor_row(document, binary, accessor, row):
    acc = document["accessors"][accessor]
    view = document["bufferViews"][acc["bufferView"]]
    width = {"VEC3": 3, "VEC4": 4}[acc["type"]]
    if acc["componentType"] != 5126:
        raise ValueError("expected float keys")
    stride = view.get("byteStride", 4 * width)
    start = view.get("byteOffset", 0) + acc.get("byteOffset", 0) + row * stride
    return struct.unpack_from(f"<{width}f", binary, start)


def clip_frame(skeleton: dict, glb: Path, clip: str, names) -> tuple[str, dict]:
    """``{name: (q, t)}`` bone-local transforms of a clip's first frame, in
    Source axes and units, from a Source2Viewer glTF export
    (``--gltf_export_animations``). Pure game data: no rigdata involved."""
    document, binary = _glb(glb)
    clip = clip[5:] if clip.startswith("game_") else clip
    available = [a.get("name", "") for a in document.get("animations", [])]
    match = ([n for n in available if n == clip] or
             [n for n in available if n.endswith("/" + clip)] or
             [n for n in available if n.split("/")[-1].endswith(clip)])
    if not match:
        raise ValueError(f"the export has no {clip} clip")
    animation = next(a for a in document["animations"] if a.get("name") == match[0])
    nodes = {node.get("name"): i for i, node in enumerate(document["nodes"])}
    keyed = {}
    for channel in animation["channels"]:
        sampler = animation["samplers"][channel["sampler"]]
        keyed.setdefault(channel["target"]["node"], {})[channel["target"]["path"]] = \
            _accessor_row(document, binary, sampler["output"], 0)
    index = {name: i for i, name in enumerate(skeleton["names"])}
    out = {}
    for name in names:
        node = document["nodes"][nodes[name]]
        frame = keyed.get(nodes[name], {})
        q = tuple(frame.get("rotation", node.get("rotation", (0, 0, 0, 1))))
        t = tuple(v / METRES_PER_UNIT for v in
                  frame.get("translation", node.get("translation", (0, 0, 0))))
        bone = index[name]
        if skeleton["parents"][bone] < 0:
            # Source2Viewer re-expresses root bones in glTF's Y-up frame:
            # gltf = G * source, with G read off this bone's bind pose.
            g = qmul(qnorm(tuple(node.get("rotation", (0, 0, 0, 1)))),
                     qconj(skeleton["rotations"][bone]))
            q = qmul(qconj(g), q)
            t = qrot(qconj(g), t)
        q = qnorm(q)
        out[name] = (q if q[3] >= 0 else tuple(-c for c in q), t)
    return match[0], out


def verify(args) -> int:
    """Compare the converted preset with the clip's first frame. Prints the
    worst bone errors."""
    heroes = _heroes(Path(args.heroes))
    idle = json.loads((Path(args.rigdata) / f"{args.slug}.json").read_text("utf-8"))["idle_pose"]
    model = heroes[args.slug]["model"].lower()
    skeleton = dump_skeleton(Path(args.s2v), Path(args.pak), model)
    bones, _ = convert_bones(skeleton, idle["bones"])
    try:
        clip, frame = clip_frame(skeleton, Path(args.clip_glb), idle["clip"], bones)
    except ValueError as error:
        print(f"{args.slug}: {error}")
        return 1
    worst_q = worst_t = 0.0
    for name, (q, t) in bones.items():
        clip_q, clip_t = frame[name]
        err_q = min(max(abs(a - b) for a, b in zip(q, clip_q)),
                    max(abs(a + b) for a, b in zip(q, clip_q)))
        err_t = max(abs(a - b) for a, b in zip(t, clip_t))
        worst_q, worst_t = max(worst_q, err_q), max(worst_t, err_t)
    print(f"{args.slug}: {len(bones)} bones vs {clip} frame 0: "
          f"max quaternion error {worst_q:.2e}, max position error {worst_t:.2e} units")
    return 0 if worst_q < 1e-4 and worst_t < 1e-2 else 1


def fixture(args) -> int:
    """C++ reference data for native/tests: the model's real bind skeleton and
    the clip's own frame-0 locals for every bone the preset moves."""
    heroes = _heroes(Path(args.heroes))
    idle = json.loads((Path(args.rigdata) / f"{args.slug}.json").read_text("utf-8"))["idle_pose"]
    model = heroes[args.slug]["model"].lower()
    skeleton = dump_skeleton(Path(args.s2v), Path(args.pak), model)
    bones, _ = convert_bones(skeleton, idle["bones"])
    clip, frame = clip_frame(skeleton, Path(args.clip_glb), idle["clip"], sorted(bones))
    ident = re.sub(r"[^A-Za-z0-9]", "", args.slug.title())
    lines = [f"// {args.slug}: {model} bind skeleton ({len(skeleton['names'])} bones) and",
             f"// {clip} frame 0 (bone-local, Source units), read offline from the",
             "// local pak01_dir.vpk with Source2Viewer (tools/rig_presets.py fixture).",
             f'constexpr const char* k{ident}Model = "{model}_c";',
             f"const RefBone k{ident}Bind[] = {{"]
    for i, name in enumerate(skeleton["names"]):
        p = skeleton["positions"][i]
        q = skeleton["rotations"][i]
        lines.append(f'    {{"{name}", {skeleton["parents"][i]}, '
                     f'{{{", ".join(_float(round(v, 6)) for v in p)}}}, '
                     f'{{{", ".join(_float(round(v, 7)) for v in q)}}}, '
                     f'{_float(round(skeleton["scales"][i], 6))}}},')
    lines.append("};")
    lines.append(f"const RefLocal k{ident}Clip[] = {{")
    for name in sorted(frame):
        q, t = frame[name]
        lines.append(f'    {{"{name}", {{{", ".join(_float(round(v, 6)) for v in q)}}}, '
                     f'{{{", ".join(_float(round(v, 4)) for v in t)}}}}},')
    lines.append("};")
    text = "\n".join(lines) + "\n"
    out = Path(args.out)
    previous = out.read_text(encoding="utf-8") if out.exists() and args.append else ""
    out.write_text(previous + text, encoding="utf-8", newline="\n")
    print(f"{args.slug}: wrote {len(skeleton['names'])} bind bones, {len(frame)} clip bones")
    return 0


# ----- native header -------------------------------------------------------------

def bone_key(name: str) -> int:
    value = 2166136261
    for char in name.encode("ascii").lower():
        value ^= char
        value = (value * 16777619) & 0xFFFFFFFF
    return value | 0x80000000


def _float(value: float) -> str:
    text = _number(value)
    if "e" not in text and "." not in text:
        text += ".0"
    return text + "f"


def render_header(document: dict) -> str:
    presets = document["presets"]
    lines = [
        "#pragma once",
        "// Generated by tools/rig_presets.py from assets/rig_presets/idle_poses.json.",
        "// Do not edit by hand. Idle poses: Sirsyorrz/deadlockrigs rigdata (Sirsyorzz),",
        "// used with permission; see CREDITS.md.",
        "#include \"dolly_rig_pose.hpp\"",
        "",
        "namespace dolly::rig::generated {",
        "",
        f"inline constexpr std::size_t kIdlePresetCount = {len(presets)};",
        "",
        "inline constexpr PresetBone kIdleBones[] = {",
    ]
    table = []
    offset = 0
    for preset in presets:
        bones = sorted(preset["bones"].items(), key=lambda item: bone_key(item[0]))
        keys = [bone_key(name) for name, _ in bones]
        if len(set(keys)) != len(keys):
            raise ValueError(f"{preset['slug']}: bone key collision")
        lines.append(f"    // {preset['slug']}")
        for name, values in bones:
            lines.append(f"    {{0x{bone_key(name):08x}u, {{{', '.join(_float(v) for v in values[:4])}}}, "
                         f"{{{', '.join(_float(v) for v in values[4:])}}}}},  // {name}")
        table.append((preset, offset, len(bones)))
        offset += len(bones)
    lines.append("};")
    lines.append("")
    lines.append("// Sorted by model path for binary search.")
    lines.append("inline constexpr PresetEntry kIdlePresets[] = {")
    for preset, start, count in sorted(table, key=lambda row: row[0]["model"]):
        lines.append(f"    {{\"{preset['model']}\", \"{preset['slug']}\", {start}u, {count}u}},")
    lines.append("};")
    lines.append("static_assert(sizeof(kIdlePresets) / sizeof(kIdlePresets[0]) == kIdlePresetCount,")
    lines.append("              \"One table row per preset\");")
    lines.append("")
    lines.append("}  // namespace dolly::rig::generated")
    return "\n".join(lines) + "\n"


def header(args) -> int:
    document = json.loads(ASSET.read_text(encoding="utf-8"))
    if document.get("format") != FORMAT:
        raise ValueError("unknown idle preset format")
    text = render_header(document)
    if args.check:
        current = HEADER.read_text(encoding="utf-8") if HEADER.exists() else ""
        if current != text:
            print(f"{HEADER.relative_to(ROOT)} is stale; run tools/rig_presets.py header")
            return 1
        print("idle preset header is current")
        return 0
    HEADER.write_text(text, encoding="utf-8", newline="\n")
    print(f"wrote {HEADER.relative_to(ROOT)}")
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    sub = parser.add_subparsers(dest="command", required=True)
    for name in ("convert", "verify", "fixture"):
        command = sub.add_parser(name)
        command.add_argument("--rigdata", required=True)
        command.add_argument("--heroes", required=True)
        command.add_argument("--pak", required=True)
        command.add_argument("--s2v", required=True)
    sub.choices["convert"].add_argument("--commit", default="")
    sub.choices["convert"].add_argument("--out")
    for name in ("verify", "fixture"):
        sub.choices[name].add_argument("--slug", required=True)
        sub.choices[name].add_argument("--clip-glb", required=True)
    sub.choices["fixture"].add_argument("--out", required=True)
    sub.choices["fixture"].add_argument("--append", action="store_true")
    sub.add_parser("header").add_argument("--check", action="store_true")
    args = parser.parse_args(argv)
    commands = {"convert": convert, "verify": verify, "fixture": fixture, "header": header}
    return commands[args.command](args)


if __name__ == "__main__":
    sys.exit(main())
