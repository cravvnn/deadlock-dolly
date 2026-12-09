package microdemo

import (
	"maps"
	"slices"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/entity"
)

// The client keeps a non-transmitted (dormant) set beside each entity frame
// (CNetworkGameClient, cl_ents_parse.cpp). It is copied from the delta_from frame and edited
// only by non_transmitted_entities: a set bit marks an entity that left the PVS, a clear bit
// one that re-entered. After every PacketEntities the client deletes each of its entities
// that is neither transmitted nor in the set. The server keeps the two sets disjoint: every
// create of a set index carries a clear bit in the same packet, and a dormant entity it
// drops is cleared rather than deleted (a delete header acts on the delta_from frame's
// transmitted entities only).

// dormantEnt is one index of the client's non-transmitted set and the entity the client
// keeps under it.
type dormantEnt struct {
	serial uint32
	// class is the entity's class id, or noDormantEntity when the bit holds no entity (a
	// non-delta frame lists dormant entities without creating them).
	class int32
}

const noDormantEntity = -1

// dormantSet mirrors the client's non-transmitted set.
type dormantSet map[int32]dormantEnt

func (d dormantSet) clone() dormantSet { return maps.Clone(d) }

// fullFrame applies the non_transmitted_entities of a non-delta frame: the set starts
// empty, and entities the client kept dormant survive only under a listed index.
func (d dormantSet) fullFrame(nt []NonTransmitted) dormantSet {
	out := make(dormantSet, len(nt))
	for _, x := range nt {
		if !x.Left {
			continue
		}
		if held, ok := d[x.Index]; ok {
			out[x.Index] = held
		} else {
			out[x.Index] = dormantEnt{class: noDormantEntity}
		}
	}
	return out
}

// apply applies a delta frame's non_transmitted_entities. st is the replay state after the
// frame: an entity that leaves the PVS stays in it, inactive. drop, when set, is called with
// every dormant entity a cleared bit makes the client delete.
func (d dormantSet) apply(nt []NonTransmitted, st *entity.State, drop func(int32, uint32)) {
	for _, x := range nt {
		if !x.Left {
			if held, ok := d[x.Index]; ok && drop != nil && held.class != noDormantEntity {
				var e *entity.Entity
				if int(x.Index) < len(st.Ents) {
					e = st.Ents[x.Index]
				}
				if e == nil || !e.Active || e.Serial != held.serial {
					drop(x.Index, held.serial)
				}
			}
			delete(d, x.Index)
			continue
		}
		held := dormantEnt{class: noDormantEntity}
		if int(x.Index) < len(st.Ents) {
			if e := st.Ents[x.Index]; e != nil {
				held = dormantEnt{serial: e.Serial, class: e.Class.ID}
			}
		}
		d[x.Index] = held
	}
}

// applyMessage applies the non_transmitted_entities of a delta PacketEntities.
func (d dormantSet) applyMessage(nt *protocol.CSVCMsg_PacketEntitiesNonTransmittedEntitiesT, st *entity.State, drop func(int32, uint32)) error {
	if nt.GetHeaderCount() == 0 {
		return nil
	}
	list, err := ReadNonTransmitted(nt)
	if err != nil {
		return err
	}
	d.apply(list, st, drop)
	return nil
}

// seek returns the non_transmitted_entities of a delta seek with ops, from the entities the
// client transmits (from, under its filter) to the target (to, under the new filter), and
// updates the set:
//
//   - a leave sets the bit of the entity it leaves dormant;
//   - a create over a set bit clears it, as the server does when an entity re-enters;
//   - every other set bit is cleared, so the client deletes the entity it keeps there, unless
//     the target keeps the same entity dormant (or the bit holds no entity and the target
//     has a dormant entity there).
func (d dormantSet) seek(ops []entity.Op, from, to *entity.State) []NonTransmitted {
	var out []NonTransmitted
	touched := make(map[int32]bool, len(ops))
	for _, op := range ops {
		touched[op.Index] = true
		switch op.Cmd {
		case entity.CmdLeave:
			held := dormantEnt{class: noDormantEntity}
			if e := from.Ents[op.Index]; e != nil {
				held = dormantEnt{serial: e.Serial, class: e.Class.ID}
			}
			d[op.Index] = held
			out = append(out, NonTransmitted{op.Index, true})
		case entity.CmdCreate, entity.CmdDelete:
			if _, ok := d[op.Index]; ok {
				delete(d, op.Index)
				out = append(out, NonTransmitted{op.Index, false})
			}
		}
	}
	for i, held := range d {
		if touched[i] {
			continue
		}
		var e *entity.Entity
		if int(i) < len(to.Ents) {
			e = to.Ents[i]
		}
		if e != nil && !e.Active && (held.class == noDormantEntity || held.class == e.Class.ID && held.serial == e.Serial) {
			continue
		}
		delete(d, i)
		out = append(out, NonTransmitted{i, false})
	}
	slices.SortFunc(out, func(a, b NonTransmitted) int { return int(a.Index) - int(b.Index) })
	return out
}
