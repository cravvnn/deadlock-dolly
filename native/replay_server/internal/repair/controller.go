// Package repair fixes narrow, structurally verified Source 2 replay defects
// without altering the original recording.
package repair

import (
	"cmp"
	"errors"
	"fmt"
	"io"
	"math"
	"os"
	"slices"
	"strconv"
	"strings"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/bitio"
	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/tables"
)

const (
	// maxControllerSlot bounds the Source 2 player controller entity slot range (1..64).
	maxControllerSlot int32 = 64
	// entityIndexMask extracts the 14-bit entity index from a Source 2 wire EHANDLE.
	entityIndexMask uint64 = 0x3FFF
	// entitySerialShift shifts a Source 2 wire EHANDLE down to its 17-bit serial.
	entitySerialShift uint = 14
	// entitySerialMask masks the 17-bit entity serial inside a wire EHANDLE.
	entitySerialMask uint64 = (1 << entity.SerialBits) - 1
	// invalidWireHandle32 is the 32-bit sentinel for an unset EHANDLE.
	invalidWireHandle32 uint64 = 0xFFFFFFFF
	// invalidWireHandle24 is the 24-bit baseline sentinel for an unset EHANDLE.
	invalidWireHandle24 uint64 = 0xFFFFFF
	// flagClient sets FL_CLIENT only, clearing FL_FAKECLIENT from SourceTV templates.
	flagClient uint64 = 0x80
	// defaultTeamNum is the fallback team number when the pawn carries none.
	defaultTeamNum uint32 = 2
	// defaultHealth is the fallback health/max-health when the pawn carries none.
	defaultHealth int32 = 550
	// defaultLevel is the initial hero level assigned to a synthesized controller.
	defaultLevel int64 = 1
	// defaultPlayerName is the fallback player name when userinfo is absent.
	defaultPlayerName = "Player"
)

// ErrNotApplicable is returned when the replay does not exhibit the
// missing-player-controller pattern.
var ErrNotApplicable = errors.New("repair: replay has no missing player controllers")

// ControllerSpec describes one synthesized CCitadelPlayerController entity
// extracted from an orphaned CCitadelPlayerPawn and the userinfo string table.
type ControllerSpec struct {
	// Index is the controller entity index (1..64) from the pawn's m_hController handle.
	Index int32 `json:"index"`
	// Serial is the 17-bit serial number from the pawn's m_hController handle.
	Serial uint32 `json:"serial"`
	// PawnIndex is the entity index of the referencing CCitadelPlayerPawn.
	PawnIndex int32 `json:"pawn_index"`
	// PawnSerial is the 17-bit serial of the referencing CCitadelPlayerPawn.
	PawnSerial uint32 `json:"pawn_serial"`
	// PlayerName is the display name from userinfo, falling back to "Player".
	PlayerName string `json:"player_name"`
	// SteamID is the 64-bit SteamID from userinfo, or 0 when absent.
	SteamID uint64 `json:"steam_id"`
	// HeroID is the hero ID extracted from the referencing pawn, or 0 when absent.
	HeroID uint32 `json:"hero_id"`
	// TeamNum is the team number extracted from the referencing pawn, defaulting to 2.
	TeamNum uint32 `json:"team_num"`
	// Health is the health extracted from the referencing pawn, defaulting to 550.
	Health int32 `json:"health"`
	// MaxHealth is the max health extracted from the referencing pawn, defaulting to 550.
	MaxHealth int32 `json:"max_health"`
}

// Report summarizes the outcome of RepairMissingControllers.
type Report struct {
	// Controllers lists every synthesized controller in ascending entity index order.
	Controllers []ControllerSpec `json:"controllers"`
	// PatchedPackets counts DEM_Packet non-delta PacketEntities messages patched.
	PatchedPackets int `json:"patched_packets"`
	// PatchedFullPackets counts DEM_FullPacket non-delta PacketEntities messages patched.
	PatchedFullPackets int `json:"patched_fullpackets"`
}

// userInfo caches the best known identity fields for one player slot.
type userInfo struct {
	// name is the player's non-empty display name from CMsgPlayerInfo.
	name string
	// steamID is the player's 64-bit SteamID or XUID from CMsgPlayerInfo.
	steamID uint64
}

// fieldRef pairs a resolved field path with its leaf schema metadata.
type fieldRef struct {
	// path is the resolved serializer field path.
	path s2.Path
	// leaf holds the resolved field, decoder, and structural role.
	leaf s2.Leaf
	// ok reports whether the field exists on the target class.
	ok bool
}

// pawnFieldSet holds the resolved CCitadelPlayerPawn paths inspected during detection.
type pawnFieldSet struct {
	// controller is the pawn's m_hController handle field.
	controller fieldRef
	// teamNum is the pawn's m_iTeamNum field.
	teamNum fieldRef
	// health is the pawn's m_iHealth field.
	health fieldRef
	// maxHealth is the pawn's m_iMaxHealth field.
	maxHealth fieldRef
	// heroIDs lists candidate hero ID fields in preference order.
	heroIDs []fieldRef
}

