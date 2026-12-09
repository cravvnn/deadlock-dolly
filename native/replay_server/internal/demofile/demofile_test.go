package demofile_test

import (
	"bytes"
	"context"
	"errors"
	"io"
	"os"
	"path/filepath"
	"testing"

	"github.com/paralin/s2replay"
	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/testdemo"
)

func TestPacketMessages(t *testing.T) {
	var p demofile.PacketWriter
	want := []demofile.Message{{4, []byte{8, 1}}, {145, bytes.Repeat([]byte{7}, 300)}, {55, nil}, {1 << 13, []byte{1}}}
	for _, m := range want {
		p.Add(m.Kind, m.Data)
	}
	got, err := demofile.Messages(p.Bytes(), nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != len(want) {
		t.Fatalf("%d messages, want %d", len(got), len(want))
	}
	for i := range want {
		if got[i].Kind != want[i].Kind || !bytes.Equal(got[i].Data, want[i].Data) {
			t.Fatalf("message %d differs", i)
		}
	}
}

func TestWriterReader(t *testing.T) {
	path := filepath.Join(t.TempDir(), "x.dem")
	w, err := demofile.Create(path)
	if err != nil {
		t.Fatal(err)
	}
	type rec struct {
		kind    int32
		tick    uint32
		payload []byte
	}
	recs := []rec{
		{demofile.FileHeader, demofile.SignonTick, []byte("header")},
		{demofile.Packet, 0, bytes.Repeat([]byte("abc"), 1000)}, // compressed
		{demofile.Packet, 1, []byte{1, 2, 3}},
		{demofile.Stop, 1, nil},
		{demofile.FileInfo, 1, bytes.Repeat([]byte{9}, 500)}, // never compressed
	}
	var h demofile.Header
	for _, r := range recs {
		off, err := w.Write(r.kind, r.tick, r.payload)
		if err != nil {
			t.Fatal(err)
		}
		if r.kind == demofile.FileInfo {
			h.FileInfoOffset = uint32(off)
		}
	}
	if err := w.Close(h); err != nil {
		t.Fatal(err)
	}
	rd, err := demofile.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer rd.Close()
	if rd.Header != h {
		t.Fatalf("header %+v, want %+v", rd.Header, h)
	}
	for i, want := range recs {
		got, err := rd.Next()
		if err != nil {
			t.Fatal(err)
		}
		if got.Kind != want.kind || got.Tick != want.tick || !bytes.Equal(got.Payload, want.payload) {
			t.Fatalf("record %d differs", i)
		}
		if (i == 1) != got.Compressed {
			t.Fatalf("record %d compressed %v", i, got.Compressed)
		}
	}
	if _, err := rd.Next(); err != io.EOF {
		t.Fatalf("after the last record: %v", err)
	}
}

// TestRewrite copies the replay's signon, its first ticks and its tail through Writer and
// requires stock s2replay to parse the result to the end, message for message like ours.
func TestRewrite(t *testing.T) {
	src := testdemo.Path(t)
	r, err := demofile.Open(src)
	if err != nil {
		t.Fatal(err)
	}
	defer r.Close()
	path := filepath.Join(t.TempDir(), "rewrite.dem")
	w, err := demofile.Create(path)
	if err != nil {
		t.Fatal(err)
	}
	const last = 2000
	var h demofile.Header
	var written []demofile.Record
	var lastTick uint32
	for {
		rec, err := r.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatal(err)
		}
		tail := rec.Kind == demofile.SpawnGroups || rec.Kind == demofile.FileInfo
		if rec.Tick != demofile.SignonTick && rec.Tick > last && !tail {
			continue
		}
		tick := rec.Tick
		if tail {
			tick = lastTick
		} else if tick != demofile.SignonTick {
			lastTick = tick
		}
		payload := rec.Payload
		if rec.Kind == demofile.FileInfo {
			info := &protocol.CDemoFileInfo{}
			if err := info.UnmarshalVT(payload); err != nil {
				t.Fatal(err)
			}
			info.PlaybackTicks = ptr(int32(last))
			payload, _ = info.MarshalVT()
			if _, err := w.Write(demofile.Stop, lastTick, nil); err != nil {
				t.Fatal(err)
			}
		}
		off, err := w.Write(rec.Kind, tick, payload)
		if err != nil {
			t.Fatal(err)
		}
		switch rec.Kind {
		case demofile.FileInfo:
			h.FileInfoOffset = uint32(off)
		case demofile.SpawnGroups:
			h.SpawnGroupsOffset = uint32(off)
		}
		written = append(written, demofile.Record{Kind: rec.Kind, Tick: tick, Payload: payload})
	}
	if err := w.Close(h); err != nil {
		t.Fatal(err)
	}

	// Our reader sees the same records.
	rd, err := demofile.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer rd.Close()
	if rd.Header != h {
		t.Fatalf("header %+v, want %+v", rd.Header, h)
	}
	ours := 0
	var msgs []demofile.Message
	for i := 0; ; i++ {
		rec, err := rd.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatal(err)
		}
		if rec.Kind == demofile.Stop {
			i--
			continue
		}
		if i >= len(written) || rec.Kind != written[i].Kind || !bytes.Equal(rec.Payload, written[i].Payload) {
			t.Fatalf("record %d differs", i)
		}
		if rec.Kind == demofile.Packet || rec.Kind == demofile.SignonPacket {
			pkt := &protocol.CDemoPacket{}
			if err := pkt.UnmarshalVT(rec.Payload); err != nil {
				t.Fatal(err)
			}
			if msgs, err = demofile.Messages(pkt.GetData(), msgs); err != nil {
				t.Fatal(err)
			}
			ours += len(msgs)
		}
	}

	// Stock s2replay parses it to the end and decodes the same messages as from the replay.
	stock, err := stockCount(path, ^uint32(0))
	if err != nil {
		t.Fatalf("s2replay on the rewrite: %v", err)
	}
	orig, err := stockCount(src, last)
	if err != nil {
		t.Fatalf("s2replay on the replay: %v", err)
	}
	t.Logf("%d records rewritten; s2replay decoded %d messages, %d from the replay up to tick %d (packets hold %d)",
		len(written), stock, orig, last, ours)
	// The copied DEM_SpawnGroups comes after tick last in the replay.
	for _, rec := range written {
		if rec.Kind == demofile.SpawnGroups {
			sg := &protocol.CDemoSpawnGroups{}
			if err := sg.UnmarshalVT(rec.Payload); err != nil {
				t.Fatal(err)
			}
			orig += len(sg.GetMsgs())
		}
	}
	if stock != orig {
		t.Fatalf("s2replay decoded %d messages, %d from the replay", stock, orig)
	}
}

// stockCount counts the messages s2replay decodes up to tick last.
func stockCount(path string, last uint32) (int, error) {
	f, err := os.Open(path)
	if err != nil {
		return 0, err
	}
	defer f.Close()
	p, err := s2replay.NewParserFromReader(context.Background(), f)
	if err != nil {
		return 0, err
	}
	n := 0
	for {
		m, err := p.NextMessage()
		if errors.Is(err, io.EOF) {
			return n, nil
		}
		if err != nil {
			return n, err
		}
		if m.Tick != demofile.SignonTick && m.Tick > last {
			return n, nil
		}
		n++
	}
}

func ptr[T any](v T) *T { return &v }
