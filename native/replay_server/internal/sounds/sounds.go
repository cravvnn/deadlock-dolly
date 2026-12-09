// Package sounds mirrors the Source 2 sound events (SOS) a client is playing, so a re-encoded
// stream can cut them off on a seek or loop and drop stops and parameter updates for events
// the client never started.
//
// Sound events are addressed by soundevent_guid. GE_SosStartSoundEvent and
// k_EUserMsg_ParticipantStartSoundEvent start one; GE_SosStopSoundEvent and
// k_EUserMsg_ParticipantStopSoundEvent stop it; GE_SosSetSoundEventParams and
// k_EUserMsg_ParticipantSetSoundEventParams update it. Hash stops (GE_SosStopSoundEventHash,
// k_EUserMsg_ParticipantStopSoundEventHash) name no guid and pass through.
//
// The server hands out guids in increasing order, so the guids started since the client
// last had every sound stopped form one range. A stop or update inside it reaches an event
// the client started, even one the bounded active set has since forgotten; outside it, the
// event started before a seek and the client never heard of it.
package sounds

import (
	"slices"

	"github.com/paralin/s2replay/protocol"
)

// Packet message kinds.
const (
	KindStart             = int32(protocol.EBaseGameEvents_GE_SosStartSoundEvent)
	KindStop              = int32(protocol.EBaseGameEvents_GE_SosStopSoundEvent)
	KindSetParams         = int32(protocol.EBaseGameEvents_GE_SosSetSoundEventParams)
	KindStopHash          = int32(protocol.EBaseGameEvents_GE_SosStopSoundEventHash)
	KindParticipantStart  = int32(protocol.CitadelUserMessageIds_k_EUserMsg_ParticipantStartSoundEvent)
	KindParticipantStop   = int32(protocol.CitadelUserMessageIds_k_EUserMsg_ParticipantStopSoundEvent)
	KindParticipantParams = int32(protocol.CitadelUserMessageIds_k_EUserMsg_ParticipantSetSoundEventParams)
)

// DefaultCapacity bounds the events a teardown stops. Most sound events end on their own
// without a stop message; once the set is full the event touched least recently is
// forgotten (a start or a parameter update touches an event).
const DefaultCapacity = 512

// Handles reports whether Translate inspects messages of this kind.
func Handles(kind int32) bool {
	switch kind {
	case KindStart, KindStop, KindSetParams, KindParticipantStart, KindParticipantStop, KindParticipantParams:
		return true
	}
	return false
}

// Client is the set of sound event guids live on the client, least recently touched first,
// and the range of guids started since the last teardown.
type Client struct {
	capacity int
	order    []int32
	live     map[int32]struct{}
	// lo..hi spans the guids started since the last teardown, when started is set.
	lo, hi  int32
	started bool
	// Dropped counts stops and parameter updates dropped for unknown guids.
	Dropped int
}

// NewClient returns an empty mirror holding at most capacity guids (DefaultCapacity if
// capacity is not positive).
func NewClient(capacity int) *Client {
	if capacity <= 0 {
		capacity = DefaultCapacity
	}
	return &Client{capacity: capacity, live: map[int32]struct{}{}}
}

// Clone returns a deep copy.
func (c *Client) Clone() *Client {
	if c == nil {
		return nil
	}
	out := &Client{capacity: c.capacity, order: slices.Clone(c.order), live: make(map[int32]struct{}, len(c.live)),
		lo: c.lo, hi: c.hi, started: c.started, Dropped: c.Dropped}
	for g := range c.live {
		out.live[g] = struct{}{}
	}
	return out
}

// Len returns the number of tracked guids.
func (c *Client) Len() int { return len(c.order) }

// Active returns the tracked guids, oldest first.
func (c *Client) Active() []int32 { return slices.Clone(c.order) }

// Has reports whether guid is tracked.
func (c *Client) Has(guid int32) bool {
	_, ok := c.live[guid]
	return ok
}

// Known reports whether the client started guid since the last teardown.
func (c *Client) Known(guid int32) bool {
	return c.Has(guid) || c.started && guid >= c.lo && guid <= c.hi
}

