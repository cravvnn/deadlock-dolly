"""Unified 1-step cross-dock timeline undo clock and coordinator (D1-5).

Python twin of ``native/include/dolly_edit_order.hpp``.
Adapted from MIT-licensed SourceMVM (Copyright (c) 2026 Wockstajit, PR #243
``EditOrderMath.h``) for Deadlock Dolly's Camera, Anim, Stage, Film, and Map
edit domains.

All independent undo stacks share one monotonic ``EditClock``. Coupled edits
wrapped inside ``clock.group()`` (or ``begin_group()`` .. ``end_group()``)
receive the exact same non-zero sequence stamp, so one ``undo()`` unwinds every
domain stamped at the highest sequence atomically and one ``redo()`` replays
every domain stamped at the lowest redo sequence atomically.
"""
from __future__ import annotations

from contextlib import contextmanager
from dataclasses import dataclass, field
from typing import Any, Callable, Iterator

DOMAIN_NONE = 0
DOMAIN_CAMERA = 1 << 0
DOMAIN_ANIM = 1 << 1
DOMAIN_STAGE = 1 << 2
DOMAIN_FILM = 1 << 3
DOMAIN_MAP = 1 << 4

DOMAINS = ("camera", "anim", "stage", "film", "map")
DOMAIN_BIT = {
    "camera": DOMAIN_CAMERA,
    "anim": DOMAIN_ANIM,
    "stage": DOMAIN_STAGE,
    "film": DOMAIN_FILM,
    "map": DOMAIN_MAP,
}


class EditClock:
    """Monotonic sequence stamp clock with re-entrant transaction grouping."""

    __slots__ = ("next_seq", "active_group_seq", "group_depth")

    def __init__(self) -> None:
        self.next_seq: int = 1
        self.active_group_seq: int = 0
        self.group_depth: int = 0

    def stamp(self) -> int:
        if self.group_depth > 0 and self.active_group_seq != 0:
            return self.active_group_seq
        seq = self.next_seq
        self.next_seq += 1
        return seq

    def begin_group(self) -> int:
        if self.group_depth == 0:
            self.active_group_seq = self.next_seq
            self.next_seq += 1
        self.group_depth += 1
        return self.active_group_seq

    def end_group(self) -> None:
        if self.group_depth > 0:
            self.group_depth -= 1
            if self.group_depth == 0:
                self.active_group_seq = 0

    @contextmanager
    def group(self) -> Iterator[int]:
        seq = self.begin_group()
        try:
            yield seq
        finally:
            self.end_group()

    def reset(self) -> None:
        self.next_seq = 1
        self.active_group_seq = 0
        self.group_depth = 0


def pick_undo_domains(
    camera_seq: int,
    anim_seq: int,
    stage_seq: int,
    film_seq: int,
    map_seq: int,
) -> int:
    """Return bitmask of stacks tied at the highest non-zero undo stamp."""
    seqs = (camera_seq, anim_seq, stage_seq, film_seq, map_seq)
    best = max(seqs)
    if best <= 0:
        return DOMAIN_NONE
    mask = DOMAIN_NONE
    if camera_seq == best:
        mask |= DOMAIN_CAMERA
    if anim_seq == best:
        mask |= DOMAIN_ANIM
    if stage_seq == best:
        mask |= DOMAIN_STAGE
    if film_seq == best:
        mask |= DOMAIN_FILM
    if map_seq == best:
        mask |= DOMAIN_MAP
    return mask


def pick_redo_domains(
    camera_seq: int,
    anim_seq: int,
    stage_seq: int,
    film_seq: int,
    map_seq: int,
) -> int:
    """Return bitmask of stacks tied at the lowest non-zero redo stamp."""
    seqs = (camera_seq, anim_seq, stage_seq, film_seq, map_seq)
    non_zero = [s for s in seqs if s > 0]
    if not non_zero:
        return DOMAIN_NONE
    best = min(non_zero)
    mask = DOMAIN_NONE
    if camera_seq == best:
        mask |= DOMAIN_CAMERA
    if anim_seq == best:
        mask |= DOMAIN_ANIM
    if stage_seq == best:
        mask |= DOMAIN_STAGE
    if film_seq == best:
        mask |= DOMAIN_FILM
    if map_seq == best:
        mask |= DOMAIN_MAP
    return mask


