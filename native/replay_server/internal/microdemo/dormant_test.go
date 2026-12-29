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
	d := dormantSet{m: map[int32]dormantEnt{
		1: {serial: 10, class: 7}, // re-created by the seek
		2: {serial: 20, class: 7}, // the target keeps it dormant
		3: {serial: 30, class: 7}, // the target holds another serial there
		4: {serial: 40, class: 9}, // nothing at the target
		5: {class: noDormantEntity},
		6: {class: noDormantEntity},
	}}
	from := state(ent(8, prop, 80, true))
	to := state(
		ent(1, trooper, 10, true),
		ent(2, trooper, 20, false),
		ent(3, trooper, 31, false),
		ent(5, prop, 50, false),
		ent(8, prop, 80, false),
	)
	ops := []entity.Op{{Index: 1, Cmd: entity.CmdCreate}, {Index: 8, Cmd: entity.CmdLeave}}
	got := d.seek(ops, from, to, nil)
	want := []NonTransmitted{{1, false}, {3, false}, {4, false}, {6, false}, {8, true}}
	if !slices.Equal(got, want) {
		t.Fatalf("non_transmitted %v, want %v", got, want)
	}
	if len(d.m) != 3 || d.m[2] != (dormantEnt{serial: 20, class: 7}) || d.m[5].class != noDormantEntity ||
		d.m[8] != (dormantEnt{serial: 80, class: 9}) {
		t.Fatalf("set after seek: %v", d.m)
	}

	// A non-delta frame keeps only the listed bits, and the entities kept under them.
	full := d.fullFrame([]NonTransmitted{{2, true}, {11, true}})
	if len(full.m) != 2 || full.m[2] != d.m[2] || full.m[11].class != noDormantEntity {
		t.Fatalf("full frame: %v", full.m)
	}

	// Playback: a set bit takes the replay's now-dormant entity, a clear bit drops it.
	play := state(ent(12, trooper, 120, false))
	full.apply([]NonTransmitted{{2, false}, {12, true}}, play, nil)
	if _, ok := full.m[2]; ok || full.m[12] != (dormantEnt{serial: 120, class: 7}) {
		t.Fatalf("playback: %v", full.m)
	}
	c := full.snapshot()
	c.apply([]NonTransmitted{{12, false}}, play, nil)
	if _, ok := full.m[12]; !ok {
		t.Fatal("snapshot shares the set on mutation")
	}
}