// scanOutcome carries the schema and detected missing controllers from the read-only pass.
type scanOutcome struct {
	// schema is the parsed Source 2 flattened serializer schema.
	schema *s2.Schema
	// ctrlCls is the CCitadelPlayerController class definition.
	ctrlCls *s2.Class
	// baselines holds the signon baselines needed to build an empty parse state.
	baselines *index.Baselines
	// specs lists every detected missing controller in ascending entity index order.
	specs []ControllerSpec
}

// RepairMissingControllers scans inPath for CCitadelPlayerPawn entities whose
// m_hController points to a player controller slot absent from non-delta
// PacketEntities, and writes a repaired copy to outPath with the missing
// CCitadelPlayerController entities synthesized into every non-delta
// PacketEntities frame. It returns ErrNotApplicable without leaving outPath
// behind when the demo does not exhibit the pattern.
func RepairMissingControllers(inPath, outPath string) (Report, error) {
	// Validate paths before opening or creating any files.
	if inPath == "" || outPath == "" {
		return Report{}, errors.New("repair: input and output paths are required")
	}
	if inInfo, err := os.Stat(inPath); err == nil {
		if outInfo, err := os.Stat(outPath); err == nil && os.SameFile(inInfo, outInfo) {
			return Report{}, errors.New("repair: output path must differ from input path")
		}
	}

	// Run the read-only detection pass first so inapplicable demos never touch outPath.
	scan, err := detectMissingControllers(inPath)
	if err != nil {
		return Report{}, err
	}
	if len(scan.specs) == 0 {
		return Report{}, ErrNotApplicable
	}

	// Open the input recording and create the output demo with cleanup on failure.
	r, err := demofile.Open(inPath)
	if err != nil {
		return Report{}, err
	}
	defer r.Close()

	w, err := demofile.Create(outPath)
	if err != nil {
		return Report{}, err
	}
	committed := false
	defer func() {
		if w != nil {
			_ = w.Close(demofile.Header{})
		}
		if !committed {
			_ = os.Remove(outPath)
		}
	}()

	// Stream every record, patching non-delta PacketEntities in Packet and FullPacket records.
	st := entity.NewState(scan.schema, scan.baselines)
	var dec entity.Decoder
	var enc entity.Encoder
	var hdr demofile.Header
	rep := Report{Controllers: scan.specs}

	for {
		rec, err := r.Next()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			return Report{}, err
		}

		payload := rec.Payload
		switch rec.Kind {
		case demofile.Packet:
			var dp protocol.CDemoPacket
			if err := dp.UnmarshalVT(payload); err != nil {
				return Report{}, fmt.Errorf("repair: unmarshal CDemoPacket at tick %d: %w", rec.Tick, err)
			}
			if len(dp.GetData()) > 0 {
				newNet, patched, err := patchPacketData(dp.GetData(), scan.schema, st, &dec, &enc, scan.ctrlCls, scan.specs)
				if err != nil {
					return Report{}, err
				}
				if patched > 0 {
					dp.Data = newNet
					payload, err = dp.MarshalVT()
					if err != nil {
						return Report{}, err
					}
					rep.PatchedPackets += patched
				}
			}
		case demofile.FullPacket:
			var fp protocol.CDemoFullPacket
			if err := fp.UnmarshalVT(payload); err != nil {
				return Report{}, fmt.Errorf("repair: unmarshal CDemoFullPacket at tick %d: %w", rec.Tick, err)
			}
			if fp.Packet != nil && len(fp.Packet.GetData()) > 0 {
				newNet, patched, err := patchPacketData(fp.Packet.GetData(), scan.schema, st, &dec, &enc, scan.ctrlCls, scan.specs)
				if err != nil {
					return Report{}, err
				}
				if patched > 0 {
					fp.Packet.Data = newNet
					payload, err = fp.MarshalVT()
					if err != nil {
						return Report{}, err
					}
					rep.PatchedFullPackets += patched
				}
			}
		}

		off, err := w.Write(rec.Kind, rec.Tick, payload)
		if err != nil {
			return Report{}, err
		}
		if rec.Kind == demofile.FileInfo || rec.Kind == demofile.SpawnGroups {
			if off > math.MaxUint32 {
				return Report{}, errors.New("repair: output demo exceeds 4 GiB offset limit")
			}
			if rec.Kind == demofile.FileInfo {
				hdr.FileInfoOffset = uint32(off)
			} else {
				hdr.SpawnGroupsOffset = uint32(off)
			}
		}
	}

	// Refuse to publish an unpatched copy when no non-delta PacketEntities needed repair.
	if rep.PatchedPackets+rep.PatchedFullPackets == 0 {
		return Report{}, ErrNotApplicable
	}

	// Flush the final PBDEMS2 header offsets and close the output file.
	writer := w
	w = nil
	if err := writer.Close(hdr); err != nil {
		return Report{}, err
	}
	committed = true
	return rep, nil
}

