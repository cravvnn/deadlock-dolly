// Package microdemo writes a short, self-contained demo file from an indexed replay: signon
// copied verbatim, a synthesized full frame at the start, every source tick re-encoded by
// this engine, optional keyframes, stripping, rebasing and a mid-stream jump. Deadlock plays
// it with playdemo, which is how the encoder is validated before any live streaming.
package microdemo

import (
	"errors"
	"fmt"
	"io"
	"math"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/bitio"
	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/particles"
	"dolly/replay_server/internal/rebase"
	"dolly/replay_server/internal/sounds"
	"dolly/replay_server/internal/tables"
)

// Jump moves playback to replay tick To once the output reaches At ticks.
type Jump struct {
	At uint32
	To uint32
	// Full sends the jump as a non-delta entity frame.
	Full bool
}

// Options describe one micro-demo.
type Options struct {
	Out   string
	Start uint32
	// Ticks is the output length.
	Ticks uint32
	// Strip drops the default strip classes and messages.
	Strip bool
	// Rebase offsets every emitted server tick.
	Rebase int32
	Jump   *Jump
	// KeyframeEvery writes a DEM_FullPacket every so many output ticks; 0 writes only the
	// opening one.
	KeyframeEvery uint32
	// OmitNonTransmitted drops non_transmitted_entities instead of copying or regenerating it.
	OmitNonTransmitted bool
	// DeclaredTicks, when greater than Ticks, overrides CDemoFileInfo's playback_ticks /
	// playback_frames / playback_time. Live stubs set a large ceiling so CDemoPlayer never
	// mistakes a long streamed session for EOF and triggers an internal rewind skip.
	DeclaredTicks uint32
}

// Report summarizes a written micro-demo.
type Report struct {
	Ticks, Packets, FullPackets int
	Bytes                       int64
	EntityOps                   int
	Stripped                    int
	JumpOps                     int
	JumpParticles               int
	ParticlesDropped            int
	// JumpSounds is the number of sound events the last jump stopped; SoundsDropped counts
	// stops and parameter updates dropped for sound events the client never started.
	JumpSounds    int
	SoundsDropped int
}

type writer struct {
	ix  *index.Index
	opt Options
	out recordWriter
	rt  *rebase.Table
	enc entity.Encoder
	dec entity.Decoder
	// state and tables follow the replay.
	state  *entity.State
	tables *tables.Tables
	// client holds the string tables as the client has them, built from every table message
	// written. After a jump it keeps entries the replay has not sent yet at the target, since
	// no message removes an entry, so creates are encoded against its baselines.
	client     *tables.Tables
	clientBase *index.Baselines
	parts      *particles.Client
	// sounds mirrors the sound events the client plays.
	sounds *sounds.Client
	// snapHeld tracks snap counters the client holds past the replay's values after a snapped
	// jump, so a following snap counts from them.
	snapHeld *entity.SnapHeld
	// dormant mirrors the client's non-transmitted set and the entities it keeps there.
	dormant dormantSet
	// gone holds the handles the client deleted recently, whose deferred destroys may still
	// be pending; seekServer is the server tick of the last jump (sought once there is one).
	gone       goneSet
	seekServer uint32
	sought     bool
	peek       entity.Decoder
	keep       func(*entity.Entity) bool
	// hide is the mask of classes the client must not see; clientHide is the mask the
	// client's current entities were sent under, which differs after a filter change.
	hide, clientHide index.Mask
	// fx withholds particle systems from the client (the FX filter); fxPurge marks a
	// filter change whose next jump must also destroy released particles it now hides.
	fx               particles.Filter
	fxPurge          bool
	stripMsgs        map[int32]bool
	serverBase       uint32
	offset           uint32
	lastServer       uint32
	rep              Report
	pending          [][]byte
	pk               demofile.PacketWriter
	// tmpl carries the header fields of the last source PacketEntities.
	tmpl *protocol.CSVCMsg_PacketEntities
	// sgSent mirrors which index.SpawnGroupMsgs entries the client has already received;
	// sgProtected names dynamic spawn-group handles whose manifests must stay loaded across
	// backward seeks; sgPreloadedLoads holds post-opening loads mirrored into DEM_SpawnGroups.
	sgSent           []bool
	sgProtected      map[uint32]bool
	sgPreloadedLoads [][]byte
	// held is the shift of the time values the client holds.
	held int32
	err  error
}

// recordWriter receives demo records: a file for micro-demos, memory for the live stream.
type recordWriter interface {
	Write(kind int32, tick uint32, payload []byte) (int64, error)
}

// setHide selects the classes later frames leave out.
func (w *writer) setHide(m index.Mask) {
	w.hide = m
	w.keep = nil
	if m != 0 {
		ix := w.ix
		w.keep = func(e *entity.Entity) bool { return !ix.Masks.Hidden(e.Class.ID, m) }
	}
}

// filtered returns st without the entities hidden under mask m. Entities are shared.
func (w *writer) filtered(st *entity.State, m index.Mask) *entity.State {
	if m == 0 {
		return st
	}
	out := &entity.State{Schema: st.Schema, Baselines: st.Baselines, Ents: make([]*entity.Entity, len(st.Ents))}
	for i, e := range st.Ents {
		if e != nil && !w.ix.Masks.Hidden(e.Class.ID, m) {
			out.Ents[i] = e
		}
	}
	return out
}

