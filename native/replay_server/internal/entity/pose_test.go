package entity_test

import (
	"testing"

	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/s2"
)

// Field indices of the synthetic pawn class.
const (
	fInterp = iota
	fCellX
	fRecipe
	fAnimSerial
	fRootSerial
	fOther
)

type mapBaselines map[int32]*entity.Fields

func (m mapBaselines) Baseline(id int32) (*entity.Fields, error) { return m[id], nil }

// pawnClass builds a class with an interpolation frame, an origin cell, an AG2 dynamic pose
// recipe, both no-interpolation serials and an unrelated value.
func pawnClass() (*s2.Schema, *s2.Class) {
	fixed8 := &s2.Decoder{Kind: s2.DFixed8}
	uv := &s2.Decoder{Kind: s2.DUvarint32}
	ser := &s2.Serializer{Name: "Pawn", Fields: []*s2.Field{
		{Name: "m_ubInterpolationFrame", Model: s2.ModelSimple, Dec: fixed8},
		{Name: "m_cellX", SendNode: "CBodyComponent.m_vecOrigin", Model: s2.ModelSimple, Dec: uv},
		{Name: "m_SerializePoseRecipeAG2Dynamic", SendNode: "CBodyComponent.m_animationController", Model: s2.ModelVariableArray, Base: uv, Child: fixed8},
		{Name: "m_nAnimStateNoInterpSerialNumber", SendNode: "CBodyComponent.m_skeletonInstance.m_modelState", Model: s2.ModelSimple, Dec: fixed8},
		{Name: "m_nRootBoneOffsetResetSerialNumber", SendNode: "CBodyComponent.m_skeletonInstance.m_modelState", Model: s2.ModelSimple, Dec: fixed8},
		{Name: "m_iHealth", Model: s2.ModelSimple, Dec: uv},
	}}
	schema := s2.NewSchema()
	schema.ClassIDBits = 4
	c := &s2.Class{ID: 1, Name: "Pawn", Serializer: ser}
	schema.Classes[1] = c
	return schema, c
}

func path(c ...int) s2.Path {
	var p s2.Path
	for _, x := range c {
		p = p.Append(x)
	}
	return p
}

func u8(x uint32) s2.Value { return s2.Value{W: uint64(x & 0xff), N: 8} }

// setRecipe writes a recipe of n bytes whose first four hold tick.
func setRecipe(f *entity.Fields, tick uint32, n int) {
	f.Set(path(fRecipe), s2.UvarintValue(uint64(n)), s2.RoleLength)
	for i := 0; i < n; i++ {
		v := uint32(0x40 + i)
		if i < 4 {
			v = tick >> (8 * i)
		}
		f.Set(path(fRecipe, i), u8(v), s2.RoleValue)
	}
}

func pawnFields(tick uint32, cell uint64) *entity.Fields {
	f := &entity.Fields{}
	f.Set(path(fInterp), u8(1), s2.RoleValue)
	f.Set(path(fCellX), s2.UvarintValue(cell), s2.RoleValue)
	setRecipe(f, tick, 8)
	f.Set(path(fAnimSerial), u8(255), s2.RoleValue)
	f.Set(path(fRootSerial), u8(7), s2.RoleValue)
	f.Set(path(fOther), s2.UvarintValue(100), s2.RoleValue)
	return f
}

func recipeTick(t *testing.T, c *s2.Class, f *entity.Fields) uint32 {
	t.Helper()
	u, ok := entity.PoseTick(entity.PoseRecipePaths(c), entity.FieldsGetter(f))
	if !ok {
		t.Fatal("no recipe tick")
	}
	return u
}

func shiftBy(n int64) entity.TickShift {
	return func(u uint64) uint64 { return uint64(int64(u) + n) }
}

// roundTrip encodes ops and applies them to client, as the game would.
func roundTrip(t *testing.T, client *entity.State, ops []entity.Op) {
	t.Helper()
	for i := 1; i < len(ops); i++ {
		if ops[i].Index <= ops[i-1].Index {
			t.Fatal("ops out of order")
		}
	}
	for _, op := range ops {
		for j := 1; j < len(op.Changes); j++ {
			if !op.Changes[j-1].Path.Less(op.Changes[j].Path) {
				t.Fatalf("changes out of order: %v before %v", op.Changes[j-1].Path, op.Changes[j].Path)
			}
		}
	}
	apply(t, client, ops, false)
}

