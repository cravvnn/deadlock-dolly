package s2

import (
	"encoding/binary"
	"errors"
	"math"

	"dolly/replay_server/internal/bitio"
)

// DecKind names one wire encoding of an entity field value.
type DecKind uint8

const (
	DBool DecKind = iota
	DComponent
	DFixed8
	DFixed8Signed
	DUvarint32
	DVarint32
	DAbilitySlot
	DUvarint64
	DFixed64
	DFloat32
	DCoord
	DSimTime
	DRuneTime
	DQuantized
	DVector
	DNormal3
	DQAnglePitchYaw
	DQAnglePrecise
	DQAngleBits
	DQAngleFloat
	DQAngleCoord
	DString
	DBinaryBlock
	numDecKinds
)

var decKindNames = [numDecKinds]string{
	"bool", "component", "fixed8", "fixed8_signed", "uvarint32", "varint32", "ability_slot",
	"uvarint64", "fixed64", "float32", "coord", "simtime", "runetime", "quantized", "vector",
	"normal3", "qangle_pitch_yaw", "qangle_precise", "qangle_bits", "qangle_float",
	"qangle_coord", "string", "binary_block",
}

func (k DecKind) String() string {
	if k < numDecKinds {
		return decKindNames[k]
	}
	return "unknown"
}

// Decoder reads one field value. Values are kept as raw wire bits; Skip only needs to know
// how many bits a value spans, and the typed helpers below interpret the bits on demand.
type Decoder struct {
	Kind DecKind
	Bits int
	// Q is the quantizer for DQuantized.
	Q *Quantized
	N    int
	Elem *Decoder
}

var (
	decBool        = &Decoder{Kind: DBool}
	decComponent   = &Decoder{Kind: DComponent}
	decFixed8      = &Decoder{Kind: DFixed8}
	decFixed8S     = &Decoder{Kind: DFixed8Signed}
	decUvarint32   = &Decoder{Kind: DUvarint32}
	decVarint32    = &Decoder{Kind: DVarint32}
	decAbilitySlot = &Decoder{Kind: DAbilitySlot}
	decUvarint64   = &Decoder{Kind: DUvarint64}
	decFixed64     = &Decoder{Kind: DFixed64}
	decFloat32     = &Decoder{Kind: DFloat32}
	decCoord       = &Decoder{Kind: DCoord}
	decSimTime     = &Decoder{Kind: DSimTime}
	decRuneTime    = &Decoder{Kind: DRuneTime}
	decNormal3     = &Decoder{Kind: DNormal3}
	decQPrecise    = &Decoder{Kind: DQAnglePrecise}
	decQFloat      = &Decoder{Kind: DQAngleFloat}
	decQCoord      = &Decoder{Kind: DQAngleCoord}
	decString      = &Decoder{Kind: DString}
	decBinaryBlock = &Decoder{Kind: DBinaryBlock}
)

var ErrBadValue = errors.New("s2: malformed field value")

const maxStringBytes = 1 << 16

func (d *Decoder) Skip(r *bitio.Reader) error {
	switch d.Kind {
	case DBool, DComponent:
		return r.Skip(1)
	case DFixed8, DFixed8Signed:
		return r.Skip(8)
	case DUvarint32, DVarint32, DAbilitySlot, DSimTime:
		_, err := r.ReadUvarint32()
		return err
	case DUvarint64:
		_, err := r.ReadUvarint64()
		return err
	case DFixed64:
		return r.Skip(64)
	case DFloat32:
		return r.Skip(32)
	case DCoord:
		_, err := r.ReadCoordRaw()
		return err
	case DRuneTime:
		return r.Skip(4)
	case DQuantized:
		_, err := d.Q.ReadRaw(r)
		return err
	case DVector:
		for i := 0; i < d.N; i++ {
			if err := d.Elem.Skip(r); err != nil {
				return err
			}
		}
		return nil
	case DNormal3:
		hasX, err := r.ReadBool()
		if err != nil {
			return err
		}
		hasY, err := r.ReadBool()
		if err != nil {
			return err
		}
		n := 1
		if hasX {
			n += 12
		}
		if hasY {
			n += 12
		}
		return r.Skip(n)
	case DQAnglePitchYaw:
		return r.Skip(2 * d.Bits)
	case DQAngleBits:
		return r.Skip(3 * d.Bits)
	case DQAngleFloat:
		return r.Skip(96)
	case DQAnglePrecise:
		_, err := r.ReadQAnglePrecise()
		return err
	case DQAngleCoord:
		var has [3]bool
		for i := range has {
			b, err := r.ReadBool()
			if err != nil {
				return err
			}
			has[i] = b
		}
		for _, h := range has {
			if h {
				if _, err := r.ReadCoordRaw(); err != nil {
					return err
				}
			}
		}
		return nil
	case DString:
		for i := 0; ; i++ {
			c, err := r.ReadByte()
			if err != nil {
				return err
			}
			if c == 0 {
				return nil
			}
			if i >= maxStringBytes {
				return ErrBadValue
			}
		}
	case DBinaryBlock:
		n, err := r.ReadUvarint32()
		if err != nil {
			return err
		}
		return r.Skip(int(n) * 8)
	}
	return ErrBadValue
}

// Value is one field's raw wire bits. Values of up to 128 bits live inline in W (low 64
// bits) and W1 (high 64 bits); longer values keep their zero-aligned bit string in X.
// N == 0 means "not set".
type Value struct {
	W  uint64
	W1 uint64
	X  []byte
	N  uint32
}

func (v Value) IsSet() bool { return v.N != 0 }

func (v Value) Equal(o Value) bool {
	if v.N != o.N || v.W != o.W || v.W1 != o.W1 {
		return false
	}
	if v.N <= 128 {
		return true
	}
	return string(v.X) == string(o.X)
}

