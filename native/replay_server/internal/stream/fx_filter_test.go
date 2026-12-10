package stream_test

import (
	"testing"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/ipc"
	"dolly/replay_server/internal/particles"
	"dolly/replay_server/internal/stream"
)

// fxMessages returns the particle messages of the records the client claims next.
func (c *client) fxMessages(n int) (creates map[uint64]int, destroys int) {
	c.t.Helper()
	creates = map[uint64]int{}
	for _, env := range c.claimPayloads(n) {
		pkt := &protocol.CDemoPacket{}
		if err := pkt.UnmarshalVT(env); err != nil {
			c.t.Fatal(err)
		}
		msgs, err := demofile.Messages(pkt.GetData(), nil)
		if err != nil {
			c.t.Fatal(err)
		}
		for _, m := range msgs {
			if m.Kind != particles.Kind {
				continue
			}
			switch typ, _ := particles.TypeIndex(m.Data); typ {
			case particles.Create:
				h, err := particles.CreateHash(m.Data)
				if err != nil {
					c.t.Fatal(err)
				}
				creates[h]++
			case particles.Destroy:
				destroys++
			}
		}
	}
	return creates, destroys
}

// claimPayloads is claim that also returns each record's packet payload.
func (c *client) claimPayloads(n int) [][]byte {
	c.t.Helper()
	var out [][]byte
	for len(out) < n {
		env, frame, ok := c.ring.Claim()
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
		c.lastDemo = tick
		rec := demofile.Record{Kind: cmd, Tick: tick, Payload: frame[off:]}
		if err := c.pl.Apply(&rec); err != nil {
			c.t.Fatalf("apply record %d: %v", c.records, err)
		}
		c.replay = env.ReplayTick
		c.records++
		out = append(out, append([]byte(nil), rec.Payload...))
	}
	return out
}

func (c *client) fxList() *stream.FxList {
	c.t.Helper()
	rep := c.do(ipc.Request{Op: ipc.OpFxList})
	list, ok := rep.Fx.(*stream.FxList)
	if !ok {
		c.t.Fatalf("fx_list reply %T", rep.Fx)
	}
	return list
}

// TestFxFilter mutes, solos and hides particle systems on a live stream of the real replay:
// a change destroys what it hides at once, later ticks never create a hidden system, and
// clearing the filter re-creates what is showing.
func TestFxFilter(t *testing.T) {
	c := newClient(t, 320, 100)
	c.do(ipc.Request{Op: ipc.OpSeek, Seq: 1, ReplayTick: u32(40000)})
	c.do(ipc.Request{Op: ipc.OpPlay, Seq: 2, Rate: 1})
	c.claim(64)
	list := c.fxList()
	if len(list.Items) == 0 || list.HideAll || list.Solo != 0 || len(list.Hidden) != 0 {
		t.Fatalf("fx_list %+v", list)
	}
	var target particles.CatalogItem
	for _, it := range list.Items {
		if it.Emitting && it.Instances > 0 {
			target = it
			break
		}
	}
	if target.Hash == 0 {
		t.Fatal("no emitting system to mute")
	}
	if target.Path != particles.FallbackPath(target.Hash) {
		t.Fatalf("no names were loaded, yet %#x is named %q", target.Hash, target.Path)
	}

	// Mute: the filter record tears the system's particles down with immediate destroys.
	rep := c.do(ipc.Request{Op: ipc.OpSetFxFilter, Seq: 3, Hidden: []uint64{target.Hash}})
	if rep.Seek == nil {
		t.Fatal("set_fx_filter sent no filter record")
	}
	st := rep.Status.(*stream.Status)
	if st.FxHidden != 1 || st.FxHideAll || st.FxSolo != 0 {
		t.Fatalf("status after mute %+v", st)
	}
	creates, destroys := c.fxMessages(256)
	if creates[target.Hash] != 0 {
		t.Fatalf("muted system %#x created %d times", target.Hash, creates[target.Hash])
	}
	if destroys == 0 {
		t.Fatal("the mute destroyed nothing")
	}
	list = c.fxList()
	found := false
	for _, it := range list.Items {
		if it.Hash == target.Hash {
			found = it.Hidden
		}
	}
	if !found || len(list.Hidden) != 1 {
		t.Fatalf("muted system missing from fx_list: %+v", list.Hidden)
	}
	// The same filter again changes nothing and sends no record.
	if rep := c.do(ipc.Request{Op: ipc.OpSetFxFilter, Seq: 4, Hidden: []uint64{target.Hash}}); rep.Seek != nil {
		t.Fatal("an unchanged filter re-sent the tick")
	}

	// Unmute: the filter record re-creates the systems showing at the handed tick.
	rep = c.do(ipc.Request{Op: ipc.OpSetFxFilter, Seq: 5})
	if rep.Seek == nil {
		t.Fatal("clearing the filter sent no record")
	}
	creates, _ = c.fxMessages(4)
	if len(creates) == 0 {
		t.Fatal("clearing the filter re-created nothing")
	}

	// Solo: only the soloed system is ever created.
	solo := target.Hash
	c.do(ipc.Request{Op: ipc.OpSetFxFilter, Seq: 6, Solo: solo})
	creates, _ = c.fxMessages(256)
	for h, n := range creates {
		if h != solo {
			t.Fatalf("solo %#x let %#x through %d times", solo, h, n)
		}
	}

	// Hide all: nothing is created at all.
	c.do(ipc.Request{Op: ipc.OpSetFxFilter, Seq: 7, HideAll: flag(true)})
	if creates, _ = c.fxMessages(256); len(creates) != 0 {
		t.Fatalf("hide all created %v", creates)
	}
	c.same(0)

	// Too many hidden systems is refused.
	big := make([]uint64, particles.MaxHidden+1)
	if rep := c.sess.Handle(&ipc.Request{Op: ipc.OpSetFxFilter, Seq: 8, Hidden: big}, nil); rep.OK {
		t.Fatal("an oversized hidden set was accepted")
	}
}

// TestFxFilterSeekAndExport checks that a filter set while paused holds across seeks and
// lock-step export.
func TestFxFilterSeekAndExport(t *testing.T) {
	c := newClient(t, 320, 100)
	c.do(ipc.Request{Op: ipc.OpSetFxFilter, Seq: 1, HideAll: flag(true)})
	c.do(ipc.Request{Op: ipc.OpSeek, Seq: 2, ReplayTick: u32(30000)})
	if creates, _ := c.fxMessages(4); len(creates) != 0 {
		t.Fatalf("seek under hide all created %v", creates)
	}
	c.do(ipc.Request{Op: ipc.OpSetExport, Seq: 3, Enabled: flag(true)})
	c.do(ipc.Request{Op: ipc.OpStep, Seq: 4, Count: 128})
	if creates, _ := c.fxMessages(128); len(creates) != 0 {
		t.Fatalf("export under hide all created %v", creates)
	}
}
