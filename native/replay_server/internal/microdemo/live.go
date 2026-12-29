package microdemo

import (
	"errors"
	"fmt"
	"math"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/particles"
	"dolly/replay_server/internal/rebase"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/sounds"
	"dolly/replay_server/internal/tables"
)

type LiveOptions struct {
	Start uint32
	IdleTicks uint32
	Hide index.Mask
	StripMessages map[int32]bool
	DeltaAttach bool
	NoFlush bool
}

type Record struct {
	Kind       int32
	Tick       uint32
	ServerTick uint32
	ReplayTick uint32
	Payload    []byte
	Flush bool
}

type StubMark struct {
	// End is the file offset just past the record.
	End        int64
	Tick       uint32
	ServerTick uint32
}

type StubInfo struct {
	Path string
	Base      uint32
	IdleTicks uint32
	Bytes     int64
	Marks []StubMark
}

// HandedAt returns the server tick of the last stub packet that ends at or before offset,
// or false when offset precedes the opening packet.
func (s *StubInfo) HandedAt(offset uint64) (StubMark, bool) {
	var out StubMark
	ok := false
	for _, m := range s.Marks {
		if uint64(m.End) > offset {
			break
		}
		out, ok = m, true
	}
	return out, ok
}

type Live struct {
	w          *writer
	cap        *capture
	src        *source
	t          uint32
	replay     uint32
	stub          *StubInfo
	needSync      bool
	attachSync    bool
	postFlushSync bool
	deltaSync bool
	noFlush   bool
	lineage, lineages uint64
	syncPrep *PreparedSeek
	// pendingRecs holds source records peeked for pendingRecsTick when a safety-net flush
	// ran before consuming them, so the next Next() replays that exact tick instead of
	// skipping it.
	pendingRecs     []demofile.Record
	pendingRecsTick uint32
	flushes         uint64
	clockBind       matchClockBinding
}

type matchClockField struct {
	path s2.Path
	dec  *s2.Decoder
	ok   bool
}

type matchClockBinding struct {
	bound       bool
	classID     int32
	entIdx      int32
	gameState   matchClockField
	gameStart   matchClockField
	totalPaused matchClockField
	gamePaused  matchClockField
	pauseStart  matchClockField
}

type LiveSnapshot struct {
	T, Replay  uint32
	lastServer uint32
	held       int32
	client     *tables.Snapshot
	parts      *particles.Client
	sounds     *sounds.Client
	snapHeld   *entity.SnapHeld
	dormant       dormantSet
	gone          goneSet
	seekServer    uint32
	sought        bool
	tmpl          *protocol.CSVCMsg_PacketEntities
	sgSent        []bool
	clientHide    index.Mask
	pending       [][]byte
	needSync      bool
	attachSync    bool
	postFlushSync bool
	lineage       uint64
}

type capture struct{ recs []Record }

func (c *capture) Write(kind int32, tick uint32, payload []byte) (int64, error) {
	c.recs = append(c.recs, Record{Kind: kind, Tick: tick, Payload: payload})
	return 0, nil
}

type markingWriter struct {
	f     *demofile.Writer
	base  uint32
	marks []StubMark
}

func (m *markingWriter) Write(kind int32, tick uint32, payload []byte) (int64, error) {
	off, err := m.f.Write(kind, tick, payload)
	if err == nil && kind == demofile.Packet {
		m.marks = append(m.marks, StubMark{End: m.f.Offset(), Tick: tick, ServerTick: m.base + tick})
	}
	return off, err
}

func LiveBase(ix *index.Index) uint32 {
	offset := ix.Keyframes[0].ServerTick - ix.Keyframes[0].Tick
	return max(ix.LastTick+offset+6400, 64000)
}