func ReadValue(r *bitio.Reader, d *Decoder) (Value, error) {
	start := r.Pos()
	if err := d.Skip(r); err != nil {
		return Value{}, err
	}
	return Span(r.Buf(), start, r.Pos()-start), nil
}

func Span(buf []byte, pos, n int) Value {
	if n <= 64 {
		return Value{W: bitio.Bits64(buf, pos, n), N: uint32(n)}
	}
	if n <= 128 {
		return Value{
			W:  bitio.Bits64(buf, pos, 64),
			W1: bitio.Bits64(buf, pos+64, n-64),
			N:  uint32(n),
		}
	}
	return Value{X: bitio.CopyBits(nil, buf, pos, n), N: uint32(n)}
}

func (v Value) Write(w *bitio.Writer) {
	if v.N <= 64 {
		w.WriteBits64(v.W, int(v.N))
		return
	}
	if v.N <= 128 {
		w.WriteBits64(v.W, 64)
		w.WriteBits64(v.W1, int(v.N-64))
		return
	}
	w.WriteBitString(v.X, int(v.N))
}

func (v Value) Reader() *bitio.Reader {
	if v.N <= 64 {
		var b [8]byte
		binary.LittleEndian.PutUint64(b[:], v.W)
		return bitio.NewReader(b[:(v.N+7)/8])
	}
	if v.N <= 128 {
		var b [16]byte
		binary.LittleEndian.PutUint64(b[:8], v.W)
		binary.LittleEndian.PutUint64(b[8:], v.W1)
		return bitio.NewReader(b[:(v.N+7)/8])
	}
	return bitio.NewReader(v.X)
}

func Encode(fn func(w *bitio.Writer)) Value {
	var w bitio.Writer
	fn(&w)
	n := w.Len()
	return Span(w.Bytes(), 0, n)
}

func (v Value) Float32() float32 { return math.Float32frombits(uint32(v.W)) }

func FloatValue(f float32) Value { return Value{W: uint64(math.Float32bits(f)), N: 32} }

func (v Value) Uvarint() (uint64, bool) {
	nbytes := int((v.N + 7) / 8)
	if nbytes == 0 {
		return 0, false
	}
	if v.N <= 128 {
		var x uint64
		var s uint
		limit := nbytes
		if limit > 10 {
			limit = 10
		}
		for i := 0; i < limit; i++ {
			var b byte
			if i < 8 {
				b = byte(v.W >> (8 * uint(i)))
			} else {
				b = byte(v.W1 >> (8 * uint(i-8)))
			}
			if b < 0x80 {
				if i == 9 && b > 1 {
					return 0, false
				}
				return x | uint64(b)<<s, true
			}
			x |= uint64(b&0x7f) << s
			s += 7
		}
		return 0, false
	}
	x, err := v.Reader().ReadUvarint64()
	return x, err == nil
}

func UvarintValue(x uint64) Value {
	var w0, w1 uint64
	var i uint
	for x >= 0x80 {
		b := uint64((x & 0x7f) | 0x80)
		if i < 8 {
			w0 |= b << (8 * i)
		} else {
			w1 |= b << (8 * (i - 8))
		}
		x >>= 7
		i++
	}
	if i < 8 {
		w0 |= x << (8 * i)
	} else {
		w1 |= x << (8 * (i - 8))
	}
	return Value{W: w0, W1: w1, N: uint32((i + 1) * 8)}
}

// Bits interprets a value of up to 64 bits as an unsigned integer.
func (v Value) Bits() uint64 { return v.W }

func (d *Decoder) Zero() Value {
	return Encode(func(w *bitio.Writer) { d.writeZero(w) })
}

func (d *Decoder) writeZero(w *bitio.Writer) {
	switch d.Kind {
	case DBool, DComponent:
		w.WriteBits(0, 1)
	case DFixed8, DFixed8Signed:
		w.WriteBits(0, 8)
	case DUvarint32, DVarint32, DAbilitySlot, DSimTime, DUvarint64, DString, DBinaryBlock:
		w.WriteBits(0, 8)
	case DFixed64:
		w.WriteBits64(0, 64)
	case DFloat32:
		w.WriteBits(0, 32)
	case DCoord:
		w.WriteBits(0, 2)
	case DRuneTime:
		w.WriteBits(0, 4)
	case DQuantized:
		q := d.Q
		switch {
		case q.Flags&QEncodeZero != 0:
			if q.Flags&QRoundDown != 0 {
				w.WriteBool(false)
			}
			if q.Flags&QRoundUp != 0 {
				w.WriteBool(false)
			}
			w.WriteBool(true)
		case q.Low == 0 && q.Flags&QRoundDown != 0:
			w.WriteBool(true)
		default:
			if q.Flags&QRoundDown != 0 {
				w.WriteBool(false)
			}
			if q.Flags&QRoundUp != 0 {
				w.WriteBool(false)
			}
			step := uint32(0)
			if q.Low < 0 && q.High > 0 {
				step = uint32(-q.Low * q.highLowMul)
			}
			w.WriteBits(step, q.Bits)
		}
	case DVector:
		for i := 0; i < d.N; i++ {
			d.Elem.writeZero(w)
		}
	case DNormal3:
		w.WriteBits(0, 3)
	case DQAnglePitchYaw:
		w.WriteBits64(0, 2*d.Bits)
	case DQAngleBits:
		w.WriteBits64(0, 3*d.Bits)
	case DQAngleFloat:
		w.WriteBits64(0, 64)
		w.WriteBits64(0, 32)
	case DQAnglePrecise, DQAngleCoord:
		w.WriteBits(0, 3)
	}
}
