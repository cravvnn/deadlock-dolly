package particles

import (
	"math"
	"sort"
	"strings"

	"github.com/paralin/s2replay/protocol"
)

const (
	DefaultLiftMaxParticles = 145
	DefaultLiftMaxTracers   = 450
	MaxCpSamplesPerParticle = 64
	invalidEntityHandle     = 0xffffff
)

// BulletEvent is a compact decoded GE_FireBullets (450) record indexed per tick.
type BulletEvent struct {
	Tick          uint32
	Origin        [3]float32
	Angles        [3]float32
	ShooterEntity uint32
	TracerHash    uint64
	MaxRange      float32
	MuzzleNumber  int32
}

// CpSample is one timestamped world-space sample for a particle control point (CP0..CP3).
type CpSample struct {
	Tick uint32     `json:"tick"`
	CP   int32      `json:"cp"`
	Pos  [3]float32 `json:"pos"`
}

// LiftParticle is one resolved stock particle instance active during a lifted span.
type LiftParticle struct {
	Index          uint32     `json:"index"`
	NameHash       uint64     `json:"name_hash"`
	Path           string     `json:"path"`
	StartTick      uint32     `json:"start_tick"`
	EndTick        uint32     `json:"end_tick"`
	EntityHandle   uint32     `json:"entity_handle"`
	AttachType     int32      `json:"attach_type"`
	AttachmentName string     `json:"attachment_name,omitempty"`
	Offset         [3]float32 `json:"offset,omitempty"`
	CpSamples      []CpSample `json:"cp_samples,omitempty"`
}

// LiftTracer is one decoded GE_FireBullets (450) shot within a lifted span.
type LiftTracer struct {
	Tick          uint32     `json:"tick"`
	Origin        [3]float32 `json:"origin"`
	Angles        [3]float32 `json:"angles"`
	ShooterEntity uint32     `json:"shooter_entity"`
	TracerHash    uint64     `json:"tracer_hash,omitempty"`
	TracerPath    string     `json:"tracer_path,omitempty"`
	MaxRange      float32    `json:"max_range"`
	MuzzleNumber  int32      `json:"muzzle_number"`
}

// LiftSpanResult is returned by OpLiftFxSpan for Replay-to-Stage FX lifting.
type LiftSpanResult struct {
	StartTick uint32         `json:"start_tick"`
	EndTick   uint32         `json:"end_tick"`
	TickRate  float64        `json:"tick_rate"`
	Particles []LiftParticle `json:"particles"`
	Tracers   []LiftTracer   `json:"tracers"`
}

// DecodeFireBullets decodes a raw GE_FireBullets (450) CMsgFireBullets payload.
func DecodeFireBullets(tick uint32, data []byte) (BulletEvent, error) {
	m := &protocol.CMsgFireBullets{}
	if err := m.UnmarshalVT(data); err != nil {
		return BulletEvent{}, err
	}
	var ev BulletEvent
	ev.Tick = tick
	if o := m.GetOrigin(); o != nil {
		ev.Origin = [3]float32{o.GetX(), o.GetY(), o.GetZ()}
	}
	if a := m.GetAngles(); a != nil {
		ev.Angles = [3]float32{a.GetX(), a.GetY(), a.GetZ()}
	} else if a := m.GetAnglesOriginal(); a != nil {
		ev.Angles = [3]float32{a.GetX(), a.GetY(), a.GetZ()}
	}
	if m.ShooterEntity != nil && m.GetShooterEntity() != -1 {
		ev.ShooterEntity = uint32(m.GetShooterEntity())
	}
	if tr := m.GetTracerReplacement(); tr != nil {
		ev.TracerHash = tr.GetTracerResourceId()
	}
	if ev.TracerHash == 0 {
		for _, add := range m.GetTracerAdditional() {
			if add != nil && add.GetTracerResourceId() != 0 {
				ev.TracerHash = add.GetTracerResourceId()
				break
			}
		}
	}
	ev.MaxRange = m.GetMaxRange()
	ev.MuzzleNumber = m.GetMuzzleNumber()
	return ev, nil
}

var excludedLiftPrefixes = []string{
	"particles/ui/",
	"particles/hud/",
	"particles/skybox/",
	"particles/ambient/",
	"particles/weather/",
	"particles/dev/",
	"particles/editor/",
	"particles/map_",
}

var excludedLiftSubstrings = []string{
	"/ui/",
	"/hud/",
	"/skybox",
	"skybox_",
	"/ambient/",
	"_ambient",
	"minimap",
	"overhead_",
	"healthbar",
	"ping_",
}

