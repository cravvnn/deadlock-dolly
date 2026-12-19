// Package stream runs a live replay session: it produces framed demo records into the
// shared memory ring a game-side DollyStreamBuffer reads, keeps a short history of what
// the client may still hold, and applies control commands (seek, play, pause, step, loop,
// filter, export).
//
// Ownership of server ticks: every record carries the next server tick after the last one
// produced, and delta_from is the server tick the client holds. On a seek the session
// discards every record the client has not claimed, rewinds to the state after the last
// claimed record (handed_server_tick) and emits the seek diff at handed_server_tick + 1
// with delta_from = handed_server_tick. The client never invents server ticks.
package stream

import (
	"errors"
	"fmt"
	"math"
	"sync"
	"time"

	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/ipc"
	"dolly/replay_server/internal/microdemo"
	"dolly/replay_server/internal/particles"
)

// Options configure a session.
type Options struct {
	// Lead is the number of unread records kept in the ring while playing.
	Lead int
	// IdleLead is the unread record cap kept while paused (or at end); 0 uses Lead.
	IdleLead int
	// History bounds the records kept for rewinding; Lead must not exceed it.
	History int
}

// DefaultOptions keep a 32-record playing lead (absorbing high demo_timescale bursts during
// startup pre-show and 4x fast-forward without stalling), an 8-record paused idle lead
// (covering a flush + seek + 3 settle ticks + CDemoPlayer's 4-tick lookahead peek without
// piling up a long idle tail before Play), and 64 records of history for seek rewinds.
var DefaultOptions = Options{Lead: 32, IdleLead: 8, History: 64}

// StripMessages are the packet messages a live stream never carries: raw player input.
var StripMessages = map[int32]bool{index.MsgUserCmds: true}

type histEntry struct {
	end      uint64
	server   uint32
	replay   uint32
	demoTick uint32
	flags    uint32
	snap     *microdemo.LiveSnapshot
}

// Session is one live stream.
type Session struct {
	mu   sync.Mutex
	ix   *index.Index
	live *microdemo.Live
	ring *ipc.Ring
	opt  Options

	attached bool
	// handed is the state after the last record the client claimed.
	handed histEntry
	hist   []histEntry

	playing   bool
	rate      float64
	stepQueue uint32
	export    bool
	loop      struct {
		in, out uint32
		enabled bool
		// armed is false while the playhead was put at or past out by a seek (or when the
		// loop was enabled there): playback then runs on without looping until a seek to
		// before out re-arms it.
		armed bool
	}
	pendingSeek *seekReq
	// names resolves particle systems for fx_list.
	names particles.Names
	// seeking marks FlagSeeking set by a discard; the command that set it clears it once the
	// ring holds the records that follow.
	seeking    bool
	seq, epoch uint32
	seekSeq    uint32
	nextDemo   uint32
	lastErr    string
	stats      struct {
		records, seeks, discarded, loops uint64
		lastSeekMs                       float64
	}
}

type seekReq struct {
	tick uint32
	snap bool
	full bool
	seq  uint32
}

// New starts a session on a ring. The stub must already be written.
func New(ix *index.Index, live *microdemo.Live, ring *ipc.Ring, opt Options) (*Session, error) {
	if opt.Lead <= 0 || opt.History < opt.Lead+1 {
		return nil, errors.New("stream: history must exceed the lead")
	}
	if live.Stub() == nil {
		return nil, errors.New("stream: no stub written")
	}
	return &Session{ix: ix, live: live, ring: ring, opt: opt, rate: 1}, nil
}

func timeBits(ix *index.Index, tick uint32) uint32 {
	return math.Float32bits(float32(float64(tick) * float64(ix.Signon.Schema.TickInterval)))
}

