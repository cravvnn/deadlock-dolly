package rebase_test

import (
	"math"
	"math/rand/v2"
	"testing"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/rebase"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/testdemo"
)

const interval = 1.0 / 64

func shift(ticks int32) rebase.Shift { return rebase.Shift{Ticks: ticks, Interval: interval} }

// closeTime reports whether a time came back from a shift and its inverse: exactly, or within
// the float32 rounding of the larger magnitude it passed through.
func closeTime(got, want, via float32) bool {
	if got == want {
		return true
	}
	ulp := math.Nextafter32(max(want, via), float32(math.Inf(1))) - max(want, via)
	return math.Abs(float64(got-want)) <= float64(ulp)
}

func TestShiftInverse(t *testing.T) {
	rng := rand.New(rand.NewPCG(10, 10))
	for i := 0; i < 20000; i++ {
		d := int32(rng.IntN(400000)) - 200000
		fwd, back := shift(d), shift(-d)

		tick := uint64(1 + rng.IntN(1<<20))
		if int64(tick)+int64(d) > 0 {
			if x := fwd.Tick(tick); back.Tick(x) != tick {
				t.Fatalf("tick %d by %d: back to %d", tick, d, back.Tick(x))
			}
		}
		st := int32(1 + rng.IntN(1<<20))
		if int64(st)+int64(d) > 0 && int64(st)+int64(d) <= math.MaxInt32 {
			if x := fwd.SignedTick(st); back.SignedTick(x) != st {
				t.Fatalf("signed tick %d by %d: back to %d", st, d, back.SignedTick(x))
			}
		}
		aligned := float32(rng.IntN(1<<20)+1) * interval // a tick-aligned time is exact
		if float64(aligned)+fwd.Seconds() > 0 {
			if x := fwd.Time(aligned); back.Time(x) != aligned {
				t.Fatalf("time %v by %d: back to %v", aligned, d, back.Time(x))
			}
		}
		f := rng.Float32() * 5000
		if f > 0 && float64(f)+fwd.Seconds() > 0 {
			if x := fwd.Time(f); !closeTime(back.Time(x), f, x) {
				t.Fatalf("time %v by %d: back to %v", f, d, back.Time(x))
			}
		}
	}
	// Sentinels stay.
	s := shift(1000)
	for _, f := range []float32{0, -1, float32(math.Inf(1)), math.MaxFloat32, 1e8} {
		if s.Time(f) != f {
			t.Fatalf("sentinel time %v moved to %v", f, s.Time(f))
		}
	}
	for _, v := range []uint64{0, 0xffffffff, 1 << 31} {
		if s.Tick(v) != v {
			t.Fatalf("sentinel tick %#x moved", v)
		}
	}
	if s.SignedTick(-1) != -1 || s.SignedTick(0) != 0 {
		t.Fatal("signed tick sentinel moved")
	}
	// A negative shift below zero clamps to a small positive past value (never unshifted into the future).
	if got := shift(-100).Tick(50); got != 1 {
		t.Fatalf("clamped tick = %d, want 1", got)
	}
	if got := shift(-100).SignedTick(50); got != 1 {
		t.Fatalf("clamped signed tick = %d, want 1", got)
	}
	if got := shift(-6400).Time(10); got != float32(interval) {
		t.Fatalf("clamped time = %v, want %v", got, float32(interval))
	}
}

// TestSchemaKinds checks the classification against the replay's schema: durations never
// move, every typed time and tick is covered, and simtime is a tick.
func TestSchemaKinds(t *testing.T) {
	sg := testdemo.Signon(t)
	tb := rebase.Bind(sg.Schema)
	durations := map[string]bool{}
	for _, n := range rebase.Durations {
		durations[n] = true
	}
	counts := map[rebase.Kind]int{}
	for _, f := range sg.Schema.Fields {
		k := tb.Kind(f)
		counts[k]++
		switch {
		case durations[f.Name] && k != rebase.None:
			t.Errorf("duration %s rebases as %d", f.Name, k)
		case f.Name == "m_flSimulationTime" || f.Name == "m_flAnimTime":
			if k != rebase.SimTime {
				t.Errorf("%s rebases as %d, want simtime", f.Name, k)
			}
		case f.Name == "m_nTickBase" && k != rebase.Tick:
			t.Errorf("m_nTickBase rebases as %d", k)
		}
	}
	t.Logf("rebased fields: %d time, %d tick, %d signed tick, %d simtime", counts[rebase.Time], counts[rebase.Tick], counts[rebase.SignedTick], counts[rebase.SimTime])
	if counts[rebase.Time] == 0 || counts[rebase.SimTime] == 0 || counts[rebase.Tick]+counts[rebase.SignedTick] == 0 {
		t.Fatal("missing rebase kinds")
	}
}

