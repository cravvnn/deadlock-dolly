package views

import (
	"bytes"
	"math"
	"os"
	"path/filepath"
	"testing"

	"dolly/replay_server/internal/bitio"
	"dolly/replay_server/internal/s2"
)

func TestBinaryRoundTrip(t *testing.T) {
	in := &Stream{
		TickRate:  64.0,
		FirstTick: 100,
		LastTick:  104,
		Tracks: []Track{
			{
				Slot:      3,
				PawnIndex: 257,
				FirstTick: 100,
				LastTick:  104,
				Samples: []Sample{
					{
						Tick:        100,
						Pitch:       -12.5,
						Yaw:         145.25,
						Roll:        0.5,
						VX:          180.0,
						VY:          -240.0,
						VZ:          0.0,
						GroundSpeed: 300.0,
						StateFlags:  StateAlive | StateOnGround | StateCameraValid,
					},
					{
						Tick:        102,
						Pitch:       -10.0,
						Yaw:         150.0,
						Roll:        0.0,
						VX:          0.0,
						VY:          0.0,
						VZ:          -50.0,
						GroundSpeed: 0.0,
						StateFlags:  StateAlive | StateCrouched | StateFired | StateCameraValid,
					},
					{
						Tick:        104,
						Pitch:       5.0,
						Yaw:         -175.0,
						Roll:        -1.25,
						VX:          60.0,
						VY:          80.0,
						VZ:          12.0,
						GroundSpeed: 100.0,
						StateFlags:  StateAlive | StateOnGround | StateAbilityCast | StateCameraValid,
					},
				},
				Events: []Event{
					{Tick: 102, Kind: EventWeaponFire},
					{Tick: 104, Kind: EventAbilityCast},
				},
			},
		},
	}

	var buf bytes.Buffer
	if err := WriteBinary(&buf, in); err != nil {
		t.Fatalf("WriteBinary: %v", err)
	}
	got, err := ReadBinary(&buf)
	if err != nil {
		t.Fatalf("ReadBinary: %v", err)
	}
	if got.TickRate != in.TickRate || got.FirstTick != in.FirstTick || got.LastTick != in.LastTick {
		t.Fatalf("header mismatch: got %+v want %+v", got, in)
	}
	if len(got.Tracks) != 1 {
		t.Fatalf("track count = %d, want 1", len(got.Tracks))
	}
	tr := got.Tracks[0]
	want := in.Tracks[0]
	if tr.Slot != want.Slot || tr.PawnIndex != want.PawnIndex || len(tr.Samples) != len(want.Samples) || len(tr.Events) != len(want.Events) {
		t.Fatalf("track header mismatch: got %+v want %+v", tr, want)
	}
	for i := range want.Samples {
		if tr.Samples[i] != want.Samples[i] {
			t.Fatalf("sample[%d] mismatch: got %+v want %+v", i, tr.Samples[i], want.Samples[i])
		}
	}
	for i := range want.Events {
		if tr.Events[i] != want.Events[i] {
			t.Fatalf("event[%d] mismatch: got %+v want %+v", i, tr.Events[i], want.Events[i])
		}
	}
}

func TestReadBinaryRejectsCorrupt(t *testing.T) {
	if _, err := ReadBinary(bytes.NewReader([]byte("BADMAGIC" + string(make([]byte, 24))))); err == nil {
		t.Fatal("expected error for invalid magic")
	}
	if _, err := ReadBinary(bytes.NewReader([]byte("short"))); err == nil {
		t.Fatal("expected error for truncated header")
	}
}

func TestDecodeQAngleAndWrap180(t *testing.T) {
	// 11-bit QAnglebits: 345 deg pitch wraps to -15 deg, 180 deg yaw wraps to -180 deg.
	dec := &s2.Decoder{Kind: s2.DQAngleBits, Bits: 11}
	v := s2.Encode(func(w *bitio.Writer) {
		w.WriteBits(uint32(math.Round(345.0/360.0*2048.0)), 11)
		w.WriteBits(uint32(math.Round(90.0/360.0*2048.0)), 11)
		w.WriteBits(0, 11)
	})
	ang, ok := decodeQAngle(dec, v)
	if !ok {
		t.Fatal("decodeQAngle failed")
	}
	if math.Abs(float64(ang[0]-(-15.0))) > 0.25 || math.Abs(float64(ang[1]-90.0)) > 0.25 || ang[2] != 0 {
		t.Fatalf("unexpected angles: %v", ang)
	}
}