class PlaybackScrollState:
    """Playback-stable horizontal timeline scroll matching dolly_edit_order.hpp."""

    __slots__ = ("last_playhead",)

    def __init__(self) -> None:
        self.last_playhead: float = -1.0

    def update(
        self,
        playing: bool,
        playhead: float,
        duration: float,
        view_t0: float,
        view_t1: float,
    ) -> tuple[bool, float, float]:
        span = view_t1 - view_t0
        had_last = self.last_playhead >= 0.0
        was_inside = (
            had_last
            and self.last_playhead >= view_t0 - 1e-6
            and self.last_playhead <= view_t1 + 1e-6
        )
        self.last_playhead = playhead
        if not playing or not was_inside or span <= 1e-6 or duration <= span:
            return (False, view_t0, view_t1)
        if view_t0 <= playhead <= view_t1:
            return (False, view_t0, view_t1)
        next_t0 = playhead - span * 0.12
        if next_t0 < 0.0:
            next_t0 = 0.0
        if next_t0 + span > duration:
            next_t0 = duration - span
        if next_t0 < 0.0:
            next_t0 = 0.0
        return (True, next_t0, next_t0 + span)

    def reset(self) -> None:
        self.last_playhead = -1.0


@dataclass(frozen=True)
class StampedEdit:
    """Single domain mutation stamped with an EditClock sequence number."""

    domain: str
    seq: int
    label: str = ""
    before: Any = None
    after: Any = None
    undo_fn: Callable[[], Any] | None = field(default=None, repr=False, compare=False)
    redo_fn: Callable[[], Any] | None = field(default=None, repr=False, compare=False)


@dataclass(frozen=True)
class StepResult:
    """Outcome of a unified 1-step undo or redo across domains."""

    seq: int
    domain_mask: int
    domains: tuple[str, ...]
    edits: tuple[StampedEdit, ...]

    @property
    def applied(self) -> bool:
        return self.seq > 0 and bool(self.edits)


class _DomainStack:
    __slots__ = ("name", "undo_stack", "redo_stack", "on_undo", "on_redo")

    def __init__(self, name: str) -> None:
        self.name = name
        self.undo_stack: list[StampedEdit] = []
        self.redo_stack: list[StampedEdit] = []
        self.on_undo: Callable[[StampedEdit], Any] | None = None
        self.on_redo: Callable[[StampedEdit], Any] | None = None

    def top_undo_seq(self) -> int:
        return self.undo_stack[-1].seq if self.undo_stack else 0

    def top_redo_seq(self) -> int:
        return self.redo_stack[-1].seq if self.redo_stack else 0

    def clear_redo(self) -> None:
        self.redo_stack.clear()

    def clear(self) -> None:
        self.undo_stack.clear()
        self.redo_stack.clear()


