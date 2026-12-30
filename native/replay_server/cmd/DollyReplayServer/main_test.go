package main

import (
	"bytes"
	"errors"
	"path/filepath"
	"testing"

	"github.com/klauspost/compress/zstd"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/repair"
)

func compressFixture(t *testing.T, parts ...[]byte) []byte {
	t.Helper()
	var buf bytes.Buffer
	enc, err := zstd.NewWriter(&buf)
	if err != nil {
		t.Fatalf("NewWriter: %v", err)
	}
	for _, p := range parts {
		if _, err := enc.Write(p); err != nil {
			t.Fatalf("Write: %v", err)
		}
	}
	if err := enc.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	return buf.Bytes()
}

func TestDecompressZstdStreamRoundTripAndConcatenatedFrames(t *testing.T) {
	p1 := append([]byte("PBDEMS2\x00"), bytes.Repeat([]byte("deadlock-replay-"), 512)...)
	p2 := bytes.Repeat([]byte("frame-two-"), 256)
	single := compressFixture(t, p1)
	var out bytes.Buffer
	if err := decompressZstdStream(bytes.NewReader(single), &out); err != nil {
		t.Fatalf("single frame failed: %v", err)
	}
	if !bytes.Equal(out.Bytes(), p1) {
		t.Fatalf("single frame mismatch: got %d want %d", out.Len(), len(p1))
	}

	multi := append(append([]byte{}, compressFixture(t, p1)...), compressFixture(t, p2)...)
	out.Reset()
	if err := decompressZstdStream(bytes.NewReader(multi), &out); err != nil {
		t.Fatalf("concatenated frames failed: %v", err)
	}
	want := append(append([]byte{}, p1...), p2...)
	if !bytes.Equal(out.Bytes(), want) {
		t.Fatalf("concatenated mismatch: got %d want %d", out.Len(), len(want))
	}
}

func TestDecompressZstdStreamRejectsTruncatedAndGarbage(t *testing.T) {
	payload := append([]byte("PBDEMS2\x00"), bytes.Repeat([]byte("zstd-test-"), 400)...)
	valid := compressFixture(t, payload)

	var out bytes.Buffer
	if err := decompressZstdStream(bytes.NewReader(valid[:len(valid)/2]), &out); err == nil {
		t.Fatal("expected error on truncated zstd stream")
	}

	corrupt := append(append([]byte{}, valid...), []byte("not-a-zstd-frame")...)
	out.Reset()
	if err := decompressZstdStream(bytes.NewReader(corrupt), &out); err == nil {
		t.Fatal("expected error on trailing garbage after zstd frame")
	}
}

func TestRunRepairControllerArgsAndNotApplicable(t *testing.T) {
	if err := runRepairController(nil); err == nil {
		t.Fatal("expected usage error with no args")
	}
	if err := runRepairController([]string{"only-one.dem"}); err == nil {
		t.Fatal("expected usage error with one arg")
	}

	dir := t.TempDir()
	inPath := filepath.Join(dir, "minimal.dem")
	outPath := filepath.Join(dir, "out.dem")
	w, err := demofile.Create(inPath)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := w.Write(demofile.Stop, 0, nil); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(demofile.Header{}); err != nil {
		t.Fatal(err)
	}

	err = runRepairController([]string{inPath, outPath})
	if !errors.Is(err, repair.ErrNotApplicable) {
		t.Fatalf("runRepairController(minimal) = %v, want ErrNotApplicable", err)
	}
}

func TestRunViewsArgsAndMinimalDemo(t *testing.T) {
	if err := runViews(nil); err == nil {
		t.Fatal("expected usage error with no args")
	}
	if err := runViews([]string{"only-one.dem"}); err == nil {
		t.Fatal("expected usage error with one arg")
	}
	if err := runViews([]string{"a.dem", "b.bin", "--slot"}); err == nil {
		t.Fatal("expected error for missing --slot value")
	}
	if err := runViews([]string{"a.dem", "b.bin", "--bogus"}); err == nil {
		t.Fatal("expected error for unknown flag")
	}

	dir := t.TempDir()
	inPath := filepath.Join(dir, "minimal.dem")
	outPath := filepath.Join(dir, "views.bin")
	w, err := demofile.Create(inPath)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := w.Write(demofile.Stop, 0, nil); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(demofile.Header{}); err != nil {
		t.Fatal(err)
	}
	// Minimal empty demo without signon returns an error from Extract.
	if err := runViews([]string{inPath, outPath, "--slot", "1"}); err == nil {
		t.Fatal("expected error for minimal demo without signon")
	}
}