func TestPoseRecipePaths(t *testing.T) {
	_, c := pawnClass()
	pp := entity.PoseRecipePaths(c)
	if pp == nil {
		t.Fatal("recipe not found")
	}
	if pp.Length != path(fRecipe) || pp.Elem[3] != path(fRecipe, 3) {
		t.Fatalf("paths %v %v", pp.Length, pp.Elem)
	}
	if got := entity.NoInterpSerialPaths(c); len(got) != 2 || got[0] != path(fAnimSerial) || got[1] != path(fRootSerial) {
		t.Fatalf("serial paths %v", got)
	}
	if entity.PoseRecipePaths(&s2.Class{Name: "Empty", Serializer: &s2.Serializer{}}) != nil {
		t.Fatal("found a recipe in an empty class")
	}
}

// TestPoseDeltaCarry: the source changes only byte 0, but the shifted tick carries into
// byte 1. All four bytes must be written from the updated entity.
func TestPoseDeltaCarry(t *testing.T) {
	schema, c := pawnClass()
	const shift = 1
	src := pawnFields(0x000100fe, 5)
	client := entity.NewState(schema, mapBaselines{})
	cf := pawnFields(0x000100fe+shift, 5)
	client.Ents[3] = &entity.Entity{Index: 3, Class: c, Active: true, Fields: cf}

	// One tick later the source writes byte 0 only: 0xfe -> 0xff.
	delta := []entity.Change{{Path: path(fRecipe, 0), Value: u8(0xff), Role: s2.RoleValue}}
	for _, ch := range delta {
		src.Set(ch.Path, ch.Value, ch.Role)
	}
	out := entity.RebasePose(c, entity.FieldsGetter(src), delta, shiftBy(shift), false)
	if len(out) != 4 {
		t.Fatalf("%d changes, want the four tick bytes", len(out))
	}
	if delta[0].Value.W != 0xff {
		t.Fatal("RebasePose modified its input")
	}
	roundTrip(t, client, []entity.Op{{Index: 3, Cmd: entity.CmdUpdate, Class: c, Changes: out}})
	if got, want := recipeTick(t, c, client.Ents[3].Fields), uint32(0x000100ff+shift); got != want {
		t.Fatalf("client tick %#x, want %#x", got, want)
	}
	if got := recipeTick(t, c, src); got != 0x000100ff {
		t.Fatalf("source state changed to %#x", got)
	}
}

// TestPoseDeltaWrap: a source wrap 0xff -> 0x00 in byte 0 with a carry into byte 1.
func TestPoseDeltaWrap(t *testing.T) {
	schema, c := pawnClass()
	const shift = 147470
	src := pawnFields(0x0000a2ff, 5)
	client := entity.NewState(schema, mapBaselines{})
	client.Ents[3] = &entity.Entity{Index: 3, Class: c, Active: true, Fields: pawnFields(0x0000a2ff+shift, 5)}
	delta := []entity.Change{
		{Path: path(fRecipe, 0), Value: u8(0x00), Role: s2.RoleValue},
		{Path: path(fRecipe, 1), Value: u8(0xa3), Role: s2.RoleValue},
		{Path: path(fOther), Value: s2.UvarintValue(90), Role: s2.RoleValue},
	}
	for _, ch := range delta {
		src.Set(ch.Path, ch.Value, ch.Role)
	}
	out := entity.RebasePose(c, entity.FieldsGetter(src), delta, shiftBy(shift), false)
	roundTrip(t, client, []entity.Op{{Index: 3, Cmd: entity.CmdUpdate, Class: c, Changes: out}})
	if got, want := recipeTick(t, c, client.Ents[3].Fields), uint32(0x0000a300+shift); got != want {
		t.Fatalf("client tick %#x, want %#x", got, want)
	}
	if v, _ := client.Ents[3].Fields.Get(path(fOther)); !v.Equal(s2.UvarintValue(90)) {
		t.Fatal("unrelated change lost")
	}
}

func TestPoseUntouched(t *testing.T) {
	_, c := pawnClass()
	src := pawnFields(5000, 5)
	delta := []entity.Change{{Path: path(fOther), Value: s2.UvarintValue(1), Role: s2.RoleValue}}
	if out := entity.RebasePose(c, entity.FieldsGetter(src), delta, shiftBy(10), false); len(out) != 1 {
		t.Fatalf("an unrelated delta gained %d writes", len(out)-1)
	}
	// A byte past the tick does not touch it.
	delta = []entity.Change{{Path: path(fRecipe, 5), Value: u8(1), Role: s2.RoleValue}}
	if out := entity.RebasePose(c, entity.FieldsGetter(src), delta, shiftBy(10), false); len(out) != 1 {
		t.Fatal("a recipe byte past the tick rewrote the tick")
	}
}

