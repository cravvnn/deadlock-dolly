package entity

import (
	"bytes"
	"encoding/binary"
	"runtime"
	"sync"

	"dolly/replay_server/internal/bitio"
	"dolly/replay_server/internal/s2"
)

type Transform func(c *s2.Class, ch *Change) s2.Value

type Encoder struct {
	w     bitio.Writer
	paths []s2.Path
	Transform Transform
	Sizes []uint32
}

func SerializedSizes(sizes []uint32) []byte {
	out := make([]byte, 0, len(sizes)*2)
	for _, n := range sizes {
		out = binary.AppendUvarint(out, uint64(n))
	}
	return out
}

// Encode writes ops, which must be in increasing index order, and returns a fresh copy of
// the entity data.
func (e *Encoder) Encode(ops []Op, classIDBits int) []byte {
	e.w.Reset()
	e.Sizes = e.Sizes[:0]
	prev := int32(-1)
	for i := range ops {
		op := &ops[i]
		e.w.WriteUBitVar(uint32(op.Index - prev - 1))
		prev = op.Index
		e.w.WriteBits(uint32(op.Cmd), 2)
		switch op.Cmd {
		case CmdCreate:
			e.w.WriteBits(uint32(op.Class.ID), classIDBits)
			e.w.WriteBits(op.Serial, SerialBits)
			e.w.WriteUvarint32(op.Extra)
			e.writeFields(op.Class, op.Changes)
		case CmdUpdate:
			e.writeFields(op.Class, op.Changes)
		}
	}
	out := e.w.Bytes()
	return append([]byte(nil), out...)
}

func (e *Encoder) writeFields(c *s2.Class, changes []Change) {
	start := e.w.Len()
	defer func() { e.Sizes = append(e.Sizes, uint32(e.w.Len()-start)) }()
	e.paths = e.paths[:0]
	for i := range changes {
		e.paths = append(e.paths, changes[i].Path)
	}
	s2.WritePaths(&e.w, e.paths)
	for i := range changes {
		ch := &changes[i]
		v := ch.Value
		if e.Transform != nil {
			v = e.Transform(c, ch)
		}
		v.Write(&e.w)
	}
}

func EncodeFields(c *s2.Class, f *Fields) []byte {
	var p Packer
	return p.Pack(nil, f)
}

type Packer struct {
	w     bitio.Writer
	paths []s2.Path
	vals  []s2.Value
}

func (p *Packer) Pack(dst []byte, f *Fields) []byte {
	p.paths, p.vals = p.paths[:0], p.vals[:0]
	f.Walk(func(path s2.Path, v s2.Value) {
		p.paths = append(p.paths, path)
		p.vals = append(p.vals, v)
	})
	p.w.Reset()
	s2.WritePaths(&p.w, p.paths)
	for _, v := range p.vals {
		v.Write(&p.w)
	}
	return append(dst, p.w.Bytes()...)
}

func FieldChanges(c *s2.Class, f *Fields) []Change {
	var out []Change
	f.Walk(func(p s2.Path, v s2.Value) {
		out = append(out, change(c, p, v))
	})
	return out
}

func change(c *s2.Class, p s2.Path, v s2.Value) Change {
	ch := Change{Path: p, Value: v}
	if c.Serializer != nil {
		if l, ok := c.Serializer.Resolve(p); ok {
			ch.Role, ch.Leaf = l.Role, l.Field
		}
	}
	return ch
}

func createChanges(c *s2.Class, f, base *Fields) []Change {
	var out []Change
	f.Walk(func(p s2.Path, v s2.Value) {
		if base != nil {
			if b, ok := base.Get(p); ok && b.Equal(v) {
				return
			}
		}
		out = append(out, change(c, p, v))
	})
	return out
}

func (s *State) createOp(e *Entity, d *Decoder, flat Flat, resend Resend, rootResend RootResend, pose TickShift) (Op, error) {
	op, _, err := s.createOpInto(e, d, flat, resend, rootResend, pose, nil)
	return op, err
}

