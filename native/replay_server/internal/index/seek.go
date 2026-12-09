package index

import (
	"time"

	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/particles"
	"dolly/replay_server/internal/tables"
)

// Mirror is what the client holds: entities, string tables and particles.
type Mirror struct {
	State     *entity.State
	Tables    *tables.Snapshot
	Particles *particles.Client
}

// NewMirror returns a mirror of a client that has just applied a full frame of target.
func NewMirror(tg *Target, firstParticle uint32) *Mirror {
	return &Mirror{State: tg.State.Clone(), Tables: tg.Tables.Snapshot(), Particles: particles.NewClient(firstParticle)}
}

// SeekPlan is everything a seek sends: string-table updates, the entity delta and the
// particle teardown and re-emission.
type SeekPlan struct {
	Tick      uint32
	Target    *Target
	Tables    []tables.Update
	Entities  []entity.Op
	Particles *particles.Plan
	Timing    struct{ State, Diff, Tables, Particles, Total time.Duration }
}

// SeekOptions tune PlanSeek.
type SeekOptions struct {
	// Hide lists the masks whose classes the client never sees.
	Hide Mask
	// Snap bumps the interpolation frame of moved entities.
	Snap bool
	// TickRate converts particle ages to seconds.
	TickRate float32
	// Resend selects unchanged entity values to re-send (e.g. time fields after a shift change).
	Resend entity.Resend
	// ResendTable selects string tables whose entries must all be re-sent on a shift change.
	ResendTable func(*tables.Table) bool
}

// PlanSeek plans the jump of mirror m to replay tick t and advances m to the result.
func (ix *Index) PlanSeek(m *Mirror, t uint32, opt SeekOptions) (*SeekPlan, error) {
	t0 := time.Now()
	p := &SeekPlan{Tick: t}
	tg, err := ix.StateAt(t)
	if err != nil {
		return nil, err
	}
	p.Target = tg
	t1 := time.Now()
	var keep func(*entity.Entity) bool
	if opt.Hide != 0 {
		keep = func(e *entity.Entity) bool { return !ix.Masks.Hidden(e.Class.ID, opt.Hide) }
	}
	var next *entity.State
	if p.Entities, next, err = entity.DiffMirror(m.State, tg.State, entity.DiffOptions{Keep: keep, Snap: opt.Snap, Resend: opt.Resend}); err != nil {
		return nil, err
	}
	t2 := time.Now()
	snap := tg.Tables.Snapshot()
	p.Tables = tables.Diff(m.Tables, snap, opt.ResendTable)
	t3 := time.Now()
	rate := opt.TickRate
	if rate == 0 {
		rate = 64
	}
	if p.Particles, err = m.Particles.PlanSeek(ix.Particles, t, rate); err != nil {
		return nil, err
	}
	t4 := time.Now()
	m.State = next
	m.Tables = snap
	p.Timing.State, p.Timing.Diff, p.Timing.Tables, p.Timing.Particles = t1.Sub(t0), t2.Sub(t1), t3.Sub(t2), t4.Sub(t3)
	p.Timing.Total = time.Since(t0)
	return p, nil
}
