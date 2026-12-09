// Package demofile reads and writes the PBDEMS2 container: a 16-byte header (magic and the
// file offsets of DEM_FileInfo and DEM_SpawnGroups), then records of varint command, varint
// tick, varint size and payload, optionally snappy-compressed.
package demofile

import (
	"bufio"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"os"

	"github.com/klauspost/compress/snappy"
	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/bitio"
)

// Magic is the PBDEMS2 signature.
const Magic = "PBDEMS2\x00"

// HeaderSize is the fixed prefix before the first record.
const HeaderSize = 16

// Compressed is the command bit marking a snappy payload.
const Compressed = int32(protocol.EDemoCommands_DEM_IsCompressed)

// SignonTick is the tick stamped on records before playback starts.
const SignonTick = ^uint32(0)

// Demo command kinds.
const (
	Stop         = int32(protocol.EDemoCommands_DEM_Stop)
	FileHeader   = int32(protocol.EDemoCommands_DEM_FileHeader)
	FileInfo     = int32(protocol.EDemoCommands_DEM_FileInfo)
	SyncTick     = int32(protocol.EDemoCommands_DEM_SyncTick)
	SendTables   = int32(protocol.EDemoCommands_DEM_SendTables)
	ClassInfo    = int32(protocol.EDemoCommands_DEM_ClassInfo)
	StringTables = int32(protocol.EDemoCommands_DEM_StringTables)
	Packet       = int32(protocol.EDemoCommands_DEM_Packet)
	SignonPacket = int32(protocol.EDemoCommands_DEM_SignonPacket)
	ConsoleCmd   = int32(protocol.EDemoCommands_DEM_ConsoleCmd)
	UserCmd      = int32(protocol.EDemoCommands_DEM_UserCmd)
	FullPacket   = int32(protocol.EDemoCommands_DEM_FullPacket)
	SaveGame     = int32(protocol.EDemoCommands_DEM_SaveGame)
	SpawnGroups  = int32(protocol.EDemoCommands_DEM_SpawnGroups)
	AnimData     = int32(protocol.EDemoCommands_DEM_AnimationData)
	Recovery     = int32(protocol.EDemoCommands_DEM_Recovery)
)

var (
	ErrBadMagic  = errors.New("demofile: not a PBDEMS2 file")
	ErrTruncated = errors.New("demofile: truncated record")
)

// Header is the fixed file prefix.
type Header struct {
	FileInfoOffset    uint32
	SpawnGroupsOffset uint32
}

// Record is one container record.
type Record struct {
	Kind       int32
	Compressed bool
	Tick       uint32
	// Offset is the file offset of the record's command varint.
	Offset int64
	// Size is the payload size as stored.
	Size int
	// Payload is the decompressed payload; nil when the reader skips payloads.
	Payload []byte
}

// Reader walks records sequentially.
type Reader struct {
	r      *bufio.Reader
	f      *os.File
	off    int64
	Header Header
	// Raw keeps payloads as stored, without decompressing.
	Raw bool
}

// Open opens a demo file and reads its header.
func Open(path string) (*Reader, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	r, err := NewReader(f)
	if err != nil {
		f.Close()
		return nil, err
	}
	r.f = f
	return r, nil
}

// NewReader reads the header from src.
func NewReader(src io.Reader) (*Reader, error) {
	br := bufio.NewReaderSize(src, 1<<20)
	var h [HeaderSize]byte
	if _, err := io.ReadFull(br, h[:]); err != nil || string(h[:8]) != Magic {
		return nil, ErrBadMagic
	}
	return &Reader{
		r:   br,
		off: HeaderSize,
		Header: Header{
			FileInfoOffset:    binary.LittleEndian.Uint32(h[8:]),
			SpawnGroupsOffset: binary.LittleEndian.Uint32(h[12:]),
		},
	}, nil
}

// NewSectionReader reads records from src, which starts at file offset base, without a header.
func NewSectionReader(src io.Reader, base int64) *Reader {
	return &Reader{r: bufio.NewReaderSize(src, 1<<20), off: base}
}

// Close closes the file opened by Open.
func (r *Reader) Close() error {
	if r.f != nil {
		return r.f.Close()
	}
	return nil
}

func (r *Reader) uvarint() (uint64, error) {
	var x uint64
	var s uint
	for i := 0; i < 10; i++ {
		b, err := r.r.ReadByte()
		if err != nil {
			if i > 0 && err == io.EOF {
				return 0, ErrTruncated
			}
			return 0, err
		}
		r.off++
		if b < 0x80 {
			return x | uint64(b)<<s, nil
		}
		x |= uint64(b&0x7f) << s
		s += 7
	}
	return 0, ErrTruncated
}

// Next reads the next record; it returns io.EOF at the end of the stream.
func (r *Reader) Next() (Record, error) {
	return r.next(true)
}

// NextHeader reads the next record's framing and skips its payload.
func (r *Reader) NextHeader() (Record, error) {
	return r.next(false)
}

