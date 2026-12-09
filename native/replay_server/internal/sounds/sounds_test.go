package sounds_test

import (
	"slices"
	"testing"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/sounds"
)

func ptr[T any](v T) *T { return &v }

func start(t *testing.T, guid int32) []byte {
	t.Helper()
	b, err := (&protocol.CMsgSosStartSoundEvent{SoundeventGuid: ptr(guid), SoundeventHash: ptr(uint32(77)), StartTime: ptr(float32(12.5))}).MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func participantStart(t *testing.T, guid int32) []byte {
	t.Helper()
	b, err := (&protocol.CCitadelUserMsg_ParticipantStartSoundEvent{
		Event:       &protocol.CMsgSosStartSoundEvent{SoundeventGuid: ptr(guid), StartTime: ptr(float32(3))},
		PlayerSlots: []int32{1, 4},
	}).MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func stop(t *testing.T, guid int32) []byte {
	t.Helper()
	b, err := (&protocol.CMsgSosStopSoundEvent{SoundeventGuid: ptr(guid)}).MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func params(t *testing.T, guid int32) []byte {
	t.Helper()
	b, err := (&protocol.CMsgSosSetSoundEventParams{SoundeventGuid: ptr(guid), PackedParams: []byte{9, 9}}).MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func translate(t *testing.T, c *sounds.Client, kind int32, data []byte) ([]byte, bool) {
	t.Helper()
	out, keep, err := c.Translate(kind, data)
	if err != nil {
		t.Fatal(err)
	}
	if keep && string(out) != string(data) {
		t.Fatalf("kind %d: message rewritten", kind)
	}
	return out, keep
}

func stopped(t *testing.T, msgs [][]byte) []int32 {
	t.Helper()
	var out []int32
	for _, b := range msgs {
		m := &protocol.CMsgSosStopSoundEvent{}
		if err := m.UnmarshalVT(b); err != nil {
			t.Fatal(err)
		}
		out = append(out, m.GetSoundeventGuid())
	}
	return out
}

func TestTracksStartsAndStops(t *testing.T) {
	c := sounds.NewClient(0)
	for _, g := range []int32{5, 9, 0} {
		if _, keep := translate(t, c, sounds.KindStart, start(t, g)); !keep {
			t.Fatalf("start %d dropped", g)
		}
	}
	if _, keep := translate(t, c, sounds.KindParticipantStart, participantStart(t, 12)); !keep {
		t.Fatal("participant start dropped")
	}
	if got := c.Active(); !slices.Equal(got, []int32{5, 9, 12}) {
		t.Fatalf("active %v", got)
	}
	// Updates and stops of live events pass; a stop ends tracking.
	if _, keep := translate(t, c, sounds.KindSetParams, params(t, 9)); !keep {
		t.Fatal("params of a live event dropped")
	}
	if _, keep := translate(t, c, sounds.KindStop, stop(t, 9)); !keep {
		t.Fatal("stop of a live event dropped")
	}
	if c.Has(9) || c.Len() != 2 {
		t.Fatalf("after stop: %v", c.Active())
	}
	// Events the client never started (outside the guids started so far): dropped.
	if _, keep := translate(t, c, sounds.KindStop, stop(t, 2)); keep {
		t.Fatal("stop of an unknown event passed")
	}
	if _, keep := translate(t, c, sounds.KindSetParams, params(t, 41)); keep {
		t.Fatal("params of an unknown event passed")
	}
	if c.Dropped != 2 {
		t.Fatalf("dropped %d", c.Dropped)
	}
	// A guid inside the started range reached the client, even when no longer active.
	if !c.Known(9) || c.Has(9) || c.Known(41) {
		t.Fatal("started range")
	}
	if _, keep := translate(t, c, sounds.KindStop, stop(t, 9)); !keep {
		t.Fatal("repeated stop of a started event dropped")
	}
	// Guid 0 addresses no event of ours and passes.
	if _, keep := translate(t, c, sounds.KindSetParams, params(t, 0)); !keep {
		t.Fatal("guid 0 params dropped")
	}
	// Participant stops follow the same rule.
	pstop, _ := (&protocol.CCitadelUserMsg_ParticipantStopSoundEvent{Event: &protocol.CMsgSosStopSoundEvent{SoundeventGuid: ptr(int32(12))}}).MarshalVT()
	if _, keep := translate(t, c, sounds.KindParticipantStop, pstop); !keep || c.Has(12) {
		t.Fatal("participant stop of a live event")
	}
	pstopOld, _ := (&protocol.CCitadelUserMsg_ParticipantStopSoundEvent{Event: &protocol.CMsgSosStopSoundEvent{SoundeventGuid: ptr(int32(1))}}).MarshalVT()
	if _, keep := translate(t, c, sounds.KindParticipantStop, pstopOld); keep {
		t.Fatal("participant stop of an unknown event passed")
	}
	// Hash stops and other kinds pass untouched.
	hash, _ := (&protocol.CMsgSosStopSoundEventHash{SoundeventHash: ptr(uint32(4))}).MarshalVT()
	if sounds.Handles(sounds.KindStopHash) {
		t.Fatal("hash stops carry no guid")
	}
	if _, keep := translate(t, c, sounds.KindStopHash, hash); !keep {
		t.Fatal("hash stop dropped")
	}
	if _, _, err := c.Translate(sounds.KindStart, []byte{0xff}); err == nil {
		t.Fatal("malformed start accepted")
	}
}

func TestTeardownStopsEveryLiveEvent(t *testing.T) {
	c := sounds.NewClient(0)
	for _, g := range []int32{30, 10, 20} {
		translate(t, c, sounds.KindStart, start(t, g))
	}
	// A restarted guid moves to the end.
	translate(t, c, sounds.KindStart, start(t, 30))
	if got := stopped(t, c.Teardown()); !slices.Equal(got, []int32{10, 20, 30}) {
		t.Fatalf("teardown %v", got)
	}
	if c.Len() != 0 || c.Teardown() != nil {
		t.Fatal("teardown left events tracked")
	}
	// After the teardown the old events are unknown: their stops and updates are dropped.
	if _, keep := translate(t, c, sounds.KindStop, stop(t, 10)); keep {
		t.Fatal("orphan stop passed")
	}
	if _, keep := translate(t, c, sounds.KindSetParams, params(t, 20)); keep {
		t.Fatal("orphan params passed")
	}
}

func TestCapacityEvictsLeastRecentlyTouched(t *testing.T) {
	c := sounds.NewClient(3)
	for g := int32(1); g <= 3; g++ {
		translate(t, c, sounds.KindStart, start(t, g))
	}
	// A parameter update keeps a long sound from being evicted by later one-shots.
	translate(t, c, sounds.KindSetParams, params(t, 1))
	for g := int32(4); g <= 5; g++ {
		translate(t, c, sounds.KindStart, start(t, g))
	}
	if got := c.Active(); !slices.Equal(got, []int32{1, 4, 5}) {
		t.Fatalf("active %v", got)
	}
	// An evicted event is still one the client started: its updates and stop pass.
	if _, keep := translate(t, c, sounds.KindSetParams, params(t, 2)); !keep {
		t.Fatal("params of an evicted event dropped")
	}
	if _, keep := translate(t, c, sounds.KindStop, stop(t, 3)); !keep {
		t.Fatal("stop of an evicted event dropped")
	}
	if got := c.Active(); !slices.Equal(got, []int32{4, 5, 2}) {
		t.Fatalf("active after updates %v", got)
	}
	if sounds.NewClient(0).Len() != 0 {
		t.Fatal("new client not empty")
	}
}

func TestCloneIsIndependent(t *testing.T) {
	c := sounds.NewClient(0)
	translate(t, c, sounds.KindStart, start(t, 1))
	translate(t, c, sounds.KindStart, start(t, 2))
	snap := c.Clone()
	c.Teardown()
	translate(t, c, sounds.KindStart, start(t, 3))
	if got := snap.Active(); !slices.Equal(got, []int32{1, 2}) {
		t.Fatalf("clone changed: %v", got)
	}
	if got := stopped(t, snap.Teardown()); !slices.Equal(got, []int32{1, 2}) {
		t.Fatalf("clone teardown %v", got)
	}
	if !c.Has(3) || c.Len() != 1 {
		t.Fatalf("original changed by the clone: %v", c.Active())
	}
	var none *sounds.Client
	if none.Clone() != nil {
		t.Fatal("nil clone")
	}
}
