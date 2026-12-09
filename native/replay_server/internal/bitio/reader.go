// Package bitio reads and writes the little-endian, low-bit-first bit streams Source 2 uses
// inside packet payloads: entity data, string-table data and packet message framing.
package bitio

import (
	"encoding/binary"
	"errors"
	"math"
)

var (
	ErrOverflow      = errors.New("bitio: read past end of buffer")
	ErrInvalidVarint = errors.New("bitio: malformed varint")
	ErrStringTooLong = errors.New("bitio: string longer than limit")
)

// Reader reads bits from buf starting at bit position pos. Position is absolute, so a caller
// can record where a value starts and ends and copy that span verbatim.
type Reader struct {
	buf []byte
	pos int
	end int
}

// NewReader returns a reader over every bit of buf.
func NewReader(buf []byte) *Reader { return &Reader{buf: buf, end: len(buf) * 8} }

// Reset points r at buf from bit 0.
func (r *Reader) Reset(buf []byte) { r.buf, r.pos, r.end = buf, 0, len(buf)*8 }

// Buf returns the underlying buffer.
func (r *Reader) Buf() []byte { return r.buf }

// Pos returns the absolute bit position of the next read.
func (r *Reader) Pos() int { return r.pos }

// Remaining returns the number of unread bits.
func (r *Reader) Remaining() int { return r.end - r.pos }

// Seek moves the read position to an absolute bit offset.
func (r *Reader) Seek(pos int) error {
	if pos < 0 || pos > r.end {
		return ErrOverflow
	}
	r.pos = pos
	return nil
}

// Skip advances n bits.
func (r *Reader) Skip(n int) error {
	if n < 0 || n > r.end-r.pos {
		return ErrOverflow
	}
	r.pos += n
	return nil
}

// peek64 returns up to 64 bits starting at pos without bounds checks against end.
func peek64(buf []byte, pos int) uint64 {
	i := pos >> 3
	sh := uint(pos & 7)
	var v uint64
	if i+8 <= len(buf) {
		v = binary.LittleEndian.Uint64(buf[i:])
	} else {
		var tmp [8]byte
		copy(tmp[:], buf[i:])
		v = binary.LittleEndian.Uint64(tmp[:])
	}
	v >>= sh
	if sh != 0 && i+8 < len(buf) {
		v |= uint64(buf[i+8]) << (64 - sh)
	}
	return v
}

// Bits64 returns n (0..64) bits of buf starting at absolute bit pos.
func Bits64(buf []byte, pos, n int) uint64 {
	if n == 0 {
		return 0
	}
	v := peek64(buf, pos)
	if n < 64 {
		v &= 1<<uint(n) - 1
	}
	return v
}

// ReadBits64 reads n (0..64) bits.
func (r *Reader) ReadBits64(n int) (uint64, error) {
	if n < 0 || n > 64 || n > r.end-r.pos {
		return 0, ErrOverflow
	}
	v := Bits64(r.buf, r.pos, n)
	r.pos += n
	return v, nil
}

// ReadBits reads n (0..32) bits.
func (r *Reader) ReadBits(n int) (uint32, error) {
	if n > 32 {
		return 0, ErrOverflow
	}
	v, err := r.ReadBits64(n)
	return uint32(v), err
}

// ReadBool reads one bit.
func (r *Reader) ReadBool() (bool, error) {
	if r.pos >= r.end {
		return false, ErrOverflow
	}
	v := r.buf[r.pos>>3]>>(uint(r.pos)&7)&1 == 1
	r.pos++
	return v, nil
}

// ReadByte reads eight bits.
func (r *Reader) ReadByte() (byte, error) {
	v, err := r.ReadBits64(8)
	return byte(v), err
}

// ReadBytes reads n whole bytes. Aligned reads alias the buffer.
func (r *Reader) ReadBytes(n int) ([]byte, error) {
	if n < 0 || n*8 > r.end-r.pos {
		return nil, ErrOverflow
	}
	if r.pos&7 == 0 {
		b := r.buf[r.pos>>3 : r.pos>>3+n]
		r.pos += n * 8
		return b, nil
	}
	b := make([]byte, n)
	for i := range b {
		b[i] = byte(Bits64(r.buf, r.pos, 8))
		r.pos += 8
	}
	return b, nil
}

