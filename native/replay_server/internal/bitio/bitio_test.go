package bitio

import (
	"bytes"
	"math/rand/v2"
	"testing"
)

// op writes one random value and returns a check that reads it back.
type op func(w *Writer, rng *rand.Rand) func(t *testing.T, r *Reader)

func eq[T comparable](t *testing.T, name string, got T, err error, want T) {
	t.Helper()
	if err != nil {
		t.Fatalf("%s: %v", name, err)
	}
	if got != want {
		t.Fatalf("%s: got %v, want %v", name, got, want)
	}
}

// randUint returns values spread over every magnitude, so each varint length occurs.
func randUint(rng *rand.Rand, bits int) uint64 {
	n := rng.IntN(bits + 1)
	if n == 0 {
		return 0
	}
	v := rng.Uint64() >> (64 - n)
	return v
}

var ops = []op{
	func(w *Writer, rng *rand.Rand) func(*testing.T, *Reader) {
		n := 1 + rng.IntN(64)
		v := rng.Uint64() >> (64 - n)
		w.WriteBits64(v, n)
		return func(t *testing.T, r *Reader) { x, err := r.ReadBits64(n); eq(t, "bits", x, err, v) }
	},
	func(w *Writer, rng *rand.Rand) func(*testing.T, *Reader) {
		v := rng.IntN(2) == 1
		w.WriteBool(v)
		return func(t *testing.T, r *Reader) { x, err := r.ReadBool(); eq(t, "bool", x, err, v) }
	},
	func(w *Writer, rng *rand.Rand) func(*testing.T, *Reader) {
		v := uint32(randUint(rng, 32))
		w.WriteUvarint32(v)
		return func(t *testing.T, r *Reader) { x, err := r.ReadUvarint32(); eq(t, "uvarint32", x, err, v) }
	},
	func(w *Writer, rng *rand.Rand) func(*testing.T, *Reader) {
		v := randUint(rng, 64)
		w.WriteUvarint64(v)
		return func(t *testing.T, r *Reader) { x, err := r.ReadUvarint64(); eq(t, "uvarint64", x, err, v) }
	},
	func(w *Writer, rng *rand.Rand) func(*testing.T, *Reader) {
		v := int32(randUint(rng, 32))
		w.WriteVarint32(v)
		return func(t *testing.T, r *Reader) { x, err := r.ReadVarint32(); eq(t, "varint32", x, err, v) }
	},
	func(w *Writer, rng *rand.Rand) func(*testing.T, *Reader) {
		v := int64(randUint(rng, 64))
		w.WriteVarint64(v)
		return func(t *testing.T, r *Reader) { x, err := r.ReadVarint64(); eq(t, "varint64", x, err, v) }
	},
	func(w *Writer, rng *rand.Rand) func(*testing.T, *Reader) {
		v := uint32(randUint(rng, 32))
		start := w.Len()
		w.WriteUBitVar(v)
		if w.Len()-start != UBitVarBits(v) {
			panic("UBitVarBits disagrees with WriteUBitVar")
		}
		return func(t *testing.T, r *Reader) { x, err := r.ReadUBitVar(); eq(t, "ubitvar", x, err, v) }
	},
	func(w *Writer, rng *rand.Rand) func(*testing.T, *Reader) {
		v := int(randUint(rng, 31))
		start := w.Len()
		w.WriteUBitVarFP(v)
		if w.Len()-start != UBitVarFPBits(v) {
			panic("UBitVarFPBits disagrees with WriteUBitVarFP")
		}
		return func(t *testing.T, r *Reader) { x, err := r.ReadUBitVarFP(); eq(t, "ubitvarfp", x, err, v) }
	},
	func(w *Writer, rng *rand.Rand) func(*testing.T, *Reader) {
		b := make([]byte, rng.IntN(20))
		for i := range b {
			b[i] = byte('a' + rng.IntN(26))
		}
		v := string(b)
		w.WriteString(v)
		return func(t *testing.T, r *Reader) { x, err := r.ReadString(); eq(t, "string", x, err, v) }
	},
	func(w *Writer, rng *rand.Rand) func(*testing.T, *Reader) {
		v := Coord{HasInt: rng.IntN(2) == 1, HasFrac: rng.IntN(2) == 1}
		if v.HasInt || v.HasFrac {
			v.Neg = rng.IntN(2) == 1
		}
		if v.HasInt {
			v.Int = rng.Uint32N(1 << 14)
		}
		if v.HasFrac {
			v.Frac = rng.Uint32N(1 << 5)
		}
		w.WriteCoordRaw(v)
		return func(t *testing.T, r *Reader) { x, err := r.ReadCoordRaw(); eq(t, "coord", x, err, v) }
	},
	func(w *Writer, rng *rand.Rand) func(*testing.T, *Reader) {
		v := Normal{Neg: rng.IntN(2) == 1, V: rng.Uint32N(1 << 11)}
		w.WriteNormalRaw(v)
		return func(t *testing.T, r *Reader) { x, err := r.ReadNormalRaw(); eq(t, "normal", x, err, v) }
	},
	func(w *Writer, rng *rand.Rand) func(*testing.T, *Reader) {
		var v QAnglePrecise
		for i := range v.Has {
			if v.Has[i] = rng.IntN(2) == 1; v.Has[i] {
				v.V[i] = rng.Uint32N(1 << 20)
			}
		}
		w.WriteQAnglePrecise(v)
		return func(t *testing.T, r *Reader) { x, err := r.ReadQAnglePrecise(); eq(t, "qangle", x, err, v) }
	},
	func(w *Writer, rng *rand.Rand) func(*testing.T, *Reader) {
		v := make([]byte, rng.IntN(40))
		for i := range v {
			v[i] = byte(rng.Uint32())
		}
		w.WriteBytes(v)
		return func(t *testing.T, r *Reader) {
			x, err := r.ReadBytes(len(v))
			if err != nil || !bytes.Equal(x, v) {
				t.Fatalf("bytes: got %x (%v), want %x", x, err, v)
			}
		}
	},
}

