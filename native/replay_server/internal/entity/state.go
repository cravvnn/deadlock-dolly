package entity

import (
	"errors"
	"fmt"
	"slices"
	"strconv"

	"dolly/replay_server/internal/bitio"
	"dolly/replay_server/internal/s2"
)

const (
	CmdUpdate = 0
	CmdLeave  = 1
	CmdCreate = 2
	CmdDelete = 3
)

const SerialBits = 17

const MaxEntities = 1 << 14

type Packed interface {
	Bytes() []byte
}

type Entity struct {
	Index  int32
	Class  *s2.Class
	Serial uint32
	Extra  uint32
	Active bool
	Fields *Fields
	Ref Packed
}

func (e *Entity) Load() error {
	if e.Fields != nil {
		return nil
	}
	var d Decoder
	return e.LoadWith(&d)
}

func (e *Entity) LoadWith(d *Decoder) error {
	if e.Fields != nil {
		return nil
	}
	if e.Ref == nil {
		e.Fields = &Fields{}
		return nil
	}
	f, err := DecodeFieldsWith(d, e.Class, e.Ref.Bytes())
	if err != nil {
		return err
	}
	e.Fields, e.Ref = f, nil
	return nil
}

func (e *Entity) Clone() *Entity {
	c := *e
	c.Fields = e.Fields.Clone()
	return &c
}

func (e *Entity) Hash() uint64 {
	e.Load()
	h := mix(uint64(e.Index), uint64(e.Class.ID))
	h = mix(h, uint64(e.Serial)<<32|uint64(e.Extra))
	if e.Active {
		h = mix(h, 1)
	}
	return mix(h, e.Fields.Hash())
}

type Change struct {
	Value s2.Value
	Leaf  *s2.Field
	Path  s2.Path
	Role  s2.Role
}

type Op struct {
	Index   int32
	Cmd     uint8
	Class   *s2.Class
	Serial  uint32
	Extra   uint32
	Changes []Change
}

type Baselines interface {
	Baseline(classID int32) (*Fields, error)
}

type State struct {
	Schema    *s2.Schema
	Baselines Baselines
	Ents      []*Entity
}

func NewState(schema *s2.Schema, b Baselines) *State {
	return &State{Schema: schema, Baselines: b, Ents: make([]*Entity, MaxEntities)}
}

func (s *State) Clone() *State {
	out := &State{Schema: s.Schema, Baselines: s.Baselines, Ents: make([]*Entity, len(s.Ents))}
	for i, e := range s.Ents {
		if e != nil {
			out.Ents[i] = e.Clone()
		}
	}
	return out
}

func (s *State) Reset() { clear(s.Ents) }

func (s *State) Count() int {
	n := 0
	for _, e := range s.Ents {
		if e != nil {
			n++
		}
	}
	return n
}

func (s *State) Hash() uint64 {
	var h uint64
	for _, e := range s.Ents {
		if e != nil {
			h ^= e.Hash()
		}
	}
	return h
}

var (
	ErrUnknownClass  = errors.New("entity: unknown class")
	ErrUnknownEntity = errors.New("entity: update for unknown entity")
	ErrBadIndex      = errors.New("entity: entity index out of range")
)

type DecodeError struct {
	Index int32
	Class string
	Path  s2.Path
	Err   error
}

func (e *DecodeError) Error() string {
	return fmt.Sprintf("entity %d (%s) path %s: %v", e.Index, e.Class, e.Path, e.Err)
}

func (e *DecodeError) Unwrap() error { return e.Err }

type opSpan struct{ op, lo, hi int }

type Decoder struct {
	paths     []s2.Path
	changes   []Change
	ops       []Op
	spans     []opSpan
	r         bitio.Reader
	loadPaths []s2.Path
	loadR     bitio.Reader
	OpLog     *[]uint8
	Sizes     []uint32
}

func (d *Decoder) ReadFields(r *bitio.Reader, c *s2.Class, index int32, dst []Change) ([]Change, error) {
	paths, err := s2.ReadPaths(r, d.paths, d.OpLog)
	if err != nil {
		return dst, &DecodeError{Index: index, Class: c.Name, Err: err}
	}
	d.paths = paths
	if c.Serializer == nil {
		return dst, &DecodeError{Index: index, Class: c.Name, Err: ErrUnknownClass}
	}
	dst = slices.Grow(dst, len(paths))
	for _, p := range paths {
		leaf, ok := c.Serializer.Resolve(p)
		if !ok || leaf.Dec == nil {
			return dst, &DecodeError{Index: index, Class: c.Name, Path: p, Err: s2.ErrBadFieldPath}
		}
		v, err := s2.ReadValue(r, leaf.Dec)
		if err != nil {
			return dst, &DecodeError{Index: index, Class: c.Name, Path: p, Err: err}
		}
		dst = append(dst, Change{Path: p, Value: v, Role: leaf.Role, Leaf: leaf.Field})
	}
	return dst, nil
}

