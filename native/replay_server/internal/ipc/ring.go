// Package ipc carries the live stream between DollyReplayServer.exe and the game-side
// DollyStreamBuffer: a single-producer single-consumer ring of framed demo records in named
// shared memory, and a control pipe of newline-delimited JSON requests.
//
// Shared memory layout (little endian, mirrored by native/include/dolly_replay_stream.hpp):
//
//	off  size  field                     writer
//	0    8     magic "DLYRSM01"          server
//	8    4     version (1)               server
//	12   4     header_bytes (4096)       server
//	16   8     ring_capacity (2^n)       server
//	24   8     ring_offset (4096)        server
//	32   8     write_pos                 server (release store)
//	40   8     read_pos                  client claims by CAS; server discards by CAS
//	48   8     ring_generation           server, +1 per discard
//	56   8     cancel_generation         server, seek seq of the latest discard
//	64   4     handed_server_tick        client
//	68   4     active_replay_tick        client
//	72   4     active_replay_time_bits   client (float32 seconds)
//	76   4     active_seek_seq           client
//	80   4     state_flags               both (atomic or/and)
//	84   4     tick_interval_bits        server (float32 seconds)
//	88   4     total_ticks               server
//	92   4     handed_demo_tick          client
//	96   8     attach_stub_offset        client, written before StreamAttached
//	104  4     attach_demo_tick          client, written before StreamAttached
//	108  4     server_pid                server
//	112  4     stall_count               client
//	116  4     records_handed            client
//	120  4     client_status             client (swap gate result)
//	124  4     stub_base_tick            server (server tick of stub demo tick 0)
//	128  4     short_reads               client (reads past a record's end)
//	132  4     refused_seeks             client (seeks the stream cannot honour)
//	136  4     unexpected_calls          client (buffer slots the engine should not call)
//	140  4     executed_demo_tick        client (demo tick the game client executed)
//	144  4     executed_server_tick      client (server tick the game client executed)
//	256  512   stub_name                 server, UTF-8 file name, NUL terminated
//
// write_pos and read_pos are monotonically increasing byte offsets; the byte at offset p
// lives at ring_offset + (p & (ring_capacity-1)). A record is a 24-byte envelope followed
// by one framed PBDEMS2 record (varint cmd | varint tick | varint size | payload); the next
// record starts at the envelope's offset plus total_bytes rounded up to 8.
//
// Consumer protocol: copy the record at read_pos, then CAS read_pos from its old value to
// the end of the record. A failed CAS means the server discarded unread records (a seek)
// and the copy is dropped. The server discards by CAS-ing read_pos up to write_pos, so a
// record is either handed to the client or discarded, never both.
package ipc

import (
	"encoding/binary"
	"errors"
	"sync/atomic"
	"unsafe"
)

// Layout constants.
const (
	Magic           = "DLYRSM01"
	Version         = 1
	HeaderBytes     = 4096
	EnvelopeBytes   = 24
	DefaultCapacity = 8 << 20
	StubNameOffset  = 256
	StubNameBytes   = 512
	// The served replay's file name, so the game reports the real replay while the
	// stream is attached (its demo player only knows the stub).
	ReplayNameOffset = 768
	ReplayNameBytes  = 512
)

// Header field offsets.
const (
	offMagic            = 0
	offVersion          = 8
	offHeaderBytes      = 12
	offRingCapacity     = 16
	offRingOffset       = 24
	offWritePos         = 32
	offReadPos          = 40
	offRingGeneration   = 48
	offCancelGeneration = 56
	offHandedServerTick = 64
	offActiveReplayTick = 68
	offActiveReplayTime = 72
	offActiveSeekSeq    = 76
	offStateFlags       = 80
	offTickInterval     = 84
	offTotalTicks       = 88
	offHandedDemoTick   = 92
	offAttachStubOffset = 96
	offAttachDemoTick   = 104
	offServerPID        = 108
	offStallCount       = 112
	offRecordsHanded    = 116
	offClientStatus     = 120
	offStubBaseTick     = 124
	offShortReads       = 128
	offRefusedSeeks     = 132
	offUnexpectedCalls  = 136
	offExecutedDemo     = 140
	offExecutedServer   = 144
)

// State flags.
const (
	FlagServerReady    uint32 = 1 << 0
	FlagStreamAttached uint32 = 1 << 1
	FlagPaused         uint32 = 1 << 2
	FlagLockstepExport uint32 = 1 << 3
	FlagClosing        uint32 = 1 << 4
	FlagClientDetached uint32 = 1 << 5
	FlagAtEnd          uint32 = 1 << 6
	FlagArmed          uint32 = 1 << 7
	// FlagSeeking is set while the server discards queued records and writes a seek; the
	// client waits briefly on an empty ring instead of handing out a stall record.
	FlagSeeking uint32 = 1 << 8
)

