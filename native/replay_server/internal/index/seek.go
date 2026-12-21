package index

import (
	"time"

	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/particles"
	"dolly/replay_server/internal/tables"
)

type Mirror struct {
	State     *entity.State
	Tables    *tables.Snapshot
	Particles *particles.Client
}

func NewMirror(tg *Target, firstParticle uint32) *Mirror {
	return &Mirror{State: tg.State.Clone(), Tables: tg.Tables.Snapshot(), Particles: particles.NewClient(firstParticle)}
}

type SeekPlan struct {
	Tick      uint32
	Target    *Target
	Tables    []tables.Update
	Entities  []entity.Op
	Particles *particles.Plan
	Timing    struct{ State, Diff, Tables, Particles, Total time.Duration }
}

type SeekOptions struct {
	Hide Mask
	Snap bool
	TickRate float32
	Resend entity.Resend
	ResendTable func(*tables.Table) bool
}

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
