package microdemo_test

import (
	"testing"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/index"
)

// TestSeekFlush checks the flush record before a seek that re-creates handles the client
// deleted moments ago: an empty delta from the held tick whose server tick is past every
// pending deferred destroy, a snapshot that keeps the pending deletes, and no flush once
// server time has moved past them.
func TestSeekFlush(t *testing.T) {
	l := liveAt(t, 33477)
	for _, to := range []uint32{34000, 42000} {
		if _, err := l.Seek(to, true, false); err != nil {
			t.Fatal(err)
		}
	}
	snap := l.Snapshot()
	held := l.ServerTick()
	p, err := l.PrepareSeek(33477)
	if err != nil {
		t.Fatal(err)
	}
	r, ok, err := l.SeekFlush(p)
	if err != nil || !ok {
		t.Fatalf("seek back after deleting its entities: flush %v, %v", ok, err)
	}
	if !r.Flush || r.ReplayTick != 42000 || r.ServerTick < held+320 {
		t.Fatalf("flush record %+v after server tick %d", r, held)
	}
	var sawTick, sawEntities bool
	for _, m := range messages(t, r) {
		switch m.Kind {
		case index.MsgTick:
			tick := &protocol.CNETMsg_Tick{}
			if err := tick.UnmarshalVT(m.Data); err != nil {
				t.Fatal(err)
			}
			sawTick = tick.GetTick() == r.ServerTick
		case index.MsgPacketEntities:
			pe := &protocol.CSVCMsg_PacketEntities{}
			if err := pe.UnmarshalVT(m.Data); err != nil {
				t.Fatal(err)
			}
			sawEntities = pe.GetLegacyIsDelta() && uint32(pe.GetDeltaFrom()) == held &&
				pe.GetServerTick() == r.ServerTick && pe.GetUpdatedEntries() == 0
		}
	}
	if !sawTick || !sawEntities {
		t.Fatalf("flush record: net_Tick %v, empty delta %v", sawTick, sawEntities)
	}
	s, err := l.SeekPrepared(p, true, false)
	if err != nil {
		t.Fatal(err)
	}
	if s.Flush || s.ServerTick != r.ServerTick+1 || s.ReplayTick != 33477 {
		t.Fatalf("seek record %+v after flush %d", s, r.ServerTick)
	}

	// Rewinding past the flush brings the pending deletes back.
	if err := l.Rewind(snap); err != nil {
		t.Fatal(err)
	}
	if p, err = l.PrepareSeek(33477); err != nil {
		t.Fatal(err)
	}
	if _, ok, err := l.SeekFlush(p); err != nil || !ok {
		t.Fatalf("after rewind: flush %v, %v", ok, err)
	}

	// Server time past the horizon: nothing is pending, so no flush.
	if err := l.Rewind(snap); err != nil {
		t.Fatal(err)
	}
	for range 330 {
		if _, err := l.Idle(); err != nil {
			t.Fatal(err)
		}
	}
	if p, err = l.PrepareSeek(33477); err != nil {
		t.Fatal(err)
	}
	if _, ok, err := l.SeekFlush(p); err != nil || ok {
		t.Fatalf("past the horizon: flush %v, %v", ok, err)
	}
}
