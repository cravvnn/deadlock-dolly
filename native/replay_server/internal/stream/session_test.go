package stream_test

import (
	"fmt"
	"os"
	"path/filepath"
	"sync/atomic"
	"testing"
	"unsafe"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/ipc"
	"dolly/replay_server/internal/microdemo"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/stream"
	"dolly/replay_server/internal/testdemo"
)

// client plays the stub like the game, then consumes ring records like DollyStreamBuffer.
type client struct {
	t        *testing.T
	ix       *index.Index
	ring     *ipc.Ring
	sess     *stream.Session
	pl       *index.Player
	server   uint32 // server tick the client holds
	replay   uint32
	records  int
	lastDemo uint32
	// full counts the non-delta entity frames applied from the ring.
	full int
	// noPump makes claim fail on an empty ring instead of pumping the session.
	noPump bool
	// eng replays every entity frame the way the game's client applies it.
	eng *engineModel
	// flushes counts the flush records applied.
	flushes int
}

func newClient(t *testing.T, idle uint32, swapAfter int, opts ...func(*microdemo.LiveOptions)) *client {
	ix := testdemo.Index(t)
	lo := microdemo.LiveOptions{IdleTicks: idle, StripMessages: stream.StripMessages}
	for _, o := range opts {
		o(&lo)
	}
	live, err := microdemo.NewLive(ix, lo)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(live.Close)
	path := filepath.Join(t.TempDir(), "stub.dem")
	stub, err := live.WriteStub(path)
	if err != nil {
		t.Fatal(err)
	}
	if stub.Base != microdemo.LiveBase(ix) || stub.IdleTicks != idle || len(stub.Marks) != int(idle)+1 {
		t.Fatalf("stub: base %d, %d idle, %d marks", stub.Base, stub.IdleTicks, len(stub.Marks))
	}
	capacity := uint64(8 << 20)
	words := make([]uint64, ipc.Size(capacity)/8)
	mem := unsafe.Slice((*byte)(unsafe.Pointer(&words[0])), len(words)*8)
	ring, err := ipc.Init(mem, capacity, ipc.Meta{TotalTicks: ix.LastTick, StubBaseTick: stub.Base, StubName: "stub.dem"})
	if err != nil {
		t.Fatal(err)
	}
	sess, err := stream.New(ix, live, ring, stream.DefaultOptions)
	if err != nil {
		t.Fatal(err)
	}
	c := &client{t: t, ix: ix, ring: ring, sess: sess, eng: newEngineModel()}
	// Play the stub up to the swap point.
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
	sg.Schema = ix.Signon.Schema
	c.pl = index.NewPlayer(sg)
	c.pl.OnEntities = c.onEntities
	packets := 0
	for packets <= swapAfter {
		rec, err := r.Next()
		if err != nil {
			t.Fatal(err)
		}
		if err := c.pl.Apply(&rec); err != nil {
			t.Fatal(err)
		}
		if rec.Kind == demofile.Packet {
			packets++
			c.lastDemo = rec.Tick
		}
	}
	if c.server != stub.Base+uint32(swapAfter) {
		t.Fatalf("stub server tick %d, want %d", c.server, stub.Base+uint32(swapAfter))
	}
	ring.SimulateAttach(uint64(r.Offset()), c.lastDemo)
	c.pump()
	if !sess.Status().Attached {
		t.Fatal("not attached")
	}
	return c
}

func (c *client) onEntities(rec *demofile.Record, e *index.Entities) error {
	st := e.Msg.GetServerTick()
	if !e.Full && c.server != 0 && uint32(e.Msg.GetDeltaFrom()) != c.server {
		return fmt.Errorf("server tick %d: delta_from %d, client holds %d", st, e.Msg.GetDeltaFrom(), c.server)
	}
	if c.server != 0 && st != c.server+1 && !e.InFullPacket {
		// Only a flush record (an empty delta) moves server time by more than one tick.
		if e.Full || len(e.Ops) != 0 || st <= c.server {
			return fmt.Errorf("server tick %d after %d", st, c.server)
		}
		c.flushes++
	}
	c.server = st
	if c.eng != nil && !e.InFullPacket {
		c.eng.apply(e)
	}
	if e.Full && !e.InFullPacket && c.sess != nil && c.sess.Status().Attached {
		c.full++
	}
	return nil
}

func (c *client) pump() {
	if _, err := c.sess.Pump(); err != nil {
		c.t.Fatal(err)
	}
}

func (c *client) do(req ipc.Request) *ipc.Reply {
	c.t.Helper()
	rep := c.sess.Handle(&req, nil)
	if !rep.OK {
		c.t.Fatalf("%s: %s", req.Op, rep.Error)
	}
	return rep
}

// claim consumes up to n records and returns their envelopes.
func (c *client) claim(n int) []ipc.Envelope {
	c.t.Helper()
	var out []ipc.Envelope
	for len(out) < n {
		env, frame, ok := c.ring.Claim()
		if !ok && c.noPump {
			c.t.Fatalf("ring empty after %d of %d records", len(out), n)
		}
		if !ok {
			c.pump()
			if env, frame, ok = c.ring.Claim(); !ok {
				break
			}
		}
		cmd, tick, off, err := ipc.ParseFrameHeader(frame)
		if err != nil || cmd != demofile.Packet {
			c.t.Fatalf("frame: cmd %d, %v", cmd, err)
		}
		if tick <= c.lastDemo {
			c.t.Fatalf("demo tick %d after %d", tick, c.lastDemo)
		}
		c.lastDemo = tick
		rec := demofile.Record{Kind: cmd, Tick: tick, Payload: frame[off:]}
		if err := c.pl.Apply(&rec); err != nil {
			c.t.Fatalf("apply record %d: %v", c.records, err)
		}
		if c.server != env.ServerTick {
			c.t.Fatalf("envelope server tick %d, packet %d", env.ServerTick, c.server)
		}
		c.checkStripped(rec.Payload)
		c.replay = env.ReplayTick
		c.records++
		out = append(out, env)
	}
	return out
}