// clientKeep selects the entities the client holds under clientHide.
func (w *writer) clientKeep() func(*entity.Entity) bool {
	if w.clientHide == 0 {
		return nil
	}
	ix, m := w.ix, w.clientHide
	return func(e *entity.Entity) bool { return !ix.Masks.Hidden(e.Class.ID, m) }
}

// view returns st with the client's baselines, for encoding creates.
func (w *writer) view(st *entity.State) *entity.State {
	return &entity.State{Schema: st.Schema, Baselines: w.clientBase, Ents: st.Ents}
}

// baselineTimes selects, under a non-zero shift, the time values a create must write even
// when they equal the class baseline: the client holds baselines unshifted.
func (w *writer) baselineTimes(sh rebase.Shift) entity.Resend {
	if sh.Ticks == 0 {
		return nil
	}
	return w.rt.Resend()
}

// poseShift rebases pose recipe ticks under a non-zero shift.
func (w *writer) poseShift(sh rebase.Shift) entity.TickShift {
	if sh.Ticks == 0 {
		return nil
	}
	return sh.Tick
}

// modifiersOnMove selects the tables holding times, which must be re-sent in full when the
// shift moves.
func (w *writer) modifiersOnMove(sh rebase.Shift) func(*tables.Table) bool {
	if sh.Ticks == w.held {
		return nil
	}
	return func(t *tables.Table) bool { return t.Name == "ActiveModifiers" }
}

// Write generates a micro-demo.
func Write(ix *index.Index, opt Options) (*Report, error) {
	if opt.Start < ix.FirstTick {
		opt.Start = ix.FirstTick
	}
	if opt.Start > ix.LastTick {
		return nil, errors.New("microdemo: start is past the end of the replay")
	}
	if opt.Start+opt.Ticks > ix.LastTick {
		opt.Ticks = ix.LastTick - opt.Start
	}
	w := &writer{ix: ix, opt: opt, rt: rebase.Bind(ix.Signon.Schema)}
	w.offset = ix.Keyframes[0].ServerTick - ix.Keyframes[0].Tick
	base := int64(opt.Start) + int64(w.offset) + int64(opt.Rebase)
	if base < 1 || base > math.MaxInt32 {
		return nil, fmt.Errorf("microdemo: invalid rebased server_start_tick %d", base)
	}
	w.serverBase = uint32(base)
	if opt.Strip {
		w.setHide(index.Strip)
		w.clientHide = index.Strip
		w.stripMsgs = index.StripMessages
	}
	out, err := demofile.Create(opt.Out)
	if err != nil {
		return nil, err
	}
	w.out = out
	h, err := w.run()
	if err != nil {
		out.Close(demofile.Header{})
		return nil, err
	}
	w.rep.Bytes = out.Offset()
	if err := out.Close(h); err != nil {
		return nil, err
	}
	return &w.rep, nil
}

// emitted is the server tick of output tick t.
func (w *writer) emitted(t uint32) uint32 { return w.serverBase + t }

// shift is the rebase that moves replay tick r to output tick t.
func (w *writer) shift(t, r uint32) rebase.Shift {
	return rebase.Shift{Ticks: int32(w.emitted(t)) - int32(r+w.offset), Interval: float64(w.ix.Signon.Schema.TickInterval)}
}

func (w *writer) run() (demofile.Header, error) {
	ix, opt := w.ix, w.opt
	// Signon, verbatim apart from the header's start tick.
	for _, rec := range ix.Signon.Records {
		payload := rec.Payload
		if rec.Kind == demofile.FileHeader {
			h := ix.Signon.Header.CloneVT()
			h.ServerStartTick = ptr(int32(w.emitted(0)))
			payload, _ = h.MarshalVT()
		}
		if _, err := w.out.Write(rec.Kind, rec.Tick, payload); err != nil {
			return demofile.Header{}, err
		}
	}

	tg, err := ix.StateAt(opt.Start)
	if err != nil {
		return demofile.Header{}, err
	}
	w.state, w.tables = tg.State, tg.Tables
	w.initClient()
	if err := w.loadTemplate(opt.Start); err != nil {
		return demofile.Header{}, err
	}

	// Output tick 0: the full state at the start tick.
	if err := w.opening(opt.Start); err != nil {
		return demofile.Header{}, err
	}
	plan, err := w.parts.PlanSeekFiltered(ix.Particles, opt.Start, 1/ix.Signon.Schema.TickInterval, w.fx)
	if err != nil {
		return demofile.Header{}, err
	}
	w.pending = plan.Messages()

	replay := opt.Start
	src, err := w.source(replay + 1)
	if err != nil {
		return demofile.Header{}, err
	}
	defer func() { src.close() }()
	for t := uint32(1); t <= opt.Ticks; t++ {
		if opt.Jump != nil && t == opt.Jump.At {
			src.close()
			if err := w.jump(t, opt.Jump.To, true, opt.Jump.Full); err != nil {
				return demofile.Header{}, err
			}
			replay = opt.Jump.To
			if src, err = w.source(replay + 1); err != nil {
				return demofile.Header{}, err
			}
			continue
		}
		replay++
		if err := w.tick(t, replay, src); err != nil {
			return demofile.Header{}, fmt.Errorf("output tick %d (replay %d): %w", t, replay, err)
		}
		if opt.KeyframeEvery > 0 && t%opt.KeyframeEvery == 0 {
			if err := w.fullPacket(t, replay); err != nil {
				return demofile.Header{}, err
			}
		}
	}
	return w.finish(opt.Ticks)
}