func (c *Client) start(guid int32) {
	if guid == 0 {
		return
	}
	if !c.started {
		c.lo, c.hi, c.started = guid, guid, true
	} else {
		c.lo, c.hi = min(c.lo, guid), max(c.hi, guid)
	}
	c.touch(guid)
}

// touch moves guid to the newest end of the active set, adding it if needed.
func (c *Client) touch(guid int32) {
	if c.Has(guid) {
		c.remove(guid)
	}
	for len(c.order) >= c.capacity {
		delete(c.live, c.order[0])
		c.order = c.order[1:]
	}
	c.order = append(c.order, guid)
	c.live[guid] = struct{}{}
}

func (c *Client) remove(guid int32) {
	if !c.Has(guid) {
		return
	}
	delete(c.live, guid)
	if i := slices.Index(c.order, guid); i >= 0 {
		c.order = slices.Delete(c.order, i, i+1)
	}
}

// Translate follows one packet message on its way to the client. data must already be
// rebased. Starts are recorded; stops and parameter updates for guids the client never
// started (they started before a seek) come back with keep false. Other kinds pass
// through unchanged. Guid 0 names no event and always passes.
func (c *Client) Translate(kind int32, data []byte) (out []byte, keep bool, err error) {
	switch kind {
	case KindStart:
		m := &protocol.CMsgSosStartSoundEvent{}
		if err := m.UnmarshalVT(data); err != nil {
			return nil, false, err
		}
		c.start(m.GetSoundeventGuid())
	case KindParticipantStart:
		m := &protocol.CCitadelUserMsg_ParticipantStartSoundEvent{}
		if err := m.UnmarshalVT(data); err != nil {
			return nil, false, err
		}
		c.start(m.GetEvent().GetSoundeventGuid())
	case KindStop:
		m := &protocol.CMsgSosStopSoundEvent{}
		if err := m.UnmarshalVT(data); err != nil {
			return nil, false, err
		}
		return c.stop(m.GetSoundeventGuid(), data)
	case KindParticipantStop:
		m := &protocol.CCitadelUserMsg_ParticipantStopSoundEvent{}
		if err := m.UnmarshalVT(data); err != nil {
			return nil, false, err
		}
		return c.stop(m.GetEvent().GetSoundeventGuid(), data)
	case KindSetParams:
		m := &protocol.CMsgSosSetSoundEventParams{}
		if err := m.UnmarshalVT(data); err != nil {
			return nil, false, err
		}
		return c.update(m.GetSoundeventGuid(), data)
	case KindParticipantParams:
		m := &protocol.CCitadelUserMsg_ParticipantSetSoundEventParams{}
		if err := m.UnmarshalVT(data); err != nil {
			return nil, false, err
		}
		return c.update(m.GetEvent().GetSoundeventGuid(), data)
	}
	return data, true, nil
}

func (c *Client) stop(guid int32, data []byte) ([]byte, bool, error) {
	if guid != 0 && !c.Known(guid) {
		c.Dropped++
		return nil, false, nil
	}
	c.remove(guid)
	return data, true, nil
}

func (c *Client) update(guid int32, data []byte) ([]byte, bool, error) {
	if guid == 0 {
		return data, true, nil
	}
	if !c.Known(guid) {
		c.Dropped++
		return nil, false, nil
	}
	// Still updated, so still playing: keep it for the next teardown.
	c.touch(guid)
	return data, true, nil
}

// Teardown returns one GE_SosStopSoundEvent (KindStop) per tracked guid, least recently
// touched first, and clears the set and the started range: the client stops every sound the
// stream started before a seek or loop.
func (c *Client) Teardown() [][]byte {
	c.started = false
	if len(c.order) == 0 {
		return nil
	}
	out := make([][]byte, 0, len(c.order))
	for _, g := range c.order {
		b, _ := (&protocol.CMsgSosStopSoundEvent{SoundeventGuid: ptr(g)}).MarshalVT()
		out = append(out, b)
	}
	c.order = nil
	clear(c.live)
	return out
}

func ptr[T any](v T) *T { return &v }