// skipFlush claims the flush record that precedes a seek's record when the seek re-creates
// an entity the client deleted moments ago, and checks it.
func (c *client) skipFlush(rep *ipc.Reply) *stream.SeekResult {
	c.t.Helper()
	res := rep.Seek.(*stream.SeekResult)
	if !res.Flushed {
		return res
	}
	held, before := c.server, c.flushes
	env := c.claim(1)[0]
	if env.Flags != ipc.RecordIdle || env.ServerTick != res.DeltaFrom || env.ServerTick <= held+1 ||
		res.ServerTick != env.ServerTick+1 || c.flushes != before+1 {
		c.t.Fatalf("flush record %+v before seek %+v, client held %d", env, res, held)
	}
	return res
}

func (c *client) checkStripped(payload []byte) {
	pkt := &protocol.CDemoPacket{}
	if err := pkt.UnmarshalVT(payload); err != nil {
		c.t.Fatal(err)
	}
	msgs, err := demofile.Messages(pkt.GetData(), nil)
	if err != nil {
		c.t.Fatal(err)
	}
	for _, m := range msgs {
		if m.Kind == index.MsgUserCmds {
			c.t.Fatal("svc_UserCmds reached the client")
		}
	}
}

// same compares the client's live entities with the replay at its replay tick, and checks
// that the game's client would have applied every frame as the server meant.
func (c *client) same(hide index.Mask) {
	c.t.Helper()
	tg, err := c.ix.StateAt(c.replay)
	if err != nil {
		c.t.Fatal(err)
	}
	c.engineSame(tg.State, hide)
	shown := func(e *entity.Entity) bool {
		return e != nil && e.Active && (hide == 0 || !c.ix.Masks.Hidden(e.Class.ID, hide))
	}
	bad := 0
	for i := range tg.State.Ents {
		a, b := c.pl.State.Ents[i], tg.State.Ents[i]
		sa, sb := shown(a), shown(b)
		if sa != sb || sa && (a.Class != b.Class || a.Serial != b.Serial) {
			if bad < 5 {
				c.t.Errorf("replay tick %d entity %d: client %v, replay %v", c.replay, i, sa, sb)
			}
			bad++
		}
	}
	if bad > 0 {
		c.t.Fatalf("%d entity mismatches at replay tick %d", bad, c.replay)
	}
}

func u32(v uint32) *uint32 { return &v }
func flag(v bool) *bool    { return &v }