func NewLive(ix *index.Index, opt LiveOptions) (*Live, error) {
	if opt.Start < ix.FirstTick {
		opt.Start = ix.FirstTick
	}
	if opt.Start > ix.LastTick {
		return nil, errors.New("live: start is past the end of the replay")
	}
	w := &writer{ix: ix, rt: rebase.Bind(ix.Signon.Schema), stripMsgs: opt.StripMessages}
	w.offset = ix.Keyframes[0].ServerTick - ix.Keyframes[0].Tick
	base := uint64(LiveBase(ix))
	if base+uint64(opt.IdleTicks)+uint64(ix.LastTick)*4 > math.MaxInt32 {
		return nil, fmt.Errorf("live: server tick base %d leaves no room", base)
	}
	w.serverBase = uint32(base)
	w.setHide(opt.Hide)
	w.clientHide = opt.Hide
	const liveDeclaredTicks = 100_000_000
	w.opt = Options{Start: opt.Start, Ticks: opt.IdleTicks, DeclaredTicks: liveDeclaredTicks}
	return &Live{w: w, cap: &capture{}, replay: opt.Start, deltaSync: opt.DeltaAttach, noFlush: opt.NoFlush}, nil
}

func (l *Live) WriteStub(path string) (*StubInfo, error) {
	w := l.w
	f, err := demofile.Create(path)
	if err != nil {
		return nil, err
	}
	mw := &markingWriter{f: f, base: w.serverBase}
	w.out = mw
	h, err := l.writeStub()
	if err != nil {
		f.Close(demofile.Header{})
		return nil, err
	}
	size := f.Offset()
	if err := f.Close(h); err != nil {
		return nil, err
	}
	l.stub = &StubInfo{Path: path, Base: w.serverBase, IdleTicks: w.opt.Ticks, Bytes: size, Marks: mw.marks}
	w.out = l.cap
	l.t = 0
	l.replay = w.opt.Start
	return l.stub, nil
}

func (l *Live) writeStub() (demofile.Header, error) {
	w, ix, start := l.w, l.w.ix, l.w.opt.Start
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
	tg, err := ix.StateAt(start)
	if err != nil {
		return demofile.Header{}, err
	}
	w.state, w.tables = tg.State, tg.Tables
	w.initClient()
	if err := w.loadTemplate(start); err != nil {
		return demofile.Header{}, err
	}
	if err := w.opening(start); err != nil {
		return demofile.Header{}, err
	}
	plan, err := w.parts.PlanSeekFiltered(ix.Particles, start, 1/ix.Signon.Schema.TickInterval, w.fx)
	if err != nil {
		return demofile.Header{}, err
	}
	w.pending = plan.Messages()
	for t := uint32(1); t <= w.opt.Ticks; t++ {
		if err := w.idle(t, start, false); err != nil {
			return demofile.Header{}, err
		}
	}
	return w.finish(w.opt.Ticks)
}

func (w *writer) idle(t, r uint32, resync bool) error {
	sh := w.shift(t, r)
	w.pk.Reset()
	for _, m := range w.pending {
		w.add(particles.Kind, m)
	}
	w.pending = nil
	w.addTick(t)
	var ops []entity.Op
	if resync && sh.Ticks != w.held {
		snap := w.tables.Snapshot()
		if err := w.addTableUpdates(tables.Diff(w.client.Snapshot(), snap, w.modifiersOnMove(sh)), snap, sh); err != nil {
			return err
		}
		var err error
		if ops, err = w.mergeTimeResync(nil, sh); err != nil {
			return err
		}
		w.held = sh.Ticks
	}
	pe := w.synthesized(t, ops, sh, true, nil)
	b, err := pe.MarshalVT()
	if err != nil {
		return err
	}
	w.add(index.MsgPacketEntities, b)
	return w.packet(t)
}

func (l *Live) Stub() *StubInfo { return l.stub }

func (l *Live) Base() uint32 { return l.w.serverBase }

func (l *Live) Replay() uint32 { return l.replay }

func (l *Live) ServerTick() uint32 { return l.w.emitted(l.t) }

func (l *Live) AtEnd() bool { return l.replay >= l.w.ix.LastTick }