// TestKindOfTypedScaleNames checks that a typed game time whose name contains "Scale" is
// still a time, while untyped scale names never move.
func TestKindOfTypedScaleNames(t *testing.T) {
	f32 := &s2.Decoder{Kind: s2.DFloat32}
	cases := []struct {
		field s2.Field
		want  rebase.Kind
	}{
		{s2.Field{Name: "m_flLatchedTimeScaleFracChangeTime", Dec: f32, Time: s2.TimeGameTime}, rebase.Time},
		{s2.Field{Name: "m_flShotTimeScaleEndTime", Dec: f32, Time: s2.TimeGameTime}, rebase.Time},
		{s2.Field{Name: "m_flTimeScale", Dec: f32}, rebase.None},
		{s2.Field{Name: "m_flGlowStartTime", Dec: f32}, rebase.Time},
		{s2.Field{Name: "m_flLifeTime", Dec: f32, Time: s2.TimeGameTime}, rebase.None},
	}
	for _, c := range cases {
		if got := rebase.KindOf(&c.field); got != c.want {
			t.Errorf("%s: kind %d, want %d", c.field.Name, got, c.want)
		}
	}
	// The replay's schema carries both typed fields; neither may be left unshifted.
	sg := testdemo.Signon(t)
	tb := rebase.Bind(sg.Schema)
	found := map[string]bool{}
	for _, f := range sg.Schema.Fields {
		switch f.Name {
		case "m_flLatchedTimeScaleFracChangeTime", "m_flShotTimeScaleEndTime":
			found[f.Name] = true
			if f.Time == s2.TimeGameTime && tb.Kind(f) != rebase.Time {
				t.Errorf("schema field %s rebases as %d, want time", f.Name, tb.Kind(f))
			}
		}
	}
	t.Logf("typed scale-named times in schema: %v", found)
}

// TestStateInverse shifts every value of a real state forward and back.
func TestStateInverse(t *testing.T) {
	ix := testdemo.Index(t)
	tb := rebase.Bind(ix.Signon.Schema)
	tg, err := ix.StateAt(60000)
	if err != nil {
		t.Fatal(err)
	}
	fwd, back := tb.Transform(shift(-37123)), tb.Transform(shift(37123))
	var d entity.Decoder
	var fl entity.Flat
	moved, exact, rounded := 0, 0, 0
	for _, e := range tg.State.Ents {
		if e == nil {
			continue
		}
		if fl, err = entity.Flatten(e, fl, &d); err != nil {
			t.Fatal(err)
		}
		for _, kv := range fl {
			l, _ := e.Class.Serializer.Resolve(kv.Path)
			ch := entity.Change{Path: kv.Path, Value: kv.Value, Role: l.Role, Leaf: l.Field}
			x := fwd(e.Class, &ch)
			k := tb.Kind(l.Field)
			if k == rebase.None || l.Role != s2.RoleValue {
				if !x.Equal(kv.Value) {
					t.Fatalf("%s %s is not rebased yet changed", e.Class.Name, e.Class.Serializer.PathName(kv.Path))
				}
				continue
			}
			if x.Equal(kv.Value) {
				continue // a sentinel
			}
			// Skip values that clamped to the past floor under the negative shift.
			if k == rebase.Time && x.Float32() == float32(interval) && float64(kv.Value.Float32())+shift(-37123).Seconds() <= 0 {
				continue
			}
			if (k == rebase.Tick || k == rebase.SimTime) && func() bool {
				u, ok := kv.Value.Uvarint()
				return ok && int64(u)-37123 <= 0
			}() {
				continue
			}
			if k == rebase.SignedTick && func() bool {
				u, ok := kv.Value.Uvarint()
				if !ok {
					return false
				}
				v := int32(uint32(u)>>1) ^ -int32(uint32(u)&1)
				return int64(v)-37123 <= 0
			}() {
				continue
			}
			moved++
			ch.Value = x
			y := back(e.Class, &ch)
			switch {
			case y.Equal(kv.Value):
				exact++
			case k == rebase.Time && closeTime(y.Float32(), kv.Value.Float32(), x.Float32()):
				rounded++
			default:
				t.Fatalf("%s %s: %v -> %v -> %v", e.Class.Name, e.Class.Serializer.PathName(kv.Path), kv.Value, x, y)
			}
		}
	}
	t.Logf("%d values moved: %d back exactly, %d within float32 rounding", moved, exact, rounded)
	if moved == 0 {
		t.Fatal("nothing rebased")
	}
}