// detectMissingControllers performs a read-only pass over inPath to identify
// missing CCitadelPlayerController slots and extract their pawn and userinfo data.
func detectMissingControllers(inPath string) (*scanOutcome, error) {
	// Open the demo and read its signon schema and initial string tables.
	r, err := demofile.Open(inPath)
	if err != nil {
		return nil, err
	}
	defer r.Close()

	sg, err := index.ReadSignon(r)
	if err != nil {
		if errors.Is(err, io.EOF) {
			return nil, ErrNotApplicable
		}
		return nil, err
	}

	// Verify the Deadlock controller and pawn classes exist in this schema.
	schema := sg.Schema
	ctrlCls := schema.ClassesByNam["CCitadelPlayerController"]
	pawnCls := schema.ClassesByNam["CCitadelPlayerPawn"]
	if ctrlCls == nil || ctrlCls.Serializer == nil || pawnCls == nil || pawnCls.Serializer == nil {
		return nil, ErrNotApplicable
	}
	pawnFields := resolvePawnFields(pawnCls)
	if !pawnFields.controller.ok {
		return nil, ErrNotApplicable
	}

	// Prepare string table tracking and non-delta PacketEntities decoding state.
	ts := tables.Restore(sg.Tables)
	baselines := &index.Baselines{Schema: schema, Tables: ts}
	emptyState := entity.NewState(schema, baselines)
	userInfos := map[int32]userInfo{}
	captureUserInfo(ts, userInfos)

	detected := map[int32]*ControllerSpec{}
	var dec entity.Decoder
	var msgScratch []byte
	var pe protocol.CSVCMsg_PacketEntities
	var rawBuf, decBuf []byte
	var rec demofile.Record
	nonDeltaCount := 0
	sawPawnInNonDelta := false

	// Inspect string table updates and every non-delta PacketEntities message in the stream.
	inspectNet := func(data []byte) error {
		return demofile.ForEachMessage(data, isScanMessage, &msgScratch, func(kind int32, payload []byte) error {
			switch kind {
			case index.MsgCreateStringTable:
				var ct protocol.CSVCMsg_CreateStringTable
				if err := ct.UnmarshalVT(payload); err != nil {
					return err
				}
				if _, err := ts.ApplyCreate(&ct); err != nil {
					return err
				}
				if ct.GetName() == "userinfo" {
					captureUserInfo(ts, userInfos)
				}
			case index.MsgUpdateStringTable:
				var ut protocol.CSVCMsg_UpdateStringTable
				if err := ut.UnmarshalVT(payload); err != nil {
					return err
				}
				if _, _, err := ts.ApplyUpdate(&ut); err != nil {
					return err
				}
				if ui := ts.ByName("userinfo"); ui != nil && ui.ID == ut.GetTableId() {
					captureUserInfo(ts, userInfos)
				}
			case index.MsgPacketEntities:
				pe.Reset()
				if err := pe.UnmarshalVT(payload); err != nil {
					return err
				}
				if pe.GetLegacyIsDelta() || len(pe.GetEntityData()) == 0 {
					return nil
				}
				nonDeltaCount++
				ops, err := dec.Parse(emptyState, pe.GetEntityData(), int(pe.GetUpdatedEntries()))
				if err != nil {
					return err
				}
				pawnBase, err := baselines.Baseline(pawnCls.ID)
				if err != nil {
					return err
				}
				if collectMissingFromOps(ops, pawnCls, pawnBase, &pawnFields, detected) {
					sawPawnInNonDelta = true
				}
			}
			return nil
		})
	}

	for {
		err := r.NextReuse(&rec, &rawBuf, &decBuf)
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			return nil, err
		}

		switch rec.Kind {
		case demofile.StringTables:
			var st protocol.CDemoStringTables
			if err := st.UnmarshalVT(rec.Payload); err != nil {
				return nil, fmt.Errorf("repair: unmarshal CDemoStringTables at tick %d: %w", rec.Tick, err)
			}
			ts.ApplyDemo(&st)
			captureUserInfo(ts, userInfos)
		case demofile.Packet, demofile.SignonPacket:
			data, err := demofile.PacketData(rec.Payload)
			if err != nil {
				return nil, err
			}
			if len(data) > 0 {
				if err := inspectNet(data); err != nil {
					return nil, err
				}
			}
		case demofile.FullPacket:
			var fp protocol.CDemoFullPacket
			if err := fp.UnmarshalVT(rec.Payload); err != nil {
				return nil, fmt.Errorf("repair: unmarshal CDemoFullPacket at tick %d: %w", rec.Tick, err)
			}
			if st := fp.GetStringTable(); st != nil {
				ts.ApplyDemo(st)
				captureUserInfo(ts, userInfos)
			}
			if pk := fp.GetPacket(); pk != nil && len(pk.GetData()) > 0 {
				if err := inspectNet(pk.GetData()); err != nil {
					return nil, err
				}
			}
		}
	}

	// Fall back to delta playback when non-delta snapshots contained no pawns yet.
	if len(detected) == 0 && !sawPawnInNonDelta && nonDeltaCount > 0 {
		if err := detectMissingFromDeltas(inPath, sg, pawnCls, &pawnFields, detected, userInfos); err != nil {
			return nil, err
		}
	}

	// Finalize sorted ControllerSpecs with defaults and userinfo metadata.
	specs := finalizeSpecs(detected, userInfos)
	return &scanOutcome{
		schema:    schema,
		ctrlCls:   ctrlCls,
		baselines: &index.Baselines{Schema: schema, Tables: tables.Restore(sg.Tables)},
		specs:     specs,
	}, nil
}

