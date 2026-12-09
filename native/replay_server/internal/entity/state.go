package entity

import (
	"errors"
	"fmt"
	"strconv"

	"dolly/replay_server/internal/bitio"
	"dolly/replay_server/internal/s2"
)

// Entity commands, as the two command bits read low bit first.
const (
	CmdUpdate = 0
	CmdLeave  = 1
	CmdCreate = 2
	CmdDelete = 3
)

// SerialBits is the width of an entity serial in a create record.
const SerialBits = 17

// MaxEntities bounds entity indices (14-bit handles).
const MaxEntities = 1 << 14

// Packed is an immutable canonical field encoding (EncodeFields) held outside the entity,
// such as a keyframe blob. Keyframes share them; equal pointers mean equal fields.
type Packed interface {
	Bytes() []byte
}

// Entity is one networked entity.
type Entity struct {
	Index  int32
	Class  *s2.Class
	Serial uint32
	// Extra is the uvarint that follows the serial in a create record, kept verbatim.
	Extra  uint32
	Active bool
	// Fields is the decoded field tree, or nil while the fields are still packed in Ref.
	Fields *Fields
	// Ref holds the packed fields of an entity restored from a keyframe and not yet decoded.
	Ref Packed
}

// Load decodes Ref into Fields.
func (e *Entity) Load() error {
	if e.Fields != nil {
		return nil
	}
	if e.Ref == nil {
		e.Fields = &Fields{}
		return nil
	}
	f, err := DecodeFields(nil, e.Class, e.Ref.Bytes())
	if err != nil {
		return err
	}
	e.Fields, e.Ref = f, nil
	return nil
}

// Clone returns a deep copy. Packed entities stay packed and share their blob.
func (e *Entity) Clone() *Entity {
	c := *e
	c.Fields = e.Fields.Clone()
	return &c
}

// Hash returns a hash of the entity's identity and fields.
func (e *Entity) Hash() uint64 {
	e.Load()
	h := mix(uint64(e.Index), uint64(e.Class.ID))
	h = mix(h, uint64(e.Serial)<<32|uint64(e.Extra))
	if e.Active {
		h = mix(h, 1)
	}
	return mix(h, e.Fields.Hash())
}

// Change is one field write.
type Change struct {
	Path  s2.Path
	Value s2.Value
	Role  s2.Role
	Leaf  *s2.Field
}

// Op is one entity record of a PacketEntities message.
type Op struct {
	Index   int32
	Cmd     uint8
	Class   *s2.Class
	Serial  uint32
	Extra   uint32
	Changes []Change
}

// Baselines supplies the decoded instance baseline of a class.
type Baselines interface {
	Baseline(classID int32) (*Fields, error)
}

// State is the full set of live entities.
type State struct {
	Schema    *s2.Schema
	Baselines Baselines
	Ents      []*Entity
}

// NewState returns an empty state.
func NewState(schema *s2.Schema, b Baselines) *State {
	return &State{Schema: schema, Baselines: b, Ents: make([]*Entity, MaxEntities)}
}

// Clone deep-copies the state.
func (s *State) Clone() *State {
	out := &State{Schema: s.Schema, Baselines: s.Baselines, Ents: make([]*Entity, len(s.Ents))}
	for i, e := range s.Ents {
		if e != nil {
			out.Ents[i] = e.Clone()
		}
	}
	return out
}

// Reset removes every entity.
func (s *State) Reset() { clear(s.Ents) }

// Count returns the number of entities.
func (s *State) Count() int {
	n := 0
	for _, e := range s.Ents {
		if e != nil {
			n++
		}
	}
	return n
}

// Hash returns a hash of every entity.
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

// DecodeError places a decode failure.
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

// Decoder holds scratch buffers for decoding PacketEntities data.
type Decoder struct {
	paths   []s2.Path
	changes []Change
	ops     []Op
	r       bitio.Reader
	// OpLog collects every field-path op read when non-nil.
	OpLog *[]uint8
	// Sizes holds the bit length of each field list of the last Parse, in record order.
	// PacketEntities carries the same list in serialized_entities.
	Sizes []uint32
}

// ReadFields decodes one field list (paths, then values) for class c.
func (d *Decoder) ReadFields(r *bitio.Reader, c *s2.Class, index int32, dst []Change) ([]Change, error) {
	paths, err := s2.ReadPaths(r, d.paths, d.OpLog)
	if err != nil {
		return dst, &DecodeError{Index: index, Class: c.Name, Err: err}
	}
	d.paths = paths
	if c.Serializer == nil {
		return dst, &DecodeError{Index: index, Class: c.Name, Err: ErrUnknownClass}
	}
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

// Parse decodes entity data with n records against s, which supplies the classes of updated
// entities. The returned ops alias decoder scratch storage until the next Parse.
func (d *Decoder) Parse(s *State, data []byte, n int) ([]Op, error) {
	d.r.Reset(data)
	r := &d.r
	d.ops = d.ops[:0]
	d.changes = d.changes[:0]
	d.Sizes = d.Sizes[:0]
	type span struct{ op, lo, hi int }
	spans := make([]span, 0, n)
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
		spans = append(spans, span{len(d.ops), lo, len(d.changes)})
		d.ops = append(d.ops, op)
	}
	for _, sp := range spans {
		d.ops[sp.op].Changes = d.changes[sp.lo:sp.hi:sp.hi]
	}
	return d.ops, nil
}

// Apply applies ops to s and calls touched (if non-nil) with every index it changes.
func (s *State) Apply(ops []Op, touched func(int32)) error {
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
			if err := e.Load(); err != nil {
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

// ApplyFullFrame replaces s with a non-delta frame: every entity the frame does not create
// is removed.
func (s *State) ApplyFullFrame(ops []Op, touched func(int32)) error {
	keep := make([]bool, len(s.Ents))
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
	return s.Apply(ops, touched)
}

// DecodeFields decodes a standalone field list, such as an instance baseline, into a tree.
func DecodeFields(schema *s2.Schema, c *s2.Class, data []byte) (*Fields, error) {
	var d Decoder
	r := bitio.NewReader(data)
	changes, err := d.ReadFields(r, c, -1, nil)
	if err != nil {
		return nil, err
	}
	f := &Fields{}
	applyChanges(f, changes)
	return f, nil
}
