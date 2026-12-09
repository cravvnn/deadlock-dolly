// Package rebase shifts absolute match times and ticks so a replay tick can be played at a
// different server tick. Durations, rates and scales are never touched.
package rebase

import (
	"math"

	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/s2"
)

// Kind is how a field's values rebase.
type Kind uint8

const (
	None Kind = iota
	// Time is a float32 game time in seconds.
	Time
	// Tick is an unsigned varint server tick.
	Tick
	// SignedTick is a zigzag varint server tick.
	SignedTick
	// SimTime is a simtime uvarint, which carries a server tick (64 Hz in Deadlock).
	SimTime
)

// UntypedTicks are tick fields the schema types as plain integers.
var UntypedTicks = []string{
	"m_nTickBase", "m_nLastGroundDashTick", "m_nMatchClockUpdateTick", "m_nFlashStartTick",
	"m_nFlashMaxStartTick", "m_nFlashFadeStartTick", "m_nFlashEndTick", "m_nPauseStartTick",
}

// UntypedTimes are game-time fields the schema types as plain float32.
var UntypedTimes = []string{
	"m_flGlowStartTime", "m_flStartTime", "m_flCreationTime", "m_fUnpauseRawTime",
	"m_tNextMidBossSpawnTime", "m_vecNeutralCampNextSpawnTimes", "m_flCaptureTime",
	"m_flForceClientTime",
}

// Durations are time-like fields that hold spans, scales or phases and must never move.
var Durations = []string{
	"m_flMaxLifetime", "m_flHeldTime", "m_flChannelTime", "m_flLastRemainingChannelTime",
	"m_flAttackDelayPauseTotalTime", "m_flBrewPausedTime", "m_flGlowTime", "m_flFadeTime",
	"m_flLifeTime", "m_nTotalPausedTicks", "m_flRandomTimePhase",
	"m_flStreetBrawlTotalNonCombatTime", "m_flNextPrimaryAttackTickRatio",
	"m_flNextSecondaryAttackTickRatio",
}

func set(names []string) map[string]bool {
	m := make(map[string]bool, len(names))
	for _, n := range names {
		m[n] = true
	}
	return m
}

var (
	untypedTicks = set(UntypedTicks)
	untypedTimes = set(UntypedTimes)
	durations    = set(Durations)
)

// valueDecoder returns the decoder of a field's values (array elements for arrays).
func valueDecoder(f *s2.Field) *s2.Decoder {
	if f.Model == s2.ModelVariableArray {
		return f.Child
	}
	return f.Dec
}

// isScale reports whether a field name names a scale.
func isScale(n string) bool {
	for i := 0; i+5 <= len(n); i++ {
		if n[i:i+5] == "Scale" {
			return true
		}
	}
	return false
}

// KindOf classifies a field.
func KindOf(f *s2.Field) Kind {
	d := valueDecoder(f)
	if d == nil || durations[f.Name] {
		return None
	}
	switch {
	case d.Kind == s2.DSimTime:
		return SimTime
	case f.Time == s2.TimeGameTime:
		// The schema type decides; a typed game time named after a time scale (such as
		// m_flLatchedTimeScaleFracChangeTime) is still a point in time.
		if d.Kind == s2.DFloat32 {
			return Time
		}
	case f.Time == s2.TimeGameTick:
		switch d.Kind {
		case s2.DUvarint32:
			return Tick
		case s2.DVarint32:
			return SignedTick
		}
	case isScale(f.Name):
		// Untyped names only: scales never move.
	case untypedTimes[f.Name]:
		if d.Kind == s2.DFloat32 {
			return Time
		}
	case untypedTicks[f.Name]:
		switch d.Kind {
		case s2.DUvarint32:
			return Tick
		case s2.DVarint32:
			return SignedTick
		}
	}
	return None
}

// Table is the rebase kind of every field of a schema.
type Table struct {
	kinds map[*s2.Field]Kind
	// Fields lists the rebased fields.
	Fields []*s2.Field
}

