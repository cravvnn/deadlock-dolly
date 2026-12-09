package s2

import (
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
	// Bits is the angle width for the qangle kinds.
	Bits int
	// Q is the quantizer for DQuantized.
	Q *Quantized
	// N and Elem describe DVector.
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

// ErrBadValue reports a value that does not fit its declared encoding.
var ErrBadValue = errors.New("s2: malformed field value")

const maxStringBytes = 1 << 16

// Skip consumes one value.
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

// Value is one field's raw wire bits. Values of up to 64 bits live in W; longer values keep
// their zero-aligned bit string in X. N == 0 means "not set".
type Value struct {
	W uint64
	X []byte
	N uint32
}

// IsSet reports whether v holds a value.
func (v Value) IsSet() bool { return v.N != 0 }

// Equal reports whether two raw values are bit-identical.
func (v Value) Equal(o Value) bool {
	if v.N != o.N || v.W != o.W {
		return false
	}
	if v.N <= 64 {
		return true
	}
	return string(v.X) == string(o.X)
}

// ReadValue decodes one value with d and returns its raw bits.
func ReadValue(r *bitio.Reader, d *Decoder) (Value, error) {
	start := r.Pos()
	if err := d.Skip(r); err != nil {
		return Value{}, err
	}
	return Span(r.Buf(), start, r.Pos()-start), nil
}

// Span captures n bits of buf starting at pos as a Value.
func Span(buf []byte, pos, n int) Value {
	if n <= 64 {
		return Value{W: bitio.Bits64(buf, pos, n), N: uint32(n)}
	}
	return Value{X: bitio.CopyBits(nil, buf, pos, n), N: uint32(n)}
}

// Write appends v's bits.
func (v Value) Write(w *bitio.Writer) {
	if v.N <= 64 {
		w.WriteBits64(v.W, int(v.N))
		return
	}
	w.WriteBitString(v.X, int(v.N))
}

// Reader returns a bit reader over v.
func (v Value) Reader() *bitio.Reader {
	if v.N <= 64 {
		var b [8]byte
		for i := range b {
			b[i] = byte(v.W >> (8 * uint(i)))
		}
		r := bitio.NewReader(b[:(v.N+7)/8])
		return r
	}
	return bitio.NewReader(v.X)
}

// Encode returns the Value a writer callback produces.
func Encode(fn func(w *bitio.Writer)) Value {
	var w bitio.Writer
	fn(&w)
	n := w.Len()
	return Span(w.Bytes(), 0, n)
}

// Float32 interprets a noscale float value.
func (v Value) Float32() float32 { return math.Float32frombits(uint32(v.W)) }

// FloatValue returns a noscale float Value.
func FloatValue(f float32) Value { return Value{W: uint64(math.Float32bits(f)), N: 32} }

// Uvarint interprets a varint value.
func (v Value) Uvarint() (uint64, bool) {
	x, err := v.Reader().ReadUvarint64()
	return x, err == nil
}

// UvarintValue returns a varint Value.
func UvarintValue(x uint64) Value {
	return Encode(func(w *bitio.Writer) { w.WriteUvarint64(x) })
}

// Bits interprets a value of up to 64 bits as an unsigned integer.
func (v Value) Bits() uint64 { return v.W }

// Zero returns the encoding of the type's zero value under d: false, 0, 0.0, an empty string
// or block, a zero vector. Used when a field must go back to its default.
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