// initClient resets the client mirrors for a client that holds only the signon.
func (w *writer) initClient() {
	ix := w.ix
	w.parts = particles.NewClient(0)
	for _, r := range ix.Particles.Recs {
		if r.Signon {
			w.parts.AdoptHash(r.Index, r.NameHash)
		}
	}
	w.sounds = sounds.NewClient(0)
	w.snapHeld = &entity.SnapHeld{}
	w.dormant = dormantSet{}
	w.sgSent = nil
	w.sgProtected = nil
	w.sgPreloadedLoads = nil
	w.client = tables.Restore(ix.Signon.Tables)
	w.clientBase = &index.Baselines{Schema: ix.Signon.Schema, Tables: w.client}
}

// opening writes output tick 0: string tables brought from signon to the start, and a full
// entity frame, as a DEM_Packet followed by the same state as a DEM_FullPacket.
func (w *writer) opening(r uint32) error {
	sh := w.shift(0, r)
	w.pk.Reset()
	// Some replays deliver net_SpawnGroup_Load (dl_midtown) on the opening packet instead
	// of DEM_SpawnGroups in signon, and custom/local lobbies can also load dynamic hero or
	// item spawn groups mid-match. Emit every spawn-group message through r and preload
	// dynamic resource spawn groups so seeks never hit a creation-sequence mismatch.
	w.emitOpeningSpawnGroups(r)
	w.addTick(0)
	snap := w.tables.Snapshot()
	if err := w.addTableUpdates(tables.Diff(w.client.Snapshot(), snap, w.modifiersOnMove(sh)), snap, sh); err != nil {
		return err
	}
	w.held = sh.Ticks
	pe, err := w.fullFrame(0, sh)
	if err != nil {
		return err
	}
	w.add(index.MsgPacketEntities, pe)
	if err := w.packet(0); err != nil {
		return err
	}
	return w.fullPacket(0, r)
}

// frametimeMicros is the host frame time a real net_Tick carries: one tick interval.
func (w *writer) frametimeMicros() uint32 {
	return uint32(math.Round(float64(w.ix.Signon.Schema.TickInterval) * 1e6))
}

func (w *writer) addTick(t uint32) {
	tick := &protocol.CNETMsg_Tick{Tick: ptr(w.emitted(t)), HostUnfilteredFrametime: ptr(w.frametimeMicros())}
	b, _ := tick.MarshalVT()
	w.add(index.MsgTick, b)
}

// add appends a message to the packet being built and applies table messages to the
// client's tables. packet reports the first error.
func (w *writer) add(kind int32, data []byte) {
	w.pk.Add(kind, data)
	if w.err != nil {
		return
	}
	switch kind {
	case index.MsgCreateStringTable:
		ct := &protocol.CSVCMsg_CreateStringTable{}
		if w.err = ct.UnmarshalVT(data); w.err == nil {
			_, w.err = w.client.ApplyCreate(ct)
		}
	case index.MsgUpdateStringTable:
		ut := &protocol.CSVCMsg_UpdateStringTable{}
		if w.err = ut.UnmarshalVT(data); w.err == nil {
			_, _, w.err = w.client.ApplyUpdate(ut)
		}
	}
}

func (w *writer) packet(t uint32) error {
	if w.err != nil {
		return w.err
	}
	pkt := &protocol.CDemoPacket{Data: w.pk.Bytes()}
	b, _ := pkt.MarshalVT()
	if _, err := w.out.Write(demofile.Packet, t, b); err != nil {
		return err
	}
	w.rep.Packets++
	w.rep.Ticks = int(t)
	return nil
}

// loadTemplate takes the PacketEntities header fields from replay tick r.
func (w *writer) loadTemplate(r uint32) error {
	tmpl, err := templateAt(w.ix, r)
	if err != nil {
		return err
	}
	w.useTemplate(tmpl)
	return nil
}

// useTemplate installs a template from templateAt; without one the header is synthesized.
func (w *writer) useTemplate(tmpl *protocol.CSVCMsg_PacketEntities) {
	if tmpl != nil {
		w.tmpl = tmpl
		return
	}
	w.tmpl = &protocol.CSVCMsg_PacketEntities{
		MaxEntries:             ptr(int32(w.state.Count())),
		ActiveSpawngroupHandle: ptr(uint32(0)),
	}
}

// templateAt returns the PacketEntities header fields of replay tick r, or nil when the tick
// carries no PacketEntities.
func templateAt(ix *index.Index, r uint32) (*protocol.CSVCMsg_PacketEntities, error) {
	src, err := openSource(ix, r)
	if err != nil {
		return nil, err
	}
	defer src.close()
	recs, err := src.records(r)
	if err != nil {
		return nil, err
	}
	var msgs []demofile.Message
	for _, rec := range recs {
		pkt := &protocol.CDemoPacket{}
		if err := pkt.UnmarshalVT(rec.Payload); err != nil {
			return nil, err
		}
		if msgs, err = demofile.Messages(pkt.GetData(), msgs); err != nil {
			return nil, err
		}
		for _, m := range msgs {
			if m.Kind == index.MsgPacketEntities {
				pe := &protocol.CSVCMsg_PacketEntities{}
				if err := pe.UnmarshalVT(m.Data); err != nil {
					return nil, err
				}
				return templateOf(pe), nil
			}
		}
	}
	return nil, nil
}

func (w *writer) setTemplate(pe *protocol.CSVCMsg_PacketEntities) { w.tmpl = templateOf(pe) }

