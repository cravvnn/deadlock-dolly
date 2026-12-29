package particles

import (
	"encoding/binary"
	"errors"
	"math"
	"slices"
	"sort"

	"github.com/paralin/s2replay/protocol"
)

const Kind = int32(protocol.EBaseUserMessages_UM_ParticleManager)

const (
	Create          = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_CREATE)
	Destroy         = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_DESTROY)
	DestroyInvolve  = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_DESTROY_INVOLVING)
	DestroyNamed    = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_DESTROY_NAMED)
	Release         = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_RELEASE)
	SkipToTime      = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_SKIP_TO_TIME)
	FreezeInvolving = int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_FREEZE_INVOLVING)
)

const Never = math.MaxUint32

// DefaultLifetime is how long a released particle is assumed to live, in ticks (2 s at 64 Hz).
const DefaultLifetime = 128

var cumulative = map[int32]bool{
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_ADD_MODELLIST_OVERRIDE_ELEMENT): true,
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_CLEAR_MODELLIST_OVERRIDE):       true,
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_ADD_FAN):                        true,
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_UPDATE_FAN):                     true,
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_REMOVE_FAN):                     true,
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_CREATE_PHYSICS_SIM):             true,
	int32(protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_DESTROY_PHYSICS_SIM):            true,
}

type Event struct {
	Tick   uint32
	Type   int32
	Key    uint64
	MsgOff uint32
	MsgLen uint32
}

type Rec struct {
	Index     uint32
	Create    uint32
	Release   uint32
	Destroy   uint32
	NameHash  uint64
	Entity    uint32
	createOff uint32
	createLen uint32
	evStart   uint32
	evEnd     uint32
	Immediate bool
	Signon    bool
}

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

func (r *Rec) Controlled(t uint32) bool { return r.Create <= t && r.Release > t && r.Destroy > t }

const bucketTicks = 1024

type Index struct {
	Recs     []*Rec
	recs     []Rec
	events   []Event
	arena    []byte
	buckets  [][]int32
	Lifetime func(nameHash uint64) uint32
	Orphans  int
}

func (ix *Index) msgBytes(off, length uint32) []byte {
	return ix.arena[off : off+length : off+length]
}

func (ix *Index) recEvents(r *Rec) []Event {
	return ix.events[r.evStart:r.evEnd]
}

type builderRec struct {
	rec    Rec
	events []Event
}

type Builder struct {
	live  map[uint32]*builderRec
	recs  []*builderRec
	byEnt map[uint32][]*builderRec
	arena []byte
	tmp   protocol.CUserMsg_ParticleManager
	ix    *Index
}

func NewBuilder() *Builder {
	return &Builder{live: map[uint32]*builderRec{}, byEnt: map[uint32][]*builderRec{}, ix: &Index{}}
}

func (b *Builder) appendArena(data []byte) (uint32, uint32) {
	off := uint32(len(b.arena))
	b.arena = append(b.arena, data...)
	return off, uint32(len(data))
}

func parseTypeIndex(b []byte) (typ int32, idx uint32, ok bool) {
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return 0, 0, false
		}
		b = b[n:]
		switch tag & 7 {
		case 0:
			v, m := binary.Uvarint(b)
			if m <= 0 {
				return 0, 0, false
			}
			switch tag >> 3 {
			case 1:
				typ = int32(v)
			case 2:
				idx = uint32(v)
			}
			b = b[m:]
		case 1:
			if len(b) < 8 {
				return 0, 0, false
			}
			b = b[8:]
		case 5:
			if len(b) < 4 {
				return 0, 0, false
			}
			b = b[4:]
		case 2:
			l, m := binary.Uvarint(b)
			if m <= 0 || l > uint64(len(b)-m) {
				return 0, 0, false
			}
			b = b[m+int(l):]
		default:
			return 0, 0, false
		}
	}
	return typ, idx, true
}

