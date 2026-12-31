"""Universal Click-Hero-in-Viewport Picking decoder, validation, and dispatch (W1-10)."""
from __future__ import annotations

from dataclasses import dataclass
import math
from typing import Any

INTENT_NONE = 0
INTENT_FOLLOW_HERO = 1
INTENT_ATTACH_BONE_HERO = 2
INTENT_DOF_FOCUS_TARGET = 3
INTENT_CINEMA_LOOK_AT = 4
INTENT_LIGHT_TARGET = 5
INTENT_LIGHT_ISOLATION = 6
INTENT_CONSTRAINT_TARGET = 7
INTENT_WORLD_FOCUS_POINT = 8

KIND_NONE = 0
KIND_REPLAY_HERO = 1
KIND_STAGE_CHARACTER = 2
KIND_STAGE_PROP = 3
KIND_STAGE_LIGHT = 4
KIND_WORLD_SURFACE = 5

ANCHOR_NAMES = ("origin", "pelvis", "chest", "head")
REPLAY_UID_BIT = 0x80000000


@dataclass(frozen=True)
class PickCommit:
    intent: int
    kind: int
    anchor: int
    context_uid: int
    uid: int = 0
    handle: int = 0
    entity_index: int = 0
    model: int = 0
    roster_index: int = 0xFFFFFFFF
    roster_sequence: int = 0
    world_pos: tuple[float, float, float] = (0.0, 0.0, 0.0)
    distance: float = 0.0


def decode_pick_commit(event: dict[str, Any]) -> PickCommit:
    raw = event.get("value")
    pose = event.get("pose") or ()
    if (isinstance(raw, bool) or not isinstance(raw, (int, float))
            or not math.isfinite(raw) or raw != int(raw) or raw < 1 or len(pose) != 7):
        raise ValueError("Invalid viewport pick payload.")
    if any(isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v) for v in pose):
        raise ValueError("Viewport pick pose contains non-finite values.")
    code = int(raw)
    intent = code & 0xFF
    kind = (code >> 8) & 0xF
    anchor = (code >> 12) & 0xF
    context_uid = (code >> 16) & 0xFFFF
    if not INTENT_FOLLOW_HERO <= intent <= INTENT_WORLD_FOCUS_POINT:
        raise ValueError("Unknown viewport pick intent.")
    if not KIND_REPLAY_HERO <= kind <= KIND_WORLD_SURFACE:
        raise ValueError("Unknown viewport pick target kind.")
    if anchor >= len(ANCHOR_NAMES):
        raise ValueError("Unknown viewport pick body anchor.")
    if kind == KIND_WORLD_SURFACE:
        dist = float(pose[3])
        if dist < 1.0 or dist > 1e6:
            raise ValueError("World surface pick distance out of range.")
        return PickCommit(
            intent=intent, kind=kind, anchor=anchor, context_uid=context_uid,
            world_pos=(float(pose[0]), float(pose[1]), float(pose[2])), distance=dist,
        )
    lo = int(pose[3]) & 0xFFFFFFFF
    hi = int(pose[4]) & 0xFFFFFFFF
    return PickCommit(
        intent=intent, kind=kind, anchor=anchor, context_uid=context_uid,
        uid=int(pose[0]) & 0xFFFFFFFF,
        handle=int(pose[1]) & 0xFFFFFFFF,
        entity_index=int(pose[2]) & 0xFFFFFFFF,
        model=(hi << 32) | lo,
        roster_index=int(pose[5]) & 0xFFFFFFFF,
        roster_sequence=int(pose[6]) & 0xFFFFFFFF,
    )


def validate_pick_commit(commit: PickCommit, roster: dict[str, Any] | None,
                         scene_objects: list[Any] | tuple[Any, ...]) -> tuple[bool, str, dict[str, Any]]:
    """Verify a ViewportPickCommit still matches live roster / Stage objects.

    Rejects stale clicks (e.g. roster recycled or object deleted between pick
    and commit) so Dolly never targets the wrong hero or prop.
    """
    if commit.kind == KIND_WORLD_SURFACE:
        return True, "", {"world_pos": commit.world_pos, "distance": commit.distance}

    if commit.kind == KIND_REPLAY_HERO:
        if isinstance(roster, dict):
            live_seq = roster.get("sequence")
            if (commit.roster_sequence != 0 and live_seq is not None
                    and int(live_seq) != commit.roster_sequence):
                return False, "The player list changed while picking; pick again.", {}
        players = roster.get("players", []) if isinstance(roster, dict) else []
        matched_idx = None
        matched_player = None
        for idx, player in enumerate(players):
            if not isinstance(player, dict):
                continue
            if (int(player.get("handle", 0)) == commit.handle
                    and int(player.get("entity_index", 0)) == commit.entity_index
                    and int(player.get("model", 0)) == commit.model):
                matched_idx = idx
                matched_player = player
                break
        if matched_idx is None:
            return False, "Picked hero is no longer in the live roster; pick again.", {}
        return True, "", {
            "roster_index": matched_idx,
            "player": matched_player,
            "uid": REPLAY_UID_BIT | commit.entity_index,
        }

    # Stage object / character / light: verify uid still exists.
    for obj in scene_objects or ():
        if getattr(obj, "uid", 0) == commit.uid:
            return True, "", {"object": obj, "uid": commit.uid}
    return False, "Picked Stage object no longer exists; pick again.", {}