// templateOf keeps the header fields of a source PacketEntities.
func templateOf(pe *protocol.CSVCMsg_PacketEntities) *protocol.CSVCMsg_PacketEntities {
	return &protocol.CSVCMsg_PacketEntities{
		MaxEntries:                    pe.MaxEntries,
		ActiveSpawngroupHandle:        pe.ActiveSpawngroupHandle,
		MaxSpawngroupCreationsequence: pe.MaxSpawngroupCreationsequence,
		LastCmdNumberExecuted:         pe.LastCmdNumberExecuted,
		CqStarvedCommandTicks:         pe.CqStarvedCommandTicks,
		CqDiscardedCommandTicks:       pe.CqDiscardedCommandTicks,
	}
}

// synthesized returns a PacketEntities with the template header and encoded ops.
func (w *writer) synthesized(t uint32, ops []entity.Op, sh rebase.Shift, delta bool, nt []NonTransmitted) *protocol.CSVCMsg_PacketEntities {
	w.enc.Transform = w.rt.Transform(sh)
	data := w.enc.Encode(ops, w.ix.Signon.Schema.ClassIDBits)
	w.rep.EntityOps += len(ops)
	pe := w.tmpl.CloneVT()
	pe.UpdatedEntries = ptr(int32(len(ops)))
	pe.LegacyIsDelta = ptr(delta)
	pe.UpdateBaseline = ptr(false)
	pe.Baseline = ptr(int32(0))
	pe.ServerTick = ptr(w.emitted(t))
	pe.EntityData = data
	pe.SerializedEntities = entity.SerializedSizes(w.enc.Sizes)
	if delta {
		pe.DeltaFrom = ptr(int32(w.lastServer))
	}
	if !w.opt.OmitNonTransmitted {
		pe.NonTransmittedEntities = EncodeNonTransmitted(nt)
	}
	w.lastServer = w.emitted(t)
	return pe
}

// fullFrame encodes the current state as a non-delta PacketEntities. Like the server's, its
// non_transmitted_entities lists the dormant entities.
func (w *writer) fullFrame(t uint32, sh rebase.Shift) ([]byte, error) {
	ops, err := w.view(w.state).FullFrame(w.keep, w.baselineTimes(sh), w.poseShift(sh))
	if err != nil {
		return nil, err
	}
	// A full frame leaves every snap counter on the replay's value.
	w.snapHeld.Reset()
	var nt []NonTransmitted
	for _, e := range w.state.Ents {
		if e != nil && !e.Active && (w.keep == nil || w.keep(e)) {
			nt = append(nt, NonTransmitted{e.Index, true})
		}
	}
	if !w.opt.OmitNonTransmitted {
		w.dormant = w.dormant.fullFrame(nt)
	}
	return w.synthesized(t, ops, sh, false, nt).MarshalVT()
}

// fullPacket writes a DEM_FullPacket with every string table and a full entity frame.
func (w *writer) fullPacket(t, r uint32) error {
	sh := w.shift(t, r)
	snap := w.tables.Snapshot()
	st := snap.Demo()
	if sh.Ticks != 0 {
		if err := rebaseDemoTables(st, sh); err != nil {
			return err
		}
	}
	var pk demofile.PacketWriter
	tick := &protocol.CNETMsg_Tick{Tick: ptr(w.emitted(t))}
	tb, _ := tick.MarshalVT()
	pk.Add(index.MsgTick, tb)
	pe, err := w.fullFrame(t, sh)
	if err != nil {
		return err
	}
	pk.Add(index.MsgPacketEntities, pe)
	w.client.ApplyDemo(st)
	fp := &protocol.CDemoFullPacket{StringTable: st, Packet: &protocol.CDemoPacket{Data: pk.Bytes()}}
	b, _ := fp.MarshalVT()
	if _, err := w.out.Write(demofile.FullPacket, t, b); err != nil {
		return err
	}
	w.rep.FullPackets++
	return nil
}

func rebaseDemoTables(st *protocol.CDemoStringTables, sh rebase.Shift) error {
	for _, t := range st.GetTables() {
		if t.GetTableName() != "ActiveModifiers" {
			continue
		}
		for _, it := range t.GetItems() {
			if len(it.Data) == 0 {
				continue
			}
			b, err := sh.ModifierEntry(it.Data)
			if err != nil {
				return err
			}
			it.Data = b
		}
	}
	return nil
}

// addTableUpdates adds svc_UpdateStringTable messages, rebasing modifier entries.
func (w *writer) addTableUpdates(ups []tables.Update, snap *tables.Snapshot, sh rebase.Shift) error {
	for _, u := range ups {
		t := snap.Tables[u.TableID]
		if t.Name == "ActiveModifiers" && sh.Ticks != 0 {
			for i := range u.Items {
				if !u.Items[i].HasValue || len(u.Items[i].Value) == 0 {
					continue
				}
				b, err := sh.ModifierEntry(u.Items[i].Value)
				if err != nil {
					return err
				}
				u.Items[i].Value = b
			}
		}
		b, _ := u.Message(t).MarshalVT()
		w.add(index.MsgUpdateStringTable, b)
	}
	return nil
}

// source reads replay records from tick r on.
type source struct {
	r    *demofile.Reader
	f    io.Closer
	next *demofile.Record
}

func (s *source) close() {
	if s != nil && s.f != nil {
		s.f.Close()
		s.f = nil
	}
}

func (w *writer) source(r uint32) (*source, error) { return openSource(w.ix, r) }

