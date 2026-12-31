package repair

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/bitio"
	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/s2"
)

func TestParseAndEncodeWireHandle(t *testing.T) {
	// Verify valid controller handles round-trip cleanly.
	cases := []struct {
		index  int32
		serial uint32
		handle uint64
	}{
		{1, 124, (124 << 14) | 1},
		{64, 0x1FFFF, (0x1FFFF << 14) | 64},
		{7, 0, 7},
	}
	for _, tc := range cases {
		if got := encodeWireHandle(tc.index, tc.serial); got != tc.handle {
			t.Fatalf("encodeWireHandle(%d, %d) = 0x%x, want 0x%x", tc.index, tc.serial, got, tc.handle)
		}
		idx, serial, ok := parseControllerHandle(tc.handle)
		if !ok || idx != tc.index || serial != tc.serial {
			t.Fatalf("parseControllerHandle(0x%x) = (%d, %d, %v), want (%d, %d, true)",
				tc.handle, idx, serial, ok, tc.index, tc.serial)
		}
	}

	// Verify invalid or non-player entity handles are rejected.
	invalid := []uint64{
		0,
		invalidWireHandle24,
		invalidWireHandle32,
		124 << 14,         // index 0 (worldspawn)
		(10 << 14) | 65,   // index above 64
		(10 << 14) | 2030, // pawn index
		(10 << 14) | 0x3FFF,
	}
	for _, h := range invalid {
		if idx, serial, ok := parseControllerHandle(h); ok {
			t.Fatalf("parseControllerHandle(0x%x) unexpectedly succeeded: (%d, %d)", h, idx, serial)
		}
	}
}

func TestEncodeAndDecodeFieldValues(t *testing.T) {
	// Check every supported wire encoding round-trips through encodeValue and decode helpers.
	fBool := &s2.Field{Dec: &s2.Decoder{Kind: s2.DBool}}
	vBool, ok := encodeValue(fBool.Dec, true)
	if !ok {
		t.Fatal("encodeValue DBool failed")
	}
	if u, ok := decodeUint(fBool, vBool); !ok || u != 1 {
		t.Fatalf("decodeUint DBool = (%d, %v), want (1, true)", u, ok)
	}

	fFixed8 := &s2.Field{Dec: &s2.Decoder{Kind: s2.DFixed8}}
	vFixed8, ok := encodeValue(fFixed8.Dec, uint64(200))
	if !ok {
		t.Fatal("encodeValue DFixed8 failed")
	}
	if u, ok := decodeUint(fFixed8, vFixed8); !ok || u != 200 {
		t.Fatalf("decodeUint DFixed8 = (%d, %v), want (200, true)", u, ok)
	}

	fFixed8S := &s2.Field{Dec: &s2.Decoder{Kind: s2.DFixed8Signed}}
	vFixed8S, ok := encodeValue(fFixed8S.Dec, int64(-12))
	if !ok {
		t.Fatal("encodeValue DFixed8Signed failed")
	}
	if s, ok := decodeInt(fFixed8S, vFixed8S); !ok || s != -12 {
		t.Fatalf("decodeInt DFixed8Signed = (%d, %v), want (-12, true)", s, ok)
	}

	fVarint32 := &s2.Field{Dec: &s2.Decoder{Kind: s2.DVarint32}}
	for _, want := range []int64{0, 1, -1, 550, -99999} {
		v, ok := encodeValue(fVarint32.Dec, want)
		if !ok {
			t.Fatalf("encodeValue DVarint32(%d) failed", want)
		}
		if got, ok := decodeInt(fVarint32, v); !ok || got != want {
			t.Fatalf("decodeInt DVarint32(%d) = (%d, %v)", want, got, ok)
		}
	}

	fUvarint64 := &s2.Field{Dec: &s2.Decoder{Kind: s2.DUvarint64}}
	wantU64 := uint64(0x011000010ABCDEF1)
	vU64, ok := encodeValue(fUvarint64.Dec, wantU64)
	if !ok {
		t.Fatal("encodeValue DUvarint64 failed")
	}
	if got, ok := decodeUint(fUvarint64, vU64); !ok || got != wantU64 {
		t.Fatalf("decodeUint DUvarint64 = (0x%x, %v), want 0x%x", got, ok, wantU64)
	}

	fFixed64 := &s2.Field{Dec: &s2.Decoder{Kind: s2.DFixed64}}
	vF64, ok := encodeValue(fFixed64.Dec, wantU64)
	if !ok {
		t.Fatal("encodeValue DFixed64 failed")
	}
	if got, ok := decodeUint(fFixed64, vF64); !ok || got != wantU64 {
		t.Fatalf("decodeUint DFixed64 = (0x%x, %v), want 0x%x", got, ok, wantU64)
	}

	fStr := &s2.Field{Dec: &s2.Decoder{Kind: s2.DString}}
	vStr, ok := encodeValue(fStr.Dec, "TestPlayer")
	if !ok {
		t.Fatal("encodeValue DString failed")
	}
	gotStr, err := vStr.Reader().ReadStringMax(64)
	if err != nil || gotStr != "TestPlayer" {
		t.Fatalf("ReadStringMax = (%q, %v), want TestPlayer", gotStr, err)
	}
}

