package microdemo

import (
	"bytes"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/index"
)

// clampSpawnGroupPayload rewrites Tickcount on a spawn-group message when it would sit in
// the future of emitted server tick w.emitted(t), preserving all other bytes verbatim.
func (w *writer) spawnGroupPayload(t uint32, kind int32, data []byte) []byte {
	now := int32(w.emitted(t))
	switch kind {
	case index.MsgSpawnGroupLoad:
		ld := &protocol.CNETMsg_SpawnGroup_Load{}
		if err := ld.UnmarshalVT(data); err == nil && ld.Tickcount != nil && ld.GetTickcount() > now {
			ld.Tickcount = ptr(now)
			if b, err := ld.MarshalVT(); err == nil {
				return b
			}
		}
	case index.MsgSpawnGroupSetCreation:
		sc := &protocol.CNETMsg_SpawnGroup_SetCreationTick{}
		if err := sc.UnmarshalVT(data); err == nil && sc.Tickcount != nil && sc.GetTickcount() > now {
			sc.Tickcount = ptr(now)
			if b, err := sc.MarshalVT(); err == nil {
				return b
			}
		}
	case index.MsgSpawnGroupUnload:
		ul := &protocol.CNETMsg_SpawnGroup_Unload{}
		if err := ul.UnmarshalVT(data); err == nil && ul.Tickcount != nil && ul.GetTickcount() > now {
			ul.Tickcount = ptr(now)
			if b, err := ul.MarshalVT(); err == nil {
				return b
			}
		}
	}
	return data
}

// emitOpeningSpawnGroups delivers every post-signon spawn-group message at or before start
// tick r, and preloads dynamic non-level-transition resource spawn groups (worldname == "")
// plus manifest/creation-sequence updates for already-loaded handles so seeking across the
// timeline never hits a creation-sequence mismatch or missing manifest resource.
func (w *writer) emitOpeningSpawnGroups(r uint32) {
	msgs := w.ix.SpawnGroupMsgs
	w.sgSent = make([]bool, len(msgs))
	w.sgProtected = nil
	w.sgPreloadedLoads = nil
	if len(msgs) == 0 {
		return
	}

	postLoadCount := map[uint32]int{}
	for _, sg := range msgs {
		if sg.Tick > r && sg.Kind == index.MsgSpawnGroupLoad {
			ld := &protocol.CNETMsg_SpawnGroup_Load{}
			if ld.UnmarshalVT(sg.Data) == nil {
				postLoadCount[ld.GetSpawngrouphandle()]++
			}
		}
	}

	skippedHandles := map[uint32]bool{}
	protect := func(h uint32) {
		if h == 0 {
			return
		}
		if w.sgProtected == nil {
			w.sgProtected = map[uint32]bool{}
		}
		w.sgProtected[h] = true
	}

	for i, sg := range msgs {
		if sg.Tick <= r {
			payload := w.spawnGroupPayload(0, sg.Kind, sg.Data)
			w.add(sg.Kind, payload)
			w.sgSent[i] = true
			if sg.Kind == index.MsgSpawnGroupLoad {
				ld := &protocol.CNETMsg_SpawnGroup_Load{}
				if ld.UnmarshalVT(sg.Data) == nil && !ld.GetLeveltransition() && ld.GetWorldname() == "" &&
					postLoadCount[ld.GetSpawngrouphandle()] == 0 {
					protect(ld.GetSpawngrouphandle())
				}
			}
			continue
		}
		switch sg.Kind {
		case index.MsgSpawnGroupLoad:
			ld := &protocol.CNETMsg_SpawnGroup_Load{}
			if ld.UnmarshalVT(sg.Data) != nil {
				continue
			}
			h := ld.GetSpawngrouphandle()
			// Pure dynamic resource manifests (heroes, items, abilities) carry no world
			// name and no level transition; preload them at tick 0 when their handle is
			// unique so their manifests stay resident across arbitrary seeks.
			if !ld.GetLeveltransition() && ld.GetWorldname() == "" && postLoadCount[h] == 1 {
				payload := w.spawnGroupPayload(0, sg.Kind, sg.Data)
				w.add(sg.Kind, payload)
				w.sgSent[i] = true
				protect(h)
				w.sgPreloadedLoads = append(w.sgPreloadedLoads, payload)
			} else {
				skippedHandles[h] = true
			}
		case index.MsgSpawnGroupManifestUpdate:
			mu := &protocol.CNETMsg_SpawnGroup_ManifestUpdate{}
			if mu.UnmarshalVT(sg.Data) == nil && !skippedHandles[mu.GetSpawngrouphandle()] {
				w.add(sg.Kind, sg.Data)
				w.sgSent[i] = true
				if postLoadCount[mu.GetSpawngrouphandle()] <= 1 {
					protect(mu.GetSpawngrouphandle())
				}
			}
		case index.MsgSpawnGroupSetCreation:
			sc := &protocol.CNETMsg_SpawnGroup_SetCreationTick{}
			if sc.UnmarshalVT(sg.Data) == nil && !skippedHandles[sc.GetSpawngrouphandle()] {
				w.add(sg.Kind, w.spawnGroupPayload(0, sg.Kind, sg.Data))
				w.sgSent[i] = true
			}
		}
	}
}