func (s *State) createOpInto(e *Entity, d *Decoder, flat Flat, resend Resend, rootResend RootResend, pose TickShift, chBuf []Change) (Op, []Change, error) {
	var baseFlat Flat
	var base *Fields
	var err error
	if fb, ok := s.Baselines.(FlatBaselines); ok {
		if baseFlat, err = fb.BaselineFlat(e.Class.ID); err != nil {
			return Op{}, chBuf, err
		}
	} else {
		if base, err = s.Baselines.Baseline(e.Class.ID); err != nil {
			return Op{}, chBuf, err
		}
		if base != nil {
			base.Walk(func(p s2.Path, v s2.Value) { baseFlat = append(baseFlat, KV{p, v}) })
		}
	}
	if flat == nil {
		if flat, err = Flatten(e, nil, d); err != nil {
			return Op{}, chBuf, err
		}
	}
	lo := len(chBuf)
	chBuf = appendCreateChangesFlat(chBuf, e.Class, flat, baseFlat, resend, rootResend)
	if pose != nil {
		sub := rebasePoseInPlace(e.Class, flat.Get, chBuf[lo:], pose, true)
		chBuf = append(chBuf[:lo], sub...)
	}
	return Op{Index: e.Index, Cmd: CmdCreate, Class: e.Class, Serial: e.Serial, Extra: e.Extra,
		Changes: chBuf[lo:len(chBuf):len(chBuf)]}, chBuf, nil
}

// CreateOp returns a create record that rebuilds e from its class baseline. Values equal to
// the baseline are left out unless resend (if non-nil) selects them: the client holds the
// baseline as sent, so a rebased time must be written even when it matches. pose (if
// non-nil) rebases the pose recipe tick, whose four bytes are then always written.
func (s *State) CreateOp(e *Entity, resend Resend, pose TickShift) (Op, error) {
	var d Decoder
	return s.createOp(e, &d, nil, resend, nil, pose)
}

func (s *State) CreateOpFiltered(e *Entity, resend Resend, classResend ClassResend, rootResend RootResend, pose TickShift) (Op, error) {
	var d Decoder
	if resend != nil && classResend != nil && !classResend(e.Class) {
		resend = nil
		rootResend = nil
	}
	return s.createOp(e, &d, nil, resend, rootResend, pose)
}

func (s *State) FullFrame(keep func(*Entity) bool, resend Resend, pose TickShift) ([]Op, error) {
	var ops []Op
	for _, e := range s.Ents {
		if e == nil || !e.Active || keep != nil && !keep(e) {
			continue
		}
		op, err := s.CreateOp(e, resend, pose)
		if err != nil {
			return nil, err
		}
		ops = append(ops, op)
	}
	return ops, nil
}

type DiffOptions struct {
	Keep             func(*Entity) bool
	KeepFrom         func(*Entity) bool
	UseKeepFrom      bool
	Snap             bool
	Resend           Resend
	ClassNeedsResend ClassResend
	RootNeedsResend  RootResend
	Pose             TickShift
	PoseForce        bool
	Held             *SnapHeld
}

// Resend reports whether a value must be written although it is unchanged.
type Resend func(c *s2.Class, path s2.Path, role s2.Role, leaf *s2.Field) bool

// ClassResend reports whether a class can ever have any field selected by Resend.
type ClassResend func(c *s2.Class) bool

// RootResend reports whether a root serializer field index can contain any field selected by Resend.
type RootResend func(c *s2.Class, root uint16) bool

// FlatBaselines is an optional extension of Baselines that returns a pre-flattened baseline.
type FlatBaselines interface {
	BaselineFlat(classID int32) (Flat, error)
}

func Diff(from, to *State, opt DiffOptions) ([]Op, error) {
	ops, _, err := diff(from, to, opt, false)
	return ops, err
}

func DiffMirror(from, to *State, opt DiffOptions) ([]Op, *State, error) {
	return diff(from, to, opt, true)
}

func diff(from, to *State, opt DiffOptions, mirror bool) ([]Op, *State, error) {
	const chunk = 512
	n := (len(to.Ents) + chunk - 1) / chunk
	parts := make([][]Op, n)
	errs := make([]error, n)
	var next *State
	if mirror {
		next = &State{Schema: to.Schema, Baselines: to.Baselines, Ents: make([]*Entity, len(to.Ents))}
	}
	var wg sync.WaitGroup
	sem := make(chan struct{}, runtime.GOMAXPROCS(0))
	for c := 0; c < n; c++ {
		wg.Add(1)
		sem <- struct{}{}
		go func(c int) {
			defer wg.Done()
			defer func() { <-sem }()
			hi := min((c+1)*chunk, len(to.Ents))
			parts[c], errs[c] = diffRange(from, to, next, opt, c*chunk, hi)
		}(c)
	}
	wg.Wait()
	totalOps := 0
	for c := range parts {
		if errs[c] != nil {
			return nil, nil, errs[c]
		}
		totalOps += len(parts[c])
	}
	ops := make([]Op, 0, totalOps)
	for c := range parts {
		ops = append(ops, parts[c]...)
	}
	return ops, next, nil
}