// detectMissingFromDeltas replays delta packets for demos whose pawns only
// appear outside non-delta snapshots.
func detectMissingFromDeltas(
	inPath string,
	sg *index.Signon,
	pawnCls *s2.Class,
	pawnFields *pawnFieldSet,
	detected map[int32]*ControllerSpec,
	userInfos map[int32]userInfo,
) error {
	// Re-open the demo and advance past signon to the first gameplay record.
	r, err := demofile.Open(inPath)
	if err != nil {
		return err
	}
	defer r.Close()
	if _, err := index.ReadSignon(r); err != nil {
		return err
	}

	// Configure the delta Player to track touched entities and every created controller slot.
	pl := index.NewPlayer(sg)
	everPresent := map[int32]bool{}
	var touched []int32
	pl.Touched = func(idx int32) {
		touched = append(touched, idx)
	}
	pl.OnEntities = func(_ *demofile.Record, e *index.Entities) error {
		for i := range e.Ops {
			op := &e.Ops[i]
			if op.Cmd == entity.CmdCreate && op.Index > 0 && op.Index <= maxControllerSlot {
				everPresent[op.Index] = true
			}
		}
		return nil
	}

	// Replay every record, inspecting touched pawns for dangling controller handles.
	for {
		// Read and apply the next demo record into Player state.
		rec, err := r.Next()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			return err
		}
		touched = touched[:0]
		if err := pl.Apply(&rec); err != nil {
			return err
		}

		// Record any active CCitadelPlayerPawn whose controller slot is still absent.
		for _, idx := range touched {
			ent := pl.State.Ents[idx]
			if ent == nil || !ent.Active || ent.Class != pawnCls {
				continue
			}
			ctrlIdx, ctrlSerial, ok := readControllerHandle(ent.Fields, pawnFields.controller)
			if !ok || pl.State.Ents[ctrlIdx] != nil {
				continue
			}
			recordPawnSpec(detected, ctrlIdx, ctrlSerial, ent.Index, ent.Serial, pawnFields, func(ref fieldRef) (s2.Value, bool) {
				if !ref.ok || ent.Fields == nil {
					return s2.Value{}, false
				}
				return ent.Fields.Get(ref.path)
			})
		}
	}

	// Capture userinfo metadata accumulated across the replayed string tables.
	captureUserInfo(pl.Tables, userInfos)

	// Drop any slot whose controller was actually created during the demo.
	for idx := range detected {
		if everPresent[idx] {
			delete(detected, idx)
		}
	}
	return nil
}

// isScanMessage selects the packet messages required during the read-only scan pass.
func isScanMessage(kind int32) bool {
	return kind == index.MsgPacketEntities ||
		kind == index.MsgCreateStringTable ||
		kind == index.MsgUpdateStringTable
}

// collectMissingFromOps inspects one non-delta PacketEntities op slice for
// CCitadelPlayerPawn entities referencing an absent player controller slot.
func collectMissingFromOps(
	ops []entity.Op,
	pawnCls *s2.Class,
	pawnBase *entity.Fields,
	pawnFields *pawnFieldSet,
	detected map[int32]*ControllerSpec,
) bool {
	// Index the entity slots present in this non-delta snapshot.
	present := make(map[int32]bool, len(ops))
	for i := range ops {
		present[ops[i].Index] = true
	}

	// Check every CCitadelPlayerPawn op for a dangling controller handle.
	sawPawn := false
	for i := range ops {
		op := &ops[i]
		if op.Class != pawnCls {
			continue
		}
		sawPawn = true
		getVal := func(ref fieldRef) (s2.Value, bool) {
			return lookupOpValue(op.Changes, pawnBase, ref)
		}
		hVal, ok := getVal(pawnFields.controller)
		if !ok {
			continue
		}
		h, ok := decodeUint(pawnFields.controller.leaf.Field, hVal)
		if !ok {
			continue
		}
		ctrlIdx, ctrlSerial, valid := parseControllerHandle(h)
		if !valid || present[ctrlIdx] {
			continue
		}
		recordPawnSpec(detected, ctrlIdx, ctrlSerial, op.Index, op.Serial, pawnFields, getVal)
	}
	return sawPawn
}

