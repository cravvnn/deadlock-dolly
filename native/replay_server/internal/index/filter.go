package index

import (
	"strings"

	"dolly/replay_server/internal/s2"
)

// Mask flags classify classes for visual stripping and live filters.
type Mask uint8

const (
	// Strip marks classes removed by default: no visual effect in a replay.
	Strip Mask = 1 << iota
	// Trooper, Neutral and SoulOrb are visual classes a user may hide.
	Trooper
	Neutral
	SoulOrb
	// Preserve marks classes that are never stripped: lighting, fog, controllers, teams and
	// the game rules.
	Preserve
)

// StripClasses are stripped by default.
var StripClasses = []string{
	"CCitadelObserverPawn", "CCitadelTrooperMinimap", "CCitadelTunnelTrigger",
	"CTriggerInvisVolume", "CCitadelTriggerNoPortals", "CCitadelCatapultTrigger",
	"CTriggerPassthroughFakeWall", "CCitadelClimbRopeTrigger",
}

// StripMessages are packet message kinds stripped by default: user commands, the camera
// controller and economy notifications.
var StripMessages = map[int32]bool{
	MsgUserCmds: true,
	326:         true, // k_EUserMsg_CameraController
	345:         true, // k_EUserMsg_CurrencyChanged
}

var preservePrefixes = []string{
	"CEnvCombinedLightProbeVolume", "CEnvVolumetricFogVolume", "CEnvVolumetricFogController",
	"CCitadelPlayerController", "CCitadelTeam", "CCitadelGameRulesProxy", "CWorld",
}

// Masks maps class ids to masks.
type Masks struct {
	ByClass map[int32]Mask
}

// NewMasks classifies every class of a schema.
func NewMasks(schema *s2.Schema) *Masks {
	m := &Masks{ByClass: map[int32]Mask{}}
	strip := map[string]bool{}
	for _, n := range StripClasses {
		strip[n] = true
	}
	for id, c := range schema.Classes {
		var mask Mask
		name := c.Name
		for _, p := range preservePrefixes {
			if strings.HasPrefix(name, p) {
				mask |= Preserve
			}
		}
		if mask&Preserve == 0 && (strip[name] || strings.HasPrefix(name, "CTrigger")) {
			mask |= Strip
		}
		switch {
		case strings.HasPrefix(name, "CNPC_Trooper") && name != "CNPC_TrooperNeutral":
			mask |= Trooper
		case strings.HasPrefix(name, "CNPC_TrooperNeutral") || strings.HasPrefix(name, "CNPC_Neutral"):
			mask |= Neutral
		case name == "CItemXP":
			mask |= SoulOrb
		}
		m.ByClass[id] = mask
	}
	return m
}

// Of returns a class's mask.
func (m *Masks) Of(classID int32) Mask { return m.ByClass[classID] }

// Hidden reports whether a class is hidden when the masks in hide are active.
func (m *Masks) Hidden(classID int32, hide Mask) bool {
	return m.ByClass[classID]&hide != 0 && m.ByClass[classID]&Preserve == 0
}