func openSource(ix *index.Index, r uint32) (*source, error) {
	if int64(r) >= int64(len(ix.TickOffsets)) {
		return &source{}, nil
	}
	seg := index.Segment{Start: ix.TickOffsets[int64(r)], End: ix.Segments[len(ix.Segments)-1].End}
	rd, f, err := index.OpenSegment(ix.Path, seg)
	if err != nil {
		return nil, err
	}
	return &source{r: rd, f: f}, nil
}

// records returns the DEM_Packet records of replay tick r.
func (s *source) records(r uint32) ([]demofile.Record, error) {
	var out []demofile.Record
	for {
		if s.next == nil {
			if s.r == nil {
				return out, nil
			}
			rec, err := s.r.Next()
			if err == io.EOF {
				s.r = nil
				return out, nil
			}
			if err != nil {
				return nil, err
			}
			s.next = &rec
		}
		if s.next.Tick > r {
			return out, nil
		}
		if s.next.Tick == r && s.next.Kind == demofile.Packet {
			out = append(out, *s.next)
		}
		s.next = nil
	}
}

// tick re-encodes the source records of replay tick r as output tick t.
func (w *writer) tick(t, r uint32, src *source) error {
	recs, err := src.records(r)
	if err != nil {
		return err
	}
	return w.tickRecords(t, r, recs)
}

// tickRecords re-encodes recs, the source records of replay tick r, as output tick t.
// When the time shift moved since the last entity frame (after Idle keepalives or a
// flush), ActiveModifiers and all active entities' rebased times/pose ticks are resynced
// in place without tearing down live particles or sounds.
func (w *writer) tickRecords(t, r uint32, recs []demofile.Record) error {
	sh := w.shift(t, r)
	resync := sh.Ticks != w.held
	w.pk.Reset()
	for _, m := range w.pending {
		w.add(particles.Kind, m)
	}
	w.pending = nil
	if resync {
		snap := w.tables.Snapshot()
		if err := w.addTableUpdates(tables.Diff(w.client.Snapshot(), snap, w.modifiersOnMove(sh)), snap, sh); err != nil {
			return err
		}
	}
	var msgs []demofile.Message
	var err error
	for _, rec := range recs {
		pkt := &protocol.CDemoPacket{}
		if err := pkt.UnmarshalVT(rec.Payload); err != nil {
			return err
		}
		if msgs, err = demofile.Messages(pkt.GetData(), msgs); err != nil {
			return err
		}
		for _, m := range msgs {
			if err := w.message(t, r, sh, m); err != nil {
				return err
			}
		}
	}
	if len(recs) == 0 {
		w.addTick(t)
	}
	if sh.Ticks != w.held {
		// This replay tick carried no PacketEntities; emit a delta resyncing rebased
		// timestamps and pose recipe ticks in place.
		ops, err := w.mergeTimeResync(nil, sh)
		if err != nil {
			return err
		}
		pe := w.synthesized(t, ops, sh, true, nil)
		b, err := pe.MarshalVT()
		if err != nil {
			return err
		}
		w.add(index.MsgPacketEntities, b)
		w.held = sh.Ticks
	}
	return w.packet(t)
}

func (w *writer) message(t, r uint32, sh rebase.Shift, m demofile.Message) error {
	if w.stripMsgs[m.Kind] {
		return nil
	}
	switch m.Kind {
	case index.MsgSpawnGroupLoad, index.MsgSpawnGroupManifestUpdate, index.MsgSpawnGroupSetCreation:
		w.handleLiveSpawnGroup(t, r, m)
	case index.MsgSpawnGroupUnload:
		w.handleLiveSpawnGroupUnload(t, m)
	case index.MsgTick:
		tick := &protocol.CNETMsg_Tick{}
		if err := tick.UnmarshalVT(m.Data); err != nil {
			return err
		}
		tick.Tick = ptr(w.emitted(t))
		b, _ := tick.MarshalVT()
		w.add(m.Kind, b)
	case index.MsgPacketEntities:
		return w.entities(t, sh, m.Data)
	case index.MsgUpdateStringTable:
		ut := &protocol.CSVCMsg_UpdateStringTable{}
		if err := ut.UnmarshalVT(m.Data); err != nil {
			return err
		}
		id, items, err := w.tables.ApplyUpdate(ut)
		if err != nil {
			return err
		}
		t := w.tables.List[id]
		if t.Name == "ActiveModifiers" && sh.Ticks != 0 {
			for i := range items {
				if items[i].HasValue && len(items[i].Value) > 0 {
					if items[i].Value, err = sh.ModifierEntry(items[i].Value); err != nil {
						return err
					}
				}
			}
			ut.StringData = t.Encode(items)
			b, _ := ut.MarshalVT()
			w.add(m.Kind, b)
			return nil
		}
		w.add(m.Kind, m.Data)
	case index.MsgCreateStringTable:
		ct := &protocol.CSVCMsg_CreateStringTable{}
		if err := ct.UnmarshalVT(m.Data); err != nil {
			return err
		}
		if _, err := w.tables.ApplyCreate(ct); err != nil {
			return err
		}
		w.add(m.Kind, m.Data)
	case particles.Kind:
		b, err := w.parts.TranslateFiltered(m.Data, w.fx)
		if err != nil {
			return err
		}
		if b == nil {
			w.rep.ParticlesDropped++
			return nil
		}
		w.add(m.Kind, b)
	default:
		b, err := sh.Message(m.Kind, m.Data)
		if err != nil {
			return err
		}
		if sounds.Handles(m.Kind) {
			keep := false
			if b, keep, err = w.sounds.Translate(m.Kind, b); err != nil {
				return err
			}
			if !keep {
				w.rep.SoundsDropped++
				return nil
			}
		}
		w.add(m.Kind, b)
	}
	return nil
}