func TestLiveSession(t *testing.T) {
	c := newClient(t, 640, 100)
	st := c.sess.Status()
	if st.HandedServerTick != microdemo.LiveBase(c.ix)+100 {
		t.Fatalf("attached at %d", st.HandedServerTick)
	}

	// Forward seek while paused: seek record followed by idle keepalives holding tick 60000.
	rep := c.do(ipc.Request{Op: ipc.OpSeek, Seq: 1, ReplayTick: u32(60000)})
	res := rep.Seek.(*stream.SeekResult)
	if res.DeltaFrom != c.server || res.ServerTick != c.server+1 {
		t.Fatalf("seek delta_from %d server %d, client holds %d", res.DeltaFrom, res.ServerTick, c.server)
	}
	envs := c.claim(1)
	if c.lastDemo != res.DemoTick {
		t.Fatalf("seek framed at demo tick %d, reported %d", c.lastDemo, res.DemoTick)
	}
	envs = append(envs, c.claim(3)...)
	if len(envs) != 4 || envs[0].Flags&ipc.RecordSeek == 0 || envs[0].SeekSeq != 1 || envs[0].ReplayTick != 60000 {
		t.Fatalf("paused seek produced %+v", envs)
	}
	for _, e := range envs[1:] {
		if e.Flags&ipc.RecordIdle == 0 || e.ReplayTick != 60000 {
			t.Fatalf("paused keepalive: %+v", e)
		}
	}
	c.same(0)
	t.Logf("forward seek %.1f ms, %d bytes", res.PlanMs, res.Bytes)

	// Play keeps a short lead; consumed ticks follow the replay.
	c.do(ipc.Request{Op: ipc.OpPlay, Seq: 2, Rate: 1})
	c.pump()
	if st := c.sess.Status(); st.Unread != stream.DefaultOptions.Lead {
		t.Fatalf("lead %d", st.Unread)
	}
	envs = c.claim(64)
	if len(envs) != 64 || envs[63].ReplayTick != 60064 {
		t.Fatalf("play: %d records, last replay tick %d", len(envs), envs[len(envs)-1].ReplayTick)
	}
	c.same(0)

	// Backward seek with unread records queued: they are discarded and the diff starts from
	// the last claimed record.
	c.pump()
	if c.sess.Status().Unread == 0 {
		t.Fatal("no speculative records to discard")
	}
	held := c.server
	rep = c.do(ipc.Request{Op: ipc.OpSeek, Seq: 3, ReplayTick: u32(2000)})
	res = c.skipFlush(rep)
	if !res.Flushed && res.DeltaFrom != held || c.sess.Status().Discarded == 0 {
		t.Fatalf("backward seek delta_from %d, client holds %d", res.DeltaFrom, held)
	}
	envs = c.claim(1)
	if envs[0].ReplayTick != 2000 || envs[0].Flags&ipc.RecordSeek == 0 {
		t.Fatal("backward seek record")
	}
	c.same(0)
	// Post-seek flush drains deferred destroys at 2000 before forward playback begins.
	envs = c.claim(33)
	if envs[0].Flags != ipc.RecordIdle || envs[0].ReplayTick != 2000 || envs[32].ReplayTick != 2032 {
		t.Fatalf("after backward seek: first %+v, last %+v", envs[0], envs[len(envs)-1])
	}
	c.same(0)

	// Pause drops the playback lead and fills idle keepalives; step discards unread keepalives
	// and emits the requested ticks followed by idle keepalives.
	c.do(ipc.Request{Op: ipc.OpPause, Seq: 4})
	c.pump()
	if st := c.sess.Status(); st.Unread != stream.DefaultOptions.IdleLead || st.Playing {
		t.Fatalf("paused with %d unread, playing=%v", st.Unread, st.Playing)
	}
	before := c.replay
	c.do(ipc.Request{Op: ipc.OpStep, Seq: 5, Count: 2})
	envs = c.claim(4)
	if len(envs) != 4 || envs[0].ReplayTick != before+1 || envs[1].ReplayTick != before+2 ||
		envs[1].Flags&ipc.RecordStep == 0 || envs[2].Flags&ipc.RecordIdle == 0 || envs[2].ReplayTick != before+2 {
		t.Fatalf("step produced %+v", envs)
	}
	c.same(0)

	// Filter: troopers disappear without a snap, then come back.
	c.do(ipc.Request{Op: ipc.OpSetFilter, Seq: 6, HideMask: u32(uint32(index.Trooper | index.Neutral))})
	envs = c.claim(4)
	if len(envs) != 4 || envs[0].Flags&ipc.RecordFilter == 0 || envs[0].ReplayTick != c.replay ||
		envs[1].Flags&ipc.RecordIdle == 0 {
		t.Fatalf("filter record: %+v", envs)
	}
	c.same(index.Trooper | index.Neutral)
	c.do(ipc.Request{Op: ipc.OpStep, Seq: 7, Count: 3})
	c.claim(3)
	c.same(index.Trooper | index.Neutral)
	// Troopers hidden moments ago come back under their handles: a flush record goes first.
	if res := c.skipFlush(c.do(ipc.Request{Op: ipc.OpSetFilter, Seq: 8, HideMask: u32(0)})); !res.Flushed {
		t.Fatal("re-showing entities hidden moments ago sent no flush record")
	}
	c.claim(1)
	c.same(0)

	// Loop: playback wraps from out back to in.
	in := c.replay + 10
	c.do(ipc.Request{Op: ipc.OpSetLoop, Seq: 9, InTick: in, OutTick: in + 20, Enabled: flag(true)})
	c.do(ipc.Request{Op: ipc.OpSeek, Seq: 10, ReplayTick: u32(in)})
	c.do(ipc.Request{Op: ipc.OpPlay, Seq: 11})
	envs = c.claim(50)
	loops := 0
	for _, e := range envs {
		if e.ReplayTick < in || e.ReplayTick > in+20 {
			t.Fatalf("replay tick %d outside the loop", e.ReplayTick)
		}
		if e.Flags&ipc.RecordLoop != 0 {
			loops++
			if e.ReplayTick != in {
				t.Fatal("loop jumped elsewhere")
			}
		}
	}
	if loops < 2 {
		t.Fatalf("%d loops", loops)
	}
	c.same(0)
	c.do(ipc.Request{Op: ipc.OpSetLoop, Seq: 12, Enabled: flag(false)})

	// Lock-step export: nothing is produced unless stepped.
	c.do(ipc.Request{Op: ipc.OpSetExport, Seq: 13, Enabled: flag(true)})
	c.pump()
	if st := c.sess.Status(); st.Unread != 0 {
		t.Fatalf("export queued %d", st.Unread)
	}
	c.do(ipc.Request{Op: ipc.OpStep, Seq: 14, Count: 1})
	if envs = c.claim(4); len(envs) != 1 {
		t.Fatalf("export step produced %d", len(envs))
	}
	c.do(ipc.Request{Op: ipc.OpSetExport, Seq: 15, Enabled: flag(false)})

	// Stale Collab commands are ignored.
	rep = c.sess.Handle(&ipc.Request{Op: ipc.OpSeek, Seq: 3, ReplayTick: u32(10)}, nil)
	if !rep.OK || !rep.Stale {
		t.Fatal("stale seek applied")
	}
	rep = c.sess.Handle(&ipc.Request{Op: ipc.OpSeek, Seq: 1, Epoch: 1, ReplayTick: u32(90000)}, nil)
	if !rep.OK || rep.Stale {
		t.Fatal("new epoch rejected")
	}
	c.claim(1)
	c.same(0)
	t.Logf("%d records, %+v", c.records, *c.sess.Status())
}

// TestSeekBeforeAttach keeps a seek until the game attaches the stream.
func TestSeekBeforeAttach(t *testing.T) {
	ix := testdemo.Index(t)
	live, err := microdemo.NewLive(ix, microdemo.LiveOptions{IdleTicks: 320, StripMessages: stream.StripMessages})
	if err != nil {
		t.Fatal(err)
	}
	defer live.Close()
	stub, err := live.WriteStub(filepath.Join(t.TempDir(), "s.dem"))
	if err != nil {
		t.Fatal(err)
	}
	words := make([]uint64, ipc.Size(8<<20)/8)
	mem := unsafe.Slice((*byte)(unsafe.Pointer(&words[0])), len(words)*8)
	ring, _ := ipc.Init(mem, 8<<20, ipc.Meta{})
	sess, _ := stream.New(ix, live, ring, stream.DefaultOptions)
	rep := sess.Handle(&ipc.Request{Op: ipc.OpSeek, Seq: 1, ReplayTick: u32(30000)}, nil)
	if !rep.OK || !rep.Pending {
		t.Fatal("seek before attach")
	}
	if _, _, ok := ring.Claim(); ok {
		t.Fatal("record before attach")
	}
	ring.SimulateAttach(uint64(stub.Marks[5].End), 5)
	sess.Pump()
	env, _, ok := ring.Claim()
	if !ok || env.ReplayTick != 30000 || env.ServerTick != stub.Base+6 {
		t.Fatalf("pending seek: %+v", env)
	}
}