func TestRepairMissingControllersSynthetic(t *testing.T) {
	// Build a synthetic demo with SourceTV Ent[2] present and three orphaned pawns
	// referencing missing controller slots 1, 3, and 5.
	dir := t.TempDir()
	inPath := filepath.Join(dir, "broken.dem")
	outPath := filepath.Join(dir, "repaired.dem")
	outPath2 := filepath.Join(dir, "repaired_again.dem")

	fx := buildSyntheticSchema(t)
	userInfos := map[int]*protocol.CMsgPlayerInfo{
		0: {Name: ptr("AlphaOne"), Steamid: ptr(uint64(0x0110000101234567))},
		1: {Name: ptr("SourceTV"), Steamid: ptr(uint64(0x0140000100000000)), Fakeplayer: ptr(true), Ishltv: ptr(true)},
		2: {Name: ptr("BetaThree"), Xuid: ptr(uint64(0x01100001089ABCDE))},
		// Slot 4 intentionally omitted to verify "Player" / 0 fallback.
	}

	sourceTVTick3 := makeControllerOp(t, fx.ctrlCls, 2, 436, map[string]any{
		"m_fFlags":        uint64(0x200),
		"m_nTickBase":     uint64(10),
		"m_iszPlayerName": "SourceTV",
	})
	sourceTVTick3843 := makeControllerOp(t, fx.ctrlCls, 2, 436, map[string]any{
		"m_fFlags":        uint64(0x200),
		"m_nTickBase":     uint64(99),
		"m_iszPlayerName": "SourceTV",
	})
	pawn1 := makePawnOp(t, fx.pawnCls, 1200, 77, map[string]any{
		"m_hController": encodeWireHandle(1, 55),
		"m_iTeamNum":    uint64(2),
		"m_CCitadelHeroComponent.m_spawnedHero.m_nHeroID": uint64(42),
		"m_iHealth":    int64(620),
		"m_iMaxHealth": int64(700),
	})
	pawn3 := makePawnOp(t, fx.pawnCls, 1201, 88, map[string]any{
		"m_hController": encodeWireHandle(3, 66),
		"m_iTeamNum":    uint64(3),
		"m_CCitadelHeroComponent.m_spawnedHero.m_nHeroID": uint64(19),
		"m_iHealth":    int64(0),
		"m_iMaxHealth": int64(800),
	})
	pawn5 := makePawnOp(t, fx.pawnCls, 1202, 99, map[string]any{
		"m_hController": encodeWireHandle(5, 77),
		"m_CCitadelHeroComponent.m_spawnedHero.m_nHeroID": uint64(12),
	})
	healthyPawn := makePawnOp(t, fx.pawnCls, 1203, 111, map[string]any{
		"m_hController": encodeWireHandle(2, 436),
		"m_iTeamNum":    uint64(1),
	})

	writeSyntheticDemo(t, inPath, fx, userInfos, []syntheticFrame{
		{kind: demofile.Packet, tick: 3, isDelta: false, ops: []entity.Op{sourceTVTick3}, withSerializedSizes: true},
		{kind: demofile.FullPacket, tick: 3, isDelta: false, ops: []entity.Op{sourceTVTick3}, withSerializedSizes: true},
		{kind: demofile.FullPacket, tick: 3843, isDelta: false, ops: []entity.Op{sourceTVTick3843, pawn1, pawn3, pawn5, healthyPawn}, withSerializedSizes: true},
	})

	// Run repair and check the returned Report.
	rep, err := RepairMissingControllers(inPath, outPath)
	if err != nil {
		t.Fatalf("RepairMissingControllers failed: %v", err)
	}
	if rep.PatchedPackets != 1 || rep.PatchedFullPackets != 2 {
		t.Fatalf("patched counts = (%d, %d), want (1, 2)", rep.PatchedPackets, rep.PatchedFullPackets)
	}
	wantSpecs := []ControllerSpec{
		{Index: 1, Serial: 55, PawnIndex: 1200, PawnSerial: 77, PlayerName: "AlphaOne", SteamID: 0x0110000101234567, HeroID: 42, TeamNum: 2, Health: 620, MaxHealth: 700},
		{Index: 3, Serial: 66, PawnIndex: 1201, PawnSerial: 88, PlayerName: "BetaThree", SteamID: 0x01100001089ABCDE, HeroID: 19, TeamNum: 3, Health: 800, MaxHealth: 800},
		{Index: 5, Serial: 77, PawnIndex: 1202, PawnSerial: 99, PlayerName: "Player", SteamID: 0, HeroID: 12, TeamNum: 2, Health: 550, MaxHealth: 550},
	}
	if len(rep.Controllers) != len(wantSpecs) {
		t.Fatalf("got %d controllers, want %d: %+v", len(rep.Controllers), len(wantSpecs), rep.Controllers)
	}
	for i := range wantSpecs {
		if rep.Controllers[i] != wantSpecs[i] {
			t.Fatalf("controller[%d] = %+v, want %+v", i, rep.Controllers[i], wantSpecs[i])
		}
	}

	// Decode the repaired output and verify header offsets, ordering, SerializedEntities, and field values.
	r, err := demofile.Open(outPath)
	if err != nil {
		t.Fatalf("open repaired output: %v", err)
	}
	defer r.Close()
	if r.Header.FileInfoOffset == 0 || r.Header.SpawnGroupsOffset == 0 {
		t.Fatalf("header offsets not populated: %+v", r.Header)
	}
	sg, err := index.ReadSignon(r)
	if err != nil {
		t.Fatalf("ReadSignon repaired: %v", err)
	}
	pl := index.NewPlayer(sg)
	fullFrames := 0
	var fileInfoOff, spawnGroupsOff int64
	pl.OnEntities = func(rec *demofile.Record, e *index.Entities) error {
		if !e.Full {
			return nil
		}
		fullFrames++
		if int(e.Msg.GetUpdatedEntries()) != len(e.Ops) {
			t.Fatalf("tick %d: UpdatedEntries=%d, len(Ops)=%d", rec.Tick, e.Msg.GetUpdatedEntries(), len(e.Ops))
		}
		if got := entity.SerializedSizes(pl.Dec.Sizes); !bytes.Equal(got, e.Msg.GetSerializedEntities()) {
			t.Fatalf("tick %d: SerializedEntities mismatch", rec.Tick)
		}
		byIdx := map[int32]entity.Op{}
		for i, op := range e.Ops {
			if i > 0 && op.Index <= e.Ops[i-1].Index {
				t.Fatalf("tick %d: ops not strictly ascending at %d (%d <= %d)", rec.Tick, i, op.Index, e.Ops[i-1].Index)
			}
			byIdx[op.Index] = op
		}
		for _, want := range wantSpecs {
			op, ok := byIdx[want.Index]
			if !ok {
				t.Fatalf("tick %d: missing synthesized Ent[%d]", rec.Tick, want.Index)
			}
			if op.Cmd != entity.CmdCreate || op.Class.Name != "CCitadelPlayerController" || op.Serial != want.Serial {
				t.Fatalf("tick %d: Ent[%d] header = (cmd=%d cls=%s serial=%d)", rec.Tick, want.Index, op.Cmd, op.Class.Name, op.Serial)
			}
			assertOpUint(t, op, "m_fFlags", flagClient)
			assertOpUint(t, op, "m_iTeamNum", uint64(want.TeamNum))
			assertOpUint(t, op, "m_hPawn", encodeWireHandle(want.PawnIndex, want.PawnSerial))
			assertOpUint(t, op, "m_hHeroPawn", encodeWireHandle(want.PawnIndex, want.PawnSerial))
			assertOpString(t, op, "m_iszPlayerName", want.PlayerName)
			assertOpUint(t, op, "m_steamID", want.SteamID)
			assertOpUint(t, op, "m_iConnected", 0)
			assertOpUint(t, op, "m_unLobbyPlayerSlot", uint64(want.Index))
			assertOpUint(t, op, "m_PlayerDataGlobal.m_nHeroID", uint64(want.HeroID))
			assertOpUint(t, op, "m_PlayerDataGlobal.m_nPreGameHeroID", uint64(want.HeroID))
			assertOpUint(t, op, "m_PlayerDataGlobal.m_bAlive", 1)
			assertOpInt(t, op, "m_PlayerDataGlobal.m_iHealth", int64(want.Health))
			assertOpInt(t, op, "m_PlayerDataGlobal.m_iHealthMax", int64(want.MaxHealth))
			assertOpInt(t, op, "m_PlayerDataGlobal.m_iLevel", defaultLevel)
			if rec.Tick == 3843 {
				// Cloned from template Ent[2] in the same frame.
				assertOpUint(t, op, "m_nTickBase", 99)
			}
		}
		return nil
	}
	for {
		rec, err := r.Next()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			t.Fatalf("read repaired record: %v", err)
		}
		if rec.Kind == demofile.FileInfo {
			fileInfoOff = rec.Offset
		} else if rec.Kind == demofile.SpawnGroups {
			spawnGroupsOff = rec.Offset
		}
		if err := pl.Apply(&rec); err != nil {
			t.Fatalf("apply repaired record: %v", err)
		}
	}
	if fullFrames != 3 {
		t.Fatalf("decoded %d full frames, want 3", fullFrames)
	}
	if int64(r.Header.FileInfoOffset) != fileInfoOff || int64(r.Header.SpawnGroupsOffset) != spawnGroupsOff {
		t.Fatalf("header offsets = (%d, %d), want (%d, %d)",
			r.Header.FileInfoOffset, r.Header.SpawnGroupsOffset, fileInfoOff, spawnGroupsOff)
	}

	// Re-running repair on the repaired demo must return ErrNotApplicable and leave no file.
	if _, err := RepairMissingControllers(outPath, outPath2); !errors.Is(err, ErrNotApplicable) {
		t.Fatalf("second repair err = %v, want ErrNotApplicable", err)
	}
	if _, err := os.Stat(outPath2); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("inapplicable repair left output file behind: %v", err)
	}
}