func (b *Builder) Add(tick uint32, data []byte, signon bool) error {
	typ, idx, ok := parseTypeIndex(data)
	if !ok {
		b.tmp.Reset()
		if err := b.tmp.UnmarshalVT(data); err != nil {
			return err
		}
		typ = int32(b.tmp.GetType())
		idx = b.tmp.GetIndex()
	}
	switch typ {
	case Create:
		b.tmp.Reset()
		if err := b.tmp.UnmarshalVT(data); err != nil {
			return err
		}
		if old := b.live[idx]; old != nil && old.rec.Destroy == Never {
			old.rec.Destroy = tick
		}
		c := b.tmp.GetCreateParticle()
		off, length := b.appendArena(data)
		br := &builderRec{
			rec: Rec{
				Index: idx, Create: tick, Release: Never, Destroy: Never, Signon: signon,
				NameHash: c.GetParticleNameIndex(), Entity: c.GetEntityHandle(),
				createOff: off, createLen: length,
			},
		}
		b.live[idx] = br
		b.recs = append(b.recs, br)
		if br.rec.Entity != 0xffffff {
			b.byEnt[br.rec.Entity] = append(b.byEnt[br.rec.Entity], br)
		}
		return nil
	case DestroyInvolve:
		b.tmp.Reset()
		if err := b.tmp.UnmarshalVT(data); err != nil {
			return err
		}
		h := b.tmp.GetDestroyParticleInvolving().GetEntityHandle()
		imm := b.tmp.GetDestroyParticleInvolving().GetDestroyImmediately()
		for _, br := range b.byEnt[h] {
			if br.rec.Destroy == Never && br.rec.Create <= tick {
				br.rec.Destroy = tick
				br.rec.Immediate = imm
			}
		}
		delete(b.byEnt, h)
		return nil
	case DestroyNamed:
		b.tmp.Reset()
		if err := b.tmp.UnmarshalVT(data); err != nil {
			return err
		}
		dn := b.tmp.GetDestroyParticleNamed()
		for _, br := range b.byEnt[dn.GetEntityHandle()] {
			if br.rec.Destroy == Never && br.rec.NameHash == dn.GetParticleNameIndex() {
				br.rec.Destroy = tick
				br.rec.Immediate = dn.GetDestroyImmediately()
			}
		}
		return nil
	case FreezeInvolving:
		return nil
	}
	br := b.live[idx]
	if br == nil {
		b.ix.Orphans++
		return nil
	}
	switch typ {
	case Destroy:
		if br.rec.Destroy == Never {
			b.tmp.Reset()
			if err := b.tmp.UnmarshalVT(data); err != nil {
				return err
			}
			br.rec.Destroy = tick
			br.rec.Immediate = b.tmp.GetDestroyParticle().GetDestroyImmediately()
		}
	case Release:
		if br.rec.Release == Never {
			br.rec.Release = tick
		}
		delete(b.live, idx)
	default:
		off, length := b.appendArena(data)
		br.events = append(br.events, Event{Tick: tick, Type: typ, Key: eventKey(typ, data), MsgOff: off, MsgLen: length})
	}
	return nil
}

func eventKey(typ int32, data []byte) uint64 {
	key := uint64(typ) << 32
	if cumulative[typ] {
		return key
	}
	sub := subMessage(data)
	if sub != nil {
		if v, ok := varintField(sub, 1); ok {
			key |= uint64(uint32(v))
		}
	}
	return key
}

func (b *Builder) Build() *Index {
	ix := b.ix
	sort.SliceStable(b.recs, func(i, j int) bool { return b.recs[i].rec.Create < b.recs[j].rec.Create })
	totalEvents := 0
	for _, br := range b.recs {
		totalEvents += len(br.events)
	}
	ix.recs = make([]Rec, len(b.recs))
	ix.Recs = make([]*Rec, len(b.recs))
	ix.events = make([]Event, 0, totalEvents)
	ix.arena = slices.Clip(b.arena)
	var top uint32
	for i, br := range b.recs {
		r := br.rec
		r.evStart = uint32(len(ix.events))
		ix.events = append(ix.events, br.events...)
		r.evEnd = uint32(len(ix.events))
		ix.recs[i] = r
		ix.Recs[i] = &ix.recs[i]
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

var ErrWire = errors.New("particles: malformed message")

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

func TypeIndex(msg []byte) (int32, uint32) {
	t, _ := varintField(msg, 1)
	i, _ := varintField(msg, 2)
	return int32(t), uint32(i)
}

func marshal(m *protocol.CUserMsg_ParticleManager) []byte {
	b, _ := m.MarshalVT()
	return b
}

func DestroyMsg(idx uint32, immediate bool) []byte {
	t := protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_DESTROY
	return marshal(&protocol.CUserMsg_ParticleManager{Type: &t, Index: &idx,
		DestroyParticle: &protocol.CUserMsg_ParticleManager_DestroyParticle{DestroyImmediately: &immediate}})
}

func ReleaseMsg(idx uint32) []byte {
	t := protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_RELEASE
	return marshal(&protocol.CUserMsg_ParticleManager{Type: &t, Index: &idx,
		ReleaseParticleIndex: &protocol.CUserMsg_ParticleManager_ReleaseParticleIndex{}})
}

func SkipMsg(idx uint32, seconds float32) []byte {
	t := protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_SKIP_TO_TIME
	return marshal(&protocol.CUserMsg_ParticleManager{Type: &t, Index: &idx,
		ParticleSkipToTime: &protocol.CUserMsg_ParticleManager_ParticleSkipToTime{SkipToTime: &seconds}})
}
