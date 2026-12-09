package microdemo_test

import (
	"fmt"
	"math/rand/v2"
	"path/filepath"
	"testing"

	"dolly/replay_server/internal/microdemo"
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
