package demofile

import (
	"bufio"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"os"
	"sync"

	"github.com/klauspost/compress/snappy"
	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/bitio"
)

var (
	readerPoolSmall = sync.Pool{New: func() any { return bufio.NewReaderSize(nil, 64<<10) }}
	readerPoolLarge = sync.Pool{New: func() any { return bufio.NewReaderSize(nil, 1<<20) }}
)

const (
	poolNone  uint8 = 0
	poolSmall uint8 = 1
	poolLarge uint8 = 2
)

// Magic is the PBDEMS2 signature.
const Magic = "PBDEMS2\x00"

const HeaderSize = 16

const Compressed = int32(protocol.EDemoCommands_DEM_IsCompressed)

const SignonTick = ^uint32(0)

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

type Header struct {
	FileInfoOffset    uint32
	SpawnGroupsOffset uint32
}

type Record struct {
	Kind       int32
	Compressed bool
	Tick       uint32
	// Offset is the file offset of the record's command varint.
	Offset int64
	Size int
	Payload []byte
}

type Reader struct {
	r        *bufio.Reader
	poolKind uint8
	f        *os.File
	off      int64
	Header   Header
	Raw      bool
}

func getBufReader(src io.Reader, hint int64) (*bufio.Reader, uint8) {
	if hint > 0 && hint <= 64<<10 {
		br := readerPoolSmall.Get().(*bufio.Reader)
		br.Reset(src)
		return br, poolSmall
	}
	br := readerPoolLarge.Get().(*bufio.Reader)
	br.Reset(src)
	return br, poolLarge
}

func putBufReader(br *bufio.Reader, kind uint8) {
	if br == nil {
		return
	}
	br.Reset(nil)
	switch kind {
	case poolSmall:
		readerPoolSmall.Put(br)
	case poolLarge:
		readerPoolLarge.Put(br)
	}
}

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

func NewReader(src io.Reader) (*Reader, error) {
	br, kind := getBufReader(src, 0)
	var h [HeaderSize]byte
	if _, err := io.ReadFull(br, h[:]); err != nil || string(h[:8]) != Magic {
		putBufReader(br, kind)
		return nil, ErrBadMagic
	}
	return &Reader{
		r:        br,
		poolKind: kind,
		off:      HeaderSize,
		Header: Header{
			FileInfoOffset:    binary.LittleEndian.Uint32(h[8:]),
			SpawnGroupsOffset: binary.LittleEndian.Uint32(h[12:]),
		},
	}, nil
}

// NewSectionReader reads records from src, which starts at file offset base, without a header.
func NewSectionReader(src io.Reader, base int64) *Reader {
	br, kind := getBufReader(src, 0)
	return &Reader{r: br, poolKind: kind, off: base}
}

// NewSectionReaderSize reads records from src with a pooled 64 KiB buffer when hint fits.
func NewSectionReaderSize(src io.Reader, base, hint int64) *Reader {
	br, kind := getBufReader(src, hint)
	return &Reader{r: br, poolKind: kind, off: base}
}

