package microdemo

import (
	"bytes"
	"path/filepath"
	"testing"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/testdemo"
)

func marshalLoad(t *testing.T, h, seq uint32, tc int32, world string, transition bool, manifest []byte) []byte {
	t.Helper()
	m := &protocol.CNETMsg_SpawnGroup_Load{
		Spawngrouphandle:   ptr(h),
		Creationsequence:   ptr(seq),
		Tickcount:          ptr(tc),
		Worldname:          ptr(world),
		Leveltransition:    ptr(transition),
		Spawngroupmanifest: manifest,
	}
	b, err := m.MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func marshalManifest(t *testing.T, h uint32, manifest []byte) []byte {
	t.Helper()
	m := &protocol.CNETMsg_SpawnGroup_ManifestUpdate{
		Spawngrouphandle:   ptr(h),
		Spawngroupmanifest: manifest,
	}
	b, err := m.MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func marshalSetCreation(t *testing.T, h, seq uint32, tc int32) []byte {
	t.Helper()
	m := &protocol.CNETMsg_SpawnGroup_SetCreationTick{
		Spawngrouphandle: ptr(h),
		Creationsequence: ptr(seq),
		Tickcount:        ptr(tc),
	}
	b, err := m.MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func marshalUnload(t *testing.T, h uint32, tc int32) []byte {
	t.Helper()
	m := &protocol.CNETMsg_SpawnGroup_Unload{
		Spawngrouphandle: ptr(h),
		Tickcount:        ptr(tc),
	}
	b, err := m.MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	return b
}

// TestSpawnGroupPreloadSeekAndDedup checks all post-signon spawn-group invariants without
// requiring an external replay file:
//   - dynamic resource loads (worldname=="") and manifest/creation updates preload on opening,
//     clamp future tickcounts, and mirror into DEM_SpawnGroups;
//   - non-empty world loads stay lazy and emit ahead of PacketEntities on jumpTo;
//   - normal playback crossing an already-emitted spawn-group message skips duplicates;
//   - unloads for protected dynamic handles are suppressed while reused handles unload normally.
func TestSpawnGroupPreloadSeekAndDedup(t *testing.T) {
	sgTick0 := marshalLoad(t, 1, 1, 64, "dl_midtown", false, []byte{1, 2})
	sgDyn6 := marshalLoad(t, 6, 6, 24000, "", false, []byte{6, 6, 6})
	sgMan6 := marshalManifest(t, 6, []byte{6, 7})
	sgSet6 := marshalSetCreation(t, 6, 9, 25000)
	sgSubMap := marshalLoad(t, 7, 11, 30000, "dl_sublump", false, []byte{7})
	sgMan7 := marshalManifest(t, 7, []byte{7, 8})
	sgReusedA := marshalLoad(t, 8, 14, 32000, "", false, []byte{8, 1})
	sgReusedB := marshalLoad(t, 8, 15, 36000, "", false, []byte{8, 2})

	ix := &index.Index{
		SpawnGroupMsgs: []index.SpawnGroupMsg{
			{Tick: 0, Kind: index.MsgSpawnGroupLoad, Data: sgTick0},
			{Tick: 24000, Kind: index.MsgSpawnGroupLoad, Data: sgDyn6},
			{Tick: 24500, Kind: index.MsgSpawnGroupManifestUpdate, Data: sgMan6},
			{Tick: 25000, Kind: index.MsgSpawnGroupSetCreation, Data: sgSet6},
			{Tick: 30000, Kind: index.MsgSpawnGroupLoad, Data: sgSubMap},
			{Tick: 30500, Kind: index.MsgSpawnGroupManifestUpdate, Data: sgMan7},
			{Tick: 32000, Kind: index.MsgSpawnGroupLoad, Data: sgReusedA},
			{Tick: 36000, Kind: index.MsgSpawnGroupLoad, Data: sgReusedB},
		},
	}

	w := &writer{ix: ix, serverBase: 1000}
	w.pk.Reset()
	w.emitOpeningSpawnGroups(0)
	openMsgs, err := demofile.Messages(w.pk.Bytes(), nil)
	if err != nil {
		t.Fatal(err)
	}
	// Expect: tick-0 map load + dynamic h=6 load + h=6 manifest + h=6 setCreation = 4 msgs.
	// h=7 (non-empty world) and h=8 (reused handle) stay lazy until seek/playback.
	if len(openMsgs) != 4 {
		t.Fatalf("opening emitted %d spawn-group messages, want 4", len(openMsgs))
	}
	// Verify Tickcount was clamped to emitted(0) == 1000 on preloaded h=6 load and setCreation.
	ld6 := &protocol.CNETMsg_SpawnGroup_Load{}
	if err := ld6.UnmarshalVT(openMsgs[1].Data); err != nil {
		t.Fatal(err)
	}
	if ld6.GetSpawngrouphandle() != 6 || ld6.GetCreationsequence() != 6 || ld6.GetTickcount() != 1000 {
		t.Fatalf("preloaded load h=%d seq=%d tc=%d, want 6/6/1000",
			ld6.GetSpawngrouphandle(), ld6.GetCreationsequence(), ld6.GetTickcount())
	}
	sc6 := &protocol.CNETMsg_SpawnGroup_SetCreationTick{}
	if err := sc6.UnmarshalVT(openMsgs[3].Data); err != nil {
		t.Fatal(err)
	}
	if sc6.GetCreationsequence() != 9 || sc6.GetTickcount() != 1000 {
		t.Fatalf("preloaded setCreation seq=%d tc=%d, want 9/1000", sc6.GetCreationsequence(), sc6.GetTickcount())
	}

	// DEM_SpawnGroups augmentation mirrors preloaded dynamic loads without duplicating existing handles.
	var existingPK demofile.PacketWriter
	existingPK.Add(index.MsgSpawnGroupLoad, sgTick0)
	baseDSG, err := (&protocol.CDemoSpawnGroups{Msgs: [][]byte{bytes.Clone(existingPK.Bytes())}}).MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	augRaw, err := w.augmentDemoSpawnGroups(baseDSG)
	if err != nil {
		t.Fatal(err)
	}
	aug := &protocol.CDemoSpawnGroups{}
	if err := aug.UnmarshalVT(augRaw); err != nil {
		t.Fatal(err)
	}
	if len(aug.GetMsgs()) != 2 {
		t.Fatalf("augmented DEM_SpawnGroups has %d msgs, want 2 (h=1 + preloaded h=6)", len(aug.GetMsgs()))
	}

	// Playback crossing tick 24000 must NOT re-emit already-preloaded h=6 load.
	w.pk.Reset()
	w.handleLiveSpawnGroup(50, 24000, demofile.Message{Kind: index.MsgSpawnGroupLoad, Data: sgDyn6})
	if len(w.pk.Bytes()) != 0 {
		t.Fatalf("already-preloaded load was re-emitted during playback (%d bytes)", len(w.pk.Bytes()))
	}

	// Unload for protected dynamic handle 6 is suppressed; unload for reused handle 8 passes through.
	w.pk.Reset()
	w.handleLiveSpawnGroupUnload(60, demofile.Message{Kind: index.MsgSpawnGroupUnload, Data: marshalUnload(t, 6, 26000)})
	if len(w.pk.Bytes()) != 0 {
		t.Fatalf("unload of protected dynamic handle 6 was not suppressed")
	}
	w.handleLiveSpawnGroupUnload(60, demofile.Message{Kind: index.MsgSpawnGroupUnload, Data: marshalUnload(t, 8, 34000)})
	ulMsgs, err := demofile.Messages(w.pk.Bytes(), nil)
	if err != nil || len(ulMsgs) != 1 {
		t.Fatalf("unload of reused handle 8: len=%d err=%v, want 1", len(ulMsgs), err)
	}

	// Seeking to tick 31000 must deliver lazy h=7 load and h=7 manifest update, and not h=8.
	w.pk.Reset()
	w.emitSpawnGroupsThrough(100, 31000)
	seekMsgs, err := demofile.Messages(w.pk.Bytes(), nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(seekMsgs) != 2 {
		t.Fatalf("seek to 31000 emitted %d spawn-group messages, want 2 (h=7 load + manifest)", len(seekMsgs))
	}
	if seekMsgs[0].Kind != index.MsgSpawnGroupLoad || seekMsgs[1].Kind != index.MsgSpawnGroupManifestUpdate {
		t.Fatalf("seek to 31000 kinds = (%d, %d)", seekMsgs[0].Kind, seekMsgs[1].Kind)
	}

	// A second seek to 31000 must emit 0 spawn-group messages (already delivered).
	w.pk.Reset()
	w.emitSpawnGroupsThrough(101, 31000)
	if len(w.pk.Bytes()) != 0 {
		t.Fatalf("second seek to 31000 re-emitted %d bytes", len(w.pk.Bytes()))
	}
}

// TestLiveSpawnGroupSeekAndRewind verifies Live stub creation, forward/backward seeks, and
// Snapshot/Rewind restoration when a replay has post-signon SpawnGroupMsgs.
func TestLiveSpawnGroupSeekAndRewind(t *testing.T) {
	base := testdemo.Index(t)
	if base.LastTick < 40000 {
		t.Skip("replay too short")
	}
	// Shallow-copy the index and inject synthetic post-signon spawn groups like kanye.dem.
	ix := *base
	sgDyn := marshalLoad(t, 60, 60, 20000, "", false, []byte{0xAA, 0xBB})
	sgLazy := marshalLoad(t, 61, 61, 30000, "dl_extra_lump", false, []byte{0xCC})
	ix.SpawnGroupMsgs = append(append([]index.SpawnGroupMsg(nil), base.SpawnGroupMsgs...),
		index.SpawnGroupMsg{Tick: 20000, Kind: index.MsgSpawnGroupLoad, Data: sgDyn},
		index.SpawnGroupMsg{Tick: 30000, Kind: index.MsgSpawnGroupLoad, Data: sgLazy},
	)

	l, err := NewLive(&ix, LiveOptions{Start: ix.FirstTick, IdleTicks: 4})
	if err != nil {
		t.Fatal(err)
	}
	defer l.Close()
	stubPath := filepath.Join(t.TempDir(), "stub_sg.dem")
	stub, err := l.WriteStub(stubPath)
	if err != nil {
		t.Fatal(err)
	}
	if err := l.Attach(stub.Base); err != nil {
		t.Fatal(err)
	}

	// Verify DEM_SpawnGroups and opening packet in stub both carry preloaded dynamic h=60.
	r, err := demofile.Open(stubPath)
	if err != nil {
		t.Fatal(err)
	}
	defer r.Close()
	var sawOpen60, sawTail60 bool
	for {
		rec, err := r.Next()
		if err != nil {
			break
		}
		if rec.Kind == demofile.Packet && rec.Tick == 0 {
			pkt := &protocol.CDemoPacket{}
			_ = pkt.UnmarshalVT(rec.Payload)
			msgs, _ := demofile.Messages(pkt.GetData(), nil)
			for _, m := range msgs {
				if m.Kind == index.MsgSpawnGroupLoad {
					ld := &protocol.CNETMsg_SpawnGroup_Load{}
					if ld.UnmarshalVT(m.Data) == nil && ld.GetSpawngrouphandle() == 60 {
						sawOpen60 = true
					}
				}
			}
		}
		if rec.Kind == demofile.SpawnGroups {
			dsg := &protocol.CDemoSpawnGroups{}
			_ = dsg.UnmarshalVT(rec.Payload)
			for _, raw := range dsg.GetMsgs() {
				msgs, _ := demofile.Messages(raw, nil)
				for _, m := range msgs {
					if m.Kind == index.MsgSpawnGroupLoad {
						ld := &protocol.CNETMsg_SpawnGroup_Load{}
						if ld.UnmarshalVT(m.Data) == nil && ld.GetSpawngrouphandle() == 60 {
							sawTail60 = true
						}
					}
				}
			}
		}
	}
	if !sawOpen60 || !sawTail60 {
		t.Fatalf("stub missing preloaded h=60: opening=%v DEM_SpawnGroups=%v", sawOpen60, sawTail60)
	}

	// Snapshot before seeking past lazy h=61, seek to 35000, confirm h=61 arrives BEFORE PacketEntities.
	snap := l.Snapshot()
	checkSeekHas61 := func(rec Record, want bool) {
		t.Helper()
		pkt := &protocol.CDemoPacket{}
		if err := pkt.UnmarshalVT(rec.Payload); err != nil {
			t.Fatal(err)
		}
		msgs, err := demofile.Messages(pkt.GetData(), nil)
		if err != nil {
			t.Fatal(err)
		}
		sgIdx, peIdx := -1, -1
		for i, m := range msgs {
			if m.Kind == index.MsgSpawnGroupLoad {
				ld := &protocol.CNETMsg_SpawnGroup_Load{}
				if ld.UnmarshalVT(m.Data) == nil && ld.GetSpawngrouphandle() == 61 {
					sgIdx = i
				}
			}
			if m.Kind == index.MsgPacketEntities && peIdx < 0 {
				peIdx = i
			}
		}
		if want && (sgIdx < 0 || peIdx < 0 || sgIdx > peIdx) {
			t.Fatalf("seek packet h=61 idx=%d PacketEntities idx=%d; want h=61 before PacketEntities", sgIdx, peIdx)
		}
		if !want && sgIdx >= 0 {
			t.Fatalf("seek packet unexpectedly re-emitted h=61")
		}
	}

	rec1, err := l.Seek(35000, true, false)
	if err != nil {
		t.Fatal(err)
	}
	checkSeekHas61(rec1, true)

	// Seeking again after h=61 was sent must NOT duplicate it.
	rec2, err := l.Seek(36000, true, false)
	if err != nil {
		t.Fatal(err)
	}
	checkSeekHas61(rec2, false)

	// Rewinding to before rec1 restores sgSent so seeking to 35000 delivers h=61 again.
	if err := l.Rewind(snap); err != nil {
		t.Fatal(err)
	}
	rec3, err := l.Seek(35000, true, false)
	if err != nil {
		t.Fatal(err)
	}
	checkSeekHas61(rec3, true)
}