// ReadBitsAsBytes reads n bits into a fresh slice, low bit first; unused high bits of the
// last byte are zero.
func (r *Reader) ReadBitsAsBytes(n int) ([]byte, error) {
	if n < 0 || n > r.end-r.pos {
		return nil, ErrOverflow
	}
	b := CopyBits(nil, r.buf, r.pos, n)
	r.pos += n
	return b, nil
}

// CopyBits appends the n bits of src starting at bit pos to dst as a zero-aligned bit string.
func CopyBits(dst []byte, src []byte, pos, n int) []byte {
	for n >= 64 {
		dst = binary.LittleEndian.AppendUint64(dst, peek64(src, pos))
		pos += 64
		n -= 64
	}
	if n > 0 {
		v := Bits64(src, pos, n)
		for k := 0; k < (n+7)/8; k++ {
			dst = append(dst, byte(v>>(8*uint(k))))
		}
	}
	return dst
}

// ReadLEUint32 reads a little-endian uint32.
func (r *Reader) ReadLEUint32() (uint32, error) {
	v, err := r.ReadBits64(32)
	return uint32(v), err
}

// ReadLEUint64 reads a little-endian uint64.
func (r *Reader) ReadLEUint64() (uint64, error) { return r.ReadBits64(64) }

// ReadFloat32 reads an IEEE 754 binary32.
func (r *Reader) ReadFloat32() (float32, error) {
	v, err := r.ReadLEUint32()
	return math.Float32frombits(v), err
}

// ReadUvarint32 reads a base-128 varint of at most five bytes.
func (r *Reader) ReadUvarint32() (uint32, error) {
	var x uint32
	var s uint
	for i := 0; i < 5; i++ {
		b, err := r.ReadByte()
		if err != nil {
			return 0, err
		}
		if b < 0x80 {
			if i == 4 && b > 0x0f {
				return 0, ErrInvalidVarint
			}
			return x | uint32(b)<<s, nil
		}
		x |= uint32(b&0x7f) << s
		s += 7
	}
	return 0, ErrInvalidVarint
}

// ReadUvarint64 reads a base-128 varint of at most ten bytes.
func (r *Reader) ReadUvarint64() (uint64, error) {
	var x uint64
	var s uint
	for i := 0; i < 10; i++ {
		b, err := r.ReadByte()
		if err != nil {
			return 0, err
		}
		if b < 0x80 {
			if i == 9 && b > 1 {
				return 0, ErrInvalidVarint
			}
			return x | uint64(b)<<s, nil
		}
		x |= uint64(b&0x7f) << s
		s += 7
	}
	return 0, ErrInvalidVarint
}

// ReadVarint32 reads a zigzag-encoded signed varint.
func (r *Reader) ReadVarint32() (int32, error) {
	v, err := r.ReadUvarint32()
	return UnZigZag32(v), err
}

// ReadVarint64 reads a zigzag-encoded signed 64-bit varint.
func (r *Reader) ReadVarint64() (int64, error) {
	v, err := r.ReadUvarint64()
	return int64(v>>1) ^ -int64(v&1), err
}

// UnZigZag32 decodes a zigzag value.
func UnZigZag32(v uint32) int32 { return int32(v>>1) ^ -int32(v&1) }

// ZigZag32 encodes a signed value with zigzag.
func ZigZag32(v int32) uint32 { return uint32(v<<1) ^ uint32(v>>31) }

// ReadUBitVar reads Valve's ubitvar: six bits whose top two select 0, 4, 8 or 28 more bits.
func (r *Reader) ReadUBitVar() (uint32, error) {
	v, err := r.ReadBits(6)
	if err != nil {
		return 0, err
	}
	var extra int
	switch v & 0x30 {
	case 0x10:
		extra = 4
	case 0x20:
		extra = 8
	case 0x30:
		extra = 28
	default:
		return v, nil
	}
	x, err := r.ReadBits(extra)
	return v&0x0f | x<<4, err
}

