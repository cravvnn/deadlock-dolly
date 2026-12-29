package entity

import (
	"sort"
	"sync"

	"dolly/replay_server/internal/s2"
)

const PoseRecipeName = "CBodyComponent.m_animationController.m_SerializePoseRecipeAG2Dynamic"

var NoInterpSerialNames = []string{
	"CBodyComponent.m_skeletonInstance.m_modelState.m_nAnimStateNoInterpSerialNumber",
	"CBodyComponent.m_skeletonInstance.m_modelState.m_nRootBoneOffsetResetSerialNumber",
}

const PoseTickBytes = 4

type PosePaths struct {
	Length s2.Path
	Elem   [PoseTickBytes]s2.Path
}

func (pp *PosePaths) Has(p s2.Path) bool {
	if p == pp.Length {
		return true
	}
	return pp.Byte(p) >= 0
}

func (pp *PosePaths) Byte(p s2.Path) int {
	for i := range pp.Elem {
		if pp.Elem[i] == p {
			return i
		}
	}
	return -1
}

var poseCache, serialCache sync.Map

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

type Getter func(p s2.Path) (s2.Value, bool)

type TickShift func(uint64) uint64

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

func ShiftPoseTick(u uint32, shift TickShift) uint32 {
	if shift == nil || u == 0 || u >= 1<<31 {
		return u
	}
	return uint32(shift(uint64(u)))
}

func RebasePose(c *s2.Class, get Getter, changes []Change, shift TickShift, force bool) []Change {
	return rebasePose(c, get, changes, shift, force, true)
}

func rebasePoseInPlace(c *s2.Class, get Getter, changes []Change, shift TickShift, force bool) []Change {
	return rebasePose(c, get, changes, shift, force, false)
}

func rebasePose(c *s2.Class, get Getter, changes []Change, shift TickShift, force, copySlice bool) []Change {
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
	out := changes
	if copySlice {
		out = make([]Change, len(changes), len(changes)+PoseTickBytes)
		copy(out, changes)
	}
	for i := range pp.Elem {
		out = upsert(c, out, pp.Elem[i], s2.Value{W: uint64(s>>(8*i)) & 0xff, N: 8})
	}
	return out
}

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

func FieldsGetter(f *Fields) Getter {
	return func(p s2.Path) (s2.Value, bool) {
		if f == nil {
			return s2.Value{}, false
		}
		return f.Get(p)
	}
}