// write frames one record and appends it to the ring.
func (s *Session) write(r microdemo.Record, flags uint32) error {
	demoTick := s.nextDemo
	frame := ipc.Frame(nil, r.Kind, demoTick, r.Payload)
	env := ipc.Envelope{ServerTick: r.ServerTick, ReplayTick: r.ReplayTick,
		ReplayTimeBits: timeBits(s.ix, r.ReplayTick), SeekSeq: s.seekSeq, Flags: flags}
	end, err := s.ring.Write(env, frame)
	if err != nil {
		return err
	}
	s.nextDemo++
	s.hist = append(s.hist, histEntry{end: end, server: r.ServerTick, replay: r.ReplayTick,
		demoTick: demoTick, flags: flags, snap: s.live.Snapshot()})
	s.stats.records++
	return nil
}

// roomFor reports whether the ring can take another record without blocking. Records are
// small except seek diffs, which are bounded well under the ring size.
func (s *Session) roomFor() bool {
	return s.ring.Capacity()-s.ring.Unread() > s.ring.Capacity()/4 && len(s.hist) < s.opt.History
}

func (s *Session) onlyIdleQueued() bool {
	if len(s.hist) == 0 {
		return false
	}
	for _, h := range s.hist {
		if h.flags&ipc.RecordIdle == 0 {
			return false
		}
	}
	return true
}

func (s *Session) hasLoopQueued() bool {
	for _, h := range s.hist {
		if h.flags&ipc.RecordLoop != 0 {
			return true
		}
	}
	return false
}

// collect moves records the client has claimed out of the history.
func (s *Session) collect() {
	rp := s.ring.ReadPos()
	n := 0
	for n < len(s.hist) && s.hist[n].end <= rp {
		n++
	}
	if n > 0 {
		s.handed = s.hist[n-1]
		s.hist = append(s.hist[:0], s.hist[n:]...)
	}
	// A stall record the client synthesized moved the demo clock forward; keep record
	// ticks ahead of it so the player's tick gate paces them.
	if d := s.ring.HandedDemoTick(); d != ipc.NoTick && d+1 > s.nextDemo && len(s.hist) == 0 {
		s.nextDemo = d + 1
	}
}

// prepareRewind builds, while the client still reads queued records, the replay state of
// the last record it claimed, so the rewind after the discard only plays it forward over
// the records claimed meanwhile. It returns nil when nothing is queued.
func (s *Session) prepareRewind() *microdemo.RewindBase {
	s.collect()
	if len(s.hist) == 0 || s.handed.snap == nil {
		return nil
	}
	base, err := s.live.PrepareRewind(s.handed.snap)
	if err != nil {
		return nil
	}
	return base
}

// beginSeeking sets FlagSeeking: the client waits on the empty ring rather than handing the
// engine a stall record. endSeeking clears it.
func (s *Session) beginSeeking() {
	s.seeking = true
	s.ring.SetFlags(ipc.FlagSeeking)
}

func (s *Session) endSeeking() {
	if s.seeking {
		s.seeking = false
		s.ring.ClearFlags(ipc.FlagSeeking)
	}
}

// rewind discards every unread record and returns the stream to the last claimed one.
func (s *Session) rewind(seq uint32) error {
	return s.rewindFrom(seq, s.prepareRewind())
}

// rewindFrom is rewind with a base from prepareRewind (nil rebuilds the state). The ring is
// empty from the discard until the caller writes again, so FlagSeeking is set first.
func (s *Session) rewindFrom(seq uint32, base *microdemo.RewindBase) error {
	if s.attached {
		s.beginSeeking()
	}
	rp := s.ring.Discard(seq)
	keep := 0
	for keep < len(s.hist) && s.hist[keep].end <= rp {
		keep++
	}
	if keep > 0 {
		s.handed = s.hist[keep-1]
	}
	dropped := len(s.hist) - keep
	s.hist = s.hist[:0]
	if dropped == 0 {
		return nil
	}
	s.stats.discarded += uint64(dropped)
	s.nextDemo = s.handed.demoTick + 1
	if d := s.ring.HandedDemoTick(); d != ipc.NoTick && d+1 > s.nextDemo {
		s.nextDemo = d + 1
	}
	return s.live.RewindFrom(s.handed.snap, base)
}

