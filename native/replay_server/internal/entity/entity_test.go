package entity_test

import (
	"bytes"
	"io"
	"math/rand/v2"
	"os"
	"slices"
	"testing"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/testdemo"
)

// TestGolden re-encodes every svc_PacketEntities of the replay with this package's encoder,
// decodes the result onto a mirror state, and requires the mirror to hash identically to
// the replay's own state at every tick. It also checks serialized_entities against the
// decoder's field-list sizes.
func TestGolden(t *testing.T) {
	if testing.Short() {
		t.Skip("full replay pass")
	}
	path := testdemo.Path(t)
	f, err := os.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	r, err := demofile.NewReader(f)
	if err != nil {
		t.Fatal(err)
	}
	sg, err := index.ReadSignon(r)
	if err != nil {
		t.Fatal(err)
	}
	pl := index.NewPlayer(sg)
	mirror := entity.NewState(sg.Schema, pl.Baselines)
	var enc entity.Encoder
	var dec entity.Decoder
	// The replay's own field-path ops, counted from the source stream.
	var ops []uint8
	var hist [s2.NumOps]int
	pl.Dec.OpLog = &ops
	touched := map[int32]bool{}
	pl.Touched = func(i int32) { touched[i] = true }
	var frames, full, records, bits, srcBits int
	pl.OnEntities = func(rec *demofile.Record, e *index.Entities) error {
		frames++
		for _, o := range ops {
			hist[o]++
		}
		ops = ops[:0]
		if got := entity.SerializedSizes(pl.Dec.Sizes); !bytes.Equal(got, e.Msg.GetSerializedEntities()) {
			t.Fatalf("tick %d: serialized_entities differs from the field-list sizes", rec.Tick)
		}
		data := enc.Encode(e.Ops, sg.Schema.ClassIDBits)
		bits += len(data) * 8
		srcBits += len(e.Msg.GetEntityData()) * 8
		target := mirror
		if e.Full {
			full++
			target = entity.NewState(sg.Schema, pl.Baselines)
		}
		got, err := dec.Parse(target, data, len(e.Ops))
		if err != nil {
			t.Fatalf("tick %d: re-encoded data: %v", rec.Tick, err)
		}
		if len(got) != len(e.Ops) {
			t.Fatalf("tick %d: %d records, want %d", rec.Tick, len(got), len(e.Ops))
		}
		if e.Full {
			return mirror.ApplyFullFrame(got, nil)
		}
		return mirror.Apply(got, nil)
	}
	for {
		rec, err := r.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatal(err)
		}
		records++
		clear(touched)
		if err := pl.Apply(&rec); err != nil {
			t.Fatal(err)
		}
		for i := range touched {
			a, b := pl.State.Ents[i], mirror.Ents[i]
			if (a == nil) != (b == nil) || a != nil && !sameEntity(a, b) {
				t.Fatalf("tick %d: entity %d differs from the replay", rec.Tick, i)
			}
		}
		if rec.Kind == demofile.FullPacket || rec.Tick%4096 == 0 {
			if pl.State.Hash() != mirror.Hash() {
				t.Fatalf("tick %d: state hash differs", rec.Tick)
			}
		}
	}
	total, used := 0, 0
	for _, n := range hist {
		total += n
		if n > 0 {
			used++
		}
	}
	t.Logf("%d records, %d PacketEntities (%d full), %d field-path ops of %d kinds; re-encoded %d bits, source %d",
		records, frames, full, total, used, bits, srcBits)
	if path == testdemo.Default && frames != 104605 {
		t.Fatalf("%d PacketEntities, want 104605", frames)
	}
}

func sameEntity(a, b *entity.Entity) bool {
	return a.Class == b.Class && a.Serial == b.Serial && a.Extra == b.Extra && a.Active == b.Active &&
		sameFields(a.Fields, b.Fields)
}

