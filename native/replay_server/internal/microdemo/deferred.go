package microdemo

import (
	"maps"
	"math"

	"dolly/replay_server/internal/entity"
)

// flushHorizon bounds the deferred destroy delay in seconds. The delay is the sum of the
// entity's two interpolation amounts (C_BaseEntity vtable +0x3C0), well under a second.
const flushHorizon = 5.0

type handle struct {
	index  int32
	serial uint32
}

type goneSet struct {
	m      map[handle]uint32
	shared bool
}

func (g *goneSet) snapshot() goneSet {
	g.shared = true
	return goneSet{m: g.m, shared: true}
}

func (g *goneSet) cow() {
	if !g.shared {
		return
	}
	if len(g.m) > 0 {
		g.m = maps.Clone(g.m)
	} else {
		g.m = nil
	}
	g.shared = false
}

func (g *goneSet) len() int { return len(g.m) }

func (w *writer) flushTicks() uint32 {
	return uint32(math.Ceil(flushHorizon / float64(w.ix.Signon.Schema.TickInterval)))
}

func (w *writer) forget(index int32, serial uint32, at uint32) {
	w.gone.cow()
	if w.gone.m == nil {
		w.gone.m = map[handle]uint32{}
	}
	w.gone.m[handle{index, serial}] = at
}

func (w *writer) prune(now uint32) {
	if len(w.gone.m) == 0 {
		return
	}
	ft := w.flushTicks()
	expired := false
	for _, at := range w.gone.m {
		if now-at >= ft {
			expired = true
			break
		}
	}
	if !expired {
		return
	}
	w.gone.cow()
	for h, at := range w.gone.m {
		if now-at >= ft {
			delete(w.gone.m, h)
		}
	}
	if len(w.gone.m) == 0 {
		w.gone.m = nil
	}
}

func (w *writer) recreates(st *entity.State) bool {
	for h := range w.gone.m {
		if int(h.index) >= len(st.Ents) {
			continue
		}
		if e := st.Ents[h.index]; e != nil && e.Serial == h.serial && e.Active && (w.keep == nil || w.keep(e)) {
			return true
		}
	}
	return false
}

func (w *writer) watching(now uint32) bool {
	return w.gone.len() > 0 && w.sought && now-w.seekServer < w.flushTicks()
}

func (w *writer) clientHandles(st *entity.State, keep func(*entity.Entity) bool) map[int32]uint32 {
	out := make(map[int32]uint32, 1024)
	for _, e := range st.Ents {
		if e != nil && e.Active && (keep == nil || keep(e)) {
			out[e.Index] = e.Serial
		}
	}
	for i, d := range w.dormant.m {
		if d.class != noDormantEntity {
			out[i] = d.serial
		}
	}
	return out
}