// tryAttach completes the swap handshake once the game publishes it.
func (s *Session) tryAttach() error {
	if s.attached || s.ring.Flags()&ipc.FlagStreamAttached == 0 {
		return nil
	}
	off, demoTick := s.ring.Attach()
	stub := s.live.Stub()
	handed := stub.Base
	if m, ok := stub.HandedAt(off); ok && off > 0 {
		handed = m.ServerTick
		demoTick = m.Tick
	} else if demoTick != ipc.NoTick && demoTick <= stub.IdleTicks {
		handed = stub.Base + demoTick
	} else {
		demoTick = 0
	}
	if err := s.live.Attach(handed); err != nil {
		return err
	}
	s.attached = true
	s.nextDemo = demoTick + 1
	s.handed = histEntry{end: s.ring.ReadPos(), server: handed, replay: s.live.Replay(),
		demoTick: demoTick, snap: s.live.Snapshot()}
	if p := s.pendingSeek; p != nil {
		s.pendingSeek = nil
		if _, err := s.seekLocked(p.tick, p.snap, p.full, p.seq, ipc.RecordSeek); err != nil {
			return err
		}
		if _, err := s.fillLeadLocked(); err != nil {
			return err
		}
	}
	return nil
}

// Pump advances the session: attach, collect claimed records and keep the lead full. It
// returns the number of records written.
func (s *Session) Pump() (int, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	defer s.endSeeking()
	if err := s.tryAttach(); err != nil {
		s.lastErr = err.Error()
		return 0, err
	}
	if !s.attached {
		return 0, nil
	}
	return s.fillLeadLocked()
}

// fillLeadLocked collects claimed records and writes records until the lead is full:
// queued steps, then replay ticks while playing, or idle keepalives while paused or at the
// end. Commands that discard or add records call it before returning, so the client never
// polls an empty ring while the 1 ms pump catches up.
func (s *Session) fillLeadLocked() (int, error) {
	if !s.attached {
		return 0, nil
	}
	s.collect()
	n := 0
	for s.roomFor() {
		step := s.stepQueue > 0
		paused := !step && (!s.playing || s.live.AtEnd())
		lead := s.opt.Lead
		if paused && s.opt.IdleLead > 0 && s.opt.IdleLead < lead {
			lead = s.opt.IdleLead
		}
		if !step && (s.export || len(s.hist) >= lead) {
			break
		}
		if paused {
			// Wait for the first play/seek/step after attach (while CDemoPlayer is still
			// paused on the stub) so the opening record is always the attach sync.
			if s.stats.records == 0 {
				break
			}
			r, err := s.live.Idle()
			if err != nil {
				s.lastErr = err.Error()
				return n, err
			}
			if err := s.write(r, ipc.RecordIdle); err != nil {
				s.lastErr = err.Error()
				return n, err
			}
			n++
			continue
		}
		wrote, err := s.advance(step)
		if err != nil {
			s.lastErr = err.Error()
			return n, err
		}
		if !wrote {
			break
		}
		if step {
			s.stepQueue--
		}
		n++
	}
	return n, nil
}

// advance writes the next tick, looping or stopping at the end.
func (s *Session) advance(step bool) (bool, error) {
	flags := uint32(0)
	if step {
		flags |= ipc.RecordStep
	}
	cur := s.live.Replay()
	// Steps (frame-stepping and lock-step export) always cross out linearly.
	if s.loop.enabled && s.loop.armed && !step && !s.export && cur >= s.loop.out {
		s.stats.loops++
		_, err := s.seekLocked(s.loop.in, true, false, s.seekSeq, flags|ipc.RecordLoop|ipc.RecordSeek)
		return err == nil, err
	}
	r, ok, err := s.live.Next()
	if err == nil && ok && r.Flush {
		// A flush record clears the client's deferred destroys before the tick that would
		// re-create a deleted entity; the tick follows as the next record.
		if err := s.write(r, ipc.RecordIdle); err != nil {
			return false, err
		}
		r, ok, err = s.live.Next()
	}
	if err != nil {
		return false, err
	}
	if !ok {
		s.ring.SetFlags(ipc.FlagAtEnd)
		s.stepQueue = 0
		return false, nil
	}
	s.ring.ClearFlags(ipc.FlagAtEnd)
	return true, s.write(r, flags)
}

