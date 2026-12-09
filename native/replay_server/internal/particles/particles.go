// Package particles indexes UM_ParticleManager (user message 145) by particle lifetime and
// plans the teardown and re-emission that keep particles continuous across a seek.
package particles

import (
	"encoding/binary"
	"errors"
	"math"
	"sort"

	"github.com/paralin/s2replay/protocol"
)

// Kind is the packet message kind of UM_ParticleManager.
const Kind = int32(protocol.EBaseUserMessages_UM_ParticleManager)

// Particle message types.
const (
	Create          = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_CREATE)
	Destroy         = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_DESTROY)
	DestroyInvolve  = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_DESTROY_INVOLVING)
	DestroyNamed    = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_DESTROY_NAMED)
	Release         = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_RELEASE)
	SkipToTime      = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_SKIP_TO_TIME)
	FreezeInvolving = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_FREEZE_INVOLVING)
)

// Never marks an event that does not happen.
const Never = math.MaxUint32

// DefaultLifetime is how long a released particle is assumed to live, in ticks (2 s at 64 Hz).
const DefaultLifetime = 128

// cumulative types replay every event in order; all other state types keep their latest.
var cumulative = map[int32]bool{
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_ADD_MODELLIST_OVERRIDE_ELEMENT): true,
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_CLEAR_MODELLIST_OVERRIDE):       true,
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_ADD_FAN):                        true,
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_UPDATE_FAN):                     true,
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_REMOVE_FAN):                     true,
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_CREATE_PHYSICS_SIM):             true,
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_DESTROY_PHYSICS_SIM):            true,
}

// Event is one particle message at a tick.
type Event struct {
	Tick uint32
	Type int32
	// Key orders state replay: messages with the same key supersede each other.
	Key uint64
	Msg []byte
}

// Rec is one particle's lifetime in the replay.
type Rec struct {
	Index     uint32
	Create    uint32
	Release   uint32
	Destroy   uint32
	Immediate bool
	NameHash  uint64
	Entity    uint32
	// Signon marks a particle created by the signon records, which a client always holds.
	Signon    bool
	CreateMsg []byte
	Events    []Event
}

// End returns the first tick the particle no longer shows.
func (r *Rec) End(lifetime func(uint64) uint32) uint32 {
	if r.Destroy != Never {
		return r.Destroy
	}
	if r.Release != Never {
		lt := uint32(DefaultLifetime)
		if lifetime != nil {
			lt = lifetime(r.NameHash)
		}
		if r.Release > Never-lt {
			return Never
		}
		return r.Release + lt
	}
	return Never
}

// Controlled reports whether the server still controls the particle at tick t.
func (r *Rec) Controlled(t uint32) bool { return r.Create <= t && r.Release > t && r.Destroy > t }

// bucketTicks is the width of an index bucket.
const bucketTicks = 1024

// Index is the replay's particle interval table.
type Index struct {
	Recs []*Rec
	// buckets[i] lists the recs alive at any tick of bucket i.
	buckets [][]int32
	// Lifetime returns a released particle's lifetime by system; nil uses DefaultLifetime.
	Lifetime func(nameHash uint64) uint32
	// Orphans counts events for indices with no create.
	Orphans int
}

// Builder collects particle messages in replay order.
type Builder struct {
	live  map[uint32]*Rec
	recs  []*Rec
	byEnt map[uint32][]*Rec
	ix    *Index
}

// NewBuilder returns an empty builder.
func NewBuilder() *Builder {
	return &Builder{live: map[uint32]*Rec{}, byEnt: map[uint32][]*Rec{}, ix: &Index{}}
}