// entities re-encodes one source PacketEntities, dropping stripped entities.
func (w *writer) entities(t uint32, sh rebase.Shift, data []byte) error {
	pe := &protocol.CSVCMsg_PacketEntities{}
	if err := pe.UnmarshalVT(data); err != nil {
		return err
	}
	raw := pe.GetEntityData()
	if !pe.GetLegacyIsDelta() {
		return errors.New("microdemo: unexpected full frame inside the window")
	}
	ops, err := w.dec.Parse(w.state, raw, int(pe.GetUpdatedEntries()))
	if err != nil {
		return err
	}
	// The replay's own creates and counter writes put the client back on its values.
	w.snapHeld.Observe(ops, false)
	w.setTemplate(pe)
	out := ops
	if w.hide != 0 {
		out = make([]entity.Op, 0, len(ops))
		for _, op := range ops {
			cur := w.state.Ents[op.Index]
			class := op.Class
			if class == nil && cur != nil {
				class = cur.Class
			}
			if class == nil || !w.ix.Masks.Hidden(class.ID, w.hide) {
				out = append(out, op)
				continue
			}
			w.rep.Stripped++
			// A hidden entity replacing a visible one: the client must drop the old one.
			if op.Cmd == entity.CmdCreate && cur != nil && cur.Active && !w.ix.Masks.Hidden(cur.Class.ID, w.hide) {
				out = append(out, entity.Op{Index: op.Index, Cmd: entity.CmdDelete})
			}
		}
	}
	switch {
	case w.opt.OmitNonTransmitted:
		pe.NonTransmittedEntities = nil
	case w.hide != 0 && pe.NonTransmittedEntities != nil:
		if pe.NonTransmittedEntities, err = w.filterNonTransmitted(pe.NonTransmittedEntities); err != nil {
			return err
		}
	}
	at := w.emitted(t)
	for _, op := range ops {
		cur := w.state.Ents[op.Index]
		if cur != nil && (op.Cmd == entity.CmdDelete || op.Cmd == entity.CmdCreate && cur.Serial != op.Serial) {
			w.forget(op.Index, cur.Serial, at)
		}
	}
	if err := w.state.Apply(ops, nil); err != nil {
		return err
	}
	if !w.opt.OmitNonTransmitted {
		drop := func(i int32, serial uint32) { w.forget(i, serial, at) }
		if err := w.dormant.applyMessage(pe.NonTransmittedEntities, w.state, drop); err != nil {
			return err
		}
	}
	// Rebuild creates from the created entity against the client's baselines, writing
	// baseline times shifted. An update that touches a pose recipe tick writes all four
	// bytes shifted, read back from the updated entity. When the time shift moved since
	// w.held (after Idle keepalives), mergeTimeResync updates every active entity's rebased
	// times and pose recipe ticks in place without tearing down particles or sounds.
	resync := sh.Ticks != w.held
	view, resend, pose := w.view(w.state), w.baselineTimes(sh), w.poseShift(sh)
	for i := range out {
		switch out[i].Cmd {
		case entity.CmdCreate:
			if out[i], err = view.CreateOp(w.state.Ents[out[i].Index], resend, pose); err != nil {
				return err
			}
		case entity.CmdUpdate:
			if resync || pose == nil {
				continue
			}
			if e := w.state.Ents[out[i].Index]; e != nil {
				out[i].Changes = entity.RebasePose(out[i].Class, entity.FieldsGetter(e.Fields), out[i].Changes, pose, false)
			}
		}
	}
	if resync {
		if out, err = w.mergeTimeResync(out, sh); err != nil {
			return err
		}
		w.held = sh.Ticks
	}
	w.enc.Transform = w.rt.Transform(sh)
	enc := w.enc.Encode(out, w.ix.Signon.Schema.ClassIDBits)
	w.rep.EntityOps += len(out)
	pe.UpdatedEntries = ptr(int32(len(out)))
	pe.EntityData = enc
	pe.SerializedEntities = entity.SerializedSizes(w.enc.Sizes)
	pe.ServerTick = ptr(w.emitted(t))
	pe.DeltaFrom = ptr(int32(w.lastServer))
	w.lastServer = w.emitted(t)
	b, err := pe.MarshalVT()
	if err != nil {
		return err
	}
	w.add(index.MsgPacketEntities, b)
	return nil
}

// mergeTimeResync merges rebased timestamp and pose-recipe updates for every active visible
// entity in w.state into out (which is in ascending entity-index order).
func (w *writer) mergeTimeResync(out []entity.Op, sh rebase.Shift) ([]entity.Op, error) {
	pose := w.poseShift(sh)
	if pose == nil {
		pose = func(u uint64) uint64 { return u }
	}
	resync, err := entity.Diff(w.state, w.state, entity.DiffOptions{
		Keep:      w.keep,
		Resend:    w.rt.Resend(),
		Pose:      pose,
		PoseForce: true,
	})
	if err != nil {
		return nil, err
	}
	if len(resync) == 0 {
		return out, nil
	}
	merged := make([]entity.Op, 0, len(out)+len(resync))
	i, j := 0, 0
	for i < len(out) || j < len(resync) {
		switch {
		case j == len(resync) || i < len(out) && out[i].Index < resync[j].Index:
			merged = append(merged, out[i])
			i++
		case i == len(out) || resync[j].Index < out[i].Index:
			merged = append(merged, resync[j])
			j++
		default:
			op := out[i]
			if op.Cmd == entity.CmdUpdate {
				op.Changes = mergeChanges(op.Changes, resync[j].Changes)
			}
			merged = append(merged, op)
			i++
			j++
		}
	}
	return merged, nil
}

