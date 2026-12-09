// Package testdemo locates the replay the tests run against and shares its parsed forms
// within one test binary. Tests that need it skip when it is absent. The replay is only read.
package testdemo

import (
	"os"
	"sync"
	"testing"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/index"
)

// Default is the replay the golden numbers were taken from; DOLLY_TEST_DEMO overrides it.
const Default = `B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\replays\143834373.dem`

// Path returns the test replay, skipping tb when it is absent.
func Path(tb testing.TB) string {
	tb.Helper()
	p := os.Getenv("DOLLY_TEST_DEMO")
	if p == "" {
		p = Default
	}
	if _, err := os.Stat(p); err != nil {
		tb.Skipf("test replay not available: %v", err)
	}
	return p
}

var (
	signonOnce sync.Once
	signon     *index.Signon
	signonErr  error

	indexOnce sync.Once
	ix        *index.Index
	indexErr  error
)

// Signon returns the test replay's signon.
func Signon(tb testing.TB) *index.Signon {
	tb.Helper()
	p := Path(tb)
	signonOnce.Do(func() {
		r, err := demofile.Open(p)
		if err != nil {
			signonErr = err
			return
		}
		defer r.Close()
		signon, signonErr = index.ReadSignon(r)
	})
	if signonErr != nil {
		tb.Fatal(signonErr)
	}
	return signon
}

// Index returns the test replay's index, built once per test binary.
func Index(tb testing.TB) *index.Index {
	tb.Helper()
	p := Path(tb)
	indexOnce.Do(func() { ix, indexErr = index.Build(p, index.Options{}) })
	if indexErr != nil {
		tb.Fatal(indexErr)
	}
	return ix
}