// SeekResult reports an applied seek.
type SeekResult struct {
	Seq        uint32 `json:"seq"`
	ReplayTick uint32 `json:"replay_tick"`
	ServerTick uint32 `json:"server_tick"`
	DeltaFrom  uint32 `json:"delta_from"`
	// DemoTick is the demo tick the seek record is framed at.
	DemoTick uint32 `json:"demo_tick"`
	// Full marks a non-delta entity frame; DeltaFrom is then the tick the client held.
	Full bool `json:"full,omitempty"`
	// Flushed marks a seek preceded by a flush record (see microdemo.Live.SeekFlush).
	Flushed bool `json:"flushed,omitempty"`
	// PostFlushed marks a backward seek followed by a post-seek flush record that drains
	// deferred destroys at the seek boundary before playback resumes.
	PostFlushed bool    `json:"post_flushed,omitempty"`
	PlanMs      float64 `json:"plan_ms"`
	Bytes       int     `json:"bytes"`
}

// seekLocked emits a seek record. A seek from a command first discards unread records; a
// loop jump is produced in order and keeps them. full sends a non-delta entity frame.
//
// The replay states a seek needs (the target, and the state of the record the client last
// claimed) are built before the discard, while the client still reads the queued records,
// so the ring stays empty only for the encode of the seek record. FlagSeeking covers that
// gap and stays set until the caller has refilled the lead.
func (s *Session) seekLocked(tick uint32, snap, full bool, seq uint32, flags uint32) (*SeekResult, error) {
	t0 := time.Now()
	var prep *microdemo.PreparedSeek
	var err error
	if flags&ipc.RecordLoop == 0 {
		var base *microdemo.RewindBase
		var wg sync.WaitGroup
		wg.Add(1)
		go func() {
			defer wg.Done()
			base = s.prepareRewind()
		}()
		prep, err = s.live.PrepareSeek(tick)
		wg.Wait()
		if err != nil {
			return nil, err
		}
		if err := s.rewindFrom(seq, base); err != nil {
			return nil, err
		}
	} else if prep, err = s.live.PrepareSeek(tick); err != nil {
		return nil, err
	}
	prevReplay := s.live.Replay()
	// A seek that re-creates an entity the client deleted moments ago is preceded by a
	// flush record, which lets the client's deferred destroys expire first.
	fr, flushed, err := s.live.SeekFlush(prep)
	if err != nil {
		return nil, err
	}
	if flushed {
		if err := s.write(fr, ipc.RecordIdle); err != nil {
			return nil, err
		}
	}
	from := s.live.ServerTick()
	r, err := s.live.SeekPrepared(prep, snap, full)
	if err != nil {
		return nil, err
	}
	s.seekSeq = seq
	if err := s.write(r, flags); err != nil {
		return nil, err
	}
	demoTick := s.hist[len(s.hist)-1].demoTick
	// Drain deferred destroys produced by a backward seek right at the seek boundary
	// (flushing target particles at the post-flush curtime) so forward playback never hits
	// a mid-playback +5 s curtime flush jump that expires ragdolls and hitches players/FX.
	postFlushed := false
	if pf, ok, err := s.live.PostSeekFlush(prevReplay); err != nil {
		return nil, err
	} else if ok {
		if err := s.write(pf, ipc.RecordIdle); err != nil {
			return nil, err
		}
		postFlushed = true
	}
	if flags&ipc.RecordLoop == 0 {
		// A command seek arms the loop by position; a loop jump stays armed.
		s.loop.armed = r.ReplayTick < s.loop.out
	}
	s.stats.seeks++
	ms := float64(time.Since(t0).Microseconds()) / 1000
	s.stats.lastSeekMs = ms
	s.ring.ClearFlags(ipc.FlagAtEnd)
	return &SeekResult{Seq: seq, ReplayTick: r.ReplayTick, ServerTick: r.ServerTick, DeltaFrom: from,
		DemoTick: demoTick, Full: full, Flushed: flushed, PostFlushed: postFlushed, PlanMs: ms, Bytes: len(r.Payload)}, nil
}

