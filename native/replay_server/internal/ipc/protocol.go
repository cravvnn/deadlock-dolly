package ipc

import (
	"bufio"
	"encoding/json"
	"errors"
	"io"
)

// Control ops. Requests and replies are newline-delimited JSON objects on the pipe.
const (
	OpOpen      = "open"
	OpSeek      = "seek"
	OpPlay      = "play"
	OpPause     = "pause"
	OpStep      = "step"
	OpSetLoop   = "set_loop"
	OpSetFilter = "set_filter"
	OpSetExport = "set_export"
	OpStatus    = "status"
	OpClose     = "close"
	// OpSetFxFilter withholds particle systems (hide_all, hidden, solo); OpFxList lists the
	// systems showing around the handed tick.
	OpSetFxFilter = "set_fx_filter"
	OpFxList      = "fx_list"
)

// Request is one control command. Seq is monotonic per session and Epoch increases when
// Collab ownership changes; a request older than the newest applied one is ignored.
// ReplaySHA256, when set, must match the replay the server holds.
type Request struct {
	Op           string  `json:"op"`
	Seq          uint32  `json:"seq,omitempty"`
	Epoch        uint32  `json:"epoch,omitempty"`
	ReplaySHA256 string  `json:"replay_sha256,omitempty"`
	ReplayTick   *uint32 `json:"replay_tick,omitempty"`
	Snap         *bool   `json:"snap,omitempty"`
	// Full makes a seek send a non-delta entity frame.
	Full     bool    `json:"full,omitempty"`
	Rate     float64 `json:"rate,omitempty"`
	Count    uint32  `json:"count,omitempty"`
	InTick   uint32  `json:"in_tick,omitempty"`
	OutTick  uint32  `json:"out_tick,omitempty"`
	Enabled  *bool   `json:"enabled,omitempty"`
	HideMask *uint32 `json:"hide_mask,omitempty"`
	// FX filter: HideAll withholds every particle, Hidden the listed systems (resource
	// ids), Solo (not zero) every system but one.
	HideAll *bool    `json:"hide_all,omitempty"`
	Hidden  []uint64 `json:"hidden,omitempty"`
	Solo    uint64   `json:"solo,omitempty"`
}

// Reply answers one request. Fields beyond OK/Error depend on the op.
type Reply struct {
	OK    bool   `json:"ok"`
	Op    string `json:"op"`
	Seq   uint32 `json:"seq,omitempty"`
	Error string `json:"error,omitempty"`
	// Stale marks a request ignored because a newer seq or epoch was already applied.
	Stale bool `json:"stale,omitempty"`
	// Pending marks a seek stored until the game attaches the stream.
	Pending bool   `json:"pending,omitempty"`
	Status  any    `json:"status,omitempty"`
	Info    any    `json:"info,omitempty"`
	Seek    any    `json:"seek,omitempty"`
	Records uint32 `json:"records,omitempty"`
	Fx      any    `json:"fx,omitempty"`
}

// MaxRequestBytes bounds one request line.
const MaxRequestBytes = 64 << 10

// Conn reads requests and writes replies.
type Conn struct {
	r *bufio.Reader
	w io.Writer
}

// NewConn wraps a byte stream.
func NewConn(rw io.ReadWriter) *Conn {
	return &Conn{r: bufio.NewReaderSize(rw, 4096), w: rw}
}

// ReadRequest returns the next request, or io.EOF when the client closed the pipe.
func (c *Conn) ReadRequest() (*Request, error) {
	var line []byte
	for {
		part, prefix, err := c.r.ReadLine()
		if err != nil {
			return nil, err
		}
		line = append(line, part...)
		if len(line) > MaxRequestBytes {
			return nil, errors.New("ipc: request too long")
		}
		if !prefix {
			break
		}
	}
	req := &Request{}
	if err := json.Unmarshal(line, req); err != nil {
		return nil, err
	}
	return req, nil
}

// WriteReply writes one reply line.
func (c *Conn) WriteReply(r *Reply) error {
	b, err := json.Marshal(r)
	if err != nil {
		return err
	}
	_, err = c.w.Write(append(b, '\n'))
	return err
}
