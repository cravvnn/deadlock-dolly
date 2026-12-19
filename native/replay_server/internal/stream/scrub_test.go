package stream_test

import (
	"runtime"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/ipc"
	"dolly/replay_server/internal/microdemo"
	"dolly/replay_server/internal/particles"
	"dolly/replay_server/internal/testdemo"
)

// engineSame fails on any frame the game's client would apply differently from the server's
// intent, and on any entity it transmits or keeps dormant that the replay state st (under
// hide) does not.
func (c *client) engineSame(st *entity.State, hide index.Mask) {
	c.t.Helper()
	for _, e := range c.eng.errs[:min(len(c.eng.errs), 12)] {
		c.t.Errorf("engine: %s", e)
	}
	var hidden func(*entity.Entity) bool
	if hide != 0 {
		hidden = func(e *entity.Entity) bool { return c.ix.Masks.Hidden(e.Class.ID, hide) }
	}
	for _, e := range c.eng.expect(st, hidden) {
		c.t.Errorf("engine at replay tick %d: %s", c.replay, e)
	}
	if c.t.Failed() {
		c.t.FailNow()
	}
}

// TestServerStreamMatchesEngineModel checks the engine model against the real server: the
// replay's own entity frames never trip it.
func TestServerStreamMatchesEngineModel(t *testing.T) {
	r, err := demofile.Open(testdemo.Path(t))
	if err != nil {
		t.Fatal(err)
	}
	defer r.Close()
	sg, err := index.ReadSignon(r)
	if err != nil {
		t.Fatal(err)
	}
	pl := index.NewPlayer(sg)
	m := newEngineModel()
	frames := 0
	pl.OnEntities = func(rec *demofile.Record, e *index.Entities) error {
		if !e.InFullPacket {
			m.apply(e)
			frames++
		}
		return nil
	}
	const limit = 24000
	for frames < limit {
		rec, err := r.Next()
		if err != nil {
			break
		}
		if rec.Kind == demofile.FullPacket {
			continue
		}
		if err := pl.Apply(&rec); err != nil {
			t.Fatal(err)
		}
	}
	for _, e := range m.errs {
		t.Error(e)
	}
	if frames < 1000 {
		t.Fatalf("%d frames", frames)
	}
	t.Logf("%d server frames, %d entities reconciled away", frames, m.reconciled)
}

// TestScrubKeepsClientConsistent replays the live verification that crashed the game with
// "OnPreserveEntity: missing client entity" (135712755.dem): a 1x cinematic, a scrub while
// playing, a 0.5x cinematic and the same scrub while paused. Every seek must leave the
// client transmitting the target's active entities and keeping dormant only the target's
// dormant ones, with the non-transmitted set disjoint from the transmitted one.
func TestScrubKeepsClientConsistent(t *testing.T) {
	c := newClient(t, 640, 100)
	var seq uint32
	do := func(r ipc.Request) {
		seq++
		r.Seq = seq
		c.do(r)
	}
	last := c.ix.LastTick
	at := func(tick uint32) uint32 { return min(tick, last) }
	do(ipc.Request{Op: ipc.OpSeek, ReplayTick: u32(at(33477))})
	c.claim(6)
	c.same(0)
	do(ipc.Request{Op: ipc.OpPlay, Rate: 1})
	c.claim(140)
	c.same(0)
	do(ipc.Request{Op: ipc.OpPause})
	c.claim(6)
	c.same(0)
	do(ipc.Request{Op: ipc.OpPlay, Rate: 1})
	for _, tick := range []uint32{34000, 42000, 28000, 33477} {
		do(ipc.Request{Op: ipc.OpSeek, ReplayTick: u32(at(tick))})
		c.claim(3)
		c.same(0)
	}
	c.claim(68)
	do(ipc.Request{Op: ipc.OpPause})
	c.claim(6)
	c.same(0)
	for _, tick := range []uint32{33545, 34000, 42000, 28000, 33477} {
		do(ipc.Request{Op: ipc.OpSeek, ReplayTick: u32(at(tick))})
		c.claim(3)
		c.same(0)
	}
	// Seeks the client never reads past: each one diffs from the record it last claimed.
	for _, tick := range []uint32{34000, 42000, 28000, 33477} {
		do(ipc.Request{Op: ipc.OpSeek, ReplayTick: u32(at(tick))})
	}
	c.claim(8)
	c.same(0)
	do(ipc.Request{Op: ipc.OpPlay, Rate: 1})
	c.claim(200)
	c.same(0)
}