func isExcludedLiftPath(path string) bool {
	p := NormalizePath(path)
	if !strings.HasPrefix(p, "particles/") || !strings.HasSuffix(p, ".vpcf") {
		return true
	}
	if strings.Contains(p, "..") || strings.Contains(p, "//") {
		return true
	}
	for _, pref := range excludedLiftPrefixes {
		if strings.HasPrefix(p, pref) {
			return true
		}
	}
	for _, sub := range excludedLiftSubstrings {
		if strings.Contains(p, sub) {
			return true
		}
	}
	return false
}

func finiteVec3(v [3]float32) bool {
	for _, c := range v {
		if math.IsNaN(float64(c)) || math.IsInf(float64(c), 0) || math.Abs(float64(c)) > 1e6 {
			return false
		}
	}
	return true
}

func sameVec3(a, b [3]float32) bool {
	const eps = 1e-2
	return math.Abs(float64(a[0]-b[0])) <= eps &&
		math.Abs(float64(a[1]-b[1])) <= eps &&
		math.Abs(float64(a[2]-b[2])) <= eps
}

func vec3FromProto(v *protocol.CMsgVector) ([3]float32, bool) {
	if v == nil {
		return [3]float32{}, false
	}
	out := [3]float32{v.GetX(), v.GetY(), v.GetZ()}
	return out, finiteVec3(out)
}

func validHandle(h uint32) bool {
	return h != 0 && h != invalidEntityHandle && h != 0xffffffff
}

// LiftSpan extracts every non-hidden resolvable particle active in [startTick, endTick]
// along with CP0..CP3 world samples, plus GE_FireBullets (450) tracer shots in that span.
func (ix *Index) LiftSpan(
	startTick, endTick uint32,
	names Names,
	filter Filter,
	bullets []BulletEvent,
	tickRate float64,
	maxParticles, maxTracers int,
) *LiftSpanResult {
	if endTick < startTick {
		startTick, endTick = endTick, startTick
	}
	if maxParticles <= 0 {
		maxParticles = DefaultLiftMaxParticles
	}
	if maxTracers <= 0 {
		maxTracers = DefaultLiftMaxTracers
	}
	if tickRate <= 1.0 || math.IsNaN(tickRate) || math.IsInf(tickRate, 0) {
		tickRate = 64.0
	}

	res := &LiftSpanResult{
		StartTick: startTick,
		EndTick:   endTick,
		TickRate:  tickRate,
		Particles: []LiftParticle{},
		Tracers:   []LiftTracer{},
	}

	if ix != nil && len(ix.Recs) > 0 {
		var candidates []*Rec
		firstBucket := int(startTick / bucketTicks)
		lastBucket := int(endTick / bucketTicks)
		if len(ix.buckets) > 0 && firstBucket < len(ix.buckets) {
			if lastBucket >= len(ix.buckets) {
				lastBucket = len(ix.buckets) - 1
			}
			seen := make(map[int32]bool, 256)
			for b := firstBucket; b <= lastBucket; b++ {
				for _, idx := range ix.buckets[b] {
					if seen[idx] {
						continue
					}
					seen[idx] = true
					r := ix.Recs[idx]
					if r.Create <= endTick && r.End(ix.Lifetime) > startTick {
						candidates = append(candidates, r)
					}
				}
			}
		} else {
			for _, r := range ix.Recs {
				if r.Create <= endTick && r.End(ix.Lifetime) > startTick {
					candidates = append(candidates, r)
				}
			}
		}

		type scoredParticle struct {
			item      LiftParticle
			cat       int
			inSpan    bool
			hasInSpan bool
			isPreview bool
		}
		scored := make([]scoredParticle, 0, len(candidates))

		for _, r := range candidates {
			if r.Signon {
				continue
			}
			if filter.Suppressed(r.NameHash) {
				continue
			}
			path, ok := names[r.NameHash]
			if !ok || isExcludedLiftPath(path) {
				continue
			}
			lp := extractLiftParticle(ix, r, path, startTick, endTick, ix.Lifetime)
			info := Classify(path)
			inSpan := r.Create >= startTick && r.Create <= endTick
			hasInSpan := inSpan
			if !hasInSpan {
				for _, ev := range ix.recEvents(r) {
					if ev.Tick >= startTick && ev.Tick <= endTick {
						hasInSpan = true
						break
					}
				}
			}
			isPreview := strings.EqualFold(lp.AttachmentName, "preview")
			scored = append(scored, scoredParticle{
				item:      lp,
				cat:       info.Category,
				inSpan:    inSpan,
				hasInSpan: hasInSpan,
				isPreview: isPreview,
			})
		}

		// Prioritize particles created or actively updated inside [startTick, endTick]
		// first, deprioritizing stale unreleased early-match leftovers and "preview" stubs.
		sort.SliceStable(scored, func(i, j int) bool {
			a, b := scored[i], scored[j]
			if a.isPreview != b.isPreview {
				return !a.isPreview
			}
			if a.hasInSpan != b.hasInSpan {
				return a.hasInSpan
			}
			aAttached := validHandle(a.item.EntityHandle)
			bAttached := validHandle(b.item.EntityHandle)
			if aAttached != bAttached {
				return aAttached
			}
			if a.cat != b.cat {
				return a.cat < b.cat
			}
			if a.inSpan != b.inSpan {
				return a.inSpan
			}
			if a.inSpan {
				if a.item.StartTick != b.item.StartTick {
					return a.item.StartTick < b.item.StartTick
				}
			} else if a.item.StartTick != b.item.StartTick {
				return a.item.StartTick > b.item.StartTick
			}
			return a.item.Index < b.item.Index
		})

		if len(scored) > maxParticles {
			scored = scored[:maxParticles]
		}
		res.Particles = make([]LiftParticle, len(scored))
		for i, sp := range scored {
			res.Particles[i] = sp.item
		}
	}

	if len(bullets) > 0 {
		lo := sort.Search(len(bullets), func(i int) bool { return bullets[i].Tick >= startTick })
		var matched []LiftTracer
		for i := lo; i < len(bullets); i++ {
			b := bullets[i]
			if b.Tick > endTick {
				break
			}
			if !finiteVec3(b.Origin) || !finiteVec3(b.Angles) {
				continue
			}
			if b.TracerHash != 0 && filter.Suppressed(b.TracerHash) {
				continue
			}
			trPath := ""
			if b.TracerHash != 0 {
				if p, ok := names[b.TracerHash]; ok && !isExcludedLiftPath(p) {
					trPath = p
				}
			}
			matched = append(matched, LiftTracer{
				Tick:          b.Tick,
				Origin:        b.Origin,
				Angles:        b.Angles,
				ShooterEntity: b.ShooterEntity,
				TracerHash:    b.TracerHash,
				TracerPath:    trPath,
				MaxRange:      b.MaxRange,
				MuzzleNumber:  b.MuzzleNumber,
			})
		}
		if len(matched) > maxTracers {
			// Uniform stride across the span so long firefights keep full temporal coverage.
			sampled := make([]LiftTracer, 0, maxTracers)
			step := float64(len(matched)-1) / float64(max(1, maxTracers-1))
			for i := 0; i < maxTracers; i++ {
				idx := int(math.Round(float64(i) * step))
				if idx >= len(matched) {
					idx = len(matched) - 1
				}
				sampled = append(sampled, matched[idx])
			}
			matched = sampled
		}
		if len(matched) > 0 {
			res.Tracers = matched
		}
	}

	return res
}