func TestRepairMissingControllersHealthyDemoNotApplicable(t *testing.T) {
	// Build a healthy demo where every pawn's controller already exists.
	dir := t.TempDir()
	inPath := filepath.Join(dir, "healthy.dem")
	outPath := filepath.Join(dir, "out.dem")

	fx := buildSyntheticSchema(t)
	ctrl1 := makeControllerOp(t, fx.ctrlCls, 1, 55, map[string]any{"m_fFlags": flagClient})
	pawn1 := makePawnOp(t, fx.pawnCls, 1200, 77, map[string]any{"m_hController": encodeWireHandle(1, 55)})
	writeSyntheticDemo(t, inPath, fx, nil, []syntheticFrame{
		{kind: demofile.FullPacket, tick: 3, isDelta: false, ops: []entity.Op{ctrl1, pawn1}, withSerializedSizes: true},
	})

	if _, err := RepairMissingControllers(inPath, outPath); !errors.Is(err, ErrNotApplicable) {
		t.Fatalf("healthy demo err = %v, want ErrNotApplicable", err)
	}
	if _, err := os.Stat(outPath); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("healthy demo left output file behind: %v", err)
	}
}

func TestRepairMissingControllersDeltaOnlyShortDemo(t *testing.T) {
	// Build a short demo whose only non-delta frame precedes pawn spawn in a delta packet.
	dir := t.TempDir()
	inPath := filepath.Join(dir, "short.dem")
	outPath := filepath.Join(dir, "short_repaired.dem")
	outPath2 := filepath.Join(dir, "short_repaired_again.dem")

	fx := buildSyntheticSchema(t)
	userInfos := map[int]*protocol.CMsgPlayerInfo{
		3: {Name: ptr("ShortClipPlayer"), Steamid: ptr(uint64(0x0110000100001234))},
	}
	sourceTV := makeControllerOp(t, fx.ctrlCls, 2, 436, map[string]any{"m_fFlags": uint64(0x200)})
	pawn4 := makePawnOp(t, fx.pawnCls, 1500, 321, map[string]any{
		"m_hController": encodeWireHandle(4, 91),
		"m_iTeamNum":    uint64(3),
		"m_CCitadelHeroComponent.m_spawnedHero.m_nHeroID": uint64(27),
		"m_iHealth":    int64(600),
		"m_iMaxHealth": int64(600),
	})
	writeSyntheticDemo(t, inPath, fx, userInfos, []syntheticFrame{
		{kind: demofile.Packet, tick: 3, isDelta: false, ops: []entity.Op{sourceTV}, withSerializedSizes: true},
		{kind: demofile.Packet, tick: 18, isDelta: true, ops: []entity.Op{pawn4}, withSerializedSizes: true},
	})

	rep, err := RepairMissingControllers(inPath, outPath)
	if err != nil {
		t.Fatalf("short demo repair failed: %v", err)
	}
	if rep.PatchedPackets != 1 || rep.PatchedFullPackets != 0 || len(rep.Controllers) != 1 {
		t.Fatalf("unexpected short demo report: %+v", rep)
	}
	got := rep.Controllers[0]
	if got.Index != 4 || got.Serial != 91 || got.PawnIndex != 1500 || got.PawnSerial != 321 ||
		got.PlayerName != "ShortClipPlayer" || got.SteamID != 0x0110000100001234 || got.HeroID != 27 {
		t.Fatalf("unexpected short demo spec: %+v", got)
	}
	if _, err := RepairMissingControllers(outPath, outPath2); !errors.Is(err, ErrNotApplicable) {
		t.Fatalf("second short demo repair err = %v, want ErrNotApplicable", err)
	}
}