// fresh applies Collab ordering: requests carrying a seq must be newer than the last one
// applied in the same epoch, and an older epoch is ignored.
func (s *Session) fresh(req *ipc.Request) bool {
	if req.Seq == 0 && req.Epoch == 0 {
		return true
	}
	if req.Epoch < s.epoch || req.Epoch == s.epoch && req.Seq != 0 && req.Seq <= s.seq {
		return false
	}
	s.epoch = req.Epoch
	if req.Seq != 0 {
		s.seq = req.Seq
	}
	return true
}

// Handle applies one control request.
func (s *Session) Handle(req *ipc.Request, info any) *ipc.Reply {
	s.mu.Lock()
	defer s.mu.Unlock()
	defer s.endSeeking()
	rep := &ipc.Reply{OK: true, Op: req.Op, Seq: req.Seq}
	fail := func(err error) *ipc.Reply {
		rep.OK, rep.Error = false, err.Error()
		s.lastErr = rep.Error
		return rep
	}
	switch req.Op {
	case ipc.OpStatus, ipc.OpOpen, ipc.OpClose, ipc.OpFxList:
	default:
		if !s.fresh(req) {
			rep.Stale = true
			rep.Status = s.statusLocked()
			return rep
		}
	}
	if err := s.tryAttach(); err != nil {
		return fail(err)
	}
	if s.attached {
		s.collect()
	}
	// refill marks commands after which the lead is written before replying: the seek,
	// step or filter record followed by ticks (playing) or idle keepalives (paused), so
	// CDemoPlayer's lookahead reads them at once when the player resumes.
	refill := false
	switch req.Op {
	case ipc.OpOpen:
		rep.Info = info
	case ipc.OpStatus:
	case ipc.OpClose:
		s.ring.SetFlags(ipc.FlagClosing)
	case ipc.OpSeek:
		if req.ReplayTick == nil {
			return fail(errors.New("seek: replay_tick is required"))
		}
		snap := req.Snap == nil || *req.Snap
		tick := min(*req.ReplayTick, s.ix.LastTick)
		if !s.attached {
			s.pendingSeek = &seekReq{tick: tick, snap: snap, full: req.Full, seq: req.Seq}
			rep.Pending = true
			break
		}
		res, err := s.seekLocked(tick, snap, req.Full, req.Seq, ipc.RecordSeek)
		if err != nil {
			return fail(err)
		}
		rep.Seek = res
		refill = true
	case ipc.OpPlay:
		wasPlaying := s.playing
		s.playing = true
		if req.Rate > 0 {
			s.rate = req.Rate
		}
		s.ring.ClearFlags(ipc.FlagPaused)
		if !wasPlaying && s.attached && s.onlyIdleQueued() {
			if err := s.rewind(req.Seq); err != nil {
				return fail(err)
			}
		}
		refill = true
	case ipc.OpPause:
		s.playing = false
		s.stepQueue = 0
		s.ring.SetFlags(ipc.FlagPaused)
		if s.attached {
			// Paused means nothing speculative is queued.
			if err := s.rewind(req.Seq); err != nil {
				return fail(err)
			}
		}
		refill = true
	case ipc.OpStep:
		n := req.Count
		if n == 0 {
			n = 1
		}
		if n > 1024 {
			return fail(errors.New("step: count must be at most 1024"))
		}
		if !s.attached {
			return fail(errors.New("step: the stream is not attached"))
		}
		if !s.playing && s.stepQueue == 0 && s.onlyIdleQueued() {
			if err := s.rewind(req.Seq); err != nil {
				return fail(err)
			}
		}
		s.stepQueue += n
		refill = true
	case ipc.OpSetLoop:
		enabled := req.Enabled == nil || *req.Enabled
		if enabled && (req.OutTick <= req.InTick || req.OutTick > s.ix.LastTick) {
			return fail(fmt.Errorf("set_loop: want in < out <= %d", s.ix.LastTick))
		}
		s.loop.enabled = enabled
		if !enabled {
			// Disabling keeps the region; nothing is written.
			break
		}
		s.loop.in, s.loop.out = req.InTick, req.OutTick
		handed := s.handedReplay()
		s.loop.armed = handed < req.OutTick
		if s.attached && (s.hasLoopQueued() || (s.playing && handed < req.OutTick && req.OutTick <= s.live.Replay())) {
			// The produced lead already runs past out or holds a stale loop jump: discard it
			// so playback honours the updated region cleanly.
			if err := s.rewind(req.Seq); err != nil {
				return fail(err)
			}
			refill = true
		}
	case ipc.OpSetFilter:
		if req.HideMask == nil || *req.HideMask > 0xff {
			return fail(errors.New("set_filter: hide_mask must be 0..255"))
		}
		mask := index.Mask(*req.HideMask) &^ index.Preserve
		if mask == s.live.Hide() {
			break
		}
		s.live.SetHide(mask)
		if s.attached {
			// Re-send the current tick under the new filter, without snapping.
			res, err := s.seekLocked(s.handedReplay(), false, false, req.Seq, ipc.RecordSeek|ipc.RecordFilter)
			if err != nil {
				return fail(err)
			}
			rep.Seek = res
			refill = true
		}
	case ipc.OpSetFxFilter:
		if len(req.Hidden) > particles.MaxHidden {
			return fail(fmt.Errorf("set_fx_filter: at most %d hidden systems", particles.MaxHidden))
		}
		f := particles.NewFilter(req.HideAll != nil && *req.HideAll, req.Hidden, req.Solo)
		if f.Equal(s.live.FxFilter()) {
			break
		}
		s.live.SetFxFilter(f)
		if s.attached {
			// Re-send the current tick: the seek tears down what the filter now hides and
			// re-creates what it now shows, without snapping entities.
			res, err := s.seekLocked(s.handedReplay(), false, false, req.Seq, ipc.RecordSeek|ipc.RecordFilter)
			if err != nil {
				return fail(err)
			}
			rep.Seek = res
			refill = true
		}
	case ipc.OpFxList:
		tick := s.handedReplay()
		if req.ReplayTick != nil {
			tick = min(*req.ReplayTick, s.ix.LastTick)
		}
		rep.Fx = s.fxListLocked(tick)
	case ipc.OpSetExport:
		enabled := req.Enabled != nil && *req.Enabled
		s.export = enabled
		if enabled {
			s.ring.SetFlags(ipc.FlagLockstepExport)
			if s.attached {
				if err := s.rewind(req.Seq); err != nil {
					return fail(err)
				}
			}
		} else {
			s.ring.ClearFlags(ipc.FlagLockstepExport)
		}
	default:
		return fail(fmt.Errorf("unknown op %q", req.Op))
	}
	if refill {
		if _, err := s.fillLeadLocked(); err != nil {
			return fail(err)
		}
	}
	rep.Status = s.statusLocked()
	return rep
}

