package sounds

import (
	"encoding/binary"
	"errors"
	"slices"

	"github.com/paralin/s2replay/protocol"
)

const (
	KindStart             = int32(protocol.EBaseGameEvents_GE_SosStartSoundEvent)
	KindStop              = int32(protocol.EBaseGameEvents_GE_SosStopSoundEvent)
	KindSetParams         = int32(protocol.EBaseGameEvents_GE_SosSetSoundEventParams)
	KindStopHash          = int32(protocol.EBaseGameEvents_GE_SosStopSoundEventHash)
	KindParticipantStart  = int32(protocol.CitadelUserMessageIds_k_EUserMsg_ParticipantStartSoundEvent)
	KindParticipantStop   = int32(protocol.CitadelUserMessageIds_k_EUserMsg_ParticipantStopSoundEvent)
	KindParticipantParams = int32(protocol.CitadelUserMessageIds_k_EUserMsg_ParticipantSetSoundEventParams)
)

const DefaultCapacity = 512

func Handles(kind int32) bool {
	switch kind {
	case KindStart, KindStop, KindSetParams, KindParticipantStart, KindParticipantStop, KindParticipantParams:
		return true
	}
	return false
}

type Client struct {
	capacity int
	order    []int32
	live     map[int32]struct{}
	lo, hi   int32
	started  bool
	Dropped  int
	shared   bool
}

func (c *Client) cow() {
	if !c.shared {
		return
	}
	c.order = slices.Clone(c.order)
	nl := make(map[int32]struct{}, len(c.live))
	for g := range c.live {
		nl[g] = struct{}{}
	}
	c.live = nl
	c.shared = false
}

func (c *Client) Snapshot() *Client {
	if c == nil {
		return nil
	}
	c.shared = true
	return &Client{
		capacity: c.capacity,
		order:    c.order,
		live:     c.live,
		lo:       c.lo,
		hi:       c.hi,
		started:  c.started,
		Dropped:  c.Dropped,
		shared:   true,
	}
}

func NewClient(capacity int) *Client {
	if capacity <= 0 {
		capacity = DefaultCapacity
	}
	return &Client{capacity: capacity, live: map[int32]struct{}{}}
}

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

func (c *Client) Len() int { return len(c.order) }

func (c *Client) Active() []int32 { return slices.Clone(c.order) }

func (c *Client) Has(guid int32) bool {
	_, ok := c.live[guid]
	return ok
}

func (c *Client) Known(guid int32) bool {
	return c.Has(guid) || c.started && guid >= c.lo && guid <= c.hi
}

func (c *Client) start(guid int32) {
	if guid == 0 {
		return
	}
	c.cow()
	if !c.started {
		c.lo, c.hi, c.started = guid, guid, true
	} else {
		c.lo, c.hi = min(c.lo, guid), max(c.hi, guid)
	}
	c.touch(guid)
}

func (c *Client) touch(guid int32) {
	c.cow()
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
	c.cow()
	delete(c.live, guid)
	if i := slices.Index(c.order, guid); i >= 0 {
		c.order = slices.Delete(c.order, i, i+1)
	}
}

var errWire = errors.New("sounds: malformed protobuf")

func scanVarintField1(b []byte) (int32, error) {
	var guid int32
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return 0, errWire
		}
		b = b[n:]
		switch tag & 7 {
		case 0:
			v, m := binary.Uvarint(b)
			if m <= 0 {
				return 0, errWire
			}
			if tag>>3 == 1 {
				guid = int32(v)
			}
			b = b[m:]
		case 1:
			if len(b) < 8 {
				return 0, errWire
			}
			b = b[8:]
		case 5:
			if len(b) < 4 {
				return 0, errWire
			}
			b = b[4:]
		case 2:
			l, m := binary.Uvarint(b)
			if m <= 0 || l > uint64(len(b)-m) {
				return 0, errWire
			}
			b = b[m+int(l):]
		default:
			return 0, errWire
		}
	}
	return guid, nil
}

func scanParticipantGUID(b []byte) (int32, error) {
	var guid int32
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return 0, errWire
		}
		b = b[n:]
		switch tag & 7 {
		case 0:
			_, m := binary.Uvarint(b)
			if m <= 0 {
				return 0, errWire
			}
			b = b[m:]
		case 1:
			if len(b) < 8 {
				return 0, errWire
			}
			b = b[8:]
		case 5:
			if len(b) < 4 {
				return 0, errWire
			}
			b = b[4:]
		case 2:
			l, m := binary.Uvarint(b)
			if m <= 0 || l > uint64(len(b)-m) {
				return 0, errWire
			}
			if tag>>3 == 1 {
				g, err := scanVarintField1(b[m : m+int(l)])
				if err != nil {
					return 0, err
				}
				guid = g
			}
			b = b[m+int(l):]
		default:
			return 0, errWire
		}
	}
	return guid, nil
}

func (c *Client) Translate(kind int32, data []byte) (out []byte, keep bool, err error) {
	switch kind {
	case KindStart:
		guid, err := scanVarintField1(data)
		if err != nil {
			return nil, false, err
		}
		c.start(guid)
	case KindParticipantStart:
		guid, err := scanParticipantGUID(data)
		if err != nil {
			return nil, false, err
		}
		c.start(guid)
	case KindStop:
		guid, err := scanVarintField1(data)
		if err != nil {
			return nil, false, err
		}
		return c.stop(guid, data)
	case KindParticipantStop:
		guid, err := scanParticipantGUID(data)
		if err != nil {
			return nil, false, err
		}
		return c.stop(guid, data)
	case KindSetParams:
		guid, err := scanVarintField1(data)
		if err != nil {
			return nil, false, err
		}
		return c.update(guid, data)
	case KindParticipantParams:
		guid, err := scanParticipantGUID(data)
		if err != nil {
			return nil, false, err
		}
		return c.update(guid, data)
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
	c.touch(guid)
	return data, true, nil
}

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
	if c.shared {
		c.order = nil
		c.live = map[int32]struct{}{}
		c.shared = false
	} else {
		c.order = nil
		clear(c.live)
	}
	return out
}

func ptr[T any](v T) *T { return &v }
