// Package entity keeps entity state as raw wire values and encodes and decodes
// CSVCMsg_PacketEntities losslessly.
package entity

import (
	"dolly/replay_server/internal/s2"
)

// Fields is an entity's field state: a tree indexed by path component. A component can hold a
// value (V) and also be the prefix of deeper paths (K), as array lengths and table presence
// bits are.
type Fields struct {
	V []s2.Value
	K []*Fields
}

// Get returns the value at p.
func (f *Fields) Get(p s2.Path) (s2.Value, bool) {
	n := f
	for i := 0; i < int(p.N)-1; i++ {
		c := int(p.P[i])
		if c >= len(n.K) || n.K[c] == nil {
			return s2.Value{}, false
		}
		n = n.K[c]
	}
	c := int(p.P[p.N-1])
	if c >= len(n.V) || !n.V[c].IsSet() {
		return s2.Value{}, false
	}
	return n.V[c], true
}

// node returns the node holding p's last component, creating it.
func (f *Fields) node(p s2.Path) *Fields {
	n := f
	for i := 0; i < int(p.N)-1; i++ {
		c := int(p.P[i])
		if c >= len(n.K) {
			n.K = growK(n.K, c+1)
		}
		if n.K[c] == nil {
			n.K[c] = &Fields{}
		}
		n = n.K[c]
	}
	return n
}

func growK(k []*Fields, n int) []*Fields {
	if n <= cap(k) {
		return k[:n]
	}
	out := make([]*Fields, n, n+n/2)
	copy(out, k)
	return out
}

func growV(v []s2.Value, n int) []s2.Value {
	if n <= cap(v) {
		return v[:n]
	}
	out := make([]s2.Value, n, n+n/2)
	copy(out, v)
	return out
}

// Set stores v at p, applying what the client does when a structural value changes: a
// variable array or table shrinks to its new length, and a fixed table whose pointer is
// cleared loses its contents.
func (f *Fields) Set(p s2.Path, v s2.Value, role s2.Role) {
	n := f.node(p)
	c := int(p.P[p.N-1])
	if c >= len(n.V) {
		n.V = growV(n.V, c+1)
	}
	n.V[c] = v
	switch role {
	case s2.RoleLength:
		length, ok := v.Uvarint()
		if !ok || c >= len(n.K) || n.K[c] == nil {
			return
		}
		k := n.K[c]
		if int(length) < len(k.V) {
			clearV(k.V[length:])
			k.V = k.V[:length]
		}
		if int(length) < len(k.K) {
			clearK(k.K[length:])
			k.K = k.K[:length]
		}
	case s2.RolePresence:
		if v.W == 0 && c < len(n.K) {
			n.K[c] = nil
		}
	}
}

func clearV(v []s2.Value) {
	for i := range v {
		v[i] = s2.Value{}
	}
}

func clearK(k []*Fields) {
	for i := range k {
		k[i] = nil
	}
}

// Clone returns a deep copy; raw value bit strings are immutable and shared.
func (f *Fields) Clone() *Fields {
	if f == nil {
		return nil
	}
	out := &Fields{}
	if len(f.V) > 0 {
		out.V = make([]s2.Value, len(f.V))
		copy(out.V, f.V)
	}
	if len(f.K) > 0 {
		out.K = make([]*Fields, len(f.K))
		for i, k := range f.K {
			out.K[i] = k.Clone()
		}
	}
	return out
}

// Walk visits every set value in path order: a component's own value before its children.
func (f *Fields) Walk(fn func(p s2.Path, v s2.Value)) {
	var p s2.Path
	f.walk(&p, fn)
}

func (f *Fields) walk(p *s2.Path, fn func(p s2.Path, v s2.Value)) {
	if f == nil || int(p.N) >= s2.MaxDepth {
		return
	}
	n := len(f.V)
	if len(f.K) > n {
		n = len(f.K)
	}
	depth := p.N
	p.N++
	for i := 0; i < n; i++ {
		p.P[depth] = uint16(i)
		if i < len(f.V) && f.V[i].IsSet() {
			fn(*p, f.V[i])
		}
		if i < len(f.K) && f.K[i] != nil {
			f.K[i].walk(p, fn)
		}
	}
	p.N--
	p.P[depth] = 0
}

// Count returns the number of set values.
func (f *Fields) Count() int {
	n := 0
	f.Walk(func(s2.Path, s2.Value) { n++ })
	return n
}

// Hash returns a hash of every path and value.
func (f *Fields) Hash() uint64 {
	h := uint64(0x9e3779b97f4a7c15)
	f.Walk(func(p s2.Path, v s2.Value) {
		var k uint64
		for i := uint8(0); i < p.N; i++ {
			k = k*0x10001 + uint64(p.P[i]) + 1
		}
		h = mix(h, k)
		h = mix(h, uint64(v.N))
		h = mix(h, v.W)
		for i := 0; i+8 <= len(v.X); i += 8 {
			h = mix(h, le64(v.X[i:]))
		}
		if r := len(v.X) % 8; r != 0 {
			var t [8]byte
			copy(t[:], v.X[len(v.X)-r:])
			h = mix(h, le64(t[:]))
		}
	})
	return h
}

func le64(b []byte) uint64 {
	return uint64(b[0]) | uint64(b[1])<<8 | uint64(b[2])<<16 | uint64(b[3])<<24 |
		uint64(b[4])<<32 | uint64(b[5])<<40 | uint64(b[6])<<48 | uint64(b[7])<<56
}

func mix(h, v uint64) uint64 {
	h ^= v + 0x9e3779b97f4a7c15 + h<<6 + h>>2
	h *= 0xff51afd7ed558ccd
	return h ^ h>>33
}
