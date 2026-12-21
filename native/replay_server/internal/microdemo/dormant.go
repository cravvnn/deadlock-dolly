package microdemo

import (
	"maps"
	"slices"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/entity"
)

type dormantEnt struct {
	serial uint32
	class int32
}

const noDormantEntity = -1

type dormantSet map[int32]dormantEnt

func (d dormantSet) clone() dormantSet { return maps.Clone(d) }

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
