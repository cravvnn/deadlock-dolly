package microdemo

import (
	"errors"
	"fmt"
	"math"
	"slices"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/particles"
	"dolly/replay_server/internal/rebase"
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
}

// Record is one DEM_Packet of the live stream. Tick is the output tick; the session picks
// the demo tick written in the framing.
type Record struct {
	Kind       int32
	Tick       uint32
	ServerTick uint32
	ReplayTick uint32
	Payload    []byte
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
	stub       *StubInfo
	needSync   bool
	attachSync bool
	// deltaSync is LiveOptions.DeltaAttach.
	deltaSync bool
}

// LiveSnapshot is the client-side state after one record, used to rewind the stream when
// unread records are discarded.
type LiveSnapshot struct {
	T, Replay  uint32
	lastServer uint32
	held       int32
	client     *tables.Snapshot
	parts      *particles.Client
	tmpl       *protocol.CSVCMsg_PacketEntities
	clientHide index.Mask
	pending    [][]byte
	needSync   bool
	attachSync bool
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
	w.opt = Options{Start: opt.Start, Ticks: opt.IdleTicks}
	return &Live{w: w, cap: &capture{}, replay: opt.Start, deltaSync: opt.DeltaAttach}, nil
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
	w.parts = particles.NewClient(0)
	for _, r := range ix.Particles.Recs {
		if r.Signon {
			w.parts.Adopt(r.Index)
		}
	}
	w.client = tables.Restore(ix.Signon.Tables)
	w.clientBase = &index.Baselines{Schema: ix.Signon.Schema, Tables: w.client}
	if err := w.loadTemplate(start); err != nil {
		return demofile.Header{}, err
	}
	if err := w.opening(start); err != nil {
		return demofile.Header{}, err
	}
	plan, err := w.parts.PlanSeek(ix.Particles, start, 1/ix.Signon.Schema.TickInterval)
	if err != nil {
		return demofile.Header{}, err
	}
	w.pending = plan.Messages()
	for t := uint32(1); t <= w.opt.Ticks; t++ {
		if err := w.idle(t, start); err != nil {
			return demofile.Header{}, err
		}
	}
	return w.finish(w.opt.Ticks)
}

// idle writes output tick t with no entity changes: net_Tick and an empty delta.
func (w *writer) idle(t, r uint32) error {
	w.pk.Reset()
	for _, m := range w.pending {
		w.add(particles.Kind, m)
	}
	w.pending = nil
	w.addTick(t)
	pe := w.synthesized(t, nil, w.shift(t, r), true, nil)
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
	if l.needSync {
		r, err := l.Seek(l.replay+1, false, l.attachSync && !l.deltaSync)
		return r, err == nil, err
	}
	l.t++
	l.replay++
	if err := l.w.tick(l.t, l.replay, l.src); err != nil {
		return Record{}, false, fmt.Errorf("replay tick %d: %w", l.replay, err)
	}
	r, err := l.take()
	return r, err == nil, err
}

// Idle produces one keepalive tick at the current replay tick: net_Tick and an empty
// entity delta (plus any pending post-seek particles), matching the stub's idle window so
// CDemoPlayer's lookahead stays fed while entities hold still.
func (l *Live) Idle() (Record, error) {
	l.t++
	if err := l.w.idle(l.t, l.replay); err != nil {
		return Record{}, err
	}
	l.needSync = true
	return l.take()
}

// Seek produces a record that moves the client to replay tick to. snap bumps the
// interpolation frame of moved entities so they do not slide. full sends a non-delta
// frame, which the client applies whatever frame it holds.
func (l *Live) Seek(to uint32, snap, full bool) (Record, error) {
	if to < l.w.ix.FirstTick {
		to = l.w.ix.FirstTick
	}
	if to > l.w.ix.LastTick {
		to = l.w.ix.LastTick
	}
	l.needSync = false
	l.attachSync = false
	l.src.close()
	l.t++
	if err := l.w.jump(l.t, to, snap, full); err != nil {
		return Record{}, err
	}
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

// Snapshot captures the client-side state after the last record.
func (l *Live) Snapshot() *LiveSnapshot {
	w := l.w
	return &LiveSnapshot{T: l.t, Replay: l.replay, lastServer: w.lastServer, held: w.held,
		client: w.client.Snapshot(), parts: w.parts.Clone(), tmpl: w.tmpl, clientHide: w.clientHide,
		pending: slices.Clone(w.pending), needSync: l.needSync, attachSync: l.attachSync}
}

// Rewind returns the stream to a snapshot: the records produced after it were discarded
// before the client read them.
func (l *Live) Rewind(s *LiveSnapshot) error {
	w, ix := l.w, l.w.ix
	tg, err := ix.StateAt(s.Replay)
	if err != nil {
		return err
	}
	l.src.close()
	w.state, w.tables = tg.State, tg.Tables
	w.client = tables.Restore(s.client)
	w.clientBase = &index.Baselines{Schema: ix.Signon.Schema, Tables: w.client}
	w.parts = s.parts.Clone()
	w.lastServer, w.held, w.tmpl, w.clientHide = s.lastServer, s.held, s.tmpl, s.clientHide
	w.pending = slices.Clone(s.pending)
	l.t, l.replay, l.needSync, l.attachSync = s.T, s.Replay, s.needSync, s.attachSync
	src, err := w.source(l.replay + 1)
	if err != nil {
		return err
	}
	l.src = src
	return nil
}

// Close releases the replay reader.
func (l *Live) Close() { l.src.close() }