func (d *Decoder) Parse(s *State, data []byte, n int) ([]Op, error) {
	d.r.Reset(data)
	r := &d.r
	d.ops = d.ops[:0]
	d.changes = d.changes[:0]
	d.spans = d.spans[:0]
	d.Sizes = d.Sizes[:0]
	if cap(d.spans) < n {
		d.spans = make([]opSpan, 0, n)
	}
	if cap(d.ops) < n {
		d.ops = make([]Op, 0, n)
	}
	index := int32(-1)
	for ; n > 0; n-- {
		off, err := r.ReadUBitVar()
		if err != nil {
			return nil, err
		}
		index += int32(off) + 1
		if index < 0 || index >= MaxEntities {
			return nil, ErrBadIndex
		}
		cmd, err := r.ReadBits(2)
		if err != nil {
			return nil, err
		}
		op := Op{Index: index, Cmd: uint8(cmd)}
		var class *s2.Class
		switch cmd {
		case CmdCreate:
			id, err := r.ReadBits(s.Schema.ClassIDBits)
			if err != nil {
				return nil, err
			}
			if op.Serial, err = r.ReadBits(SerialBits); err != nil {
				return nil, err
			}
			if op.Extra, err = r.ReadUvarint32(); err != nil {
				return nil, err
			}
			class = s.Schema.Classes[int32(id)]
			if class == nil {
				return nil, &DecodeError{Index: index, Class: strconv.Itoa(int(id)), Err: ErrUnknownClass}
			}
			op.Class = class
		case CmdUpdate:
			if e := s.Ents[index]; e != nil {
				class = e.Class
			} else {
				return nil, &DecodeError{Index: index, Err: ErrUnknownEntity}
			}
			op.Class = class
		}
		lo := len(d.changes)
		if class != nil {
			pos := r.Pos()
			if d.changes, err = d.ReadFields(r, class, index, d.changes); err != nil {
				return nil, err
			}
			d.Sizes = append(d.Sizes, uint32(r.Pos()-pos))
		}
		d.spans = append(d.spans, opSpan{len(d.ops), lo, len(d.changes)})
		d.ops = append(d.ops, op)
	}
	for _, sp := range d.spans {
		d.ops[sp.op].Changes = d.changes[sp.lo:sp.hi:sp.hi]
	}
	return d.ops, nil
}

func (s *State) Apply(ops []Op, touched func(int32)) error {
	var d Decoder
	return s.ApplyWith(&d, ops, touched)
}

func (s *State) ApplyWith(d *Decoder, ops []Op, touched func(int32)) error {
	for i := range ops {
		op := &ops[i]
		switch op.Cmd {
		case CmdCreate:
			e := &Entity{Index: op.Index, Class: op.Class, Serial: op.Serial, Extra: op.Extra, Active: true}
			base, err := s.Baselines.Baseline(op.Class.ID)
			if err != nil {
				return err
			}
			if base != nil {
				e.Fields = base.Clone()
			} else {
				e.Fields = &Fields{}
			}
			applyChanges(e.Fields, op.Changes)
			s.Ents[op.Index] = e
		case CmdUpdate:
			e := s.Ents[op.Index]
			if e == nil {
				return &DecodeError{Index: op.Index, Err: ErrUnknownEntity}
			}
			if err := e.LoadWith(d); err != nil {
				return err
			}
			e.Active = true
			applyChanges(e.Fields, op.Changes)
		case CmdLeave:
			if e := s.Ents[op.Index]; e != nil {
				e.Active = false
			}
		case CmdDelete:
			s.Ents[op.Index] = nil
		}
		if touched != nil {
			touched(op.Index)
		}
	}
	return nil
}

func applyChanges(f *Fields, changes []Change) {
	for i := range changes {
		c := &changes[i]
		f.Set(c.Path, c.Value, c.Role)
	}
}

func (s *State) ApplyFullFrame(ops []Op, touched func(int32)) error {
	var d Decoder
	return s.ApplyFullFrameWith(&d, ops, touched)
}

func (s *State) ApplyFullFrameWith(d *Decoder, ops []Op, touched func(int32)) error {
	var keepArr [MaxEntities]bool
	var keep []bool
	if len(s.Ents) <= len(keepArr) {
		keep = keepArr[:len(s.Ents)]
	} else {
		keep = make([]bool, len(s.Ents))
	}
	for i := range ops {
		if ops[i].Cmd == CmdCreate || ops[i].Cmd == CmdUpdate {
			keep[ops[i].Index] = true
		}
	}
	for i, e := range s.Ents {
		if e != nil && !keep[i] {
			s.Ents[i] = nil
			if touched != nil {
				touched(int32(i))
			}
		}
	}
	return s.ApplyWith(d, ops, touched)
}

func DecodeFields(schema *s2.Schema, c *s2.Class, data []byte) (*Fields, error) {
	var d Decoder
	return DecodeFieldsWith(&d, c, data)
}

func DecodeFieldsWith(d *Decoder, c *s2.Class, data []byte) (*Fields, error) {
	d.loadR.Reset(data)
	paths, err := s2.ReadPaths(&d.loadR, d.loadPaths, nil)
	if err != nil {
		return nil, &DecodeError{Index: -1, Class: c.Name, Err: err}
	}
	d.loadPaths = paths
	if c.Serializer == nil {
		return nil, &DecodeError{Index: -1, Class: c.Name, Err: ErrUnknownClass}
	}
	f := &Fields{}
	for _, p := range paths {
		leaf, ok := c.Serializer.Resolve(p)
		if !ok || leaf.Dec == nil {
			return nil, &DecodeError{Index: -1, Class: c.Name, Path: p, Err: s2.ErrBadFieldPath}
		}
		v, err := s2.ReadValue(&d.loadR, leaf.Dec)
		if err != nil {
			return nil, &DecodeError{Index: -1, Class: c.Name, Path: p, Err: err}
		}
		f.Set(p, v, leaf.Role)
	}
	return f, nil
}