// TestRoundTrip writes random value sequences starting at every bit offset 0-7 and reads
// them back.
func TestRoundTrip(t *testing.T) {
	rng := rand.New(rand.NewPCG(1, 1))
	for off := 0; off < 8; off++ {
		for seq := 0; seq < 300; seq++ {
			var w Writer
			w.WriteBits64(rng.Uint64(), off)
			var checks []func(*testing.T, *Reader)
			for i := 0; i < 1+rng.IntN(60); i++ {
				checks = append(checks, ops[rng.IntN(len(ops))](&w, rng))
			}
			end := w.Len()
			r := NewReader(w.Bytes())
			if err := r.Seek(off); err != nil {
				t.Fatal(err)
			}
			for _, c := range checks {
				c(t, r)
			}
			if r.Pos() != end {
				t.Fatalf("offset %d: read %d bits, wrote %d", off, r.Pos(), end)
			}
		}
	}
}

// TestCopy checks bit-string copies between arbitrary offsets.
func TestCopy(t *testing.T) {
	rng := rand.New(rand.NewPCG(2, 2))
	src := make([]byte, 64)
	for i := range src {
		src[i] = byte(rng.Uint32())
	}
	for i := 0; i < 2000; i++ {
		pos := rng.IntN(200)
		n := rng.IntN(len(src)*8 - pos)
		off := rng.IntN(8)

		var a Writer
		a.WriteBits64(0, off)
		a.CopyFrom(src, pos, n)

		var b Writer
		b.WriteBits64(0, off)
		b.WriteBitString(CopyBits(nil, src, pos, n), n)

		ra, rb := NewReader(a.Bytes()), NewReader(b.Bytes())
		ra.Seek(off)
		rb.Seek(off)
		for k := 0; k < n; k++ {
			x, _ := ra.ReadBool()
			y, _ := rb.ReadBool()
			if want := Bits64(src, pos+k, 1) == 1; x != want || y != want {
				t.Fatalf("copy pos %d n %d off %d: bit %d differs", pos, n, off, k)
			}
		}
	}
}

func TestUvarintBits(t *testing.T) {
	for _, v := range []uint64{0, 1, 127, 128, 16383, 16384, 1<<32 - 1, 1<<64 - 1} {
		var w Writer
		w.WriteUvarint64(v)
		if w.Len() != UvarintBits(v) {
			t.Fatalf("%d: wrote %d bits, UvarintBits says %d", v, w.Len(), UvarintBits(v))
		}
	}
}

func TestZigZag(t *testing.T) {
	for _, v := range []int32{0, -1, 1, -2, 1<<31 - 1, -1 << 31} {
		if UnZigZag32(ZigZag32(v)) != v {
			t.Fatalf("zigzag %d", v)
		}
	}
}

func TestShortRead(t *testing.T) {
	r := NewReader([]byte{0xff})
	if _, err := r.ReadBits(9); err == nil {
		t.Fatal("reading past the end succeeded")
	}
	if _, err := r.ReadUvarint32(); err == nil {
		t.Fatal("unterminated varint succeeded")
	}
}