func (r *Reader) Close() error {
	if r.r != nil {
		putBufReader(r.r, r.poolKind)
		r.r = nil
		r.poolKind = poolNone
	}
	if r.f != nil {
		f := r.f
		r.f = nil
		return f.Close()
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

func (r *Reader) Next() (Record, error) {
	return r.next(true)
}

func (r *Reader) NextHeader() (Record, error) {
	return r.next(false)
}

// NextReuse reads the next record into rec, reusing rawBuf for the wire payload and decBuf
// for Snappy decompression. rec.Payload aliases *rawBuf or *decBuf until the next call.
func (r *Reader) NextReuse(rec *Record, rawBuf, decBuf *[]byte) error {
	*rec = Record{Offset: r.off}
	cmd, err := r.uvarint()
	if err != nil {
		return err
	}
	tick, err := r.uvarint()
	if err != nil {
		return ErrTruncated
	}
	size, err := r.uvarint()
	if err != nil || size > 1<<30 {
		return ErrTruncated
	}
	rec.Kind = int32(cmd) &^ Compressed
	rec.Compressed = int32(cmd)&Compressed != 0
	rec.Tick = uint32(tick)
	rec.Size = int(size)
	n := int(size)
	var buf []byte
	if rawBuf != nil {
		if cap(*rawBuf) < n {
			*rawBuf = make([]byte, n)
		} else {
			*rawBuf = (*rawBuf)[:n]
		}
		buf = *rawBuf
	} else {
		buf = make([]byte, n)
	}
	if _, err := io.ReadFull(r.r, buf); err != nil {
		return ErrTruncated
	}
	r.off += int64(n)
	if rec.Compressed && !r.Raw {
		dl, err := snappy.DecodedLen(buf)
		if err != nil {
			return fmt.Errorf("demofile: record at %d: %w", rec.Offset, err)
		}
		var dst []byte
		if decBuf != nil {
			if cap(*decBuf) < dl {
				*decBuf = make([]byte, dl)
			} else {
				*decBuf = (*decBuf)[:dl]
			}
			dst = *decBuf
		}
		out, err := snappy.Decode(dst, buf)
		if err != nil {
			return fmt.Errorf("demofile: record at %d: %w", rec.Offset, err)
		}
		if decBuf != nil {
			*decBuf = out
		}
		rec.Payload = out
		return nil
	}
	rec.Payload = buf
	return nil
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
		if r.f != nil && int(size) > r.r.Buffered() {
			nextOff := r.off + int64(size)
			if _, err := r.f.Seek(nextOff, io.SeekStart); err != nil {
				return rec, ErrTruncated
			}
			r.r.Reset(r.f)
			r.off = nextOff
			return rec, nil
		}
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

type Writer struct {
	f   *os.File
	w   *bufio.Writer
	off int64
	Compress int
}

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

type Message struct {
	Kind int32
	Data []byte
}

var ErrBadPacket = errors.New("demofile: malformed CDemoPacket")

// PacketData extracts CDemoPacket.data (field 3, wire type 2) without copying.
func PacketData(payload []byte) ([]byte, error) {
	var data []byte
	b := payload
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return nil, ErrBadPacket
		}
		b = b[n:]
		switch tag & 7 {
		case 0:
			_, m := binary.Uvarint(b)
			if m <= 0 {
				return nil, ErrBadPacket
			}
			b = b[m:]
		case 1:
			if len(b) < 8 {
				return nil, ErrBadPacket
			}
			b = b[8:]
		case 5:
			if len(b) < 4 {
				return nil, ErrBadPacket
			}
			b = b[4:]
		case 2:
			l, m := binary.Uvarint(b)
			if m <= 0 || l > uint64(len(b)-m) {
				return nil, ErrBadPacket
			}
			if tag>>3 == 3 {
				data = b[m : m+int(l)]
			}
			b = b[m+int(l):]
		default:
			return nil, ErrBadPacket
		}
	}
	return data, nil
}

func Messages(data []byte, dst []Message) ([]Message, error) {
	var r bitio.Reader
	r.Reset(data)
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

// ForEachMessage streams messages out of a packet payload. Unwanted kinds are skipped in O(1)
// without copying; wanted payloads alias data when byte-aligned or reuse scratch when unaligned.
func ForEachMessage(data []byte, want func(kind int32) bool, scratch *[]byte, fn func(kind int32, payload []byte) error) error {
	var r bitio.Reader
	r.Reset(data)
	for r.Remaining() > 8 {
		kind, err := r.ReadUBitVar()
		if err != nil {
			return err
		}
		size, err := r.ReadUvarint32()
		if err != nil {
			return err
		}
		k := int32(kind)
		sz := int(size)
		if want != nil && !want(k) {
			if err := r.Skip(sz * 8); err != nil {
				return err
			}
			continue
		}
		var b []byte
		if r.Pos()&7 == 0 {
			b, err = r.ReadBytes(sz)
			if err != nil {
				return err
			}
		} else {
			var dst []byte
			if scratch != nil {
				dst = *scratch
			}
			b, err = r.ReadBytesInto(dst, sz)
			if err != nil {
				return err
			}
			if scratch != nil {
				*scratch = b
			}
		}
		if err := fn(k, b); err != nil {
			return err
		}
	}
	return nil
}

type PacketWriter struct {
	w bitio.Writer
}

func (p *PacketWriter) Reset() { p.w.Reset() }

func (p *PacketWriter) Add(kind int32, data []byte) {
	p.w.WriteUBitVar(uint32(kind))
	p.w.WriteUvarint32(uint32(len(data)))
	p.w.WriteBytes(data)
}

func (p *PacketWriter) Len() int { return p.w.Len() }

func (p *PacketWriter) Bytes() []byte { return append([]byte(nil), p.w.Bytes()...) }

// Offset returns the file offset of the next record.
func (r *Reader) Offset() int64 { return r.off }
