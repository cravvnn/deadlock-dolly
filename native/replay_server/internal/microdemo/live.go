package microdemo

import (
	"errors"
	"fmt"
	"math"
	"slices"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/particles"
	"dolly/replay_server/internal/rebase"
	"dolly/replay_server/internal/sounds"
	"dolly/replay_server/internal/tables"
)

// LiveOptions configure a live stream.
type LiveOptions struct {
	// Start is the replay tick the stub opens on.
	Start uint32
	// IdleTicks is the number of empty ticks after the stub's opening frame: the window in
	// which the game is paused and the stream buffer swapped in.
	IdleTicks uint32
	// Hide is the initial set of hidden class masks.
	Hide index.Mask
	// StripMessages lists packet message kinds never sent.
	StripMessages map[int32]bool
	// DeltaAttach syncs the client after the swap with a delta from the stub frame it last
	// read instead of a non-delta frame.
	DeltaAttach bool
	// NoFlush never emits flush records, leaving re-created entities to the client's
	// deferred destroys. Tests use it to reproduce the failure the flush prevents.
	NoFlush bool
}

// Record is one DEM_Packet of the live stream. Tick is the output tick; the session picks
// the demo tick written in the framing.
type Record struct {
	Kind       int32
	Tick       uint32
	ServerTick uint32
	ReplayTick uint32
	Payload    []byte
	// Flush marks a flush record: an idle record that only moves server time forward.
	Flush bool
}

// StubMark locates one record of the stub's idle window.
type StubMark struct {
	// End is the file offset just past the record.
	End        int64
	Tick       uint32
	ServerTick uint32
}

// StubInfo describes a written stub demo.
type StubInfo struct {
	Path string
	// Base is the server tick of output tick 0.
	Base      uint32
	IdleTicks uint32
	Bytes     int64
	// Marks lists the opening packet and every idle packet in file order.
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

// Live re-encodes the replay as a monotonic stream: a stub demo for playdemo, then one
// record per call. Records are deltas against what the client already holds.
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
	// deltaSync is LiveOptions.DeltaAttach.
	deltaSync bool
	noFlush   bool
	// lineage names the run of records since the last jump: two snapshots of one lineage
	// hold the replay state of contiguous playback, so one can be advanced to the other.
	lineage, lineages uint64
	// syncPrep is the prepared target of a sync that a flush record preceded.
	syncPrep *PreparedSeek
	// pendingRecs holds source records peeked for pendingRecsTick when a safety-net flush
	// ran before consuming them, so the next Next() replays that exact tick instead of
	// skipping it.
	pendingRecs     []demofile.Record
	pendingRecsTick uint32
	flushes         uint64
}

// LiveSnapshot is the client-side state after one record, used to rewind the stream when
// unread records are discarded.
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

// markingWriter writes the stub file and records where each packet ends.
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

// LiveBase returns the server tick the stream starts at: far enough past the replay's own
// server ticks that every seek moves time forward.
func LiveBase(ix *index.Index) uint32 {
	offset := ix.Keyframes[0].ServerTick - ix.Keyframes[0].Tick
	return max(ix.LastTick+offset+6400, 64000)
}

// NewLive prepares a stream. WriteStub must run before any record is produced.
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
	// Declare a multi-day length in the stub's CDemoFileInfo so CDemoPlayer never hits
	// m_nPlaybackTicks and triggers an internal Demo Skipping rewind once the session
	// runs past IdleTicks.
	const liveDeclaredTicks = 100_000_000
	w.opt = Options{Start: opt.Start, Ticks: opt.IdleTicks, DeclaredTicks: liveDeclaredTicks}
	return &Live{w: w, cap: &capture{}, replay: opt.Start, deltaSync: opt.DeltaAttach, noFlush: opt.NoFlush}, nil
}

// WriteStub writes the stub demo: signon, the opening frame at the start tick and the idle
// window, then DEM_Stop and DEM_FileInfo.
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

// idle writes output tick t with no entity changes (or, when resync is true after a
// post-seek flush, an in-place resync of ActiveModifiers and entity rebased times/pose
// ticks without tearing down live particles or sounds).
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

// Stub returns the written stub.
func (l *Live) Stub() *StubInfo { return l.stub }