func diffRange(from, to, next *State, opt DiffOptions, lo, hi int) ([]Op, error) {
	var ops []Op
	var chBuf []Change
	var chSpans []opSpan
	var d Decoder
	var fa, fb Flat
	var err error
	keepFrom := opt.Keep
	if opt.UseKeepFrom {
		keepFrom = opt.KeepFrom
	}
	for i := lo; i < hi; i++ {
		a, b := from.Ents[i], to.Ents[i]
		if a != nil && (!a.Active || keepFrom != nil && !keepFrom(a)) {
			a = nil
		}
		dormant := false
		if b != nil {
			if opt.Keep != nil && !opt.Keep(b) {
				b = nil
			} else if !b.Active {
				dormant = true
				b = nil
			}
		}
		keep := b
		switch {
		case a == nil && b == nil:
			continue
		case b == nil && dormant && a.Serial == to.Ents[i].Serial && a.Class == to.Ents[i].Class:
			ops = append(ops, Op{Index: int32(i), Cmd: CmdLeave})
		case b == nil:
			ops = append(ops, Op{Index: int32(i), Cmd: CmdDelete})
		case a == nil || a.Class != b.Class || a.Serial != b.Serial:
			if fb, err = Flatten(b, fb, &d); err != nil {
				return nil, err
			}
			cr, rr := opt.Resend, opt.RootNeedsResend
			if cr != nil && opt.ClassNeedsResend != nil && !opt.ClassNeedsResend(b.Class) {
				cr, rr = nil, nil
			}
			chLo := len(chBuf)
			var op Op
			op, chBuf, err = to.createOpInto(b, &d, fb, cr, rr, opt.Pose, chBuf)
			if err != nil {
				return nil, err
			}
			if len(chBuf) > chLo {
				chSpans = append(chSpans, opSpan{len(ops), chLo, len(chBuf)})
			}
			ops = append(ops, op)
		default:
			needResend := opt.Resend != nil && (opt.ClassNeedsResend == nil || opt.ClassNeedsResend(b.Class))
			forcePose := opt.Pose != nil && opt.PoseForce && PoseRecipePaths(b.Class) != nil
			sameRef := a == b || (a.Fields == nil && b.Fields == nil && (a.Ref == b.Ref || bytes.Equal(a.Ref.Bytes(), b.Ref.Bytes())))
			if sameRef {
				if !needResend && !forcePose {
					break
				}
				if fb, err = Flatten(b, fb, &d); err != nil {
					return nil, err
				}
				chLo := len(chBuf)
				if needResend {
					chBuf = appendResendFlat(chBuf, b.Class, fb, opt.Resend, opt.RootNeedsResend)
				}
				if opt.Pose != nil {
					sub := rebasePoseInPlace(b.Class, fb.Get, chBuf[chLo:], opt.Pose, opt.PoseForce)
					chBuf = append(chBuf[:chLo], sub...)
				}
				if len(chBuf) > chLo {
					chSpans = append(chSpans, opSpan{len(ops), chLo, len(chBuf)})
					ops = append(ops, Op{Index: int32(i), Cmd: CmdUpdate, Class: b.Class})
				}
				break
			}
			if fa, err = Flatten(a, fa, &d); err != nil {
				return nil, err
			}
			if fb, err = Flatten(b, fb, &d); err != nil {
				return nil, err
			}
			var cr Resend
			var rr RootResend
			if needResend {
				cr, rr = opt.Resend, opt.RootNeedsResend
			}
			chLo := len(chBuf)
			chBuf = appendDiffFlat(chBuf, b.Class, fa, fb, cr, rr)
			if opt.Pose != nil {
				sub := rebasePoseInPlace(b.Class, fb.Get, chBuf[chLo:], opt.Pose, opt.PoseForce)
				chBuf = append(chBuf[:chLo], sub...)
			}
			if opt.Snap {
				var held func(s2.Path) (uint64, bool)
				if opt.Held != nil {
					held = func(p s2.Path) (uint64, bool) { return opt.Held.Get(int32(i), p) }
				}
				sub, bumped := snapFlat(b.Class, fa, fb, chBuf[chLo:], held)
				chBuf = append(chBuf[:chLo], sub...)
				if len(bumped) > 0 && next != nil {
					keep = b.Clone()
					if err := keep.LoadWith(&d); err != nil {
						return nil, err
					}
					for _, ch := range bumped {
						keep.Fields.Set(ch.Path, ch.Value, s2.RoleValue)
					}
				}
			}
			if len(chBuf) > chLo {
				chSpans = append(chSpans, opSpan{len(ops), chLo, len(chBuf)})
				ops = append(ops, Op{Index: int32(i), Cmd: CmdUpdate, Class: b.Class})
			}
		}
		if next != nil && keep != nil {
			if keep == b {
				keep = b.Clone()
			}
			next.Ents[i] = keep
		}
	}
	for _, sp := range chSpans {
		ops[sp.op].Changes = chBuf[sp.lo:sp.hi:sp.hi]
	}
	return ops, nil
}

