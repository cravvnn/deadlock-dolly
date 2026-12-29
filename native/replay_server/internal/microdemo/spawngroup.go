package microdemo

import (
	"bytes"
	"slices"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/index"
)

func (w *writer) markSgSent(i int) {
	if i >= len(w.sgSent) || w.sgSent[i] {
		return
	}
	if w.sgSentShared {
		w.sgSent = slices.Clone(w.sgSent)
		w.sgSentShared = false
	}
	w.sgSent[i] = true
}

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

func (w *writer) emitOpeningSpawnGroups(r uint32) {
	msgs := w.ix.SpawnGroupMsgs
	w.sgSent = make([]bool, len(msgs))
	w.sgSentShared = false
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

func (w *writer) emitSpawnGroupsThrough(t, to uint32) {
	for i, sg := range w.ix.SpawnGroupMsgs {
		if sg.Tick > to {
			break
		}
		if i < len(w.sgSent) && w.sgSent[i] {
			continue
		}
		w.add(sg.Kind, w.spawnGroupPayload(t, sg.Kind, sg.Data))
		w.markSgSent(i)
	}
}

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
		w.markSgSent(i)
		return
	}
	if !matchedAny {
		w.add(m.Kind, w.spawnGroupPayload(t, m.Kind, m.Data))
	}
}

func (w *writer) handleLiveSpawnGroupUnload(t uint32, m demofile.Message) {
	if len(w.sgProtected) > 0 {
		ul := &protocol.CNETMsg_SpawnGroup_Unload{}
		if ul.UnmarshalVT(m.Data) == nil && w.sgProtected[ul.GetSpawngrouphandle()] {
			return
		}
	}
	w.add(m.Kind, w.spawnGroupPayload(t, m.Kind, m.Data))
}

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