// FxList is the reply of fx_list.
type FxList struct {
	Tick    uint32                  `json:"tick"`
	HideAll bool                    `json:"hide_all"`
	Solo    uint64                  `json:"solo"`
	Hidden  []uint64                `json:"hidden"`
	Items   []particles.CatalogItem `json:"items"`
}

func (s *Session) fxListLocked(tick uint32) *FxList {
	f := s.live.FxFilter()
	return &FxList{Tick: tick, HideAll: f.HideAll, Solo: f.Solo, Hidden: f.HiddenList(),
		Items: s.ix.Particles.Catalog(tick, particles.Linger, s.names, f)}
}

// SetNames sets the effect paths fx_list resolves resource ids with.
func (s *Session) SetNames(n particles.Names) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.names = n
}

func (s *Session) handedReplay() uint32 {
	if len(s.hist) > 0 {
		return s.handed.replay
	}
	return s.live.Replay()
}

// Status is the session state reported to the client.
type Status struct {
	Attached         bool    `json:"attached"`
	Playing          bool    `json:"playing"`
	Export           bool    `json:"export"`
	AtEnd            bool    `json:"at_end"`
	Rate             float64 `json:"rate"`
	HandedServerTick uint32  `json:"handed_server_tick"`
	HandedReplayTick uint32  `json:"handed_replay_tick"`
	ProducedServer   uint32  `json:"produced_server_tick"`
	ProducedReplay   uint32  `json:"produced_replay_tick"`
	Unread           int     `json:"unread_records"`
	UnreadBytes      uint64  `json:"unread_bytes"`
	ReadPos          uint64  `json:"read_pos"`
	WritePos         uint64  `json:"write_pos"`
	Generation       uint64  `json:"ring_generation"`
	Seq              uint32  `json:"seq"`
	Epoch            uint32  `json:"epoch"`
	SeekSeq          uint32  `json:"seek_seq"`
	HideMask         uint32  `json:"hide_mask"`
	LoopEnabled      bool    `json:"loop_enabled"`
	LoopIn           uint32  `json:"loop_in"`
	LoopOut          uint32  `json:"loop_out"`
	LoopArmed        bool    `json:"loop_armed"`
	StepQueue        uint32  `json:"step_queue"`
	PendingSeek      bool    `json:"pending_seek"`
	Records          uint64  `json:"records"`
	Seeks            uint64  `json:"seeks"`
	Discarded        uint64  `json:"discarded"`
	Loops            uint64  `json:"loops"`
	LastSeekMs       float64 `json:"last_seek_ms"`
	Flushes          uint64  `json:"flushes"`
	Stalls           uint32  `json:"stalls"`
	ShortReads       uint32  `json:"short_reads"`
	RefusedSeeks     uint32  `json:"refused_seeks"`
	UnexpectedCalls  uint32  `json:"unexpected_calls"`
	LastError        string  `json:"last_error,omitempty"`
	FxHideAll        bool    `json:"fx_hide_all"`
	FxHidden         int     `json:"fx_hidden"`
	FxSolo           uint64  `json:"fx_solo"`
}