// recordPawnSpec creates or refines a ControllerSpec from one referencing pawn.
func recordPawnSpec(
	detected map[int32]*ControllerSpec,
	ctrlIdx int32,
	ctrlSerial uint32,
	pawnIdx int32,
	pawnSerial uint32,
	pawnFields *pawnFieldSet,
	getVal func(fieldRef) (s2.Value, bool),
) {
	// Extract team, hero ID, and health values from the pawn.
	var teamNum uint32
	if v, ok := getVal(pawnFields.teamNum); ok {
		if u, ok := decodeUint(pawnFields.teamNum.leaf.Field, v); ok {
			teamNum = uint32(u)
		}
	}
	var heroID uint32
	for _, ref := range pawnFields.heroIDs {
		if v, ok := getVal(ref); ok {
			if u, ok := decodeUint(ref.leaf.Field, v); ok && u > 0 {
				heroID = uint32(u)
				break
			}
		}
	}
	var health int32
	if v, ok := getVal(pawnFields.health); ok {
		if s, ok := decodeInt(pawnFields.health.leaf.Field, v); ok && s > 0 {
			health = int32(s)
		}
	}
	var maxHealth int32
	if v, ok := getVal(pawnFields.maxHealth); ok {
		if s, ok := decodeInt(pawnFields.maxHealth.leaf.Field, v); ok && s > 0 {
			maxHealth = int32(s)
		}
	}

	// Merge into an existing spec or insert a newly discovered missing controller.
	spec, exists := detected[ctrlIdx]
	if !exists {
		detected[ctrlIdx] = &ControllerSpec{
			Index:      ctrlIdx,
			Serial:     ctrlSerial,
			PawnIndex:  pawnIdx,
			PawnSerial: pawnSerial,
			HeroID:     heroID,
			TeamNum:    teamNum,
			Health:     health,
			MaxHealth:  maxHealth,
		}
		return
	}
	if spec.TeamNum == 0 && teamNum > 0 {
		spec.TeamNum = teamNum
	}
	if spec.HeroID == 0 && heroID > 0 {
		spec.HeroID = heroID
	}
	if spec.MaxHealth == 0 && maxHealth > 0 {
		spec.MaxHealth = maxHealth
	}
	if spec.Health == 0 && health > 0 {
		spec.Health = health
	}
}

// finalizeSpecs applies userinfo metadata and safe defaults, sorted by controller index.
func finalizeSpecs(detected map[int32]*ControllerSpec, userInfos map[int32]userInfo) []ControllerSpec {
	specs := make([]ControllerSpec, 0, len(detected))
	for _, spec := range detected {
		final := *spec
		if final.TeamNum == 0 {
			final.TeamNum = defaultTeamNum
		}
		if final.MaxHealth <= 0 {
			final.MaxHealth = defaultHealth
		}
		if final.Health <= 0 {
			final.Health = final.MaxHealth
		}
		final.PlayerName = defaultPlayerName
		if ui, ok := userInfos[final.Index]; ok {
			if ui.name != "" {
				final.PlayerName = ui.name
			}
			final.SteamID = ui.steamID
		}
		specs = append(specs, final)
	}
	slices.SortFunc(specs, func(a, b ControllerSpec) int {
		return cmp.Compare(a.Index, b.Index)
	})
	return specs
}

// captureUserInfo parses CMsgPlayerInfo records from the userinfo string table.
func captureUserInfo(ts *tables.Tables, out map[int32]userInfo) {
	ut := ts.ByName("userinfo")
	if ut == nil {
		return
	}
	for slot, entry := range ut.Entries {
		if entry == nil || len(entry.Value) == 0 {
			continue
		}
		slotIndex := slot
		if entry.Key != "" {
			if parsed, err := strconv.Atoi(entry.Key); err == nil && parsed >= 0 {
				slotIndex = parsed
			}
		}
		ctrlIdx := int32(slotIndex + 1)
		if ctrlIdx <= 0 || ctrlIdx > maxControllerSlot {
			continue
		}
		var pi protocol.CMsgPlayerInfo
		if err := pi.UnmarshalVT(entry.Value); err != nil {
			continue
		}
		name := strings.TrimRight(pi.GetName(), "\x00")
		steamID := pi.GetSteamid()
		if steamID == 0 {
			steamID = pi.GetXuid()
		}
		if name == "" && steamID == 0 {
			continue
		}
		cur := out[ctrlIdx]
		if name != "" {
			cur.name = name
		}
		if steamID != 0 {
			cur.steamID = steamID
		}
		out[ctrlIdx] = cur
	}
}

