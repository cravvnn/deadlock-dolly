package stream_test

import (
	"fmt"
	"sort"

	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/microdemo"
)

// engineModel applies PacketEntities the way CNetworkGameClient does (engine2.dll,
// cl_ents_parse.cpp), to catch any packet the game would apply differently from what the
// server meant:
//
//   - a delta decodes against the frame whose tick equals delta_from exactly; without it the
//     packet is dropped ("Cannot process snapshot tick %d, it is a delta from tick %d, which
//     we do not have");
//   - headers walk the old frame's transmitted entities with a cursor. Entities the cursor
//     passes are preserved (OnPreserveEntity needs a client entity); leave (0b01) and delete
//     (0b11) act on the cursor entity whatever index the header names; an update always
//     advances the cursor; a create advances it only when the indices match;
//   - the non-transmitted (dormant) set carries over from the old frame and only
//     non_transmitted_entities edits it;
//   - a reconcile pass deletes every client entity neither transmitted, dormant nor deleted;
//   - every delete queues a deferred destroy of the entity handle (client.dll
//     QueueDeferredSuspendedDestroys) that expires deferDelay ticks later; after each frame
//     (FrameNetUpdate) every expired entry destroys the client entity under its index when
//     the serial still matches, so an entity re-created under the same handle before the
//     entry expires is destroyed under the server.
//
// The real server's stream never trips it (TestServerStreamMatchesEngineModel), and it also
// flags an entity both transmitted and dormant, which the server never sends.
type engineModel struct {
	frames map[uint32]*engineFrame
	latest uint32
	// client holds the serial of every client entity, transmitted or dormant.
	client map[int32]uint32
	// errs lists the violations in order.
	errs []string
	// reconciled counts entities the reconcile pass deleted.
	reconciled int
	// deferred is the deferred destroy queue in expiry order.
	deferred []deferredDestroy
	// drained counts expired entries, destroyed counts the ones that destroyed an entity.
	drained, destroyed int
}

// deferDelay is the model's deferred destroy delay in server ticks: one second, above the
// client's (twice the interpolation amount) and below the server's flush horizon.
const deferDelay = 64

type deferredDestroy struct {
	index  int32
	serial uint32
	expire uint32
}

type engineFrame struct {
	transmitted map[int32]bool
	dormant     map[int32]bool
}

func newEngineModel() *engineModel {
	return &engineModel{frames: map[uint32]*engineFrame{}, client: map[int32]uint32{}}
}

func (m *engineModel) fail(format string, args ...any) {
	if len(m.errs) < 64 {
		m.errs = append(m.errs, fmt.Sprintf(format, args...))
	}
}

func sortedSet(s map[int32]bool) []int32 {
	out := make([]int32, 0, len(s))
	for i := range s {
		out = append(out, i)
	}
	sort.Slice(out, func(a, b int) bool { return out[a] < out[b] })
	return out
}

const noCursor = int32(1 << 30)

