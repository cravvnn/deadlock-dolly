package bitio

import "math"

// Writer appends bits low-bit first, mirroring Reader.
type Writer struct {
	buf []byte
	acc uint64
	n   uint
}

// NewWriter returns a writer whose output reuses buf's storage.
func NewWriter(buf []byte) *Writer { return &Writer{buf: buf[:0]} }

// Reset clears the writer, keeping its storage.
func (w *Writer) Reset() { w.buf, w.acc, w.n = w.buf[:0], 0, 0 }

// Len returns the number of bits written.
func (w *Writer) Len() int { return len(w.buf)*8 + int(w.n) }

// Bytes flushes the partial byte, zero-padded, and returns the output. Writing after Bytes
// continues from the next byte boundary.
func (w *Writer) Bytes() []byte {
	for w.n > 0 {
		w.buf = append(w.buf, byte(w.acc))
		w.acc >>= 8
		if w.n < 8 {
			w.n = 0
		} else {
			w.n -= 8
		}
	}
	w.acc = 0
	return w.buf
}

// WriteBits64 writes the low n (0..64) bits of v.
func (w *Writer) WriteBits64(v uint64, n int) {
	if n == 0 {
		return
	}
	if n < 64 {
		v &= 1<<uint(n) - 1
	}
	for n > 0 {
		take := 64 - int(w.n)
		if take > n {
			take = n
		}
		chunk := v
		if take < 64 {
			chunk &= 1<<uint(take) - 1
		}
		w.acc |= chunk << w.n
		w.n += uint(take)
		if take < 64 {
			v >>= uint(take)
		} else {
			v = 0
		}
		n -= take
		for w.n >= 8 {
			w.buf = append(w.buf, byte(w.acc))
			w.acc >>= 8
			w.n -= 8
		}
	}
}

// WriteBits writes the low n (0..32) bits of v.
func (w *Writer) WriteBits(v uint32, n int) { w.WriteBits64(uint64(v), n) }

// WriteBool writes one bit.
func (w *Writer) WriteBool(b bool) {
	if b {
		w.WriteBits64(1, 1)
	} else {
		w.WriteBits64(0, 1)
	}
}

// WriteByte writes eight bits.
func (w *Writer) WriteByte(b byte) error {
	w.WriteBits64(uint64(b), 8)
	return nil
}

// WriteBytes writes whole bytes.
func (w *Writer) WriteBytes(b []byte) {
	if w.n == 0 {
		w.buf = append(w.buf, b...)
		return
	}
	for _, c := range b {
		w.WriteBits64(uint64(c), 8)
	}
}

// WriteBitString writes the first n bits of a zero-aligned bit string such as one produced
// by CopyBits.
func (w *Writer) WriteBitString(b []byte, n int) {
	if w.n == 0 && n&7 == 0 {
		w.buf = append(w.buf, b[:n/8]...)
		return
	}
	pos := 0
	for n-pos >= 64 {
		w.WriteBits64(Bits64(b, pos, 64), 64)
		pos += 64
	}
	if n > pos {
		w.WriteBits64(Bits64(b, pos, n-pos), n-pos)
	}
}

// CopyFrom writes n bits of src starting at absolute bit pos.
func (w *Writer) CopyFrom(src []byte, pos, n int) {
	for n >= 64 {
		w.WriteBits64(Bits64(src, pos, 64), 64)
		pos += 64
		n -= 64
	}
	if n > 0 {
		w.WriteBits64(Bits64(src, pos, n), n)
	}
}

// WriteLEUint32 writes a little-endian uint32.
func (w *Writer) WriteLEUint32(v uint32) { w.WriteBits64(uint64(v), 32) }

// WriteLEUint64 writes a little-endian uint64.
func (w *Writer) WriteLEUint64(v uint64) { w.WriteBits64(v, 64) }

// WriteFloat32 writes an IEEE 754 binary32.
func (w *Writer) WriteFloat32(f float32) { w.WriteLEUint32(math.Float32bits(f)) }

// WriteUvarint32 writes a base-128 varint.
func (w *Writer) WriteUvarint32(v uint32) { w.WriteUvarint64(uint64(v)) }

