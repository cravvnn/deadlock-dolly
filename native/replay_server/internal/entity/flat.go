package entity

import (
	"slices"
	"sort"
	"sync"

	"dolly/replay_server/internal/s2"
)

type KV struct {
	Path  s2.Path
	Value s2.Value
}

type Flat []KV

func (f Flat) Get(p s2.Path) (s2.Value, bool) {
	i := sort.Search(len(f), func(i int) bool { return !f[i].Path.Less(p) })
	if i < len(f) && f[i].Path == p {
		return f[i].Value, true
	}
	return s2.Value{}, false
}

func Flatten(e *Entity, dst Flat, scratch *Decoder) (Flat, error) {
	dst = dst[:0]
	if e.Fields != nil {
		e.Fields.Walk(func(p s2.Path, v s2.Value) { dst = append(dst, KV{p, v}) })
		return dst, nil
	}
	if e.Ref == nil {
		return dst, nil
	}
	scratch.loadR.Reset(e.Ref.Bytes())
	r := &scratch.loadR
	paths, err := s2.ReadPaths(r, scratch.paths, nil)
	if err != nil {
		return nil, err
	}
	scratch.paths = paths
	dst = slices.Grow(dst, len(paths))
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

func appendResendFlat(out []Change, c *s2.Class, b Flat, resend Resend, rootResend RootResend) []Change {
	ser := c.Serializer
	if ser == nil {
		return out
	}
	for j := range b {
		p := b[j].Path
		if rootResend != nil && !rootResend(c, p.P[0]) {
			continue
		}
		if l, ok := ser.Resolve(p); ok && resend(c, p, l.Role, l.Field) {
			out = append(out, Change{Path: p, Value: b[j].Value, Role: l.Role, Leaf: l.Field})
		}
	}
	return out
}

func DiffFlat(c *s2.Class, a, b Flat, resend Resend, rootResend RootResend) []Change {
	return appendDiffFlat(nil, c, a, b, resend, rootResend)
}

func appendDiffFlat(out []Change, c *s2.Class, a, b Flat, resend Resend, rootResend RootResend) []Change {
	base := len(out)
	ser := c.Serializer
	i, j := 0, 0
	for i < len(a) || j < len(b) {
		switch {
		case j == len(b) || i < len(a) && a[i].Path.Less(b[j].Path):
			if ch, ok := zeroChangeFlat(c, b, a[i].Path); ok && !(len(out) > base && out[len(out)-1].Path == ch.Path) {
				out = append(out, ch)
			}
			i++
		case i == len(a) || b[j].Path.Less(a[i].Path):
			out = append(out, change(c, b[j].Path, b[j].Value))
			j++
		default:
			if !a[i].Value.Equal(b[j].Value) {
				out = append(out, change(c, b[j].Path, b[j].Value))
			} else if resend != nil && ser != nil {
				p := b[j].Path
				if rootResend == nil || rootResend(c, p.P[0]) {
					if l, ok := ser.Resolve(p); ok && resend(c, p, l.Role, l.Field) {
						out = append(out, Change{Path: p, Value: b[j].Value, Role: l.Role, Leaf: l.Field})
					}
				}
			}
			i++
			j++
		}
	}
	return out
}

func zeroChangeFlat(c *s2.Class, b Flat, p s2.Path) (Change, bool) {
	if c.Serializer == nil {
		return Change{}, false
	}
	for _, g := range c.Serializer.Guards(p) {
		v, ok := b.Get(g.Prefix)
		if !ok {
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

func (f Flat) hasUnder(p s2.Path) bool {
	i := sort.Search(len(f), func(i int) bool { return !f[i].Path.Less(p) })
	if i < len(f) && f[i].Path == p {
		i++
	}
	return i < len(f) && p.Prefix(f[i].Path)
}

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

type SnapHeld struct {
	m      map[int32]map[s2.Path]uint64
	shared bool
}

func (h *SnapHeld) cow() {
	if h == nil || !h.shared {
		return
	}
	if len(h.m) > 0 {
		nm := make(map[int32]map[s2.Path]uint64, len(h.m))
		for i, e := range h.m {
			c := make(map[s2.Path]uint64, len(e))
			for p, v := range e {
				c[p] = v
			}
			nm[i] = c
		}
		h.m = nm
	}
	h.shared = false
}

func (h *SnapHeld) Snapshot() *SnapHeld {
	if h == nil {
		return &SnapHeld{}
	}
	h.shared = true
	return &SnapHeld{m: h.m, shared: true}
}

func (h *SnapHeld) Get(i int32, p s2.Path) (uint64, bool) {
	if h == nil {
		return 0, false
	}
	v, ok := h.m[i][p]
	return v, ok
}

func (h *SnapHeld) set(i int32, p s2.Path, v uint64) {
	h.cow()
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

func (h *SnapHeld) Len() int {
	if h == nil {
		return 0
	}
	return len(h.m)
}

func (h *SnapHeld) Reset() {
	if h != nil {
		h.m = nil
		h.shared = false
	}
}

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

func (h *SnapHeld) Observe(ops []Op, record bool) {
	if h == nil || (!record && len(h.m) == 0) {
		return
	}
	for i := range ops {
		op := &ops[i]
		switch op.Cmd {
		case CmdCreate, CmdDelete, CmdLeave:
			if _, exists := h.m[op.Index]; exists {
				h.cow()
				delete(h.m, op.Index)
			}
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
				h.cow()
				e = h.m[op.Index]
				delete(e, p)
			}
		}
		if len(e) == 0 {
			h.cow()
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

func snapBase(held func(s2.Path) (uint64, bool), a Flat, p s2.Path) uint64 {
	if held != nil {
		if v, ok := held(p); ok {
			return v
		}
	}
	cur, _ := a.Get(p)
	return cur.W
}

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

func appendCreateChangesFlat(out []Change, c *s2.Class, b Flat, bf Flat, resend Resend, rootResend RootResend) []Change {
	base := len(out)
	out = slices.Grow(out, len(b)/4)
	ser := c.Serializer
	i, j := 0, 0
	for i < len(b) || j < len(bf) {
		switch {
		case j == len(bf) || i < len(b) && b[i].Path.Less(bf[j].Path):
			out = append(out, change(c, b[i].Path, b[i].Value))
			i++
		case i == len(b) || bf[j].Path.Less(b[i].Path):
			if ch, ok := zeroChangeFlat(c, b, bf[j].Path); ok && !(len(out) > base && out[len(out)-1].Path == ch.Path) {
				if v, _ := bf.Get(ch.Path); !ch.Value.Equal(v) {
					out = append(out, ch)
				}
			}
			j++
		default:
			if !bf[j].Value.Equal(b[i].Value) {
				out = append(out, change(c, b[i].Path, b[i].Value))
			} else if resend != nil && ser != nil {
				p := b[i].Path
				if rootResend == nil || rootResend(c, p.P[0]) {
					if l, ok := ser.Resolve(p); ok && resend(c, p, l.Role, l.Field) {
						out = append(out, Change{Path: p, Value: b[i].Value, Role: l.Role, Leaf: l.Field})
					}
				}
			}
			i++
			j++
		}
	}
	return out
}