func TestRepairMissingControllersRejectsSameInAndOut(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "same.dem")
	if err := os.WriteFile(path, []byte("placeholder"), 0o644); err != nil {
		t.Fatal(err)
	}
	if _, err := RepairMissingControllers(path, path); err == nil || errors.Is(err, ErrNotApplicable) {
		t.Fatalf("expected non-ErrNotApplicable error for identical paths, got %v", err)
	}
}

func TestRepairMissingControllersMultiFullPacketDeltaDetection(t *testing.T) {
	// Allocate temp paths for a four-FullPacket demo whose orphaned pawn appears in a delta.
	dir := t.TempDir()
	inPath := filepath.Join(dir, "multi_full_delta.dem")
	outPath := filepath.Join(dir, "multi_full_delta_repaired.dem")
	outPath2 := filepath.Join(dir, "multi_full_delta_repaired_again.dem")

	// Prepare the synthetic schema, userinfo metadata, SourceTV controller, and orphaned pawn.
	fx := buildSyntheticSchema(t)
	userInfos := map[int]*protocol.CMsgPlayerInfo{
		3: {Name: ptr("LateSpawnHero"), Steamid: ptr(uint64(0x0110000100005678))},
	}
	sourceTV := makeControllerOp(t, fx.ctrlCls, 2, 436, map[string]any{"m_fFlags": uint64(0x200)})
	pawn4 := makePawnOp(t, fx.pawnCls, 1600, 412, map[string]any{
		"m_hController": encodeWireHandle(4, 95),
		"m_iTeamNum":    uint64(2),
		"m_CCitadelHeroComponent.m_spawnedHero.m_nHeroID": uint64(31),
		"m_iHealth":    int64(640),
		"m_iMaxHealth": int64(640),
	})

	// Write four SourceTV-only FullPackets followed by a delta packet creating the orphaned pawn.
	writeSyntheticDemo(t, inPath, fx, userInfos, []syntheticFrame{
		{kind: demofile.FullPacket, tick: 3, isDelta: false, ops: []entity.Op{sourceTV}, withSerializedSizes: true},
		{kind: demofile.FullPacket, tick: 3843, isDelta: false, ops: []entity.Op{sourceTV}, withSerializedSizes: true},
		{kind: demofile.FullPacket, tick: 7683, isDelta: false, ops: []entity.Op{sourceTV}, withSerializedSizes: true},
		{kind: demofile.FullPacket, tick: 11523, isDelta: false, ops: []entity.Op{sourceTV}, withSerializedSizes: true},
		{kind: demofile.Packet, tick: 11600, isDelta: true, ops: []entity.Op{pawn4}, withSerializedSizes: true},
	})

	// Run RepairMissingControllers and verify all four FullPackets received synthesized Ent[4].
	rep, err := RepairMissingControllers(inPath, outPath)
	if err != nil {
		t.Fatalf("multi-FullPacket delta repair failed: %v", err)
	}
	if rep.PatchedPackets != 0 || rep.PatchedFullPackets != 4 || len(rep.Controllers) != 1 {
		t.Fatalf("unexpected report for >=3 FullPacket delta demo: %+v", rep)
	}
	got := rep.Controllers[0]
	if got.Index != 4 || got.Serial != 95 || got.PawnIndex != 1600 || got.PawnSerial != 412 ||
		got.PlayerName != "LateSpawnHero" || got.SteamID != 0x0110000100005678 || got.HeroID != 31 {
		t.Fatalf("unexpected controller spec: %+v", got)
	}

	// Confirm a second RepairMissingControllers pass returns ErrNotApplicable without creating output.
	if _, err := RepairMissingControllers(outPath, outPath2); !errors.Is(err, ErrNotApplicable) {
		t.Fatalf("second repair err = %v, want ErrNotApplicable", err)
	}
	if _, err := os.Stat(outPath2); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("second repair left output file behind: %v", err)
	}
}

