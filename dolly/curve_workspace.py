"""Shared desktop curves, using the saved Project and normal edit callbacks.

Snapshots, viewport scales and unfinished gestures belong to presentation only.

The look follows the unified Curves editor of Kara's Camera frame (an After
Effects style graph editor shared with the in-game rail): row 1 picks the source
(Camera | Move | Face), its group tabs, Normalize and Fit; row 2 holds the
channel pills, the selected key's context ("Cam A | Key 2 of 4 | 1.85 s"), the
Ease bar (Linear | Easy Ease | Step, F9 Easy Ease) and the editable value; one
full-height graph sits under it. The selected key shows gold left and right
handles. The value range stays put while editing (it refits on open, an object or
channel change, Fit or a double-click on empty graph).

Camera keys edit through the shot callbacks; Move and Face keys (the Scene page's
selected object) through ``on_anim_edit``, the same keyframe actions the in-game
Curves dock sends, so every edit is one Undo step. On the Camera page
(``fixed_lane_height``) the page scrolls instead of an inner canvas, ``modes``
builds the Interpolation/Framing row and ``on_legend`` receives the legend text
for the card's info bubble.
"""
from __future__ import annotations

import copy
from dataclasses import dataclass, replace
import math
import tkinter as tk
from tkinter import ttk

from . import anim_timeline, rig_pose, speed_curve, ui_theme
from .curve import POSITION_LIMIT, PlotBounds, PositionBounds, TimelineView, hit_key, sample_channel
from .path import (ASPECT_MAX, ASPECT_MIN, CAMERA_EASE_PRESETS, CURVE_CHANNELS, MAX_SPEED_KEYS,
                   SPEED_EASES, SPEED_KEY_GAP, SPEED_MAX, SPEED_MIN, TANGENT_MODES, Project,
                   branch_values, camera_ease_handles, camera_key_ease, camera_plays_linear,
                   channel_value)
from .ui import art, fonts, kit_styles
from .ui.kit_controls import KitButton
from .ui.scale import chars, even_px, px, scaler, ui_scale

GROUPS = ("Position", "Rotation", "Framing", "Speed")
CHANNELS = (("x", "y", "z"), ("pitch", "yaw", "roll"), ("aspect_ratio",), ("speed",))
LABELS = {"x": "X", "y": "Y", "z": "Z", "pitch": "Pitch", "yaw": "Yaw",
          "roll": "Roll", "aspect_ratio": "Aspect ratio"}
TAB_STYLES = ("Kit.Tab.TButton", "Kit.Tab.Selected.TButton")
FIELD_WIDTH = 90      # design px: the lane value
MODE_WIDTH = 100      # design px: the Interpolation and Framing dropdowns
SOURCES = ("Camera", "Move", "Face")
EASE_LABELS = ("Linear", "Easy Ease", "Step")
EASE_GOLD = "#f2c14e"  # the in-game Curves dock's Bezier handle gold
SNAP_PIXELS = 6.0      # design px: a dragged handle snaps to Linear / Easy Ease
MOVE_PILLS = ("X", "Y", "Z", "Pitch", "Yaw", "Roll", "Scale", "Intensity", "Softness")
FACE_PILLS = ("Strength", "Blink", "Smile", "Brows", "Tilt", "Squint", "Sneer", "Pucker", "Jaw")
# Move / Face channel groups (native kMoveCurveGroups / kFaceCurveGroups).
ANIM_GROUPS = {"Move": (("Position", (0, 1, 2)), ("Rotation", (3, 4, 5)), ("Scale", (6,)),
                        ("Light", (7, 8))),
               "Face": (("Eyes", (1, 5)), ("Brows", (3, 4)), ("Mouth", (2, 6, 7, 8)),
                        ("Strength", (0,)))}
LEGEND = ("Drag keys: value / time | Drag gold handles: ease | F9 Easy Ease | Up/Down fine tune"
          " | Wheel zoom | Right-drag pan | Double-click: Fit")