func (l *Live) Attach(handed uint32) error {
	if l.stub == nil {
		return errors.New("live: no stub written")
	}
	base := l.w.serverBase
	if handed < base || handed > base+l.stub.IdleTicks {
		return fmt.Errorf("live: handed server tick %d is outside the stub (%d..%d)", handed, base, base+l.stub.IdleTicks)
	}
	l.t = handed - base
	l.w.lastServer = handed
	l.needSync = true
	l.attachSync = true
	l.pendingRecs = nil
	l.pendingRecsTick = 0
	l.src.close()
	src, err := l.w.source(l.replay + 1)
	if err != nil {
		return err
	}
	l.src = src
	return nil
}

func (l *Live) take() (Record, error) {
	if len(l.cap.recs) != 1 || l.cap.recs[0].Kind != demofile.Packet {
		n := len(l.cap.recs)
		l.cap.recs = l.cap.recs[:0]
		return Record{}, fmt.Errorf("live: expected one packet, produced %d records", n)
	}
	r := l.cap.recs[0]
	l.cap.recs = l.cap.recs[:0]
	r.ServerTick = l.w.emitted(l.t)
	r.ReplayTick = l.replay
	return r, nil
}

func (l *Live) Next() (Record, bool, error) {
	if l.AtEnd() {
		return Record{}, false, nil
	}
	w := l.w
	next := w.emitted(l.t + 1)
	w.prune(next)
	fullSync := l.attachSync || w.clientHide != w.hide || w.fxPurge
	if l.needSync && fullSync {
		p := l.syncPrep
		l.syncPrep = nil
		if p == nil || p.tg == nil || p.to != l.replay+1 {
			var err error
			if p, err = l.PrepareSeek(l.replay + 1); err != nil {
				return Record{}, false, err
			}
		}
		if !l.noFlush && w.recreates(p.tg.State) {
			r, err := l.flush()
			l.syncPrep = p
			return r, err == nil, err
		}
		r, err := l.SeekPrepared(p, false, l.attachSync && !l.deltaSync)
		return r, err == nil, err
	}
	l.syncPrep = nil
	var recs []demofile.Record
	var err error
	if l.pendingRecs != nil && l.pendingRecsTick == l.replay+1 {
		recs = l.pendingRecs
		l.pendingRecs = nil
		l.pendingRecsTick = 0
	} else {
		l.pendingRecs = nil
		l.pendingRecsTick = 0
		recs, err = l.src.records(l.replay + 1)
		if err != nil {
			return Record{}, false, fmt.Errorf("replay tick %d: %w", l.replay+1, err)
		}
	}
	checkGone := !l.noFlush && w.watching(next)
	if err := w.tickRecords(l.t+1, l.replay+1, recs, checkGone); err != nil {
		if errors.Is(err, errNeedFlush) {
			l.pendingRecs = recs
			l.pendingRecsTick = l.replay + 1
			r, err := l.flush()
			return r, err == nil, err
		}
		return Record{}, false, fmt.Errorf("replay tick %d: %w", l.replay+1, err)
	}
	l.t++
	l.replay++
	l.needSync = false
	l.postFlushSync = false
	r, err := l.take()
	return r, err == nil, err
}

func (l *Live) flush() (Record, error) {
	w := l.w
	jump := w.flushTicks()
	if uint64(w.emitted(l.t))+uint64(jump) >= math.MaxInt32 {
		return Record{}, errors.New("live: no server ticks left for a flush")
	}
	l.t += jump
	if err := w.idle(l.t, l.replay, false); err != nil {
		return Record{}, err
	}
	w.gone = goneSet{}
	l.needSync = true
	l.flushes++
	r, err := l.take()
	r.Flush = true
	return r, err
}

// SeekFlush returns the flush record that must precede the seek to p, when the seek would
// re-create an entity the client may still hold a deferred destroy for.
func (l *Live) SeekFlush(p *PreparedSeek) (Record, bool, error) {
	if l.noFlush || p == nil || p.tg == nil {
		return Record{}, false, nil
	}
	l.w.prune(l.w.emitted(l.t + 1))
	if !l.w.recreates(p.tg.State) {
		return Record{}, false, nil
	}
	r, err := l.flush()
	return r, err == nil, err
}