func TestMessages(t *testing.T) {
	s := shift(640) // 10 s
	tick := &protocol.CNETMsg_Tick{Tick: ptr(uint32(5000)), HostComputationtime: ptr(uint32(77))}
	b, _ := tick.MarshalVT()
	b, err := s.Message(4, b)
	if err != nil {
		t.Fatal(err)
	}
	got := &protocol.CNETMsg_Tick{}
	if err := got.UnmarshalVT(b); err != nil {
		t.Fatal(err)
	}
	if got.GetTick() != 5640 || got.GetHostComputationtime() != 77 {
		t.Fatalf("net_Tick: %v", got)
	}

	snd := &protocol.CMsgSosStartSoundEvent{SoundeventGuid: ptr(int32(9)), PackedParams: []byte{1, 2, 3}, StartTime: ptr(float32(100.5))}
	b, _ = snd.MarshalVT()
	b, err = s.Message(int32(protocol.EBaseGameEvents_GE_SosStartSoundEvent), b)
	if err != nil {
		t.Fatal(err)
	}
	gs := &protocol.CMsgSosStartSoundEvent{}
	if err := gs.UnmarshalVT(b); err != nil {
		t.Fatal(err)
	}
	if gs.GetStartTime() != 110.5 || gs.GetSoundeventGuid() != 9 || string(gs.PackedParams) != "\x01\x02\x03" {
		t.Fatalf("sound event: %v", gs)
	}

	st := &protocol.CCitadelUserMsg_StaminaConsumed{EntindexTarget: ptr(int32(3)), StaminaBefore: ptr(float32(2)), Gametime: ptr(float32(300))}
	b, _ = st.MarshalVT()
	b, err = s.Message(int32(protocol.CitadelUserMessageIds_k_EUserMsg_StaminaConsumed), b)
	if err != nil {
		t.Fatal(err)
	}
	gst := &protocol.CCitadelUserMsg_StaminaConsumed{}
	if err := gst.UnmarshalVT(b); err != nil {
		t.Fatal(err)
	}
	if gst.GetGametime() != 310 || gst.GetStaminaBefore() != 2 {
		t.Fatalf("stamina: %v", gst)
	}

	// Kinds without times pass through untouched.
	in := []byte{0x08, 0x96, 0x01}
	if out, _ := s.Message(9999, in); &out[0] != &in[0] {
		t.Fatal("a message without a rule was copied")
	}
}

// TestModifierEntry rebases last_applied_time and leaves duration and the rest alone.
func TestModifierEntry(t *testing.T) {
	m := &protocol.CModifierTableEntry{
		SerialNumber: ptr(uint32(42)), StackCount: ptr(int32(3)),
		LastAppliedTime: ptr(float32(812.25)), Duration: ptr(float32(4.5)), Caster: ptr(uint32(1234)),
	}
	in, _ := m.MarshalVT()
	for _, d := range []int32{6400, -6400, 37} {
		out, err := shift(d).ModifierEntry(in)
		if err != nil {
			t.Fatal(err)
		}
		got := &protocol.CModifierTableEntry{}
		if err := got.UnmarshalVT(out); err != nil {
			t.Fatal(err)
		}
		want := float32(812.25 + float64(d)*interval)
		if got.GetLastAppliedTime() != want || got.GetDuration() != 4.5 || got.GetSerialNumber() != 42 ||
			got.GetStackCount() != 3 || got.GetCaster() != 1234 {
			t.Fatalf("shift %d: %v", d, got)
		}
		back, err := shift(-d).ModifierEntry(out)
		if err != nil {
			t.Fatal(err)
		}
		if string(back) != string(in) {
			t.Fatalf("shift %d: not undone", d)
		}
	}
}

func ptr[T any](v T) *T { return &v }
