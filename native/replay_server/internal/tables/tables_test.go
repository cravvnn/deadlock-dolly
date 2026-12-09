package tables_test

import (
	"bytes"
	"io"
	"os"
	"testing"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/tables"
	"dolly/replay_server/internal/testdemo"
)

// sameTable compares entries, gaps included.
func sameTable(t *testing.T, name string, got, want *tables.Table) {
	t.Helper()
	if len(got.Entries) != len(want.Entries) {
		t.Fatalf("%s: %d entries, want %d", name, len(got.Entries), len(want.Entries))
	}
	for i, w := range want.Entries {
		g := got.Entries[i]
		if (g == nil) != (w == nil) {
			t.Fatalf("%s entry %d: present %v, want %v", name, i, g != nil, w != nil)
		}
		if w != nil && (g.Key != w.Key || g.HasValue != w.HasValue || !bytes.Equal(g.Value, w.Value)) {
			t.Fatalf("%s entry %d (%q) differs", name, i, w.Key)
		}
	}
}

// TestReplayUpdates re-encodes every svc_UpdateStringTable of the replay and applies the
// result to a second table set, which must track the first exactly.
func TestReplayUpdates(t *testing.T) {
	f, err := os.Open(testdemo.Path(t))
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	r, err := demofile.NewReader(f)
	if err != nil {
		t.Fatal(err)
	}
	sg, err := index.ReadSignon(r)
	if err != nil {
		t.Fatal(err)
	}
	src := tables.Restore(sg.Tables)
	mirror := tables.Restore(sg.Tables)
	var msgs []demofile.Message
	updates, items := 0, 0
	for {
		rec, err := r.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatal(err)
		}
		if rec.Kind != demofile.Packet {
			continue
		}
		pkt := &protocol.CDemoPacket{}
		if err := pkt.UnmarshalVT(rec.Payload); err != nil {
			t.Fatal(err)
		}
		if msgs, err = demofile.Messages(pkt.GetData(), msgs); err != nil {
			t.Fatal(err)
		}
		for _, m := range msgs {
			if m.Kind != index.MsgUpdateStringTable {
				continue
			}
			ut := &protocol.CSVCMsg_UpdateStringTable{}
			if err := ut.UnmarshalVT(m.Data); err != nil {
				t.Fatal(err)
			}
			id, its, err := src.ApplyUpdate(ut)
			if err != nil {
				t.Fatal(err)
			}
			re := tables.Update{TableID: int32(id), Items: its}.Message(mirror.List[id])
			if _, _, err := mirror.ApplyUpdate(re); err != nil {
				t.Fatalf("tick %d: re-encoded update: %v", rec.Tick, err)
			}
			sameTable(t, src.List[id].Name, mirror.List[id], src.List[id])
			updates++
			items += len(its)
		}
	}
	t.Logf("%d updates, %d items re-encoded", updates, items)
	if updates == 0 {
		t.Fatal("no updates")
	}
}

func table(name string, keys ...string) *protocol.CDemoStringTables {
	tt := &protocol.CDemoStringTablesTableT{TableName: &name}
	for _, k := range keys {
		if k == "" {
			tt.Items = append(tt.Items, &protocol.CDemoStringTablesItemsT{})
			continue
		}
		k := k
		tt.Items = append(tt.Items, &protocol.CDemoStringTablesItemsT{Str: &k, Data: []byte(k + "!")})
	}
	return &protocol.CDemoStringTables{Tables: []*protocol.CDemoStringTablesTableT{tt}}
}

func TestSnapshotDiff(t *testing.T) {
	ts := tables.New()
	ts.ApplyDemo(table("ActiveModifiers", "a", "", "c"))
	if ts.List[0].Entries[1] != nil {
		t.Fatal("an empty item did not restore a gap")
	}
	snap := ts.Snapshot()

	// Copy on write: changing a restored set leaves the snapshot alone.
	b := tables.Restore(snap)
	b.ApplyDemo(table("ActiveModifiers", "a", "b", "C", "d"))
	if snap.Tables[0].Entries[1] != nil || snap.Tables[0].Entries[2].Key != "c" {
		t.Fatal("snapshot changed through a restored set")
	}

	// Diff brings a client holding snap to b.
	to := b.Snapshot()
	ups := tables.Diff(snap, to, nil)
	if len(ups) != 1 || len(ups[0].Items) != 3 {
		t.Fatalf("diff: %+v", ups)
	}
	client := tables.Restore(snap)
	if _, _, err := client.ApplyUpdate(ups[0].Message(client.List[0])); err != nil {
		t.Fatal(err)
	}
	sameTable(t, "diffed", client.List[0], to.Tables[0])

	// With resend every entry goes, changed or not.
	all := tables.Diff(to, to, func(*tables.Table) bool { return true })
	if len(all) != 1 || len(all[0].Items) != 4 {
		t.Fatalf("resend: %+v", all)
	}

	// Demo and ApplyDemo round-trip gaps.
	back := tables.New()
	back.ApplyDemo(snap.Demo())
	sameTable(t, "demo", back.List[0], snap.Tables[0])
}