// TestRandomScrubKeepsClientConsistent mixes seeks, play, pause, steps and filter changes
// with partial reads.
func TestRandomScrubKeepsClientConsistent(t *testing.T) {
	c := newClient(t, 640, 100)
	rng := uint64(0x9e3779b97f4a7c15)
	rnd := func(n int) int {
		rng ^= rng << 13
		rng ^= rng >> 7
		rng ^= rng << 17
		return int(rng % uint64(n))
	}
	var seq uint32
	do := func(r ipc.Request) {
		seq++
		r.Seq = seq
		c.do(r)
	}
	hide := index.Mask(0)
	last := int(c.ix.LastTick)
	for i := 0; i < 300; i++ {
		read := rnd(7)
		switch k := rnd(20); {
		case k < 11:
			tick := uint32(rnd(last))
			if rnd(2) == 0 {
				tick = uint32(min(last, 26000+rnd(18000)))
			}
			do(ipc.Request{Op: ipc.OpSeek, ReplayTick: u32(tick)})
		case k < 14:
			do(ipc.Request{Op: ipc.OpPlay, Rate: 1})
		case k < 16:
			do(ipc.Request{Op: ipc.OpPause})
		case k < 18:
			do(ipc.Request{Op: ipc.OpStep, Count: uint32(1 + rnd(4))})
		default:
			if hide == 0 {
				hide = index.Trooper | index.Neutral
			} else {
				hide = 0
			}
			seq++
			c.skipFlush(c.do(ipc.Request{Op: ipc.OpSetFilter, Seq: seq, HideMask: u32(uint32(hide))}))
			// The client sees the new filter from its record on.
			read = max(read, 1)
		}
		c.claim(read)
		c.same(hide)
	}
}

// TestConcurrentScrubStress drives seeks, pauses and plays from one goroutine while another
// claims records like DollyStreamBuffer and a third pumps the session, as the server and
// the game do. The claimed stream must stay consistent for the game's client.
func TestConcurrentScrubStress(t *testing.T) {
	c := newClient(t, 640, 100)
	c.noPump = true
	last := c.ix.LastTick
	var stop atomic.Bool
	var wg sync.WaitGroup
	wg.Add(2)
	go func() {
		defer wg.Done()
		for !stop.Load() {
			if _, err := c.sess.Pump(); err != nil {
				t.Error(err)
				return
			}
			time.Sleep(200 * time.Microsecond)
		}
	}()
	var claimErr atomic.Value
	go func() {
		defer wg.Done()
		for !stop.Load() {
			env, frame, ok := c.ring.Claim()
			if !ok {
				continue
			}
			cmd, tick, off, err := ipc.ParseFrameHeader(frame)
			if err != nil || cmd != demofile.Packet {
				claimErr.Store(err)
				return
			}
			rec := demofile.Record{Kind: cmd, Tick: tick, Payload: frame[off:]}
			if err := c.pl.Apply(&rec); err != nil {
				claimErr.Store(err)
				return
			}
			if c.server != env.ServerTick {
				t.Errorf("envelope server tick %d, packet %d", env.ServerTick, c.server)
				return
			}
			c.replay = env.ReplayTick
		}
	}()
	rng := uint64(7)
	rnd := func(n int) int {
		rng ^= rng << 13
		rng ^= rng >> 7
		rng ^= rng << 17
		return int(rng % uint64(n))
	}
	targets := []uint32{33545, 34000, 42000, 28000, 33477}
	var seq uint32
	for i := 0; i < 120; i++ {
		seq++
		req := ipc.Request{Op: ipc.OpSeek, Seq: seq, ReplayTick: u32(min(targets[i%len(targets)], last))}
		switch rnd(8) {
		case 0:
			req = ipc.Request{Op: ipc.OpPause, Seq: seq}
		case 1:
			req = ipc.Request{Op: ipc.OpPlay, Seq: seq, Rate: 1}
		case 2:
			req.ReplayTick = u32(uint32(rnd(int(last))))
		}
		if rep := c.sess.Handle(&req, nil); !rep.OK {
			t.Fatalf("%s: %s", req.Op, rep.Error)
		}
		for j := rnd(40); j > 0; j-- {
			runtime.Gosched()
		}
	}
	// Let the claimer drain what the last command queued.
	c.sess.Handle(&ipc.Request{Op: ipc.OpPause, Seq: seq + 1}, nil)
	for c.ring.Unread() > 0 {
		runtime.Gosched()
	}
	stop.Store(true)
	wg.Wait()
	if v := claimErr.Load(); v != nil {
		t.Fatal(v)
	}
	if c.eng.latest == 0 {
		t.Fatal("no frames applied")
	}
	c.same(0)
}