// Add records one UM_ParticleManager payload at tick; signon marks signon records.
func (b *Builder) Add(tick uint32, data []byte, signon bool) error {
	m := &protocol.CUserMsg_ParticleManager{}
	if err := m.UnmarshalVT(data); err != nil {
		return err
	}
	typ := int32(m.GetType())
	idx := m.GetIndex()
	switch typ {
	case Create:
		if old := b.live[idx]; old != nil && old.Destroy == Never {
			old.Destroy = tick
		}
		c := m.GetCreateParticle()
		r := &Rec{
			Index: idx, Create: tick, Release: Never, Destroy: Never, Signon: signon,
			NameHash: c.GetParticleNameIndex(), Entity: c.GetEntityHandle(),
			CreateMsg: append([]byte(nil), data...),
		}
		b.live[idx] = r
		b.recs = append(b.recs, r)
		if r.Entity != 0xffffff {
			b.byEnt[r.Entity] = append(b.byEnt[r.Entity], r)
		}
		return nil
	case DestroyInvolve:
		h := m.GetDestroyParticleInvolving().GetEntityHandle()
		for _, r := range b.byEnt[h] {
			if r.Destroy == Never && r.Create <= tick {
				r.Destroy = tick
				r.Immediate = m.GetDestroyParticleInvolving().GetDestroyImmediately()
			}
		}
		delete(b.byEnt, h)
		return nil
	case DestroyNamed:
		dn := m.GetDestroyParticleNamed()
		for _, r := range b.byEnt[dn.GetEntityHandle()] {
			if r.Destroy == Never && r.NameHash == dn.GetParticleNameIndex() {
				r.Destroy = tick
				r.Immediate = dn.GetDestroyImmediately()
			}
		}
		return nil
	case FreezeInvolving:
		return nil
	}
	r := b.live[idx]
	if r == nil {
		b.ix.Orphans++
		return nil
	}
	switch typ {
	case Destroy:
		if r.Destroy == Never {
			r.Destroy = tick
			r.Immediate = m.GetDestroyParticle().GetDestroyImmediately()
		}
	case Release:
		if r.Release == Never {
			r.Release = tick
		}
		delete(b.live, idx)
	default:
		r.Events = append(r.Events, Event{Tick: tick, Type: typ, Key: eventKey(typ, data), Msg: append([]byte(nil), data...)})
	}
	return nil
}

// eventKey is the message type and, for per-control-point messages, the control point.
func eventKey(typ int32, data []byte) uint64 {
	key := uint64(typ) << 32
	if cumulative[typ] {
		return key
	}
	// Every per-control-point submessage carries the control point as its field 1.
	sub := subMessage(data)
	if sub != nil {
		if v, ok := varintField(sub, 1); ok {
			key |= uint64(uint32(v))
		}
	}
	return key
}

// Build finishes the index.
func (b *Builder) Build() *Index {
	ix := b.ix
	ix.Recs = b.recs
	sort.SliceStable(ix.Recs, func(i, j int) bool { return ix.Recs[i].Create < ix.Recs[j].Create })
	var top uint32
	for _, r := range ix.Recs {
		top = max(top, r.Create)
		if end := r.End(ix.Lifetime); end != Never {
			top = max(top, end)
		}
	}
	ix.buckets = make([][]int32, top/bucketTicks+1)
	for i, r := range ix.Recs {
		end := r.End(ix.Lifetime)
		last := uint32(len(ix.buckets) - 1)
		if end != Never && end > 0 {
			last = min(last, (end-1)/bucketTicks)
		}
		for k := r.Create / bucketTicks; k <= last; k++ {
			ix.buckets[k] = append(ix.buckets[k], int32(i))
		}
	}
	return ix
}

// Active returns the particles showing at tick t, oldest first.
func (ix *Index) Active(t uint32) []*Rec {
	var out []*Rec
	if k := int(t / bucketTicks); k < len(ix.buckets) {
		for _, i := range ix.buckets[k] {
			if r := ix.Recs[i]; r.Create <= t && r.End(ix.Lifetime) > t {
				out = append(out, r)
			}
		}
		return out
	}
	for _, r := range ix.Recs {
		if r.Create <= t && r.End(ix.Lifetime) > t {
			out = append(out, r)
		}
	}
	return out
}

// ErrWire reports a malformed particle message.
var ErrWire = errors.New("particles: malformed message")

