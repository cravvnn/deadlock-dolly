package particles_test

import (
	"math/rand/v2"
	"slices"
	"testing"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/particles"
	"dolly/replay_server/internal/testdemo"
)

func TestKind(t *testing.T) {
	if particles.Kind != 145 {
		t.Fatalf("UM_ParticleManager is %d, want 145", particles.Kind)
	}
}

func create(idx uint32, name uint64, ent uint32) []byte {
	typ := protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_CREATE
	b, _ := (&protocol.CUserMsg_ParticleManager{Type: &typ, Index: &idx,
		CreateParticle: &protocol.CUserMsg_ParticleManager_CreateParticle{ParticleNameIndex: &name, EntityHandle: &ent}}).MarshalVT()
	return b
}

func transform(idx uint32, cp int32, x float32) []byte {
	typ := protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_UPDATE_TRANSFORM
	b, _ := (&protocol.CUserMsg_ParticleManager{Type: &typ, Index: &idx,
		UpdateParticleTransform: &protocol.CUserMsg_ParticleManager_UpdateParticleTransform{
			ControlPoint: &cp, Position: &protocol.CMsgVector{X: &x}}}).MarshalVT()
	return b
}

func decode(t *testing.T, b []byte) *protocol.CUserMsg_ParticleManager {
	t.Helper()
	m := &protocol.CUserMsg_ParticleManager{}
	if err := m.UnmarshalVT(b); err != nil {
		t.Fatal(err)
	}
	return m
}

// TestPlanSeek builds a small history and checks teardown, re-emission order, the latest
// control-point state and SKIP_TO_TIME.
func TestPlanSeek(t *testing.T) {
	b := particles.NewBuilder()
	add := func(tick uint32, msg []byte) {
		if err := b.Add(tick, msg, false); err != nil {
			t.Fatal(err)
		}
	}
	add(10, create(1, 111, 7)) // controlled
	add(12, transform(1, 0, 1))
	add(14, transform(1, 0, 2)) // supersedes the first
	add(15, transform(1, 3, 9))
	add(20, create(2, 222, 0xffffff)) // fire and forget, released at 30
	add(30, particles.ReleaseMsg(2))
	add(25, create(3, 333, 0xffffff)) // destroyed before the seek
	add(40, particles.DestroyMsg(3, false))
	add(50, particles.ReleaseMsg(99)) // orphan
	ix := b.Build()
	if ix.Orphans != 1 {
		t.Fatalf("orphans %d, want 1", ix.Orphans)
	}

	c := particles.NewClient(1000)
	// Two particles the client holds before the seek.
	for _, r := range []uint32{50, 51} {
		msg, err := c.Translate(create(r, 1, 0xffffff))
		if err != nil {
			t.Fatal(err)
		}
		if _, idx := particles.TypeIndex(msg); idx < 1000 {
			t.Fatalf("translated index %d below the client base", idx)
		}
	}
	p, err := c.PlanSeek(ix, 60, 64)
	if err != nil {
		t.Fatal(err)
	}
	if len(p.Teardown) != 4 {
		t.Fatalf("teardown has %d messages, want 4", len(p.Teardown))
	}
	for i, m := range p.Teardown {
		d := decode(t, m)
		if i%2 == 0 && (d.GetType() != protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_DESTROY || !d.GetDestroyParticle().GetDestroyImmediately()) {
			t.Fatalf("teardown %d is not DESTROY{immediately}: %v", i, d)
		}
		if i%2 == 1 && d.GetType() != protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_RELEASE {
			t.Fatalf("teardown %d is not RELEASE", i)
		}
	}
	// Particle 2 was released at 30 and lives 128 ticks: it shows at 60, 40 ticks old.
	if len(p.FireAndForget) != 3 {
		t.Fatalf("fire and forget has %d messages, want create, skip, release", len(p.FireAndForget))
	}
	skip := decode(t, p.FireAndForget[1])
	if skip.GetType() != protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_SKIP_TO_TIME || skip.GetParticleSkipToTime().GetSkipToTime() != 40.0/64 {
		t.Fatalf("skip: %v", skip)
	}
	// Particle 1: create, latest transform of cp 0, transform of cp 3, and skip to its age (50 ticks).
	if len(p.Controlled) != 4 {
		t.Fatalf("controlled has %d messages, want 4", len(p.Controlled))
	}
	if x := decode(t, p.Controlled[1]).GetUpdateParticleTransform().GetPosition().GetX(); x != 2 {
		t.Fatalf("control point 0 replayed at %v, want the latest (2)", x)
	}
	cskip := decode(t, p.Controlled[3])
	if cskip.GetType() != protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_SKIP_TO_TIME ||
		cskip.GetParticleSkipToTime().GetSkipToTime() != 50.0/64 {
		t.Fatalf("controlled skip: %v", cskip)
	}
	if p.Count != 2 {
		t.Fatalf("re-created %d, want 2", p.Count)
	}
	// Fresh indices: unique and above everything handed out before.
	seen := map[uint32]bool{}
	for _, m := range append(p.Controlled, p.FireAndForget...) {
		_, idx := particles.TypeIndex(m)
		if idx < 1002 {
			t.Fatalf("re-emitted index %d reuses an old one", idx)
		}
		seen[idx] = true
	}
	if len(seen) != 2 {
		t.Fatalf("%d distinct indices, want 2", len(seen))
	}
	// After the seek the controlled particle streams under its new index; the old replay
	// index of the released one is gone.
	ci, ok := c.Lookup(1)
	if !ok {
		t.Fatal("controlled particle not mapped")
	}
	msg, _ := c.Translate(transform(1, 0, 5))
	if _, idx := particles.TypeIndex(msg); idx != ci {
		t.Fatalf("update went to %d, want %d", idx, ci)
	}
	if msg, _ := c.Translate(transform(2, 0, 5)); msg != nil {
		t.Fatal("an update to a released particle was forwarded")
	}
}

