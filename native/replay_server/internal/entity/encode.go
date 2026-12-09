package entity

import (
	"encoding/binary"
	"runtime"
	"sync"

	"dolly/replay_server/internal/bitio"
	"dolly/replay_server/internal/s2"
)

// Transform rewrites a value as it is encoded; time rebasing plugs in here.
type Transform func(c *s2.Class, ch *Change) s2.Value

// Encoder writes PacketEntities entity data.
type Encoder struct {
	w     bitio.Writer
	paths []s2.Path
	// Transform, when set, rewrites each value on the way out.
	Transform Transform
	// Sizes holds the bit length of each field list of the last Encode, in record order.
	Sizes []uint32
}

// SerializedSizes encodes field-list bit lengths as PacketEntities.serialized_entities: one
// uvarint per create or update record.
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

// WriteFields writes one field list (paths, then values).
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

// EncodeFields encodes a standalone field list, the form of an instance baseline and of a
// keyframe blob: every value of f in path order.
func EncodeFields(c *s2.Class, f *Fields) []byte {
	var p Packer
	return p.Pack(nil, f)
}

// Packer encodes field trees with reusable scratch storage.
type Packer struct {
	w     bitio.Writer
	paths []s2.Path
	vals  []s2.Value
}

// Pack appends f's canonical encoding to dst.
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

// FieldChanges lists every value of f as changes in path order.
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

// createChanges lists the values a create record needs on top of the class baseline: every
// value the baseline does not already hold.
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

// CreateOp returns a create record that rebuilds e from its class baseline. Values equal to
// the baseline are left out unless resend (if non-nil) selects them: the client holds the
// baseline as sent, so a rebased time must be written even when it matches. pose (if
// non-nil) rebases the pose recipe tick, whose four bytes are then always written.
func (s *State) CreateOp(e *Entity, resend Resend, pose TickShift) (Op, error) {
	var d Decoder
	return s.createOp(e, &d, nil, resend, pose)
}

func (s *State) createOp(e *Entity, d *Decoder, flat Flat, resend Resend, pose TickShift) (Op, error) {
	base, err := s.Baselines.Baseline(e.Class.ID)
	if err != nil {
		return Op{}, err
	}
	if flat == nil {
		if flat, err = Flatten(e, nil, d); err != nil {
			return Op{}, err
		}
	}
	changes := createChangesFlat(e.Class, flat, base, resend)
	if pose != nil {
		changes = RebasePose(e.Class, flat.Get, changes, pose, true)
	}
	return Op{Index: e.Index, Cmd: CmdCreate, Class: e.Class, Serial: e.Serial, Extra: e.Extra,
		Changes: changes}, nil
}

// FullFrame returns the records of a non-delta frame: a create for every entity; see CreateOp.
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

// DiffOptions tune Diff.
type DiffOptions struct {
	// Keep filters entities on both sides; filtered entities are treated as absent.
	Keep func(*Entity) bool
	// Snap marks a discontinuous jump: entities whose transform changes get their
	// interpolation frame and no-interpolation serials bumped so the client snaps instead
	// of sliding.
	Snap bool
	// Resend selects values to write even when both sides hold them: after the time base
	// moves, every value the client holds in the old base.
	Resend Resend
	// Pose (if non-nil) rebases pose recipe ticks: written whenever the recipe changes, and
	// for every entity that has one when PoseForce is set (the client holds them in another
	// time base).
	Pose      TickShift
	PoseForce bool
	// Held, when set, holds the snap counters the client has beyond the replay's values;
	// snaps count from them. Diff only reads it.
	Held *SnapHeld
}

// Resend reports whether a value must be written although it is unchanged.
type Resend func(c *s2.Class, ch *Change) bool

// Diff returns the delta records that turn from into to. A dormant entity (one that left
// the PVS) is absent on the client, which drops it on leave; the server always re-creates it,
// and so does Diff. An entity whose class or serial changed is recreated with a create record
// over the old one, as the server itself does.
func Diff(from, to *State, opt DiffOptions) ([]Op, error) {
	ops, _, err := diff(from, to, opt, false)
	return ops, err
}