func TestRepairMissingControllersMultiFullPacketHealthyDeltaNoFalsePositive(t *testing.T) {
	// Allocate temp paths for a healthy multi-FullPacket demo whose pawns spawn in deltas.
	dir := t.TempDir()
	inPath := filepath.Join(dir, "healthy_multi_full_delta.dem")
	outPath := filepath.Join(dir, "out.dem")

	// Prepare the synthetic schema, healthy controllers, and referencing pawns.
	fx := buildSyntheticSchema(t)
	sourceTV := makeControllerOp(t, fx.ctrlCls, 2, 436, map[string]any{"m_fFlags": uint64(0x200)})
	ctrl1 := makeControllerOp(t, fx.ctrlCls, 1, 55, map[string]any{"m_fFlags": flagClient})
	ctrl4 := makeControllerOp(t, fx.ctrlCls, 4, 95, map[string]any{"m_fFlags": flagClient})
	pawn1 := makePawnOp(t, fx.pawnCls, 1600, 412, map[string]any{"m_hController": encodeWireHandle(1, 55)})
	pawn4 := makePawnOp(t, fx.pawnCls, 1601, 413, map[string]any{"m_hController": encodeWireHandle(4, 95)})

	// Write three FullPackets plus delta packets where pawn4 precedes ctrl4 by one tick.
	writeSyntheticDemo(t, inPath, fx, nil, []syntheticFrame{
		{kind: demofile.FullPacket, tick: 3, isDelta: false, ops: []entity.Op{ctrl1, sourceTV}, withSerializedSizes: true},
		{kind: demofile.FullPacket, tick: 3843, isDelta: false, ops: []entity.Op{ctrl1, sourceTV}, withSerializedSizes: true},
		{kind: demofile.FullPacket, tick: 7683, isDelta: false, ops: []entity.Op{ctrl1, sourceTV}, withSerializedSizes: true},
		{kind: demofile.Packet, tick: 7700, isDelta: true, ops: []entity.Op{pawn1, pawn4}, withSerializedSizes: true},
		{kind: demofile.Packet, tick: 7701, isDelta: true, ops: []entity.Op{ctrl4}, withSerializedSizes: true},
	})

	// Verify RepairMissingControllers filters out ctrl4 via everPresent and writes no output file.
	if _, err := RepairMissingControllers(inPath, outPath); !errors.Is(err, ErrNotApplicable) {
		t.Fatalf("healthy multi-FullPacket demo err = %v, want ErrNotApplicable", err)
	}
	if _, err := os.Stat(outPath); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("healthy demo left output file behind: %v", err)
	}
}