// mergeChanges unions two path-sorted change lists, preferring b on matching paths so forced
// pose-recipe tick rewrites win over unshifted tick changes.
func mergeChanges(a, b []entity.Change) []entity.Change {
	out := make([]entity.Change, 0, len(a)+len(b))
	i, j := 0, 0
	for i < len(a) || j < len(b) {
		switch {
		case j == len(b) || i < len(a) && a[i].Path.Less(b[j].Path):
			out = append(out, a[i])
			i++
		case i == len(a) || b[j].Path.Less(a[i].Path):
			out = append(out, b[j])
			j++
		default:
			out = append(out, b[j])
			i++
			j++
		}
	}
	return out
}

// NonTransmitted is one non_transmitted_entities entry: an entity index and its flag bit,
// set on leaving the PVS and clear on re-entering.
type NonTransmitted struct {
	Index int32
	Left  bool
}

// ReadNonTransmitted decodes non_transmitted_entities: header_count entries of ubitvar index
// delta (index += delta + 1) and one flag bit.
func ReadNonTransmitted(nt *protocol.CSVCMsg_PacketEntitiesNonTransmittedEntitiesT) ([]NonTransmitted, error) {
	r := bitio.NewReader(nt.GetData())
	idx := int32(-1)
	out := make([]NonTransmitted, 0, nt.GetHeaderCount())
	for i := 0; i < int(nt.GetHeaderCount()); i++ {
		d, err := r.ReadUBitVar()
		if err != nil {
			return nil, err
		}
		idx += int32(d) + 1
		b, err := r.ReadBool()
		if err != nil {
			return nil, err
		}
		out = append(out, NonTransmitted{idx, b})
	}
	return out, nil
}

// EncodeNonTransmitted encodes entries in increasing index order.
func EncodeNonTransmitted(list []NonTransmitted) *protocol.CSVCMsg_PacketEntitiesNonTransmittedEntitiesT {
	var bw bitio.Writer
	prev := int32(-1)
	for _, e := range list {
		bw.WriteUBitVar(uint32(e.Index - prev - 1))
		bw.WriteBool(e.Left)
		prev = e.Index
	}
	return &protocol.CSVCMsg_PacketEntitiesNonTransmittedEntitiesT{
		HeaderCount: ptr(int32(len(list))),
		Data:        append([]byte(nil), bw.Bytes()...),
	}
}

// filterNonTransmitted drops the entries of hidden entities. It runs before the frame is
// applied, while every listed entity is still in the state.
func (w *writer) filterNonTransmitted(nt *protocol.CSVCMsg_PacketEntitiesNonTransmittedEntitiesT) (*protocol.CSVCMsg_PacketEntitiesNonTransmittedEntitiesT, error) {
	list, err := ReadNonTransmitted(nt)
	if err != nil {
		return nil, err
	}
	out := list[:0]
	for _, e := range list {
		if x := w.state.Ents[e.Index]; x != nil && w.ix.Masks.Hidden(x.Class.ID, w.hide) {
			continue
		}
		out = append(out, e)
	}
	return EncodeNonTransmitted(out), nil
}

// jump moves the client from the current state to replay tick to, as a seek would: string
// tables, an entity delta with snapping, particle teardown now and re-emission next tick.
// full sends the entities as a non-delta frame instead, which the client applies without
// holding any earlier frame.
func (w *writer) jump(t, to uint32, snapJump, full bool) error {
	p, err := w.prepare(to)
	if err != nil {
		return err
	}
	return w.jumpTo(t, p, snapJump, full)
}

// prepare builds the replay side of a jump to replay tick to: the target state and the
// PacketEntities template. It reads the index and the replay file only.
func (w *writer) prepare(to uint32) (*PreparedSeek, error) {
	ix := w.ix
	if to < ix.FirstTick {
		to = ix.FirstTick
	}
	if to > ix.LastTick {
		to = ix.LastTick
	}
	tg, err := ix.StateAt(to)
	if err != nil {
		return nil, err
	}
	tmpl, err := templateAt(ix, to)
	if err != nil {
		return nil, err
	}
	return &PreparedSeek{to: to, tg: tg, tmpl: tmpl}, nil
}

