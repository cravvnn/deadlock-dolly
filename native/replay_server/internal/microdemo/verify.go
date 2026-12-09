package microdemo

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"slices"

	"github.com/paralin/s2replay"
	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/rebase"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/tables"
)

// Check is the result of Verify.
type Check struct {
	Records, Packets, Checked int
	// Fields counts rebased values found shifted by exactly the expected amount.
	Rebased int
	// Snapped counts interpolation frames and no-interpolation serials bumped by the jump.
	Snapped int
	// PoseTicks counts pose recipe tick bytes found holding the expected shifted tick.
	PoseTicks int
	// Pending counts string-table entries one side holds beyond the other's last entry.
	Pending int
	// Mismatches describes the first differences found; MismatchCount counts all of them.
	Mismatches    []string
	MismatchCount int
}

func (c *Check) fail(format string, a ...any) {
	c.MismatchCount++
	if len(c.Mismatches) < 20 {
		c.Mismatches = append(c.Mismatches, fmt.Sprintf(format, a...))
	}
}

// Verify decodes a micro-demo written with opt and compares it with the replay: every
// PacketEntities must carry the expected server_tick, delta_from and serialized_entities,
// and every every-th output tick the decoded entities and string tables must equal those of
// a client playing the replay from the start (or jump) tick, up to the expected rebase of
// time values and, after a jump, interpolation frames.
func Verify(ix *index.Index, opt Options, every uint32) (*Check, error) {
	f, err := os.Open(opt.Out)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	r, err := demofile.NewReader(f)
	if err != nil {
		return nil, err
	}
	sg, err := index.ReadSignon(r)
	if err != nil {
		return nil, err
	}
	c := &Check{Records: len(sg.Records)}
	// The signon is copied verbatim apart from the file header; with identical records the
	// replay's schema applies, and Diff compares classes by identity.
	if len(sg.Records) != len(ix.Signon.Records) {
		c.fail("signon has %d records, want %d", len(sg.Records), len(ix.Signon.Records))
	}
	for i := range min(len(sg.Records), len(ix.Signon.Records)) {
		a, b := sg.Records[i], ix.Signon.Records[i]
		if a.Kind != b.Kind || a.Kind != demofile.FileHeader && !bytes.Equal(a.Payload, b.Payload) {
			c.fail("signon record %d differs", i)
		}
	}
	sg.Schema = ix.Signon.Schema
	pl := index.NewPlayer(sg)
	offset := ix.Keyframes[0].ServerTick - ix.Keyframes[0].Tick
	base := opt.Start + offset + uint32(opt.Rebase)
	if h := sg.Header.GetServerStartTick(); uint32(h) != base {
		c.fail("header server_start_tick %d, want %d", h, base)
	}
	replayTick := func(t uint32) uint32 {
		if opt.Jump != nil && t >= opt.Jump.At {
			return opt.Jump.To + t - opt.Jump.At
		}
		return opt.Start + t
	}
	var keep func(*entity.Entity) bool
	if opt.Strip {
		keep = func(e *entity.Entity) bool { return !ix.Masks.Hidden(e.Class.ID, index.Strip) }
	}
	rt := rebase.Bind(ix.Signon.Schema)
	timeResend := rt.Resend()
	// Pose recipe tick bytes are surfaced too: a byte the shift leaves equal still shows.
	resend := func(c *s2.Class, ch *entity.Change) bool {
		if timeResend(c, ch) {
			return true
		}
		pp := entity.PoseRecipePaths(c)
		return pp != nil && pp.Byte(ch.Path) >= 0
	}
	var last uint32
	first := true
	pl.OnEntities = func(rec *demofile.Record, e *index.Entities) error {
		want := base + rec.Tick
		if got := e.Msg.GetServerTick(); got != want {
			c.fail("tick %d: server_tick %d, want %d", rec.Tick, got, want)
		}
		if !e.Full {
			if got := uint32(e.Msg.GetDeltaFrom()); !first && got != last {
				c.fail("tick %d: delta_from %d, want %d", rec.Tick, got, last)
			}
		}
		if got := entity.SerializedSizes(pl.Dec.Sizes); !bytes.Equal(got, e.Msg.GetSerializedEntities()) {
			c.fail("tick %d: serialized_entities does not match the entity data", rec.Tick)
		}
		first, last = false, want
		return nil
	}
	ref := &reference{ix: ix}
	defer ref.close()
	if err := ref.reset(opt.Start); err != nil {
		return nil, err
	}
	refTick := uint32(0)
	var dec entity.Decoder
	var fa, fb entity.Flat
	compare := func(t uint32) error {
		for ; refTick < t; refTick++ {
			tt := refTick + 1
			if opt.Jump != nil && tt == opt.Jump.At {
				if err := ref.reset(opt.Jump.To); err != nil {
					return err
				}
				continue
			}
			if err := ref.advance(replayTick(tt)); err != nil {
				return err
			}
		}
		rt0 := replayTick(t)
		tg := ref.tg
		c.Checked++
		sh := rebase.Shift{Ticks: int32(base+t) - int32(rt0+offset), Interval: float64(ix.Signon.Schema.TickInterval)}
		tf := rt.Transform(sh)
		// Resend surfaces every time value, so values the client holds in a stale base show.
		ops, err := entity.Diff(pl.State, tg.State, entity.DiffOptions{Keep: keep, Resend: resend})
		if err != nil {
			return err
		}
		jumped := opt.Jump != nil && t >= opt.Jump.At
		for _, op := range ops {
			if op.Cmd != entity.CmdUpdate {
				c.fail("tick %d: entity %d differs (cmd %d)", t, op.Index, op.Cmd)
				continue
			}
			got := pl.State.Ents[op.Index]
			if fa, err = entity.Flatten(got, fa, &dec); err != nil {
				return err
			}
			pp := entity.PoseRecipePaths(op.Class)
			var poseWant uint32
			poseOK := false
			if pp != nil {
				if fb, err = entity.Flatten(tg.State.Ents[op.Index], fb, &dec); err != nil {
					return err
				}
				var u uint32
				if u, poseOK = entity.PoseTick(pp, fb.Get); poseOK {
					poseWant = entity.ShiftPoseTick(u, sh.Tick)
				}
			}
			ip, _ := entity.InterpFramePath(op.Class)
			serials := entity.NoInterpSerialPaths(op.Class)
			for i := range op.Changes {
				ch := &op.Changes[i]
				v, _ := fa.Get(ch.Path)
				pb := -1
				if pp != nil && poseOK {
					pb = pp.Byte(ch.Path)
				}
				switch {
				case jumped && (ch.Path == ip || slices.Contains(serials, ch.Path)):
					c.Snapped++
				case pb >= 0:
					if v.N == 8 && uint32(v.W) == poseWant>>(8*pb)&0xff {
						c.PoseTicks++
					} else {
						c.fail("tick %d: %s #%d pose recipe tick byte %d = %v, want tick %d", t, op.Class.Name, op.Index, pb, v, poseWant)
					}
				case tf == nil && ch.Value.Equal(v):
				case tf != nil && tf(op.Class, ch).Equal(v):
					c.Rebased++
				default:
					c.fail("tick %d: %s #%d %s = %v, want %v", t, op.Class.Name, op.Index, op.Class.Serializer.PathName(ch.Path), v, ch.Value)
				}
			}
		}
		compareTables(c, t, pl.Tables.Snapshot(), tg.Tables.Snapshot(), sh)
		return nil
	}
	end := opt.Ticks
	for {
		rec, err := r.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, err
		}
		c.Records++
		if err := pl.Apply(&rec); err != nil {
			return nil, fmt.Errorf("record at tick %d: %w", rec.Tick, err)
		}
		if rec.Kind == demofile.Packet {
			c.Packets++
		}
		if rec.Kind != demofile.Packet && rec.Kind != demofile.FullPacket {
			continue
		}
		t := rec.Tick
		if rec.Kind == demofile.Packet && opt.KeyframeEvery > 0 && t%opt.KeyframeEvery == 0 {
			continue // compared after the DEM_FullPacket that follows
		}
		if rec.Kind == demofile.Packet && t == 0 {
			continue
		}
		jumpTick := opt.Jump != nil && (t == opt.Jump.At || t == opt.Jump.At+1)
		if every == 0 || t%every == 0 || t == end || jumpTick {
			if err := compare(t); err != nil {
				return nil, err
			}
		}
	}
	return c, nil
}