// patchPacketData re-encodes every non-delta PacketEntities message in rawNet
// that lacks any of the target controllers, returning the updated packet bytes
// and the number of patched PacketEntities messages.
func patchPacketData(
	rawNet []byte,
	schema *s2.Schema,
	st *entity.State,
	dec *entity.Decoder,
	enc *entity.Encoder,
	ctrlCls *s2.Class,
	specs []ControllerSpec,
) ([]byte, int, error) {
	// Parse all network messages in this packet.
	msgs, err := demofile.Messages(rawNet, nil)
	if err != nil {
		return nil, 0, err
	}

	// Patch non-delta PacketEntities messages that omit any target controller.
	patched := 0
	var pw demofile.PacketWriter
	for _, m := range msgs {
		if m.Kind == index.MsgPacketEntities {
			pe := &protocol.CSVCMsg_PacketEntities{}
			if err := pe.UnmarshalVT(m.Data); err != nil {
				return nil, 0, err
			}
			if !pe.GetLegacyIsDelta() && len(pe.GetEntityData()) > 0 {
				ops, err := dec.Parse(st, pe.GetEntityData(), int(pe.GetUpdatedEntries()))
				if err != nil {
					return nil, 0, err
				}
				present := make(map[int32]bool, len(ops))
				var tmpl *entity.Op
				for i := range ops {
					present[ops[i].Index] = true
					if tmpl == nil && ops[i].Cmd == entity.CmdCreate && ops[i].Class == ctrlCls {
						tmpl = &ops[i]
					}
				}
				var toInsert []entity.Op
				for _, spec := range specs {
					if present[spec.Index] {
						continue
					}
					toInsert = append(toInsert, buildSyntheticControllerOp(ctrlCls, tmpl, spec))
				}
				if len(toInsert) > 0 {
					merged := mergeOpsByIndex(ops, toInsert)
					encData := enc.Encode(merged, schema.ClassIDBits)
					updated := int32(len(merged))
					pe.UpdatedEntries = &updated
					pe.EntityData = encData
					if len(pe.GetSerializedEntities()) > 0 {
						pe.SerializedEntities = entity.SerializedSizes(enc.Sizes)
					}
					newMsg, err := pe.MarshalVT()
					if err != nil {
						return nil, 0, err
					}
					pw.Add(m.Kind, newMsg)
					patched++
					continue
				}
			}
		}
		pw.Add(m.Kind, m.Data)
	}
	if patched == 0 {
		return rawNet, 0, nil
	}
	return pw.Bytes(), patched, nil
}

// mergeOpsByIndex merges two ascending-Index op slices into a single sorted slice.
func mergeOpsByIndex(existing, inserted []entity.Op) []entity.Op {
	merged := make([]entity.Op, 0, len(existing)+len(inserted))
	ei, ii := 0, 0
	for ei < len(existing) && ii < len(inserted) {
		if inserted[ii].Index < existing[ei].Index {
			merged = append(merged, inserted[ii])
			ii++
		} else {
			merged = append(merged, existing[ei])
			ei++
		}
	}
	merged = append(merged, existing[ei:]...)
	merged = append(merged, inserted[ii:]...)
	return merged
}

// buildSyntheticControllerOp constructs a CmdCreate op for one missing
// CCitadelPlayerController, cloning baseline changes from templateOp when present.
func buildSyntheticControllerOp(ctrlCls *s2.Class, templateOp *entity.Op, spec ControllerSpec) entity.Op {
	// Seed from an existing CCitadelPlayerController op when available.
	byPath := make(map[s2.Path]entity.Change, 24)
	if templateOp != nil {
		for _, ch := range templateOp.Changes {
			byPath[ch.Path] = ch
		}
	}

	// Override all player-specific identity, handle, team, hero, and health fields.
	setField := func(val any, candidates ...string) {
		ref := resolveClassField(ctrlCls, candidates...)
		if !ref.ok || ref.leaf.Field == nil || ref.leaf.Dec == nil {
			return
		}
		encoded, ok := encodeValue(ref.leaf.Dec, val)
		if !ok {
			return
		}
		byPath[ref.path] = entity.Change{
			Path:  ref.path,
			Value: encoded,
			Leaf:  ref.leaf.Field,
			Role:  ref.leaf.Role,
		}
	}

	pawnHandle := encodeWireHandle(spec.PawnIndex, spec.PawnSerial)
	setField(flagClient, "m_fFlags")
	setField(uint64(spec.TeamNum), "m_iTeamNum")
	setField(pawnHandle, "m_hPawn")
	setField(pawnHandle, "m_hHeroPawn")
	setField(spec.PlayerName, "m_iszPlayerName")
	setField(spec.SteamID, "m_steamID")
	setField(uint64(0), "m_iConnected")
	setField(uint64(spec.Index), "m_unLobbyPlayerSlot")
	setField(uint64(spec.HeroID), "m_PlayerDataGlobal.m_nHeroID", "m_nHeroID")
	setField(uint64(spec.HeroID), "m_PlayerDataGlobal.m_nPreGameHeroID", "m_nPreGameHeroID")
	setField(true, "m_PlayerDataGlobal.m_bAlive", "m_bAlive")
	setField(int64(spec.Health), "m_PlayerDataGlobal.m_iHealth", "m_iHealth")
	setField(int64(spec.MaxHealth), "m_PlayerDataGlobal.m_iHealthMax", "m_iHealthMax")
	setField(defaultLevel, "m_PlayerDataGlobal.m_iLevel", "m_iLevel")

	// Emit field changes in strict ascending Path order for s2.WritePaths.
	changes := make([]entity.Change, 0, len(byPath))
	for _, ch := range byPath {
		changes = append(changes, ch)
	}
	slices.SortFunc(changes, func(a, b entity.Change) int {
		if a.Path.Less(b.Path) {
			return -1
		}
		if b.Path.Less(a.Path) {
			return 1
		}
		return 0
	})

	return entity.Op{
		Index:   spec.Index,
		Cmd:     entity.CmdCreate,
		Class:   ctrlCls,
		Serial:  spec.Serial,
		Extra:   0,
		Changes: changes,
	}
}

