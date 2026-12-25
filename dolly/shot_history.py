"""Bounded, in-memory undo/redo for authored shot data, never game state."""
from copy import deepcopy
from dataclasses import dataclass
from time import monotonic
import secrets


_ABSENT = object()
_DATACLASS_COMPARE_FIELDS: dict[type, tuple[str, ...]] = {}


def _dataclass_compare_fields(cls: type) -> tuple[str, ...] | None:
    """Field names for generated dataclass __eq__, or None for custom equality."""
    cached = _DATACLASS_COMPARE_FIELDS.get(cls)
    if cached is not None:
        return cached
    params = getattr(cls, "__dataclass_params__", None)
    eq_fn = getattr(cls, "__eq__", None)
    code = getattr(eq_fn, "__code__", None)
    if params is None or not params.eq or code is None or code.co_filename != "<string>":
        return None
    fields = tuple(name for name, info in cls.__dataclass_fields__.items() if info.compare)
    _DATACLASS_COMPARE_FIELDS[cls] = fields
    return fields


def _projects_equal(a, b, hint=None):
    """Exact equality between two project snapshots with an O(1) difference witness.

    Returns ``(is_equal, next_hint)``. When ``hint`` still points to a differing
    field or object slot, inequality is proved in O(1) without walking the rest
    of the scene; otherwise falls back to an exact field-by-field comparison.
    """
    if a is b:
        return True, None
    cls = type(a)
    if cls is not type(b):
        return a == b, None
    fields = _dataclass_compare_fields(cls)
    if fields is None:
        return a == b, None

    if hint is not None:
        kind = hint[0]
        if kind == "obj_idx":
            idx = hint[1]
            oa = getattr(a, "objects", _ABSENT)
            ob = getattr(b, "objects", _ABSENT)
            if type(oa) is list and type(ob) is list and idx < len(oa) and idx < len(ob):
                xa, xb = oa[idx], ob[idx]
                if xa is not xb and xa != xb:
                    return False, hint
        elif kind == "obj_len":
            oa = getattr(a, "objects", _ABSENT)
            ob = getattr(b, "objects", _ABSENT)
            if type(oa) is list and type(ob) is list and len(oa) != len(ob):
                return False, hint
        elif kind == "attr":
            name = hint[1]
            va = getattr(a, name, _ABSENT)
            vb = getattr(b, name, _ABSENT)
            if va is not vb and va != vb:
                return False, hint

    for name in fields:
        va = getattr(a, name)
        vb = getattr(b, name)
        if va is vb:
            continue
        if name == "objects" and type(va) is list and type(vb) is list:
            if len(va) != len(vb):
                return False, ("obj_len",)
            for idx, (xa, xb) in enumerate(zip(va, vb)):
                if xa is not xb and xa != xb:
                    return False, ("obj_idx", idx)
        elif va != vb:
            return False, ("attr", name)
    return True, None


@dataclass
class ShotState:
    project: object
    selected_time: float | None = None
    size: int = 0


class ShotHistory:
    def __init__(self, project, *, max_entries=100, max_bytes=16 * 1024 * 1024):
        if max_entries < 2 or max_bytes < 1:
            raise ValueError("Invalid shot history limits")
        self.max_entries, self.max_bytes = max_entries, max_bytes
        self.revision = 0
        self.reset(project)

    def _state(self, project, selected_time=None):
        size = len(repr(project).encode('utf-8'))
        return ShotState(deepcopy(project), selected_time, size)

    def reset(self, project):
        self.session_id = secrets.randbits(64) or 1
        self._states = [self._state(project)]
        self._diff_hints = [None]
        self._index = 0
        self._saved = self._states[0].project
        self._merge_key = None
        self._merge_time = 0
        self._advance()

    def _advance(self):
        self.revision = (self.revision + 1) & 0xffffffff or 1

    @property
    def can_undo(self):
        return self._index > 0

    @property
    def can_redo(self):
        return self._index + 1 < len(self._states)

    def select(self, selected_time):
        self._states[self._index].selected_time = selected_time

    def record(self, project, selected_time=None, *, merge_key=None):
        same, hint = _projects_equal(project, self._states[self._index].project, None)
        if same:
            return False
        state = self._state(project, selected_time)
        now = monotonic()
        if len(self._diff_hints) != len(self._states):
            self._diff_hints = [None] * len(self._states)
        if (merge_key is not None and merge_key == self._merge_key and self._index > 0
                and self._index == len(self._states) - 1 and now - self._merge_time <= .35):
            self._states[self._index] = state
            self._diff_hints[self._index] = None
        else:
            self._states[self._index + 1:] = [state]
            self._diff_hints[self._index + 1:] = [hint]
            self._index += 1
        self._merge_key, self._merge_time = merge_key, now
        total = sum(item.size for item in self._states)
        while len(self._states) > 1 and (len(self._states) > self.max_entries or total > self.max_bytes):
            total -= self._states.pop(0).size
            self._diff_hints.pop(0)
            self._diff_hints[0] = None
            self._index -= 1
        self._advance()
        return True

    def rebase(self, transform, *, advance_revision=False):
        """Carry a remote (Stage Collab) edit into every recorded state.

        ``transform(project) -> project`` patches one state. The index and the
        merge stream stay put, so Undo / Redo keep stepping through only this
        user's own edits and never revert a collaborator's. The saved marker is
        left alone: a remote edit makes the shot unsaved.

        ``advance_revision`` (a remote camera edit re-indexed the shot's keys)
        moves the revision on, so queued native actions naming an old camera
        key go stale. Two neighbouring states the patch made identical (a
        refused Viewer or locked edit put back) collapse into one, so Undo
        never offers a step that changes nothing.
        """
        if len(self._diff_hints) != len(self._states):
            self._diff_hints = [None] * len(self._states)
        for state in self._states:
            state.project = transform(state.project)
        collapsed = False
        position = 1
        while position < len(self._states):
            same, hint = _projects_equal(
                self._states[position].project,
                self._states[position - 1].project,
                self._diff_hints[position],
            )
            if same:
                del self._states[position]
                del self._diff_hints[position]
                if position < len(self._diff_hints):
                    self._diff_hints[position] = None
                if position <= self._index:
                    self._index -= 1
                collapsed = True
            else:
                self._diff_hints[position] = hint
                position += 1
        if collapsed:
            self._merge_key = None
        if advance_revision or collapsed:
            self._advance()

    def mark_saved(self, project):
        current = self._states[self._index].project
        self._saved = current if project == current else deepcopy(project)
        self._merge_key = None

    def is_dirty(self, project):
        return project != self._saved

    def move(self, redo=False):
        if not (self.can_redo if redo else self.can_undo):
            return None
        self._merge_key = None
        self._index += 1 if redo else -1
        self._advance()
        return deepcopy(self._states[self._index])
