package index_test

import (
	"io"
	"math/rand/v2"
	"os"
	"runtime"
	"sort"
	"testing"
	"time"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/testdemo"
)

// differences counts the entities and values on which got and want disagree, ignoring writes
// that would not change got (an explicit zero against an absent value).
func differences(t *testing.T, got, want *entity.State) int {
	t.Helper()
	ops, err := entity.Diff(got, want, entity.DiffOptions{})
	if err != nil {
		t.Fatal(err)
	}
	var d entity.Decoder
	var fl entity.Flat
	n := 0
	for _, op := range ops {
		if op.Cmd != entity.CmdUpdate {
			t.Logf("entity %d: cmd %d", op.Index, op.Cmd)
			n++
			continue
		}
		if fl, err = entity.Flatten(got.Ents[op.Index], fl, &d); err != nil {
			t.Fatal(err)
		}
		for _, ch := range op.Changes {
			v, ok := fl.Get(ch.Path)
			if ok && v.Equal(ch.Value) {
				continue
			}
			if l, _ := op.Class.Serializer.Resolve(ch.Path); !ok && l.Dec != nil && ch.Value.Equal(l.Dec.Zero()) {
				continue // an explicit zero against an absent value
			}
			if n < 5 {
				t.Logf("entity %d %s %s: %v (%v), want %v", op.Index, op.Class.Name, op.Class.Serializer.PathName(ch.Path), v, ok, ch.Value)
			}
			n++
		}
	}
	return n
}

func TestBuild(t *testing.T) {
	ix := testdemo.Index(t)
	s := ix.Stats
	t.Logf("build %v: %d records, %d messages, %d keyframes, %d segments, %d unique blobs (%d MB raw, %d MB compressed), %d particles, %d post-signon spawn group loads",
		s.Elapsed.Round(time.Millisecond), s.Records, s.Messages, s.Keyframes, len(ix.Segments), s.UniqueBlobs,
		s.BlobBytes>>20, s.ChunkBytes>>20, len(ix.Particles.Recs), s.SpawnGroupLoads)
	if want := int(ix.LastTick/ix.Stride) + 1; len(ix.Keyframes) != want {
		t.Fatalf("%d keyframes, want %d", len(ix.Keyframes), want)
	}
	for i, kf := range ix.Keyframes {
		if kf.Tick != uint32(i)*ix.Stride && kf.Tick != ix.LastTick {
			t.Fatalf("keyframe %d at tick %d", i, kf.Tick)
		}
	}
	// A spawn group loaded mid-match is not in the signon a seek replays from.
	if s.SpawnGroupLoads != 0 {
		t.Errorf("%d net_SpawnGroup_Load after signon; seeking across them is unsupported", s.SpawnGroupLoads)
	}
}

// TestStateAt compares restored states with a sequential decode of the whole replay.
func TestStateAt(t *testing.T) {
	ix := testdemo.Index(t)
	f, err := os.Open(ix.Path)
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
	pl := index.NewPlayer(sg)
	const every = 997
	next := uint32(every)
	checked, diffs := 0, 0
	check := func(tick uint32) {
		tg, err := ix.StateAt(tick)
		if err != nil {
			t.Fatal(err)
		}
		diffs += differences(t, pl.State, tg.State)
		checked++
	}
	var pending *demofile.Record
	for {
		rec, err := r.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatal(err)
		}
		// Check once every record of the previous tick is in.
		if pending != nil && rec.Tick != pending.Tick && rec.Tick != demofile.SignonTick && pending.Tick >= next {
			check(pending.Tick)
			next = pending.Tick + every
		}
		if rec.Kind == demofile.FullPacket {
			continue // as sequential playback
		}
		if err := pl.Apply(&rec); err != nil {
			t.Fatal(err)
		}
		pending = &rec
	}
	t.Logf("%d ticks compared, %d values differ", checked, diffs)
	// Full packets write a few zero-valued fields that delta playback never sent explicitly;
	// with zero and absent treated alike nothing may differ.
	if diffs != 0 {
		t.Fatalf("%d differences", diffs)
	}
}

func TestInMemoryDeltas(t *testing.T) {
	ix := testdemo.Index(t)
	mem, err := index.Build(ix.Path, index.Options{DeltasInMemory: true})
	if err != nil {
		t.Fatal(err)
	}
	defer mem.Close()
	rng := rand.New(rand.NewPCG(13, 13))
	for i := 0; i < 20; i++ {
		tick := rng.Uint32N(ix.LastTick + 1)
		a, err := ix.StateAt(tick)
		if err != nil {
			t.Fatal(err)
		}
		b, err := mem.StateAt(tick)
		if err != nil {
			t.Fatal(err)
		}
		if a.State.Hash() != b.State.Hash() || a.ServerTick != b.ServerTick {
			t.Fatalf("tick %d: file-backed and in-memory states differ", tick)
		}
	}
}

// TestMemory bounds the heap an index keeps.
func TestMemory(t *testing.T) {
	ix := testdemo.Index(t)
	runtime.GC()
	var ms runtime.MemStats
	runtime.ReadMemStats(&ms)
	t.Logf("heap %d MB after build (sys %d MB)", ms.HeapAlloc>>20, ms.Sys>>20)
	if ms.HeapAlloc > 300<<20 {
		t.Fatalf("heap %d MB exceeds 300 MB", ms.HeapAlloc>>20)
	}
	runtime.KeepAlive(ix)
}

func TestSeekLatency(t *testing.T) {
	ix := testdemo.Index(t)
	tg, err := ix.StateAt(0)
	if err != nil {
		t.Fatal(err)
	}
	m := index.NewMirror(tg, 0)
	rng := rand.New(rand.NewPCG(14, 14))
	var times []time.Duration
	for i := 0; i < 200; i++ {
		p, err := ix.PlanSeek(m, rng.Uint32N(ix.LastTick+1), index.SeekOptions{Hide: index.Strip, Snap: true})
		if err != nil {
			t.Fatal(err)
		}
		times = append(times, p.Timing.Total)
	}
	sort.Slice(times, func(i, j int) bool { return times[i] < times[j] })
	var sum time.Duration
	for _, d := range times {
		sum += d
	}
	t.Logf("seek x%d: avg %v, p50 %v, p95 %v, max %v", len(times), sum/time.Duration(len(times)),
		times[len(times)/2], times[len(times)*95/100], times[len(times)-1])
}

func BenchmarkBuild(b *testing.B) {
	path := testdemo.Path(b)
	for i := 0; i < b.N; i++ {
		ix, err := index.Build(path, index.Options{})
		if err != nil {
			b.Fatal(err)
		}
		ix.Close()
	}
}

func BenchmarkSeek(b *testing.B) {
	ix := testdemo.Index(b)
	tg, err := ix.StateAt(0)
	if err != nil {
		b.Fatal(err)
	}
	m := index.NewMirror(tg, 0)
	rng := rand.New(rand.NewPCG(15, 15))
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		if _, err := ix.PlanSeek(m, rng.Uint32N(ix.LastTick+1), index.SeekOptions{Hide: index.Strip, Snap: true}); err != nil {
			b.Fatal(err)
		}
	}
}