// Record flags.
const (
	RecordSeek   uint32 = 1 << 0
	RecordLoop   uint32 = 1 << 1
	RecordStep   uint32 = 1 << 2
	RecordFilter uint32 = 1 << 3
	RecordIdle   uint32 = 1 << 4
)

// NoTick marks an unset tick field.
const NoTick = ^uint32(0)

// Envelope precedes each framed record in the ring.
type Envelope struct {
	TotalBytes     uint32
	ServerTick     uint32
	ReplayTick     uint32
	ReplayTimeBits uint32
	SeekSeq        uint32
	Flags          uint32
}

// Meta is the constant part of the header.
type Meta struct {
	TickIntervalBits uint32
	TotalTicks       uint32
	ServerPID        uint32
	StubBaseTick     uint32
	StubName         string
	ReplayName       string
}

// ErrFull reports a ring without room for a record.
var ErrFull = errors.New("ipc: ring full")

// Ring is a view of the shared memory block.
type Ring struct {
	mem []byte
	cap uint64
}

// Size returns the mapping size for a ring of the given capacity.
func Size(capacity uint64) uint64 { return HeaderBytes + capacity }

// Init formats mem (Size(capacity) bytes, 8-byte aligned) as an empty ring.
func Init(mem []byte, capacity uint64, meta Meta) (*Ring, error) {
	if capacity < 4096 || capacity&(capacity-1) != 0 {
		return nil, errors.New("ipc: ring capacity must be a power of two of at least 4096")
	}
	if uint64(len(mem)) < Size(capacity) || uintptr(unsafe.Pointer(&mem[0]))&7 != 0 {
		return nil, errors.New("ipc: mapping too small or misaligned")
	}
	if len(meta.StubName) >= StubNameBytes {
		return nil, errors.New("ipc: stub name too long")
	}
	if len(meta.ReplayName) >= ReplayNameBytes {
		return nil, errors.New("ipc: replay name too long")
	}
	clear(mem[:HeaderBytes])
	le := binary.LittleEndian
	le.PutUint32(mem[offVersion:], Version)
	le.PutUint32(mem[offHeaderBytes:], HeaderBytes)
	le.PutUint64(mem[offRingCapacity:], capacity)
	le.PutUint64(mem[offRingOffset:], HeaderBytes)
	le.PutUint32(mem[offTickInterval:], meta.TickIntervalBits)
	le.PutUint32(mem[offTotalTicks:], meta.TotalTicks)
	le.PutUint32(mem[offServerPID:], meta.ServerPID)
	le.PutUint32(mem[offStubBaseTick:], meta.StubBaseTick)
	le.PutUint32(mem[offHandedServerTick:], NoTick)
	le.PutUint32(mem[offActiveReplayTick:], NoTick)
	le.PutUint32(mem[offHandedDemoTick:], NoTick)
	le.PutUint32(mem[offAttachDemoTick:], NoTick)
	le.PutUint32(mem[offExecutedDemo:], NoTick)
	le.PutUint32(mem[offExecutedServer:], NoTick)
	copy(mem[StubNameOffset:], meta.StubName)
	copy(mem[ReplayNameOffset:], meta.ReplayName)
	r := &Ring{mem: mem, cap: capacity}
	// The magic goes last so a reader never sees a half-formatted header.
	copy(mem[offMagic:offMagic+8], Magic)
	return r, nil
}

// Open validates an existing ring.
func Open(mem []byte) (*Ring, error) {
	if len(mem) < HeaderBytes || string(mem[:8]) != Magic {
		return nil, errors.New("ipc: not a replay ring")
	}
	le := binary.LittleEndian
	if le.Uint32(mem[offVersion:]) != Version || le.Uint32(mem[offHeaderBytes:]) != HeaderBytes ||
		le.Uint64(mem[offRingOffset:]) != HeaderBytes {
		return nil, errors.New("ipc: unsupported ring version")
	}
	c := le.Uint64(mem[offRingCapacity:])
	if c&(c-1) != 0 || uint64(len(mem)) < Size(c) {
		return nil, errors.New("ipc: bad ring capacity")
	}
	return &Ring{mem: mem, cap: c}, nil
}

func (r *Ring) u64(off int) *uint64 { return (*uint64)(unsafe.Pointer(&r.mem[off])) }
func (r *Ring) u32(off int) *uint32 { return (*uint32)(unsafe.Pointer(&r.mem[off])) }

// Capacity returns the ring size in bytes.
func (r *Ring) Capacity() uint64 { return r.cap }

// WritePos returns the producer offset.
func (r *Ring) WritePos() uint64 { return atomic.LoadUint64(r.u64(offWritePos)) }