// scrubRepro replays the live run that crashed the game with "CopyExistingEntity: missing
// client entity 190" (135712755.dem): playback, then a rapid scrub that deletes entities
// (34000 -> 42000) and re-creates them under the same handles moments later (28000 ->
// 33477), with three records read after each seek.
func scrubRepro(c *client) {
	var seq uint32
	do := func(r ipc.Request) *ipc.Reply {
		seq++
		r.Seq = seq
		return c.do(r)
	}
	at := func(tick uint32) uint32 { return min(tick, c.ix.LastTick) }
	do(ipc.Request{Op: ipc.OpSeek, ReplayTick: u32(at(33477))})
	c.claim(6)
	do(ipc.Request{Op: ipc.OpPlay, Rate: 0.5})
	c.claim(140)
	for _, tick := range []uint32{34000, 42000, 28000, 33477, 34000} {
		do(ipc.Request{Op: ipc.OpSeek, ReplayTick: u32(at(tick))})
		c.claim(3)
	}
	c.claim(200)
}

// TestDeferredDestroyWithoutFlush shows the failure the flush prevents: without it the
// client's deferred destroy queue destroys entities the scrub re-created.
func TestDeferredDestroyWithoutFlush(t *testing.T) {
	c := newClient(t, 640, 100, func(o *microdemo.LiveOptions) { o.NoFlush = true })
	scrubRepro(c)
	if c.eng.destroyed == 0 {
		t.Fatal("no re-created entity was destroyed by a deferred destroy")
	}
	if c.flushes != 0 {
		t.Fatalf("%d flush records with flushing off", c.flushes)
	}
	t.Logf("%d re-created entities destroyed; first: %s", c.eng.destroyed, c.eng.errs[0])
}

// TestFlushPreventsDeferredDestroy runs the same scrub with flushing: every pending deferred
// destroy expires before a seek re-creates its handle.
func TestFlushPreventsDeferredDestroy(t *testing.T) {
	c := newClient(t, 640, 100)
	scrubRepro(c)
	c.same(0)
	if c.flushes == 0 || c.sess.Status().Flushes != uint64(c.flushes) {
		t.Fatalf("%d flush records applied, status reports %d", c.flushes, c.sess.Status().Flushes)
	}
	if c.eng.drained == 0 {
		t.Fatal("the deferred destroy queue never drained")
	}
	t.Logf("%d flush records, %d deferred destroys drained", c.flushes, c.eng.drained)
}

// TestFlushBeforePlaybackRecreates covers a re-create by playback rather than by a seek: a
// seek to just before an entity's creation deletes it, and playback re-creates it under the
// same handle a few ticks later.
func TestFlushBeforePlaybackRecreates(t *testing.T) {
	ix := testdemo.Index(t)
	state := func(tick uint32) *entity.State {
		tg, err := ix.StateAt(tick)
		if err != nil {
			t.Fatal(err)
		}
		return tg.State
	}
	has := func(st *entity.State, i int32, serial uint32) bool {
		e := st.Ents[i]
		return e != nil && e.Active && e.Serial == serial
	}
	// An entity alive at x that playback creates at c, some ticks after the seek target.
	var x, c uint32
	var idx int32
	var serial uint32
	for try := uint32(30000); try < min(ix.LastTick, 50000) && c == 0; try += 250 {
		now, early := state(try), state(try-24)
		for i, e := range now.Ents {
			if e == nil || !e.Active || early.Ents[i] != nil && early.Ents[i].Serial == e.Serial {
				continue
			}
			for tick := try - 23; tick <= try; tick++ {
				if has(state(tick), int32(i), e.Serial) {
					if tick >= try-16 {
						x, c, idx, serial = try, tick, int32(i), e.Serial
					}
					break
				}
			}
			if c != 0 {
				break
			}
		}
	}
	if c == 0 {
		t.Skip("no entity created by playback near a seek target")
	}
	t.Logf("entity %d serial %d: alive at %d, created at %d", idx, serial, x, c)
	run := func(noFlush bool) *client {
		cl := newClient(t, 640, 100, func(o *microdemo.LiveOptions) { o.NoFlush = noFlush })
		cl.do(ipc.Request{Op: ipc.OpSeek, Seq: 1, ReplayTick: u32(x)})
		cl.claim(6)
		seekBefore := cl.flushes
		cl.skipFlush(cl.do(ipc.Request{Op: ipc.OpSeek, Seq: 2, ReplayTick: u32(c - 6)}))
		cl.claim(3)
		if !noFlush && cl.flushes <= seekBefore {
			t.Fatalf("backward seek did not drain deferred destroys at the seek boundary: flushes %d -> %d", seekBefore, cl.flushes)
		}
		before := cl.flushes
		serverBefore := cl.server
		cl.do(ipc.Request{Op: ipc.OpPlay, Seq: 3, Rate: 1})
		envs := cl.claim(120)
		if !noFlush {
			// Every deferred destroy was drained at the backward seek, so forward playback
			// across entity creation must never emit a mid-playback +5 s flush jump.
			if cl.flushes != before {
				t.Fatalf("playback emitted %d mid-playback flush(es) after backward seek", cl.flushes-before)
			}
			if cl.server != serverBefore+uint32(len(envs)) {
				t.Fatalf("playback server ticks jumped: %d -> %d across %d records", serverBefore, cl.server, len(envs))
			}
			for _, e := range envs {
				if e.Flags&ipc.RecordIdle != 0 {
					t.Fatalf("playback emitted idle/flush record %+v", e)
				}
			}
		}
		return cl
	}
	if bad := run(true); bad.eng.destroyed == 0 {
		t.Fatal("without flushing, no re-created entity was destroyed")
	}
	run(false).same(0)
}