// TestAttachSyncFullFrame checks that the first record after the swap is a non-delta frame
// that brings the client to the replay, and that deltas follow it.
func TestAttachSyncFullFrame(t *testing.T) {
	c := newClient(t, 320, 100)
	c.do(ipc.Request{Op: ipc.OpPlay, Seq: 1, Rate: 1})
	envs := c.claim(1)
	if len(envs) != 1 || c.full != 1 || envs[0].ServerTick != microdemo.LiveBase(c.ix)+101 {
		t.Fatalf("attach sync: %d records, %d full frames", len(envs), c.full)
	}
	c.same(0)
	envs = c.claim(32)
	if len(envs) != 32 || c.full != 1 {
		t.Fatalf("after sync: %d records, %d full frames", len(envs), c.full)
	}
	c.same(0)
}

// TestFullSeek checks seeks that send a non-delta frame, with and without a filter, and that
// delta seeks and playback continue from them.
func TestFullSeek(t *testing.T) {
	c := newClient(t, 320, 50)
	rep := c.do(ipc.Request{Op: ipc.OpSeek, Seq: 1, ReplayTick: u32(60000), Full: true})
	res := rep.Seek.(*stream.SeekResult)
	if !res.Full || res.ServerTick != c.server+1 {
		t.Fatalf("full seek: %+v, client holds %d", res, c.server)
	}
	if envs := c.claim(4); len(envs) != 4 || c.full != 1 || envs[0].Flags&ipc.RecordSeek == 0 || envs[1].Flags&ipc.RecordIdle == 0 {
		t.Fatalf("full seek: %d records, %d full frames", len(envs), c.full)
	}
	c.same(0)
	c.do(ipc.Request{Op: ipc.OpPlay, Seq: 2, Rate: 1})
	if envs := c.claim(40); len(envs) != 40 {
		t.Fatalf("play after full seek: %d records", len(envs))
	}
	c.same(0)
	// A delta seek after the full frame.
	c.do(ipc.Request{Op: ipc.OpSeek, Seq: 3, ReplayTick: u32(15000)})
	c.claim(20)
	c.same(0)
	// A filter, then a full seek under it: the full frame leaves the hidden classes out.
	c.do(ipc.Request{Op: ipc.OpSetFilter, Seq: 4, HideMask: u32(2)})
	c.claim(10)
	c.do(ipc.Request{Op: ipc.OpSeek, Seq: 5, ReplayTick: u32(45000), Full: true})
	c.claim(20)
	c.same(2)
	if c.full < 2 {
		t.Fatalf("%d full frames", c.full)
	}
}

// TestCommandsRefillLead checks that every command that discards or adds records leaves a
// full lead in the ring before it replies, without waiting for the pump: the client reads
// the command's record and the records behind it at once.
func TestCommandsRefillLead(t *testing.T) {
	c := newClient(t, 320, 100)
	c.noPump = true
	lead := stream.DefaultOptions.Lead
	idleLead := stream.DefaultOptions.IdleLead
	ready := func(what string, want int) {
		t.Helper()
		if st := c.sess.Status(); st.Unread != want {
			t.Fatalf("%s: %d unread records, want %d", what, st.Unread, want)
		}
	}

	// Paused seek: the seek record, then IdleLead-1 idle keepalives at the target.
	c.do(ipc.Request{Op: ipc.OpSeek, Seq: 1, ReplayTick: u32(30000)})
	ready("paused seek", idleLead)
	envs := c.claim(idleLead)
	if envs[0].Flags&ipc.RecordSeek == 0 || envs[0].ReplayTick != 30000 {
		t.Fatalf("paused seek: %+v", envs[0])
	}
	for _, e := range envs[1:] {
		if e.Flags&ipc.RecordIdle == 0 || e.ReplayTick != 30000 {
			t.Fatalf("paused seek keepalive: %+v", e)
		}
	}
	c.same(0)

	// Paused step: the stepped ticks, then keepalives.
	c.do(ipc.Request{Op: ipc.OpStep, Seq: 2, Count: 2})
	ready("paused step", idleLead)
	envs = c.claim(idleLead)
	if envs[0].Flags&ipc.RecordStep == 0 || envs[1].ReplayTick != 30002 || envs[2].Flags&ipc.RecordIdle == 0 {
		t.Fatalf("paused step: %+v", envs[:3])
	}
	c.same(0)

	// Paused filter: the filter record, then keepalives.
	c.do(ipc.Request{Op: ipc.OpSetFilter, Seq: 3, HideMask: u32(uint32(index.Trooper))})
	ready("paused filter", idleLead)
	envs = c.claim(idleLead)
	if envs[0].Flags&ipc.RecordFilter == 0 || envs[1].Flags&ipc.RecordIdle == 0 {
		t.Fatalf("paused filter: %+v", envs[:2])
	}
	c.same(index.Trooper)
	c.do(ipc.Request{Op: ipc.OpSetFilter, Seq: 4, HideMask: u32(0)})
	ready("paused filter off", idleLead)
	c.claim(idleLead)
	c.same(0)

	// Play: replay ticks are queued before the reply.
	c.do(ipc.Request{Op: ipc.OpPlay, Seq: 5, Rate: 1})
	ready("play", lead)
	envs = c.claim(lead)
	for _, e := range envs {
		if e.Flags&ipc.RecordIdle != 0 {
			t.Fatalf("play queued an idle record: %+v", e)
		}
	}
	c.same(0)

	// Seek while playing: the seek record and the ticks after it.
	c.sess.Pump()
	c.do(ipc.Request{Op: ipc.OpSeek, Seq: 6, ReplayTick: u32(45000)})
	ready("playing seek", lead)
	envs = c.claim(lead)
	if envs[0].ReplayTick != 45000 || envs[lead-1].ReplayTick != 45000+uint32(lead-1) {
		t.Fatalf("playing seek: first %d, last %d", envs[0].ReplayTick, envs[lead-1].ReplayTick)
	}
	c.same(0)

	// Pause: keepalives replace the discarded playback lead.
	c.do(ipc.Request{Op: ipc.OpPause, Seq: 7})
	ready("pause", idleLead)
	for _, e := range c.claim(idleLead) {
		if e.Flags&ipc.RecordIdle == 0 {
			t.Fatalf("pause queued a tick: %+v", e)
		}
	}
	c.same(0)
	if st := c.sess.Status(); st.Stalls != 0 {
		t.Fatalf("%d stalls", st.Stalls)
	}
}