// ReadPos returns the consumer offset.
func (r *Ring) ReadPos() uint64 { return atomic.LoadUint64(r.u64(offReadPos)) }

// Generation returns the discard counter.
func (r *Ring) Generation() uint64 { return atomic.LoadUint64(r.u64(offRingGeneration)) }

// Flags returns the state flags.
func (r *Ring) Flags() uint32 { return atomic.LoadUint32(r.u32(offStateFlags)) }

// SetFlags sets bits.
func (r *Ring) SetFlags(bits uint32) { atomic.OrUint32(r.u32(offStateFlags), bits) }

// ClearFlags clears bits.
func (r *Ring) ClearFlags(bits uint32) { atomic.AndUint32(r.u32(offStateFlags), ^bits) }

// HandedServerTick returns the server tick of the record the client started last.
func (r *Ring) HandedServerTick() uint32 { return atomic.LoadUint32(r.u32(offHandedServerTick)) }

// HandedDemoTick returns the demo tick of the last record (or stall record) the client read.
func (r *Ring) HandedDemoTick() uint32 { return atomic.LoadUint32(r.u32(offHandedDemoTick)) }

// ActiveReplayTick returns the replay tick of the record the client started last.
func (r *Ring) ActiveReplayTick() uint32 { return atomic.LoadUint32(r.u32(offActiveReplayTick)) }

// ActiveSeekSeq returns the seek seq of the record the client started last.
func (r *Ring) ActiveSeekSeq() uint32 { return atomic.LoadUint32(r.u32(offActiveSeekSeq)) }

// StallCount returns how many stall records the client synthesized on an empty ring.
func (r *Ring) StallCount() uint32 { return atomic.LoadUint32(r.u32(offStallCount)) }

// ShortReads returns how many reads ran past the end of a record.
func (r *Ring) ShortReads() uint32 { return atomic.LoadUint32(r.u32(offShortReads)) }

// RefusedSeeks returns how many buffer seeks the stream could not honour.
func (r *Ring) RefusedSeeks() uint32 { return atomic.LoadUint32(r.u32(offRefusedSeeks)) }

// UnexpectedCalls returns how many calls reached buffer slots the engine should not use.
func (r *Ring) UnexpectedCalls() uint32 { return atomic.LoadUint32(r.u32(offUnexpectedCalls)) }

// ExecutedDemoTick returns the demo tick the game client last executed, or NoTick. The
// demo player peeks records ahead, so this trails HandedDemoTick.
func (r *Ring) ExecutedDemoTick() uint32 { return atomic.LoadUint32(r.u32(offExecutedDemo)) }

// ExecutedServerTick returns the server tick the game client last executed, or NoTick.
func (r *Ring) ExecutedServerTick() uint32 { return atomic.LoadUint32(r.u32(offExecutedServer)) }

// RecordsHanded returns how many ring records the client consumed.
func (r *Ring) RecordsHanded() uint32 { return atomic.LoadUint32(r.u32(offRecordsHanded)) }

// ClientStatus returns the client's swap gate result.
func (r *Ring) ClientStatus() uint32 { return atomic.LoadUint32(r.u32(offClientStatus)) }

// Attach returns the stub position the client swapped at: the original buffer's read offset
// and the player's demo tick.
func (r *Ring) Attach() (offset uint64, demoTick uint32) {
	return atomic.LoadUint64(r.u64(offAttachStubOffset)), atomic.LoadUint32(r.u32(offAttachDemoTick))
}

// Unread returns the bytes written but not yet claimed.
func (r *Ring) Unread() uint64 { return r.WritePos() - r.ReadPos() }

func align8(n uint64) uint64 { return (n + 7) &^ 7 }

// Footprint is the ring space a record with a frame of n bytes takes.
func Footprint(n int) uint64 { return align8(EnvelopeBytes + uint64(n)) }

func (r *Ring) put(pos uint64, b []byte) {
	base := uint64(HeaderBytes)
	at := pos & (r.cap - 1)
	n := copy(r.mem[base+at:base+r.cap], b)
	copy(r.mem[base:], b[n:])
}

func (r *Ring) get(pos uint64, b []byte) {
	base := uint64(HeaderBytes)
	at := pos & (r.cap - 1)
	n := copy(b, r.mem[base+at:base+r.cap])
	copy(b[n:], r.mem[base:])
}

