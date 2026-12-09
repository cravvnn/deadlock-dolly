package microdemo_test

import (
	"bytes"
	"fmt"
	"math/rand/v2"
	"path/filepath"
	"slices"
	"testing"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/microdemo"
	"dolly/replay_server/internal/sounds"
	"dolly/replay_server/internal/testdemo"
)

func run(t *testing.T, opt microdemo.Options) {
	t.Helper()
	ix := testdemo.Index(t)
	rep, err := microdemo.Write(ix, opt)
	if err != nil {
		t.Fatal(err)
	}
	c, err := microdemo.Verify(ix, opt, 16)
	if err != nil {
		t.Fatal(err)
	}
	n, err := microdemo.StockParse(opt.Out)
	if err != nil {
		t.Fatalf("s2replay: %v", err)
	}
	t.Logf("%d ticks, %d bytes, %d entity ops; %d ticks compared, %d rebased, %d pose tick bytes, %d snapped, %d pending; s2replay %d messages",
		rep.Ticks, rep.Bytes, rep.EntityOps, c.Checked, c.Rebased, c.PoseTicks, c.Snapped, c.Pending, n)
	for _, m := range c.Mismatches {
		t.Error(m)
	}
	if c.MismatchCount > 0 {
		t.Fatalf("%d mismatches", c.MismatchCount)
	}
	if opt.Rebase != 0 && c.PoseTicks == 0 {
		t.Fatal("no pose recipe tick was checked")
	}
}

// TestCases are the manual parity cases.
func TestCases(t *testing.T) {
	dir := t.TempDir()
	cases := []struct {
		name string
		opt  microdemo.Options
	}{
		{"a_identity", microdemo.Options{}},
		{"b_strip", microdemo.Options{Strip: true}},
		{"c_rebase", microdemo.Options{Rebase: 6400}},
		{"d_keyframes", microdemo.Options{KeyframeEvery: 64}},
		{"e_jump", microdemo.Options{Jump: &microdemo.Jump{At: 640, To: 60000}}},
		{"f_jump_full", microdemo.Options{Jump: &microdemo.Jump{At: 640, To: 60000, Full: true}}},
		{"g_jump_full_strip", microdemo.Options{Strip: true, Jump: &microdemo.Jump{At: 640, To: 15000, Full: true}}},
		// Pose recipe ticks under a LiveBase-sized shift, across deltas, DEM_FullPacket
		// keyframes and both kinds of jump.
		{"h_rebase_pose_keyframes_jump", microdemo.Options{Rebase: 147470, KeyframeEvery: 64, Jump: &microdemo.Jump{At: 640, To: 60000}}},
		{"i_rebase_pose_jump_full", microdemo.Options{Rebase: 147470, Jump: &microdemo.Jump{At: 640, To: 15000, Full: true}}},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			opt := tc.opt
			opt.Out = filepath.Join(dir, tc.name+".dem")
			opt.Start, opt.Ticks = 30000, 1280
			run(t, opt)
		})
	}
}

// TestRandom writes short micro-demos with random options anywhere in the replay.
func TestRandom(t *testing.T) {
	if testing.Short() {
		t.Skip("random sweep")
	}
	ix := testdemo.Index(t)
	dir := t.TempDir()
	rng := rand.New(rand.NewPCG(16, 16))
	for i := 0; i < 24; i++ {
		opt := microdemo.Options{
			Out:                filepath.Join(dir, fmt.Sprintf("r%d.dem", i)),
			Start:              rng.Uint32N(ix.LastTick - 400),
			Ticks:              192 + rng.Uint32N(192),
			Strip:              rng.IntN(2) == 0,
			OmitNonTransmitted: rng.IntN(4) == 0,
		}
		if rng.IntN(2) == 0 {
			offset := ix.Keyframes[0].ServerTick - ix.Keyframes[0].Tick
			minRebase := -(int64(opt.Start) + int64(offset) - 1)
			r := int64(rng.IntN(40000)) - 20000
			if r < minRebase {
				r = minRebase
			}
			opt.Rebase = int32(r)
		}
		if rng.IntN(3) == 0 {
			opt.KeyframeEvery = 32 << rng.IntN(3)
		}
		if rng.IntN(3) > 0 {
			opt.Jump = &microdemo.Jump{At: 1 + rng.Uint32N(opt.Ticks-1), To: rng.Uint32N(ix.LastTick - 400), Full: rng.IntN(2) == 0}
		}
		t.Run(fmt.Sprintf("%d_start%d", i, opt.Start), func(t *testing.T) { run(t, opt) })
	}
}