// TestPoseLengthGrow: a recipe that grows from empty gets its tick shifted.
func TestPoseLengthGrow(t *testing.T) {
	_, c := pawnClass()
	src := &entity.Fields{}
	setRecipe(src, 0, 0)
	setRecipe(src, 1234, 6)
	var delta []entity.Change
	src.Walk(func(p s2.Path, v s2.Value) {
		role := s2.RoleValue
		if p == path(fRecipe) {
			role = s2.RoleLength
		}
		delta = append(delta, entity.Change{Path: p, Value: v, Role: role})
	})
	out := entity.RebasePose(c, entity.FieldsGetter(src), delta, shiftBy(100), false)
	f := &entity.Fields{}
	for _, ch := range out {
		f.Set(ch.Path, ch.Value, ch.Role)
	}
	if got := recipeTick(t, c, f); got != 1334 {
		t.Fatalf("tick %d, want 1334", got)
	}
	// Shorter than four bytes: nothing to rebase.
	short := &entity.Fields{}
	setRecipe(short, 0, 3)
	delta = []entity.Change{{Path: path(fRecipe), Value: s2.UvarintValue(3), Role: s2.RoleLength}}
	if out := entity.RebasePose(c, entity.FieldsGetter(short), delta, shiftBy(100), true); len(out) != 1 {
		t.Fatal("a three-byte recipe was rewritten")
	}
}

// TestPoseSentinels: zero and top-bit ticks keep their value, written raw when forced so a
// client holding a shifted tick returns to the sentinel.
func TestPoseSentinels(t *testing.T) {
	_, c := pawnClass()
	for _, tick := range []uint32{0, 1 << 31, 0xffffffff} {
		src := pawnFields(tick, 5)
		out := entity.RebasePose(c, entity.FieldsGetter(src), nil, shiftBy(100), true)
		f := pawnFields(777, 5)
		for _, ch := range out {
			f.Set(ch.Path, ch.Value, ch.Role)
		}
		if got := recipeTick(t, c, f); got != tick {
			t.Fatalf("sentinel %#x became %#x", tick, got)
		}
		if got := entity.ShiftPoseTick(tick, shiftBy(100)); got != tick {
			t.Fatalf("ShiftPoseTick(%#x) = %#x", tick, got)
		}
	}
}

