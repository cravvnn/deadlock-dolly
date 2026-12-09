package entity

import (
	"sort"
	"sync"

	"dolly/replay_server/internal/bitio"
	"dolly/replay_server/internal/s2"
)

// KV is one field of a flattened entity.
type KV struct {
	Path  s2.Path
	Value s2.Value
}

// Flat is an entity's fields in path order, without building a tree. Seeks diff flat lists.
type Flat []KV

// Get finds a path by binary search.
func (f Flat) Get(p s2.Path) (s2.Value, bool) {
	i := sort.Search(len(f), func(i int) bool { return !f[i].Path.Less(p) })
	if i < len(f) && f[i].Path == p {
		return f[i].Value, true
	}
	return s2.Value{}, false
}

// Flatten appends e's fields to dst[:0]. Packed entities decode straight from their blob,
// which is canonical: already in path order, with structural truncation applied.
func Flatten(e *Entity, dst Flat, scratch *Decoder) (Flat, error) {
	dst = dst[:0]
	if e.Fields != nil {
		e.Fields.Walk(func(p s2.Path, v s2.Value) { dst = append(dst, KV{p, v}) })
		return dst, nil
	}
	if e.Ref == nil {
		return dst, nil
	}
	r := bitio.NewReader(e.Ref.Bytes())
	paths, err := s2.ReadPaths(r, scratch.paths, nil)
	if err != nil {
		return nil, err
	}
	scratch.paths = paths
	ser := e.Class.Serializer
	for _, p := range paths {
		leaf, ok := ser.Resolve(p)
		if !ok || leaf.Dec == nil {
			return nil, &DecodeError{Index: e.Index, Class: e.Class.Name, Path: p, Err: s2.ErrBadFieldPath}
		}
		v, err := s2.ReadValue(r, leaf.Dec)
		if err != nil {
			return nil, &DecodeError{Index: e.Index, Class: e.Class.Name, Path: p, Err: err}
		}
		dst = append(dst, KV{p, v})
	}
	return dst, nil
}

// DiffFlat returns the writes that turn a into b, in path order. A value a holds but b does
// not goes back to its type's zero; when b lacks its whole container, the container's
// presence or length is cleared instead, once. Values equal on both sides are written anyway
// when resend (if non-nil) selects them.
func DiffFlat(c *s2.Class, a, b Flat, resend Resend) []Change {
	var out []Change
	i, j := 0, 0
	for i < len(a) || j < len(b) {
		switch {
		case j == len(b) || i < len(a) && a[i].Path.Less(b[j].Path):
			if ch, ok := zeroChangeFlat(c, b, a[i].Path); ok && !(len(out) > 0 && out[len(out)-1].Path == ch.Path) {
				out = append(out, ch)
			}
			i++
		case i == len(a) || b[j].Path.Less(a[i].Path):
			out = append(out, change(c, b[j].Path, b[j].Value))
			j++
		default:
			if !a[i].Value.Equal(b[j].Value) {
				out = append(out, change(c, b[j].Path, b[j].Value))
			} else if resend != nil {
				if ch := change(c, b[j].Path, b[j].Value); resend(c, &ch) {
					out = append(out, ch)
				}
			}
			i++
			j++
		}
	}
	return out
}

// zeroChangeFlat returns the write that takes p back to zero in b's terms: p's zero, or,
// when b holds nothing of an enclosing container, that container's structural zero.
func zeroChangeFlat(c *s2.Class, b Flat, p s2.Path) (Change, bool) {
	if c.Serializer == nil {
		return Change{}, false
	}
	for _, g := range c.Serializer.Guards(p) {
		v, ok := b.Get(g.Prefix)
		if !ok {
			// Never written, yet holding values below: present, with room for them.
			if b.hasUnder(g.Prefix) {
				continue
			}
			return structuralZero(c, g.Prefix)
		}
		switch g.Role {
		case s2.RoleLength:
			n, ok := v.Uvarint()
			if !ok || uint64(g.Elem) >= n {
				return Change{}, false
			}
		case s2.RolePresence:
			if v.W == 0 {
				return Change{}, false
			}
		}
	}
	l, ok := c.Serializer.Resolve(p)
	if !ok || l.Dec == nil {
		return Change{}, false
	}
	// A structural write of zero would clear values b holds below p: an entity created
	// without a baseline holds children whose presence or length was never written.
	if l.Role != s2.RoleValue && b.hasUnder(p) {
		return Change{}, false
	}
	return Change{Path: p, Value: l.Dec.Zero(), Role: l.Role, Leaf: l.Field}, true
}