func TestRejectsInvalidRebase(t *testing.T) {
	ix := testdemo.Index(t)
	_, err := microdemo.Write(ix, microdemo.Options{
		Out:    filepath.Join(t.TempDir(), "bad.dem"),
		Start:  100,
		Ticks:  64,
		Rebase: -100000,
	})
	if err == nil {
		t.Fatal("expected error for negative server_start_tick underflow")
	}
}

// liveAt writes a stub at start and attaches right after its opening packet.
func liveAt(t *testing.T, start uint32) *microdemo.Live {
	t.Helper()
	ix := testdemo.Index(t)
	l, err := microdemo.NewLive(ix, microdemo.LiveOptions{Start: start, IdleTicks: 4})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(l.Close)
	stub, err := l.WriteStub(filepath.Join(t.TempDir(), "stub.dem"))
	if err != nil {
		t.Fatal(err)
	}
	if err := l.Attach(stub.Base); err != nil {
		t.Fatal(err)
	}
	return l
}

func messages(t *testing.T, r microdemo.Record) []demofile.Message {
	t.Helper()
	pkt := &protocol.CDemoPacket{}
	if err := pkt.UnmarshalVT(r.Payload); err != nil {
		t.Fatal(err)
	}
	msgs, err := demofile.Messages(pkt.GetData(), nil)
	if err != nil {
		t.Fatal(err)
	}
	return msgs
}

func next(t *testing.T, l *microdemo.Live) microdemo.Record {
	t.Helper()
	r, ok, err := l.Next()
	if err != nil || !ok {
		t.Fatalf("next: %v %v", ok, err)
	}
	return r
}

// soundGuids returns the guids a message starts or stops.
func soundGuids(t *testing.T, m demofile.Message) (started, stoppedGuid int32) {
	t.Helper()
	switch m.Kind {
	case sounds.KindStart:
		x := &protocol.CMsgSosStartSoundEvent{}
		if err := x.UnmarshalVT(m.Data); err != nil {
			t.Fatal(err)
		}
		return x.GetSoundeventGuid(), 0
	case sounds.KindParticipantStart:
		x := &protocol.CCitadelUserMsg_ParticipantStartSoundEvent{}
		if err := x.UnmarshalVT(m.Data); err != nil {
			t.Fatal(err)
		}
		return x.GetEvent().GetSoundeventGuid(), 0
	case sounds.KindStop:
		x := &protocol.CMsgSosStopSoundEvent{}
		if err := x.UnmarshalVT(m.Data); err != nil {
			t.Fatal(err)
		}
		return 0, x.GetSoundeventGuid()
	}
	return 0, 0
}

