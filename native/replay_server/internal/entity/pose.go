package entity

import (
	"sort"
	"sync"

	"dolly/replay_server/internal/s2"
)

// PoseRecipeName is the AnimGraph2 dynamic pose recipe. Its first four bytes hold the
// little-endian server tick the recipe was built on; the client rejects a recipe whose tick
// does not match its own clock, so the tick moves with every rebase.
const PoseRecipeName = "CBodyComponent.m_animationController.m_SerializePoseRecipeAG2Dynamic"

// NoInterpSerialNames are the model-state counters that, like the interpolation frame, make
// the client drop interpolation and pose history when they change.
var NoInterpSerialNames = []string{
	"CBodyComponent.m_skeletonInstance.m_modelState.m_nAnimStateNoInterpSerialNumber",
	"CBodyComponent.m_skeletonInstance.m_modelState.m_nRootBoneOffsetResetSerialNumber",
}

// PoseTickBytes is the size of the tick at the head of the pose recipe.
const PoseTickBytes = 4

// PosePaths locates the pose recipe of a class: its length and its first four elements.
type PosePaths struct {
	Length s2.Path
	Elem   [PoseTickBytes]s2.Path
}

// Has reports whether p is the recipe length or one of the tick bytes.
func (pp *PosePaths) Has(p s2.Path) bool {
	if p == pp.Length {
		return true
	}
	return pp.Byte(p) >= 0
}

// Byte returns which tick byte p is, or -1.
func (pp *PosePaths) Byte(p s2.Path) int {
	for i := range pp.Elem {
		if pp.Elem[i] == p {
			return i
		}
	}
	return -1
}

var poseCache, serialCache sync.Map

// PoseRecipePaths returns the class's pose recipe paths, or nil when it has none of the
// expected shape: a variable array of fixed 8-bit elements.
func PoseRecipePaths(c *s2.Class) *PosePaths {
	if v, ok := poseCache.Load(c); ok {
		return v.(*PosePaths)
	}
	out := posePaths(c)
	poseCache.Store(c, out)
	return out
}

func posePaths(c *s2.Class) *PosePaths {
	if c == nil || c.Serializer == nil {
		return nil
	}
	first, ok := c.PathOf(PoseRecipeName + ".0")
	if !ok || first.N < 2 {
		return nil
	}
	l, ok := c.Serializer.Resolve(first)
	if !ok || l.Field == nil || l.Field.Model != s2.ModelVariableArray || l.Field.Child == nil || l.Field.Child.Kind != s2.DFixed8 {
		return nil
	}
	pp := &PosePaths{Length: first}
	pp.Length.N--
	pp.Length.P[pp.Length.N] = 0
	for i := range pp.Elem {
		pp.Elem[i] = pp.Length.Append(i)
	}
	return pp
}

// NoInterpSerialPaths returns the class's 8-bit no-interpolation serial counters.
func NoInterpSerialPaths(c *s2.Class) []s2.Path {
	if v, ok := serialCache.Load(c); ok {
		return v.([]s2.Path)
	}
	var out []s2.Path
	if c != nil && c.Serializer != nil {
		for _, name := range NoInterpSerialNames {
			p, ok := c.PathOf(name)
			if !ok {
				continue
			}
			if l, ok := c.Serializer.Resolve(p); ok && l.Role == s2.RoleValue && l.Dec != nil && l.Dec.Kind == s2.DFixed8 {
				out = append(out, p)
			}
		}
	}
	serialCache.Store(c, out)
	return out
}

// Getter reads one value of an entity.
type Getter func(p s2.Path) (s2.Value, bool)

// TickShift maps a source server tick to the tick the client runs on.
type TickShift func(uint64) uint64

// PoseTick reads the recipe tick, or false when the recipe is shorter than four bytes.
func PoseTick(pp *PosePaths, get Getter) (uint32, bool) {
	if pp == nil {
		return 0, false
	}
	lv, ok := get(pp.Length)
	if !ok {
		return 0, false
	}
	n, ok := lv.Uvarint()
	if !ok || n < PoseTickBytes {
		return 0, false
	}
	var u uint32
	for i := range pp.Elem {
		v, ok := get(pp.Elem[i])
		if !ok {
			return 0, false
		}
		u |= uint32(v.W&0xff) << (8 * i)
	}
	return u, true
}

// ShiftPoseTick applies shift to a recipe tick. Zero and ticks with the top bit set are
// sentinels and keep their value.
func ShiftPoseTick(u uint32, shift TickShift) uint32 {
	if shift == nil || u == 0 || u >= 1<<31 {
		return u
	}
	return uint32(shift(uint64(u)))
}

// RebasePose rewrites the recipe tick in changes, which hold the writes of one entity in
// path order. When force is set, or changes touch the recipe length or a tick byte, all
// four bytes are written with the shifted tick of the entity's current values (get), so a
// carry across bytes never leaves the client with a mix of shifted and unshifted bytes.
// Other recipe bytes and recipes shorter than four bytes are left as they are. changes is
// not modified; a new slice is returned when anything is written.
func RebasePose(c *s2.Class, get Getter, changes []Change, shift TickShift, force bool) []Change {
	pp := PoseRecipePaths(c)
	if pp == nil || shift == nil {
		return changes
	}
	if !force {
		touched := false
		for i := range changes {
			if pp.Has(changes[i].Path) {
				touched = true
				break
			}
		}
		if !touched {
			return changes
		}
	}
	u, ok := PoseTick(pp, get)
	if !ok {
		return changes
	}
	s := ShiftPoseTick(u, shift)
	out := make([]Change, len(changes), len(changes)+PoseTickBytes)
	copy(out, changes)
	for i := range pp.Elem {
		out = upsert(c, out, pp.Elem[i], s2.Value{W: uint64(s>>(8*i)) & 0xff, N: 8})
	}
	return out
}

// upsert writes v at p into path-ordered changes.
func upsert(c *s2.Class, changes []Change, p s2.Path, v s2.Value) []Change {
	j := sort.Search(len(changes), func(j int) bool { return !changes[j].Path.Less(p) })
	ch := change(c, p, v)
	if j < len(changes) && changes[j].Path == p {
		changes[j] = ch
		return changes
	}
	changes = append(changes, Change{})
	copy(changes[j+1:], changes[j:])
	changes[j] = ch
	return changes
}

// FieldsGetter reads from a field tree.
func FieldsGetter(f *Fields) Getter {
	return func(p s2.Path) (s2.Value, bool) {
		if f == nil {
			return s2.Value{}, false
		}
		return f.Get(p)
	}
}