def handle_pick_commit(app, event: dict[str, Any], bridge, publish) -> None:
    """Validate and execute a ViewportPickCommit action in the desktop app."""
    commit = decode_pick_commit(event)
    roster = getattr(app, "attach_roster", None)
    objects = getattr(getattr(app, "project", None), "objects", ())
    ok, err, resolved = validate_pick_commit(commit, roster, objects)
    if not ok:
        app.status_text.set(err)
        publish()
        return

    anchor_name = ANCHOR_NAMES[commit.anchor]
    if commit.intent == INTENT_FOLLOW_HERO and commit.kind == KIND_REPLAY_HERO:
        from . import editor_dispatch
        from .follow_camera import FollowSettings
        ctrl = getattr(app, "controller", None)
        prev = getattr(ctrl, "_follow_settings", None)
        settings = prev if isinstance(prev, FollowSettings) else FollowSettings()
        if bridge is not None and hasattr(bridge, "editor_roster"):
            editor_dispatch.dispatch(
                app,
                {
                    "action": "start_game_follow",
                    "value": float(settings.distance),
                    "pose": [
                        float(settings.shoulder),
                        float(settings.height),
                        float(resolved["roster_index"]),
                        float(commit.handle),
                        float(commit.entity_index),
                        float(commit.model & 0xFFFFFFFF),
                        float((commit.model >> 32) & 0xFFFFFFFF),
                    ],
                },
                bridge,
                publish=publish,
            )
        elif ctrl is not None and hasattr(ctrl, "start_selected_game_follow"):
            ctrl.start_selected_game_follow(settings, dict(resolved["player"]), _from_panel=True)
            app.status_text.set("Following picked hero.")
            publish()
        return

    if commit.intent == INTENT_ATTACH_BONE_HERO and commit.kind == KIND_REPLAY_HERO:
        from . import editor_dispatch
        editor_dispatch.dispatch(app, {"action": "set_attach_target",
                                       "value": resolved["roster_index"], "pose": [0.0] * 7},
                                 bridge, publish=publish)
        return

    if commit.intent == INTENT_CINEMA_LOOK_AT and commit.kind != KIND_WORLD_SURFACE:
        from . import editor_dispatch
        editor_dispatch.dispatch(
            app,
            {"action": "set_camera_look_at", "value": float(resolved["uid"]),
             "pose": [float(commit.anchor), 1.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
            bridge, publish=publish,
        )
        app.status_text.set(f"Look-At locked to picked target ({anchor_name}).")
        return

    if commit.intent in (INTENT_DOF_FOCUS_TARGET, INTENT_WORLD_FOCUS_POINT):
        from . import editor_dispatch
        proj = getattr(app, "project", None)
        odof = getattr(proj, "optical_dof", None) if proj is not None else None
        if commit.kind == KIND_WORLD_SURFACE:
            if odof is not None and getattr(odof, "enabled", False):
                # Picking a world surface switches focus to Manual at that exact distance.
                cur_cine = getattr(proj, "cinema", None)
                if cur_cine is not None and getattr(cur_cine, "focus_uid", 0):
                    if hasattr(app, "controller"):
                        editor_dispatch.dispatch(
                            app,
                            {"action": "set_camera_focus_target", "value": 0.0,
                             "pose": [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]},
                            bridge, publish=publish,
                        )
                    else:
                        from dataclasses import replace as _dc_replace
                        proj.cinema = _dc_replace(cur_cine, focus_uid=0)
                if getattr(odof, "keyframes", ()):
                    # Preserve keyframed focus pulls: picking a 3D surface auto-keys focus at the playhead.
                    if getattr(getattr(app, "controller", None), "_stage_map", None):
                        t_now = float(getattr(app, "_anim_playhead", 0.0) or 0.0)
                    else:
                        shot_time = getattr(app, "shot_time", None)
                        raw_t = shot_time.get() if hasattr(shot_time, "get") else shot_time
                        if raw_t is None:
                            raw_t = getattr(app, "_editor_playhead", 0.0)
                        t_now = float(raw_t or 0.0)
                    nxt = odof.upsert_keyframe(t_now, focus_distance=commit.distance)
                else:
                    nxt = odof.updated(focus_distance=commit.distance)
                record = getattr(app, "_record_undo", None)
                if callable(record) and nxt != odof:
                    record()
                proj.optical_dof = nxt
                pub_odof = getattr(bridge, "configure_optical_dof", None) if bridge is not None else None
                if callable(pub_odof):
                    pub_odof(nxt)
                mark = getattr(app, "_mark_dirty", None)
                if callable(mark):
                    mark()
                if getattr(nxt, "keyframes", ()):
                    app.status_text.set(
                        f"Keyframed Optical DOF focus to picked surface ({commit.distance:.0f} u).")
                else:
                    app.status_text.set(
                        f"Optical DOF focus distance set to picked surface ({commit.distance:.0f} u).")
                publish()
                return
            editor_dispatch.dispatch(
                app,
                {"action": "set_citadel_dof_focus_distance", "value": commit.distance,
                 "pose": [0.0] * 7},
                bridge, publish=publish,
            )
            app.status_text.set(f"Focus distance set to picked surface ({commit.distance:.0f} u).")
        else:
            if odof is not None and getattr(odof, "enabled", False) and not getattr(odof, "rack_link", True):
                nxt = odof.updated(rack_link=True)
                proj.optical_dof = nxt
                pub_odof = getattr(bridge, "configure_optical_dof", None) if bridge is not None else None
                if callable(pub_odof):
                    pub_odof(nxt)
            editor_dispatch.dispatch(
                app,
                {"action": "set_camera_focus_target", "value": float(resolved["uid"]),
                 "pose": [float(commit.anchor), 0.0, 0.25, 0.0, 0.0, 0.0, 0.0]},
                bridge, publish=publish,
            )
            app.status_text.set(f"DOF focus locked to picked target ({anchor_name}).")
        return

    if commit.intent in (INTENT_LIGHT_TARGET, INTENT_LIGHT_ISOLATION) and commit.kind != KIND_WORLD_SURFACE:
        from . import editor_dispatch
        raw_ctx = int(commit.context_uid)
        is_lock_target = (commit.intent == INTENT_LIGHT_TARGET) and bool(raw_ctx & 0x8000)
        light_uid = raw_ctx & 0x7FFF
        target_uid = int(resolved.get("uid", 0))
        if light_uid > 0:
            if commit.intent == INTENT_LIGHT_ISOLATION:
                editor_dispatch.dispatch(
                    app,
                    {"action": "scene_sandbox_light_mount", "value": float(light_uid),
                     "pose": [4.0, 2.0, float(target_uid), 0.0, 0.0, 0.0, 0.0]},
                    bridge, publish=publish,
                )
                app.status_text.set("Hero-only light locked to picked hero.")
                return
            if is_lock_target:
                editor_dispatch.dispatch(
                    app,
                    {"action": "scene_sandbox_light_mount", "value": float(light_uid),
                     "pose": [3.0, 1.0, float(target_uid), float(commit.anchor), 0.0, 0.0, 0.0]},
                    bridge, publish=publish,
                )
                app.status_text.set(f"Light lock-on aimed at picked target ({anchor_name}).")
                return
            # Mount target: preserve existing non-world mount mode or default to Mounted (2).
            from . import light_mount_wire as lmw
            cur_mode = 2
            for obj in objects or ():
                if getattr(obj, "uid", 0) == light_uid:
                    m = lmw.MOUNT_MODE_CODE.get(lmw.normalize_mount_mode(getattr(obj, "mount_mode", "world")), 0)
                    if m >= 2:
                        cur_mode = m
                    break
            editor_dispatch.dispatch(
                app,
                {"action": "scene_sandbox_light_mount", "value": float(light_uid),
                 "pose": [0.0, float(cur_mode), float(target_uid), float(commit.anchor), 0.0, 0.0, 0.0]},
                bridge, publish=publish,
            )
            app.status_text.set(f"Light mount target set ({anchor_name}).")
            return

    # Constraint target / fallback: store the validated target uid.
    app._last_viewport_pick = {
        "intent": commit.intent,
        "kind": commit.kind,
        "uid": resolved.get("uid", 0),
        "anchor": anchor_name,
        "context_uid": commit.context_uid,
    }
    app.status_text.set(f"Picked target ({anchor_name}).")
    publish()
