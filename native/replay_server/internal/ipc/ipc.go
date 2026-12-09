// Package ipc defines the commands the game-side plugin sends the replay server and the
// replies it gets. Phase 1 has no transport; the types fix the vocabulary.
package ipc

// Op is a command kind.
type Op uint8

const (
	// OpOpen loads and indexes a replay.
	OpOpen Op = iota + 1
	// OpSeek moves playback to a replay tick.
	OpSeek
	// OpPlay resumes playback.
	OpPlay
	// OpPause holds playback on the current tick.
	OpPause
	// OpRate sets the playback rate.
	OpRate
	// OpClose releases the replay.
	OpClose
)

// Request is one command.
type Request struct {
	ID   uint32
	Op   Op
	Path string  // OpOpen
	Tick uint32  // OpSeek
	Rate float32 // OpRate
	// Strip hides the default strip classes and messages from the client.
	Strip bool
}

// Reply answers a request.
type Reply struct {
	ID    uint32
	Error string
	// Tick is the replay tick playback is on after the command.
	Tick uint32
	// LastTick is the replay's final tick, set by OpOpen.
	LastTick uint32
}