def _label(parent, text="", tone="muted"):
    """A card label inside the workspace (a composite, so ttk labels stay; PLAN-5 PR1).

    At least the kit's 16 px text line tall, whatever the face's own line height.
    """
    t = ui_theme.TOKENS
    font = (ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["body"])
    room = max(0, px(ui_scale(parent), 16)-int(parent.tk.call("font", "metrics", font, "-linespace")))
    return ttk.Label(parent, text=text, style="Stage.CardMuted.TLabel", background=t["panel"],
                     foreground=t[tone], font=font, padding=(0, room//2, 0, room-room//2))


def _frame(parent):
    """A grouping frame painting the card surface (a tk frame repaints cheaper than ttk, PR4)."""
    return tk.Frame(parent, background=ui_theme.TOKENS["panel"], borderwidth=0, highlightthickness=0, takefocus=0)


def tangent_times(project, index):
    """Fixed display offsets; dragging a handle never retimes its camera."""
    keys = project.keyframes
    return tuple((keys[index+offset].time-keys[index].time)/3
                 if 0 <= index+offset < len(keys) else None for offset in (-1, 1))


def tangent_handle(bounds, timestamp, value, delta, slope, scale=1.0):
    """A compact direction arm, returning its effective shot-time offset.

    The arm is presentation, not a Bezier time weight. Its screen shortening
    must also shorten the time denominator used by a vertical drag.
    """
    if delta is None or delta == 0 or not math.isfinite(slope):
        return None
    key_x, key_y = bounds.point(timestamp, value)
    inset = 7.0*scale
    if not (bounds.left <= key_x <= bounds.right and bounds.top <= key_y <= bounds.bottom):
        return None
    pixels_per_second = (bounds.right-bounds.left)/bounds.duration
    pixels_per_unit = (bounds.bottom-bounds.top)/(bounds.high-bounds.low)
    dx, dy = delta*pixels_per_second, -delta*slope*pixels_per_unit
    length = math.hypot(dx, dy)
    if not math.isfinite(length) or length == 0:
        return None
    ux, uy = dx/length, dy/length
    arm = min(56.0*scale, max(28.0*scale, length))
    # Keep a complete grab target inside the plot, even after time zoom/pan.
    for direction, origin, low, high in ((ux, key_x, bounds.left+inset, bounds.right-inset),
                                         (uy, key_y, bounds.top+inset, bounds.bottom-inset)):
        if direction > 0:
            arm = min(arm, (high-origin)/direction)
        elif direction < 0:
            arm = min(arm, (low-origin)/direction)
    if arm < 18.0*scale:
        return None
    x, y = key_x+ux*arm, key_y+uy*arm
    effective_delta = (x-key_x)/pixels_per_second
    if effective_delta == 0 or not math.isfinite(effective_delta):
        return None
    return x, y, effective_delta


def display_values(project, channel):
    """Evaluator branch coordinates, separate from editable authored angles."""
    return branch_values(project, channel)


def valid_value(channel, value):
    return (not isinstance(value, bool) and isinstance(value, (int, float)) and math.isfinite(value)
            and (ASPECT_MIN <= value <= ASPECT_MAX if channel == "aspect_ratio" else abs(value) <= POSITION_LIMIT))


def _set_text(variable, value):
    """Assign a Tk variable only when it changes; an equal string still redraws its entry."""
    if variable.get() != value:
        variable.set(value)


def _configure_changed(widget, **options):
    """Configure only the options whose value differs from the widget's current one.

    The status poll re-syncs every lane several times a second. Re-applying an
    equal style, state or text still makes Tk re-layout and redraw the widget,
    which was most of the editor's idle CPU; the end state is the same either way.
    """
    changed = {name: value for name, value in options.items() if str(widget.cget(name)) != value}
    if changed:
        widget.configure(**changed)


def branch_offset(project, reference, channel):
    if (reference is None or not reference.keyframes or not project.keyframes
            or channel not in ("yaw", "roll") or project.rotation_mode != "shortest"
            or reference.rotation_mode != "shortest"):
        return 0.0
    turns = (display_values(project,channel)[0]-display_values(reference,channel)[0])/360.0
    # Match C++ round, including the exactly half-turn tie.
    return 360.0*(math.floor(turns+.5) if turns>=0 else math.ceil(turns-.5))


def clipped_paths(bounds, pairs):
    """Clip sampled polylines to the plot, keeping all labels outside them."""
    paths, current = [], []
    points = [bounds.point(time, value) for time, value in pairs]
    for a, b in zip(points, points[1:]):
        dx, dy = b[0]-a[0], b[1]-a[1]
        enter, leave = 0.0, 1.0
        valid = True
        for p, q in ((-dx,a[0]-bounds.left),(dx,bounds.right-a[0]),
                     (-dy,a[1]-bounds.top),(dy,bounds.bottom-a[1])):
            if p == 0:
                if q < 0:
                    valid = False
                    break
            elif p < 0:
                enter = max(enter,q/p)
            else:
                leave = min(leave,q/p)
            if enter > leave:
                valid = False
                break
        if not valid:
            if len(current) > 1:
                paths.append(current)
            current = []
            continue
        first, last = (a[0]+enter*dx,a[1]+enter*dy), (a[0]+leave*dx,a[1]+leave*dy)
        if current and current[-1] == first:
            current.append(last)
        else:
            if len(current) > 1:
                paths.append(current)
            current = [first,last]
    if len(current) > 1:
        paths.append(current)
    return paths


def secant_slopes(project, index, channel):
    """The Linear ease of camera key ``index``: slopes aiming straight at its
    neighbours (an endpoint repeats its one side), or None without one."""
    keys = project.keyframes
    if not 0 <= index < len(keys):
        return None
    value = channel_value(keys[index], channel)
    sides = []
    for other in (index - 1, index + 1):
        if 0 <= other < len(keys) and keys[other].time != keys[index].time:
            sides.append((channel_value(keys[other], channel) - value)
                         / (keys[other].time - keys[index].time))
        else:
            sides.append(None)
    if sides[0] is None and sides[1] is None:
        return None
    return (sides[0] if sides[0] is not None else sides[1],
            sides[1] if sides[1] is not None else sides[0])


def anim_list(source):
    """The timeline key list a Move / Face graph edits."""
    return "poses" if source == "Face" else "moves"


def anim_wire_channel(source, channel):
    """The keyframe action's channel: a move channel, or a face detail's
    ``rig_pose.DETAIL_IDS`` index."""
    if source == "Face":
        return rig_pose.DETAIL_IDS.index(anim_timeline.FACE_CURVE_DETAILS[channel])
    return channel


def anim_key_value(key, source, channel):
    """One graph channel of a pose / move key (None when the key lacks it)."""
    if source == "Face":
        detail = anim_timeline.FACE_CURVE_DETAILS[channel]
        group = next(name for name, details in rig_pose.GROUP_DETAILS.items() if detail in details)
        values = rig_pose.detail_values(key.get("pose") or {}, group)
        return float(values[rig_pose.GROUP_DETAILS[group].index(detail)])
    if channel < 3:
        return float(key["position"][channel])
    if channel < 6:
        return float(key["angles"][channel - 3])
    if channel == 6:
        return float(key.get("scale", 1.0))
    value = key.get(anim_timeline.MOVE_CHANNELS[channel])
    return None if value is None else float(value)


def anim_track(timeline, source, uid, channel):
    """``[(key index, time, value)]`` of ``uid``'s keys on one channel, by time."""
    rows = []
    for index, key in enumerate((timeline or {}).get(anim_list(source), [])):
        if key.get("uid") != uid:
            continue
        value = anim_key_value(key, source, channel)
        if value is not None:
            rows.append((index, float(key["time_s"]), value))
    rows.sort(key=lambda row: row[1])
    return rows


def key_handles(key):
    """The ``(x1, y1, x2, y2)`` ease of a key's segment to its next key: its
    custom Bezier, else its preset; None for a plain Step (no handles)."""
    if "bezier" in key:
        return tuple(float(value) for value in key["bezier"])
    return anim_timeline.BEZIER_PRESETS.get(key.get("easing"))


def anim_value_at(timeline, source, rows, time):
    """A channel's value at ``time``: each segment eases as its first key says."""
    if not rows:
        return 0.0
    if time <= rows[0][1]:
        return rows[0][2]
    keys = timeline[anim_list(source)]
    for (index, start, low), (_next, end, high) in zip(rows, rows[1:]):
        if start <= time < end:
            u = (time - start) / (end - start) if end > start else 1.0
            return low + (high - low) * anim_timeline.key_ease(keys[index], u)
    return rows[-1][2]


def anim_samples(timeline, source, rows, start, end, count=256):
    """Sampled ``(time, value)`` pairs, with every key time and step jump kept."""
    if end <= start:
        end = start + 1.0
    times = {start + (end - start) * number / (count - 1) for number in range(count)}
    keys = (timeline or {}).get(anim_list(source), [])
    for position, (index, key_time, _value) in enumerate(rows):
        if start <= key_time <= end:
            times.add(key_time)
        if position + 1 < len(rows) and key_handles(keys[index]) is None:
            jump = rows[position + 1][1]
            if start < jump <= end:
                times.add(math.nextafter(jump, -math.inf))
    return [(time, anim_value_at(timeline, source, rows, time)) for time in sorted(times)]


def anim_handle_points(timeline, source, rows, position):
    """The selected key's gold handles in graph space: ``"out"`` (its own
    segment's x1, y1) and ``"in"`` (the previous key's x2, y2)."""
    keys = (timeline or {}).get(anim_list(source), [])
    points = {}
    if position is None or not 0 <= position < len(rows):
        return points
    for side, first in (("out", position), ("in", position - 1)):
        if not 0 <= first < len(rows) - 1:
            continue
        index, start, low = rows[first]
        _next, end, high = rows[first + 1]
        handles = key_handles(keys[index])
        if handles is None:
            continue
        slot = 0 if side == "out" else 2
        points[side] = (start + handles[slot] * (end - start),
                        low + handles[slot + 1] * (high - low))
    return points


def anim_drag_handles(timeline, source, rows, position, side, time, value):
    """``(segment key index, handles)`` after dragging one handle to
    ``(time, value)``; a flat segment keeps the handle's ease height."""
    first = position if side == "out" else position - 1
    index, start, low = rows[first]
    _next, end, high = rows[first + 1]
    handles = list(key_handles(timeline[anim_list(source)][index]))
    slot = 0 if side == "out" else 2
    x = (time - start) / (end - start) if end > start else handles[slot]
    y = (value - low) / (high - low) if high != low else handles[slot + 1]
    handles[slot] = min(max(x, anim_timeline.BEZIER_X_RANGE[0]), anim_timeline.BEZIER_X_RANGE[1])
    handles[slot + 1] = min(max(y, anim_timeline.BEZIER_Y_RANGE[0]), anim_timeline.BEZIER_Y_RANGE[1])
    return index, anim_timeline.quantize_bezier(handles)


def anim_preset_of(handles):
    """The easing preset ``handles`` equal on the wire grid, else None."""
    grid = anim_timeline.quantize_bezier(handles)
    for name, preset in anim_timeline.BEZIER_PRESETS.items():
        if grid == anim_timeline.quantize_bezier(preset):
            return name
    return None


@dataclass
class CurveGesture:
    project: Project
    snapshot: Project
    context: tuple
    index: int
    channel: str
    time: float
    original: float


@dataclass
class TangentGesture:
    project: Project
    snapshot: Project
    context: tuple
    index: int
    channel: str
    time: float
    original: object
    slopes: tuple[float, float]


class CurveWorkspaceState:
    """Revision/session-bound transactions, shared clock and independent scales."""
    def __init__(self, on_change, view=None, on_tangent_change=None):
        self.on_change = on_change
        self.on_tangent_change = on_tangent_change
        self.view = view if view is not None else TimelineView()
        self.project, self.context = Project(), (None, None)
        self.selected, self.enabled, self.current_time = None, True, 0.0
        self.gesture = None
        self.scales = {}
        self._had_cameras = False
        self._camera_count = 0
        self._active_camera_id = None
        self._ease_signature = None
        self._angle_state = None
        self._sample_cache = {}
        self._captured_cache = None
        self._captured_signature = None
        self.tangent_error = ""

    def refresh(self, project, selected=None, current_time=0.0, context=None):
        # A caller may refresh an existing Project after an in-place mutation.
        # Cached evaluation is confined to layout/view work between refreshes.
        self._sample_cache.clear()
        self._captured_cache=None
        self._captured_signature=None
        context = self.context if context is None else tuple(context)
        if context[0] != self.context[0]:
            self.frame_all()  # a shot opened: fit it
        if bool(project.keyframes) != self._had_cameras:
            # The empty-state scale is a placeholder, never a useful range for
            # the first captured camera. Do not carry the old shot's scale back
            # through deleting all cameras either.
            self.scales.clear()
        # Adding/removing cameras, switching active camera, or changing ease/tangents
        # can push evaluated curve samples outside the old Y-axis range: refit so
        # curves never clip off the top or bottom edge, while keeping existing-key
        # value drags anchored in place.
        key_count = len(project.keyframes)
        active_cam = getattr(project, "active_camera_id", 0)
        ease_sig = tuple((k.ease, k.ease_bezier, tuple(sorted((k.tangents or {}).items())))
                         for k in project.keyframes)
        if key_count != self._camera_count or active_cam != self._active_camera_id:
            self.scales.clear()
        elif self._ease_signature is not None and ease_sig != self._ease_signature:
            self._expand_scales_for(project)
        self._had_cameras = bool(project.keyframes)
        self._camera_count = key_count
        self._active_camera_id = active_cam
        self._ease_signature = ease_sig
        self.project, self.context = project, context
        if self.view.end > self.view.start and self.view.start >= (project.duration or 1.0):
            self.view.reset()
        self.selected = (selected if isinstance(selected, int) and not isinstance(selected, bool)
                         and 0 <= selected < len(project.keyframes) else None)
        self.current_time = max(0.0, float(current_time))
        if project.keyframes:
            angles = (project.rotation_mode,display_values(project,"yaw")[0],display_values(project,"roll")[0])
            if self._angle_state is not None:
                for index,channel in enumerate(("yaw","roll"),1):
                    if (angles[0]!=self._angle_state[0] or
                            angles[0]=="shortest" and abs(angles[index]-self._angle_state[index])>=180):
                        self.scales.pop(channel,None)
            self._angle_state = angles
        if self.gesture is not None and not self.current():
            self.cancel()

    def editable(self, index=None, channel=None):
        index = self.selected if index is None else index
        return (self.enabled and isinstance(index, int) and not isinstance(index, bool)
                and 0 <= index < len(self.project.keyframes)
                and self.project.keyframes[index].source == "free"
                and (channel is None or valid_value(channel, channel_value(self.project.keyframes[index], channel))))

    def begin(self, index, channel):
        self.cancel()
        if (not isinstance(index, int) or isinstance(index, bool)
                or channel not in LABELS or not self.editable(index, channel)):
            return False
        key = self.project.keyframes[index]
        self.gesture = CurveGesture(self.project, copy.deepcopy(self.project), self.context,
                                    index, channel, key.time, channel_value(key, channel))
        return True

    def current(self):
        edit = self.gesture
        return (edit is not None and self.editable(edit.index, edit.channel)
                and self.project is edit.project and self.project == edit.snapshot
                and self.context == edit.context and self.selected == edit.index
                and self.project.keyframes[edit.index].time == edit.time)

    def commit(self, value):
        edit = self.gesture
        if (not isinstance(edit, CurveGesture) or not self.current()
                or not valid_value(edit.channel, value)):
            self.cancel()
            return False
        self.cancel()
        if value == edit.original:
            return False
        self.on_change(edit.index, edit.channel, float(value))
        return True

    def tangent_editable(self, index=None, channel=None):
        return (callable(self.on_tangent_change) and self.project.interpolation == "smooth"
                and channel in CHANNELS[0] and self.editable(index, channel))

    def begin_tangent(self, index, channel):
        self.cancel()
        self.tangent_error = ""
        if (not isinstance(index, int) or isinstance(index, bool)
                or not self.tangent_editable(index, channel)):
            return False
        self.gesture = TangentGesture(
            self.project, copy.deepcopy(self.project), self.context, index, channel,
            self.project.keyframes[index].time, self.project.camera_tangent(index, channel),
            self.project.camera_tangent_slopes(index, channel))
        return True

    def tangent_current(self):
        return (isinstance(self.gesture, TangentGesture) and self.current()
                and self.tangent_editable(self.gesture.index, self.gesture.channel))

    def tangent_preview(self, mode, incoming=None, outgoing=None):
        self.tangent_error = ""
        if not self.tangent_current():
            self.cancel()
            return None
        edit = self.gesture
        preview = copy.deepcopy(self.project)
        try:
            preview.set_camera_tangent(edit.index, edit.channel, mode,
                                       incoming=incoming, outgoing=outgoing)
        except (ValueError, TypeError, OverflowError) as error:
            self.tangent_error = str(error)
            return None
        return preview

    def commit_tangent(self, mode, incoming=None, outgoing=None):
        preview = self.tangent_preview(mode, incoming, outgoing)
        edit = self.gesture
        self.cancel()
        if preview is None:
            return False
        tangent = preview.camera_tangent(edit.index, edit.channel)
        if tangent == edit.original:
            return False
        self.on_tangent_change(edit.index, edit.channel, tangent.mode,
                               tangent.incoming, tangent.outgoing)
        return True

    def cancel(self):
        self.gesture = None

    def frame_all(self):
        self.view.reset()
        self.scales.clear()

    def refit(self, channel):
        """Fit ``channel``'s value range again on its next draw (a channel change)."""
        self.scales.pop(channel, None)

    def _expand_scales_for(self, project):
        """Expand cached Y bounds when an ease/tangent edit introduces curve overshoot."""
        if not project.keyframes or not self.scales:
            return
        start, end = self.view.window(project.duration or 1.0)
        for channel, (low, high) in list(self.scales.items()):
            values = [value for _, value in self.samples(project, channel, start, end)]
            values += display_values(project, channel)
            if not values:
                continue
            vlow, vhigh = min(values), max(values)
            if vlow < low or vhigh > high:
                nlow = min(low, vlow)
                nhigh = max(high, vhigh)
                pad = max((nhigh - nlow) * 0.12, 1e-6)
                self.scales[channel] = (nlow - (pad if vlow < low else 0.0),
                                        nhigh + (pad if vhigh > high else 0.0))

    def captured_project(self):
        signature=(id(self.project),self.context,self.project.interpolation,self.project.rotation_mode,
                   tuple((key.time,key.pitch,key.yaw,key.roll) for key in self.project.keyframes))
        if self._captured_cache is None or self._captured_signature != signature:
            project = copy.copy(self.project)
            project.keyframes = [replace(key, curve_pitch=None, curve_yaw=None, curve_roll=None)
                                 for key in self.project.keyframes]
            self._captured_cache=project
            self._captured_signature=signature
        return self._captured_cache

    def samples(self,project,channel,start,end):
        interpolation=project.lens_interpolation if channel=="aspect_ratio" else project.interpolation
        key=(id(project),self.context,channel,start,end,interpolation,project.rotation_mode,project.standard_aspect,
             tuple((frame.time,channel_value(frame,channel),frame.tangents.get(channel),frame.ease,frame.ease_bezier)
                   for frame in project.keyframes))
        item=self._sample_cache.get(key)
        if item is not None and item[0] is project:
            return item[1]
        values=sample_channel(project,channel,start,end,256)
        if len(self._sample_cache)>=32:
            self._sample_cache.clear()
        # Retain the Project alongside its values: a discarded preview's id
        # cannot be recycled into an unrelated later preview cache hit.
        self._sample_cache[key]=project,values
        return values

    def bounds(self, channel, width, height, dpi_scale=1.0):
        """Plot bounds of ``channel`` on a ``width`` x ``height`` canvas; margins in design px at ``dpi_scale``.

        The graph of [design reference]: value labels in 52 px on the left, 16 above, 14 on the
        right and 40 below for the time labels. The value range is fitted once and then
        kept across edits, so a key never jumps under the pointer; Fit, a channel change
        or a newly opened shot fit it again.
        """
        start, end = self.view.window(self.project.duration or 1.0)
        dp = lambda value: even_px(dpi_scale, value)  # noqa: E731
        rect = dp(52), dp(16), max(dp(76), width-dp(14)), max(dp(47), height-dp(40))
        if channel not in self.scales:
            values = [value for _, value in self.samples(self.project,channel,start,end)]
            values += display_values(self.project, channel)
            if channel in CURVE_CHANNELS:
                captured = self.captured_project()
                offset = branch_offset(self.project,captured,channel)
                values += [value+offset for _, value in self.samples(captured,channel,start,end)]
            low, high = (min(values), max(values)) if values else ((ASPECT_MIN, ASPECT_MAX) if channel == "aspect_ratio" else (0, 0))
            minimum = .08 if channel == "aspect_ratio" else 10 if channel in CHANNELS[0] else 3
            # Existing files can contain finite values outside the editing
            # range. Normalize the fit arithmetic so those stay readable.
            scale = max(abs(low), abs(high), 1.0)
            middle = (low/scale+high/scale)/2
            span = max(high/scale-low/scale, 2*minimum/scale, 1e-12)
            limit = float.fromhex("0x1.fffffffffffffp+1023")/scale
            self.scales[channel] = max(-limit,middle-span*.65)*scale, min(limit,middle+span*.65)*scale
        low, high = self.scales[channel]
        return PositionBounds(*rect, start, end, low, high)


def _field_pad(widget, scale):
    """Internal grid padding that makes a one-character field the kit's 90 px."""
    return max(0, (px(scale, FIELD_WIDTH)-widget.winfo_reqwidth()+1)//2)


def _blend(foreground, background, alpha):
    values = [round(int(foreground[i:i+2],16)*alpha+int(background[i:i+2],16)*(1-alpha)) for i in (1,3,5)]
    return "#"+"".join(f"{value:02x}" for value in values)


def _draw_plate(canvas, scale, width, height):
    """The graph's plate: ``field`` with radius 4 corners, opaque over the card (two rects, four corners)."""
    colors = ui_theme.TOKENS
    r = max(1, round(4*scale))
    canvas.create_rectangle(r, 0, width-r, height, fill=colors["field"], outline="", tags="plate")
    canvas.create_rectangle(0, r, width, height-r, fill=colors["field"], outline="", tags="plate")
    root = canvas.winfo_toplevel()
    for which, x, y in (("nw", 0, 0), ("ne", width-r, 0), ("sw", 0, height-r), ("se", width-r, height-r)):
        canvas.create_image(x, y, anchor="nw", tags=("plate", "plate-corner"),
                            image=art.corner_face(root, r, colors["field"], which, surface=colors["panel"]))


def _draw_grid(canvas, bounds, dp, label):
    """Three value lines and five time lines; returns a callable that (re)draws the value labels."""
    colors, font = ui_theme.TOKENS, fonts.font(canvas, "small")
    for index in range(3):
        y = bounds.top + (bounds.bottom-bounds.top)*index/2
        canvas.create_line(bounds.left, y, bounds.right, y, fill=colors["edge"])
    for index in range(5):
        x = bounds.point(bounds.start + bounds.duration*index/4, bounds.low)[0]
        canvas.create_line(x, bounds.top, x, bounds.bottom, fill=colors["edge"])

    def value_labels():
        for index in range(3):
            y = bounds.top+(bounds.bottom-bounds.top)*index/2
            canvas.create_text(bounds.left-dp(8), y, text=label(bounds.value_at(y)), anchor="e",
                               fill=colors["dim"], font=font)
    value_labels()
    return value_labels


def _draw_time_labels(canvas, bounds, dp):
    colors, font = ui_theme.TOKENS, fonts.font(canvas, "small")
    for index in range(5):
        timestamp = bounds.start+bounds.duration*index/4
        x = bounds.point(timestamp,bounds.low)[0]
        canvas.create_text(x,bounds.bottom+dp(15),text=f"{timestamp:.2f}s",
                           anchor="w" if index==0 else "e" if index==4 else "center",
                           fill=colors["dim"],font=font,tags="time-label")


def _draw_normalized(canvas, bounds, pairs, color, dp):
    """A faint overlay of another channel, scaled to its own range (Normalize)."""
    if not pairs:
        return
    values = [value for _time, value in pairs]
    low, high = min(values), max(values)
    span = high-low
    mapped = [(time, bounds.low+(bounds.high-bounds.low)*(.5 if span <= 0 else .1+.8*(value-low)/span))
              for time, value in pairs]
    for path in clipped_paths(bounds, mapped):
        canvas.create_line(*(coordinate for point in path for coordinate in point), fill=color,
                           dash=dp((4, 4)), tags="normalized")


def camera_ease_choice(key):
    """The Ease bar's choice for a camera key's outgoing segment: 0 Linear, 1 Easy
    Ease, 2 Step, None for custom handles or the shot's own interpolation."""
    ease = camera_key_ease(key)
    if ease == "linear":
        return 0
    if ease == "step":
        return 2
    if isinstance(ease, tuple):
        for number, preset in enumerate(("linear", "smooth")):
            if list(ease) == anim_timeline.quantize_bezier(list(CAMERA_EASE_PRESETS[preset])):
                return number
    return None


def _ease_bar(parent, command, labels=EASE_LABELS):
    """The Ease bar: Linear | Easy Ease | Step kit tabs side by side (or ``labels``)."""
    frame = _frame(parent)
    scale = ui_scale(parent)
    # A hairline sets the Ease bar apart from the controls before it.
    tk.Frame(frame, width=max(1, px(scale, 1)), height=px(scale, 18), background=ui_theme.TOKENS["edge"],
             borderwidth=0, highlightthickness=0).grid(row=0, column=0, padx=(0, px(scale, 10)))
    _label(frame, "Ease").grid(row=0, column=1, sticky="w", padx=(0, px(scale, 8)))
    buttons = []
    for number, label in enumerate(labels):
        button = ttk.Button(frame, text=label, style=TAB_STYLES[0], command=lambda number=number: command(number))
        button.grid(row=0, column=number+2)
        buttons.append(button)
    return frame, buttons


def _elide(widget, text, width):
    """``text`` cut with an ellipsis to fit ``width`` px in ``widget``'s font."""
    font = fonts.font(widget, "body")
    if width <= 0 or font.measure(text) <= width:
        return text
    while text and font.measure(text+"…") > width:
        text = text[:-1]
    return text+"…" if text else ""


class CameraCurveLane(tk.Frame):
    """One camera channel group, sharing the workspace's selection and shot clock."""
    def __init__(self, parent, workspace, group):
        super().__init__(parent, background=ui_theme.TOKENS["panel"], borderwidth=0, highlightthickness=0,
                         takefocus=0)
        self.scale = ui_scale(self)
        self._px = scaler(self)
        self._chars = lambda count: chars(self, count)
        self.workspace, self.group, self.channel = workspace, group, CHANNELS[group][0]
        self._bounds, self._points = None, []
        self._drag_bounds = self._drag_press_y = self._preview = None
        self._drag_value = None
        self._editing_value, self._value_origin = False, None
        self._value_error = ""
        self._pan_x = None
        self._responsive_width = None
        self._responsive_mode = None
        self._tangent_error = ""
        self._handle_points = {}
        self._handle_radius = 9.0
        self._ease_drag = None
        self._context_text = ""
        fixed = workspace.fixed_lane_height
        self.columnconfigure(0, weight=1)
        self.rowconfigure(1, weight=0 if fixed and not workspace.fill_lanes else 1)
        # Rows: header 0 (row 2 of the editor), graph 1, the workspace's curve-mode row 2
        # (when this lane hosts it), hint 3 (only for a warning or a typed draft).
        header = self.header = _frame(self)
        header.grid(row=0, column=0, sticky="ew", pady=self._px((0, 15)))
        header.columnconfigure(1, weight=1)
        self.axes = _frame(header)
        self.axes.grid(row=0, column=0, sticky="w")
        self.axis_buttons = {}
        for column, name in enumerate(CHANNELS[group] if group < 2 else ()):
            # Kit tabs side by side (34 px for X/Y/Z: the label and 13 px each side).
            button = ttk.Button(self.axes, text=LABELS[name], style=TAB_STYLES[0],
                                command=lambda name=name: self.set_channel(name))
            button.grid(row=0, column=column)
            self.axis_buttons[name] = button
        if group == 2:
            _label(self.axes, "Aspect ratio").grid(row=0,column=0,sticky="w")
        self.channel_box = ttk.Combobox(header, state="readonly", width=self._chars(7 if group == 1 else 3),
                                        values=[LABELS[name] for name in CHANNELS[group]], style="Kit.TCombobox")
        self.channel_box.current(0)
        self.channel_box.bind("<<ComboboxSelected>>", self._channel_changed)
        self.context_label = _label(header, "", tone="dim")
        self.context_label.grid(row=0, column=1, sticky="w", padx=self._px((10, 10)))
        self.reset_button = None
        if group == 1:
            # A canvas-drawn quiet kit button (N21) that is still a widget: grid, state, invoke.
            self.reset_button = KitButton(header, text="Reset", command=self._reset, kind="quiet")
            self.reset_button.grid(row=0, column=2, padx=self._px((0, 10)))
        self.ease_frame, self.ease_buttons = _ease_bar(header, self.set_ease)
        self.ease_frame.grid(row=0, column=3, sticky="e", padx=self._px((0, 10)))
        self.value_text = tk.StringVar(self, "")
        # One character wide; its grid padding makes it the kit's 90 px field.
        self.value_entry = ttk.Entry(header, textvariable=self.value_text, width=1, style="Kit.TEntry")
        self.value_entry.grid(row=0, column=4, sticky="e", ipadx=_field_pad(self.value_entry, self.scale))
        units = "units" if group == 0 else "deg" if group == 1 else "ratio"
        self.units_label = _label(header, units)
        self.units_label.grid(row=0,column=5,padx=self._px((10,0)))
        self.value_entry.bind("<FocusIn>", self._begin_value)
        self.value_entry.bind("<Return>", self._apply_value)
        self.value_entry.bind("<Escape>", self._cancel_value)
        self.value_entry.bind("<FocusOut>", self._leave_value)
        self.value_entry.bind("<KeyPress>", self._value_key)
        # The graph is a rounded field plate drawn on a canvas in the card's colour.
        self.canvas = tk.Canvas(self, background=ui_theme.TOKENS["panel"], highlightthickness=0,
                                borderwidth=0, height=px(self.scale, fixed) if fixed else self._px(145),
                                width=self._px(300), takefocus=True)
        self.canvas.grid(row=1, column=0, sticky="nsew")
        self.hint = _label(self, tone="dim")
        self.hint.grid(row=3, column=0, sticky="w", pady=self._px((15, 0)))
        self.canvas.bind("<Configure>", self._schedule_redraw)
        self.bind("<Configure>", self._responsive, add="+")
        for event, handler in (("<ButtonPress-1>", self._press), ("<B1-Motion>", self._motion),
                               ("<ButtonRelease-1>", self._release), ("<KeyPress-Up>", self._key),
                               ("<KeyPress-Down>", self._key), ("<KeyPress-Escape>", self._cancel),
                               ("<KeyPress-F9>", lambda _event: self.set_ease(1)),
                               ("<FocusOut>", self._cancel), ("<MouseWheel>", self._wheel),
                               ("<ButtonPress-3>", self._pan_press), ("<B3-Motion>", self._pan_motion)):
            self.canvas.bind(event, handler)
        self.bind("<Unmap>", self._cancel)
        self.canvas.bind("<ButtonRelease-3>", lambda _event: setattr(self, "_pan_x", None))
        self.canvas.bind("<Double-Button-1>", self._double_press)
        self._sync_value()

    @property
    def state(self):
        return self.workspace.state

    @property
    def project(self):
        return self.state.project

    @property
    def view(self):
        return self.state.view

    @property
    def selected_index(self):
        return self.state.selected

    def set_project(self, project, selected_index=None, current_time=0.0):
        self.workspace.set_project(project, selected_index, current_time)

    def set_enabled(self, enabled):
        self.workspace.set_enabled(enabled)

    def set_current_time(self, current_time):
        self.state.current_time = max(0.0, float(current_time))
        self._draw_playhead()
        speed = getattr(self.workspace, "speed_lane", None)
        if speed is not None and self.workspace.group == 3 and self.workspace.source == "Camera":
            speed.set_current_time(current_time)

    def _responsive(self, _event=None):
        width=self.winfo_width()
        if width == self._responsive_width:
            return
        self._responsive_width=width
        dp = self._px
        field = px(self.scale, FIELD_WIDTH)
        tail = self.ease_frame.winfo_reqwidth()+field+self.units_label.winfo_reqwidth()+dp(30)
        if self.reset_button is not None:
            tail += self.reset_button.winfo_reqwidth()+dp(10)
        inline = self.group<2 and width>=tail+self.axes.winfo_reqwidth()+dp(140)
        axis_width = self.axes.winfo_reqwidth() if inline or self.group==2 else self.channel_box.winfo_reqwidth()
        second_row = width<tail+axis_width+dp(140)
        if (inline,second_row) != self._responsive_mode:
            self._responsive_mode=inline,second_row
            if self.group<2 and not inline:
                self.axes.grid_remove()
                self.channel_box.grid(row=0, column=0, sticky="w")
            elif self.group<2:
                self.channel_box.grid_remove()
                self.axes.grid()
            pad = self._px((6, 0)) if second_row else 0
            self.ease_frame.grid_configure(row=1 if second_row else 0, column=0 if second_row else 3,
                                           columnspan=2 if second_row else 1,
                                           sticky="w" if second_row else "e", pady=pad)
            self.value_entry.grid_configure(row=1 if second_row else 0, column=4, pady=pad)
            self.units_label.grid_configure(row=1 if second_row else 0, column=5, pady=pad)
        self.hint.configure(wraplength=max(dp(140),width-dp(6)))
        self._sync_context()
        self.workspace._schedule_measure()

    def _context(self):
        """Row 2's context: "Cam A | Key 2 of 4 | 1.85 s"."""
        project = self.project
        name = project.camera_name(project.active_camera_id) if hasattr(project, "camera_name") else "Camera"
        index = self.selected_index
        count = len(project.keyframes)
        if index is None or not 0 <= index < count:
            return f"{name} | {count} key{'s' if count != 1 else ''}" if count else name
        return f"{name} | Key {index+1} of {count} | {project.keyframes[index].time:.2f} s"

    def _sync_context(self):
        text = self._context()
        self._context_text = text
        room = self.context_label.winfo_width() if self.context_label.winfo_ismapped() else 0
        if room <= 1:
            used = sum(widget.winfo_reqwidth() for widget in (self.axes, self.ease_frame, self.units_label))
            room = max(0, self.winfo_width()-used-px(self.scale, FIELD_WIDTH)-self._px(60))
        _configure_changed(self.context_label, text=_elide(self.context_label, text, room))

    def ease_target(self):
        """The segment the Ease bar sets: the selected key's outgoing one (the last
        key's incoming one), or None."""
        index, count = self.selected_index, len(self.project.keyframes)
        if index is None or count < 2 or not 0 <= index < count:
            return None
        return index if index+1 < count else index-1

    def ease_editable(self):
        return (callable(self.workspace.on_ease_change) and self.ease_target() is not None
                and self.state.editable(self.selected_index))

    def ease_state(self):
        """``(enabled, current)`` of the Ease bar, on every group: Linear, Easy Ease
        (the After Effects S-curve) or Step for the target segment's position,
        rotation and framing; ``current`` is None for custom handles or a segment
        without an authored ease."""
        if not self.ease_editable():
            return False, None
        return True, camera_ease_choice(self.project.keyframes[self.ease_target()])

    def set_ease(self, number):
        """Linear | Easy Ease (F9) | Step on the target segment (custom handles drop)."""
        enabled, current = self.ease_state()
        if (not enabled or number == current or number not in (0, 1, 2) or self._ease_drag is not None
                or not self.workspace.settle_numeric()):
            return "break"
        self.workspace.clear_preview()
        self.workspace.cancel_edits()
        self._send_ease(self.ease_target(), ("linear", "smooth", "step")[number], None)
        return "break"

    def _send_ease(self, index, ease, bezier):
        try:
            self.workspace.on_ease_change(index, ease, None if bezier is None else tuple(bezier))
        finally:
            self.workspace.redraw()

    def _sync_value(self):
        if self._editing_value and not self._value_current():
            self._editing_value, self._value_origin = False, None
            self._value_error = ""
        if not self._editing_value:
            project = (self._preview if self._drag_bounds is not None and self._preview is not None
                       and self.state.current() else self.project)
            key = project.keyframes[self.selected_index] if self.selected_index is not None else None
            _set_text(self.value_text, format(channel_value(key,self.channel),".8g") if key is not None else "")
        enabled = self.state.editable(channel=self.channel)
        _configure_changed(self.value_entry, state="normal" if enabled else "disabled")
        for name, button in self.axis_buttons.items():
            _configure_changed(button, style=TAB_STYLES[1 if name == self.channel else 0])
        if self.reset_button is not None:
            _configure_changed(self.reset_button, state="normal" if self.state.enabled else "disabled")
        ease_enabled, current = self.ease_state()
        for number, button in enumerate(self.ease_buttons):
            _configure_changed(button, style=TAB_STYLES[1 if number == current else 0],
                               state="normal" if ease_enabled else "disabled")
        reason = ("Pause playback or finish recording to edit" if not self.state.enabled else
                  "Select a camera key" if self.selected_index is None and self.project.keyframes else
                  "Attached camera: edit attachment offsets" if self.selected_index is not None
                  and self.project.keyframes[self.selected_index].source != "free" else
                  "Existing authored value exceeds the editor range" if self.selected_index is not None
                  and not enabled else
                  self._value_error if self._value_error else
                  "Enter applies; Escape cancels" if self._editing_value else "")
        hint, color = reason, ui_theme.TOKENS["warn"] if self._value_error else ui_theme.TOKENS["dim"]
        if self._tangent_error:
            hint, color = self._tangent_error, ui_theme.TOKENS["warn"]
        _configure_changed(self.hint, text=hint, foreground=color)
        # One full-height graph: the hint line shows only a warning or a typed draft.
        shown = bool(hint)
        if shown != (self.hint.winfo_manager() == "grid"):
            if shown:
                self.hint.grid()
            else:
                self.hint.grid_remove()
            self.workspace._schedule_measure()
        self._sync_context()

    def set_channel(self, channel):
        if channel not in CHANNELS[self.group] or channel == self.channel:
            return
        self._cancel()
        self.channel = channel
        self.state.refit(channel)
        self.channel_box.current(CHANNELS[self.group].index(channel))
        self._sync_value()
        self._redraw()

    def _channel_changed(self, _event=None):
        index = self.channel_box.current()
        if 0 <= index < len(CHANNELS[self.group]):
            self.set_channel(CHANNELS[self.group][index])

    def _reset(self):
        if self.workspace.settle_numeric() and self.state.enabled:
            self.workspace.on_reset(self.channel)

    def _begin_value(self, _event=None):
        if self._value_current():
            return
        self.workspace.clear_preview()
        if self.state.begin(self.selected_index, self.channel):
            self._editing_value, self._value_origin = True, self.state.gesture
            self._value_error = ""
            # Idle formatting is presentation only. Every edit starts from the
            # exact authored double, so focus/Enter cannot round the saved key.
            self.value_text.set(repr(self.state.gesture.original))
            self._sync_value()

    def _value_key(self, _event=None):
        if not self._editing_value:
            self._begin_value()
        self._value_error = ""

    def _leave_value(self,_event=None):
        if self._editing_value:
            return self._apply_value()
        return "break"

    def _value_current(self):
        return (self._editing_value and self.state.gesture is self._value_origin
                and self.state.current() and self.state.gesture.channel == self.channel)

    def _apply_value(self, _event=None):
        if not self._value_current():
            self._cancel_value()
            return "break"
        try:
            value = float(self.value_text.get())
        except (ValueError, OverflowError):
            value = math.nan
        if not valid_value(self.channel, value):
            self._value_error = (f"Enter a finite value from {ASPECT_MIN:g} to {ASPECT_MAX:g}" if self.group==2 else
                                 "Enter a finite value within 100 million")
            self._sync_value()
            return "break"
        self._editing_value, self._value_origin = False, None
        self._value_error = ""
        self.state.commit(value)
        self.workspace.redraw()
        return "break"

    def _cancel_value(self, _event=None):
        if self._editing_value and self.state.gesture is self._value_origin:
            self.state.cancel()
        self._editing_value, self._value_origin = False, None
        self._value_error = ""
        if hasattr(self, "value_text"):
            self._sync_value()
        return "break"

    def _schedule_redraw(self, _event=None):
        self.workspace.schedule_redraw()

    def _redraw(self, _event=None):
        if not hasattr(self, "canvas"):
            return
        self._sync_value()
        canvas = self.canvas
        canvas.delete("all")
        self._handle_points = {}
        width, height = canvas.winfo_width(), canvas.winfo_height()
        dp = self._px
        if width < dp(110) or height < dp(65):
            return
        bounds = self._drag_bounds or self.state.bounds(self.channel, width, height, self.scale)
        self._bounds = bounds
        colors = ui_theme.TOKENS
        font = fonts.font(canvas, "small")
        _draw_plate(canvas, self.scale, width, height)
        value_labels = _draw_grid(canvas, bounds, dp, lambda value: (
            f"{value:.3f}" if self.group == 2 else f"{value:.1f}" if abs(value)<10000 else
            f"{value:.0f}" if abs(value)<1e10 else f"{value:.4g}"))
        if not self.project.keyframes:
            canvas.create_text((bounds.left+bounds.right)/2, (bounds.top+bounds.bottom)/2,
                               text="Capture a camera to start a curve", fill=colors["muted"], font=font)
            self._points = []
            canvas.tag_raise("plate-corner")
            return
        accent = colors["curve_"+self.channel] if self.group == 0 else colors["curve_rotation"] if self.group == 1 else colors["accent"]
        def line(project, color, dash=None, offset=0.0, width=1, tag="curve"):
            pairs = self.state.samples(project,self.channel,bounds.start,bounds.end)
            for path in clipped_paths(bounds,[(time,value+offset) for time,value in pairs]):
                coordinates = [coordinate for point in path for coordinate in point]
                canvas.create_line(*coordinates, fill=color, width=width, dash=dash, tags=tag)
        project = self._preview or self.project
        if self.workspace.normalize_var.get():
            for other in CHANNELS[self.group]:
                if other != self.channel:
                    _draw_normalized(canvas, bounds, self.state.samples(project, other, bounds.start, bounds.end),
                                     _blend(colors["curve_"+other] if self.group == 0 else colors["curve_rotation"],
                                            colors["field"], .4), dp)
        if self.group == 1:
            captured = self.state.captured_project()
            line(captured,colors["muted"],dp((1,5)),branch_offset(self.project,captured,self.channel),tag="captured")
        if self.group == 2 and bounds.low <= self.project.standard_aspect <= bounds.high:
            y = bounds.point(bounds.start, self.project.standard_aspect)[1]
            canvas.create_line(bounds.left, y, bounds.right, y, fill=colors["muted"], dash=dp((1, 5)))
        draft_offset = branch_offset(self.project,project,self.channel) if self._preview is not None else 0.0
        line(project,accent,offset=draft_offset,width=1.5*self.scale,tag="current")
        self._draw_ease_handles(project, bounds, draft_offset)
        self._points = [
            (px, min(max(py, bounds.top + dp(2)), bounds.bottom - dp(2)))
            for px, py in (bounds.point(key.time, value + draft_offset)
                           for key, value in zip(project.keyframes, display_values(project, self.channel)))
        ]
        for index, (x, y) in enumerate(self._points):
            if not bounds.left <= x <= bounds.right:
                continue
            # Unselected keys: 9 px diamonds in the plate's fill with the key stroke ([design reference]).
            if index == self.selected_index:
                radius, fill, outline, stroke = dp(5), colors["text"], accent, 1.5*self.scale
            else:
                radius, fill, outline, stroke = 4.5*self.scale, colors["field"], colors["curve_key"], 1.2*self.scale
            canvas.create_polygon(x, y-radius, x+radius, y, x, y+radius, x-radius, y,
                                  fill=fill, outline=outline, width=stroke, tags="keys")
        # Mask overflow, then redraw gutter labels so sampled paths cannot
        # run behind them. Canvas itself clips outside the drawing surface.
        canvas.create_rectangle(0, 0, bounds.left-1, height, fill=colors["field"], outline="", tags="mask")
        value_labels()
        _draw_time_labels(canvas, bounds, dp)
        # The mask covered the plate's left corners: they go back on top.
        canvas.tag_raise("plate-corner")
        self._draw_playhead()

    def _draw_plate(self, width, height):
        _draw_plate(self.canvas, self.scale, width, height)

    def _segment_screen(self, project, first, bounds, offset=0.0):
        """Segment ``first`` .. ``first+1`` on screen and its signed vertical span (a
        flat segment uses 48 px, as the Move / Face graph does)."""
        scale = self.scale
        values = display_values(project, self.channel)
        keys = project.keyframes
        p0 = bounds.point(keys[first].time, values[first]+offset)
        p1 = bounds.point(keys[first+1].time, values[first+1]+offset)
        p0 = (p0[0], min(max(p0[1], bounds.top+2*scale), bounds.bottom-2*scale))
        p1 = (p1[0], min(max(p1[1], bounds.top+2*scale), bounds.bottom-2*scale))
        flat = abs(p1[1]-p0[1]) < 24.0*scale
        dy = ((48.0*scale) if (p0[1]-bounds.top < 64.0*scale) else (-48.0*scale)) if flat else (p1[1]-p0[1])
        return p0, p1, flat, dy

    _handle_screen = staticmethod(lambda p0, p1, flat, dy, side, hx, hy: (
        p0[0]+hx*(p1[0]-p0[0]),
        p0[1]+hy*dy if not flat or side == "out" else p1[1]+(1.0-hy)*dy))

    def _ease_sides(self, project):
        """``(side, first segment key)`` of the selected key's handles: its right
        ("out", x1 / y1 of its segment) and left ("in", x2 / y2 of the previous
        one); the first key also shows its segment's partner handle."""
        index, count = self.selected_index, len(project.keyframes)
        if index is None or count < 2 or not 0 <= index < count:
            return ()
        sides = []
        if index+1 < count:
            sides.append(("out", index))
            if index == 0:
                sides.append(("in", 0))
        if index > 0:
            sides.append(("in", index-1))
            if index+1 == count:
                sides.append(("out", index-1))
        return tuple(sides)

    def _draw_ease_handles(self, project, bounds, offset=0.0):
        """After Effects ease handles: gold circles on the selected key's sides (a
        Step segment shows none). A handle's x is the share of the segment's time,
        its y the progress toward the next key's value."""
        scale = max(.75, min(3.0, float(self.tk.call("tk", "scaling"))/(4/3)))
        self._handle_radius = 9*scale
        if not self.ease_editable():
            return
        arm = _blend(EASE_GOLD, ui_theme.TOKENS["field"], .7)
        drag = self._ease_drag
        for side, first in self._ease_sides(project):
            key = project.keyframes[first]
            if drag is not None and drag["first"] == first:
                handles = drag["handles"]
            elif camera_key_ease(key) == "step":
                continue
            else:
                handles = camera_ease_handles(key, plays_linear=camera_plays_linear(project))
            p0, p1, flat, dy = self._segment_screen(project, first, bounds, offset)
            if p1[0]-p0[0] < 12.0*scale:
                continue
            slot = 0 if side == "out" else 2
            x, y = self._handle_screen(p0, p1, flat, dy, side, handles[slot], handles[slot+1])
            anchor = p0 if side == "out" else p1
            self.canvas.create_line(anchor[0], anchor[1], x, y, fill=arm, width=max(1, scale), tags="ease-line")
            if bounds.left-1 <= x <= bounds.right+1 and bounds.top-1 <= y <= bounds.bottom+1:
                self._handle_points[(side, first)] = (x, y)
                radius = 3.5*scale
                self.canvas.create_oval(x-radius, y-radius, x+radius, y+radius, fill=EASE_GOLD,
                                        outline=EASE_GOLD, tags=("ease-handle", "ease-"+side))

    _blend = staticmethod(_blend)

    def _draw_playhead(self):
        self.canvas.delete("playhead")
        if self._bounds is not None and self._bounds.start <= self.state.current_time <= self._bounds.end:
            x = self._bounds.point(self.state.current_time, self._bounds.low)[0]
            self.canvas.create_line(x, self._bounds.top, x, self._bounds.bottom,
                                    fill=ui_theme.TOKENS["accent"], dash=self._px((3,3)), tags="playhead")

    def _press(self, event):
        if not self.state.enabled or not self.workspace.settle_numeric():
            return "break"
        self.canvas.focus_set()
        self.workspace.cancel_edits()
        self._tangent_error = ""
        self._ease_drag = None
        for (side, first), (x, y) in self._handle_points.items():
            if (event.x-x)**2+(event.y-y)**2 <= self._handle_radius**2 and self.ease_editable():
                key = self.project.keyframes[first]
                handles = camera_ease_handles(key, plays_linear=camera_plays_linear(self.project))
                self._ease_drag = {"side": side, "first": first, "handles": list(handles),
                                   "original": (key.ease, key.ease_bezier), "result": None}
                self._drag_bounds, self._drag_press_y = self._bounds, event.y
                return "break"
        index = hit_key(self._points, event.x, event.y, self._px(12))
        if index is None or self._bounds is None or not self._bounds.top <= event.y <= self._bounds.bottom:
            return
        self.workspace.select(index)
        if self.state.begin(index, self.channel):
            self._drag_bounds, self._drag_press_y = self._bounds, event.y
        self._redraw()

    def _double_press(self, event):
        # Tk substitutes Double-Button for the second ordinary press. A quick
        # click to select, then a drag, must still start an editable gesture.
        if (hit_key(self._points, event.x, event.y, self._px(12)) is not None
                or any((event.x-x)**2+(event.y-y)**2 <= self._handle_radius**2
                       for x, y in self._handle_points.values())):
            self._press(event)
        else:
            self.workspace.frame_all()
        return "break"

    def _motion(self, event):
        if self._drag_bounds is None:
            return
        if self._ease_drag is not None:
            return self._move_ease_handle(event)
        if not self.state.current() or self.state.gesture.channel != self.channel:
            self._cancel()
            return
        edit = self.state.gesture
        value = edit.original + (self._drag_bounds.value_at(event.y)-self._drag_bounds.value_at(self._drag_press_y))
        if not math.isfinite(value):
            self._cancel()
            return
        value = max(ASPECT_MIN,min(ASPECT_MAX,value)) if self.group == 2 else value
        if not valid_value(self.channel, value):
            self._cancel()
            return
        self._preview = copy.copy(self.project)
        self._preview.keyframes = list(self.project.keyframes)
        field = "curve_"+self.channel if self.group == 1 else self.channel
        self._preview.keyframes[edit.index] = replace(self.project.keyframes[edit.index], **{field:value})
        try:
            self._preview.validate()
        except (ValueError, TypeError, OverflowError) as error:
            self._preview = self._drag_value = None
            self._value_error = str(error)
            self.workspace.offer_preview(None, edit)
            self._redraw()
            return
        self._value_error = ""
        self._drag_value = value
        self.workspace.offer_preview(self._preview, edit)
        self._redraw()

    def _move_ease_handle(self, event):
        """Drag a gold handle in 2D: the segment bends live (a drafted Project drawn
        in place) and snaps within a few pixels to Linear or Easy Ease."""
        drag, bounds = self._ease_drag, self._drag_bounds
        first, side = drag["first"], drag["side"]
        if not self.ease_editable() or not 0 <= first < len(self.project.keyframes)-1:
            return self._cancel()
        p0, p1, flat, dy = self._segment_screen(self.project, first, bounds)
        span_x = max(1.0, p1[0]-p0[0])
        hx = (event.x-p0[0])/span_x
        hy = (event.y-p0[1])/dy if not flat or side == "out" else 1.0-(event.y-p1[1])/dy
        slot = 0 if side == "out" else 2
        handles = list(drag["handles"])
        handles[slot] = min(max(hx, anim_timeline.BEZIER_X_RANGE[0]), anim_timeline.BEZIER_X_RANGE[1])
        handles[slot+1] = min(max(hy, anim_timeline.BEZIER_Y_RANGE[0]), anim_timeline.BEZIER_Y_RANGE[1])
        handles = anim_timeline.quantize_bezier(handles)
        here = self._handle_screen(p0, p1, flat, dy, side, handles[slot], handles[slot+1])
        for preset in ("linear", "smooth"):
            target = CAMERA_EASE_PRESETS[preset]
            there = self._handle_screen(p0, p1, flat, dy, side, target[slot], target[slot+1])
            if math.hypot(here[0]-there[0], here[1]-there[1]) <= SNAP_PIXELS*self.scale:
                handles[slot], handles[slot+1] = target[slot], target[slot+1]
                handles = anim_timeline.quantize_bezier(handles)
                break
        drag["handles"] = handles
        drag["result"] = tuple(handles)
        preview = copy.copy(self.project)
        preview.keyframes = list(self.project.keyframes)
        preview.keyframes[first] = replace(self.project.keyframes[first], ease=None, ease_bezier=tuple(handles))
        self._preview = preview
        self._redraw()
        return "break"

    def _release(self, _event=None):
        if self._drag_bounds is None:
            return
        self.workspace.clear_preview()
        value = self._drag_value
        ease = self._ease_drag
        self._ease_drag = None
        self._drag_bounds = self._drag_press_y = self._drag_value = self._preview = None
        if ease is not None:
            self.state.cancel()
            handles = ease["result"]
            if handles is None:
                self.workspace.redraw()
                return
            # Back on a preset: the preset itself, without custom handles.
            preset = next((name for name in ("linear", "smooth")
                           if list(handles) == anim_timeline.quantize_bezier(list(CAMERA_EASE_PRESETS[name]))),
                          None)
            wanted = (preset, None) if preset is not None else (None, tuple(handles))
            original = ease["original"]
            if wanted == original or (preset is not None and original[0] is None and original[1] is not None
                                      and list(original[1]) == list(handles)):
                self.workspace.redraw()
                return
            self._send_ease(ease["first"], *wanted)
            return
        if value is not None:
            self.state.commit(value)
        else:
            self.state.cancel()
        self.workspace.redraw()

    def _cancel(self, _event=None):
        self.workspace.clear_preview()
        self._drag_bounds = self._drag_press_y = self._preview = self._drag_value = None
        self._ease_drag = None
        self.state.cancel()
        self._cancel_value()
        if hasattr(self,"canvas"):
            self._redraw()
        return "break"

    def _key(self, event):
        if self._drag_bounds is not None or not self.state.begin(self.selected_index,self.channel):
            return "break"
        increment = (.1 if event.state & 1 else .01) if self.group == 2 else (10 if event.state & 1 else 1)
        if event.keysym == "Down":
            increment = -increment
        value = self.state.gesture.original+increment
        if self.group == 2:
            value = round(max(ASPECT_MIN,min(ASPECT_MAX,value)),4)
        self.state.commit(value)
        self.workspace.redraw()
        return "break"

    def _wheel(self,event):
        if self._bounds is None or not self.workspace.settle_numeric():
            return "break"
        self.workspace.cancel_edits()
        fraction=(min(max(event.x,self._bounds.left),self._bounds.right)-self._bounds.left)/max(1,self._bounds.right-self._bounds.left)
        start,end=self.view.window(self.project.duration or 1)
        previous=self.view.start,self.view.end
        self.view.zoom(.85**(event.delta/120),start+(end-start)*fraction,self.project.duration or 1)
        if self.view.window(self.project.duration or 1) != (start,end):
            self.workspace.schedule_redraw()
        else:
            self.view.start,self.view.end=previous
        return "break"

    def _pan_press(self,event):
        if self._drag_bounds is not None:
            return self._cancel()  # right-click cancels a drag (Escape too)
        if self._bounds is not None and self.workspace.settle_numeric():
            self.workspace.cancel_edits()
            self._pan_x = event.x

    def _pan_motion(self,event):
        if self._pan_x is not None and self._bounds is not None:
            self.view.pan(-(event.x-self._pan_x)/max(1,self._bounds.right-self._bounds.left)*self._bounds.duration,
                          self.project.duration or 1)
            self._pan_x = event.x
            self.workspace.schedule_redraw()


@dataclass
class AnimDrag:
    """A Move / Face graph gesture: a key (value and time) or one gold handle."""
    kind: str            # "key" or "handle"
    index: int           # the key (or the handle's segment key) in the timeline list
    x: float
    y: float
    time: float
    value: float
    bounds: object
    timeline: dict
    side: str = ""
    position: int = 0
    low: float = 0.0
    high: float = 0.0
    draft: dict | None = None
    result: tuple | None = None


class AnimCurveLane(tk.Frame):
    """Move or Face keys of the Scene page's selected object, one channel at a time."""
    def __init__(self, parent, workspace):
        super().__init__(parent, background=ui_theme.TOKENS["panel"], borderwidth=0, highlightthickness=0,
                         takefocus=0)
        self.scale = ui_scale(self)
        self._px = scaler(self)
        self.workspace = workspace
        self.view = TimelineView()
        self._bounds, self._points, self._rows = None, [], []
        self._range, self._fit_key = None, None
        self._drag = None
        self._handle_points = {}
        self._handle_radius = 9.0
        self._pan_x = None
        self._editing_value = False
        self._value_error = ""
        self._responsive_mode = None
        self._responsive_width = None
        self._context_text = ""
        self._uid = 0
        fixed = workspace.fixed_lane_height
        self.columnconfigure(0, weight=1)
        self.rowconfigure(1, weight=0 if fixed and not workspace.fill_lanes else 1)
        header = self.header = _frame(self)
        header.grid(row=0, column=0, sticky="ew", pady=self._px((0, 15)))
        header.columnconfigure(1, weight=1)
        self.pills = _frame(header)
        self.pills.grid(row=0, column=0, sticky="w")
        self.pill_buttons = [ttk.Button(self.pills, text="", style=TAB_STYLES[0],
                                        command=lambda slot=slot: self._pick_pill(slot)) for slot in range(4)]
        self.context_label = _label(header, "", tone="dim")
        self.context_label.grid(row=0, column=1, sticky="w", padx=self._px((10, 10)))
        self.custom_label = _label(header, "", tone="warn")
        self.custom_label.grid(row=0, column=2, sticky="e", padx=self._px((0, 6)))
        self.ease_frame, self.ease_buttons = _ease_bar(header, self.set_ease)
        self.ease_frame.grid(row=0, column=3, sticky="e", padx=self._px((0, 10)))
        self.value_text = tk.StringVar(self, "")
        self.value_entry = ttk.Entry(header, textvariable=self.value_text, width=1, style="Kit.TEntry")
        self.value_entry.grid(row=0, column=4, sticky="e", ipadx=_field_pad(self.value_entry, self.scale))
        self.value_entry.bind("<FocusIn>", self._begin_value)
        self.value_entry.bind("<Return>", self._apply_value)
        self.value_entry.bind("<Escape>", self._cancel_value)
        self.value_entry.bind("<FocusOut>", self._leave_value)
        self.value_entry.bind("<KeyPress>", lambda _event: setattr(self, "_value_error", ""))
        self.canvas = tk.Canvas(self, background=ui_theme.TOKENS["panel"], highlightthickness=0,
                                borderwidth=0, height=px(self.scale, fixed) if fixed else self._px(145),
                                width=self._px(300), takefocus=True)
        self.canvas.grid(row=1, column=0, sticky="nsew")
        self.hint = _label(self, tone="dim")
        self.hint.grid(row=3, column=0, sticky="w", pady=self._px((15, 0)))
        self.canvas.bind("<Configure>", lambda _event: self.workspace.schedule_redraw())
        self.bind("<Configure>", self._responsive, add="+")
        for event, handler in (("<ButtonPress-1>", self._press), ("<B1-Motion>", self._motion),
                               ("<ButtonRelease-1>", self._release), ("<KeyPress-Up>", self._key),
                               ("<KeyPress-Down>", self._key), ("<KeyPress-Escape>", self.cancel),
                               ("<KeyPress-F9>", lambda _event: self.set_ease(1)),
                               ("<FocusOut>", self.cancel), ("<MouseWheel>", self._wheel),
                               ("<ButtonPress-3>", self._pan_press), ("<B3-Motion>", self._pan_motion),
                               ("<Double-Button-1>", self._double_press)):
            self.canvas.bind(event, handler)
        self.canvas.bind("<ButtonRelease-3>", lambda _event: setattr(self, "_pan_x", None))
        self.bind("<Unmap>", self.cancel)

    # -- what the graph shows ----------------------------------------------------------------
    @property
    def source(self):
        return self.workspace.source

    @property
    def channel(self):
        return self.workspace.anim_channel[self.source]

    def resolve(self):
        """``(timeline, object, message)``: the selected object's keys, or why there are none."""
        context = self.workspace.anim_context() if callable(self.workspace.anim_context) else None
        if not context:
            return {}, None, "Move and Face curves edit the Scene page's objects"
        timeline, objects, selected = context
        timeline = timeline or {}
        obj = objects[selected] if isinstance(selected, int) and 0 <= selected < len(objects) else None
        if obj is None:
            return timeline, None, "Select an object on the Scene page to edit its curves"
        if self.source == "Face" and not getattr(obj, "is_character", False):
            return timeline, None, "Face curves belong to a character"
        return timeline, obj, ""

    def _selected_position(self, rows):
        index = self.workspace.anim_selected.get(self.source)
        for position, row in enumerate(rows):
            if row[0] == index:
                return position
        return None

    def _duration(self, timeline, rows):
        last = max((row[1] for row in rows), default=0.0)
        return max(anim_timeline.settings(timeline)[0] if timeline else 1.0, last, 1.0)

    def _value_format(self, value):
        if self.source == "Face":
            return f"{value:.0f}"
        if self.channel in (6, 8):
            return f"{value:.3f}"
        return f"{value:.1f}" if abs(value) < 10000 else f"{value:.0f}"

    def _fit(self, timeline, rows, start, end):
        values = [value for _time, value in anim_samples(timeline, self.source, rows, start, end)] if rows else []
        values += [row[2] for row in rows]
        low, high = (min(values), max(values)) if values else (0.0, 1.0)
        minimum = (5.0 if self.source == "Face" else 10.0 if self.channel < 3 else 3.0 if self.channel < 6
                   else .1 if self.channel in (6, 8) else 1.0)
        middle = (low+high)/2
        span = max(high-low, 2*minimum)
        return middle-span*.65, middle+span*.65

    def refit(self):
        self._fit_key = None
        self.view.reset()

    # -- header ------------------------------------------------------------------------------
    def _pick_pill(self, slot):
        channels = ANIM_GROUPS[self.source][self.workspace.anim_group[self.source]][1]
        if slot < len(channels) and channels[slot] != self.channel:
            self.cancel()
            self.workspace.anim_channel[self.source] = channels[slot]
            self.workspace.redraw()

    def _responsive(self, _event=None):
        width = self.winfo_width()
        if width == self._responsive_width:
            return
        self._responsive_width = width
        dp = self._px
        tail = (self.ease_frame.winfo_reqwidth()+px(self.scale, FIELD_WIDTH)+self.custom_label.winfo_reqwidth()
                +self.pills.winfo_reqwidth()+dp(170))
        second_row = width < tail
        if second_row != self._responsive_mode:
            self._responsive_mode = second_row
            pad = self._px((6, 0)) if second_row else 0
            self.ease_frame.grid_configure(row=1 if second_row else 0, column=0 if second_row else 3,
                                           columnspan=2 if second_row else 1,
                                           sticky="w" if second_row else "e", pady=pad)
            self.value_entry.grid_configure(row=1 if second_row else 0, column=4, pady=pad)
        self.hint.configure(wraplength=max(dp(140), width-dp(6)))
        self.workspace._schedule_measure()

    def _sync_header(self, timeline, obj, rows, position, message):
        source, group = self.source, self.workspace.anim_group[self.source]
        channels = ANIM_GROUPS[source][group][1]
        names = FACE_PILLS if source == "Face" else MOVE_PILLS
        for slot, button in enumerate(self.pill_buttons):
            if slot < len(channels):
                _configure_changed(button, text=names[channels[slot]],
                                   style=TAB_STYLES[1 if channels[slot] == self.channel else 0])
                if not button.winfo_manager():
                    button.grid(row=0, column=slot)
            elif button.winfo_manager():
                button.grid_remove()
        keys = timeline.get(anim_list(source), []) if timeline else []
        key = keys[rows[position][0]] if position is not None else None
        editable = self.workspace.state.enabled and key is not None
        custom = key is not None and "bezier" in key
        # EASINGS run linear, smooth, step: the Ease bar's Linear | Easy Ease | Step.
        current = None if key is None or custom else anim_timeline.EASINGS.index(key["easing"])
        for number, button in enumerate(self.ease_buttons):
            _configure_changed(button, style=TAB_STYLES[1 if number == current else 0],
                               state="normal" if editable else "disabled")
        _configure_changed(self.custom_label, text="Custom" if custom or (self._drag and self._drag.kind == "handle") else "",
                           foreground=EASE_GOLD)
        if not self._editing_value:
            value = rows[position][2] if position is not None else None
            if self._drag is not None and self._drag.kind == "key" and self._drag.result is not None:
                value = self._drag.result[1]
            _set_text(self.value_text, self._value_format(value) if value is not None else "")
        _configure_changed(self.value_entry, state="normal" if editable else "disabled")
        name = (getattr(obj, "name", "") or "Object") if obj is not None else ("Face" if source == "Face" else "Move")
        if position is not None:
            shown_time = rows[position][1]
            if self._drag is not None and self._drag.kind == "key" and self._drag.result is not None:
                shown_time = self._drag.result[0]
            text = f"{name} | Key {position+1} of {len(rows)} | {shown_time:.2f} s"
        elif obj is not None:
            text = f"{name} | {len(rows)} key{'s' if len(rows) != 1 else ''}"
        else:
            text = ""
        self._context_text = text
        room = self.context_label.winfo_width() if self.context_label.winfo_ismapped() else 0
        if room <= 1:
            used = sum(widget.winfo_reqwidth() for widget in (self.pills, self.ease_frame))
            room = max(0, self.winfo_width()-used-px(self.scale, FIELD_WIDTH)-self._px(60))
        _configure_changed(self.context_label, text=_elide(self.context_label, text, room))
        hint = (self._value_error or ("Pause playback or finish recording to edit"
                                      if not self.workspace.state.enabled else
                                      "Enter applies; Escape cancels" if self._editing_value else ""))
        _configure_changed(self.hint, text=hint, foreground=ui_theme.TOKENS["warn" if self._value_error else "dim"])
        if bool(hint) != (self.hint.winfo_manager() == "grid"):
            if hint:
                self.hint.grid()
            else:
                self.hint.grid_remove()
            self.workspace._schedule_measure()

    # -- drawing -----------------------------------------------------------------------------
    def _redraw(self, _event=None):
        timeline, obj, message = self.resolve()
        uid = int(getattr(obj, "uid", 0) or 0) if obj is not None else 0
        drag = self._drag
        shown = drag.draft if drag is not None and drag.draft is not None else timeline
        rows = anim_track(shown, self.source, uid, self.channel) if obj is not None else []
        if uid != self._uid:
            self._uid = uid
            self.cancel_drag()
        if self.workspace.anim_selected.get(self.source) is not None and self._selected_position(rows) is None \
                and drag is None:
            self.workspace.anim_selected[self.source] = None
        position = self._selected_position(rows)
        self._rows = rows
        self._sync_header(shown, obj, rows, position, message)
        canvas = self.canvas
        canvas.delete("all")
        self._handle_points = {}
        width, height = canvas.winfo_width(), canvas.winfo_height()
        dp = self._px
        if width < dp(110) or height < dp(65):
            return
        duration = self._duration(timeline, rows)
        start, end = self.view.window(duration)
        fit_key = (self.source, uid, self.channel, bool(rows))
        if drag is not None:
            bounds = drag.bounds
        else:
            if fit_key != self._fit_key or self._range is None:
                self._fit_key, self._range = fit_key, self._fit(timeline, rows, *self.view.window(duration))
            rect = even_px(self.scale, 52), even_px(self.scale, 16), \
                max(even_px(self.scale, 76), width-even_px(self.scale, 14)), \
                max(even_px(self.scale, 47), height-even_px(self.scale, 40))
            bounds = PositionBounds(*rect, start, end, *self._range)
        self._bounds = bounds
        colors = ui_theme.TOKENS
        font = fonts.font(canvas, "small")
        _draw_plate(canvas, self.scale, width, height)
        value_labels = _draw_grid(canvas, bounds, dp, self._value_format)
        empty = message or ("" if rows else
                            ("No face keys yet: key the face on the Scene page or in Stage Anim"
                             if self.source == "Face" else
                             "Intensity and softness belong to a light" if self.channel >= 7
                             and any(key.get("uid") == uid for key in timeline.get("moves", [])) else
                             "No move keys yet: key the object on the Scene page or in Stage Anim"))
        if empty:
            canvas.create_text((bounds.left+bounds.right)/2, (bounds.top+bounds.bottom)/2, text=empty,
                               fill=colors["muted"], font=font)
            self._points = []
            _draw_time_labels(canvas, bounds, dp)
            canvas.tag_raise("plate-corner")
            return
        source = self.source
        accent = (colors["curve_"+CHANNELS[0][self.channel]] if source == "Move" and self.channel < 3 else
                  colors["curve_rotation"] if source == "Move" and self.channel < 6 else colors["accent"])
        if self.workspace.normalize_var.get():
            for other in ANIM_GROUPS[source][self.workspace.anim_group[source]][1]:
                if other != self.channel:
                    other_rows = anim_track(shown, source, uid, other)
                    if other_rows:
                        other_color = (colors["curve_"+CHANNELS[0][other]] if source == "Move" and other < 3 else
                                       colors["curve_rotation"] if source == "Move" and other < 6 else
                                       colors["accent"])
                        _draw_normalized(canvas, bounds, anim_samples(shown, source, other_rows, bounds.start,
                                                                      bounds.end),
                                         _blend(other_color, colors["field"], .4), dp)
        for path in clipped_paths(bounds, anim_samples(shown, source, rows, bounds.start, bounds.end)):
            canvas.create_line(*(coordinate for point in path for coordinate in point), fill=accent,
                               width=1.5*self.scale, tags="current")
        self._draw_handles(shown, rows, position, bounds)
        self._points = [
            (px, min(max(py, bounds.top + dp(2)), bounds.bottom - dp(2)))
            for px, py in (bounds.point(time, value) for _index, time, value in rows)
        ]
        for number, (x, y) in enumerate(self._points):
            if not bounds.left <= x <= bounds.right:
                continue
            if number == position:
                radius, fill, outline, stroke = dp(5), colors["text"], accent, 1.5*self.scale
            else:
                radius, fill, outline, stroke = 4.5*self.scale, colors["field"], colors["curve_key"], 1.2*self.scale
            canvas.create_polygon(x, y-radius, x+radius, y, x, y+radius, x-radius, y,
                                  fill=fill, outline=outline, width=stroke, tags="keys")
        canvas.create_rectangle(0, 0, bounds.left-1, height, fill=colors["field"], outline="", tags="mask")
        value_labels()
        _draw_time_labels(canvas, bounds, dp)
        canvas.tag_raise("plate-corner")

    def _segment_screen(self, rows, first, bounds, scale):
        """Screen-space segment endpoints and signed vertical span; flat/near-flat
        segments use a 48 px span inside the plot box so vertical handle drags stay
        smooth and never freeze or explode."""
        p0 = bounds.point(rows[first][1], rows[first][2])
        p1 = bounds.point(rows[first + 1][1], rows[first + 1][2])
        p0 = (p0[0], min(max(p0[1], bounds.top + 2 * scale), bounds.bottom - 2 * scale))
        p1 = (p1[0], min(max(p1[1], bounds.top + 2 * scale), bounds.bottom - 2 * scale))
        flat = abs(p1[1] - p0[1]) < 24.0 * scale
        dy = ((48.0 * scale) if (p0[1] - bounds.top < 64.0 * scale) else (-48.0 * scale)) if flat else (p1[1] - p0[1])
        return p0, p1, flat, dy

    @staticmethod
    def _handle_screen(p0, p1, flat, dy, side, hx, hy):
        px = p0[0] + hx * (p1[0] - p0[0])
        if not flat or side == "out":
            py = p0[1] + hy * dy
        else:
            py = p1[1] + (1.0 - hy) * dy
        return px, py

    def _draw_handles(self, timeline, rows, position, bounds):
        scale = max(.75, min(3.0, float(self.tk.call("tk", "scaling"))/(4/3)))
        self._handle_radius = 9*scale
        if position is None or not self.workspace.state.enabled:
            return
        arm = _blend(EASE_GOLD, ui_theme.TOKENS["field"], .7)
        keys = (timeline or {}).get(anim_list(self.source), [])
        for side, first in (("out", position), ("in", position - 1)):
            if not 0 <= first < len(rows) - 1:
                continue
            handles = key_handles(keys[rows[first][0]])
            if handles is None:
                continue
            p0, p1, flat, dy = self._segment_screen(rows, first, bounds, scale)
            if p1[0] - p0[0] < 12.0 * scale:
                continue
            slot = 0 if side == "out" else 2
            x, y = self._handle_screen(p0, p1, flat, dy, side, handles[slot], handles[slot + 1])
            anchor = p0 if side == "out" else p1
            self.canvas.create_line(anchor[0], anchor[1], x, y, fill=arm,
                                    width=max(1, scale), tags="ease-line")
            if bounds.left-1 <= x <= bounds.right+1 and bounds.top-1 <= y <= bounds.bottom+1:
                self._handle_points[side] = (x, y)
                radius = 3.5*scale
                self.canvas.create_oval(x-radius, y-radius, x+radius, y+radius, fill=EASE_GOLD,
                                        outline=EASE_GOLD, tags=("ease-handle", "ease-"+side))

    # -- gestures ----------------------------------------------------------------------------
    def _edit(self, index, pose):
        """Send one keyframe action (one Undo step); False when it was refused."""
        callback = self.workspace.on_anim_edit
        if not callable(callback):
            return False
        try:
            done = callback(anim_list(self.source), index, [float(value) for value in pose])
        finally:
            self.workspace.redraw()
        return done is not False

    def set_ease(self, number):
        """Linear | Easy Ease (F9) | Step on the selected key (its custom handles drop)."""
        position = self._selected_position(self._rows)
        if position is None or self._drag is not None or not self.workspace.state.enabled \
                or number not in (0, 1, 2) or not self.settle():
            return "break"
        easing = anim_timeline.EASINGS.index(("linear", "smooth", "step")[number])
        self._edit(self._rows[position][0], [2, easing, 0, 0, 0, 0, 0])
        return "break"

    def _press(self, event):
        if not self.workspace.state.enabled or not self.settle():
            return "break"
        self.canvas.focus_set()
        self.cancel_drag()
        timeline, obj, _message = self.resolve()
        bounds, rows = self._bounds, self._rows
        if bounds is None or obj is None:
            return "break"
        position = self._selected_position(rows)
        for side, (x, y) in self._handle_points.items():
            if (event.x-x)**2+(event.y-y)**2 <= self._handle_radius**2 and position is not None:
                first = position if side == "out" else position-1
                self._drag = AnimDrag("handle", rows[first][0], event.x, event.y, rows[position][1],
                                      rows[position][2], bounds, timeline, side=side, position=position)
                return "break"
        hit = hit_key(self._points, event.x, event.y, self._px(12))
        if hit is None:
            return "break"
        self.workspace.anim_selected[self.source] = rows[hit][0]
        low = rows[hit-1][1]+2*anim_timeline.SAME_TIME if hit > 0 else 0.0
        high = (rows[hit+1][1]-2*anim_timeline.SAME_TIME if hit+1 < len(rows)
                else anim_timeline.DURATION_MAX)
        self._drag = AnimDrag("key", rows[hit][0], event.x, event.y, rows[hit][1], rows[hit][2], bounds,
                              timeline, position=hit, low=low, high=high)
        self._redraw()
        return "break"

    def _motion(self, event):
        drag = self._drag
        if drag is None:
            return
        bounds, name = drag.bounds, anim_list(self.source)
        try:
            if drag.kind == "key":
                value = drag.value+bounds.value_at(event.y)-bounds.value_at(drag.y)
                moved = abs(event.x-drag.x) >= 4*self.scale
                time = drag.time+(bounds.time_at(event.x)-bounds.time_at(drag.x) if moved else 0.0)
                time = round(min(max(time, drag.low), drag.high), 4)
                draft = anim_timeline.set_key_value(drag.timeline, name, drag.index,
                                                    anim_wire_channel(self.source, self.channel), value)
                if time != drag.time:
                    draft = anim_timeline.retime_key(draft, name, drag.index, time)
                shown = anim_key_value(draft[name][drag.index], self.source, self.channel)
                drag.draft, drag.result = draft, (time, shown, value)
            else:
                rows = anim_track(drag.timeline, self.source, self._uid, self.channel)
                first = drag.position if drag.side == "out" else drag.position - 1
                index = rows[first][0]
                handles = list(key_handles(drag.timeline[name][index]))
                p0, p1, flat, dy = self._segment_screen(rows, first, bounds, self.scale)
                slot = 0 if drag.side == "out" else 2
                span_x = max(1.0, p1[0] - p0[0])
                hx = (event.x - p0[0]) / span_x
                if not flat or drag.side == "out":
                    hy = (event.y - p0[1]) / dy
                else:
                    hy = 1.0 - (event.y - p1[1]) / dy
                handles[slot] = min(max(hx, anim_timeline.BEZIER_X_RANGE[0]), anim_timeline.BEZIER_X_RANGE[1])
                handles[slot + 1] = min(max(hy, anim_timeline.BEZIER_Y_RANGE[0]), anim_timeline.BEZIER_Y_RANGE[1])
                handles = anim_timeline.quantize_bezier(handles)
                handles = self._snap(drag.timeline, rows, drag.position, drag.side, handles, bounds)
                drag.draft = anim_timeline.set_key_bezier(drag.timeline, name, index, handles)
                drag.result = (index, tuple(handles))
        except (ValueError, TypeError, OverflowError) as error:
            self._value_error = str(error)
            return
        self._value_error = ""
        self._redraw()

    def _snap(self, timeline, rows, position, side, handles, bounds):
        """A handle within a few pixels of the Linear or Easy Ease handle takes its place."""
        first = position if side == "out" else position-1
        slot = 0 if side == "out" else 2
        p0, p1, flat, dy = self._segment_screen(rows, first, bounds, self.scale)
        here = self._handle_screen(p0, p1, flat, dy, side, handles[slot], handles[slot + 1])
        for preset in ("linear", "smooth"):
            target = anim_timeline.BEZIER_PRESETS[preset]
            there = self._handle_screen(p0, p1, flat, dy, side, target[slot], target[slot + 1])
            if math.hypot(here[0]-there[0], here[1]-there[1]) <= SNAP_PIXELS*self.scale:
                snapped = list(handles)
                snapped[slot], snapped[slot+1] = target[slot], target[slot+1]
                return anim_timeline.quantize_bezier(snapped)
        return handles

    def _release(self, _event=None):
        drag = self._drag
        if drag is None:
            return
        self._drag = None
        if drag.result is None:
            self._redraw()
            return
        if drag.kind == "key":
            time, _shown, value = drag.result
            retime = time != drag.time
            self._edit(drag.index, [4, anim_wire_channel(self.source, self.channel), value, 1 if retime else 0,
                                    time if retime else 0, 0, 0])
        else:
            index, handles = drag.result
            preset = anim_preset_of(handles)
            key = drag.timeline[anim_list(self.source)][index]
            if list(handles) == anim_timeline.quantize_bezier(key_handles(key)) and (
                    preset is None or "bezier" not in key):
                self._redraw()  # put back where it was: no edit
            elif preset is not None:
                self._edit(index, [2, anim_timeline.EASINGS.index(preset), 0, 0, 0, 0, 0])
            else:
                self._edit(index, [5, *handles, 0, 0])

    def cancel_drag(self):
        self._drag = None

    def cancel(self, _event=None):
        """Escape / right-click: drop a drag without an edit."""
        had = self._drag is not None
        self.cancel_drag()
        if self._editing_value:
            self._cancel_value()
        elif had:
            self._redraw()
        return "break"

    def _double_press(self, event):
        if hit_key(self._points, event.x, event.y, self._px(12)) is not None or any(
                (event.x-x)**2+(event.y-y)**2 <= self._handle_radius**2 for x, y in self._handle_points.values()):
            return self._press(event)
        self.workspace.frame_all()
        return "break"

    def _key(self, event):
        position = self._selected_position(self._rows)
        if self._drag is not None or position is None or not self.workspace.state.enabled:
            return "break"
        step = (10 if event.state & 1 else 1)*(.01 if self.source == "Move" and self.channel in (6, 8) else 1)
        value = self._rows[position][2]+(step if event.keysym == "Up" else -step)
        self._edit(self._rows[position][0], [4, anim_wire_channel(self.source, self.channel), value, 0, 0, 0, 0])
        return "break"

    def _wheel(self, event):
        if self._bounds is None or self._drag is not None:
            return "break"
        timeline, _obj, _message = self.resolve()
        duration = self._duration(timeline, self._rows)
        fraction = (min(max(event.x, self._bounds.left), self._bounds.right)-self._bounds.left)/max(
            1, self._bounds.right-self._bounds.left)
        start, end = self.view.window(duration)
        self.view.zoom(.85**(event.delta/120), start+(end-start)*fraction, duration)
        self.workspace.schedule_redraw()
        return "break"

    def _pan_press(self, event):
        if self._drag is not None:
            return self.cancel()
        self._pan_x = event.x
        return "break"

    def _pan_motion(self, event):
        if self._pan_x is None or self._bounds is None:
            return
        timeline, _obj, _message = self.resolve()
        self.view.pan(-(event.x-self._pan_x)/max(1, self._bounds.right-self._bounds.left)*self._bounds.duration,
                      self._duration(timeline, self._rows))
        self._pan_x = event.x
        self.workspace.schedule_redraw()

    # -- the value field ---------------------------------------------------------------------
    def _begin_value(self, _event=None):
        if self._selected_position(self._rows) is not None:
            self._editing_value = True
            self._redraw()

    def _apply_value(self, _event=None):
        position = self._selected_position(self._rows)
        if not self._editing_value or position is None:
            return self._cancel_value()
        try:
            value = float(self.value_text.get())
        except (ValueError, OverflowError):
            value = math.nan
        if not math.isfinite(value):
            self._value_error = "Enter a finite value; Escape cancels"
            self._redraw()
            return "break"
        self._editing_value = False
        self._value_error = ""
        if value != self._rows[position][2]:
            self._edit(self._rows[position][0], [4, anim_wire_channel(self.source, self.channel), value,
                                                 0, 0, 0, 0])
        else:
            self._redraw()
        return "break"

    def _leave_value(self, _event=None):
        if self._editing_value:
            return self._apply_value()

    def _cancel_value(self, _event=None):
        self._editing_value = False
        self._value_error = ""
        self._redraw()
        return "break"

    def settle(self):
        """Apply a typed value before another action; False while it is invalid."""
        if self._editing_value:
            self._apply_value()
        return not self._editing_value


SPEED_EASE_LABELS = ("Linear", "Smooth", "Step")
SPEED_GRID = (0.05, 0.1, 0.25, 0.5, 2.0, 4.0)
SPEED_SNAP = 0.03       # a dragged speed within this of 1.00x snaps to it
SPEED_EMPTY_HINT = "Constant 1.0x. Double-click the graph or press + Key to add a speed key."
SPEED_LEGEND = ("Drag keys: speed / time | Double-click: add a key | Delete removes the selected key"
                " | Wheel zoom | Right-drag pan")


def speed_axis_label(speed):
    """A speed grid label: ``0.25x``, ``2x``."""
    return f"{speed:g}x"


def snap_speed(speed):
    """A dragged speed: clamped to the editing range, 0.01 steps, 1.00x within ``SPEED_SNAP``."""
    speed = round(min(SPEED_MAX, max(SPEED_MIN, float(speed))), 2)
    return 1.0 if abs(speed-1.0) <= SPEED_SNAP else speed


class SpeedCurveLane(tk.Frame):
    """The shot's speed curve (``Project.speed_keys``) on a log2 value axis.

    A drag is a local draft (the graph and readouts follow it); the release sends one
    ``on_speed_edit(op, index, time_s, speed, ease)`` (``speed_curve`` ops 0 add, 1 edit,
    2 ease, 3 delete, 4 reset), one Undo step. There is no live preview.
    """
    def __init__(self, parent, workspace):
        super().__init__(parent, background=ui_theme.TOKENS["panel"], borderwidth=0, highlightthickness=0,
                         takefocus=0)
        self.scale = ui_scale(self)
        self._px = scaler(self)
        self.workspace = workspace
        self.selected = None
        self._bounds, self._points = None, []
        self._drag = None          # {"index", "keys", "moved"} while a key is dragged
        self._draft = None         # the dragged keys (a list of SpeedKey) or None
        self._pan_x = None
        self._editing_value = False
        self._value_error = ""
        self._context_text = ""
        self._map_cache = None
        fixed = workspace.fixed_lane_height
        self.columnconfigure(0, weight=1)
        self.rowconfigure(1, weight=0 if fixed and not workspace.fill_lanes else 1)
        header = self.header = _frame(self)
        header.grid(row=0, column=0, sticky="ew", pady=self._px((0, 15)))
        header.columnconfigure(3, weight=1)
        self.add_button = KitButton(header, text="+ Key", kind="quiet", command=self.add_key)
        self.add_button.grid(row=0, column=0, sticky="w")
        self.delete_button = KitButton(header, text="Delete", kind="quiet", command=self.delete_key)
        self.delete_button.grid(row=0, column=1, sticky="w", padx=self._px((10, 0)))
        self.reset_button = KitButton(header, text="Reset 1.0x", kind="quiet", command=self.reset)
        self.reset_button.grid(row=0, column=2, sticky="w", padx=self._px((10, 0)))
        self.context_label = _label(header, "", tone="dim")
        self.context_label.grid(row=0, column=3, sticky="w", padx=self._px((10, 10)))
        self.ease_frame, self.ease_buttons = _ease_bar(header, self.set_ease, SPEED_EASE_LABELS)
        self.ease_frame.grid(row=0, column=4, sticky="e", padx=self._px((0, 10)))
        self.value_text = tk.StringVar(self, "")
        self.value_entry = ttk.Entry(header, textvariable=self.value_text, width=1, style="Kit.TEntry")
        self.value_entry.grid(row=0, column=5, sticky="e", ipadx=_field_pad(self.value_entry, self.scale))
        self.units_label = _label(header, "x")
        self.units_label.grid(row=0, column=6, padx=self._px((10, 0)))
        self.value_entry.bind("<FocusIn>", self._begin_value)
        self.value_entry.bind("<Return>", self._apply_value)
        self.value_entry.bind("<Escape>", self._cancel_value)
        self.value_entry.bind("<FocusOut>", self._leave_value)
        self.value_entry.bind("<KeyPress>", self._value_key)
        # Readouts: the output length of the shot and the speed under the playhead.
        readouts = self.readouts = _frame(header)
        readouts.grid(row=1, column=0, columnspan=7, sticky="w", pady=self._px((10, 0)))
        self.output_label = _label(readouts, "")
        self.output_label.grid(row=0, column=0, sticky="w")
        self.playhead_label = _label(readouts, "", tone="dim")
        self.playhead_label.grid(row=0, column=1, sticky="w", padx=self._px((20, 0)))
        self.canvas = tk.Canvas(self, background=ui_theme.TOKENS["panel"], highlightthickness=0,
                                borderwidth=0, height=px(self.scale, fixed) if fixed else self._px(145),
                                width=self._px(300), takefocus=True)
        self.canvas.grid(row=1, column=0, sticky="nsew")
        self.hint = _label(self, tone="dim")
        self.hint.grid(row=3, column=0, sticky="w", pady=self._px((15, 0)))
        self.canvas.bind("<Configure>", lambda _event: self.workspace.schedule_redraw())
        for event, handler in (("<ButtonPress-1>", self._press), ("<B1-Motion>", self._motion),
                               ("<ButtonRelease-1>", self._release), ("<Double-Button-1>", self._double_press),
                               ("<KeyPress-Delete>", self._delete_key_event),
                               ("<KeyPress-BackSpace>", self._delete_key_event),
                               ("<KeyPress-Escape>", self.cancel), ("<FocusOut>", self.cancel),
                               ("<MouseWheel>", self._wheel), ("<ButtonPress-3>", self._pan_press),
                               ("<B3-Motion>", self._pan_motion)):
            self.canvas.bind(event, handler)
        self.canvas.bind("<ButtonRelease-3>", lambda _event: setattr(self, "_pan_x", None))
        self.bind("<Unmap>", self.cancel)
        self._sync_value()

    # -- model ------------------------------------------------------------------------------
    @property
    def state(self):
        return self.workspace.state

    @property
    def project(self):
        return self.state.project

    @property
    def view(self):
        return self.state.view

    def duration(self):
        duration = float(self.project.duration or 0.0)
        return duration if duration > 0 else 1.0

    def keys(self):
        """The keys shown: the drag's draft, else the shot's."""
        return self._draft if self._draft is not None else list(self.project.speed_keys)

    def editable(self):
        return self.state.enabled and callable(self.workspace.on_speed_edit)

    def _selected(self):
        keys = self.keys()
        index = self.selected
        return index if isinstance(index, int) and 0 <= index < len(keys) else None

    def speed_map(self, keys=None):
        """The keys' map at gain 1 (cached per keys and duration)."""
        keys = self.keys() if keys is None else keys
        signature = (tuple((key.time_s, key.speed, key.ease) for key in keys), float(self.project.duration or 0.0))
        if self._map_cache is None or self._map_cache[0] != signature:
            self._map_cache = signature, speed_curve.compile_map(keys, self.duration()) if keys else None
        return self._map_cache[1]

    def output_text(self):
        """"Output: 12.4 s (shot 10.0 s)"."""
        shot = float(self.project.duration or 0.0)
        speed_map = self.speed_map()
        out = speed_map.out_duration if speed_map is not None else shot
        return f"Output: {speed_curve.format_seconds(out)} (shot {speed_curve.format_seconds(shot)})"

    def playhead_text(self):
        """"0.35x at playhead"."""
        speed_map = self.speed_map()
        time = min(max(0.0, self.state.current_time), self.duration())
        speed = speed_map.speed_at(time) if speed_map is not None else 1.0
        return f"{speed:.2f}x at playhead"

    def _context(self):
        keys, index = self.keys(), self._selected()
        if not keys:
            return "No speed keys"
        if index is None:
            return f"{len(keys)} speed key{'s' if len(keys) != 1 else ''}"
        return f"Key {index+1} of {len(keys)} | {keys[index].time_s:.2f} s"

    # -- header -----------------------------------------------------------------------------
    def _sync_value(self):
        keys, index = self.keys(), self._selected()
        if self.selected is not None and index is None:
            self.selected = None
        editable = self.editable()
        if not self._editing_value:
            _set_text(self.value_text, f"{keys[index].speed:.2f}" if index is not None else "")
        _configure_changed(self.value_entry, state="normal" if editable and index is not None else "disabled")
        _configure_changed(self.add_button, state="normal" if editable and len(keys) < MAX_SPEED_KEYS
                           else "disabled")
        _configure_changed(self.delete_button, state="normal" if editable and index is not None else "disabled")
        _configure_changed(self.reset_button, state="normal" if editable and keys else "disabled")
        current = SPEED_EASES.index(keys[index].ease) if index is not None else None
        for number, button in enumerate(self.ease_buttons):
            _configure_changed(button, style=TAB_STYLES[1 if number == current else 0],
                               state="normal" if editable and index is not None else "disabled")
        self._context_text = self._context()
        _configure_changed(self.context_label, text=self._context_text)
        self._sync_readouts()
        hint, color = ("Pause playback or finish recording to edit" if not self.state.enabled else
                       self._value_error if self._value_error else
                       "Enter applies; Escape cancels" if self._editing_value else
                       SPEED_EMPTY_HINT if not keys else ""), ui_theme.TOKENS["dim"]
        if self._value_error:
            color = ui_theme.TOKENS["warn"]
        _configure_changed(self.hint, text=hint, foreground=color)
        shown = bool(hint)
        if shown != (self.hint.winfo_manager() == "grid"):
            if shown:
                self.hint.grid()
            else:
                self.hint.grid_remove()
            self.workspace._schedule_measure()

    def _sync_readouts(self):
        _configure_changed(self.output_label, text=self.output_text())
        _configure_changed(self.playhead_label, text=self.playhead_text())

    def set_current_time(self, current_time):
        self.state.current_time = max(0.0, float(current_time))
        self._sync_readouts()
        self._draw_playhead()

    # -- edits ------------------------------------------------------------------------------
    def _send(self, op, index=None, time_s=None, speed=None, ease=None):
        """One speed edit through the app (one Undo step); returns its result."""
        if not self.editable():
            return False
        try:
            result = self.workspace.on_speed_edit(op, index, time_s, speed, ease)
        finally:
            self._draft = self._drag = None
        if op == speed_curve.SPEED_ADD and isinstance(result, int) and not isinstance(result, bool):
            self.selected = result
        elif op in (speed_curve.SPEED_DELETE, speed_curve.SPEED_RESET) and result:
            self.selected = None
        self.workspace.redraw()
        return result

    def _ready(self):
        if not self.editable() or not self.workspace.settle_numeric():
            return False
        self.workspace.cancel_edits()
        return True

    def add_key(self):
        """+ Key: a key at the playhead keeping the curve's value there (Smooth)."""
        if self._ready() and len(self.project.speed_keys) < MAX_SPEED_KEYS:
            time = round(min(max(0.0, self.state.current_time), self.duration()), 4)
            self._send(speed_curve.SPEED_ADD, None, time, None, "smooth")

    def delete_key(self):
        index = self.selected
        if self._ready() and isinstance(index, int) and 0 <= index < len(self.project.speed_keys):
            self._send(speed_curve.SPEED_DELETE, index)

    def reset(self):
        if self._ready() and self.project.speed_keys:
            self._send(speed_curve.SPEED_RESET)

    def set_ease(self, number):
        """Linear | Smooth | Step on the selected key's outgoing segment."""
        index = self.selected
        if (number not in range(len(SPEED_EASES)) or not isinstance(index, int)
                or not 0 <= index < len(self.project.speed_keys)
                or self.project.speed_keys[index].ease == SPEED_EASES[number] or not self._ready()):
            return "break"
        self._send(speed_curve.SPEED_EASE, index, None, None, SPEED_EASES[number])
        return "break"

    def _delete_key_event(self, _event=None):
        self.delete_key()
        return "break"

    # -- typed speed --------------------------------------------------------------------------
    def _begin_value(self, _event=None):
        if self._editing_value or self._selected() is None or not self.editable():
            return
        self._editing_value, self._value_error = True, ""
        self._sync_value()

    def _value_key(self, _event=None):
        if not self._editing_value:
            self._begin_value()
        self._value_error = ""

    def _leave_value(self, _event=None):
        if self._editing_value:
            return self._apply_value()
        return "break"

    def _apply_value(self, _event=None):
        index = self._selected()
        if not self._editing_value or index is None or not self.editable():
            self._cancel_value()
            return "break"
        try:
            speed = float(self.value_text.get().strip().rstrip("xX").strip())
            if not math.isfinite(speed) or not SPEED_MIN <= speed <= SPEED_MAX:
                raise ValueError
        except ValueError:
            self._value_error = f"Speed must be {SPEED_MIN:g}x to {SPEED_MAX:g}x"
            self._sync_value()
            return "break"
        self._editing_value, self._value_error = False, ""
        key = self.project.speed_keys[index]
        speed = round(speed, 4)
        if speed != key.speed:
            self._send(speed_curve.SPEED_EDIT, index, key.time_s, speed, key.ease)
        else:
            self._sync_value()
        return "break"

    def _cancel_value(self, _event=None):
        self._editing_value, self._value_error = False, ""
        self._sync_value()
        return "break"

    def settle(self):
        """Apply a typed speed before another action; False while it is invalid."""
        if self._editing_value:
            self._apply_value()
        return not self._editing_value

    # -- graph --------------------------------------------------------------------------------
    def bounds(self, width, height):
        start, end = self.view.window(self.duration())
        dp = lambda value: even_px(self.scale, value)  # noqa: E731
        return PlotBounds(dp(52), dp(16), max(dp(76), width-dp(14)), max(dp(47), height-dp(40)),
                          start, end, math.log2(SPEED_MIN), math.log2(SPEED_MAX))

    def point(self, time, speed):
        return self._bounds.point(time, math.log2(min(SPEED_MAX, max(SPEED_MIN, speed))))

    def _redraw(self, _event=None):
        self._sync_value()
        canvas = self.canvas
        canvas.delete("all")
        width, height = canvas.winfo_width(), canvas.winfo_height()
        dp = self._px
        if width < dp(110) or height < dp(65):
            self._bounds, self._points = None, []
            return
        bounds = self._bounds = self.bounds(width, height)
        colors, font = ui_theme.TOKENS, fonts.font(canvas, "small")
        _draw_plate(canvas, self.scale, width, height)
        for speed in SPEED_GRID:
            y = self.point(bounds.start, speed)[1]
            canvas.create_line(bounds.left, y, bounds.right, y, fill=colors["edge"], tags="grid")
        y = self.point(bounds.start, 1.0)[1]
        canvas.create_line(bounds.left, y, bounds.right, y, fill=colors["edge"], dash=dp((6, 4)),
                           tags=("grid", "unity"))
        for index in range(5):
            x = bounds.point(bounds.start+bounds.duration*index/4, bounds.low)[0]
            canvas.create_line(x, bounds.top, x, bounds.bottom, fill=colors["edge"], tags="grid")
        keys, duration = self.keys(), self.duration()
        pairs = [(time, math.log2(min(SPEED_MAX, max(SPEED_MIN, speed))))
                 for time, speed in speed_curve.curve_points(keys, duration)]
        for path in clipped_paths(bounds, pairs):
            canvas.create_line(*(coordinate for point in path for coordinate in point),
                               fill=colors["curve_rotation"], width=max(1, round(1.5*self.scale)), tags="curve")
        self._points = []
        if not keys:
            canvas.create_text((bounds.left+bounds.right)/2, bounds.top+dp(14), text="Constant 1.0x",
                               fill=colors["muted"], font=font, tags="empty")
        selected = self._selected()
        for index, key in enumerate(keys):
            x, y = self.point(key.time_s, key.speed)
            self._points.append((x, y))
            if not bounds.left-1 <= x <= bounds.right+1:
                continue
            if index == selected:
                radius, fill, outline, stroke = dp(5), colors["text"], colors["curve_key"], 1.2*self.scale
            else:
                radius, fill, outline, stroke = 4.5*self.scale, colors["field"], colors["curve_key"], 1.2*self.scale
            canvas.create_polygon(x, y-radius, x+radius, y, x, y+radius, x-radius, y,
                                  fill=fill, outline=outline, width=stroke, tags="keys")
        canvas.create_rectangle(0, 0, bounds.left-1, height, fill=colors["field"], outline="", tags="mask")
        for speed in (*SPEED_GRID, 1.0):
            canvas.create_text(bounds.left-dp(8), self.point(bounds.start, speed)[1], text=speed_axis_label(speed),
                               anchor="e", fill=colors["dim"], font=font, tags="value-label")
        _draw_time_labels(canvas, bounds, dp)
        canvas.tag_raise("plate-corner")
        self._draw_playhead()

    def _draw_playhead(self):
        self.canvas.delete("playhead")
        if self._bounds is not None and self._bounds.start <= self.state.current_time <= self._bounds.end:
            x = self._bounds.point(self.state.current_time, self._bounds.low)[0]
            self.canvas.create_line(x, self._bounds.top, x, self._bounds.bottom,
                                    fill=ui_theme.TOKENS["accent"], dash=self._px((3, 3)), tags="playhead")

    # -- pointer ------------------------------------------------------------------------------
    def _press(self, event):
        if not self.editable() or not self.workspace.settle_numeric():
            return "break"
        self.canvas.focus_set()
        self.workspace.cancel_edits()
        if self._bounds is None:
            return "break"
        index = hit_key(self._points, event.x, event.y, self._px(12))
        if index is None:
            if self._bounds.top <= event.y <= self._bounds.bottom and self.selected is not None:
                self.selected = None
                self._redraw()
            return "break"
        self.selected = index
        self._drag = {"index": index, "keys": list(self.project.speed_keys), "moved": False}
        self._redraw()
        return "break"

    def drafted(self, x, y):
        """The drag's (time_s, speed) for the pointer at ``x``, ``y``."""
        drag, bounds = self._drag, self._bounds
        keys, index = drag["keys"], drag["index"]
        limit = max(self.duration(), keys[-1].time_s)
        low = keys[index-1].time_s+SPEED_KEY_GAP if index > 0 else 0.0
        high = keys[index+1].time_s-SPEED_KEY_GAP if index+1 < len(keys) else limit
        time = round(min(max(bounds.time_at(x), min(low, high), 0.0), max(low, high), limit), 4)
        return time, snap_speed(2.0**bounds.value_at(y))

    def _motion(self, event):
        drag = self._drag
        if drag is None or self._bounds is None:
            return "break"
        if not self.editable() or list(self.project.speed_keys) != drag["keys"]:
            return self.cancel()
        time, speed = self.drafted(event.x, event.y)
        keys = list(drag["keys"])
        keys[drag["index"]] = replace(keys[drag["index"]], time_s=time, speed=speed)
        drag["moved"] = True
        self._draft = keys
        self._redraw()
        return "break"

    def _release(self, _event=None):
        drag, draft = self._drag, self._draft
        self._drag = self._draft = None
        if drag is None:
            return "break"
        if (draft is not None and drag["moved"] and self.editable()
                and list(self.project.speed_keys) == drag["keys"]):
            key, original = draft[drag["index"]], drag["keys"][drag["index"]]
            if (key.time_s, key.speed) != (original.time_s, original.speed):
                self._send(speed_curve.SPEED_EDIT, drag["index"], key.time_s, key.speed, key.ease)
                return "break"
        self._redraw()
        return "break"

    def _double_press(self, event):
        if not self.editable() or self._bounds is None or not self.workspace.settle_numeric():
            return "break"
        bounds = self._bounds
        if (hit_key(self._points, event.x, event.y, self._px(12)) is not None
                or not bounds.left <= event.x <= bounds.right or not bounds.top <= event.y <= bounds.bottom
                or len(self.project.speed_keys) >= MAX_SPEED_KEYS):
            return "break"
        self.workspace.cancel_edits()
        time = round(min(max(0.0, bounds.time_at(event.x)), self.duration()), 4)
        self._send(speed_curve.SPEED_ADD, None, time, None, "smooth")
        return "break"

    def cancel_drag(self):
        self._drag = self._draft = None

    def cancel(self, _event=None):
        if self._drag is not None or self._draft is not None:
            self.cancel_drag()
            self._redraw()
        return "break"

    def _wheel(self, event):
        if self._bounds is None or self._drag is not None or not self.workspace.settle_numeric():
            return "break"
        bounds = self._bounds
        fraction = (min(max(event.x, bounds.left), bounds.right)-bounds.left)/max(1, bounds.right-bounds.left)
        start, end = self.view.window(self.duration())
        self.view.zoom(.85**(event.delta/120), start+(end-start)*fraction, self.duration())
        self.workspace.schedule_redraw()
        return "break"

    def _pan_press(self, event):
        if self._drag is not None:
            return self.cancel()
        self._pan_x = event.x
        return "break"

    def _pan_motion(self, event):
        if self._pan_x is None or self._bounds is None:
            return
        self.view.pan(-(event.x-self._pan_x)/max(1, self._bounds.right-self._bounds.left)*self._bounds.duration,
                      self.duration())
        self._pan_x = event.x
        self.workspace.schedule_redraw()


class CameraCurveWorkspace(tk.Frame):
    """The unified Curves editor: Camera (Position/Rotation/Framing/Speed), Move and Face.

    Optional (the Camera page, PLAN-5 3.1): ``fixed_lane_height`` (design px) gives
    the graph that height and drops the inner scroll area (the page scrolls);
    ``fill_lanes`` (with it) makes that height the graph's least: a workspace placed
    taller than it asks (a bento card's spare height) hands the rest to the graph;
    ``modes`` is ``((label, variable, values, command), ...)`` for the curve-mode row
    under the camera graph (``mode_combos``); ``on_legend(text)`` receives the legend
    instead of the legend line under the graph. ``anim_context()`` returns
    ``(anim timeline, objects, selected object index)`` and ``on_anim_edit(list name,
    key index, pose)`` sends one Move / Face keyframe action; without them only the
    Camera source is offered. ``on_speed_edit(op, index, time_s, speed, ease)`` commits
    one Speed lane edit (``speed_curve`` ops; an add returns the new key's index).
    """
    def __init__(self,parent,*,on_change,on_select,on_reset,context,view=None,on_tangent_change=None,
                 on_preview=None,fixed_lane_height=None,tool_parent=None,modes=(),on_legend=None,
                 fill_lanes=False,anim_context=None,on_anim_edit=None,on_ease_change=None,
                 on_speed_edit=None):
        t = ui_theme.TOKENS
        super().__init__(parent,background=t["panel"],borderwidth=0,highlightthickness=0,takefocus=0)
        kit_styles.install(self)
        self._px = scaler(self)
        self.on_select,self.on_reset,self.get_context = on_select,on_reset,context
        self.state = CurveWorkspaceState(on_change,view,on_tangent_change)
        self.on_preview = on_preview
        self.anim_context, self.on_anim_edit = anim_context, on_anim_edit
        # on_ease_change(key index, ease, bezier): one camera segment ease (one Undo step).
        self.on_ease_change = on_ease_change
        self.on_speed_edit = on_speed_edit
        self.fixed_lane_height = fixed_lane_height
        self.fill_lanes = bool(fill_lanes)
        self.on_legend = on_legend
        self._legend = None
        self._preview_gesture = None
        self.graph_font = fonts.font(self,"small")
        self.on_geometry = None
        self._measure_pending = False
        self._measure_after = None
        self._redraw_after = None
        self._body_size = None
        self._responsive_mode = None
        self.group = 0
        self.source = "Camera"
        self.anim_group = {"Move": 0, "Face": 0}
        self.anim_channel = {"Move": 0, "Face": 1}
        self.anim_selected = {"Move": None, "Face": None}
        self.normalize_var = tk.BooleanVar(self,False)
        self.columnconfigure(0,weight=1)
        self.rowconfigure(2,weight=1)
        # Row 1: Camera | Move | Face, the source's group tabs; Normalize and Fit on the right.
        top = self.top = _frame(self)
        top.grid(row=0,column=0,sticky="ew",pady=self._px((0,10)))
        top.columnconfigure(2,weight=1)
        self.sources = _frame(top)
        self.sources.grid(row=0,column=0,sticky="w",padx=self._px((0,15)))
        self.source_buttons = {}
        anim_ready = callable(anim_context) and callable(on_anim_edit)
        for column, name in enumerate(SOURCES):
            button = ttk.Button(self.sources, text=name, style=TAB_STYLES[0],
                                command=lambda name=name: self.select_source(name),
                                state="normal" if name == "Camera" or anim_ready else "disabled")
            button.grid(row=0, column=column)
            self.source_buttons[name] = button
        self.tabs = _frame(top)
        self.tabs.grid(row=0,column=1,sticky="w")
        self.tab_buttons=[]
        for group,label in enumerate(GROUPS):
            button=ttk.Button(self.tabs,text=label,style=TAB_STYLES[0],command=lambda group=group:self.select_group(group))
            button.pack(side="left",padx=self._px((0,5)))
            self.tab_buttons.append(button)
        self.anim_tabs = _frame(top)
        self.anim_tab_buttons = []
        for slot in range(4):
            button = ttk.Button(self.anim_tabs, text="", style=TAB_STYLES[0],
                                command=lambda slot=slot: self.select_anim_group(slot))
            button.pack(side="left", padx=self._px((0, 5)))
            self.anim_tab_buttons.append(button)
        self.checks = _frame(top)
        self.checks.grid(row=0,column=3,sticky="e")
        self.normalize_check = ttk.Checkbutton(self.checks, text="Normalize", variable=self.normalize_var,
                                               command=self.redraw, style="Kit.Muted.TCheckbutton")
        self.normalize_check.pack(side="left", padx=self._px((0, 15)))
        # Fit: a clearly clickable secondary button, kept apart from the lanes' Ease bars.
        self.frame_all_button = KitButton(self.checks, text="Fit", kind="secondary", command=self.frame_all)
        self.frame_all_button.pack(side="left")
        # Run before ttk focus/press handling so Fit settles a valid draft instead of
        # silently cancelling it when it takes focus.
        self.frame_all_button.bind("<ButtonPress-1>",self._settle_view_press,add="+")
        self.tools = None
        holder=self.holder=_frame(self)
        holder.grid(row=2,column=0,sticky="nsew")
        holder.columnconfigure(0,weight=1)
        holder.rowconfigure(0,weight=1)
        if fixed_lane_height:
            # The page scrolls: the lanes sit in the workspace at their own height.
            self.scroll_canvas = self.scrollbar = self.body_window = None
            self.body = _frame(holder)
            self.body.grid(row=0,column=0,sticky="nsew")
        else:
            self.scroll_canvas=tk.Canvas(holder,background=t["panel"],highlightthickness=0,borderwidth=0)
            self.scroll_canvas.grid(row=0,column=0,sticky="nsew")
            self.scrollbar=ttk.Scrollbar(holder,orient="vertical",command=self.scroll_canvas.yview)
            self.scrollbar.grid(row=0,column=1,sticky="ns")
            self.scroll_canvas.configure(yscrollcommand=self.scrollbar.set)
            self.body=_frame(self.scroll_canvas)
            self.body_window=self.scroll_canvas.create_window(0,0,anchor="nw",window=self.body)
            self.scroll_canvas.bind("<Configure>",self._size_body)
        self.body.columnconfigure(0,weight=1)
        self.lanes=tuple(CameraCurveLane(self.body,self,group) for group in range(3))
        # The Speed group: the shot's speed curve, kept apart from the camera channel lanes.
        self.speed_lane = SpeedCurveLane(self.body, self)
        self.anim_lane = AnimCurveLane(self.body, self)
        # Created after the lanes, so it stacks above the lane it is gridded into.
        self.modes_row = None
        self.mode_combos = []
        if modes:
            self._build_modes(modes)
        self.footer=_label(self,LEGEND)
        if on_legend is None:
            self.footer.grid(row=3,column=0,sticky="ew",pady=self._px((10,0)))
        self.bind("<Configure>",self._responsive,add="+")
        self.bind("<Map>",lambda _event:self.schedule_redraw(),add="+")
        self._layout()

    def _build_modes(self, modes):
        """The curve-mode row: label · 10 · 100 px dropdown, groups 20 px apart ([design reference])."""
        row = self.modes_row = _frame(self.body)
        for index, (label, variable, values, command) in enumerate(modes):
            _label(row, label).grid(row=0, column=2*index, sticky="w", padx=self._px((20 if index else 0, 10)))
            combo = ttk.Combobox(row, textvariable=variable, values=tuple(values), state="readonly", width=1,
                                 style="Kit.TCombobox")
            combo.grid(row=0, column=2*index+1, sticky="w",
                       ipadx=max(0, (px(ui_scale(self), MODE_WIDTH)-combo.winfo_reqwidth()+1)//2))
            combo.bind("<<ComboboxSelected>>", lambda _event, command=command: command())
            self.mode_combos.append(combo)

    def visible_groups(self):
        return (self.group,)

    def visible_lane(self):
        if self.source != "Camera":
            return self.anim_lane
        return self.speed_lane if self.group == 3 else self.lanes[self.group]

    def last_visible_lane(self):
        return self.visible_lane()

    def minimum_height(self):
        # The outer Camera page always reserves room for one useful graph below its UI.
        dp = self._px
        minimum_graph = 5*self.graph_font.metrics("linespace")+dp(40)
        body_height=max(self._lane_minimums(minimum_graph))
        footer = self.footer.winfo_reqheight()+dp(10) if self.on_legend is None else 0
        modes = self.modes_row.winfo_reqheight()+dp(15) if self.modes_row is not None else 0
        return self.top.winfo_reqheight()+dp(10)+body_height+modes+footer

    def _lane_minimums(self,minimum_graph):
        """Camera groups 0..3 (Position, Rotation, Framing, Speed), then Move / Face."""
        dp = self._px
        return [lane.header.winfo_reqheight()+dp(15)+
                (lane.hint.winfo_reqheight()+dp(15) if lane.hint.winfo_manager() else 0)+minimum_graph+dp(15)
                for lane in (*self.lanes, self.speed_lane, self.anim_lane)]

    def _responsive(self,_event=None):
        tabs = self.tabs if self.source == "Camera" else self.anim_tabs
        split = self.winfo_width() < (self.sources.winfo_reqwidth()+tabs.winfo_reqwidth()
                                      +self.checks.winfo_reqwidth()+self._px(27))
        if split != self._responsive_mode:
            self._responsive_mode=split
            self.checks.grid_configure(row=1 if split else 0,column=0 if split else 3,
                                       columnspan=4 if split else 1,sticky="w" if split else "e",
                                       pady=self._px((10,0)) if split else 0)
        self.footer.configure(wraplength=max(self._px(180),self.winfo_width()-self._px(6)))
        self._schedule_measure()

    def _size_body(self,_event=None):
        if self.scroll_canvas is None:
            # Fixed lanes: the workspace asks for their height and the page scrolls.
            if self.on_geometry is not None:
                self.on_geometry()
            return
        available=max(1,self.scroll_canvas.winfo_height())
        minimum_graph=5*self.graph_font.metrics("linespace")+self._px(40)
        minimums=self._lane_minimums(minimum_graph)
        minimum=minimums[self.group if self.source == "Camera" else 4]
        height=max(available,minimum)
        width=max(1,self.scroll_canvas.winfo_width())
        if self._body_size != (width,height):
            self._body_size=width,height
            self.scroll_canvas.itemconfigure(self.body_window,width=width,height=height)
            self.scroll_canvas.configure(scrollregion=(0,0,width,height))
        if height<=available:
            if self.scrollbar.winfo_manager():self.scrollbar.grid_remove()
        elif not self.scrollbar.winfo_manager():
            self.scrollbar.grid()
        if self.on_geometry is not None:
            self.on_geometry()

    def _schedule_measure(self):
        if not self._measure_pending:
            self._measure_pending=True
            self._measure_after=self.after_idle(self._measure)

    def _measure(self):
        self._measure_pending=False
        self._measure_after=None
        if self.winfo_exists():
            self._size_body()

    def destroy(self):
        self.clear_preview()
        if self._measure_after is not None:
            self.after_cancel(self._measure_after)
            self._measure_after=None
        if self._redraw_after is not None:
            self.after_cancel(self._redraw_after)
            self._redraw_after=None
        super().destroy()

    def schedule_redraw(self):
        if self._redraw_after is None:
            self._redraw_after=self.after_idle(self._redraw_scheduled)

    def _redraw_scheduled(self):
        self._redraw_after=None
        self.redraw()

    def _layout(self):
        self.cancel_edits()
        camera = self.source == "Camera"
        for name, button in self.source_buttons.items():
            button.configure(style=TAB_STYLES[1 if name == self.source else 0])
        if camera:
            self.anim_tabs.grid_remove()
            self.tabs.grid(row=0,column=1,sticky="w")
        else:
            self.tabs.grid_remove()
            self.anim_tabs.grid(row=0,column=1,sticky="w")
            groups = ANIM_GROUPS[self.source]
            for slot, button in enumerate(self.anim_tab_buttons):
                if slot < len(groups):
                    button.configure(text=groups[slot][0],
                                     style=TAB_STYLES[1 if slot == self.anim_group[self.source] else 0])
                    button.pack(side="left", padx=self._px((0, 5)))
                else:
                    button.pack_forget()
        for group,button in enumerate(self.tab_buttons):
            button.configure(style=TAB_STYLES[1 if group==self.group else 0])
        for lane in (*self.lanes, self.speed_lane, self.anim_lane):
            lane.grid_remove()
        # Normalize and Fit work on camera channels: off while the Speed graph shows.
        speed = camera and self.group == 3
        _configure_changed(self.normalize_check, state="disabled" if speed else "normal")
        _configure_changed(self.frame_all_button, state="disabled" if speed else "normal")
        self.body.rowconfigure(0,weight=0 if bool(self.fixed_lane_height) and not self.fill_lanes else 1)
        self.visible_lane().grid(row=0,column=0,sticky="nsew")
        if self.modes_row is not None:
            # Between the camera graph and its hint (Move and Face keys carry their own ease).
            self.modes_row.grid_forget()
            if camera and self.group < 3:
                self.modes_row.grid(in_=self.lanes[self.group],row=2,column=0,sticky="w",pady=self._px((15,0)))
        self._responsive_mode = None
        self._size_body()
        self.redraw()
        self._responsive()

    def select_source(self, source):
        if source in SOURCES and source != self.source and (
                source == "Camera" or self.source_buttons[source].instate(["!disabled"])):
            self.anim_lane.cancel()
            self.source = source
            self.anim_lane.refit()
            self._layout()

    def select_group(self,group):
        if group in range(len(GROUPS)):
            self.speed_lane.cancel()
            self.group=group
            self._layout()

    def select_anim_group(self, slot):
        groups = ANIM_GROUPS.get(self.source, ())
        if slot < len(groups):
            self.anim_lane.cancel()
            self.anim_group[self.source] = slot
            self.anim_channel[self.source] = groups[slot][1][0]
            self._layout()

    def set_project(self,project,selected_index=None,current_time=0.0):
        self.state.refresh(project,selected_index,current_time,self.get_context())
        if self._preview_gesture is not None and (self.state.gesture is not self._preview_gesture
                                                  or not self.state.current()):
            self.cancel_edits()
        self.redraw()

    def anim_changed(self):
        """The scene's objects, selection or keys changed: redraw a Move / Face graph."""
        if self.source != "Camera":
            self.schedule_redraw()

    def set_enabled(self,enabled):
        changed = self.state.enabled != bool(enabled)
        self.state.enabled=bool(enabled)
        if not self.state.enabled:
            self.cancel_edits()
        for lane in self.lanes:
            lane._sync_value()
        self.speed_lane._sync_value()
        if changed:
            if self.source != "Camera":
                self.anim_lane._redraw()
            self._schedule_measure()

    def select(self,index):
        if index != self.state.selected:
            self.cancel_edits()
        self.state.selected=index
        self.on_select(index)
        self.redraw()

    def redraw(self):
        if self._redraw_after is not None:
            self.after_cancel(self._redraw_after)
            self._redraw_after=None
        legend = SPEED_LEGEND if self.source == "Camera" and self.group == 3 else LEGEND
        if self.source == "Camera" and self.group == 1:
            legend += " | Dotted: captured rotation; Reset restores this channel"
        if self.source == "Camera" and self.group == 0 and self.state.project.interpolation != "smooth":
            legend += " | Ease and handles apply in Smooth interpolation"
        self.footer.configure(text=legend,wraplength=max(self._px(180),self.winfo_width()-self._px(6)))
        if self.on_legend is not None and legend != self._legend:
            self._legend = legend
            self.on_legend(legend)
        mapped = self.winfo_ismapped()
        for group,lane in enumerate(self.lanes):
            if self.source == "Camera" and group == self.group and mapped:
                lane._redraw()
            else:
                lane._sync_value()
        if self.source == "Camera" and self.group == 3 and mapped:
            self.speed_lane._redraw()
        else:
            self.speed_lane._sync_value()
        if self.source != "Camera" and mapped:
            self.anim_lane._redraw()
        self._schedule_measure()

    def cancel_edits(self):
        self.clear_preview()
        self.state.cancel()
        for lane in getattr(self,"lanes",()):
            lane._editing_value,lane._value_origin=False,None
            lane._value_error=""
            lane._drag_bounds=lane._drag_press_y=lane._preview=lane._drag_value=None
            lane._tangent_error=""
            lane._ease_drag=None
        if hasattr(self, "speed_lane"):
            self.speed_lane.cancel_drag()
        if hasattr(self, "anim_lane"):
            self.anim_lane.cancel_drag()

    def offer_preview(self, project, gesture):
        """Offer an already validated local draft; transport owns its cadence."""
        if gesture is not self.state.gesture or not self.state.current():
            self.clear_preview()
            return
        self._preview_gesture = gesture
        if callable(self.on_preview):
            self.on_preview(project, gesture)

    def clear_preview(self):
        if self._preview_gesture is not None:
            self._preview_gesture = None
            if callable(self.on_preview):
                self.on_preview(None, None)

    def settle_numeric(self):
        for lane in self.lanes:
            if lane._editing_value:
                lane._apply_value()
                if lane._editing_value:
                    return False
        if hasattr(self, "speed_lane") and not self.speed_lane.settle():
            return False
        return self.anim_lane.settle() if hasattr(self, "anim_lane") else True

    def _settle_view_press(self,_event=None):
        return None if self.settle_numeric() else "break"

    def frame_all(self):
        """Fit: the whole time range and the value range of what is shown."""
        if self.settle_numeric():
            self.cancel_edits()
            self.state.frame_all()
            self.anim_lane.refit()
            self.redraw()
