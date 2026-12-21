package index

import (
	"strings"

	"dolly/replay_server/internal/s2"
)

type Mask uint8

const (
	Strip Mask = 1 << iota
	Trooper
	Neutral
	SoulOrb
	Preserve
)

var StripClasses = []string{
	"CCitadelObserverPawn", "CCitadelTrooperMinimap", "CCitadelTunnelTrigger",
	"CTriggerInvisVolume", "CCitadelTriggerNoPortals", "CCitadelCatapultTrigger",
	"CTriggerPassthroughFakeWall", "CCitadelClimbRopeTrigger",
}

var StripMessages = map[int32]bool{
	MsgUserCmds: true,
	326:         true,
	345:         true,
}

var preservePrefixes = []string{
	"CEnvCombinedLightProbeVolume", "CEnvVolumetricFogVolume", "CEnvVolumetricFogController",
	"CCitadelPlayerController", "CCitadelTeam", "CCitadelGameRulesProxy", "CWorld",
}

type Masks struct {
	ByClass map[int32]Mask
}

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

func (m *Masks) Of(classID int32) Mask { return m.ByClass[classID] }

func (m *Masks) Hidden(classID int32, hide Mask) bool {
	return m.ByClass[classID]&hide != 0 && m.ByClass[classID]&Preserve == 0
}