// emitSpawnGroupsThrough delivers every not-yet-sent post-signon spawn-group message with
// Tick <= to ahead of a seek's PacketEntities so the client's creation sequence and
// manifests always cover the destination tick.
func (w *writer) emitSpawnGroupsThrough(t, to uint32) {
	for i, sg := range w.ix.SpawnGroupMsgs {
		if sg.Tick > to {
			break
		}
		if i < len(w.sgSent) && w.sgSent[i] {
			continue
		}
		w.add(sg.Kind, w.spawnGroupPayload(t, sg.Kind, sg.Data))
		if i < len(w.sgSent) {
			w.sgSent[i] = true
		}
	}
}

// handleLiveSpawnGroup deduplicates a spawn-group message encountered during normal
// playback against w.sgSent so preloaded or seek-delivered spawn groups are never re-sent.
func (w *writer) handleLiveSpawnGroup(t, r uint32, m demofile.Message) {
	msgs := w.ix.SpawnGroupMsgs
	matchedAny := false
	for i, sg := range msgs {
		if sg.Tick > r {
			break
		}
		if sg.Tick != r || sg.Kind != m.Kind || !bytes.Equal(sg.Data, m.Data) {
			continue
		}
		matchedAny = true
		if i < len(w.sgSent) && w.sgSent[i] {
			continue
		}
		w.add(m.Kind, w.spawnGroupPayload(t, m.Kind, m.Data))
		if i < len(w.sgSent) {
			w.sgSent[i] = true
		}
		return
	}
	if !matchedAny {
		w.add(m.Kind, w.spawnGroupPayload(t, m.Kind, m.Data))
	}
}

// handleLiveSpawnGroupUnload suppresses unloads of protected dynamic spawn groups so
// seeking backward later still finds their resource manifests resident.
func (w *writer) handleLiveSpawnGroupUnload(t uint32, m demofile.Message) {
	if len(w.sgProtected) > 0 {
		ul := &protocol.CNETMsg_SpawnGroup_Unload{}
		if ul.UnmarshalVT(m.Data) == nil && w.sgProtected[ul.GetSpawngrouphandle()] {
			return
		}
	}
	w.add(m.Kind, w.spawnGroupPayload(t, m.Kind, m.Data))
}

// augmentDemoSpawnGroups appends preloaded post-opening dynamic CNETMsg_SpawnGroup_Load
// messages to CDemoSpawnGroups so CDemoPlayer loads their manifests synchronously under
// SetIgnorePacketsForResourceLoading(true) before tick 0 renders.
func (w *writer) augmentDemoSpawnGroups(payload []byte) ([]byte, error) {
	if len(w.sgPreloadedLoads) == 0 {
		return payload, nil
	}
	sg := &protocol.CDemoSpawnGroups{}
	if len(payload) > 0 {
		if err := sg.UnmarshalVT(payload); err != nil {
			return nil, err
		}
	}
	existing := map[uint32]bool{}
	var decoded []demofile.Message
	for _, raw := range sg.GetMsgs() {
		var err error
		if decoded, err = demofile.Messages(raw, decoded[:0]); err != nil {
			continue
		}
		for _, m := range decoded {
			if m.Kind != index.MsgSpawnGroupLoad {
				continue
			}
			ld := &protocol.CNETMsg_SpawnGroup_Load{}
			if ld.UnmarshalVT(m.Data) == nil {
				existing[ld.GetSpawngrouphandle()] = true
			}
		}
	}
	var pk demofile.PacketWriter
	for _, data := range w.sgPreloadedLoads {
		ld := &protocol.CNETMsg_SpawnGroup_Load{}
		if ld.UnmarshalVT(data) == nil && existing[ld.GetSpawngrouphandle()] {
			continue
		}
		pk.Reset()
		pk.Add(index.MsgSpawnGroupLoad, data)
		sg.Msgs = append(sg.Msgs, bytes.Clone(pk.Bytes()))
		if ld.Spawngrouphandle != nil {
			existing[ld.GetSpawngrouphandle()] = true
		}
	}
	return sg.MarshalVT()
}
