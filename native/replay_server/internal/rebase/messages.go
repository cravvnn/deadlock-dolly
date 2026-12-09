package rebase

import (
	"encoding/binary"
	"errors"
	"math"

	"github.com/paralin/s2replay/protocol"
)

// rule rebases one protobuf field: a varint tick, a float time, or a nested message.
type rule struct {
	field int
	kind  Kind
	sub   []rule
}

// Message kinds with absolute times or ticks, and the fields that carry them.
var messageRules = map[int32][]rule{
	int32(protocol.NET_Messages_net_Tick):                                {{field: 1, kind: Tick}},
	int32(protocol.EBaseGameEvents_GE_Source1LegacyGameEvent):            {{field: 4, kind: SignedTick}},
	int32(protocol.EBaseGameEvents_GE_SosStartSoundEvent):                {{field: 6, kind: Time}},
	int32(protocol.CitadelUserMessageIds_k_EUserMsg_Damage):              {{field: 29, kind: SignedTick}},
	int32(protocol.CitadelUserMessageIds_k_EUserMsg_StaminaConsumed):     {{field: 7, kind: Time}},
	int32(protocol.CitadelUserMessageIds_k_EUserMsg_BossKilled):          {{field: 6, kind: Time}},
	int32(protocol.CitadelUserMessageIds_k_EUserMsg_AuraModifierApplied): {{field: 5, kind: Time}, {field: 6, kind: Time}},
	int32(protocol.CitadelUserMessageIds_k_EUserMsg_RecentDamageSummary): {
		{field: 3, kind: Time}, {field: 4, kind: Time},
		{field: 7, sub: []rule{{field: 4, kind: Time}, {field: 5, kind: Time}}},
	},
	int32(protocol.CitadelUserMessageIds_k_EUserMsg_ParticipantStartSoundEvent): {
		{field: 1, sub: []rule{{field: 6, kind: Time}}},
	},
}

// HasMessageRule reports whether a packet message kind carries absolute times.
func HasMessageRule(kind int32) bool { _, ok := messageRules[kind]; return ok }

// Message rebases a packet message's payload. Messages without times come back unchanged.
func (s Shift) Message(kind int32, data []byte) ([]byte, error) {
	rules, ok := messageRules[kind]
	if !ok || s.Ticks == 0 {
		return data, nil
	}
	return s.patch(data, rules)
}

// ModifierEntry rebases an ActiveModifiers entry (CModifierTableEntry): last_applied_time is a
// game time; duration is a span and stays.
func (s Shift) ModifierEntry(data []byte) ([]byte, error) {
	if s.Ticks == 0 {
		return data, nil
	}
	return s.patch(data, []rule{{field: 7, kind: Time}})
}

var errWire = errors.New("rebase: malformed protobuf")

func readVarint(b []byte) (uint64, int) {
	v, n := binary.Uvarint(b)
	if n <= 0 {
		return 0, 0
	}
	return v, n
}

// patch rewrites the fields rules name and copies everything else verbatim.
func (s Shift) patch(b []byte, rules []rule) ([]byte, error) {
	out := make([]byte, 0, len(b)+8)
	for len(b) > 0 {
		tag, n := readVarint(b)
		if n == 0 {
			return nil, errWire
		}
		head := b[:n]
		b = b[n:]
		field, wire := int(tag>>3), int(tag&7)
		var r *rule
		for i := range rules {
			if rules[i].field == field {
				r = &rules[i]
				break
			}
		}
		switch wire {
		case 0:
			v, m := readVarint(b)
			if m == 0 {
				return nil, errWire
			}
			if r != nil {
				switch r.kind {
				case Tick, SimTime:
					v = s.Tick(v)
				case SignedTick:
					v = uint64(int64(s.SignedTick(int32(v))))
				}
				out = append(out, head...)
				out = binary.AppendUvarint(out, v)
			} else {
				out = append(out, head...)
				out = append(out, b[:m]...)
			}
			b = b[m:]
		case 1:
			if len(b) < 8 {
				return nil, errWire
			}
			out = append(out, head...)
			out = append(out, b[:8]...)
			b = b[8:]
		case 5:
			if len(b) < 4 {
				return nil, errWire
			}
			out = append(out, head...)
			if r != nil && r.kind == Time {
				f := s.Time(math.Float32frombits(binary.LittleEndian.Uint32(b)))
				out = binary.LittleEndian.AppendUint32(out, math.Float32bits(f))
			} else {
				out = append(out, b[:4]...)
			}
			b = b[4:]
		case 2:
			l, m := readVarint(b)
			if m == 0 || l > uint64(len(b)-m) {
				return nil, errWire
			}
			body := b[m : m+int(l)]
			if r != nil && r.sub != nil {
				sub, err := s.patch(body, r.sub)
				if err != nil {
					return nil, err
				}
				out = append(out, head...)
				out = binary.AppendUvarint(out, uint64(len(sub)))
				out = append(out, sub...)
			} else {
				out = append(out, head...)
				out = append(out, b[:m+int(l)]...)
			}
			b = b[m+int(l):]
		default:
			return nil, errWire
		}
	}
	return out, nil
}