func (s *Session) statusLocked() *Status {
	st := &Status{Attached: s.attached, Playing: s.playing, Export: s.export, Rate: s.rate,
		AtEnd: s.ring.Flags()&ipc.FlagAtEnd != 0, Unread: len(s.hist), UnreadBytes: s.ring.Unread(),
		ReadPos: s.ring.ReadPos(), WritePos: s.ring.WritePos(), Generation: s.ring.Generation(),
		Seq: s.seq, Epoch: s.epoch, SeekSeq: s.seekSeq, HideMask: uint32(s.live.Hide()),
		LoopEnabled: s.loop.enabled, LoopIn: s.loop.in, LoopOut: s.loop.out, LoopArmed: s.loop.armed, StepQueue: s.stepQueue,
		PendingSeek: s.pendingSeek != nil, Records: s.stats.records, Seeks: s.stats.seeks,
		Discarded: s.stats.discarded, Loops: s.stats.loops, LastSeekMs: s.stats.lastSeekMs, Flushes: s.live.Flushes(),
		Stalls: s.ring.StallCount(), ShortReads: s.ring.ShortReads(), RefusedSeeks: s.ring.RefusedSeeks(),
		UnexpectedCalls: s.ring.UnexpectedCalls(), LastError: s.lastErr}
	fx := s.live.FxFilter()
	st.FxHideAll, st.FxHidden, st.FxSolo = fx.HideAll, len(fx.Hidden), fx.Solo
	if s.attached {
		st.HandedServerTick, st.HandedReplayTick = s.handed.server, s.handed.replay
		st.ProducedServer, st.ProducedReplay = s.live.ServerTick(), s.live.Replay()
	}
	return st
}

// Status returns the session state.
func (s *Session) Status() *Status {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.attached {
		s.collect()
	}
	return s.statusLocked()
}