// subMessage returns the first length-delimited field after type and index: the event body.
func subMessage(b []byte) []byte {
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return nil
		}
		b = b[n:]
		switch tag & 7 {
		case 0:
			_, m := binary.Uvarint(b)
			if m <= 0 {
				return nil
			}
			b = b[m:]
		case 1:
			if len(b) < 8 {
				return nil
			}
			b = b[8:]
		case 5:
			if len(b) < 4 {
				return nil
			}
			b = b[4:]
		case 2:
			l, m := binary.Uvarint(b)
			if m <= 0 || l > uint64(len(b)-m) {
				return nil
			}
			if tag>>3 >= 3 {
				return b[m : m+int(l)]
			}
			b = b[m+int(l):]
		default:
			return nil
		}
	}
	return nil
}

func varintField(b []byte, field uint64) (uint64, bool) {
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return 0, false
		}
		b = b[n:]
		switch tag & 7 {
		case 0:
			v, m := binary.Uvarint(b)
			if m <= 0 {
				return 0, false
			}
			if tag>>3 == field {
				return v, true
			}
			b = b[m:]
		case 1:
			if len(b) < 8 {
				return 0, false
			}
			b = b[8:]
		case 5:
			if len(b) < 4 {
				return 0, false
			}
			b = b[4:]
		case 2:
			l, m := binary.Uvarint(b)
			if m <= 0 || l > uint64(len(b)-m) {
				return 0, false
			}
			b = b[m+int(l):]
		default:
			return 0, false
		}
	}
	return 0, false
}

// WithIndex returns msg with its particle index (field 2) set to idx, other fields verbatim.
func WithIndex(msg []byte, idx uint32) ([]byte, error) {
	out := make([]byte, 0, len(msg)+5)
	done := false
	b := msg
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return nil, ErrWire
		}
		var size int
		switch tag & 7 {
		case 0:
			_, m := binary.Uvarint(b[n:])
			if m <= 0 {
				return nil, ErrWire
			}
			size = m
		case 1:
			size = 8
		case 5:
			size = 4
		case 2:
			l, m := binary.Uvarint(b[n:])
			if m <= 0 || l > uint64(len(b)-n-m) {
				return nil, ErrWire
			}
			size = m + int(l)
		default:
			return nil, ErrWire
		}
		if n+size > len(b) {
			return nil, ErrWire
		}
		if tag == 2<<3 {
			if !done {
				out = binary.AppendUvarint(out, 2<<3)
				out = binary.AppendUvarint(out, uint64(idx))
				done = true
			}
		} else {
			out = append(out, b[:n+size]...)
		}
		b = b[n+size:]
	}
	if !done {
		out = binary.AppendUvarint(out, 2<<3)
		out = binary.AppendUvarint(out, uint64(idx))
	}
	return out, nil
}

// TypeIndex reads a message's type and particle index.
func TypeIndex(msg []byte) (int32, uint32) {
	t, _ := varintField(msg, 1)
	i, _ := varintField(msg, 2)
	return int32(t), uint32(i)
}

func marshal(m *protocol.CUserMsg_ParticleManager) []byte {
	b, _ := m.MarshalVT()
	return b
}

// DestroyMsg is DESTROY{destroy_immediately}.
func DestroyMsg(idx uint32, immediate bool) []byte {
	t := protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_DESTROY
	return marshal(&protocol.CUserMsg_ParticleManager{Type: &t, Index: &idx,
		DestroyParticle: &protocol.CUserMsg_ParticleManager_DestroyParticle{DestroyImmediately: &immediate}})
}

// ReleaseMsg is RELEASE.
func ReleaseMsg(idx uint32) []byte {
	t := protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_RELEASE
	return marshal(&protocol.CUserMsg_ParticleManager{Type: &t, Index: &idx,
		ReleaseParticleIndex: &protocol.CUserMsg_ParticleManager_ReleaseParticleIndex{}})
}

// SkipMsg is SKIP_TO_TIME{seconds}.
func SkipMsg(idx uint32, seconds float32) []byte {
	t := protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_SKIP_TO_TIME
	return marshal(&protocol.CUserMsg_ParticleManager{Type: &t, Index: &idx,
		ParticleSkipToTime: &protocol.CUserMsg_ParticleManager_ParticleSkipToTime{SkipToTime: &seconds}})
}
