package particles_test

import (
	"strings"
	"testing"

	"dolly/replay_server/internal/particles"
)

// Resource ids read from a real replay's CreateParticle messages, with the stock VPK paths
// that hash to them (MurmurHash64B, seed 0xEDABCDEF). dolly/fx_filter.py tests the same.
var realIDs = map[string]uint64{
	"particles/generic/sprint.vpcf":                         0x82c84e544b1ab301,
	"particles/generic/headshot.vpcf":                       0x6fb00b4ffb416d04,
	"particles/abilities/kelvin/ice_beam_dmg.vpcf":          0x8db03fa97c3b43dd,
	"particles/weapon_fx/trooper/trooper_muzzle_flash.vpcf": 0x2b6ecfac619c1c2e,
	"particles/trooper/trooper_death_sn.vpcf":               0x6fc231bc160f6595,
}

func TestResourceHash(t *testing.T) {
	for path, want := range realIDs {
		if got := particles.ResourceHash(path); got != want {
			t.Errorf("%s: %#x, want %#x", path, got, want)
		}
		// Case, slashes and the compiled suffix do not change the id.
		alt := strings.ToUpper(strings.ReplaceAll(path, "/", "\\")) + "_c"
		if got := particles.ResourceHash(alt); got != want {
			t.Errorf("%s: %#x, want %#x", alt, got, want)
		}
	}
}

func TestReadNames(t *testing.T) {
	var b strings.Builder
	for path := range realIDs {
		b.WriteString(path + "\r\n")
	}
	b.WriteString("\nmaterials/x.vtex\nnot a path\n")
	names, err := particles.ReadNames(strings.NewReader(b.String()))
	if err != nil {
		t.Fatal(err)
	}
	if len(names) != len(realIDs) {
		t.Fatalf("%d names, want %d", len(names), len(realIDs))
	}
	for path, id := range realIDs {
		if names.Path(id) != path {
			t.Errorf("%#x names %q, want %q", id, names.Path(id), path)
		}
	}
	if got := names.Path(0xabc); got != "fx_0000000000000abc.vpcf" {
		t.Errorf("unknown id names %q", got)
	}
}

// classifyVectors are shared with tests/test_fx_filter.py.
var classifyVectors = []struct {
	path, name, owner string
	category          int
}{
	{"particles/abilities/kelvin/ice_beam_dmg.vpcf", "Ice Beam Dmg", "Kelvin", particles.CategoryAbilities},
	{"particles/abilities/seven/seven_storm_cloud.vpcf", "Storm Cloud", "Seven", particles.CategoryAbilities},
	{"particles/upgrades/mystical_piano_hit.vpcf", "Mystical Piano Hit", "Abilities", particles.CategoryAbilities},
	{"particles/weapon_fx/trooper/trooper_muzzle_flash.vpcf", "Muzzle Flash", "Trooper", particles.CategoryCombat},
	{"particles/generic/headshot.vpcf", "Headshot", "Combat", particles.CategoryCombat},
	{"particles/impact_glass.vpcf", "Impact Glass", "Combat", particles.CategoryCombat},
	{"particles/generic/sprint.vpcf", "Sprint", "World", particles.CategoryWorld},
	{"particles/generic/holding_gold_neutral.vpcf", "Souls Bag (Unsecured)", "Player", particles.CategoryWorld},
	{"particles/generic/holding_gold_neutral_model.vpcf", "Souls Bag Model", "Player", particles.CategoryWorld},
	{"particles/generic/idol_carry.vpcf", "Soul Urn (Carried)", "Player", particles.CategoryWorld},
	{"particles/trooper/trooper_death_sn.vpcf", "Death Sn", "Trooper", particles.CategoryWorld},
	{"particles/npc/neutrals/generic_neutral/neutral_ambient.vpcf", "Neutral Ambient", "NPC", particles.CategoryWorld},
	{"particles/environment/creep_campfire.vpcf", "Creep Campfire", "World", particles.CategoryWorld},
	{"fx_82c84e544b1ab301.vpcf", "Effect 82c84e54", "Unknown", particles.CategoryWorld},
	{"fx_1.vpcf", "FX 1", "World", particles.CategoryWorld},
	{"fx_zzzzzzzzzzzzzzzz.vpcf", "FX Zzzzzzzzzzzzzzzz", "World", particles.CategoryWorld},
}

