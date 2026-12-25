package microdemo_test

import (
	"math/rand/v2"
	"path/filepath"
	"runtime"
	"sort"
	"testing"
	"time"

	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/microdemo"
	"dolly/replay_server/internal/testdemo"
)

func TestBaselineProfile(t *testing.T) {
	ix := testdemo.Index(t)
	l, err := microdemo.NewLive(ix, microdemo.LiveOptions{Start: 30000, IdleTicks: 4, Hide: index.Strip})
	if err != nil {
		t.Fatal(err)
	}
	defer l.Close()
	stub, err := l.WriteStub(filepath.Join(t.TempDir(), "stub.dem"))
	if err != nil {
		t.Fatal(err)
	}
	if err := l.Attach(stub.Base); err != nil {
		t.Fatal(err)
	}

	// 1. Warmup + measure 500 playback ticks + Snapshot() (what stream.Session does per tick)
	var nextDur, snapDur time.Duration
	var msBefore, msAfter runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&msBefore)
	for i := 0; i < 500; i++ {
		t0 := time.Now()
		if _, ok, err := l.Next(); err != nil || !ok {
			t.Fatalf("next %d: %v %v", i, ok, err)
		}
		t1 := time.Now()
		_ = l.Snapshot()
		t2 := time.Now()
		nextDur += t1.Sub(t0)
		snapDur += t2.Sub(t1)
	}
	runtime.ReadMemStats(&msAfter)
	t.Logf("PLAY x500: next_avg=%v snap_avg=%v total_alloc=%dKB/tick allocs=%.1f/tick",
		nextDur/500, snapDur/500, (msAfter.TotalAlloc-msBefore.TotalAlloc)/(500*1024),
		float64(msAfter.Mallocs-msBefore.Mallocs)/500.0)

	// 2. Measure 60 real Live.Seek calls (PrepareSeek + SeekPrepared, real Resend != nil!)
	rng := rand.New(rand.NewPCG(42, 42))
	prepTimes := make([]time.Duration, 0, 60)
	jumpTimes := make([]time.Duration, 0, 60)
	totTimes := make([]time.Duration, 0, 60)
	var prepSum, jumpSum, totSum time.Duration
	runtime.GC()
	runtime.ReadMemStats(&msBefore)
	for i := 0; i < 60; i++ {
		target := rng.Uint32N(ix.LastTick-1000) + 500
		t0 := time.Now()
		p, err := l.PrepareSeek(target)
		if err != nil {
			t.Fatal(err)
		}
		t1 := time.Now()
		if _, err := l.SeekPrepared(p, true, false); err != nil {
			t.Fatal(err)
		}
		t2 := time.Now()
		dp, dj, dt := t1.Sub(t0), t2.Sub(t1), t2.Sub(t0)
		prepTimes = append(prepTimes, dp)
		jumpTimes = append(jumpTimes, dj)
		totTimes = append(totTimes, dt)
		prepSum += dp
		jumpSum += dj
		totSum += dt
	}
	runtime.ReadMemStats(&msAfter)
	sort.Slice(prepTimes, func(i, j int) bool { return prepTimes[i] < prepTimes[j] })
	sort.Slice(jumpTimes, func(i, j int) bool { return jumpTimes[i] < jumpTimes[j] })
	sort.Slice(totTimes, func(i, j int) bool { return totTimes[i] < totTimes[j] })
	t.Logf("LIVE_SEEK x60: prep_avg=%v (p50=%v p95=%v) jump_avg=%v (p50=%v p95=%v) total_avg=%v (p50=%v p95=%v max=%v) alloc=%dKB/seek mallocs=%.0f/seek",
		prepSum/60, prepTimes[30], prepTimes[57],
		jumpSum/60, jumpTimes[30], jumpTimes[57],
		totSum/60, totTimes[30], totTimes[57], totTimes[59],
		(msAfter.TotalAlloc-msBefore.TotalAlloc)/(60*1024),
		float64(msAfter.Mallocs-msBefore.Mallocs)/60.0)

	// 3. Measure mergeTimeResync (via backward seek + PostSeekFlush + Idle)
	var resyncSum time.Duration
	resyncCount := 0
	for i := 0; i < 10; i++ {
		if _, err := l.Seek(120000, true, false); err != nil {
			t.Fatal(err)
		}
		if _, err := l.Seek(30000, true, false); err != nil {
			t.Fatal(err)
		}
		if _, ok, err := l.PostSeekFlush(120000); err != nil {
			t.Fatal(err)
		} else if ok {
			t0 := time.Now()
			if _, err := l.Idle(); err != nil {
				t.Fatal(err)
			}
			resyncSum += time.Since(t0)
			resyncCount++
		}
	}
	if resyncCount > 0 {
		t.Logf("RESYNC_IDLE x%d: avg=%v", resyncCount, resyncSum/time.Duration(resyncCount))
	}

	// 4. Bad-condition stress test: Snapshot() after 2048 fading particles + 512 active sounds
	// (simulates a 30+ minute match where fading map is saturated at maxFading=2048).
	if _, err := l.Seek(120000, true, false); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 640; i++ {
		if _, ok, err := l.Next(); err != nil || !ok {
			break
		}
	}
	runtime.GC()
	runtime.ReadMemStats(&msBefore)
	t0 := time.Now()
	for i := 0; i < 500; i++ {
		_ = l.Snapshot()
	}
	lateSnap := time.Since(t0)
	runtime.ReadMemStats(&msAfter)
	t.Logf("LATE_SNAPSHOT x500: avg=%v alloc=%dB/snap mallocs=%.1f/snap",
		lateSnap/500, (msAfter.TotalAlloc-msBefore.TotalAlloc)/500,
		float64(msAfter.Mallocs-msBefore.Mallocs)/500.0)
}