const InterpFrameName = "m_ubInterpolationFrame"

func InterpFramePath(c *s2.Class) (s2.Path, bool) { return c.PathOf(InterpFrameName) }

var transformNodes = []string{"CBodyComponent.m_skeletonInstance.", "CBodyComponent.m_sceneNode.", "CBodyComponent."}

var transformLeaves = []string{
	"m_vecOrigin.m_cellX", "m_vecOrigin.m_cellY", "m_vecOrigin.m_cellZ",
	"m_vecOrigin.m_vecX", "m_vecOrigin.m_vecY", "m_vecOrigin.m_vecZ", "m_angRotation",
}

var transformCache sync.Map

func TransformPaths(c *s2.Class) []s2.Path {
	if v, ok := transformCache.Load(c); ok {
		return v.([]s2.Path)
	}
	out := transformPaths(c)
	transformCache.Store(c, out)
	return out
}

func transformPaths(c *s2.Class) []s2.Path {
	for _, node := range transformNodes {
		var out []s2.Path
		for _, leaf := range transformLeaves {
			if p, ok := c.PathOf(node + leaf); ok {
				out = append(out, p)
			}
		}
		if len(out) > 0 {
			return out
		}
	}
	return nil
}

func (s *State) FullFrameFrom(from *State, keepFrom, keep func(*Entity) bool, resend Resend, pose TickShift, snap bool, held *SnapHeld) ([]Op, error) {
	ops, err := s.FullFrame(keep, resend, pose)
	if err != nil || !snap || from == nil {
		held.Reset()
		return ops, err
	}
	next := &SnapHeld{}
	var d Decoder
	var fa, fb Flat
	for i := range ops {
		op := &ops[i]
		if int(op.Index) >= len(from.Ents) {
			continue
		}
		a, b := from.Ents[op.Index], s.Ents[op.Index]
		if a == nil || !a.Active || keepFrom != nil && !keepFrom(a) || a.Class != b.Class || a.Serial != b.Serial {
			continue
		}
		fields := SnapCounters(b.Class)
		if len(fields) == 0 {
			continue
		}
		if fa, err = Flatten(a, fa, &d); err != nil {
			return nil, err
		}
		if fb, err = Flatten(b, fb, &d); err != nil {
			return nil, err
		}
		if !movedFlat(b.Class, fa, fb) {
			continue
		}
		for _, sf := range fields {
			if _, ok := fb.Get(sf.Path); !ok && sf.Mask != interpFrameMask {
				continue
			}
			cur, ok := held.Get(op.Index, sf.Path)
			if !ok {
				v, _ := fa.Get(sf.Path)
				cur = v.W
			}
			bumped := (cur + 1) & sf.Mask
			op.Changes = upsert(b.Class, op.Changes, sf.Path, s2.Value{W: bumped, N: 8})
			next.set(op.Index, sf.Path, bumped)
		}
	}
	if held != nil {
		*held = *next
	}
	return ops, nil
}