// WriteUvarint64 writes a base-128 varint.
func (w *Writer) WriteUvarint64(v uint64) {
	for v >= 0x80 {
		w.WriteBits64(v&0x7f|0x80, 8)
		v >>= 7
	}
	w.WriteBits64(v, 8)
}

// WriteVarint32 writes a zigzag-encoded signed varint.
func (w *Writer) WriteVarint32(v int32) { w.WriteUvarint32(ZigZag32(v)) }

// WriteVarint64 writes a zigzag-encoded signed 64-bit varint.
func (w *Writer) WriteVarint64(v int64) { w.WriteUvarint64(uint64(v<<1) ^ uint64(v>>63)) }

// UBitVarBits returns the encoded size of v as a ubitvar.
func UBitVarBits(v uint32) int {
	switch {
	case v < 1<<4:
		return 6
	case v < 1<<8:
		return 10
	case v < 1<<12:
		return 14
	}
	return 34
}

// WriteUBitVar writes Valve's ubitvar in its shortest form.
func (w *Writer) WriteUBitVar(v uint32) {
	switch {
	case v < 1<<4:
		w.WriteBits(v, 6)
	case v < 1<<8:
		w.WriteBits(v&0x0f|0x10, 6)
		w.WriteBits(v>>4, 4)
	case v < 1<<12:
		w.WriteBits(v&0x0f|0x20, 6)
		w.WriteBits(v>>4, 8)
	default:
		w.WriteBits(v&0x0f|0x30, 6)
		w.WriteBits(v>>4, 28)
	}
}

// UBitVarFPBits returns the encoded size of v as a field-path varint.
func UBitVarFPBits(v int) int {
	switch {
	case v < 1<<2:
		return 3
	case v < 1<<4:
		return 6
	case v < 1<<10:
		return 13
	case v < 1<<17:
		return 21
	}
	return 35
}

// WriteUBitVarFP writes the field-path varint in its shortest form.
func (w *Writer) WriteUBitVarFP(v int) {
	switch {
	case v < 1<<2:
		w.WriteBits64(1, 1)
		w.WriteBits(uint32(v), 2)
	case v < 1<<4:
		w.WriteBits64(0b10, 2)
		w.WriteBits(uint32(v), 4)
	case v < 1<<10:
		w.WriteBits64(0b100, 3)
		w.WriteBits(uint32(v), 10)
	case v < 1<<17:
		w.WriteBits64(0b1000, 4)
		w.WriteBits(uint32(v), 17)
	default:
		w.WriteBits64(0, 4)
		w.WriteBits(uint32(v), 31)
	}
}

// UvarintBits returns the encoded size of v as a base-128 varint.
func UvarintBits(v uint64) int {
	n := 8
	for v >= 0x80 {
		v >>= 7
		n += 8
	}
	return n
}

// WriteString writes a NUL-terminated string.
func (w *Writer) WriteString(s string) {
	if w.n == 0 {
		w.buf = append(w.buf, s...)
		w.buf = append(w.buf, 0)
		return
	}
	for i := 0; i < len(s); i++ {
		w.WriteBits64(uint64(s[i]), 8)
	}
	w.WriteBits64(0, 8)
}

// WriteCoordRaw writes a coordinate in its raw wire form.
func (w *Writer) WriteCoordRaw(c Coord) {
	w.WriteBool(c.HasInt)
	w.WriteBool(c.HasFrac)
	if !c.HasInt && !c.HasFrac {
		return
	}
	w.WriteBool(c.Neg)
	if c.HasInt {
		w.WriteBits(c.Int, 14)
	}
	if c.HasFrac {
		w.WriteBits(c.Frac, 5)
	}
}

// WriteNormalRaw writes a sign bit and an 11-bit magnitude.
func (w *Writer) WriteNormalRaw(n Normal) {
	w.WriteBool(n.Neg)
	w.WriteBits(n.V, 11)
}

// WriteAngle writes an n-bit raw angle.
func (w *Writer) WriteAngle(v uint32, n int) { w.WriteBits(v, n) }

// WriteQAnglePrecise writes presence bits and the present 20-bit angles.
func (w *Writer) WriteQAnglePrecise(q QAnglePrecise) {
	for _, h := range q.Has {
		w.WriteBool(h)
	}
	for i, h := range q.Has {
		if h {
			w.WriteBits(q.V[i], 20)
		}
	}
}