// resolvePawnFields locates the CCitadelPlayerPawn fields needed to extract missing controllers.
func resolvePawnFields(pawnCls *s2.Class) pawnFieldSet {
	set := pawnFieldSet{
		controller: resolveClassField(pawnCls, "m_hController"),
		teamNum:    resolveClassField(pawnCls, "m_iTeamNum"),
		health:     resolveClassField(pawnCls, "m_iHealth"),
		maxHealth:  resolveClassField(pawnCls, "m_iMaxHealth"),
	}
	for _, name := range []string{
		"m_CCitadelHeroComponent.m_spawnedHero.m_nHeroID",
		"m_CCitadelHeroComponent.m_loadingHero.m_nHeroID",
		"m_nHeroID",
	} {
		if ref := resolveExactField(pawnCls, name); ref.ok {
			set.heroIDs = append(set.heroIDs, ref)
		}
	}
	return set
}

// resolveExactField looks up a single SendNode-qualified path via Class.PathOf.
func resolveExactField(cls *s2.Class, name string) fieldRef {
	if cls == nil || cls.Serializer == nil {
		return fieldRef{}
	}
	p, ok := cls.PathOf(name)
	if !ok {
		return fieldRef{}
	}
	leaf, ok := cls.Serializer.Resolve(p)
	if !ok || leaf.Field == nil || leaf.Dec == nil {
		return fieldRef{}
	}
	return fieldRef{path: p, leaf: leaf, ok: true}
}

// resolveClassField resolves the first matching field candidate on cls, falling
// back to a leaf-name walk on the root serializer when SendNode nesting differs.
func resolveClassField(cls *s2.Class, candidates ...string) fieldRef {
	if cls == nil || cls.Serializer == nil {
		return fieldRef{}
	}
	for _, name := range candidates {
		if ref := resolveExactField(cls, name); ref.ok {
			return ref
		}
	}
	for _, name := range candidates {
		leafName := name
		if dot := strings.LastIndexByte(name, '.'); dot >= 0 {
			leafName = name[dot+1:]
		}
		for i, f := range cls.Serializer.Fields {
			if f == nil || f.Name != leafName {
				continue
			}
			var p s2.Path
			p.P[0] = uint16(i)
			p.N = 1
			if leaf, ok := cls.Serializer.Resolve(p); ok && leaf.Field != nil && leaf.Dec != nil {
				return fieldRef{path: p, leaf: leaf, ok: true}
			}
		}
	}
	return fieldRef{}
}

// lookupOpValue returns the value for ref from an op's explicit changes,
// falling back to the class baseline when the op did not override the field.
func lookupOpValue(changes []entity.Change, base *entity.Fields, ref fieldRef) (s2.Value, bool) {
	if !ref.ok {
		return s2.Value{}, false
	}
	for i := range changes {
		if changes[i].Path == ref.path {
			return changes[i].Value, true
		}
	}
	if base != nil {
		return base.Get(ref.path)
	}
	return s2.Value{}, false
}

// readControllerHandle decodes and validates a pawn's m_hController from Fields.
func readControllerHandle(fields *entity.Fields, ref fieldRef) (int32, uint32, bool) {
	if !ref.ok || fields == nil {
		return 0, 0, false
	}
	v, ok := fields.Get(ref.path)
	if !ok {
		return 0, 0, false
	}
	h, ok := decodeUint(ref.leaf.Field, v)
	if !ok {
		return 0, 0, false
	}
	return parseControllerHandle(h)
}

// parseControllerHandle validates a Source 2 wire EHANDLE and extracts its
// player controller slot (1..64) and 17-bit serial number.
func parseControllerHandle(handle uint64) (int32, uint32, bool) {
	if handle == 0 || handle == invalidWireHandle32 || handle == invalidWireHandle24 {
		return 0, 0, false
	}
	idx := int32(handle & entityIndexMask)
	if idx <= 0 || idx > maxControllerSlot {
		return 0, 0, false
	}
	serial := uint32((handle >> entitySerialShift) & entitySerialMask)
	return idx, serial, true
}