// Bind classifies every field of schema.
func Bind(schema *s2.Schema) *Table {
	t := &Table{kinds: map[*s2.Field]Kind{}}
	for _, f := range schema.Fields {
		if k := KindOf(f); k != None {
			t.kinds[f] = k
			t.Fields = append(t.Fields, f)
		}
	}
	return t
}

// Kind returns a field's kind.
func (t *Table) Kind(f *s2.Field) Kind { return t.kinds[f] }

// Shift is one rebase: Ticks server ticks, which is Ticks*Interval seconds.
type Shift struct {
	Ticks    int32
	Interval float64
}

// Seconds returns the shift in seconds.
func (s Shift) Seconds() float64 { return float64(s.Ticks) * s.Interval }

// maxTime bounds values treated as times; larger values are sentinels such as FLT_MAX.
const maxTime = 1e7

// minTime returns the smallest strictly-positive past timestamp (one tick, or 1 ms if
// Interval is unset). A negative shift that pushes an expired timestamp to <= 0 clamps here
// rather than leaving the original value unshifted, which could land in the future relative
// to curtime.
func (s Shift) minTime() float32 {
	if s.Interval > 0 {
		return float32(s.Interval)
	}
	return 1e-3
}

// Time shifts a game time. Zero, negative and non-finite values are "unset" sentinels and
// stay as they are. A negative shift that would drop a valid time to <= 0 clamps to a small
// positive past timestamp instead of leaving the unshifted value in the future.
func (s Shift) Time(f float32) float32 {
	if !(f > 0) || f >= maxTime || math.IsInf(float64(f), 0) {
		return f
	}
	out := float32(float64(f) + s.Seconds())
	if !(out > 0) {
		return s.minTime()
	}
	return out
}

// Tick shifts a server tick, leaving zero and sentinels such as 0xffffffff alone.
func (s Shift) Tick(v uint64) uint64 {
	if v == 0 || v >= 1<<31 {
		return v
	}
	out := int64(v) + int64(s.Ticks)
	if out <= 0 {
		return 1
	}
	return uint64(out)
}

// SignedTick shifts a signed tick, leaving zero and negative sentinels alone.
func (s Shift) SignedTick(v int32) int32 {
	if v <= 0 {
		return v
	}
	out := int64(v) + int64(s.Ticks)
	if out <= 0 {
		return 1
	}
	if out > math.MaxInt32 {
		return v
	}
	return int32(out)
}

// Value rebases one raw value of kind k.
func (s Shift) Value(k Kind, v s2.Value) s2.Value {
	switch k {
	case Time:
		return s2.FloatValue(s.Time(v.Float32()))
	case Tick, SimTime:
		x, ok := v.Uvarint()
		if !ok {
			return v
		}
		return s2.UvarintValue(s.Tick(x))
	case SignedTick:
		x, ok := v.Uvarint()
		if !ok {
			return v
		}
		return s2.UvarintValue(uint64(zigzag(s.SignedTick(unzigzag(uint32(x))))))
	}
	return v
}

func zigzag(v int32) uint32   { return uint32(v<<1) ^ uint32(v>>31) }
func unzigzag(v uint32) int32 { return int32(v>>1) ^ -int32(v&1) }

// Resend selects every value t rebases, for re-sending after the shift changes.
func (t *Table) Resend() entity.Resend {
	return func(c *s2.Class, ch *entity.Change) bool {
		return ch.Role == s2.RoleValue && ch.Leaf != nil && t.kinds[ch.Leaf] != None
	}
}

// Transform returns an entity encoder transform applying s to every rebased field.
func (t *Table) Transform(s Shift) entity.Transform {
	if s.Ticks == 0 {
		return nil
	}
	return func(c *s2.Class, ch *entity.Change) s2.Value {
		if ch.Role != s2.RoleValue || ch.Leaf == nil {
			return ch.Value
		}
		k := t.kinds[ch.Leaf]
		if k == None {
			return ch.Value
		}
		return s.Value(k, ch.Value)
	}
}