func (l *Live) PostSeekFlush(prevReplay uint32) (Record, bool, error) {
	if l.noFlush || l.replay >= prevReplay || l.w.gone.len() == 0 {
		return Record{}, false, nil
	}
	r, err := l.flush()
	if err == nil {
		l.postFlushSync = true
	}
	return r, err == nil, err
}

func (l *Live) Flushes() uint64 { return l.flushes }

func (l *Live) Idle() (Record, error) {
	l.t++
	resync := l.postFlushSync
	if err := l.w.idle(l.t, l.replay, resync); err != nil {
		return Record{}, err
	}
	l.postFlushSync = false
	l.needSync = true
	return l.take()
}

func (l *Live) Seek(to uint32, snap, full bool) (Record, error) {
	p, err := l.PrepareSeek(to)
	if err != nil {
		return Record{}, err
	}
	return l.SeekPrepared(p, snap, full)
}

type PreparedSeek struct {
	to   uint32
	tg   *index.Target
	tmpl *protocol.CSVCMsg_PacketEntities
}

func (p *PreparedSeek) To() uint32 { return p.to }

func (l *Live) PrepareSeek(to uint32) (*PreparedSeek, error) {
	return l.w.prepare(to)
}

func (l *Live) SeekPrepared(p *PreparedSeek, snap, full bool) (Record, error) {
	if p == nil || p.tg == nil {
		return Record{}, errors.New("live: seek target missing or already used")
	}
	to := p.to
	l.syncPrep = nil
	l.pendingRecs = nil
	l.pendingRecsTick = 0
	l.needSync = false
	l.attachSync = false
	l.postFlushSync = false
	l.src.close()
	l.t++
	err := l.w.jumpTo(l.t, p, snap, full)
	p.tg = nil
	if err != nil {
		return Record{}, err
	}
	l.lineages++
	l.lineage = l.lineages
	l.replay = to
	src, err := l.w.source(to + 1)
	if err != nil {
		return Record{}, err
	}
	l.src = src
	return l.take()
}

func (l *Live) SetHide(m index.Mask) { l.w.setHide(m) }

func (l *Live) Hide() index.Mask { return l.w.hide }

func (l *Live) SetFxFilter(f particles.Filter) {
	l.w.fx = f
	l.w.fxPurge = true
}

func (l *Live) FxFilter() particles.Filter { return l.w.fx }

func (l *Live) Snapshot() *LiveSnapshot {
	w := l.w
	w.sgSentShared = true
	return &LiveSnapshot{T: l.t, Replay: l.replay, lastServer: w.lastServer, held: w.held,
		client: w.client.Snapshot(), parts: w.parts.Snapshot(), sounds: w.sounds.Snapshot(),
		snapHeld: w.snapHeld.Snapshot(), dormant: w.dormant.snapshot(), gone: w.gone.snapshot(),
		seekServer: w.seekServer,
		sought: w.sought, tmpl: w.tmpl, sgSent: w.sgSent, clientHide: w.clientHide,
		pending: w.pending, needSync: l.needSync, attachSync: l.attachSync,
		postFlushSync: l.postFlushSync, lineage: l.lineage}
}

type RewindBase struct {
	lineage uint64
	tg      *index.Target
}

const maxAdvance = 256

func (l *Live) PrepareRewind(s *LiveSnapshot) (*RewindBase, error) {
	if s == nil {
		return nil, errors.New("live: no snapshot")
	}
	tg, err := l.w.ix.StateAt(s.Replay)
	if err != nil {
		return nil, err
	}
	return &RewindBase{lineage: s.lineage, tg: tg}, nil
}

func (l *Live) Rewind(s *LiveSnapshot) error { return l.RewindFrom(s, nil) }