func TestClassify(t *testing.T) {
	for _, v := range classifyVectors {
		got := particles.Classify(v.path)
		if got.Name != v.name || got.Owner != v.owner || got.Category != v.category {
			t.Errorf("%s: %+v, want %q %q %d", v.path, got, v.name, v.owner, v.category)
		}
	}
}

func TestFilterSuppressed(t *testing.T) {
	var none particles.Filter
	if none.Active() || none.Suppressed(1) {
		t.Fatal("the zero filter hides")
	}
	hidden := particles.NewFilter(false, []uint64{1, 2}, 0)
	if !hidden.Suppressed(1) || !hidden.Suppressed(2) || hidden.Suppressed(3) {
		t.Fatal("hidden set")
	}
	// Solo shows one system only, whatever the hidden set says about it.
	solo := particles.NewFilter(false, []uint64{3}, 3)
	if solo.Suppressed(3) || !solo.Suppressed(1) || !solo.Suppressed(4) {
		t.Fatal("solo is not exclusive")
	}
	all := particles.NewFilter(true, nil, 3)
	if !all.Suppressed(3) || !all.Suppressed(1) {
		t.Fatal("hide all shows a system")
	}
	if !hidden.Equal(particles.NewFilter(false, []uint64{2, 1, 2}, 0)) || hidden.Equal(solo) || hidden.Equal(none) {
		t.Fatal("Equal")
	}
	if got := particles.NewFilter(false, []uint64{9, 3, 5}, 0).HiddenList(); len(got) != 3 || got[0] != 3 || got[2] != 9 {
		t.Fatalf("HiddenList %v", got)
	}
}

func filterIndex(t *testing.T) *particles.Index {
	t.Helper()
	b := particles.NewBuilder()
	add := func(tick uint32, msg []byte) {
		if err := b.Add(tick, msg, false); err != nil {
			t.Fatal(err)
		}
	}
	add(10, create(1, 111, 7)) // controlled, system 111
	add(12, transform(1, 0, 1))
	add(20, create(2, 222, 0xffffff)) // fire and forget, system 222
	add(30, particles.ReleaseMsg(2))
	add(25, create(3, 111, 8)) // a second instance of 111
	return b.Build()
}

func creates(t *testing.T, msgs [][]byte) map[uint64]int {
	t.Helper()
	out := map[uint64]int{}
	for _, m := range msgs {
		if typ, _ := particles.TypeIndex(m); typ == particles.Create {
			h, err := particles.CreateHash(m)
			if err != nil {
				t.Fatal(err)
			}
			out[h]++
		}
	}
	return out
}

func TestTranslateFiltered(t *testing.T) {
	c := particles.NewClient(1000)
	mute := particles.NewFilter(false, []uint64{111}, 0)
	if b, err := c.TranslateFiltered(create(5, 111, 7), mute); err != nil || b != nil {
		t.Fatalf("muted create sent: %v", err)
	}
	// Later messages for the withheld particle are dropped too.
	if b, err := c.TranslateFiltered(transform(5, 0, 1), mute); err != nil || b != nil {
		t.Fatalf("update of a withheld particle sent: %v", err)
	}
	b, err := c.TranslateFiltered(create(6, 222, 7), mute)
	if err != nil || b == nil {
		t.Fatalf("unmuted create dropped: %v", err)
	}
	if c.Live() != 1 {
		t.Fatalf("%d live, want 1", c.Live())
	}
	solo := particles.NewFilter(false, nil, 333)
	if b, _ := c.TranslateFiltered(create(7, 222, 7), solo); b != nil {
		t.Fatal("solo let another system through")
	}
	if b, _ := c.TranslateFiltered(create(8, 333, 7), solo); b == nil {
		t.Fatal("solo dropped its own system")
	}
	if b, _ := c.TranslateFiltered(create(9, 333, 7), particles.NewFilter(true, nil, 333)); b != nil {
		t.Fatal("hide all let a create through")
	}
}