func extractLiftParticle(
	ix *Index,
	r *Rec,
	path string,
	startTick, endTick uint32,
	lifetime func(uint64) uint32,
) LiftParticle {
	end := r.End(lifetime)
	if end == Never || end > endTick+DefaultLifetime {
		end = endTick + 1
	}
	if end <= r.Create {
		end = r.Create + 1
	}
	lp := LiftParticle{
		Index:        r.Index,
		NameHash:     r.NameHash,
		Path:         path,
		StartTick:    r.Create,
		EndTick:      end,
		EntityHandle: r.Entity,
	}

	var preSpan [4]CpSample
	var havePre [4]bool
	var inSpan [4][]CpSample
	var fallback [4]CpSample
	var haveFallback [4]bool

	recordCP := func(tick uint32, cp int32, pos [3]float32) {
		if cp < 0 || cp > 3 || !finiteVec3(pos) {
			return
		}
		if tick < startTick {
			preSpan[cp] = CpSample{Tick: startTick, CP: cp, Pos: pos}
			havePre[cp] = true
			return
		}
		if tick > endTick {
			return
		}
		list := inSpan[cp]
		if len(list) > 0 {
			last := &list[len(list)-1]
			if last.Tick == tick {
				last.Pos = pos
				return
			}
			if sameVec3(last.Pos, pos) {
				return
			}
		}
		inSpan[cp] = append(list, CpSample{Tick: tick, CP: cp, Pos: pos})
	}

	if r.createLen > 0 {
		cm := &protocol.CUserMsg_ParticleManager{}
		if err := cm.UnmarshalVT(ix.msgBytes(r.createOff, r.createLen)); err == nil {
			if c := cm.GetCreateParticle(); c != nil {
				lp.AttachType = c.GetAttachType()
				if validHandle(c.GetEntityHandle()) {
					lp.EntityHandle = c.GetEntityHandle()
				}
				if cfg := strings.TrimSpace(c.GetControlPointConfiguration()); cfg != "" {
					lp.AttachmentName = cfg
				}
				if agg, ok := vec3FromProto(c.GetAggregationPosition()); ok {
					if agg[0] != 0 || agg[1] != 0 || agg[2] != 0 {
						fallback[0] = CpSample{Tick: max(r.Create, startTick), CP: 0, Pos: agg}
						haveFallback[0] = true
					}
				}
			}
		}
	}

	m := &protocol.CUserMsg_ParticleManager{}
	for _, ev := range ix.recEvents(r) {
		if ev.Tick > endTick {
			break
		}
		m.Reset()
		if err := m.UnmarshalVT(ix.msgBytes(ev.MsgOff, ev.MsgLen)); err != nil {
			continue
		}
		switch protocol.PARTICLE_MESSAGE(ev.Type) {
		case protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_UPDATE:
			if u := m.GetUpdateParticle(); u != nil {
				if pos, ok := vec3FromProto(u.GetPosition()); ok {
					recordCP(ev.Tick, u.GetControlPoint(), pos)
				}
			}
		case protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_UPDATE_TRANSFORM:
			if u := m.GetUpdateParticleTransform(); u != nil {
				if pos, ok := vec3FromProto(u.GetPosition()); ok {
					recordCP(ev.Tick, u.GetControlPoint(), pos)
				}
			}
		case protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_UPDATE_ENT:
			if u := m.GetUpdateParticleEnt(); u != nil {
				cp := u.GetControlPoint()
				if cp == 0 {
					if validHandle(u.GetEntityHandle()) {
						lp.EntityHandle = u.GetEntityHandle()
					}
					if u.AttachType != nil {
						lp.AttachType = u.GetAttachType()
					}
					if off, ok := vec3FromProto(u.GetOffsetPosition()); ok {
						lp.Offset = off
					}
				}
				if fb, ok := vec3FromProto(u.GetFallbackPosition()); ok && cp >= 0 && cp <= 3 {
					if fb[0] != 0 || fb[1] != 0 || fb[2] != 0 {
						fallback[cp] = CpSample{Tick: max(ev.Tick, startTick), CP: cp, Pos: fb}
						haveFallback[cp] = true
					}
				}
			}
		case protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_UPDATE_OFFSET:
			if u := m.GetUpdateParticleOffset(); u != nil {
				cp := u.GetControlPoint()
				if off, ok := vec3FromProto(u.GetOriginOffset()); ok {
					if cp == 0 {
						lp.Offset = off
					}
					if !validHandle(lp.EntityHandle) && cp >= 0 && cp <= 3 {
						recordCP(ev.Tick, cp, off)
					}
				}
			}
		case protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_UPDATE_ENTITY_POSITION:
			if u := m.GetUpdateEntityPosition(); u != nil {
				if !validHandle(lp.EntityHandle) && validHandle(u.GetEntityHandle()) {
					lp.EntityHandle = u.GetEntityHandle()
				}
				if pos, ok := vec3FromProto(u.GetPosition()); ok {
					recordCP(ev.Tick, 0, pos)
				}
			}
		case protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_UPDATE_FALLBACK:
			if u := m.GetUpdateParticleFallback(); u != nil {
				cp := u.GetControlPoint()
				if pos, ok := vec3FromProto(u.GetPosition()); ok && cp >= 0 && cp <= 3 {
					fallback[cp] = CpSample{Tick: max(ev.Tick, startTick), CP: cp, Pos: pos}
					haveFallback[cp] = true
				}
			}
		}
	}

	var allSamples []CpSample
	for cp := 0; cp < 4; cp++ {
		var perCP []CpSample
		if havePre[cp] {
			if len(inSpan[cp]) == 0 || inSpan[cp][0].Tick > startTick {
				perCP = append(perCP, preSpan[cp])
			}
		}
		perCP = append(perCP, inSpan[cp]...)
		if len(perCP) == 0 && haveFallback[cp] {
			perCP = append(perCP, fallback[cp])
		}
		const perCPCap = MaxCpSamplesPerParticle / 4
		if len(perCP) > perCPCap {
			dec := make([]CpSample, 0, perCPCap)
			step := float64(len(perCP)-1) / float64(perCPCap-1)
			for i := 0; i < perCPCap; i++ {
				idx := int(math.Round(float64(i) * step))
				if idx >= len(perCP) {
					idx = len(perCP) - 1
				}
				dec = append(dec, perCP[idx])
			}
			perCP = dec
		}
		allSamples = append(allSamples, perCP...)
	}
	if len(allSamples) > 0 {
		lp.CpSamples = allSamples
	}
	return lp
}
