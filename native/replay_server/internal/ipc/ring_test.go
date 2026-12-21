package ipc

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"math"
	"sync/atomic"
	"testing"
	"unsafe"
)

func casU64(p *uint64, old, new uint64) bool { return atomic.CompareAndSwapUint64(p, old, new) }

func newRing(t *testing.T, capacity uint64) *Ring {
	t.Helper()
	words := make([]uint64, Size(capacity)/8)
	mem := unsafe.Slice((*byte)(unsafe.Pointer(&words[0])), len(words)*8)
	r, err := Init(mem, capacity, Meta{TickIntervalBits: 0x3c800000, TotalTicks: 1000, ServerPID: 7, StubBaseTick: 64000, StubName: "stub.dem", ReplayName: "match.dem"})
	if err != nil {
		t.Fatal(err)
	}
	return r
}

// TestLayout pins the header offsets shared with dolly_replay_stream.hpp.
func TestLayout(t *testing.T) {
	r := newRing(t, 4096)
	m := r.mem
	le := binary.LittleEndian
	if string(m[0:8]) != Magic || le.Uint32(m[8:]) != 1 || le.Uint32(m[12:]) != 4096 ||
		le.Uint64(m[16:]) != 4096 || le.Uint64(m[24:]) != 4096 {
		t.Fatal("fixed header fields")
	}
	if le.Uint32(m[84:]) != 0x3c800000 || le.Uint32(m[88:]) != 1000 || le.Uint32(m[108:]) != 7 || le.Uint32(m[124:]) != 64000 {
		t.Fatal("meta fields")
	}
	for _, off := range []int{64, 68, 92, 104, 140, 144} {
		if le.Uint32(m[off:]) != NoTick {
			t.Fatalf("offset %d should start unset", off)
		}
	}
	if string(m[256:264]) != "stub.dem" || m[264] != 0 {
		t.Fatal("stub name")
	}
	if string(m[768:777]) != "match.dem" || m[777] != 0 {
		t.Fatal("replay name")
	}
	want := map[string]int{"write_pos": offWritePos, "read_pos": offReadPos, "ring_generation": offRingGeneration,
		"cancel_generation": offCancelGeneration, "handed_server_tick": offHandedServerTick,
		"active_replay_tick": offActiveReplayTick, "active_replay_time_bits": offActiveReplayTime,
		"active_seek_seq": offActiveSeekSeq, "state_flags": offStateFlags, "tick_interval_bits": offTickInterval,
		"total_ticks": offTotalTicks, "handed_demo_tick": offHandedDemoTick, "attach_stub_offset": offAttachStubOffset,
		"attach_demo_tick": offAttachDemoTick, "server_pid": offServerPID, "stall_count": offStallCount,
		"records_handed": offRecordsHanded, "client_status": offClientStatus, "stub_base_tick": offStubBaseTick,
		"short_reads": offShortReads, "refused_seeks": offRefusedSeeks, "unexpected_calls": offUnexpectedCalls,
		"executed_demo_tick": offExecutedDemo, "executed_server_tick": offExecutedServer}
	pinned := map[string]int{"write_pos": 32, "read_pos": 40, "ring_generation": 48, "cancel_generation": 56,
		"handed_server_tick": 64, "active_replay_tick": 68, "active_replay_time_bits": 72, "active_seek_seq": 76,
		"state_flags": 80, "tick_interval_bits": 84, "total_ticks": 88, "handed_demo_tick": 92,
		"attach_stub_offset": 96, "attach_demo_tick": 104, "server_pid": 108, "stall_count": 112,
		"records_handed": 116, "client_status": 120, "stub_base_tick": 124,
		"short_reads": 128, "refused_seeks": 132, "unexpected_calls": 136,
		"executed_demo_tick": 140, "executed_server_tick": 144}
	for k, v := range pinned {
		if want[k] != v {
			t.Errorf("%s at %d, want %d", k, want[k], v)
		}
	}
	if r.ShortReads() != 0 || r.RefusedSeeks() != 0 || r.UnexpectedCalls() != 0 {
		t.Fatal("diagnostic counters should start at zero")
	}
	le.PutUint32(m[128:], 3)
	le.PutUint32(m[132:], 5)
	le.PutUint32(m[136:], 7)
	if r.ShortReads() != 3 || r.RefusedSeeks() != 5 || r.UnexpectedCalls() != 7 {
		t.Fatal("diagnostic counters")
	}
	if r.ExecutedDemoTick() != NoTick || r.ExecutedServerTick() != NoTick {
		t.Fatal("executed ticks should start unset")
	}
	le.PutUint32(m[140:], 11)
	le.PutUint32(m[144:], 64011)
	if r.ExecutedDemoTick() != 11 || r.ExecutedServerTick() != 64011 {
		t.Fatal("executed ticks")
	}
	if _, err := Open(m); err != nil {
		t.Fatal(err)
	}
	if offMatchClockSeq != 1280 || offMatchClockCount != 1284 || offMatchClockAnchors != 1296 {
		t.Fatal("match clock offsets drifted")
	}
	if got := r.MatchClockAnchors(); len(got) != 0 {
		t.Fatalf("match clock anchors should start empty, got %d", len(got))
	}
	r.PublishMatchClock(25000, 300.5, MatchClockValid, true)
	// Same linear segment (10 ticks later at 1/64s) should not add a new slot when unforced.
	r.PublishMatchClock(25010, float32(300.5+10.0/64.0), MatchClockValid, false)
	if got := r.MatchClockAnchors(); len(got) != 1 || got[0].ReplayTick != 25000 || math.Abs(float64(got[0].Seconds-300.5)) > 1e-4 {
		t.Fatalf("linear segment should reuse anchor, got %+v", got)
	}
	// Pause boundary starts a new anchor even when unforced.
	r.PublishMatchClock(25020, float32(300.5+20.0/64.0), MatchClockValid|MatchClockPaused, false)
	if got := r.MatchClockAnchors(); len(got) != 2 || got[1].ReplayTick != 25020 || got[1].Flags&MatchClockPaused == 0 {
		t.Fatalf("pause transition should add anchor, got %+v", got)
	}
	// Forced seek pins an anchor at the seek tick.
	r.PublishMatchClock(60000, 847.375, MatchClockValid, true)
	if got := r.MatchClockAnchors(); len(got) != 3 || got[2].ReplayTick != 60000 {
		t.Fatalf("forced seek should add anchor, got %+v", got)
	}
}