func compareTables(c *Check, t uint32, got, want *tables.Snapshot, sh rebase.Shift) {
	for _, wt := range want.Tables {
		gt := got.ByName(wt.Name)
		if gt == nil {
			c.fail("tick %d: table %s missing", t, wt.Name)
			continue
		}
		// DEM_FullPacket snapshots hold the server's whole table, ahead of the entries a
		// client has been sent; a restored replay state, and so a micro-demo's opening or
		// jump, can lead the sequential stream. Entries both sides hold must agree.
		n := min(len(gt.Entries), len(wt.Entries))
		c.Pending += max(len(gt.Entries), len(wt.Entries)) - n
		for i, we := range wt.Entries[:n] {
			ge := gt.Entries[i]
			if we == nil {
				if ge != nil {
					c.Pending++ // sent earlier on another path; updates cannot remove entries
				}
				continue
			}
			if ge == nil {
				c.fail("tick %d: table %s entry %d (%q) missing", t, wt.Name, i, we.Key)
				continue
			}
			if ge.Key != we.Key || ge.HasValue != we.HasValue {
				c.fail("tick %d: table %s entry %d key %q, want %q", t, wt.Name, i, ge.Key, we.Key)
				continue
			}
			wv := we.Value
			if wt.Name == "ActiveModifiers" && sh.Ticks != 0 && len(wv) > 0 {
				b, err := sh.ModifierEntry(wv)
				if err != nil {
					c.fail("tick %d: modifier %d: %v", t, i, err)
					continue
				}
				wv = b
			}
			if !bytes.Equal(ge.Value, wv) {
				c.fail("tick %d: table %s entry %d (%q) value differs: %d bytes, want %d", t, wt.Name, i, we.Key, len(ge.Value), len(wv))
			}
		}
	}
}