class UnifiedUndoCoordinator:
    """Coordinates independent domain undo/redo stacks under one EditClock.

    Domains: ``camera``, ``anim``, ``stage``, ``film``, ``map``.

    Invariants preserved on every operation:
      1. Monotonic stamp ordering: within each domain, undo stack stamps are
         non-decreasing (strictly increasing across distinct steps) and every
         undo stamp is strictly less than every redo stamp across all domains.
      2. Grouped multi-domain atomicity: edits recorded inside ``group()``
         share one sequence stamp and are undone/redone together in 1 step.
      3. Redo invalidation on new edit: recording any new edit clears the redo
         stack of every domain so the timeline never branches into stale redo.
      4. Zero lost edits: undo/redo moves stamped entries losslessly between
         undo and redo stacks, preserving intra-group reverse/forward order.
    """

    def __init__(self, *, max_steps: int = 256, clock: EditClock | None = None) -> None:
        if max_steps < 1:
            raise ValueError("max_steps must be >= 1")
        self.max_steps = int(max_steps)
        self.clock = clock if clock is not None else EditClock()
        self._stacks: dict[str, _DomainStack] = {name: _DomainStack(name) for name in DOMAINS}
        self._group_order: dict[int, list[str]] = {}

    def _stack(self, domain: str) -> _DomainStack:
        key = str(domain).strip().lower()
        if key not in self._stacks:
            raise ValueError(f"Unknown undo domain {domain!r}; expected one of {DOMAINS}")
        return self._stacks[key]

    def register_handler(
        self,
        domain: str,
        *,
        on_undo: Callable[[StampedEdit], Any] | None = None,
        on_redo: Callable[[StampedEdit], Any] | None = None,
    ) -> None:
        """Attach optional domain-level undo/redo callbacks."""
        st = self._stack(domain)
        st.on_undo = on_undo
        st.on_redo = on_redo

    def begin_group(self) -> int:
        return self.clock.begin_group()

    def end_group(self) -> None:
        self.clock.end_group()

    @contextmanager
    def group(self) -> Iterator[int]:
        with self.clock.group() as seq:
            yield seq

    def record(
        self,
        domain: str,
        *,
        label: str = "",
        before: Any = None,
        after: Any = None,
        undo_fn: Callable[[], Any] | None = None,
        redo_fn: Callable[[], Any] | None = None,
    ) -> StampedEdit:
        """Stamp and push a new edit on `domain`, invalidating all redo stacks."""
        st = self._stack(domain)
        seq = self.clock.stamp()
        # Any new edit invalidates redo across ALL domains to keep one linear timeline.
        for other in self._stacks.values():
            for discarded in other.redo_stack:
                self._group_order.pop(discarded.seq, None)
            other.clear_redo()
        entry = StampedEdit(
            domain=st.name,
            seq=seq,
            label=label,
            before=before,
            after=after,
            undo_fn=undo_fn,
            redo_fn=redo_fn,
        )
        st.undo_stack.append(entry)
        self._group_order.setdefault(seq, []).append(st.name)
        self._trim_oldest()
        return entry

    def _distinct_undo_seqs(self) -> list[int]:
        seqs: set[int] = set()
        for st in self._stacks.values():
            for item in st.undo_stack:
                seqs.add(item.seq)
        return sorted(seqs)

    def _trim_oldest(self) -> None:
        # Trim whole sequence steps (never splitting a grouped sequence across domains).
        seqs = self._distinct_undo_seqs()
        while len(seqs) > self.max_steps:
            oldest = seqs.pop(0)
            for st in self._stacks.values():
                while st.undo_stack and st.undo_stack[0].seq == oldest:
                    st.undo_stack.pop(0)
            self._group_order.pop(oldest, None)

    def peek_undo_mask(self) -> int:
        return pick_undo_domains(
            self._stacks["camera"].top_undo_seq(),
            self._stacks["anim"].top_undo_seq(),
            self._stacks["stage"].top_undo_seq(),
            self._stacks["film"].top_undo_seq(),
            self._stacks["map"].top_undo_seq(),
        )

    def peek_redo_mask(self) -> int:
        return pick_redo_domains(
            self._stacks["camera"].top_redo_seq(),
            self._stacks["anim"].top_redo_seq(),
            self._stacks["stage"].top_redo_seq(),
            self._stacks["film"].top_redo_seq(),
            self._stacks["map"].top_redo_seq(),
        )

    def next_undo_seq(self) -> int:
        return max(st.top_undo_seq() for st in self._stacks.values())

    def next_redo_seq(self) -> int:
        non_zero = [st.top_redo_seq() for st in self._stacks.values() if st.top_redo_seq() > 0]
        return min(non_zero) if non_zero else 0

    def next_undo_domains(self) -> tuple[str, ...]:
        mask = self.peek_undo_mask()
        return tuple(d for d in DOMAINS if mask & DOMAIN_BIT[d])

    def next_redo_domains(self) -> tuple[str, ...]:
        mask = self.peek_redo_mask()
        return tuple(d for d in DOMAINS if mask & DOMAIN_BIT[d])

    @property
    def can_undo(self) -> bool:
        return self.peek_undo_mask() != DOMAIN_NONE

    @property
    def can_redo(self) -> bool:
        return self.peek_redo_mask() != DOMAIN_NONE

    def domain_undo_depth(self, domain: str) -> int:
        return len(self._stack(domain).undo_stack)

    def domain_redo_depth(self, domain: str) -> int:
        return len(self._stack(domain).redo_stack)

    def undo(self) -> StepResult | None:
        """Unwind every domain entry stamped at the highest sequence in 1 atomic step."""
        mask = self.peek_undo_mask()
        if mask == DOMAIN_NONE:
            return None
        target_seq = self.next_undo_seq()
        order = self._group_order.get(target_seq)
        undone: list[StampedEdit] = []
        touched_domains: list[str] = []

        if order:
            # Move every grouped entry from undo to redo atomically before callbacks run.
            for dom_name in reversed(order):
                st = self._stacks[dom_name]
                if st.undo_stack and st.undo_stack[-1].seq == target_seq:
                    entry = st.undo_stack.pop()
                    st.redo_stack.append(entry)
                    undone.append(entry)
                    if dom_name not in touched_domains:
                        touched_domains.append(dom_name)
        # Drain any remaining entries tied at target_seq in deterministic reverse domain order.
        for dom_name in reversed(DOMAINS):
            st = self._stacks[dom_name]
            while st.undo_stack and st.undo_stack[-1].seq == target_seq:
                entry = st.undo_stack.pop()
                st.redo_stack.append(entry)
                undone.append(entry)
                if dom_name not in touched_domains:
                    touched_domains.append(dom_name)

        for entry in undone:
            st = self._stacks[entry.domain]
            if entry.undo_fn is not None:
                entry.undo_fn()
            elif st.on_undo is not None:
                st.on_undo(entry)

        canonical_domains = tuple(d for d in DOMAINS if d in touched_domains)
        return StepResult(
            seq=target_seq,
            domain_mask=mask,
            domains=canonical_domains,
            edits=tuple(undone),
        )

    def redo(self) -> StepResult | None:
        """Replay every domain entry stamped at the lowest redo sequence in 1 atomic step."""
        mask = self.peek_redo_mask()
        if mask == DOMAIN_NONE:
            return None
        target_seq = self.next_redo_seq()
        order = self._group_order.get(target_seq)
        redone: list[StampedEdit] = []
        touched_domains: list[str] = []

        if order:
            # Move every grouped entry from redo to undo atomically before callbacks run.
            for dom_name in order:
                st = self._stacks[dom_name]
                if st.redo_stack and st.redo_stack[-1].seq == target_seq:
                    entry = st.redo_stack.pop()
                    st.undo_stack.append(entry)
                    redone.append(entry)
                    if dom_name not in touched_domains:
                        touched_domains.append(dom_name)
        for dom_name in DOMAINS:
            st = self._stacks[dom_name]
            while st.redo_stack and st.redo_stack[-1].seq == target_seq:
                entry = st.redo_stack.pop()
                st.undo_stack.append(entry)
                redone.append(entry)
                if dom_name not in touched_domains:
                    touched_domains.append(dom_name)

        for entry in redone:
            st = self._stacks[entry.domain]
            if entry.redo_fn is not None:
                entry.redo_fn()
            elif st.on_redo is not None:
                st.on_redo(entry)

        canonical_domains = tuple(d for d in DOMAINS if d in touched_domains)
        return StepResult(
            seq=target_seq,
            domain_mask=mask,
            domains=canonical_domains,
            edits=tuple(redone),
        )

    def clear(self) -> None:
        for st in self._stacks.values():
            st.clear()
        self._group_order.clear()
        self.clock.reset()
