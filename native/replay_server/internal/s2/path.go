package s2

import (
	"strconv"
	"strings"
)

// MaxDepth bounds a field path. Deadlock nests at most five deep; Source 2 allows eight.
const MaxDepth = 8

// Path is a decoded field path. Components are field or element indices.
type Path struct {
	N uint8
	P [MaxDepth]uint16
}

// Less orders paths lexicographically, a prefix before its extensions.
func (p Path) Less(q Path) bool {
	n := p.N
	if q.N < n {
		n = q.N
	}
	for i := uint8(0); i < n; i++ {
		if p.P[i] != q.P[i] {
			return p.P[i] < q.P[i]
		}
	}
	return p.N < q.N
}

// Prefix reports whether q extends p.
func (p Path) Prefix(q Path) bool {
	if q.N <= p.N {
		return false
	}
	for i := uint8(0); i < p.N; i++ {
		if p.P[i] != q.P[i] {
			return false
		}
	}
	return true
}

// Append returns p extended by one component.
func (p Path) Append(v int) Path {
	p.P[p.N] = uint16(v)
	p.N++
	return p
}

func (p Path) String() string {
	var b strings.Builder
	for i := uint8(0); i < p.N; i++ {
		if i > 0 {
			b.WriteByte('.')
		}
		b.WriteString(strconv.Itoa(int(p.P[i])))
	}
	return b.String()
}

// Role is what a path addresses inside its field.
type Role uint8

const (
	// RoleValue is a simple value or an array element.
	RoleValue Role = iota
	// RolePresence is a fixed table's pointer-present bit.
	RolePresence
	// RoleLength is a variable array or table length.
	RoleLength
)

// Leaf is the field and decoder a path resolves to.
type Leaf struct {
	Field *Field
	Dec   *Decoder
	Role  Role
}

// Resolve finds the decoder for a path, following s2replay's decoderByPath rules.
func (s *Serializer) Resolve(p Path) (Leaf, bool) {
	return s.resolve(p, 0)
}

func (s *Serializer) resolve(p Path, pos int) (Leaf, bool) {
	if pos >= int(p.N) || int(p.P[pos]) >= len(s.Fields) {
		return Leaf{}, false
	}
	return s.Fields[p.P[pos]].resolve(p, pos+1)
}

func (f *Field) resolve(p Path, pos int) (Leaf, bool) {
	last := int(p.N) - 1
	switch f.Model {
	case ModelFixedArray:
		return Leaf{Field: f, Dec: f.Dec}, true
	case ModelFixedTable:
		if last == pos-1 {
			return Leaf{Field: f, Dec: f.Base, Role: RolePresence}, true
		}
		if f.Serializer != nil {
			if l, ok := f.Serializer.resolve(p, pos); ok {
				return l, true
			}
		}
		return Leaf{Field: f, Dec: f.Base, Role: RolePresence}, true
	case ModelVariableArray:
		if last == pos {
			return Leaf{Field: f, Dec: f.Child}, true
		}
		return Leaf{Field: f, Dec: f.Base, Role: RoleLength}, true
	case ModelVariableTable:
		if last >= pos+1 && f.Serializer != nil {
			return f.Serializer.resolve(p, pos+1)
		}
		return Leaf{Field: f, Dec: f.Base, Role: RoleLength}, true
	}
	return Leaf{Field: f, Dec: f.Dec}, true
}

// Name returns the dotted field name of a path, with zero-padded element indices.
func (s *Serializer) PathName(p Path) string {
	return strings.Join(s.names(p, 0), ".")
}

func (s *Serializer) names(p Path, pos int) []string {
	if pos >= int(p.N) || int(p.P[pos]) >= len(s.Fields) {
		return nil
	}
	return s.Fields[p.P[pos]].names(p, pos+1)
}

func pad(i uint16) string {
	s := strconv.Itoa(int(i))
	for len(s) < 4 {
		s = "0" + s
	}
	return s
}