// reference is the state a client holds when it plays the replay from a restored tick:
// the restored state advanced by the replay's own records, DEM_FullPacket aside.
type reference struct {
	ix   *index.Index
	tg   *index.Target
	src  *source
	dec  entity.Decoder
	msgs []demofile.Message
}

func (r *reference) close() { r.src.close() }

func (r *reference) reset(t uint32) error {
	r.src.close()
	tg, err := r.ix.StateAt(t)
	if err != nil {
		return err
	}
	r.tg = tg
	r.src, err = openSource(r.ix, t+1)
	return err
}

func (r *reference) advance(t uint32) error {
	recs, err := r.src.records(t)
	if err != nil {
		return err
	}
	for _, rec := range recs {
		pkt := &protocol.CDemoPacket{}
		if err := pkt.UnmarshalVT(rec.Payload); err != nil {
			return err
		}
		if r.msgs, err = demofile.Messages(pkt.GetData(), r.msgs); err != nil {
			return err
		}
		for _, m := range r.msgs {
			if err := index.ApplyMessage(r.tg.State, r.tg.Tables, &r.dec, m, &r.tg.ServerTick); err != nil {
				return fmt.Errorf("replay tick %d: %w", t, err)
			}
		}
	}
	r.tg.Tick = t
	return nil
}

// StockParse walks a demo with stock s2replay, which applies every entity and string-table
// message, and returns the number of messages it decoded.
func StockParse(path string) (int, error) {
	f, err := os.Open(path)
	if err != nil {
		return 0, err
	}
	defer f.Close()
	p, err := s2replay.NewParserFromReader(context.Background(), f)
	if err != nil {
		return 0, err
	}
	n := 0
	for {
		if _, err := p.NextMessage(); err != nil {
			if errors.Is(err, io.EOF) {
				return n, nil
			}
			return n, err
		}
		n++
	}
}