func (l *Live) RewindFrom(s *LiveSnapshot, base *RewindBase) error {
	w, ix := l.w, l.w.ix
	var tg *index.Target
	if base != nil && base.tg != nil && base.lineage == s.lineage && base.tg.Tick <= s.Replay && s.Replay-base.tg.Tick <= maxAdvance {
		tg = base.tg
		base.tg = nil
		if err := advanceTarget(ix, tg, s.Replay); err != nil {
			tg = nil
		}
	}
	if tg == nil {
		var err error
		if tg, err = ix.StateAt(s.Replay); err != nil {
			return err
		}
	}
	l.src.close()
	w.state, w.tables = tg.State, tg.Tables
	w.client = tables.Restore(s.client)
	w.clientBase = &index.Baselines{Schema: ix.Signon.Schema, Tables: w.client}
	w.parts = s.parts.Snapshot()
	w.sounds = s.sounds.Snapshot()
	w.snapHeld = s.snapHeld.Snapshot()
	w.dormant = s.dormant.snapshot()
	w.gone = s.gone.snapshot()
	w.seekServer, w.sought = s.seekServer, s.sought
	l.syncPrep = nil
	l.pendingRecs = nil
	l.pendingRecsTick = 0
	w.lastServer, w.held, w.tmpl, w.clientHide = s.lastServer, s.held, s.tmpl, s.clientHide
	w.sgSent = s.sgSent
	w.sgSentShared = true
	w.pending = s.pending
	l.t, l.replay, l.needSync, l.attachSync, l.postFlushSync, l.lineage = s.T, s.Replay, s.needSync, s.attachSync, s.postFlushSync, s.lineage
	src, err := w.source(l.replay + 1)
	if err != nil {
		return err
	}
	l.src = src
	return nil
}

func advanceTarget(ix *index.Index, tg *index.Target, to uint32) error {
	if to <= tg.Tick {
		return nil
	}
	src, err := openSource(ix, tg.Tick+1)
	if err != nil {
		return err
	}
	defer src.close()
	var dec entity.Decoder
	var scratch []byte
	want := func(kind int32) bool {
		return kind == index.MsgPacketEntities || kind == index.MsgUpdateStringTable || kind == index.MsgCreateStringTable
	}
	for r := tg.Tick + 1; r <= to; r++ {
		recs, err := src.records(r)
		if err != nil {
			return err
		}
		for _, rec := range recs {
			data, err := demofile.PacketData(rec.Payload)
			if err != nil {
				return err
			}
			err = demofile.ForEachMessage(data, want, &scratch, func(kind int32, payload []byte) error {
				if err := index.ApplyMessage(tg.State, tg.Tables, &dec, demofile.Message{Kind: kind, Data: payload}, &tg.ServerTick); err != nil {
					return fmt.Errorf("tick %d: %w", r, err)
				}
				return nil
			})
			if err != nil {
				return err
			}
		}
	}
	tg.Tick = to
	return nil
}

func (l *Live) Close() { l.src.close() }

func bindMatchClockField(cls *s2.Class, names ...string) matchClockField {
	for _, name := range names {
		p, ok := cls.PathOf(name)
		if !ok {
			continue
		}
		leaf, ok := cls.Serializer.Resolve(p)
		if ok && leaf.Dec != nil {
			return matchClockField{path: p, dec: leaf.Dec, ok: true}
		}
	}
	return matchClockField{}
}

func (l *Live) bindMatchClock() *matchClockBinding {
	b := &l.clockBind
	if b.bound {
		return b
	}
	b.bound = true
	b.classID = -1
	b.entIdx = -1
	if l.w == nil || l.w.ix == nil || l.w.ix.Signon == nil || l.w.ix.Signon.Schema == nil {
		return b
	}
	cls := l.w.ix.Signon.Schema.ClassesByNam["CCitadelGameRulesProxy"]
	if cls == nil || cls.Serializer == nil {
		return b
	}
	b.classID = cls.ID
	b.gameState = bindMatchClockField(cls, "m_pGameRules.m_eGameState", "m_eGameState")
	b.gameStart = bindMatchClockField(cls, "m_pGameRules.m_flGameStartTime", "m_flGameStartTime")
	b.totalPaused = bindMatchClockField(cls, "m_pGameRules.m_nTotalPausedTicks", "m_nTotalPausedTicks")
	b.gamePaused = bindMatchClockField(cls, "m_pGameRules.m_bGamePaused", "m_bGamePaused")
	b.pauseStart = bindMatchClockField(cls, "m_pGameRules.m_nPauseStartTick", "m_nPauseStartTick")
	return b
}