func structuralZero(c *s2.Class, p s2.Path) (Change, bool) {
	l, ok := c.Serializer.Resolve(p)
	if !ok || l.Dec == nil || l.Role == s2.RoleValue {
		return Change{}, false
	}
	return Change{Path: p, Value: l.Dec.Zero(), Role: l.Role, Leaf: l.Field}, true
}

// hasUnder reports whether f holds a path below p.
func (f Flat) hasUnder(p s2.Path) bool {
	i := sort.Search(len(f), func(i int) bool { return !f[i].Path.Less(p) })
	if i < len(f) && f[i].Path == p {
		i++
	}
	return i < len(f) && p.Prefix(f[i].Path)
}

// movedFlat reports whether any transform value differs.
func movedFlat(c *s2.Class, a, b Flat) bool {
	for _, p := range TransformPaths(c) {
		x, _ := a.Get(p)
		y, _ := b.Get(p)
		if !x.Equal(y) {
			return true
		}
	}
	return false
}

// interpFrameMask wraps the 2-bit interpolation frame; the serials wrap at 8 bits.
const interpFrameMask = 3

// SnapCounter is one counter a snap bumps, wrapping at Mask.
type SnapCounter struct {
	Path s2.Path
	Mask uint64
}

var snapCache sync.Map

// SnapCounters returns the counters a snap bumps: the interpolation frame and the
// no-interpolation serials, each when it is a fixed 8-bit value.
func SnapCounters(c *s2.Class) []SnapCounter {
	if v, ok := snapCache.Load(c); ok {
		return v.([]SnapCounter)
	}
	var out []SnapCounter
	if c != nil && c.Serializer != nil {
		if p, ok := InterpFramePath(c); ok {
			if l, ok := c.Serializer.Resolve(p); ok && l.Dec != nil && l.Dec.Kind == s2.DFixed8 {
				out = append(out, SnapCounter{p, interpFrameMask})
			}
		}
		for _, p := range NoInterpSerialPaths(c) {
			out = append(out, SnapCounter{p, 0xff})
		}
	}
	snapCache.Store(c, out)
	return out
}

// SnapHeld records snap counter values the client holds per entity index. A snapped jump
// leaves the client one past the replay's value, so the next snap must count from what the
// client holds, not from the replay. Indices without an entry hold the replay's values.
// The zero value is ready to use; a nil *SnapHeld tracks nothing.
type SnapHeld struct {
	m map[int32]map[s2.Path]uint64
}

// Get returns the value the client holds for counter p of entity index i, if tracked.
func (h *SnapHeld) Get(i int32, p s2.Path) (uint64, bool) {
	if h == nil {
		return 0, false
	}
	v, ok := h.m[i][p]
	return v, ok
}

func (h *SnapHeld) set(i int32, p s2.Path, v uint64) {
	if h.m == nil {
		h.m = map[int32]map[s2.Path]uint64{}
	}
	e := h.m[i]
	if e == nil {
		e = map[s2.Path]uint64{}
		h.m[i] = e
	}
	e[p] = v
}

// Len returns the number of tracked entity indices.
func (h *SnapHeld) Len() int {
	if h == nil {
		return 0
	}
	return len(h.m)
}

// Reset forgets every index: the client holds the replay's values everywhere.
func (h *SnapHeld) Reset() {
	if h != nil {
		h.m = nil
	}
}

// Clone returns a deep copy.
func (h *SnapHeld) Clone() *SnapHeld {
	out := &SnapHeld{}
	if h == nil || len(h.m) == 0 {
		return out
	}
	out.m = make(map[int32]map[s2.Path]uint64, len(h.m))
	for i, e := range h.m {
		c := make(map[s2.Path]uint64, len(e))
		for p, v := range e {
			c[p] = v
		}
		out.m[i] = c
	}
	return out
}

