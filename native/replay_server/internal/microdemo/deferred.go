package microdemo

import (
	"maps"
	"math"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
)

// The client destroys some deleted entities late (client.dll QueueDeferredSuspendedDestroys,
// run from FrameNetUpdate). A delete queues the entity handle (serial << 15 | index) with
// expire = curtime + the entity's interpolation amounts; once curtime reaches expire, the
// client destroys the entity under that index if its handle still matches. A live game never
// re-creates a deleted handle, but a seek does: deleting (index, serial) and re-creating it
// before the entry expires lets the queue destroy the new entity, and the next packet that
// touches it fails ("CopyExistingEntity: missing client entity"). The writer keeps the handles
// the client deleted recently and, before a record would re-create one, emits a flush record
// that moves server time past every pending expiry while those slots are still empty.

// flushHorizon bounds the deferred destroy delay in seconds. The delay is the sum of the
// entity's two interpolation amounts (C_BaseEntity vtable +0x3C0), well under a second.
const flushHorizon = 5.0

type handle struct {
	index  int32
	serial uint32
}

// goneSet maps each handle the client deleted recently to the server tick of the delete.
type goneSet map[handle]uint32

func (g goneSet) clone() goneSet { return maps.Clone(g) }

// flushTicks is the server tick distance after which every deferred destroy has expired.
func (w *writer) flushTicks() uint32 {
	return uint32(math.Ceil(flushHorizon / float64(w.ix.Signon.Schema.TickInterval)))
}

// forget records that the client deletes the entity (index, serial) at server tick at.
func (w *writer) forget(index int32, serial uint32, at uint32) {
	if w.gone == nil {
		w.gone = goneSet{}
	}
	w.gone[handle{index, serial}] = at
}

// prune drops the handles whose deferred destroys have expired by server tick now.
func (w *writer) prune(now uint32) {
	ft := w.flushTicks()
	for h, at := range w.gone {
		if now-at >= ft {
			delete(w.gone, h)
		}
	}
}

// recreates reports whether moving the client to st would create a recently deleted handle.
func (w *writer) recreates(st *entity.State) bool {
	for h := range w.gone {
		if int(h.index) >= len(st.Ents) {
			continue
		}
		if e := st.Ents[h.index]; e != nil && e.Serial == h.serial && e.Active && (w.keep == nil || w.keep(e)) {
			return true
		}
	}
	return false
}

// watching reports whether the next replay tick, at server tick now, could re-create a
// recently deleted handle. Playback alone never re-creates one; a seek since the delete can
// (a seek to just before an entity's creation deletes it, and playback re-creates it).
func (w *writer) watching(now uint32) bool {
	return len(w.gone) > 0 && w.sought && now-w.seekServer < w.flushTicks()
}

// recreatesIn reports whether the source records of one replay tick create a recently
// deleted handle. A record it cannot read counts as one that does.
func (w *writer) recreatesIn(recs []demofile.Record) bool {
	var msgs []demofile.Message
	for _, rec := range recs {
		pkt := &protocol.CDemoPacket{}
		if err := pkt.UnmarshalVT(rec.Payload); err != nil {
			return true
		}
		var err error
		if msgs, err = demofile.Messages(pkt.GetData(), msgs); err != nil {
			return true
		}
		for _, m := range msgs {
			if m.Kind != index.MsgPacketEntities {
				continue
			}
			pe := &protocol.CSVCMsg_PacketEntities{}
			if err := pe.UnmarshalVT(m.Data); err != nil {
				return true
			}
			ops, err := w.peek.Parse(w.state, pe.GetEntityData(), int(pe.GetUpdatedEntries()))
			if err != nil {
				return true
			}
			for _, op := range ops {
				if op.Cmd != entity.CmdCreate {
					continue
				}
				if _, ok := w.gone[handle{op.Index, op.Serial}]; ok {
					return true
				}
			}
		}
	}
	return false
}

// clientHandles lists the entities the client holds: the transmitted ones of st under keep
// and the dormant ones it keeps.
func (w *writer) clientHandles(st *entity.State, keep func(*entity.Entity) bool) map[int32]uint32 {
	out := make(map[int32]uint32, 1024)
	for _, e := range st.Ents {
		if e != nil && e.Active && (keep == nil || keep(e)) {
			out[e.Index] = e.Serial
		}
	}
	for i, d := range w.dormant {
		if d.class != noDormantEntity {
			out[i] = d.serial
		}
	}
	return out
}