func TestRepairMissingControllersRejectsCorruptProtobufRecords(t *testing.T) {
	// Prepare a synthetic schema with SourceTV and one orphaned pawn referencing missing Ent[1].
	fx := buildSyntheticSchema(t)
	sourceTV := makeControllerOp(t, fx.ctrlCls, 2, 436, map[string]any{"m_fFlags": uint64(0x200)})
	pawn1 := makePawnOp(t, fx.pawnCls, 1200, 77, map[string]any{
		"m_hController": encodeWireHandle(1, 55),
		"m_iTeamNum":    uint64(2),
	})

	// Define a writer that injects an optional raw record before or after SyncTick.
	writeWithRawRecord := func(t *testing.T, path string, preSync *demofile.Record, postSync *demofile.Record) {
		t.Helper()

		// Create the demo file and write FileHeader, SendTables, and ClassInfo signon records.
		w, err := demofile.Create(path)
		if err != nil {
			t.Fatal(err)
		}
		fh, err := (&protocol.CDemoFileHeader{DemoFileStamp: ptr("PBDEMS2\x00")}).MarshalVT()
		if err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(demofile.FileHeader, demofile.SignonTick, fh); err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(demofile.SendTables, demofile.SignonTick, fx.sendTablesPayload); err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(demofile.ClassInfo, demofile.SignonTick, fx.classInfoPayload); err != nil {
			t.Fatal(err)
		}

		// Write ServerInfo in a SignonPacket, any pre-SyncTick record, and the SyncTick barrier.
		siBytes, err := (&protocol.CSVCMsg_ServerInfo{MaxClasses: ptr(int32(16)), TickInterval: ptr(float32(1.0 / 64.0))}).MarshalVT()
		if err != nil {
			t.Fatal(err)
		}
		var spw demofile.PacketWriter
		spw.Add(index.MsgServerInfo, siBytes)
		signonPkt, err := (&protocol.CDemoPacket{Data: spw.Bytes()}).MarshalVT()
		if err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(demofile.SignonPacket, demofile.SignonTick, signonPkt); err != nil {
			t.Fatal(err)
		}
		if preSync != nil {
			if _, err := w.Write(preSync.Kind, preSync.Tick, preSync.Payload); err != nil {
				t.Fatal(err)
			}
		}
		if _, err := w.Write(demofile.SyncTick, demofile.SignonTick, nil); err != nil {
			t.Fatal(err)
		}

		// Write one valid broken FullPacket so detection finds missing controller Ent[1].
		var enc entity.Encoder
		ops := []entity.Op{sourceTV, pawn1}
		pe := &protocol.CSVCMsg_PacketEntities{
			MaxEntries:         ptr(int32(4096)),
			UpdatedEntries:     ptr(int32(len(ops))),
			LegacyIsDelta:      ptr(false),
			EntityData:         enc.Encode(ops, fx.schema.ClassIDBits),
			SerializedEntities: entity.SerializedSizes(enc.Sizes),
		}
		peBytes, err := pe.MarshalVT()
		if err != nil {
			t.Fatal(err)
		}
		var pw demofile.PacketWriter
		pw.Add(index.MsgPacketEntities, peBytes)
		fpBytes, err := (&protocol.CDemoFullPacket{Packet: &protocol.CDemoPacket{Data: pw.Bytes()}}).MarshalVT()
		if err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(demofile.FullPacket, 3, fpBytes); err != nil {
			t.Fatal(err)
		}

		// Append any post-SyncTick record, emit Stop, and finalize the demo header.
		if postSync != nil {
			if _, err := w.Write(postSync.Kind, postSync.Tick, postSync.Payload); err != nil {
				t.Fatal(err)
			}
		}
		if _, err := w.Write(demofile.Stop, 50, nil); err != nil {
			t.Fatal(err)
		}
		if err := w.Close(demofile.Header{}); err != nil {
			t.Fatal(err)
		}
	}

	// Verify corrupt post-SyncTick CDemoStringTables fails the scan pass cleanly.
	t.Run("corrupt CDemoStringTables after SyncTick", func(t *testing.T) {
		// Write a demo whose post-SyncTick CDemoStringTables payload has a truncated varint.
		dir := t.TempDir()
		inPath := filepath.Join(dir, "bad_st.dem")
		outPath := filepath.Join(dir, "out.dem")
		writeWithRawRecord(t, inPath, nil, &demofile.Record{
			Kind:    demofile.StringTables,
			Tick:    12,
			Payload: []byte{0x0a, 0x05, 0xff, 0xff},
		})

		// Verify RepairMissingControllers returns a CDemoStringTables error and leaves no output.
		_, err := RepairMissingControllers(inPath, outPath)
		if err == nil || errors.Is(err, ErrNotApplicable) || !strings.Contains(err.Error(), "CDemoStringTables") {
			t.Fatalf("expected CDemoStringTables unmarshal error, got %v", err)
		}
		if _, statErr := os.Stat(outPath); !errors.Is(statErr, os.ErrNotExist) {
			t.Fatalf("failed repair left output file behind: %v", statErr)
		}
	})

	// Verify corrupt CDemoPacket records skipped by PacketData fail the rewrite pass cleanly.
	t.Run("corrupt CDemoPacket in rewrite pass", func(t *testing.T) {
		// Write a demo with a wire-type-mismatched CDemoPacket rejected by UnmarshalVT in pass 2.
		dir := t.TempDir()
		inPath := filepath.Join(dir, "bad_pkt.dem")
		outPath := filepath.Join(dir, "out.dem")
		writeWithRawRecord(t, inPath, nil, &demofile.Record{
			Kind:    demofile.Packet,
			Tick:    25,
			Payload: []byte{0x18, 0x01},
		})

		// Verify RepairMissingControllers returns a CDemoPacket error and leaves no output.
		_, err := RepairMissingControllers(inPath, outPath)
		if err == nil || errors.Is(err, ErrNotApplicable) || !strings.Contains(err.Error(), "CDemoPacket") {
			t.Fatalf("expected CDemoPacket unmarshal error, got %v", err)
		}
		if _, statErr := os.Stat(outPath); !errors.Is(statErr, os.ErrNotExist) {
			t.Fatalf("failed repair left output file behind: %v", statErr)
		}
	})

	// Verify corrupt pre-SyncTick CDemoFullPacket records skipped by ReadSignon fail rewrite.
	t.Run("corrupt CDemoFullPacket in rewrite pass", func(t *testing.T) {
		// Write a demo with a corrupt CDemoFullPacket before SyncTick so rewrite hits UnmarshalVT.
		dir := t.TempDir()
		inPath := filepath.Join(dir, "bad_fp_pre.dem")
		outPath := filepath.Join(dir, "out.dem")
		writeWithRawRecord(t, inPath, &demofile.Record{
			Kind:    demofile.FullPacket,
			Tick:    demofile.SignonTick,
			Payload: []byte{0x12, 0x08, 0xff, 0xff},
		}, nil)

		// Verify RepairMissingControllers returns a CDemoFullPacket error and leaves no output.
		_, err := RepairMissingControllers(inPath, outPath)
		if err == nil || errors.Is(err, ErrNotApplicable) || !strings.Contains(err.Error(), "CDemoFullPacket") {
			t.Fatalf("expected CDemoFullPacket unmarshal error, got %v", err)
		}
		if _, statErr := os.Stat(outPath); !errors.Is(statErr, os.ErrNotExist) {
			t.Fatalf("failed repair left output file behind: %v", statErr)
		}
	})

	// Verify corrupt post-SyncTick CDemoFullPacket records fail the scan pass cleanly.
	t.Run("corrupt CDemoFullPacket in scan pass", func(t *testing.T) {
		// Write a demo with a corrupt CDemoFullPacket after SyncTick so scan hits UnmarshalVT.
		dir := t.TempDir()
		inPath := filepath.Join(dir, "bad_fp_post.dem")
		outPath := filepath.Join(dir, "out.dem")
		writeWithRawRecord(t, inPath, nil, &demofile.Record{
			Kind:    demofile.FullPacket,
			Tick:    30,
			Payload: []byte{0x12, 0x08, 0xff, 0xff},
		})

		// Verify RepairMissingControllers returns a CDemoFullPacket error and leaves no output.
		_, err := RepairMissingControllers(inPath, outPath)
		if err == nil || errors.Is(err, ErrNotApplicable) || !strings.Contains(err.Error(), "CDemoFullPacket") {
			t.Fatalf("expected CDemoFullPacket unmarshal error, got %v", err)
		}
		if _, statErr := os.Stat(outPath); !errors.Is(statErr, os.ErrNotExist) {
			t.Fatalf("failed repair left output file behind: %v", statErr)
		}
	})
}

type syntheticFixture struct {
	sendTablesPayload []byte
	classInfoPayload  []byte
	schema            *s2.Schema
	ctrlCls           *s2.Class
	pawnCls           *s2.Class
}

type syntheticFrame struct {
	kind                int32
	tick                uint32
	isDelta             bool
	ops                 []entity.Op
	withSerializedSizes bool
}