// Observe follows ops the client receives. Creates, deletes and leaves forget the index:
// a created entity holds the replay's values. An update that writes a tracked counter
// leaves the client on the written value. With record, every snap counter an update writes
// is tracked, as after a snapped jump whose bumps the replay does not hold.
func (h *SnapHeld) Observe(ops []Op, record bool) {
	if h == nil {
		return
	}
	for i := range ops {
		op := &ops[i]
		switch op.Cmd {
		case CmdCreate, CmdDelete, CmdLeave:
			delete(h.m, op.Index)
			continue
		}
		if record && op.Class != nil {
			for _, sc := range SnapCounters(op.Class) {
				if ch, ok := findChange(op.Changes, sc.Path); ok {
					h.set(op.Index, sc.Path, ch.Value.W)
				}
			}
			continue
		}
		e := h.m[op.Index]
		if e == nil {
			continue
		}
		for p := range e {
			if _, ok := findChange(op.Changes, p); ok {
				// The replay's own write: the client holds the replay's value again.
				delete(e, p)
			}
		}
		if len(e) == 0 {
			delete(h.m, op.Index)
		}
	}
}

func findChange(changes []Change, p s2.Path) (Change, bool) {
	i := sort.Search(len(changes), func(i int) bool { return !changes[i].Path.Less(p) })
	if i < len(changes) && changes[i].Path == p {
		return changes[i], true
	}
	return Change{}, false
}

// snapBase is the value a snap counts from: what the client holds, else the old value.
func snapBase(held func(s2.Path) (uint64, bool), a Flat, p s2.Path) uint64 {
	if held != nil {
		if v, ok := held(p); ok {
			return v
		}
	}
	cur, _ := a.Get(p)
	return cur.W
}

// snapFlat bumps the interpolation frame (mod 4) and the no-interpolation serials (mod 256)
// of a moved entity one past the value the client holds (held, else a's), unless the
// changes already move it off that value. A serial b does not hold is left alone. It
// returns the bumped values.
func snapFlat(c *s2.Class, a, b Flat, changes []Change, held func(s2.Path) (uint64, bool)) ([]Change, []Change) {
	fields := SnapCounters(c)
	if len(fields) == 0 || !movedFlat(c, a, b) {
		return changes, nil
	}
	var bumped []Change
	for _, sf := range fields {
		if _, ok := b.Get(sf.Path); !ok && sf.Mask != interpFrameMask {
			continue
		}
		cur := snapBase(held, a, sf.Path)
		i := sort.Search(len(changes), func(i int) bool { return !changes[i].Path.Less(sf.Path) })
		ch := change(c, sf.Path, s2.Value{W: (cur + 1) & sf.Mask, N: 8})
		if i < len(changes) && changes[i].Path == sf.Path {
			if changes[i].Value.W&sf.Mask != cur&sf.Mask {
				continue
			}
			changes[i] = ch
		} else {
			changes = append(changes, Change{})
			copy(changes[i+1:], changes[i:])
			changes[i] = ch
		}
		bumped = append(bumped, ch)
	}
	return changes, bumped
}

// createChangesFlat lists the writes that build b from its class baseline: values the
// baseline does not hold (or resend selects), and zeros for baseline values b lacks, as an
// entity created before its baseline arrived does.
func createChangesFlat(c *s2.Class, b Flat, base *Fields, resend Resend) []Change {
	out := make([]Change, 0, len(b)/4)
	var bf Flat
	if base != nil {
		base.Walk(func(p s2.Path, v s2.Value) { bf = append(bf, KV{p, v}) })
	}
	i, j := 0, 0
	for i < len(b) || j < len(bf) {
		switch {
		case j == len(bf) || i < len(b) && b[i].Path.Less(bf[j].Path):
			out = append(out, change(c, b[i].Path, b[i].Value))
			i++
		case i == len(b) || bf[j].Path.Less(b[i].Path):
			if ch, ok := zeroChangeFlat(c, b, bf[j].Path); ok && !(len(out) > 0 && out[len(out)-1].Path == ch.Path) {
				if v, _ := bf.Get(ch.Path); !ch.Value.Equal(v) {
					out = append(out, ch)
				}
			}
			j++
		default:
			if !bf[j].Value.Equal(b[i].Value) {
				out = append(out, change(c, b[i].Path, b[i].Value))
			} else if resend != nil {
				if ch := change(c, b[i].Path, b[i].Value); resend(c, &ch) {
					out = append(out, ch)
				}
			}
			i++
			j++
		}
	}
	return out
}