// DiffMirror is Diff that also returns the state the client holds after the ops: the target
// with filtered and dormant entities removed and interpolation frames bumped. It shares the
// target's packed entities.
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
	var ops []Op
	for c := range parts {
		if errs[c] != nil {
			return nil, nil, errs[c]
		}
		ops = append(ops, parts[c]...)
	}
	return ops, next, nil
}

func diffRange(from, to, next *State, opt DiffOptions, lo, hi int) ([]Op, error) {
	var ops []Op
	var d Decoder
	var fa, fb Flat
	var err error
	for i := lo; i < hi; i++ {
		a, b := from.Ents[i], to.Ents[i]
		if a != nil && (!a.Active || opt.Keep != nil && !opt.Keep(a)) {
			a = nil
		}
		dormant := false
		if b != nil && (!b.Active || opt.Keep != nil && !opt.Keep(b)) {
			dormant = !b.Active
			b = nil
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
			op, err := to.createOp(b, &d, fb, opt.Resend, opt.Pose)
			if err != nil {
				return nil, err
			}
			ops = append(ops, op)
		default:
			forcePose := opt.Pose != nil && opt.PoseForce && PoseRecipePaths(b.Class) != nil
			if opt.Resend == nil && !forcePose && a.Fields == nil && b.Fields == nil && (a.Ref == b.Ref || string(a.Ref.Bytes()) == string(b.Ref.Bytes())) {
				break
			}
			if fa, err = Flatten(a, fa, &d); err != nil {
				return nil, err
			}
			if fb, err = Flatten(b, fb, &d); err != nil {
				return nil, err
			}
			changes := DiffFlat(b.Class, fa, fb, opt.Resend)
			if opt.Pose != nil {
				changes = RebasePose(b.Class, fb.Get, changes, opt.Pose, opt.PoseForce)
			}
			if opt.Snap {
				var held func(s2.Path) (uint64, bool)
				if opt.Held != nil {
					held = func(p s2.Path) (uint64, bool) { return opt.Held.Get(int32(i), p) }
				}
				var bumped []Change
				if changes, bumped = snapFlat(b.Class, fa, fb, changes, held); len(bumped) > 0 && next != nil {
					keep = b.Clone()
					if err := keep.Load(); err != nil {
						return nil, err
					}
					for _, ch := range bumped {
						keep.Fields.Set(ch.Path, ch.Value, s2.RoleValue)
					}
				}
			}
			if len(changes) > 0 {
				ops = append(ops, Op{Index: int32(i), Cmd: CmdUpdate, Class: b.Class, Changes: changes})
			}
		}
		if next != nil && keep != nil {
			if keep == b {
				keep = b.Clone()
			}
			next.Ents[i] = keep
		}
	}
	return ops, nil
}

// InterpFrameName is the networked teleport counter.
const InterpFrameName = "m_ubInterpolationFrame"

// InterpFramePath finds the class's interpolation frame field.
func InterpFramePath(c *s2.Class) (s2.Path, bool) { return c.PathOf(InterpFrameName) }

var transformNodes = []string{"CBodyComponent.m_skeletonInstance.", "CBodyComponent.m_sceneNode.", "CBodyComponent."}

var transformLeaves = []string{
	"m_vecOrigin.m_cellX", "m_vecOrigin.m_cellY", "m_vecOrigin.m_cellZ",
	"m_vecOrigin.m_vecX", "m_vecOrigin.m_vecY", "m_vecOrigin.m_vecZ", "m_angRotation",
}

var transformCache sync.Map

// TransformPaths returns the paths of a class's networked origin and rotation.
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

// FullFrameFrom is FullFrame for a client that holds from (filtered by keepFrom). With snap,
// an entity that keeps its class and serial but moves gets an interpolation frame and
// no-interpolation serials one past the values the client holds (held where it tracks them,
// else from's), so the client snaps instead of sliding. A non-nil held is then rebuilt to
// track exactly the bumped counters: a full frame leaves every other value on the replay's.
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
