package tracks_test

import (
	"os"
	"path/filepath"
	"testing"

	"dolly/replay_server/internal/testdemo"
	"dolly/replay_server/tracks"
)

func TestReadRealReplay(t *testing.T) {
	path := testdemo.Path(t)
	heroes, _, last, err := tracks.Read(path, "CCitadelPlayerPawn", "CNPC_ChessPiece", 64*60*60*3)
	if err != nil {
		t.Fatal(err)
	}
	if len(heroes) == 0 {
		t.Fatal("expected non-empty hero tracks")
	}
	if last == 0 {
		t.Fatal("expected non-zero last tick")
	}
}

func TestReadCorruptAndMissing(t *testing.T) {
	dir := t.TempDir()
	if _, _, _, err := tracks.Read(filepath.Join(dir, "missing.dem"), "CCitadelPlayerPawn", "CNPC_ChessPiece", 100000); err == nil {
		t.Fatal("expected error for missing file")
	}
	bad := filepath.Join(dir, "bad.dem")
	if err := os.WriteFile(bad, []byte("not a demo"), 0600); err != nil {
		t.Fatal(err)
	}
	if _, _, _, err := tracks.Read(bad, "CCitadelPlayerPawn", "CNPC_ChessPiece", 100000); err == nil {
		t.Fatal("expected error for corrupt file")
	}
}