func TestExtractRealDeadlockDemo(t *testing.T) {
	const shortDemo = `B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\replays\auto-20261120-1740-dl_midtown-Cravvnn.dem`
	if _, err := os.Stat(shortDemo); err != nil {
		t.Skipf("real demo not present: %v", err)
	}

	stream, err := Extract(shortDemo, Options{})
	if err != nil {
		t.Fatalf("Extract(%s) failed: %v", shortDemo, err)
	}
	if stream.TickRate < 30 || stream.TickRate > 128 {
		t.Fatalf("unexpected tickRate: %v", stream.TickRate)
	}
	if len(stream.Tracks) == 0 || len(stream.Tracks[0].Samples) == 0 {
		t.Fatalf("expected non-empty track from %s", shortDemo)
	}
	for _, tr := range stream.Tracks {
		for i, sp := range tr.Samples {
			if i > 0 && sp.Tick <= tr.Samples[i-1].Tick {
				t.Fatalf("slot %d non-monotonic ticks at %d: %d <= %d", tr.Slot, i, sp.Tick, tr.Samples[i-1].Tick)
			}
			if sp.StateFlags&StateCameraValid == 0 {
				t.Fatalf("slot %d sample %d missing StateCameraValid", tr.Slot, i)
			}
		}
	}
	t.Logf("Short demo (%s): tickRate=%.1f tracks=%d slot0=%d samples=%d first=%d last=%d sample0=%+v",
		filepath.Base(shortDemo), stream.TickRate, len(stream.Tracks),
		stream.Tracks[0].Slot, len(stream.Tracks[0].Samples),
		stream.FirstTick, stream.LastTick, stream.Tracks[0].Samples[0])

	// Verify single-slot extraction and file round-trip on the short demo.
	firstSlot := stream.Tracks[0].Slot
	single, err := Extract(shortDemo, Options{Slot: firstSlot})
	if err != nil {
		t.Fatalf("Extract(slot=%d) failed: %v", firstSlot, err)
	}
	if len(single.Tracks) != 1 || single.Tracks[0].Slot != firstSlot {
		t.Fatalf("single-slot filter failed: got %d tracks", len(single.Tracks))
	}
	outFile := filepath.Join(t.TempDir(), "views.bin")
	if err := WriteFile(outFile, single); err != nil {
		t.Fatalf("WriteFile: %v", err)
	}
	f, err := os.Open(outFile)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	back, err := ReadBinary(f)
	if err != nil {
		t.Fatalf("ReadBinary(outFile): %v", err)
	}
	if len(back.Tracks) != 1 || len(back.Tracks[0].Samples) != len(single.Tracks[0].Samples) {
		t.Fatalf("file round-trip sample count mismatch")
	}

	// If a full match demo is also present locally, verify rich movement, crouch, and combat events.
	const fullDemo = `B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\replays\139468139.dem`
	if _, err := os.Stat(fullDemo); err != nil {
		return
	}
	full, err := Extract(fullDemo, Options{})
	if err != nil {
		t.Fatalf("Extract(%s) failed: %v", fullDemo, err)
	}
	totalSamples := 0
	totalFire := 0
	totalCast := 0
	sawMoving := false
	sawCrouch := false
	sawAngleRange := false
	for _, tr := range full.Tracks {
		totalSamples += len(tr.Samples)
		for _, ev := range tr.Events {
			if ev.Kind == EventWeaponFire {
				totalFire++
			} else if ev.Kind == EventAbilityCast {
				totalCast++
			}
		}
		for i, sp := range tr.Samples {
			if i > 0 && sp.Tick <= tr.Samples[i-1].Tick {
				t.Fatalf("slot %d non-monotonic ticks at %d", tr.Slot, i)
			}
			if sp.GroundSpeed > 100.0 {
				sawMoving = true
			}
			if sp.StateFlags&StateCrouched != 0 {
				sawCrouch = true
			}
			if math.Abs(float64(sp.Yaw)) > 10.0 && math.Abs(float64(sp.Pitch)) > 2.0 {
				sawAngleRange = true
			}
		}
	}
	t.Logf("Full match demo: tickRate=%.1f tracks=%d samples=%d fire=%d cast=%d moving=%v crouch=%v",
		full.TickRate, len(full.Tracks), totalSamples, totalFire, totalCast, sawMoving, sawCrouch)
	if totalSamples < 10000 || !sawMoving || !sawAngleRange || totalFire == 0 || totalCast == 0 {
		t.Fatalf("full match extraction incomplete: samples=%d moving=%v angles=%v fire=%d cast=%d",
			totalSamples, sawMoving, sawAngleRange, totalFire, totalCast)
	}
}
