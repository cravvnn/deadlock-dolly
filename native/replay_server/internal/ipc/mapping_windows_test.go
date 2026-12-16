//go:build windows

package ipc

import (
	"errors"
	"fmt"
	"os"
	"testing"
	"time"
)

func TestCreateMappingWaitRetriesUntilReleased(t *testing.T) {
	name := fmt.Sprintf(`Local\DollyReplayRingTestRetry_%d_%d`, os.Getpid(), time.Now().UnixNano())
	first, err := CreateMapping(name, Size(4096))
	if err != nil {
		t.Fatalf("first CreateMapping failed: %v", err)
	}
	go func() {
		time.Sleep(60 * time.Millisecond)
		first.Close()
	}()
	second, err := CreateMappingWait(name, Size(4096), 500*time.Millisecond)
	if err != nil {
		t.Fatalf("CreateMappingWait did not recover after prior handle closed: %v", err)
	}
	defer second.Close()
}

func TestCreateMappingWaitTimesOutWhenHeld(t *testing.T) {
	name := fmt.Sprintf(`Local\DollyReplayRingTestHeld_%d_%d`, os.Getpid(), time.Now().UnixNano())
	first, err := CreateMapping(name, Size(4096))
	if err != nil {
		t.Fatalf("first CreateMapping failed: %v", err)
	}
	defer first.Close()
	second, err := CreateMappingWait(name, Size(4096), 45*time.Millisecond)
	if err == nil {
		second.Close()
		t.Fatal("CreateMappingWait succeeded while another mapping handle was still held")
	}
	if !errors.Is(err, ErrMappingExists) {
		t.Fatalf("expected ErrMappingExists, got %v", err)
	}
}

func TestListenPipeWaitRetriesUntilReleased(t *testing.T) {
	name := fmt.Sprintf(`\\.\pipe\dolly-replay-test-retry-%d-%d`, os.Getpid(), time.Now().UnixNano())
	first, err := ListenPipe(name)
	if err != nil {
		t.Fatalf("first ListenPipe failed: %v", err)
	}
	go func() {
		time.Sleep(60 * time.Millisecond)
		first.Close()
	}()
	second, err := ListenPipeWait(name, 500*time.Millisecond)
	if err != nil {
		t.Fatalf("ListenPipeWait did not recover after prior pipe closed: %v", err)
	}
	defer second.Close()
}