// snapCounters reads every snap counter of the client's live entities.
func (c *client) snapCounters() map[snapKey]uint64 {
	c.t.Helper()
	out := map[snapKey]uint64{}
	for i, e := range c.pl.State.Ents {
		if e == nil || !e.Active {
			continue
		}
		if err := e.Load(); err != nil {
			c.t.Fatal(err)
		}
		for _, sc := range entity.SnapCounters(e.Class) {
			if v, ok := e.Fields.Get(sc.Path); ok {
				out[snapKey{int32(i), e.Serial, e.Class.ID, sc.Path}] = v.W
			}
		}
	}
	return out
}

type snapKey struct {
	index  int32
	serial uint32
	class  int32
	path   s2.Path
}

// TestConsecutiveSnapsMoveCounters: snapped seeks back and forth between two ticks move
// every bumped counter on each seek, although the replay holds the same values at both
// ends each time. Unread keepalives are discarded between seeks, so the client-held values
// also come back through a rewind.
func TestConsecutiveSnapsMoveCounters(t *testing.T) {
	c := newClient(t, 64, 10)
	const a, b = 30000, 30640
	seek := func(seq, tick uint32) map[snapKey]uint64 {
		t.Helper()
		res := c.skipFlush(c.do(ipc.Request{Op: ipc.OpSeek, Seq: seq, ReplayTick: u32(tick)}))
		if envs := c.claim(1); envs[0].ReplayTick != tick || envs[0].Flags&ipc.RecordSeek == 0 {
			t.Fatalf("seek to %d: %+v", tick, envs)
		}
		if c.lastDemo != res.DemoTick {
			t.Fatalf("seek to %d framed at demo tick %d, reported %d", tick, c.lastDemo, res.DemoTick)
		}
		return c.snapCounters()
	}
	v0 := seek(1, a)
	steps := []map[snapKey]uint64{v0, seek(2, b), seek(3, a), seek(4, b), seek(5, a)}
	moved, repeated := 0, 0
	for k, x := range v0 {
		// Counters bumped by every seek: the entity moves between a and b.
		bumped := true
		for _, v := range steps[1:] {
			if _, ok := v[k]; !ok {
				bumped = false
			}
		}
		if !bumped || steps[1][k] == x {
			continue
		}
		moved++
		for i := 2; i < len(steps); i++ {
			if steps[i][k] == steps[i-1][k] {
				if repeated < 5 {
					t.Errorf("%+v: seek %d left %d unchanged", k, i, steps[i][k])
				}
				repeated++
			}
		}
	}
	if moved == 0 {
		t.Fatal("no entity moved between the two ticks")
	}
	if repeated > 0 {
		t.Fatalf("%d of %d moved counters did not change on a later seek", repeated, moved)
	}
	t.Logf("%d snap counters moved on every seek", moved)
}

// TestSeekingFlag: while a command has discarded the queued records, the ring carries
// FlagSeeking, so the client waits instead of reading an empty ring as a stall; the flag
// is gone once the command returns.
func TestSeekingFlag(t *testing.T) {
	c := newClient(t, 64, 10)
	c.do(ipc.Request{Op: ipc.OpSeek, Seq: 1, ReplayTick: u32(30000)})
	c.do(ipc.Request{Op: ipc.OpPlay, Seq: 2})
	c.claim(16)
	var bare, seeing atomic.Int64
	var inSeek atomic.Bool
	done := make(chan struct{})
	watched := make(chan struct{})
	go func() {
		defer close(watched)
		for {
			select {
			case <-done:
				return
			default:
			}
			if !inSeek.Load() {
				continue
			}
			flags := c.ring.Flags()
			if flags&ipc.FlagSeeking != 0 {
				seeing.Add(1)
			} else if c.ring.Unread() == 0 && c.ring.Flags()&ipc.FlagSeeking == 0 && inSeek.Load() {
				// Empty with the flag clear on both sides of the read.
				bare.Add(1)
			}
		}
	}()
	seq := uint32(3)
	for i, tick := range []uint32{60000, 2000, 45000, 30100} {
		c.pump()
		if c.ring.Unread() == 0 {
			t.Fatal("no lead queued before the seek")
		}
		inSeek.Store(true)
		rep := c.do(ipc.Request{Op: ipc.OpSeek, Seq: seq, ReplayTick: u32(tick)})
		inSeek.Store(false)
		seq++
		if c.ring.Flags()&ipc.FlagSeeking != 0 {
			t.Fatalf("seek %d left FlagSeeking set", i)
		}
		c.skipFlush(rep)
		if envs := c.claim(4); envs[0].ReplayTick != tick {
			t.Fatalf("seek %d landed on %d", i, envs[0].ReplayTick)
		}
		c.same(0)
	}
	c.do(ipc.Request{Op: ipc.OpPause, Seq: seq})
	close(done)
	<-watched
	if c.ring.Flags()&ipc.FlagSeeking != 0 {
		t.Fatal("pause left FlagSeeking set")
	}
	if n := bare.Load(); n > 0 {
		t.Fatalf("the ring was empty without FlagSeeking %d times during a seek", n)
	}
	t.Logf("FlagSeeking observed %d times", seeing.Load())
}

// loopStatus returns the status a reply carries.
func loopStatus(t *testing.T, rep *ipc.Reply) *stream.Status {
	t.Helper()
	st, ok := rep.Status.(*stream.Status)
	if !ok || st == nil {
		t.Fatal("reply carries no status")
	}
	return st
}