// TestMonotonic checks that client indices only grow across creates and seeks.
func TestMonotonic(t *testing.T) {
	c := particles.NewClient(0)
	ix := particles.NewBuilder().Build()
	rng := rand.New(rand.NewPCG(11, 11))
	last := int64(-1)
	for i := 0; i < 5000; i++ {
		if i%500 == 0 {
			if _, err := c.PlanSeek(ix, 0, 64); err != nil {
				t.Fatal(err)
			}
		}
		msg, err := c.Translate(create(uint32(rng.IntN(64)), 1, 0xffffff))
		if err != nil {
			t.Fatal(err)
		}
		_, idx := particles.TypeIndex(msg)
		if int64(idx) <= last {
			t.Fatalf("index %d after %d", idx, last)
		}
		last = int64(idx)
	}
}

// TestActive compares the bucketed interval query with a scan over the replay's particles.
func TestActive(t *testing.T) {
	ix := testdemo.Index(t).Particles
	rng := rand.New(rand.NewPCG(12, 12))
	last := uint32(0)
	for _, r := range ix.Recs {
		last = max(last, r.Create)
	}
	for i := 0; i < 300; i++ {
		tick := rng.Uint32N(last + 2000)
		var want []*particles.Rec
		for _, r := range ix.Recs {
			if r.Create <= tick && r.End(ix.Lifetime) > tick {
				want = append(want, r)
			}
		}
		if got := ix.Active(tick); !slices.Equal(got, want) {
			t.Fatalf("tick %d: %d active, want %d", tick, len(got), len(want))
		}
	}
	t.Logf("%d particles, %d orphan events", len(ix.Recs), ix.Orphans)
}

// TestPlanSeekTearsDownFadingParticles verifies repeated paused seeks destroy previously
// released fire-and-forget particles so they never stack additively across scrubs.
func TestPlanSeekTearsDownFadingParticles(t *testing.T) {
	b := particles.NewBuilder()
	_ = b.Add(10, create(1, 222, 7), false)
	_ = b.Add(12, particles.ReleaseMsg(1), false)
	ix := b.Build()

	c := particles.NewClient(500)
	p1, err := c.PlanSeek(ix, 20, 64)
	if err != nil {
		t.Fatal(err)
	}
	if len(p1.FireAndForget) != 3 {
		t.Fatalf("first seek fire-and-forget=%d, want 3", len(p1.FireAndForget))
	}
	_, firstIdx := particles.TypeIndex(p1.FireAndForget[0])

	p2, err := c.PlanSeek(ix, 21, 64)
	if err != nil {
		t.Fatal(err)
	}
	if len(p2.Teardown) != 1 {
		t.Fatalf("second seek teardown=%d, want 1 destroy for fading particle", len(p2.Teardown))
	}
	td := decode(t, p2.Teardown[0])
	if td.GetIndex() != firstIdx ||
		td.GetType() != protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_DESTROY ||
		!td.GetDestroyParticle().GetDestroyImmediately() {
		t.Fatalf("unexpected fading teardown: %v", td)
	}
}

// TestPlanSeekSkipsControlledParticlesWithCap verifies controlled non-signon particles
// skip ahead to clear frame-0 spawn bursts (capped at 5s), while signon and age-0 do not.
func TestPlanSeekSkipsControlledParticlesWithCap(t *testing.T) {
	b := particles.NewBuilder()
	_ = b.Add(0, create(1, 100, 0xffffff), true) // signon: never skipped
	_ = b.Add(10, create(2, 200, 7), false)      // old controlled: capped at 5s
	_ = b.Add(1000, create(3, 300, 7), false)    // exact create tick: no skip
	ix := b.Build()

	c := particles.NewClient(100)
	p, err := c.PlanSeek(ix, 1000, 64)
	if err != nil {
		t.Fatal(err)
	}
	skips := map[uint32]float32{}
	for _, raw := range p.Controlled {
		m := decode(t, raw)
		if m.GetType() == protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_SKIP_TO_TIME {
			skips[m.GetIndex()] = m.GetParticleSkipToTime().GetSkipToTime()
		}
	}
	ci2, ok := c.Lookup(2)
	if !ok {
		t.Fatal("particle 2 not mapped")
	}
	if len(skips) != 1 || skips[ci2] != 5.0 {
		t.Fatalf("controlled skips=%v (ci2=%d), want only ci2=5.0", skips, ci2)
	}
}