func (f *Field) names(p Path, pos int) []string {
	parts := make([]string, 0, 4)
	if f.SendNode != "" {
		parts = append(parts, strings.Split(f.SendNode, ".")...)
	}
	parts = append(parts, f.Name)
	last := int(p.N) - 1
	switch f.Model {
	case ModelFixedArray, ModelVariableArray:
		if last == pos {
			parts = append(parts, pad(p.P[pos]))
		}
	case ModelFixedTable:
		if last >= pos && f.Serializer != nil {
			parts = append(parts, f.Serializer.names(p, pos)...)
		}
	case ModelVariableTable:
		if last != pos-1 {
			parts = append(parts, pad(p.P[pos]))
			if last != pos && f.Serializer != nil {
				parts = append(parts, f.Serializer.names(p, pos+1)...)
			}
		}
	}
	return parts
}

// PathOf resolves a dotted name such as "CBodyComponent.m_cellX" to its path.
func (c *Class) PathOf(name string) (Path, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if r, ok := c.paths[name]; ok {
		return r.path, r.ok
	}
	var p Path
	ok := c.Serializer != nil && c.Serializer.find(strings.Split(name, "."), &p, 0)
	if c.paths == nil {
		c.paths = map[string]pathResult{}
	}
	c.paths[name] = pathResult{p, ok}
	return p, ok
}

func (s *Serializer) find(parts []string, p *Path, pos int) bool {
	if len(parts) == 0 || pos >= MaxDepth {
		return false
	}
	for i, f := range s.Fields {
		if f.match(parts, p, pos, i) {
			return true
		}
	}
	return false
}

func (f *Field) match(parts []string, p *Path, pos, index int) bool {
	names := []string{f.Name}
	if f.SendNode != "" {
		names = append(strings.Split(f.SendNode, "."), f.Name)
	}
	if len(parts) < len(names) {
		return false
	}
	for i := range names {
		if parts[i] != names[i] {
			return false
		}
	}
	p.P[pos] = uint16(index)
	rest := parts[len(names):]
	switch f.Model {
	case ModelFixedTable:
		if len(rest) == 0 {
			p.N = uint8(pos + 1)
			return true
		}
		return f.Serializer != nil && f.Serializer.find(rest, p, pos+1)
	case ModelVariableTable:
		if len(rest) < 2 || f.Serializer == nil || pos+1 >= MaxDepth {
			return false
		}
		n, err := strconv.ParseUint(rest[0], 10, 16)
		if err != nil {
			return false
		}
		p.P[pos+1] = uint16(n)
		return f.Serializer.find(rest[1:], p, pos+2)
	case ModelFixedArray, ModelVariableArray:
		if len(rest) != 1 || pos+1 >= MaxDepth {
			return false
		}
		n, err := strconv.ParseUint(rest[0], 10, 16)
		if err != nil {
			return false
		}
		p.P[pos+1] = uint16(n)
		p.N = uint8(pos + 2)
		return true
	case ModelSimple:
		p.N = uint8(pos + 1)
		return len(rest) == 0
	}
	return false
}

// Guard is a structural value that must allow a path to exist: a variable array or table
// length that must exceed Elem, or a fixed table presence bit that must be set.
type Guard struct {
	Prefix Path
	Role   Role
	Elem   uint16
}

// Guards lists the structural values a path depends on, outermost first.
func (s *Serializer) Guards(p Path) []Guard {
	var out []Guard
	cur := s
	pos := 0
	for cur != nil && pos < int(p.N) && int(p.P[pos]) < len(cur.Fields) {
		f := cur.Fields[p.P[pos]]
		prefix := p
		prefix.N = uint8(pos + 1)
		for i := pos + 1; i < MaxDepth; i++ {
			prefix.P[i] = 0
		}
		pos++
		if pos >= int(p.N) {
			return out
		}
		switch f.Model {
		case ModelFixedTable:
			out = append(out, Guard{Prefix: prefix, Role: RolePresence})
			cur = f.Serializer
		case ModelVariableArray:
			out = append(out, Guard{Prefix: prefix, Role: RoleLength, Elem: p.P[pos]})
			return out
		case ModelVariableTable:
			out = append(out, Guard{Prefix: prefix, Role: RoleLength, Elem: p.P[pos]})
			pos++
			cur = f.Serializer
		default:
			return out
		}
	}
	return out
}