// TestLiveSoundTeardown: a seek stops the sound events the stream started and has not
// stopped (as many as the tracked set holds); after it, stops and parameter updates of
// events started before it are not sent. A rewind restores the tracked set, so the
// repeated seek stops the same events.
func TestLiveSoundTeardown(t *testing.T) {
	l := liveAt(t, 30000)
	live := map[int32]bool{}
	ever := map[int32]bool{}
	starts := 0
	for i := 0; i < 640; i++ {
		for _, m := range messages(t, next(t, l)) {
			s, e := soundGuids(t, m)
			if s != 0 {
				starts++
				live[s], ever[s] = true, true
			}
			if e != 0 {
				if !ever[e] {
					t.Fatalf("stop of guid %d the client never started", e)
				}
				delete(live, e)
			}
		}
	}
	if starts == 0 {
		t.Skip("no sound events in the window")
	}
	before := l.Snapshot()
	jumpStops := func(r microdemo.Record) []int32 {
		var out []int32
		for _, m := range messages(t, r) {
			if _, e := soundGuids(t, m); e != 0 {
				out = append(out, e)
			}
		}
		return out
	}
	r, err := l.Seek(60000, true, false)
	if err != nil {
		t.Fatal(err)
	}
	got := jumpStops(r)
	seen := map[int32]bool{}
	for _, g := range got {
		if !live[g] || seen[g] {
			t.Fatalf("seek stopped guid %d (live %v, repeated %v)", g, live[g], seen[g])
		}
		seen[g] = true
	}
	if want := min(len(live), sounds.DefaultCapacity); len(got) != want {
		t.Fatalf("seek stopped %d events, want %d", len(got), want)
	}
	t.Logf("%d sound starts, %d stopped by the seek", starts, len(got))
	// After the seek only events started since then may be stopped.
	since := map[int32]bool{}
	for i := 0; i < 320; i++ {
		for _, m := range messages(t, next(t, l)) {
			s, e := soundGuids(t, m)
			if s != 0 {
				since[s] = true
			}
			if e != 0 && !since[e] {
				t.Fatalf("stop of guid %d started before the seek", e)
			}
			if m.Kind == sounds.KindSetParams {
				x := &protocol.CMsgSosSetSoundEventParams{}
				if err := x.UnmarshalVT(m.Data); err != nil {
					t.Fatal(err)
				}
				if g := x.GetSoundeventGuid(); g != 0 && !since[g] {
					t.Fatalf("parameters of guid %d started before the seek", g)
				}
			}
		}
	}
	// Back to before the seek: the same events are live again and the same seek stops them.
	if err := l.Rewind(before); err != nil {
		t.Fatal(err)
	}
	r, err = l.Seek(60000, true, false)
	if err != nil {
		t.Fatal(err)
	}
	if again := jumpStops(r); !slices.Equal(again, got) {
		t.Fatalf("seek after rewind stopped %d events, want %d", len(again), len(got))
	}
	// The jump packet's net_Tick carries the host frame time of a real tick.
	for _, m := range messages(t, r) {
		if m.Kind == index.MsgTick {
			tick := &protocol.CNETMsg_Tick{}
			if err := tick.UnmarshalVT(m.Data); err != nil {
				t.Fatal(err)
			}
			if tick.GetHostUnfilteredFrametime() != 15625 {
				t.Fatalf("host_unfiltered_frametime %d", tick.GetHostUnfilteredFrametime())
			}
		}
	}
}

// TestRewindFromPreparedBase: a rewind that plays a prepared base forward to the snapshot
// lands on the same state as one that rebuilds it, so the next seek record is identical.
func TestRewindFromPreparedBase(t *testing.T) {
	l := liveAt(t, 30000)
	for i := 0; i < 40; i++ {
		next(t, l)
	}
	early := l.Snapshot()
	for i := 0; i < 23; i++ {
		next(t, l)
	}
	late := l.Snapshot()
	for i := 0; i < 8; i++ {
		next(t, l)
	}
	base, err := l.PrepareRewind(early)
	if err != nil {
		t.Fatal(err)
	}
	target, err := l.PrepareSeek(45000)
	if err != nil {
		t.Fatal(err)
	}
	if target.To() != 45000 {
		t.Fatalf("prepared %d", target.To())
	}
	if err := l.RewindFrom(late, base); err != nil {
		t.Fatal(err)
	}
	a, err := l.SeekPrepared(target, true, false)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := l.SeekPrepared(target, true, false); err == nil {
		t.Fatal("a prepared seek was used twice")
	}
	if err := l.Rewind(late); err != nil {
		t.Fatal(err)
	}
	b, err := l.Seek(45000, true, false)
	if err != nil {
		t.Fatal(err)
	}
	if a.ServerTick != b.ServerTick || a.ReplayTick != b.ReplayTick || !bytes.Equal(a.Payload, b.Payload) {
		t.Fatalf("seek after prepared rewind differs: %d/%d bytes", len(a.Payload), len(b.Payload))
	}
	// A base from another run of playback (before a seek) is not used.
	stale, err := l.PrepareRewind(early)
	if err != nil {
		t.Fatal(err)
	}
	after := l.Snapshot()
	if err := l.RewindFrom(after, stale); err != nil {
		t.Fatal(err)
	}
	c, err := l.Seek(45000, true, false)
	if err != nil {
		t.Fatal(err)
	}
	if err := l.Rewind(after); err != nil {
		t.Fatal(err)
	}
	d, err := l.Seek(45000, true, false)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(c.Payload, d.Payload) {
		t.Fatal("stale base changed the rewind")
	}
}