func buildSyntheticSchema(t *testing.T) *syntheticFixture {
	t.Helper()
	var syms []string
	symIdx := map[string]int32{}
	intern := func(s string) *int32 {
		if id, ok := symIdx[s]; ok {
			v := id
			return &v
		}
		id := int32(len(syms))
		syms = append(syms, s)
		symIdx[s] = id
		v := id
		return &v
	}

	var fields []*protocol.ProtoFlattenedSerializerFieldT
	addField := func(name, typ, sendNode, encoder string) int32 {
		pf := &protocol.ProtoFlattenedSerializerFieldT{
			VarNameSym: intern(name),
			VarTypeSym: intern(typ),
		}
		if sendNode != "" {
			pf.SendNodeSym = intern(sendNode)
		}
		if encoder != "" {
			pf.VarEncoderSym = intern(encoder)
		}
		idx := int32(len(fields))
		fields = append(fields, pf)
		return idx
	}

	ctrlFields := []int32{
		addField("m_fFlags", "uint32", "", ""),
		addField("m_nTickBase", "uint32", "", ""),
		addField("m_iTeamNum", "uint8", "", "fixed8"),
		addField("m_hPawn", "CHandle< CBasePlayerPawn >", "", ""),
		addField("m_iConnected", "PlayerConnectedState", "", ""),
		addField("m_iszPlayerName", "char[128]", "", ""),
		addField("m_steamID", "uint64", "", "fixed64"),
		addField("m_hHeroPawn", "CHandle< CCitadelPlayerPawn >", "", ""),
		addField("m_iLevel", "int32", "m_PlayerDataGlobal", ""),
		addField("m_iHealthMax", "int32", "m_PlayerDataGlobal", ""),
		addField("m_nHeroID", "HeroID_t", "m_PlayerDataGlobal", ""),
		addField("m_nPreGameHeroID", "HeroID_t", "m_PlayerDataGlobal", ""),
		addField("m_iHealth", "int32", "m_PlayerDataGlobal", ""),
		addField("m_bAlive", "bool", "m_PlayerDataGlobal", ""),
		addField("m_unLobbyPlayerSlot", "CitadelLobbyPlayerSlot_t", "", "fixed8"),
	}
	pawnFields := []int32{
		addField("m_iHealth", "int32", "", ""),
		addField("m_iMaxHealth", "int32", "", ""),
		addField("m_iTeamNum", "uint8", "", "fixed8"),
		addField("m_hController", "CHandle< CBasePlayerController >", "", ""),
		addField("m_nHeroID", "HeroID_t", "m_CCitadelHeroComponent.m_spawnedHero", ""),
	}

	flat := &protocol.CSVCMsg_FlattenedSerializer{
		Serializers: []*protocol.ProtoFlattenedSerializerT{
			{SerializerNameSym: intern("CCitadelPlayerController"), SerializerVersion: ptr(int32(0)), FieldsIndex: ctrlFields},
			{SerializerNameSym: intern("CCitadelPlayerPawn"), SerializerVersion: ptr(int32(0)), FieldsIndex: pawnFields},
		},
		Symbols: syms,
		Fields:  fields,
	}
	flatBytes, err := flat.MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	prefixed := binary.AppendUvarint(nil, uint64(len(flatBytes)))
	prefixed = append(prefixed, flatBytes...)
	sendTables := &protocol.CDemoSendTables{Data: prefixed}
	stBytes, err := sendTables.MarshalVT()
	if err != nil {
		t.Fatal(err)
	}

	classInfo := &protocol.CDemoClassInfo{
		Classes: []*protocol.CDemoClassInfoClassT{
			{ClassId: ptr(int32(1)), NetworkName: ptr("CCitadelPlayerController")},
			{ClassId: ptr(int32(2)), NetworkName: ptr("CCitadelPlayerPawn")},
		},
	}
	ciBytes, err := classInfo.MarshalVT()
	if err != nil {
		t.Fatal(err)
	}

	schema := s2.NewSchema()
	if err := schema.ApplySendTables(prefixed); err != nil {
		t.Fatal(err)
	}
	schema.ApplyClassInfo(classInfo)
	schema.ApplyServerInfo(&protocol.CSVCMsg_ServerInfo{MaxClasses: ptr(int32(16)), TickInterval: ptr(float32(1.0 / 64.0))})

	return &syntheticFixture{
		sendTablesPayload: stBytes,
		classInfoPayload:  ciBytes,
		schema:            schema,
		ctrlCls:           schema.ClassesByNam["CCitadelPlayerController"],
		pawnCls:           schema.ClassesByNam["CCitadelPlayerPawn"],
	}
}

func makeControllerOp(t *testing.T, cls *s2.Class, index int32, serial uint32, vals map[string]any) entity.Op {
	t.Helper()
	return makeEntityOp(t, cls, index, serial, vals)
}

func makePawnOp(t *testing.T, cls *s2.Class, index int32, serial uint32, vals map[string]any) entity.Op {
	t.Helper()
	return makeEntityOp(t, cls, index, serial, vals)
}

func makeEntityOp(t *testing.T, cls *s2.Class, index int32, serial uint32, vals map[string]any) entity.Op {
	t.Helper()
	var changes []entity.Change
	for name, val := range vals {
		ref := resolveClassField(cls, name)
		if !ref.ok {
			t.Fatalf("field %s not found on %s", name, cls.Name)
		}
		enc, ok := encodeValue(ref.leaf.Dec, val)
		if !ok {
			t.Fatalf("encodeValue failed for %s (%v)", name, val)
		}
		changes = append(changes, entity.Change{Path: ref.path, Value: enc, Leaf: ref.leaf.Field, Role: ref.leaf.Role})
	}
	for i := 0; i < len(changes); i++ {
		for j := i + 1; j < len(changes); j++ {
			if changes[j].Path.Less(changes[i].Path) {
				changes[i], changes[j] = changes[j], changes[i]
			}
		}
	}
	return entity.Op{Index: index, Cmd: entity.CmdCreate, Class: cls, Serial: serial, Changes: changes}
}

