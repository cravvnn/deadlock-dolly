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

// snapField is one counter a snap bumps.
type snapField struct {
	Path s2.Path
	Mask uint64
}

var snapCache sync.Map

// snapFields returns the counters a snap bumps: the interpolation frame and the
// no-interpolation serials, each when it is a fixed 8-bit value.
func snapFields(c *s2.Class) []snapField {
	if v, ok := snapCache.Load(c); ok {
		return v.([]snapField)
	}
	var out []snapField
	if c != nil && c.Serializer != nil {
		if p, ok := InterpFramePath(c); ok {
			if l, ok := c.Serializer.Resolve(p); ok && l.Dec != nil && l.Dec.Kind == s2.DFixed8 {
				out = append(out, snapField{p, interpFrameMask})
			}
		}
		for _, p := range NoInterpSerialPaths(c) {
			out = append(out, snapField{p, 0xff})
		}
	}
	snapCache.Store(c, out)
	return out
}

// snapFlat bumps the interpolation frame (mod 4) and the no-interpolation serials (mod 256)
// of a moved entity, each unless the changes already change it. A serial b does not hold is
// left alone. It returns the bumped values.
func snapFlat(c *s2.Class, a, b Flat, changes []Change) ([]Change, []Change) {
	fields := snapFields(c)
	if len(fields) == 0 || !movedFlat(c, a, b) {
		return changes, nil
	}
	var bumped []Change
	for _, sf := range fields {
		if _, ok := b.Get(sf.Path); !ok && sf.Mask != interpFrameMask {
			continue
		}
		i := sort.Search(len(changes), func(i int) bool { return !changes[i].Path.Less(sf.Path) })
		if i < len(changes) && changes[i].Path == sf.Path {
			continue
		}
		cur, _ := a.Get(sf.Path)
		ch := change(c, sf.Path, s2.Value{W: (cur.W + 1) & sf.Mask, N: 8})
		changes = append(changes, Change{})
		copy(changes[i+1:], changes[i:])
		changes[i] = ch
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