// sameFields compares two field trees, ignoring unset trailing slots.
func sameFields(a, b *entity.Fields) bool {
	if a == nil || b == nil {
		return a.Count() == 0 && b.Count() == 0
	}
	for i := range max(len(a.V), len(b.V)) {
		var x, y s2.Value
		if i < len(a.V) {
			x = a.V[i]
		}
		if i < len(b.V) {
			y = b.V[i]
		}
		if !x.Equal(y) {
			return false
		}
	}
	for i := range max(len(a.K), len(b.K)) {
		var x, y *entity.Fields
		if i < len(a.K) {
			x = a.K[i]
		}
		if i < len(b.K) {
			y = b.K[i]
		}
		if !sameFields(x, y) {
			return false
		}
	}
	return true
}

// flatEqual compares two entities' fields, treating an absent value as its type's zero.
func flatEqual(c *s2.Class, a, b entity.Flat, skip func(s2.Path) bool) (s2.Path, bool) {
	zero := func(p s2.Path, v s2.Value) bool {
		l, ok := c.Serializer.Resolve(p)
		return ok && l.Dec != nil && v.Equal(l.Dec.Zero())
	}
	i, j := 0, 0
	for i < len(a) || j < len(b) {
		switch {
		case j == len(b) || i < len(a) && a[i].Path.Less(b[j].Path):
			if !skip(a[i].Path) && !zero(a[i].Path, a[i].Value) {
				return a[i].Path, false
			}
			i++
		case i == len(a) || b[j].Path.Less(a[i].Path):
			if !skip(b[j].Path) && !zero(b[j].Path, b[j].Value) {
				return b[j].Path, false
			}
			j++
		default:
			if !skip(a[i].Path) && !a[i].Value.Equal(b[j].Value) {
				return a[i].Path, false
			}
			i++
			j++
		}
	}
	return s2.Path{}, true
}

// sameState requires got to match want's active, kept entities, with an absent value equal
// to its zero.
func sameState(t *testing.T, got, want *entity.State, keep func(*entity.Entity) bool, skip func(*s2.Class, s2.Path) bool) {
	t.Helper()
	var d entity.Decoder
	var fa, fb entity.Flat
	var err error
	for i := range want.Ents {
		a, b := got.Ents[i], want.Ents[i]
		if a != nil && !a.Active {
			a = nil
		}
		if b != nil && (!b.Active || keep != nil && !keep(b)) {
			b = nil
		}
		if (a == nil) != (b == nil) {
			t.Fatalf("entity %d: present %v, want %v", i, a != nil, b != nil)
		}
		if a == nil {
			continue
		}
		if a.Class != b.Class || a.Serial != b.Serial {
			t.Fatalf("entity %d: %s/%d, want %s/%d", i, a.Class.Name, a.Serial, b.Class.Name, b.Serial)
		}
		if fa, err = entity.Flatten(a, fa, &d); err != nil {
			t.Fatal(err)
		}
		if fb, err = entity.Flatten(b, fb, &d); err != nil {
			t.Fatal(err)
		}
		if p, ok := flatEqual(b.Class, fa, fb, func(p s2.Path) bool { return skip != nil && skip(b.Class, p) }); !ok {
			x, okx := fa.Get(p)
			y, oky := fb.Get(p)
			t.Fatalf("entity %d (%s): %s is %v (%v), want %v (%v)", i, b.Class.Name, b.Class.Serializer.PathName(p), x, okx, y, oky)
		}
	}
}

// apply encodes ops and decodes them onto st, as a client would.
func apply(t *testing.T, st *entity.State, ops []entity.Op, full bool) {
	t.Helper()
	var enc entity.Encoder
	var dec entity.Decoder
	data := enc.Encode(ops, st.Schema.ClassIDBits)
	src := st
	if full {
		src = entity.NewState(st.Schema, st.Baselines)
	}
	got, err := dec.Parse(src, data, len(ops))
	if err != nil {
		t.Fatal(err)
	}
	if full {
		err = st.ApplyFullFrame(got, nil)
	} else {
		err = st.Apply(got, nil)
	}
	if err != nil {
		t.Fatal(err)
	}
}