// Write appends one record and returns the offset just past it. It returns ErrFull when
// the unread records leave no room.
func (r *Ring) Write(env Envelope, frame []byte) (uint64, error) {
	need := Footprint(len(frame))
	if need > r.cap {
		return 0, errors.New("ipc: record larger than the ring")
	}
	w := r.WritePos()
	if need > r.cap-(w-r.ReadPos()) {
		return 0, ErrFull
	}
	env.TotalBytes = uint32(EnvelopeBytes + len(frame))
	var hdr [EnvelopeBytes]byte
	le := binary.LittleEndian
	le.PutUint32(hdr[0:], env.TotalBytes)
	le.PutUint32(hdr[4:], env.ServerTick)
	le.PutUint32(hdr[8:], env.ReplayTick)
	le.PutUint32(hdr[12:], env.ReplayTimeBits)
	le.PutUint32(hdr[16:], env.SeekSeq)
	le.PutUint32(hdr[20:], env.Flags)
	r.put(w, hdr[:])
	r.put(w+EnvelopeBytes, frame)
	end := w + need
	atomic.StoreUint64(r.u64(offWritePos), end)
	return end, nil
}

// Discard drops every unread record: it moves read_pos to write_pos with a CAS, so a record
// the client claims concurrently stays claimed. It returns the read offset it moved from;
// every record ending at or before it was handed to the client.
func (r *Ring) Discard(seq uint32) uint64 {
	for {
		rp := r.ReadPos()
		w := r.WritePos()
		if rp == w {
			return rp
		}
		if atomic.CompareAndSwapUint64(r.u64(offReadPos), rp, w) {
			atomic.StoreUint64(r.u64(offCancelGeneration), uint64(seq))
			atomic.AddUint64(r.u64(offRingGeneration), 1)
			return rp
		}
	}
}

// Claim is the consumer side: it copies the record at read_pos and commits it with a CAS.
// DollyStreamBuffer implements the same protocol in C++; Claim serves tests and tools.
func (r *Ring) Claim() (Envelope, []byte, bool) {
	for {
		rp := r.ReadPos()
		w := r.WritePos()
		if w == rp {
			return Envelope{}, nil, false
		}
		var hdr [EnvelopeBytes]byte
		r.get(rp, hdr[:])
		le := binary.LittleEndian
		env := Envelope{le.Uint32(hdr[0:]), le.Uint32(hdr[4:]), le.Uint32(hdr[8:]),
			le.Uint32(hdr[12:]), le.Uint32(hdr[16:]), le.Uint32(hdr[20:])}
		if env.TotalBytes < EnvelopeBytes || uint64(env.TotalBytes) > w-rp {
			if r.ReadPos() == rp {
				return Envelope{}, nil, false // corrupt, not torn
			}
			continue // torn by a concurrent discard; re-read
		}
		frame := make([]byte, env.TotalBytes-EnvelopeBytes)
		r.get(rp+EnvelopeBytes, frame)
		if !atomic.CompareAndSwapUint64(r.u64(offReadPos), rp, rp+align8(uint64(env.TotalBytes))) {
			continue
		}
		atomic.StoreUint32(r.u32(offHandedServerTick), env.ServerTick)
		atomic.StoreUint32(r.u32(offActiveReplayTick), env.ReplayTick)
		atomic.StoreUint32(r.u32(offActiveReplayTime), env.ReplayTimeBits)
		atomic.StoreUint32(r.u32(offActiveSeekSeq), env.SeekSeq)
		atomic.AddUint32(r.u32(offRecordsHanded), 1)
		if _, tick, _, err := ParseFrameHeader(frame); err == nil {
			atomic.StoreUint32(r.u32(offHandedDemoTick), tick)
		}
		return env, frame, true
	}
}

// SimulateAttach writes the fields the game-side swap publishes, for tests.
func (r *Ring) SimulateAttach(stubOffset uint64, demoTick uint32) {
	atomic.StoreUint64(r.u64(offAttachStubOffset), stubOffset)
	atomic.StoreUint32(r.u32(offAttachDemoTick), demoTick)
	r.SetFlags(FlagStreamAttached)
}

// Frame encodes one PBDEMS2 record.
func Frame(dst []byte, cmd int32, tick uint32, payload []byte) []byte {
	dst = binary.AppendUvarint(dst, uint64(uint32(cmd)))
	dst = binary.AppendUvarint(dst, uint64(tick))
	dst = binary.AppendUvarint(dst, uint64(len(payload)))
	return append(dst, payload...)
}

// ParseFrameHeader decodes the framing of one record and returns the payload offset.
func ParseFrameHeader(b []byte) (cmd int32, tick uint32, payload int, err error) {
	var vals [3]uint64
	n := 0
	for i := range vals {
		v, k := binary.Uvarint(b[n:])
		if k <= 0 || v > 0xffffffff {
			return 0, 0, 0, errors.New("ipc: bad record framing")
		}
		vals[i] = v
		n += k
	}
	if uint64(len(b)-n) != vals[2] {
		return 0, 0, 0, errors.New("ipc: record size mismatch")
	}
	return int32(uint32(vals[0])), uint32(vals[1]), n, nil
}
