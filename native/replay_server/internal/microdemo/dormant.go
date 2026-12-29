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

type dormantSet struct {
	m      map[int32]dormantEnt
	shared bool
}

func (d *dormantSet) snapshot() dormantSet {
	d.shared = true
	return dormantSet{m: d.m, shared: true}
}

func (d *dormantSet) cow() {
	if !d.shared {
		return
	}
	if len(d.m) > 0 {
		d.m = maps.Clone(d.m)
	} else {
		d.m = nil
	}
	d.shared = false
}

func (d *dormantSet) fullFrame(nt []NonTransmitted) dormantSet {
	if len(nt) == 0 {
		return dormantSet{}
	}
	out := make(map[int32]dormantEnt, len(nt))
	for _, x := range nt {
		if !x.Left {
			continue
		}
		if held, ok := d.m[x.Index]; ok {
			out[x.Index] = held
		} else {
			out[x.Index] = dormantEnt{class: noDormantEntity}
		}
	}
	return dormantSet{m: out}
}

func (d *dormantSet) apply(nt []NonTransmitted, st *entity.State, drop func(int32, uint32)) {
	if len(nt) == 0 {
		return
	}
	d.cow()
	if d.m == nil {
		d.m = make(map[int32]dormantEnt, len(nt))
	}
	for _, x := range nt {
		if !x.Left {
			if held, ok := d.m[x.Index]; ok && drop != nil && held.class != noDormantEntity {
				var e *entity.Entity
				if int(x.Index) < len(st.Ents) {
					e = st.Ents[x.Index]
				}
				if e == nil || !e.Active || e.Serial != held.serial {
					drop(x.Index, held.serial)
				}
			}
			delete(d.m, x.Index)
			continue
		}
		held := dormantEnt{class: noDormantEntity}
		if int(x.Index) < len(st.Ents) {
			if e := st.Ents[x.Index]; e != nil {
				held = dormantEnt{serial: e.Serial, class: e.Class.ID}
			}
		}
		d.m[x.Index] = held
	}
}

func (d *dormantSet) applyMessage(nt *protocol.CSVCMsg_PacketEntitiesNonTransmittedEntitiesT, st *entity.State, drop func(int32, uint32)) error {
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

func (d *dormantSet) seek(ops []entity.Op, from, to *entity.State, keep func(*entity.Entity) bool) []NonTransmitted {
	var out []NonTransmitted
	touched := make(map[int32]bool, len(ops))
	for _, op := range ops {
		touched[op.Index] = true
		switch op.Cmd {
		case entity.CmdLeave:
			d.cow()
			if d.m == nil {
				d.m = make(map[int32]dormantEnt)
			}
			held := dormantEnt{class: noDormantEntity}
			if e := from.Ents[op.Index]; e != nil {
				held = dormantEnt{serial: e.Serial, class: e.Class.ID}
			}
			d.m[op.Index] = held
			out = append(out, NonTransmitted{op.Index, true})
		case entity.CmdCreate, entity.CmdDelete:
			if _, ok := d.m[op.Index]; ok {
				d.cow()
				delete(d.m, op.Index)
				out = append(out, NonTransmitted{op.Index, false})
			}
		}
	}
	var dropIDs []int32
	for i, held := range d.m {
		if touched[i] {
			continue
		}
		var e *entity.Entity
		if int(i) < len(to.Ents) {
			e = to.Ents[i]
			if e != nil && keep != nil && !keep(e) {
				e = nil
			}
		}
		if e != nil && !e.Active && (held.class == noDormantEntity || held.class == e.Class.ID && held.serial == e.Serial) {
			continue
		}
		dropIDs = append(dropIDs, i)
	}
	if len(dropIDs) > 0 {
		d.cow()
		for _, i := range dropIDs {
			delete(d.m, i)
			out = append(out, NonTransmitted{i, false})
		}
	}
	slices.SortFunc(out, func(a, b NonTransmitted) int { return int(a.Index) - int(b.Index) })
	return out
}