func writeSyntheticDemo(
	t *testing.T,
	path string,
	fx *syntheticFixture,
	userInfos map[int]*protocol.CMsgPlayerInfo,
	frames []syntheticFrame,
) {
	t.Helper()
	w, err := demofile.Create(path)
	if err != nil {
		t.Fatal(err)
	}
	fh, err := (&protocol.CDemoFileHeader{DemoFileStamp: ptr("PBDEMS2\x00")}).MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := w.Write(demofile.FileHeader, demofile.SignonTick, fh); err != nil {
		t.Fatal(err)
	}
	if _, err := w.Write(demofile.SendTables, demofile.SignonTick, fx.sendTablesPayload); err != nil {
		t.Fatal(err)
	}
	if _, err := w.Write(demofile.ClassInfo, demofile.SignonTick, fx.classInfoPayload); err != nil {
		t.Fatal(err)
	}

	// Write ServerInfo in a SignonPacket so schema.ClassIDBits and TickInterval are set.
	siBytes, err := (&protocol.CSVCMsg_ServerInfo{MaxClasses: ptr(int32(16)), TickInterval: ptr(float32(1.0 / 64.0))}).MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	var spw demofile.PacketWriter
	spw.Add(index.MsgServerInfo, siBytes)
	signonPkt, err := (&protocol.CDemoPacket{Data: spw.Bytes()}).MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := w.Write(demofile.SignonPacket, demofile.SignonTick, signonPkt); err != nil {
		t.Fatal(err)
	}

	// Write userinfo string table when provided.
	if len(userInfos) > 0 {
		maxSlot := 0
		for slot := range userInfos {
			if slot > maxSlot {
				maxSlot = slot
			}
		}
		items := make([]*protocol.CDemoStringTablesItemsT, maxSlot+1)
		for i := range items {
			key := itoa(i)
			it := &protocol.CDemoStringTablesItemsT{Str: &key}
			if pi := userInfos[i]; pi != nil {
				b, err := pi.MarshalVT()
				if err != nil {
					t.Fatal(err)
				}
				it.Data = b
			}
			items[i] = it
		}
		stMsg := &protocol.CDemoStringTables{
			Tables: []*protocol.CDemoStringTablesTableT{
				{TableName: ptr("userinfo"), Items: items},
			},
		}
		stBytes, err := stMsg.MarshalVT()
		if err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(demofile.StringTables, demofile.SignonTick, stBytes); err != nil {
			t.Fatal(err)
		}
	}

	if _, err := w.Write(demofile.SyncTick, demofile.SignonTick, nil); err != nil {
		t.Fatal(err)
	}

	var enc entity.Encoder
	var lastTick uint32
	for _, fr := range frames {
		lastTick = fr.tick
		data := enc.Encode(fr.ops, fx.schema.ClassIDBits)
		pe := &protocol.CSVCMsg_PacketEntities{
			MaxEntries:     ptr(int32(4096)),
			UpdatedEntries: ptr(int32(len(fr.ops))),
			LegacyIsDelta:  ptr(fr.isDelta),
			EntityData:     data,
		}
		if fr.withSerializedSizes {
			pe.SerializedEntities = entity.SerializedSizes(enc.Sizes)
		}
		peBytes, err := pe.MarshalVT()
		if err != nil {
			t.Fatal(err)
		}
		var pw demofile.PacketWriter
		pw.Add(index.MsgPacketEntities, peBytes)
		var recBytes []byte
		if fr.kind == demofile.FullPacket {
			recBytes, err = (&protocol.CDemoFullPacket{Packet: &protocol.CDemoPacket{Data: pw.Bytes()}}).MarshalVT()
		} else {
			recBytes, err = (&protocol.CDemoPacket{Data: pw.Bytes()}).MarshalVT()
		}
		if err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(fr.kind, fr.tick, recBytes); err != nil {
			t.Fatal(err)
		}
	}

	if _, err := w.Write(demofile.Stop, lastTick, nil); err != nil {
		t.Fatal(err)
	}
	var hdr demofile.Header
	sgOff, err := w.Write(demofile.SpawnGroups, lastTick, nil)
	if err != nil {
		t.Fatal(err)
	}
	hdr.SpawnGroupsOffset = uint32(sgOff)
	fiBytes, err := (&protocol.CDemoFileInfo{PlaybackTicks: ptr(int32(lastTick)), PlaybackTime: ptr(float32(lastTick) / 64.0)}).MarshalVT()
	if err != nil {
		t.Fatal(err)
	}
	fiOff, err := w.Write(demofile.FileInfo, lastTick, fiBytes)
	if err != nil {
		t.Fatal(err)
	}
	hdr.FileInfoOffset = uint32(fiOff)
	if err := w.Close(hdr); err != nil {
		t.Fatal(err)
	}
}

func assertOpUint(t *testing.T, op entity.Op, fieldName string, want uint64) {
	t.Helper()
	ref := resolveClassField(op.Class, fieldName)
	if !ref.ok {
		t.Fatalf("field %s missing on %s", fieldName, op.Class.Name)
	}
	v, ok := lookupOpValue(op.Changes, nil, ref)
	if !ok {
		t.Fatalf("Ent[%d] missing field %s", op.Index, fieldName)
	}
	got, ok := decodeUint(ref.leaf.Field, v)
	if !ok || got != want {
		t.Fatalf("Ent[%d].%s = (0x%x, %v), want 0x%x", op.Index, fieldName, got, ok, want)
	}
}

func assertOpInt(t *testing.T, op entity.Op, fieldName string, want int64) {
	t.Helper()
	ref := resolveClassField(op.Class, fieldName)
	if !ref.ok {
		t.Fatalf("field %s missing on %s", fieldName, op.Class.Name)
	}
	v, ok := lookupOpValue(op.Changes, nil, ref)
	if !ok {
		t.Fatalf("Ent[%d] missing field %s", op.Index, fieldName)
	}
	got, ok := decodeInt(ref.leaf.Field, v)
	if !ok || got != want {
		t.Fatalf("Ent[%d].%s = (%d, %v), want %d", op.Index, fieldName, got, ok, want)
	}
}

func assertOpString(t *testing.T, op entity.Op, fieldName string, want string) {
	t.Helper()
	ref := resolveClassField(op.Class, fieldName)
	if !ref.ok {
		t.Fatalf("field %s missing on %s", fieldName, op.Class.Name)
	}
	v, ok := lookupOpValue(op.Changes, nil, ref)
	if !ok {
		t.Fatalf("Ent[%d] missing field %s", op.Index, fieldName)
	}
	got, err := v.Reader().ReadStringMax(256)
	if err != nil || got != want {
		t.Fatalf("Ent[%d].%s = (%q, %v), want %q", op.Index, fieldName, got, err, want)
	}
}

func ptr[T any](v T) *T { return &v }

func itoa(n int) string {
	var buf [20]byte
	i := len(buf)
	if n == 0 {
		return "0"
	}
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	return string(buf[i:])
}

var _ = bitio.ZigZag32