func decodeClockInt32(f *entity.Fields, cf matchClockField) (int32, bool) {
	if !cf.ok {
		return 0, false
	}
	v, ok := f.Get(cf.path)
	if !ok {
		return 0, false
	}
	switch cf.dec.Kind {
	case s2.DVarint32:
		x, ok := v.Uvarint()
		if !ok {
			return 0, false
		}
		u := uint32(x)
		return int32(u>>1) ^ -int32(u&1), true
	case s2.DUvarint32, s2.DSimTime, s2.DAbilitySlot:
		x, ok := v.Uvarint()
		if !ok {
			return 0, false
		}
		return int32(x), true
	case s2.DFixed8Signed:
		return int32(int8(v.Bits())), true
	case s2.DFixed8:
		return int32(uint8(v.Bits())), true
	}
	return 0, false
}

// MatchClock computes the source replay's exact Deadlock match clock at l.replay from
// w.state's uncorrupted CCitadelGameRulesProxy fields, immune to client ResetGamePausedTicks.
func (l *Live) MatchClock() (replayTick uint32, seconds float32, paused bool, preGame bool, ok bool) {
	if l.w == nil || l.w.state == nil || l.w.ix == nil || l.w.ix.Signon == nil || l.w.ix.Signon.Schema == nil {
		return 0, 0, false, false, false
	}
	interval := float64(l.w.ix.Signon.Schema.TickInterval)
	if !(interval > 0.001 && interval < 0.2) {
		return 0, 0, false, false, false
	}
	b := l.bindMatchClock()
	if b.classID < 0 || !b.gameState.ok || !b.gameStart.ok {
		return 0, 0, false, false, false
	}
	ents := l.w.state.Ents
	var rules *entity.Entity
	if b.entIdx >= 0 && int(b.entIdx) < len(ents) {
		if e := ents[b.entIdx]; e != nil && e.Class != nil && e.Class.ID == b.classID {
			rules = e
		}
	}
	if rules == nil {
		for i, e := range ents {
			if e != nil && e.Class != nil && e.Class.ID == b.classID {
				b.entIdx = int32(i)
				rules = e
				break
			}
		}
	}
	if rules == nil || rules.Load() != nil || rules.Fields == nil {
		return 0, 0, false, false, false
	}
	gameState, _ := decodeClockInt32(rules.Fields, b.gameState)
	if gameState < 6 {
		return l.replay, 0, false, true, true
	}
	startVal, hasStart := rules.Fields.Get(b.gameStart.path)
	if !hasStart {
		return 0, 0, false, false, false
	}
	gameStart := float64(startVal.Float32())
	if math.IsNaN(gameStart) || math.IsInf(gameStart, 0) {
		return 0, 0, false, false, false
	}
	totalPaused, _ := decodeClockInt32(rules.Fields, b.totalPaused)
	gamePaused := false
	if b.gamePaused.ok {
		if v, has := rules.Fields.Get(b.gamePaused.path); has {
			gamePaused = v.Bits() != 0
		}
	}
	pauseStart, _ := decodeClockInt32(rules.Fields, b.pauseStart)
	origServerTick := int64(l.replay) + int64(l.w.offset)
	effectiveTick := origServerTick
	if gamePaused && pauseStart > 0 && int64(pauseStart) <= origServerTick {
		effectiveTick = int64(pauseStart)
		paused = true
	}
	sec := float64(effectiveTick-int64(totalPaused))*interval - gameStart
	if math.IsNaN(sec) || math.IsInf(sec, 0) {
		return 0, 0, false, false, false
	}
	return l.replay, float32(sec), paused, false, true
}