// encodeWireHandle packs an entity index and 17-bit serial into a wire EHANDLE.
func encodeWireHandle(index int32, serial uint32) uint64 {
	return (uint64(serial&uint32(entitySerialMask)) << entitySerialShift) | (uint64(index) & entityIndexMask)
}

// decodeUint extracts an unsigned integer from a raw wire Value.
func decodeUint(f *s2.Field, v s2.Value) (uint64, bool) {
	if f == nil || f.Dec == nil || !v.IsSet() {
		return 0, false
	}
	switch f.Dec.Kind {
	case s2.DBool, s2.DFixed8, s2.DFixed64:
		return v.W, true
	case s2.DFixed8Signed:
		return uint64(int64(int8(v.W))), true
	case s2.DUvarint32, s2.DUvarint64:
		return v.Uvarint()
	case s2.DVarint32:
		u, ok := v.Uvarint()
		if !ok {
			return 0, false
		}
		return uint64(int64(bitio.UnZigZag32(uint32(u)))), true
	default:
		return 0, false
	}
}

// decodeInt extracts a signed integer from a raw wire Value.
func decodeInt(f *s2.Field, v s2.Value) (int64, bool) {
	if f == nil || f.Dec == nil || !v.IsSet() {
		return 0, false
	}
	switch f.Dec.Kind {
	case s2.DFixed8Signed:
		return int64(int8(v.W)), true
	case s2.DBool, s2.DFixed8, s2.DFixed64:
		return int64(v.W), true
	case s2.DUvarint32, s2.DUvarint64:
		u, ok := v.Uvarint()
		return int64(u), ok
	case s2.DVarint32:
		u, ok := v.Uvarint()
		if !ok {
			return 0, false
		}
		return int64(bitio.UnZigZag32(uint32(u))), true
	default:
		return 0, false
	}
}

// encodeValue packs val into raw wire bits using dec's wire encoding.
func encodeValue(dec *s2.Decoder, val any) (s2.Value, bool) {
	if dec == nil {
		return s2.Value{}, false
	}
	switch dec.Kind {
	case s2.DBool:
		b, ok := val.(bool)
		if !ok {
			return s2.Value{}, false
		}
		return s2.Encode(func(w *bitio.Writer) { w.WriteBool(b) }), true
	case s2.DFixed8:
		u, ok := toUint64(val)
		if !ok {
			return s2.Value{}, false
		}
		return s2.Encode(func(w *bitio.Writer) { w.WriteBits(uint32(u), 8) }), true
	case s2.DFixed8Signed:
		i, ok := toInt64(val)
		if !ok {
			return s2.Value{}, false
		}
		return s2.Encode(func(w *bitio.Writer) { w.WriteBits(uint32(uint8(int8(i))), 8) }), true
	case s2.DUvarint32:
		u, ok := toUint64(val)
		if !ok {
			return s2.Value{}, false
		}
		return s2.Encode(func(w *bitio.Writer) { w.WriteUvarint32(uint32(u)) }), true
	case s2.DVarint32:
		i, ok := toInt64(val)
		if !ok {
			return s2.Value{}, false
		}
		return s2.Encode(func(w *bitio.Writer) { w.WriteVarint32(int32(i)) }), true
	case s2.DUvarint64:
		u, ok := toUint64(val)
		if !ok {
			return s2.Value{}, false
		}
		return s2.Encode(func(w *bitio.Writer) { w.WriteUvarint64(u) }), true
	case s2.DFixed64:
		u, ok := toUint64(val)
		if !ok {
			return s2.Value{}, false
		}
		return s2.Encode(func(w *bitio.Writer) { w.WriteBits64(u, 64) }), true
	case s2.DString:
		s, ok := val.(string)
		if !ok {
			return s2.Value{}, false
		}
		return s2.Encode(func(w *bitio.Writer) { w.WriteString(s) }), true
	default:
		return s2.Value{}, false
	}
}

// toUint64 converts supported integer values to uint64 for wire encoding.
func toUint64(v any) (uint64, bool) {
	switch x := v.(type) {
	case uint64:
		return x, true
	case uint32:
		return uint64(x), true
	case int64:
		return uint64(x), true
	case int32:
		return uint64(x), true
	case int:
		return uint64(x), true
	default:
		return 0, false
	}
}

// toInt64 converts supported integer values to int64 for wire encoding.
func toInt64(v any) (int64, bool) {
	switch x := v.(type) {
	case int64:
		return x, true
	case int32:
		return int64(x), true
	case int:
		return int64(x), true
	case uint64:
		return int64(x), true
	case uint32:
		return int64(x), true
	default:
		return 0, false
	}
}