// loopRecords counts the loop jumps in envs and checks each lands on in.
func loopRecords(t *testing.T, envs []ipc.Envelope, in uint32) int {
	t.Helper()
	n := 0
	for _, e := range envs {
		if e.Flags&ipc.RecordLoop != 0 {
			n++
			if e.ReplayTick != in || e.Flags&ipc.RecordSeek == 0 {
				t.Fatalf("loop record %+v, want a seek to %d", e, in)
			}
		}
	}
	return n
}

// TestLoopRegion covers the In/Out loop region: validation, position arming, steps and
// lock-step export crossing Out linearly, enabling with the lead past Out, disabling,
// pausing, set before attach and stale requests.
func TestLoopRegion(t *testing.T) {
	const in, out = uint32(30000), uint32(30020)
	setLoop := func(seq, a, b uint32, on bool) ipc.Request {
		return ipc.Request{Op: ipc.OpSetLoop, Seq: seq, InTick: a, OutTick: b, Enabled: flag(on)}
	}
	cases := []struct {
		name string
		run  func(t *testing.T)
	}{
		{"rejects bad regions", func(t *testing.T) {
			c := newClient(t, 320, 100)
			want := loopStatus(t, c.do(setLoop(1, in, out, true)))
			if !want.LoopEnabled || want.LoopIn != in || want.LoopOut != out || !want.LoopArmed {
				t.Fatalf("set_loop: %+v", want)
			}
			bad := []ipc.Request{
				setLoop(2, out, out, true),
				setLoop(3, out, in, true),
				setLoop(4, in, c.ix.LastTick+1, true),
				{Op: ipc.OpSetLoop, Seq: 5, InTick: out, OutTick: in}, // enabled omitted means true
			}
			for _, req := range bad {
				rep := c.sess.Handle(&req, nil)
				if rep.OK {
					t.Fatalf("accepted %+v", req)
				}
				st := c.sess.Status()
				if st.LoopEnabled != want.LoopEnabled || st.LoopIn != want.LoopIn || st.LoopOut != want.LoopOut ||
					st.LoopArmed != want.LoopArmed || st.Records != want.Records {
					t.Fatalf("rejected %+v changed the loop: %+v", req, st)
				}
			}
			// Omitted enabled is true.
			st := loopStatus(t, c.do(ipc.Request{Op: ipc.OpSetLoop, Seq: 6, InTick: in + 1, OutTick: out + 1}))
			if !st.LoopEnabled || st.LoopIn != in+1 || st.LoopOut != out+1 {
				t.Fatalf("enabled omitted: %+v", st)
			}
			// Disabling accepts any ticks and keeps the region.
			st = loopStatus(t, c.do(setLoop(7, out, in, false)))
			if st.LoopEnabled || st.LoopIn != in+1 || st.LoopOut != out+1 {
				t.Fatalf("disable: %+v", st)
			}
		}},
		{"plays from in and loops", func(t *testing.T) {
			c := newClient(t, 320, 100)
			c.do(setLoop(1, in, out, true))
			c.do(ipc.Request{Op: ipc.OpSeek, Seq: 2, ReplayTick: u32(in)})
			c.do(ipc.Request{Op: ipc.OpPlay, Seq: 3})
			envs := c.claim(80)
			for _, e := range envs {
				if e.ReplayTick < in || e.ReplayTick > out {
					t.Fatalf("replay tick %d outside the loop", e.ReplayTick)
				}
			}
			if n := loopRecords(t, envs, in); n < 2 {
				t.Fatalf("%d loops", n)
			}
			c.same(0)
		}},
		{"seek past out disarms, seek before out re-arms", func(t *testing.T) {
			c := newClient(t, 320, 100)
			c.do(setLoop(1, in, out, true))
			st := loopStatus(t, c.do(ipc.Request{Op: ipc.OpSeek, Seq: 2, ReplayTick: u32(out + 30)}))
			if st.LoopArmed || !st.LoopEnabled {
				t.Fatalf("seek past out: %+v", st)
			}
			c.do(ipc.Request{Op: ipc.OpPlay, Seq: 3})
			envs := c.claim(64)
			prev := uint32(0)
			for _, e := range envs {
				if e.ReplayTick < prev || e.ReplayTick < out+30 {
					t.Fatalf("replay tick %d after %d", e.ReplayTick, prev)
				}
				prev = e.ReplayTick
			}
			if n := loopRecords(t, envs, in); n != 0 || prev <= out+40 {
				t.Fatalf("%d loops, last tick %d", n, prev)
			}
			rep := c.do(ipc.Request{Op: ipc.OpSeek, Seq: 4, ReplayTick: u32(in + 10)})
			c.skipFlush(rep)
			if st = loopStatus(t, rep); !st.LoopArmed {
				t.Fatalf("seek before out: %+v", st)
			}
			envs = c.claim(64)
			if loopRecords(t, envs, in) == 0 {
				t.Fatal("no loop after re-arming")
			}
			for _, e := range envs {
				if e.ReplayTick > out {
					t.Fatalf("replay tick %d past out", e.ReplayTick)
				}
			}
			c.same(0)
		}},
		{"seek before in plays into the region", func(t *testing.T) {
			c := newClient(t, 320, 100)
			c.do(setLoop(1, in, out, true))
			c.do(ipc.Request{Op: ipc.OpSeek, Seq: 2, ReplayTick: u32(in - 50)})
			c.do(ipc.Request{Op: ipc.OpPlay, Seq: 3})
			envs := c.claim(120)
			first := -1
			for i, e := range envs {
				if e.ReplayTick > out {
					t.Fatalf("replay tick %d past out", e.ReplayTick)
				}
				if e.Flags&ipc.RecordLoop != 0 && first < 0 {
					first = i
				}
			}
			if first < 0 || envs[first].ReplayTick != in || envs[first-1].ReplayTick != out {
				t.Fatalf("first loop at record %d", first)
			}
			prev := uint32(0)
			for _, e := range envs[:first] {
				if e.ReplayTick < prev {
					t.Fatalf("replay tick %d after %d before the first loop", e.ReplayTick, prev)
				}
				prev = e.ReplayTick
			}
			loopRecords(t, envs, in)
			c.same(0)
		}},
		{"step crosses out linearly", func(t *testing.T) {
			c := newClient(t, 320, 100)
			c.do(setLoop(1, in, out, true))
			c.do(ipc.Request{Op: ipc.OpSeek, Seq: 2, ReplayTick: u32(in + 10)})
			c.claim(stream.DefaultOptions.IdleLead)
			cur := c.replay
			n := out - cur + 5
			c.do(ipc.Request{Op: ipc.OpStep, Seq: 3, Count: n})
			envs := c.claim(int(n))
			for i, e := range envs {
				if e.Flags&ipc.RecordStep == 0 || e.ReplayTick != cur+uint32(i)+1 {
					t.Fatalf("step %d: %+v", i, e)
				}
			}
			if loopRecords(t, envs, in) != 0 || c.replay != out+5 {
				t.Fatalf("stepped to %d", c.replay)
			}
			if st := c.sess.Status(); st.StepQueue != 0 || st.Loops != 0 {
				t.Fatalf("after steps: %+v", st)
			}
			c.same(0)
		}},
		{"export crosses out linearly", func(t *testing.T) {
			c := newClient(t, 320, 100)
			c.do(setLoop(1, in, out, true))
			c.do(ipc.Request{Op: ipc.OpSeek, Seq: 2, ReplayTick: u32(in + 10)})
			c.claim(1)
			c.do(ipc.Request{Op: ipc.OpSetExport, Seq: 3, Enabled: flag(true)})
			cur := c.replay
			c.do(ipc.Request{Op: ipc.OpStep, Seq: 4, Count: 15})
			envs := c.claim(15)
			if len(envs) != 15 {
				t.Fatalf("export produced %d records", len(envs))
			}
			for i, e := range envs {
				if e.Flags&ipc.RecordLoop != 0 || e.ReplayTick != cur+uint32(i)+1 {
					t.Fatalf("export step %d: %+v", i, e)
				}
			}
			if c.replay <= out {
				t.Fatalf("export stopped at %d", c.replay)
			}
			c.do(ipc.Request{Op: ipc.OpSetExport, Seq: 5, Enabled: flag(false)})
			c.do(ipc.Request{Op: ipc.OpPlay, Seq: 6})
			envs = c.claim(64)
			if loopRecords(t, envs, in) == 0 {
				t.Fatal("no loop after export")
			}
			for _, e := range envs {
				if e.ReplayTick > out && e.Flags&ipc.RecordIdle == 0 {
					t.Fatalf("replay tick %d past out after export", e.ReplayTick)
				}
			}
			c.same(0)
		}},
		{"enable with the lead past out", func(t *testing.T) {
			c := newClient(t, 320, 100)
			c.do(ipc.Request{Op: ipc.OpSeek, Seq: 1, ReplayTick: u32(in)})
			c.do(ipc.Request{Op: ipc.OpPlay, Seq: 2})
			c.claim(16)
			c.pump()
			before := c.sess.Status()
			o := before.HandedReplayTick + 4
			if before.ProducedReplay < o {
				t.Fatalf("lead ends at %d, before out %d", before.ProducedReplay, o)
			}
			st := loopStatus(t, c.do(setLoop(3, o-12, o, true)))
			if st.Discarded <= before.Discarded || st.Unread != stream.DefaultOptions.Lead || !st.LoopArmed {
				t.Fatalf("enable past the lead: before %+v, after %+v", before, st)
			}
			envs := c.claim(64)
			for _, e := range envs {
				if e.ReplayTick > o {
					t.Fatalf("replay tick %d past out %d", e.ReplayTick, o)
				}
			}
			if loopRecords(t, envs, o-12) == 0 {
				t.Fatal("no loop")
			}
			c.same(0)
		}},
		{"disable mid-loop", func(t *testing.T) {
			c := newClient(t, 320, 100)
			c.do(setLoop(1, in, out, true))
			c.do(ipc.Request{Op: ipc.OpSeek, Seq: 2, ReplayTick: u32(in)})
			c.do(ipc.Request{Op: ipc.OpPlay, Seq: 3})
			if loopRecords(t, c.claim(50), in) == 0 {
				t.Fatal("no loop before disabling")
			}
			c.pump()
			before := c.sess.Status()
			st := loopStatus(t, c.do(setLoop(4, in, out, false)))
			if st.Records != before.Records || st.Discarded != before.Discarded || st.LoopEnabled ||
				st.LoopIn != in || st.LoopOut != out {
				t.Fatalf("disable: before %+v, after %+v", before, st)
			}
			envs := c.claim(100)
			if c.replay <= out+20 {
				t.Fatalf("playback stopped at %d", c.replay)
			}
			if st := c.sess.Status(); st.Loops != before.Loops {
				t.Fatalf("loops %d after disabling at %d (%d claimed)", st.Loops, before.Loops, len(envs))
			}
			c.same(0)
		}},
		{"paused never loops", func(t *testing.T) {
			c := newClient(t, 320, 100)
			c.do(setLoop(1, in, out, true))
			for i, tick := range []uint32{in + 10, out, out + 30} {
				c.do(ipc.Request{Op: ipc.OpSeek, Seq: uint32(2 + i), ReplayTick: u32(tick)})
				envs := c.claim(24)
				if envs[0].Flags&ipc.RecordSeek == 0 || envs[0].ReplayTick != tick {
					t.Fatalf("paused seek to %d: %+v", tick, envs[0])
				}
				for _, e := range envs[1:] {
					if e.Flags != ipc.RecordIdle || e.ReplayTick != tick {
						t.Fatalf("paused at %d produced %+v", tick, e)
					}
				}
			}
			if st := c.sess.Status(); st.Loops != 0 {
				t.Fatalf("%d loops while paused", st.Loops)
			}
			c.same(0)
		}},
		{"set before attach", func(t *testing.T) {
			ix := testdemo.Index(t)
			live, err := microdemo.NewLive(ix, microdemo.LiveOptions{IdleTicks: 320, StripMessages: stream.StripMessages})
			if err != nil {
				t.Fatal(err)
			}
			defer live.Close()
			stub, err := live.WriteStub(filepath.Join(t.TempDir(), "s.dem"))
			if err != nil {
				t.Fatal(err)
			}
			words := make([]uint64, ipc.Size(8<<20)/8)
			mem := unsafe.Slice((*byte)(unsafe.Pointer(&words[0])), len(words)*8)
			ring, _ := ipc.Init(mem, 8<<20, ipc.Meta{})
			sess, _ := stream.New(ix, live, ring, stream.DefaultOptions)
			for _, req := range []ipc.Request{
				setLoop(1, in, out, true),
				{Op: ipc.OpSeek, Seq: 2, ReplayTick: u32(in + 5)},
				{Op: ipc.OpPlay, Seq: 3},
			} {
				if rep := sess.Handle(&req, nil); !rep.OK {
					t.Fatalf("%s before attach: %s", req.Op, rep.Error)
				}
			}
			if st := sess.Status(); st.Attached || !st.LoopEnabled || st.LoopIn != in || st.LoopOut != out {
				t.Fatalf("before attach: %+v", st)
			}
			ring.SimulateAttach(uint64(stub.Marks[5].End), 5)
			var envs []ipc.Envelope
			for len(envs) < 80 {
				env, _, ok := ring.Claim()
				if !ok {
					if _, err := sess.Pump(); err != nil {
						t.Fatal(err)
					}
					continue
				}
				envs = append(envs, env)
			}
			if envs[0].ReplayTick != in+5 {
				t.Fatalf("pending seek: %+v", envs[0])
			}
			for _, e := range envs {
				if e.ReplayTick < in || e.ReplayTick > out {
					t.Fatalf("replay tick %d outside the loop", e.ReplayTick)
				}
			}
			if loopRecords(t, envs, in) < 2 {
				t.Fatal("loop set before attach was not honoured")
			}
		}},
		{"stale seq", func(t *testing.T) {
			c := newClient(t, 320, 100)
			want := loopStatus(t, c.do(setLoop(5, in, out, true)))
			req := setLoop(3, in+100, out+100, true)
			rep := c.sess.Handle(&req, nil)
			if !rep.OK || !rep.Stale {
				t.Fatalf("stale set_loop: %+v", rep)
			}
			st := loopStatus(t, rep)
			if st.LoopIn != want.LoopIn || st.LoopOut != want.LoopOut || st.LoopEnabled != want.LoopEnabled ||
				st.LoopArmed != want.LoopArmed || st.Records != want.Records {
				t.Fatalf("stale set_loop changed the loop: %+v", st)
			}
			req = setLoop(4, in, out, false)
			if rep := c.sess.Handle(&req, nil); !rep.Stale || !c.sess.Status().LoopEnabled {
				t.Fatal("stale disable applied")
			}
		}},
		{"resize drops queued loop jump", func(t *testing.T) {
			c := newClient(t, 320, 100)
			c.do(ipc.Request{Op: ipc.OpSeek, Seq: 1, ReplayTick: u32(out - 10)})
			c.claim(1)
			c.do(setLoop(2, in, out, true))
			c.do(ipc.Request{Op: ipc.OpPlay, Seq: 3, Rate: 1})
			c.pump()
			// Lead (32 ticks) has already crossed out and queued a RecordLoop back to in.
			if st := c.sess.Status(); st.Loops == 0 {
				t.Fatalf("expected queued wrap in lead, status=%+v", st)
			}
			// Extending out must discard the stale queued RecordLoop and play linearly past the old out.
			c.do(setLoop(4, in, out+40, true))
			envs := c.claim(20)
			for _, e := range envs {
				if e.Flags&ipc.RecordLoop != 0 {
					t.Fatalf("stale RecordLoop survived out extension: %+v", e)
				}
			}
			if envs[len(envs)-1].ReplayTick <= out {
				t.Fatalf("expected linear advance past old out %d, got %d", out, envs[len(envs)-1].ReplayTick)
			}
		}},
	}
	for _, tc := range cases {
		t.Run(tc.name, tc.run)
	}
}