// TestMuteDestroysAndUnmuteReemits walks the seek a filter change sends: a mute destroys
// the system's particles at once (released ones included) and the unmute re-creates them.
func TestMuteDestroysAndUnmuteReemits(t *testing.T) {
	ix := filterIndex(t)
	c := particles.NewClient(1000)
	p, err := c.PlanSeekFiltered(ix, 40, 64, particles.Filter{})
	if err != nil {
		t.Fatal(err)
	}
	if got := creates(t, p.Messages()); got[111] != 2 || got[222] != 1 {
		t.Fatalf("unfiltered seek creates %v", got)
	}

	// Mute 222 (the released fire-and-forget one) and 111.
	mute := particles.NewFilter(false, []uint64{111, 222}, 0)
	purge := c.Purge(mute)
	if len(purge) != 1 {
		t.Fatalf("purge destroys %d released particles, want 1", len(purge))
	}
	m := decode(t, purge[0])
	if int32(m.GetType()) != particles.Destroy || !m.GetDestroyParticle().GetDestroyImmediately() {
		t.Fatal("purge is not an immediate destroy")
	}
	p, err = c.PlanSeekFiltered(ix, 40, 64, mute)
	if err != nil {
		t.Fatal(err)
	}
	teardown := 0
	for _, msg := range p.Teardown {
		if typ, _ := particles.TypeIndex(msg); typ == particles.Destroy {
			if !decode(t, msg).GetDestroyParticle().GetDestroyImmediately() {
				t.Fatal("teardown destroy is not immediate")
			}
			teardown++
		}
	}
	if teardown != 2 || len(creates(t, p.Messages())) != 0 || p.Count != 0 {
		t.Fatalf("mute: %d destroyed, creates %v", teardown, creates(t, p.Messages()))
	}
	if len(c.Purge(mute)) != 0 {
		t.Fatal("a second purge destroys again")
	}

	// Unmute: both systems come back at the same tick.
	p, err = c.PlanSeekFiltered(ix, 40, 64, particles.Filter{})
	if err != nil {
		t.Fatal(err)
	}
	if got := creates(t, p.Messages()); got[111] != 2 || got[222] != 1 {
		t.Fatalf("unmute re-creates %v", got)
	}
	// Solo 222 keeps it and destroys 111.
	p, err = c.PlanSeekFiltered(ix, 40, 64, particles.NewFilter(false, nil, 222))
	if err != nil {
		t.Fatal(err)
	}
	if got := creates(t, p.Messages()); got[111] != 0 || got[222] != 1 {
		t.Fatalf("solo re-creates %v", got)
	}
	// Hide all re-creates nothing.
	p, err = c.PlanSeekFiltered(ix, 40, 64, particles.NewFilter(true, nil, 0))
	if err != nil {
		t.Fatal(err)
	}
	if p.Count != 0 {
		t.Fatalf("hide all re-creates %d", p.Count)
	}
}

func TestCloneKeepsFading(t *testing.T) {
	ix := filterIndex(t)
	c := particles.NewClient(1000)
	if _, err := c.PlanSeekFiltered(ix, 40, 64, particles.Filter{}); err != nil {
		t.Fatal(err)
	}
	d := c.Clone()
	mute := particles.NewFilter(false, []uint64{222}, 0)
	if len(c.Purge(mute)) != 1 || len(d.Purge(mute)) != 1 {
		t.Fatal("a clone does not keep its own released particles")
	}
}

func TestCatalog(t *testing.T) {
	ix := filterIndex(t)
	names := particles.Names{111: "particles/abilities/seven/seven_storm_cloud.vpcf"}
	items := ix.Catalog(26, particles.Linger, names, particles.Filter{})
	if len(items) != 2 {
		t.Fatalf("%d items, want 2", len(items))
	}
	// Both emit at 26; 111 was seen as recently, so the path breaks the tie.
	a, other := items[1], items[0]
	if a.Hash != 111 || !a.Emitting || a.Instances != 2 || a.Name != "Storm Cloud" || a.Owner != "Seven" ||
		a.Category != particles.CategoryAbilities {
		t.Fatalf("first item %+v", a)
	}
	if other.Path != particles.FallbackPath(222) || other.Name != "Effect 00000000" {
		t.Fatalf("unknown system %+v", other)
	}
	// Long after: 222 (released at 30, 128-tick lifetime) has lingered out; 111 stays
	// emitting (never released).
	late := ix.Catalog(30+128+particles.Linger+1, particles.Linger, names, particles.Filter{})
	if len(late) != 1 || late[0].Hash != 111 {
		t.Fatalf("late catalog %+v", late)
	}
	// A hidden system lists even when nothing of it shows.
	hidden := ix.Catalog(5, particles.Linger, names, particles.NewFilter(false, []uint64{222}, 111))
	if len(hidden) != 2 || hidden[0].Emitting {
		t.Fatalf("hidden catalog %+v", hidden)
	}
	for _, it := range hidden {
		if it.Hash == 222 && !it.Hidden || it.Hash == 111 && !it.Solo {
			t.Fatalf("filter flags %+v", it)
		}
	}
}