// TestFullFrame encodes the state at random ticks as a non-delta frame and decodes it.
func TestFullFrame(t *testing.T) {
	ix := testdemo.Index(t)
	rng := rand.New(rand.NewPCG(8, 8))
	for i := 0; i < 12; i++ {
		tick := rng.Uint32N(ix.LastTick + 1)
		tg, err := ix.StateAt(tick)
		if err != nil {
			t.Fatal(err)
		}
		ops, err := tg.State.FullFrame(nil, nil, nil)
		if err != nil {
			t.Fatal(err)
		}
		got := entity.NewState(tg.State.Schema, tg.State.Baselines)
		apply(t, got, ops, true)
		sameState(t, got, tg.State, nil, nil)
	}
}

// TestDiff moves a client between random pairs of ticks with Diff, with and without a
// filter and interpolation snapping.
func TestDiff(t *testing.T) {
	ix := testdemo.Index(t)
	rng := rand.New(rand.NewPCG(9, 9))
	hidden := func(e *entity.Entity) bool { return !ix.Masks.Hidden(e.Class.ID, index.Strip) }
	for i := 0; i < 16; i++ {
		t1, t2 := rng.Uint32N(ix.LastTick+1), rng.Uint32N(ix.LastTick+1)
		a, err := ix.StateAt(t1)
		if err != nil {
			t.Fatal(err)
		}
		b, err := ix.StateAt(t2)
		if err != nil {
			t.Fatal(err)
		}
		opt := entity.DiffOptions{Snap: i%2 == 1}
		if i%4 >= 2 {
			opt.Keep = hidden
		}
		// The client holds a's active entities, filtered alike.
		client := entity.NewState(a.State.Schema, b.State.Baselines)
		ops, err := a.State.FullFrame(opt.Keep, nil, nil)
		if err != nil {
			t.Fatal(err)
		}
		apply(t, client, ops, true)
		ops, next, err := entity.DiffMirror(client, b.State, opt)
		if err != nil {
			t.Fatal(err)
		}
		apply(t, client, ops, false)
		var skip func(*s2.Class, s2.Path) bool
		if opt.Snap {
			skip = func(c *s2.Class, p s2.Path) bool {
				q, ok := entity.InterpFramePath(c)
				return ok && p == q || slices.Contains(entity.NoInterpSerialPaths(c), p)
			}
		}
		sameState(t, client, b.State, opt.Keep, skip)
		sameState(t, client, next, nil, nil)
		t.Logf("%d -> %d: %d ops", t1, t2, len(ops))
	}
}

func TestStructuralWrites(t *testing.T) {
	p := func(c ...uint16) s2.Path {
		var q s2.Path
		for _, x := range c {
			q = q.Append(int(x))
		}
		return q
	}
	v := func(x uint64) s2.Value { return s2.UvarintValue(x) }
	var f entity.Fields
	f.Set(p(3), v(4), s2.RoleLength)
	for i := uint16(0); i < 4; i++ {
		f.Set(p(3, i), v(uint64(10+i)), s2.RoleValue)
	}
	f.Set(p(5), v(1), s2.RolePresence)
	f.Set(p(5, 0), v(7), s2.RoleValue)
	if f.Count() != 7 {
		t.Fatalf("count %d, want 7", f.Count())
	}
	f.Set(p(3), v(2), s2.RoleLength)
	if _, ok := f.Get(p(3, 2)); ok {
		t.Fatal("a shorter length kept element 2")
	}
	if x, ok := f.Get(p(3, 1)); !ok || !x.Equal(v(11)) {
		t.Fatal("a shorter length dropped element 1")
	}
	f.Set(p(5), s2.Value{W: 0, N: 1}, s2.RolePresence)
	if _, ok := f.Get(p(5, 0)); ok {
		t.Fatal("clearing presence kept a child")
	}
	var walked []s2.Path
	f.Walk(func(q s2.Path, _ s2.Value) { walked = append(walked, q) })
	for i := 1; i < len(walked); i++ {
		if !walked[i-1].Less(walked[i]) {
			t.Fatalf("walk out of order: %v before %v", walked[i-1], walked[i])
		}
	}
	g := f.Clone()
	g.Set(p(3, 0), v(99), s2.RoleValue)
	if x, _ := f.Get(p(3, 0)); !x.Equal(v(10)) {
		t.Fatal("Clone shares storage")
	}
}