func TestMatchClockAnchors(t *testing.T) {
	c := newClient(t, 320, 100)
	initAnchors := c.ring.MatchClockAnchors()
	if len(initAnchors) == 0 {
		t.Fatal("expected initial stub match clock anchor before seek")
	}
	c.do(ipc.Request{Op: ipc.OpSeek, Seq: 1, ReplayTick: u32(25000)})
	c.claim(1)
	c.do(ipc.Request{Op: ipc.OpSeek, Seq: 2, ReplayTick: u32(60000)})
	c.claim(1)
	anchors := c.ring.MatchClockAnchors()
	var sec25, sec60 float32
	var got25, got60 bool
	for _, a := range anchors {
		if a.ReplayTick == 25000 && a.Flags&ipc.MatchClockValid != 0 {
			sec25, got25 = a.Seconds, true
		}
		if a.ReplayTick == 60000 && a.Flags&ipc.MatchClockValid != 0 {
			sec60, got60 = a.Seconds, true
		}
	}
	if !got25 || !got60 {
		t.Fatalf("missing seek match clock anchors: %+v", anchors)
	}
	if !(sec60 > sec25+400 && sec25 > 100) {
		t.Fatalf("unexpected match clock progression: 25000=%.2fs 60000=%.2fs", sec25, sec60)
	}
}