// ReadUBitVarFP reads the field-path varint: unary-prefixed widths of 2, 4, 10, 17 or 31 bits.
func (r *Reader) ReadUBitVarFP() (int, error) {
	for _, n := range [...]int{2, 4, 10, 17} {
		b, err := r.ReadBool()
		if err != nil {
			return 0, err
		}
		if b {
			v, err := r.ReadBits(n)
			return int(v), err
		}
	}
	v, err := r.ReadBits(31)
	return int(v), err
}

// ReadString reads a NUL-terminated string.
func (r *Reader) ReadString() (string, error) { return r.ReadStringMax(1 << 20) }

// ReadStringMax reads a NUL-terminated string of at most max bytes.
func (r *Reader) ReadStringMax(max int) (string, error) {
	b := make([]byte, 0, 32)
	for {
		c, err := r.ReadByte()
		if err != nil {
			return "", err
		}
		if c == 0 {
			return string(b), nil
		}
		if len(b) == max {
			return "", ErrStringTooLong
		}
		b = append(b, c)
	}
}

// Coord is the raw wire form of a Valve coordinate: presence of the integer and fraction
// parts, the sign, the 14-bit integer minus one and the 5-bit fraction.
type Coord struct {
	HasInt, HasFrac, Neg bool
	Int, Frac            uint32
}

// ReadCoordRaw reads a coordinate without converting it to a float.
func (r *Reader) ReadCoordRaw() (Coord, error) {
	var c Coord
	var err error
	if c.HasInt, err = r.ReadBool(); err != nil {
		return c, err
	}
	if c.HasFrac, err = r.ReadBool(); err != nil {
		return c, err
	}
	if !c.HasInt && !c.HasFrac {
		return c, nil
	}
	if c.Neg, err = r.ReadBool(); err != nil {
		return c, err
	}
	if c.HasInt {
		if c.Int, err = r.ReadBits(14); err != nil {
			return c, err
		}
	}
	if c.HasFrac {
		c.Frac, err = r.ReadBits(5)
	}
	return c, err
}

// Float returns the coordinate's value.
func (c Coord) Float() float32 {
	var v float32
	if c.HasInt {
		v = float32(c.Int + 1)
	}
	if c.HasFrac {
		v += float32(c.Frac) * (1.0 / 32)
	}
	if c.Neg {
		v = -v
	}
	return v
}

// ReadCoord reads a coordinate as a float.
func (r *Reader) ReadCoord() (float32, error) {
	c, err := r.ReadCoordRaw()
	return c.Float(), err
}

// Normal is the raw wire form of an 11-bit normal component.
type Normal struct {
	Neg bool
	V   uint32
}

// ReadNormalRaw reads a sign bit and an 11-bit magnitude.
func (r *Reader) ReadNormalRaw() (Normal, error) {
	var n Normal
	var err error
	if n.Neg, err = r.ReadBool(); err != nil {
		return n, err
	}
	n.V, err = r.ReadBits(11)
	return n, err
}

// Float returns the component's value.
func (n Normal) Float() float32 {
	v := float32(n.V) * float32(1.0/(float32(1<<11)-1.0))
	if n.Neg {
		v = -v
	}
	return v
}

// ReadAngle reads an n-bit angle as a raw integer.
func (r *Reader) ReadAngle(n int) (uint32, error) { return r.ReadBits(n) }

// AngleFloat converts an n-bit raw angle to degrees.
func AngleFloat(v uint32, n int) float32 { return float32(v) * 360.0 / float32(uint64(1)<<uint(n)) }

// QAnglePrecise is the raw form of a qangle_precise value: per-axis presence and 20-bit angles.
type QAnglePrecise struct {
	Has [3]bool
	V   [3]uint32
}

// ReadQAnglePrecise reads three presence bits and the present 20-bit angles.
func (r *Reader) ReadQAnglePrecise() (QAnglePrecise, error) {
	var q QAnglePrecise
	for i := range q.Has {
		b, err := r.ReadBool()
		if err != nil {
			return q, err
		}
		q.Has[i] = b
	}
	for i := range q.V {
		if q.Has[i] {
			v, err := r.ReadBits(20)
			if err != nil {
				return q, err
			}
			q.V[i] = v
		}
	}
	return q, nil
}