// Base returns the server tick of output tick 0.
func (l *Live) Base() uint32 { return l.w.serverBase }

// Replay returns the replay tick of the last record produced.
func (l *Live) Replay() uint32 { return l.replay }

// ServerTick returns the server tick of the last record produced.
func (l *Live) ServerTick() uint32 { return l.w.emitted(l.t) }

// AtEnd reports whether the stream has produced the replay's last tick.
func (l *Live) AtEnd() bool { return l.replay >= l.w.ix.LastTick }

// Attach starts the stream after the stub record with server tick handed, the last one the
// game read before the swap.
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
	// Idle ticks shifted the client's server_tick ahead of the opening frame's w.held
	// (or attaching at tick 0 skipped idle tick 1's initial particle flush). Sync on the
	// first Next unless a Seek supersedes it. The sync is a non-delta frame: it does not
	// depend on which stub frame the client last applied before the buffer swap.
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

// Next produces the next replay tick. It returns false at the end of the replay.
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
	if !l.noFlush && w.watching(next) && w.recreatesIn(recs) {
		// Preserve recs so the next call resyncs and applies this exact tick in place.
		l.pendingRecs = recs
		l.pendingRecsTick = l.replay + 1
		r, err := l.flush()
		return r, err == nil, err
	}
	l.t++
	l.replay++
	l.needSync = false
	l.postFlushSync = false
	if err := w.tickRecords(l.t, l.replay, recs); err != nil {
		return Record{}, false, fmt.Errorf("replay tick %d: %w", l.replay, err)
	}
	r, err := l.take()
	return r, err == nil, err
}

// flush produces an idle record whose server tick is past every pending deferred destroy:
// the client drains its queue while the deleted slots are still empty. Entity times keep
// their old shift, so the next record re-syncs.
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
	w.gone = nil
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

// PostSeekFlush returns an idle flush record right after a backward seek that deleted
// entities (l.replay < prevReplay && len(w.gone) > 0). Draining their deferred destroys
// at the seek boundary (while also flushing w.pending particles at the post-flush curtime)
// ensures forward playback from l.replay never fires a mid-playback +5 s curtime flush
// jump that would expire client ragdolls and freeze/teardown player-tied FX.
func (l *Live) PostSeekFlush(prevReplay uint32) (Record, bool, error) {
	if l.noFlush || l.replay >= prevReplay || len(l.w.gone) == 0 {
		return Record{}, false, nil
	}
	r, err := l.flush()
	if err == nil {
		l.postFlushSync = true
	}
	return r, err == nil, err
}

// Flushes returns the number of flush records produced.
func (l *Live) Flushes() uint64 { return l.flushes }

// Idle produces one keepalive tick at the current replay tick: net_Tick and an empty
// entity delta (plus any pending post-seek particles), matching the stub's idle window so
// CDemoPlayer's lookahead stays fed while entities hold still. Right after PostSeekFlush,
// the first Idle resyncs entity timestamps and ActiveModifiers in place so the paused
// frame matches the post-flush curtime without tearing down live particles.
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

// Seek produces a record that moves the client to replay tick to. snap bumps the
// interpolation frame of moved entities so they do not slide. full sends a non-delta
// frame, which the client applies whatever frame it holds.
func (l *Live) Seek(to uint32, snap, full bool) (Record, error) {
	p, err := l.PrepareSeek(to)
	if err != nil {
		return Record{}, err
	}
	return l.SeekPrepared(p, snap, full)
}

// PreparedSeek is the replay state a seek moves to, built ahead of the seek record. It
// depends only on the replay, not on what the client holds, so a session builds it while
// the client still reads queued records and only then discards them.
type PreparedSeek struct {
	to   uint32
	tg   *index.Target
	tmpl *protocol.CSVCMsg_PacketEntities
}

// To returns the replay tick the seek moves to.
func (p *PreparedSeek) To() uint32 { return p.to }

// PrepareSeek builds the target of a seek to replay tick to. It does not change the stream
// and may run on another goroutine while nothing else uses the Live.
func (l *Live) PrepareSeek(to uint32) (*PreparedSeek, error) {
	return l.w.prepare(to)
}

// SeekPrepared is Seek to a prepared target. A prepared target is used at most once.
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

