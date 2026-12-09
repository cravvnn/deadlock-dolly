package microdemo

import (
	"slices"
	"testing"

	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/s2"
)

func TestDormantSetSeek(t *testing.T) {
	trooper, prop := &s2.Class{ID: 7}, &s2.Class{ID: 9}
	state := func(ents ...*entity.Entity) *entity.State {
		st := &entity.State{Ents: make([]*entity.Entity, 16)}
		for _, e := range ents {
			st.Ents[e.Index] = e
		}
		return st
	}
	ent := func(i int32, c *s2.Class, serial uint32, active bool) *entity.Entity {
		return &entity.Entity{Index: i, Class: c, Serial: serial, Active: active}
	}
	d := dormantSet{
		1: {serial: 10, class: 7}, // re-created by the seek
		2: {serial: 20, class: 7}, // the target keeps it dormant
		3: {serial: 30, class: 7}, // the target holds another serial there
		4: {serial: 40, class: 9}, // nothing at the target
		5: {class: noDormantEntity},
		6: {class: noDormantEntity},
	}
	from := state(ent(8, prop, 80, true))
	to := state(
		ent(1, trooper, 10, true),
		ent(2, trooper, 20, false),
		ent(3, trooper, 31, false),
		ent(5, prop, 50, false),
		ent(8, prop, 80, false),
	)
	ops := []entity.Op{{Index: 1, Cmd: entity.CmdCreate}, {Index: 8, Cmd: entity.CmdLeave}}
	got := d.seek(ops, from, to)
	want := []NonTransmitted{{1, false}, {3, false}, {4, false}, {6, false}, {8, true}}
	if !slices.Equal(got, want) {
		t.Fatalf("non_transmitted %v, want %v", got, want)
	}
	if len(d) != 3 || d[2] != (dormantEnt{serial: 20, class: 7}) || d[5].class != noDormantEntity ||
		d[8] != (dormantEnt{serial: 80, class: 9}) {
		t.Fatalf("set after seek: %v", d)
	}

	// A non-delta frame keeps only the listed bits, and the entities kept under them.
	full := d.fullFrame([]NonTransmitted{{2, true}, {11, true}})
	if len(full) != 2 || full[2] != d[2] || full[11].class != noDormantEntity {
		t.Fatalf("full frame: %v", full)
	}

	// Playback: a set bit takes the replay's now-dormant entity, a clear bit drops it.
	play := state(ent(12, trooper, 120, false))
	full.apply([]NonTransmitted{{2, false}, {12, true}}, play, nil)
	if _, ok := full[2]; ok || full[12] != (dormantEnt{serial: 120, class: 7}) {
		t.Fatalf("playback: %v", full)
	}
	c := full.clone()
	delete(c, 12)
	if _, ok := full[12]; !ok {
		t.Fatal("clone shares the set")
	}
}