func (r *Reader) next(payload bool) (Record, error) {
	rec := Record{Offset: r.off}
	cmd, err := r.uvarint()
	if err != nil {
		return rec, err
	}
	tick, err := r.uvarint()
	if err != nil {
		return rec, ErrTruncated
	}
	size, err := r.uvarint()
	if err != nil || size > 1<<30 {
		return rec, ErrTruncated
	}
	rec.Kind = int32(cmd) &^ Compressed
	rec.Compressed = int32(cmd)&Compressed != 0
	rec.Tick = uint32(tick)
	rec.Size = int(size)
	if !payload {
		if _, err := r.r.Discard(int(size)); err != nil {
			return rec, ErrTruncated
		}
		r.off += int64(size)
		return rec, nil
	}
	buf := make([]byte, size)
	if _, err := io.ReadFull(r.r, buf); err != nil {
		return rec, ErrTruncated
	}
	r.off += int64(size)
	if rec.Compressed && !r.Raw {
		if buf, err = snappy.Decode(nil, buf); err != nil {
			return rec, fmt.Errorf("demofile: record at %d: %w", rec.Offset, err)
		}
	}
	rec.Payload = buf
	return rec, nil
}

// Writer writes a demo file.
type Writer struct {
	f   *os.File
	w   *bufio.Writer
	off int64
	// Compress snappy-compresses payloads of at least this many bytes; 0 disables it.
	Compress int
}

// Create creates path and writes a header with zero offsets.
func Create(path string) (*Writer, error) {
	f, err := os.Create(path)
	if err != nil {
		return nil, err
	}
	w := &Writer{f: f, w: bufio.NewWriterSize(f, 1<<20), Compress: 256}
	var h [HeaderSize]byte
	copy(h[:], Magic)
	if _, err := w.w.Write(h[:]); err != nil {
		f.Close()
		return nil, err
	}
	w.off = HeaderSize
	return w, nil
}

// Offset returns the offset the next record will have.
func (w *Writer) Offset() int64 { return w.off }

// Write appends a record and returns its offset.
func (w *Writer) Write(kind int32, tick uint32, payload []byte) (int64, error) {
	off := w.off
	cmd := kind
	if w.Compress > 0 && len(payload) >= w.Compress && kind != FileInfo && kind != Stop && kind != FileHeader {
		payload = snappy.Encode(nil, payload)
		cmd |= Compressed
	}
	var b [30]byte
	n := binary.PutUvarint(b[:], uint64(uint32(cmd)))
	n += binary.PutUvarint(b[n:], uint64(tick))
	n += binary.PutUvarint(b[n:], uint64(len(payload)))
	if _, err := w.w.Write(b[:n]); err != nil {
		return 0, err
	}
	if _, err := w.w.Write(payload); err != nil {
		return 0, err
	}
	w.off += int64(n + len(payload))
	return off, nil
}

// Close writes the header offsets and closes the file.
func (w *Writer) Close(h Header) error {
	if err := w.w.Flush(); err != nil {
		w.f.Close()
		return err
	}
	var b [8]byte
	binary.LittleEndian.PutUint32(b[:], h.FileInfoOffset)
	binary.LittleEndian.PutUint32(b[4:], h.SpawnGroupsOffset)
	if _, err := w.f.WriteAt(b[:], 8); err != nil {
		w.f.Close()
		return err
	}
	return w.f.Close()
}

// Message is one message inside a packet payload.
type Message struct {
	Kind int32
	Data []byte
}

// Messages splits a CDemoPacket data payload into its messages: ubitvar kind, varint size,
// bytes, bit-packed back to back.
func Messages(data []byte, dst []Message) ([]Message, error) {
	r := bitio.NewReader(data)
	dst = dst[:0]
	for r.Remaining() > 8 {
		kind, err := r.ReadUBitVar()
		if err != nil {
			return dst, err
		}
		size, err := r.ReadUvarint32()
		if err != nil {
			return dst, err
		}
		b, err := r.ReadBytes(int(size))
		if err != nil {
			return dst, err
		}
		dst = append(dst, Message{Kind: int32(kind), Data: b})
	}
	return dst, nil
}

// PacketWriter builds a CDemoPacket data payload.
type PacketWriter struct {
	w bitio.Writer
}

// Reset clears the packet.
func (p *PacketWriter) Reset() { p.w.Reset() }

// Add appends a message.
func (p *PacketWriter) Add(kind int32, data []byte) {
	p.w.WriteUBitVar(uint32(kind))
	p.w.WriteUvarint32(uint32(len(data)))
	p.w.WriteBytes(data)
}

// Len returns the number of messages-worth of bits written.
func (p *PacketWriter) Len() int { return p.w.Len() }

// Bytes returns a copy of the packet data.
func (p *PacketWriter) Bytes() []byte { return append([]byte(nil), p.w.Bytes()...) }

// Offset returns the file offset of the next record.
func (r *Reader) Offset() int64 { return r.off }