// SetHide changes the hidden class masks; the next Seek applies the difference.
func (l *Live) SetHide(m index.Mask) { l.w.setHide(m) }

// Hide returns the hidden class masks.
func (l *Live) Hide() index.Mask { return l.w.hide }

// SetFxFilter changes the particle systems withheld from the client. Later creates follow
// it at once; the next Seek destroys what it now hides (released particles included) and
// re-creates what it now shows.
func (l *Live) SetFxFilter(f particles.Filter) {
	l.w.fx = f
	l.w.fxPurge = true
}

// FxFilter returns the particle filter.
func (l *Live) FxFilter() particles.Filter { return l.w.fx }

// Snapshot captures the client-side state after the last record.
func (l *Live) Snapshot() *LiveSnapshot {
	w := l.w
	return &LiveSnapshot{T: l.t, Replay: l.replay, lastServer: w.lastServer, held: w.held,
		client: w.client.Snapshot(), parts: w.parts.Clone(), sounds: w.sounds.Clone(),
		snapHeld: w.snapHeld.Clone(), dormant: w.dormant.clone(), gone: w.gone.clone(),
		seekServer: w.seekServer,
		sought: w.sought, tmpl: w.tmpl, sgSent: slices.Clone(w.sgSent), clientHide: w.clientHide,
		pending: slices.Clone(w.pending), needSync: l.needSync, attachSync: l.attachSync,
		postFlushSync: l.postFlushSync, lineage: l.lineage}
}

// RewindBase is the replay state of a snapshot built ahead of a rewind.
type RewindBase struct {
	lineage uint64
	tg      *index.Target
}

// maxAdvance bounds the replay ticks a RewindBase is played forward to reach the snapshot a
// rewind lands on; further than this, rebuilding from a keyframe is as cheap.
const maxAdvance = 256

// PrepareRewind builds the replay state of snapshot s. A session builds it for the record
// the client last claimed, before discarding the rest; the client may claim a few more
// meanwhile, and RewindFrom plays the base forward to whichever record it lands on. It does
// not change the stream and may run on another goroutine while nothing else uses the Live.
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

// Rewind returns the stream to a snapshot: the records produced after it were discarded
// before the client read them.
func (l *Live) Rewind(s *LiveSnapshot) error { return l.RewindFrom(s, nil) }

// RewindFrom is Rewind starting from a prepared base when the base belongs to the same run
// of playback as s and is not past it; otherwise the state is rebuilt. A base is used at
// most once.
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
	w.parts = s.parts.Clone()
	w.sounds = s.sounds.Clone()
	w.snapHeld = s.snapHeld.Clone()
	w.dormant = s.dormant.clone()
	w.gone = s.gone.clone()
	w.seekServer, w.sought = s.seekServer, s.sought
	l.syncPrep = nil
	l.pendingRecs = nil
	l.pendingRecsTick = 0
	w.lastServer, w.held, w.tmpl, w.clientHide = s.lastServer, s.held, s.tmpl, s.clientHide
	w.sgSent = slices.Clone(s.sgSent)
	w.pending = slices.Clone(s.pending)
	l.t, l.replay, l.needSync, l.attachSync, l.postFlushSync, l.lineage = s.T, s.Replay, s.needSync, s.attachSync, s.postFlushSync, s.lineage
	src, err := w.source(l.replay + 1)
	if err != nil {
		return err
	}
	l.src = src
	return nil
}

// advanceTarget applies the replay's entity and string table messages of the ticks after
// tg.Tick up to and including to.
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
	var msgs []demofile.Message
	for r := tg.Tick + 1; r <= to; r++ {
		recs, err := src.records(r)
		if err != nil {
			return err
		}
		for _, rec := range recs {
			pkt := &protocol.CDemoPacket{}
			if err := pkt.UnmarshalVT(rec.Payload); err != nil {
				return err
			}
			if msgs, err = demofile.Messages(pkt.GetData(), msgs); err != nil {
				return err
			}
			for _, m := range msgs {
				if err := index.ApplyMessage(tg.State, tg.Tables, &dec, m, &tg.ServerTick); err != nil {
					return fmt.Errorf("tick %d: %w", r, err)
				}
			}
		}
	}
	tg.Tick = to
	return nil
}

// Close releases the replay reader.
func (l *Live) Close() { l.src.close() }
