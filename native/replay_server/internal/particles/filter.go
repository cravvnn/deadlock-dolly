package particles

import (
	"slices"
	"sort"
)

// Filter selects the particle systems a client is not sent: every system (HideAll), the
// systems in Hidden, or every system but Solo. The zero Filter hides nothing.
type Filter struct {
	HideAll bool
	Hidden  map[uint64]bool
	// Solo, when not zero, is the one system shown.
	Solo uint64
}

// MaxHidden bounds the hidden set a control request may carry.
const MaxHidden = 1024

// NewFilter builds a filter from a control request's fields.
func NewFilter(hideAll bool, hidden []uint64, solo uint64) Filter {
	f := Filter{HideAll: hideAll, Solo: solo}
	if len(hidden) > 0 {
		f.Hidden = make(map[uint64]bool, len(hidden))
		for _, h := range hidden {
			f.Hidden[h] = true
		}
	}
	return f
}

// Active reports whether the filter hides anything.
func (f Filter) Active() bool { return f.HideAll || f.Solo != 0 || len(f.Hidden) > 0 }

// Suppressed reports whether a system is withheld from the client.
func (f Filter) Suppressed(hash uint64) bool {
	if f.HideAll {
		return true
	}
	if f.Solo != 0 {
		return hash != f.Solo
	}
	return f.Hidden[hash]
}

// Equal reports whether two filters withhold the same systems in every case.
func (f Filter) Equal(o Filter) bool {
	if f.HideAll != o.HideAll || f.Solo != o.Solo || len(f.Hidden) != len(o.Hidden) {
		return false
	}
	for h := range f.Hidden {
		if !o.Hidden[h] {
			return false
		}
	}
	return true
}

// HiddenList returns the hidden systems in ascending order.
func (f Filter) HiddenList() []uint64 {
	out := make([]uint64, 0, len(f.Hidden))
	for h := range f.Hidden {
		out = append(out, h)
	}
	slices.Sort(out)
	return out
}

// Linger is how long a system stays in the live list after its last instance ends, in
// ticks (4 s at 64 Hz), so the list does not flicker during a fight.
const Linger = 256

// MaxCatalog bounds the systems one catalog lists.
const MaxCatalog = 128

// CatalogItem is one particle system around a replay tick.
type CatalogItem struct {
	Hash      uint64 `json:"hash"`
	Path      string `json:"path"`
	Name      string `json:"name"`
	Owner     string `json:"owner"`
	Category  int    `json:"category"`
	Instances int    `json:"instances"`
	Emitting  bool   `json:"emitting"`
	LastTick  uint32 `json:"last_tick"`
	Entity    uint32 `json:"entity"`
	Hidden    bool   `json:"hidden"`
	Solo      bool   `json:"solo"`
}

// Catalog lists the systems showing at tick t or ended within linger ticks before it,
// emitting first, then most recently seen, then by path. Instances counts those showing at
// t. Hidden systems are listed whether or not they are live, so a mute can be undone.
func (ix *Index) Catalog(t, linger uint32, names Names, f Filter) []CatalogItem {
	lo := uint32(0)
	if t > linger {
		lo = t - linger
	}
	byHash := map[uint64]*CatalogItem{}
	visit := func(r *Rec) {
		if r.Create > t {
			return
		}
		end := r.End(ix.Lifetime)
		if end <= lo {
			return
		}
		it := byHash[r.NameHash]
		if it == nil {
			it = &CatalogItem{Hash: r.NameHash, Entity: r.Entity}
			byHash[r.NameHash] = it
		}
		seen := min(end-1, t)
		if end > t {
			it.Instances++
			it.Emitting = true
			seen = t
		}
		if seen >= it.LastTick {
			it.LastTick = seen
			if r.Entity != 0xffffff {
				it.Entity = r.Entity
			}
		}
	}
	first, last := int(lo/bucketTicks), int(t/bucketTicks)
	if last < len(ix.buckets) {
		seen := map[int32]bool{}
		for k := first; k <= last; k++ {
			for _, i := range ix.buckets[k] {
				if !seen[i] {
					seen[i] = true
					visit(ix.Recs[i])
				}
			}
		}
	} else {
		for _, r := range ix.Recs {
			visit(r)
		}
	}
	for h := range f.Hidden {
		if byHash[h] == nil {
			byHash[h] = &CatalogItem{Hash: h, Entity: 0xffffff}
		}
	}
	if f.Solo != 0 && byHash[f.Solo] == nil {
		byHash[f.Solo] = &CatalogItem{Hash: f.Solo, Entity: 0xffffff}
	}
	out := make([]CatalogItem, 0, len(byHash))
	for _, it := range byHash {
		it.Path = names.Path(it.Hash)
		info := Classify(it.Path)
		it.Name, it.Owner, it.Category = info.Name, info.Owner, info.Category
		it.Hidden = f.Hidden[it.Hash]
		it.Solo = f.Solo != 0 && f.Solo == it.Hash
		out = append(out, *it)
	}
	order := func(a, b CatalogItem) bool {
		if a.Emitting != b.Emitting {
			return a.Emitting
		}
		if a.LastTick != b.LastTick {
			return a.LastTick > b.LastTick
		}
		return a.Path < b.Path
	}
	if len(out) > MaxCatalog {
		// A muted or soloed system is never the one cut, so its mute can always be undone.
		sort.Slice(out, func(i, j int) bool {
			if pa, pb := out[i].Hidden || out[i].Solo, out[j].Hidden || out[j].Solo; pa != pb {
				return pa
			}
			return order(out[i], out[j])
		})
		out = out[:MaxCatalog]
	}
	sort.Slice(out, func(i, j int) bool { return order(out[i], out[j]) })
	return out
}