// jumpTo is jump to a prepared target.
func (w *writer) jumpTo(t uint32, p *PreparedSeek, snapJump, full bool) error {
	ix, to, tg := w.ix, p.to, p.tg
	before := w.clientHandles(w.state, w.clientKeep())
	w.useTemplate(p.tmpl)
	sh := w.shift(t, to)
	w.pk.Reset()
	w.addTick(t)
	w.emitSpawnGroupsThrough(t, to)
	plan, err := w.parts.PlanSeekFiltered(ix.Particles, to, 1/ix.Signon.Schema.TickInterval, w.fx)
	if err != nil {
		return err
	}
	if w.fxPurge {
		w.fxPurge = false
		for _, m := range w.parts.Purge(w.fx) {
			w.add(particles.Kind, m)
		}
	}
	for _, m := range plan.Teardown {
		w.add(particles.Kind, m)
	}
	// Every sound the client plays belongs to the time it leaves; none carries over.
	stops := w.sounds.Teardown()
	for _, m := range stops {
		w.add(sounds.KindStop, m)
	}
	w.rep.JumpSounds = len(stops)
	w.pending = append(plan.Controlled, plan.FireAndForget...)
	w.rep.JumpParticles = plan.Count
	snap := tg.Tables.Snapshot()
	if err := w.addTableUpdates(tables.Diff(w.client.Snapshot(), snap, w.modifiersOnMove(sh)), snap, sh); err != nil {
		return err
	}
	var ops []entity.Op
	var nt []NonTransmitted
	if full {
		// Every value is written in the new shift; creates rebuild from the client's
		// baselines. Entities left out are deleted by the client.
		ops, err = w.view(tg.State).FullFrameFrom(w.state, w.clientKeep(), w.keep, w.baselineTimes(sh), w.poseShift(sh), snapJump, w.snapHeld)
		if err != nil {
			return err
		}
		for _, e := range tg.State.Ents {
			if e != nil && !e.Active && (w.keep == nil || w.keep(e)) {
				nt = append(nt, NonTransmitted{e.Index, true})
			}
		}
		if !w.opt.OmitNonTransmitted {
			w.dormant = w.dormant.fullFrame(nt)
		}
	} else {
		// Unchanged values still hold the old shift, and creates must shift baseline times.
		// Each side is filtered by its own mask, so a filter change deletes newly hidden
		// entities and creates newly shown ones.
		// Pose recipe ticks are rewritten whenever they change and, when the shift moved,
		// for every entity that has one, even back to an unshifted base.
		dopt := entity.DiffOptions{Snap: snapJump, Pose: w.poseShift(sh), PoseForce: sh.Ticks != w.held, Held: w.snapHeld}
		if sh.Ticks != w.held || sh.Ticks != 0 {
			dopt.Resend = w.rt.Resend()
		}
		if dopt.Pose == nil && dopt.PoseForce {
			dopt.Pose = func(u uint64) uint64 { return u }
		}
		from, to := w.filtered(w.state, w.clientHide), w.filtered(w.view(tg.State), w.hide)
		ops, err = entity.Diff(from, to, dopt)
		if err != nil {
			return err
		}
		w.snapHeld.Observe(ops, snapJump)
		// Leaves set their bits; re-created and stale dormant entities clear theirs, so the
		// client's transmitted and non-transmitted sets stay disjoint and it keeps no
		// dormant entity the target does not hold.
		nt = w.dormant.seek(ops, from, to)
	}
	w.held = sh.Ticks
	w.clientHide = w.hide
	w.rep.JumpOps = len(ops)
	// Every entity the client held and the target does not (deleted, replaced, or a dormant
	// one dropped) may have a deferred destroy queued from here.
	after := w.clientHandles(tg.State, w.keep)
	at := w.emitted(t)
	for i, serial := range before {
		if s, ok := after[i]; !ok || s != serial {
			w.forget(i, serial, at)
		}
	}
	w.seekServer, w.sought = at, true
	pe := w.synthesized(t, ops, sh, !full, nt)
	b, _ := pe.MarshalVT()
	w.add(index.MsgPacketEntities, b)
	w.state, w.tables = tg.State, tg.Tables
	if err := w.packet(t); err != nil {
		return err
	}
	if w.opt.KeyframeEvery > 0 && t%w.opt.KeyframeEvery == 0 {
		return w.fullPacket(t, to)
	}
	return nil
}

// finish writes DEM_Stop, DEM_SpawnGroups and DEM_FileInfo.
func (w *writer) finish(last uint32) (demofile.Header, error) {
	var h demofile.Header
	declared := last
	if w.opt.DeclaredTicks > declared {
		declared = w.opt.DeclaredTicks
	}
	if _, err := w.out.Write(demofile.Stop, declared, nil); err != nil {
		return h, err
	}
	var info *protocol.CDemoFileInfo
	wroteSpawnGroups := false
	for _, rec := range w.ix.Tail {
		switch rec.Kind {
		case demofile.SpawnGroups:
			payload, err := w.augmentDemoSpawnGroups(rec.Payload)
			if err != nil {
				return h, err
			}
			off, err := w.out.Write(rec.Kind, declared, payload)
			if err != nil {
				return h, err
			}
			h.SpawnGroupsOffset = uint32(off)
			wroteSpawnGroups = true
		case demofile.FileInfo:
			info = &protocol.CDemoFileInfo{}
			if err := info.UnmarshalVT(rec.Payload); err != nil {
				return h, err
			}
		}
	}
	if !wroteSpawnGroups && len(w.sgPreloadedLoads) > 0 {
		payload, err := w.augmentDemoSpawnGroups(nil)
		if err != nil {
			return h, err
		}
		off, err := w.out.Write(demofile.SpawnGroups, declared, payload)
		if err != nil {
			return h, err
		}
		h.SpawnGroupsOffset = uint32(off)
	}
	if info == nil {
		info = &protocol.CDemoFileInfo{}
	}
	info.PlaybackTicks = ptr(int32(declared))
	info.PlaybackFrames = ptr(int32(declared + 1))
	info.PlaybackTime = ptr(float32(math.Round(float64(declared)*float64(w.ix.Signon.Schema.TickInterval)*1e6) / 1e6))
	b, _ := info.MarshalVT()
	off, err := w.out.Write(demofile.FileInfo, declared, b)
	if err != nil {
		return h, err
	}
	h.FileInfoOffset = uint32(off)
	return h, nil
}

func ptr[T any](v T) *T { return &v }