// TestIdleResumePreservesParticlesAndBackwardSeekNeverFlushesMidPlayback models rewinding
// to a shot's start tick while paused (settling through idle keepalives), then pressing
// Play / Record. Resuming from Idle must resync timestamps in place without tearing down
// live particles or stopping sounds, and forward playback must emit zero mid-playback
// +5 s flush jumps (which expire ragdolls and freeze players/FX).
func TestIdleResumePreservesParticlesAndBackwardSeekNeverFlushesMidPlayback(t *testing.T) {
	cl := newClient(t, 640, 100)
	// Play through a combat window first, then rewind to its start tick (paused).
	cl.do(ipc.Request{Op: ipc.OpSeek, Seq: 1, ReplayTick: u32(30260)})
	cl.claim(6)
	cl.do(ipc.Request{Op: ipc.OpPlay, Seq: 2, Rate: 1})
	cl.claim(30)
	cl.do(ipc.Request{Op: ipc.OpPause, Seq: 3})
	cl.claim(4)

	seekBefore := cl.flushes
	cl.skipFlush(cl.do(ipc.Request{Op: ipc.OpSeek, Seq: 4, ReplayTick: u32(30234)}))
	// Settle paused like fast_replay.py (RecordSeek + PostSeekFlush + IdleResync + Idle).
	cl.claim(4)
	if cl.flushes <= seekBefore {
		t.Fatalf("backward seek did not flush deferred destroys at seek boundary: %d -> %d", seekBefore, cl.flushes)
	}
	cl.same(0)

	// Start playback from the paused idle state and inspect the very first playback tick.
	flushesBefore := cl.flushes
	serverBefore := cl.server
	cl.do(ipc.Request{Op: ipc.OpPlay, Seq: 5, Rate: 1})
	cl.pump()
	env, frame, ok := cl.ring.Claim()
	if !ok {
		t.Fatal("first playback record not queued")
	}
	cmd, tick, off, err := ipc.ParseFrameHeader(frame)
	if err != nil || cmd != demofile.Packet {
		t.Fatalf("first playback frame header: cmd=%d err=%v", cmd, err)
	}
	if env.Flags&ipc.RecordIdle != 0 || env.ReplayTick != 30235 {
		t.Fatalf("first playback envelope: %+v", env)
	}
	pkt := &protocol.CDemoPacket{}
	if err := pkt.UnmarshalVT(frame[off:]); err != nil {
		t.Fatal(err)
	}
	msgs, err := demofile.Messages(pkt.GetData(), nil)
	if err != nil {
		t.Fatal(err)
	}
	destroys := 0
	for _, m := range msgs {
		if m.Kind == particles.Kind {
			if typ, _ := particles.TypeIndex(m.Data); typ == particles.Destroy {
				destroys++
			}
		}
	}
	// A jumpTo teardown would destroy every active particle in the match (tens to hundreds).
	// In-place Idle->Play resync only forwards the single tick's own replay particle messages.
	activeAtStart := len(cl.ix.Particles.Active(30234))
	if activeAtStart > 10 && destroys >= activeAtStart/2 {
		t.Fatalf("Idle -> Play tore down %d particles (active=%d); expected in-place resync with zero teardown",
			destroys, activeAtStart)
	}
	cl.lastDemo = tick
	rec := demofile.Record{Kind: cmd, Tick: tick, Payload: frame[off:]}
	if err := cl.pl.Apply(&rec); err != nil {
		t.Fatal(err)
	}
	cl.replay = env.ReplayTick
	cl.records++

	// Claim 63 more playback ticks (full 1-second shot) and verify zero mid-playback flushes
	// and exact +1 server tick per replay tick.
	rest := cl.claim(63)
	if cl.flushes != flushesBefore {
		t.Fatalf("playback emitted %d mid-playback flush(es)", cl.flushes-flushesBefore)
	}
	if cl.server != serverBefore+64 {
		t.Fatalf("server tick jumped during playback: %d -> %d (want +64)", serverBefore, cl.server)
	}
	for _, e := range rest {
		if e.Flags&ipc.RecordIdle != 0 {
			t.Fatalf("unexpected idle/flush record during playback: %+v", e)
		}
	}
	cl.same(0)
}