// apply plays one PacketEntities.
func (m *engineModel) apply(e *index.Entities) {
	pe := e.Msg
	tick := pe.GetServerTick()
	nt, err := microdemo.ReadNonTransmitted(pe.GetNonTransmittedEntities())
	if err != nil {
		m.fail("server tick %d: non_transmitted_entities: %v", tick, err)
		return
	}
	nf := &engineFrame{transmitted: map[int32]bool{}, dormant: map[int32]bool{}}
	deleted := map[int32]bool{}
	if e.Full {
		for _, op := range e.Ops {
			if op.Cmd == entity.CmdCreate {
				if old, ok := m.client[op.Index]; ok && old != op.Serial {
					m.queueDestroy(op.Index, old, tick)
				}
				m.client[op.Index] = op.Serial
				nf.transmitted[op.Index] = true
			}
		}
		if tick < m.latest {
			m.frames = map[uint32]*engineFrame{}
		}
	} else {
		from := uint32(pe.GetDeltaFrom())
		old := m.frames[from]
		if old == nil {
			m.fail("server tick %d: delta from %d, which the client does not have", tick, from)
			return
		}
		if from != m.latest {
			m.fail("server tick %d: delta from %d while the client's newest frame is %d", tick, from, m.latest)
		}
		cursor := sortedSet(old.transmitted)
		next := func() int32 {
			if len(cursor) == 0 {
				return noCursor
			}
			return cursor[0]
		}
		advance := func() {
			if len(cursor) > 0 {
				cursor = cursor[1:]
			}
		}
		preserve := func(i int32) {
			if _, ok := m.client[i]; !ok {
				m.fail("server tick %d: OnPreserveEntity: missing client entity %d", tick, i)
			}
			nf.transmitted[i] = true
		}
		ops := append([]entity.Op(nil), e.Ops...)
		sort.SliceStable(ops, func(a, b int) bool { return ops[a].Index < ops[b].Index })
		for _, op := range ops {
			for next() < op.Index {
				preserve(next())
				advance()
			}
			switch op.Cmd {
			case entity.CmdCreate:
				if next() == op.Index {
					advance()
				}
				if old, ok := m.client[op.Index]; ok && old != op.Serial {
					m.queueDestroy(op.Index, old, tick)
				}
				m.client[op.Index] = op.Serial
				nf.transmitted[op.Index] = true
			case entity.CmdUpdate:
				if next() != op.Index {
					m.fail("server tick %d: update of %d, not in frame %d (cursor %d)", tick, op.Index, from, next())
				}
				if _, ok := m.client[op.Index]; !ok {
					m.fail("server tick %d: CopyExistingEntity: missing client entity %d", tick, op.Index)
				}
				nf.transmitted[op.Index] = true
				advance()
			case entity.CmdLeave, entity.CmdDelete:
				target := next()
				if target != op.Index {
					m.fail("server tick %d: command %d for %d, not in frame %d, acts on %d", tick, op.Cmd, op.Index, from, target)
				}
				if op.Cmd == entity.CmdDelete && target != noCursor {
					deleted[target] = true
					if old, ok := m.client[target]; ok {
						m.queueDestroy(target, old, tick)
					}
					delete(m.client, target)
				}
				advance()
			}
		}
		for next() != noCursor {
			preserve(next())
			advance()
		}
		for i := range old.dormant {
			nf.dormant[i] = true
		}
	}
	for _, x := range nt {
		if x.Left {
			nf.dormant[x.Index] = true
		} else {
			delete(nf.dormant, x.Index)
		}
	}
	for i := range nf.dormant {
		if nf.transmitted[i] {
			m.fail("server tick %d: entity %d both transmitted and dormant", tick, i)
		}
	}
	for i := range m.client {
		if !nf.transmitted[i] && !deleted[i] && !nf.dormant[i] {
			m.reconciled++
			m.queueDestroy(i, m.client[i], tick)
			delete(m.client, i)
		}
	}
	m.frames[tick] = nf
	m.latest = tick
	m.drain(tick)
	if !e.Full {
		for t := range m.frames {
			if t < uint32(pe.GetDeltaFrom()) {
				delete(m.frames, t)
			}
		}
	}
}

// queueDestroy queues the deferred destroy of a handle deleted at server tick tick.
func (m *engineModel) queueDestroy(i int32, serial uint32, tick uint32) {
	m.deferred = append(m.deferred, deferredDestroy{index: i, serial: serial, expire: tick + deferDelay})
}

// drain runs QueueDeferredSuspendedDestroys at server tick now. The frame still lists a
// destroyed entity, so the next packet that preserves or updates it fails as in the client.
func (m *engineModel) drain(now uint32) {
	n := 0
	for n < len(m.deferred) && m.deferred[n].expire <= now {
		d := m.deferred[n]
		n++
		m.drained++
		if ser, ok := m.client[d.index]; ok && ser == d.serial {
			m.destroyed++
			m.fail("server tick %d: QueueDeferredSuspendedDestroys destroyed re-created entity %d (serial %d)", now, d.index, d.serial)
			delete(m.client, d.index)
		}
	}
	m.deferred = m.deferred[n:]
}

// expect lists where the client differs from replay state st under hide: it must transmit
// exactly the shown active entities with their serials, and keep no dormant entity where
// the replay holds another entity, an active one or a hidden one. (A dormant entity the
// replay state lacks altogether is not flagged: states rebuilt from a keyframe that follows
// a DEM_FullPacket do not list the entities dormant before it.)
func (m *engineModel) expect(st *entity.State, hide func(*entity.Entity) bool) []string {
	var out []string
	f := m.frames[m.latest]
	if f == nil {
		return []string{"no frame"}
	}
	add := func(format string, args ...any) {
		if len(out) < 8 {
			out = append(out, fmt.Sprintf(format, args...))
		}
	}
	shown := func(e *entity.Entity) bool { return e != nil && (hide == nil || !hide(e)) }
	for i, e := range st.Ents {
		want := shown(e) && e.Active
		has := f.transmitted[int32(i)]
		if want != has || want && m.client[int32(i)] != e.Serial {
			add("entity %d: transmitted %v, replay %v", i, has, want)
		}
	}
	for i := range f.dormant {
		ser, held := m.client[i]
		if !held || f.transmitted[i] {
			continue
		}
		e := st.Ents[i]
		if e != nil && (!shown(e) || e.Active || e.Serial != ser) {
			add("entity %d: the client keeps dormant serial %d the replay does not", i, ser)
		}
	}
	return out
}