func payload(i int) []byte {
	return bytes.Repeat([]byte{byte(i)}, 100+i*37%500)
}

// TestWrapAround writes far more than the capacity through the ring.
func TestWrapAround(t *testing.T) {
	r := newRing(t, 4096)
	next := 0
	for i := 0; i < 2000; i++ {
		frame := Frame(nil, 7, uint32(i), payload(i))
		_, err := r.Write(Envelope{ServerTick: 64000 + uint32(i), ReplayTick: uint32(i)}, frame)
		if err == ErrFull {
			env, got, ok := r.Claim()
			if !ok {
				t.Fatal("full ring with nothing to claim")
			}
			if env.ServerTick != 64000+uint32(next) || !bytes.Equal(got, Frame(nil, 7, uint32(next), payload(next))) {
				t.Fatalf("record %d corrupted", next)
			}
			next++
			i--
			continue
		}
		if err != nil {
			t.Fatal(err)
		}
	}
	for {
		env, got, ok := r.Claim()
		if !ok {
			break
		}
		if env.ReplayTick != uint32(next) || !bytes.Equal(got, Frame(nil, 7, uint32(next), payload(next))) {
			t.Fatalf("record %d corrupted", next)
		}
		next++
	}
	if next != 2000 || r.WritePos() <= 4096*10 {
		t.Fatalf("claimed %d records, write_pos %d", next, r.WritePos())
	}
	if r.HandedServerTick() != 64000+1999 || r.RecordsHanded() != 2000 || r.HandedDemoTick() != 1999 {
		t.Fatal("client publication")
	}
}

// TestDiscardKeepsClaimed checks a seek discards exactly the unread records.
func TestDiscardKeepsClaimed(t *testing.T) {
	r := newRing(t, 1<<16)
	var ends []uint64
	for i := 0; i < 5; i++ {
		end, err := r.Write(Envelope{ServerTick: uint32(100 + i)}, Frame(nil, 7, uint32(i), payload(i)))
		if err != nil {
			t.Fatal(err)
		}
		ends = append(ends, end)
	}
	r.Claim()
	r.Claim()
	from := r.Discard(9)
	if from != ends[1] || r.ReadPos() != r.WritePos() || r.Generation() != 1 {
		t.Fatalf("discard from %d, want %d", from, ends[1])
	}
	if _, _, ok := r.Claim(); ok {
		t.Fatal("discarded record claimed")
	}
	if r.HandedServerTick() != 101 {
		t.Fatal("handed tick moved")
	}
	// A record written after the discard is next.
	r.Write(Envelope{ServerTick: 102, SeekSeq: 9, Flags: RecordSeek}, Frame(nil, 7, 2, nil))
	env, _, ok := r.Claim()
	if !ok || env.ServerTick != 102 || env.SeekSeq != 9 || env.Flags != RecordSeek {
		t.Fatal("seek record")
	}
	if r.Discard(10) != r.ReadPos() || r.Generation() != 1 {
		t.Fatal("empty discard must not count")
	}
}

// TestClaimLosesRace models a discard landing between the consumer's copy and its commit:
// the CAS fails and the record is never handed.
func TestClaimLosesRace(t *testing.T) {
	r := newRing(t, 4096)
	r.Write(Envelope{ServerTick: 5}, Frame(nil, 7, 1, payload(1)))
	rp := r.ReadPos()
	r.Discard(1)
	// The consumer's commit for the copy it made at rp.
	if casU64(r.u64(offReadPos), rp, rp+Footprint(len(Frame(nil, 7, 1, payload(1))))) {
		t.Fatal("stale commit succeeded")
	}
	if r.HandedServerTick() != NoTick {
		t.Fatal("record handed")
	}
}

func TestFrame(t *testing.T) {
	for _, n := range []int{0, 1, 127, 128, 300000} {
		b := Frame(nil, 7|64, 1<<20, make([]byte, n))
		cmd, tick, off, err := ParseFrameHeader(b)
		if err != nil || cmd != 71 || tick != 1<<20 || len(b)-off != n {
			t.Fatal(fmt.Sprint(n, err))
		}
	}
	if _, _, _, err := ParseFrameHeader([]byte{7, 1, 5, 0}); err == nil {
		t.Fatal("short payload accepted")
	}
}

func TestRecordTooLarge(t *testing.T) {
	r := newRing(t, 4096)
	if _, err := r.Write(Envelope{}, make([]byte, 5000)); err == nil || err == ErrFull {
		t.Fatal("oversized record")
	}
}