// TestPoseCreateFromBaseline: the baseline holds the same unshifted tick, so a plain create
// would leave the tick out; the client must still get it shifted.
func TestPoseCreateFromBaseline(t *testing.T) {
	schema, c := pawnClass()
	base := pawnFields(9000, 5)
	bl := mapBaselines{1: base}
	st := entity.NewState(schema, bl)
	st.Ents[2] = &entity.Entity{Index: 2, Class: c, Serial: 3, Active: true, Fields: base.Clone()}

	plain, err := st.CreateOp(st.Ents[2], nil, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(plain.Changes) != 0 {
		t.Fatalf("plain create wrote %d values", len(plain.Changes))
	}
	ops, err := st.FullFrame(nil, nil, shiftBy(500))
	if err != nil {
		t.Fatal(err)
	}
	if len(ops) != 1 || len(ops[0].Changes) != 4 {
		t.Fatalf("full frame: %+v", ops)
	}
	client := entity.NewState(schema, bl)
	apply(t, client, ops, true)
	if got := recipeTick(t, c, client.Ents[2].Fields); got != 9500 {
		t.Fatalf("created tick %d, want 9500", got)
	}
}

// TestPoseDiffShiftMoved: with no source change, a moved shift still rewrites every recipe
// tick; with the shift unchanged nothing is sent.
func TestPoseDiffShiftMoved(t *testing.T) {
	schema, c := pawnClass()
	bl := mapBaselines{}
	from := entity.NewState(schema, bl)
	from.Ents[4] = &entity.Entity{Index: 4, Class: c, Active: true, Fields: pawnFields(0x1234ff, 5)}
	to := from.Clone()

	ops, err := entity.Diff(from, to, entity.DiffOptions{Pose: shiftBy(64)})
	if err != nil {
		t.Fatal(err)
	}
	if len(ops) != 0 {
		t.Fatalf("unchanged shift sent %d ops", len(ops))
	}
	client := entity.NewState(schema, bl)
	client.Ents[4] = &entity.Entity{Index: 4, Class: c, Active: true, Fields: pawnFields(0x1234ff+10, 5)}
	ops, err = entity.Diff(from, to, entity.DiffOptions{Pose: shiftBy(64), PoseForce: true})
	if err != nil {
		t.Fatal(err)
	}
	if len(ops) != 1 || len(ops[0].Changes) != 4 {
		t.Fatalf("moved shift: %+v", ops)
	}
	roundTrip(t, client, ops)
	if got := recipeTick(t, c, client.Ents[4].Fields); got != 0x1234ff+64 {
		t.Fatalf("client tick %#x", got)
	}
	// A source change in byte 2 alone under an unchanged shift rewrites all four bytes.
	to.Ents[4].Fields.Set(path(fRecipe, 2), u8(0x13), s2.RoleValue)
	ops, err = entity.Diff(from, to, entity.DiffOptions{Pose: shiftBy(64)})
	if err != nil {
		t.Fatal(err)
	}
	roundTrip(t, client, ops)
	if got := recipeTick(t, c, client.Ents[4].Fields); got != 0x1334ff+64 {
		t.Fatalf("client tick %#x after a byte 2 change", got)
	}
}

// TestSnapSerials: a snapped jump bumps the interpolation frame (mod 4) and both
// no-interpolation serials (mod 256) of a moved entity, in Diff, DiffMirror and
// FullFrameFrom.
func TestSnapSerials(t *testing.T) {
	schema, c := pawnClass()
	bl := mapBaselines{}
	from := entity.NewState(schema, bl)
	from.Ents[6] = &entity.Entity{Index: 6, Class: c, Serial: 1, Active: true, Fields: pawnFields(100, 5)}
	from.Ents[6].Fields.Set(path(fInterp), u8(3), s2.RoleValue)
	to := from.Clone()
	to.Ents[6].Fields.Set(path(fCellX), s2.UvarintValue(9), s2.RoleValue)
	want := map[s2.Path]uint64{path(fInterp): 0, path(fAnimSerial): 0, path(fRootSerial): 8}
	check := func(name string, changes []entity.Change) {
		t.Helper()
		got := map[s2.Path]uint64{}
		for _, ch := range changes {
			if _, ok := want[ch.Path]; ok {
				got[ch.Path] = ch.Value.W
			}
		}
		for p, w := range want {
			if v, ok := got[p]; !ok || v != w {
				t.Fatalf("%s: %v = %v (%v), want %d", name, p, v, ok, w)
			}
		}
	}

	ops, next, err := entity.DiffMirror(from, to, entity.DiffOptions{Snap: true})
	if err != nil {
		t.Fatal(err)
	}
	if len(ops) != 1 {
		t.Fatalf("%d ops", len(ops))
	}
	check("diff", ops[0].Changes)
	for p, w := range want {
		if v, _ := next.Ents[6].Fields.Get(p); v.W != w {
			t.Fatalf("mirror %v = %d, want %d", p, v.W, w)
		}
	}
	if v, _ := to.Ents[6].Fields.Get(path(fAnimSerial)); v.W != 255 {
		t.Fatal("DiffMirror modified the target")
	}

	ops, err = to.FullFrameFrom(from, nil, nil, nil, nil, true, nil)
	if err != nil {
		t.Fatal(err)
	}
	check("full", ops[0].Changes)

	// Without movement nothing is bumped.
	ops, err = entity.Diff(from, from.Clone(), entity.DiffOptions{Snap: true})
	if err != nil {
		t.Fatal(err)
	}
	if len(ops) != 0 {
		t.Fatalf("still entity snapped: %+v", ops)
	}
	// A serial the jump itself changes is sent as is.
	to.Ents[6].Fields.Set(path(fRootSerial), u8(40), s2.RoleValue)
	ops, err = entity.Diff(from, to, entity.DiffOptions{Snap: true})
	if err != nil {
		t.Fatal(err)
	}
	want[path(fRootSerial)] = 40
	check("changed serial", ops[0].Changes)
}

// TestSnapHeldConsecutive: two snapped jumps back and forth between the same two states
// count from what the client holds, so every counter moves on each jump (cur+1, then cur+2)
// although the replay's values never change. Diff and FullFrameFrom agree.
func TestSnapHeldConsecutive(t *testing.T) {
	schema, c := pawnClass()
	bl := mapBaselines{}
	a := entity.NewState(schema, bl)
	a.Ents[6] = &entity.Entity{Index: 6, Class: c, Serial: 1, Active: true, Fields: pawnFields(100, 5)}
	a.Ents[6].Fields.Set(path(fInterp), u8(3), s2.RoleValue)
	b := a.Clone()
	b.Ents[6].Fields.Set(path(fCellX), s2.UvarintValue(9), s2.RoleValue)
	paths := []s2.Path{path(fInterp), path(fAnimSerial), path(fRootSerial)}
	masks := []uint64{3, 0xff, 0xff}
	start := map[s2.Path]uint64{path(fInterp): 3, path(fAnimSerial): 255, path(fRootSerial): 7}
	values := func(name string, ops []entity.Op) map[s2.Path]uint64 {
		t.Helper()
		if len(ops) != 1 {
			t.Fatalf("%s: %d ops", name, len(ops))
		}
		got := map[s2.Path]uint64{}
		for _, ch := range ops[0].Changes {
			for _, p := range paths {
				if ch.Path == p {
					got[p] = ch.Value.W
				}
			}
		}
		if len(got) != len(paths) {
			t.Fatalf("%s: counters %v", name, got)
		}
		return got
	}
	want := func(name string, got map[s2.Path]uint64, step uint64) {
		t.Helper()
		for i, p := range paths {
			if w := (start[p] + step) & masks[i]; got[p] != w {
				t.Fatalf("%s: %v = %d, want %d", name, p, got[p], w)
			}
		}
	}

	held := &entity.SnapHeld{}
	ops, err := entity.Diff(a, b, entity.DiffOptions{Snap: true, Held: held})
	if err != nil {
		t.Fatal(err)
	}
	first := values("first", ops)
	want("first", first, 1)
	held.Observe(ops, true)
	saved := held.Clone()
	ops, err = entity.Diff(b, a, entity.DiffOptions{Snap: true, Held: held})
	if err != nil {
		t.Fatal(err)
	}
	second := values("second", ops)
	want("second", second, 2)
	for _, p := range paths {
		if first[p] == second[p] {
			t.Fatalf("%v repeated %d", p, first[p])
		}
	}
	held.Observe(ops, true)
	// Without the tracker the second jump would repeat the first values.
	ops, _ = entity.Diff(b, a, entity.DiffOptions{Snap: true})
	want("untracked", values("untracked", ops), 1)
	// A clone keeps the values held when it was taken.
	if v, ok := saved.Get(6, path(fAnimSerial)); !ok || v != 0 {
		t.Fatalf("clone holds %d %v", v, ok)
	}

	// The same through full frames; the tracker is rebuilt to the bumped counters.
	full := &entity.SnapHeld{}
	ops, err = b.FullFrameFrom(a, nil, nil, nil, nil, true, full)
	if err != nil {
		t.Fatal(err)
	}
	want("full first", values("full first", ops), 1)
	ops, err = a.FullFrameFrom(b, nil, nil, nil, nil, true, full)
	if err != nil {
		t.Fatal(err)
	}
	want("full second", values("full second", ops), 2)
	if full.Len() != 1 {
		t.Fatalf("full tracker holds %d entities", full.Len())
	}
	// A full frame without snapping puts the client back on the replay's values.
	if _, err = b.FullFrameFrom(a, nil, nil, nil, nil, false, full); err != nil || full.Len() != 0 {
		t.Fatalf("unsnapped full frame left %d tracked (%v)", full.Len(), err)
	}

	// The replay's own writes and recreations forget held values.
	tick := []entity.Op{{Index: 6, Cmd: entity.CmdUpdate, Class: c, Changes: []entity.Change{{Path: path(fAnimSerial), Value: u8(17)}}}}
	held.Observe(tick, false)
	if _, ok := held.Get(6, path(fAnimSerial)); ok {
		t.Fatal("replay write kept the held serial")
	}
	if v, ok := held.Get(6, path(fRootSerial)); !ok || v != 9 {
		t.Fatalf("untouched counter %d %v", v, ok)
	}
	held.Observe([]entity.Op{{Index: 6, Cmd: entity.CmdCreate, Class: c}}, false)
	if held.Len() != 0 {
		t.Fatal("recreated entity kept held counters")
	}

	// A jump whose own change lands on the held value is bumped past it.
	held = &entity.SnapHeld{}
	held.Observe([]entity.Op{{Index: 6, Cmd: entity.CmdUpdate, Class: c, Changes: []entity.Change{{Path: path(fRootSerial), Value: u8(40)}}}}, true)
	c2 := b.Clone()
	c2.Ents[6].Fields.Set(path(fRootSerial), u8(40), s2.RoleValue)
	ops, err = entity.Diff(a, c2, entity.DiffOptions{Snap: true, Held: held})
	if err != nil {
		t.Fatal(err)
	}
	if got := values("onto held", ops); got[path(fRootSerial)] != 41 {
		t.Fatalf("root serial %d, want 41", got[path(fRootSerial)])
	}
}
