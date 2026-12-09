package s2_test

import (
	"fmt"
	"math/rand/v2"
	"slices"
	"strings"
	"testing"

	"dolly/replay_server/internal/bitio"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/testdemo"
)

// codebook is the engine's field-path Huffman code: length and bits, first bit lowest.
var codebook = [s2.NumOps][2]uint32{
	{1, 0x0}, {4, 0x7}, {6, 0x13}, {8, 0xfb}, {5, 0xb}, {12, 0xb1b}, {15, 0x531b}, {8, 0x5b},
	{5, 0x3}, {8, 0x3b}, {8, 0x9b}, {4, 0xf}, {9, 0xdb}, {16, 0x131b}, {17, 0x1931b},
	{17, 0x931b}, {17, 0x1731b}, {17, 0x731b}, {17, 0x1f31b}, {17, 0xf31b}, {17, 0x1331b},
	{17, 0x331b}, {17, 0x1b31b}, {17, 0xb31b}, {16, 0xa31b}, {16, 0x231b}, {9, 0x1bb},
	{15, 0x431b}, {16, 0xe31b}, {6, 0x33}, {9, 0x1b}, {9, 0xbb}, {8, 0x7b}, {16, 0x631b},
	{16, 0x831b}, {16, 0x31b}, {11, 0x71b}, {9, 0x1db}, {10, 0x11b}, {2, 0x1},
}

func TestHuffmanCodebook(t *testing.T) {
	kraft := 0.0
	for op := 0; op < s2.NumOps; op++ {
		c := s2.OpCode(op)
		if uint32(c.Len) != codebook[op][0] || c.Bits != codebook[op][1] {
			t.Errorf("%s: code %d/%#x, want %d/%#x", s2.OpNames[op], c.Len, c.Bits, codebook[op][0], codebook[op][1])
		}
		kraft += 1 / float64(uint64(1)<<c.Len)
		for off := 0; off < 8; off++ {
			var w bitio.Writer
			w.WriteBits(0, off)
			w.WriteBits(c.Bits, c.Len)
			w.WriteBits(0, 16) // ReadOp's fast path peeks 8 bits
			r := bitio.NewReader(w.Bytes())
			r.Seek(off)
			got, err := s2.ReadOp(r)
			if err != nil || got != op || r.Pos() != off+c.Len {
				t.Fatalf("%s at offset %d: read %d (%v) ending at %d", s2.OpNames[op], off, got, err, r.Pos())
			}
		}
	}
	if kraft != 1 {
		t.Fatalf("codebook is not complete: Kraft sum %v", kraft)
	}
}

func randomPaths(rng *rand.Rand, n int) []s2.Path {
	seen := map[s2.Path]bool{}
	var out []s2.Path
	for len(out) < n {
		var p s2.Path
		p.N = uint8(1 + rng.IntN(s2.MaxDepth))
		for i := 0; i < int(p.N); i++ {
			switch rng.IntN(4) {
			case 0:
				p.P[i] = uint16(rng.IntN(4))
			case 1:
				p.P[i] = uint16(rng.IntN(64))
			case 2:
				p.P[i] = uint16(rng.IntN(1100))
			default:
				p.P[i] = uint16(rng.IntN(1 << 16))
			}
		}
		if !seen[p] {
			seen[p] = true
			out = append(out, p)
		}
	}
	return out
}

func roundTripPaths(t *testing.T, paths []s2.Path, off int) {
	t.Helper()
	var w bitio.Writer
	w.WriteBits(0, off)
	s2.WritePaths(&w, paths)
	if w.Len()-off != s2.PathsBits(paths) {
		t.Fatalf("PathsBits %d, wrote %d", s2.PathsBits(paths), w.Len()-off)
	}
	end := w.Len()
	r := bitio.NewReader(w.Bytes())
	r.Seek(off)
	got, err := s2.ReadPaths(r, nil, nil)
	if err != nil {
		t.Fatal(err)
	}
	if !slices.Equal(got, paths) {
		t.Fatalf("paths differ:\n got %v\nwant %v", got, paths)
	}
	if r.Pos() != end {
		t.Fatalf("read %d bits, wrote %d", r.Pos()-off, end-off)
	}
}

// TestFieldPathsRandom encodes random paths of depth up to 8, in entity order and in
// arbitrary order, and decodes them back.
func TestFieldPathsRandom(t *testing.T) {
	rng := rand.New(rand.NewPCG(3, 3))
	for i := 0; i < 3000; i++ {
		paths := randomPaths(rng, rng.IntN(80))
		if i%2 == 0 {
			slices.SortFunc(paths, func(a, b s2.Path) int {
				if a.Less(b) {
					return -1
				}
				return 1
			})
		}
		roundTripPaths(t, paths, i%8)
	}
}

// TestFieldPathsDense covers the short ops: consecutive and nearby paths.
func TestFieldPathsDense(t *testing.T) {
	rng := rand.New(rand.NewPCG(4, 4))
	for i := 0; i < 2000; i++ {
		var paths []s2.Path
		p := s2.Path{N: 1}
		for j := 0; j < 60; j++ {
			switch rng.IntN(5) {
			case 0:
				if p.N < s2.MaxDepth {
					p = p.Append(rng.IntN(3))
				}
			case 1:
				if p.N > 1 {
					p.P[p.N-1] = 0
					p.N--
				}
				p.P[p.N-1] += uint16(1 + rng.IntN(3))
			default:
				p.P[p.N-1] += uint16(1 + rng.IntN(8))
			}
			paths = append(paths, p)
		}
		roundTripPaths(t, paths, i%8)
	}
}

// families lists one decoder per wire family, including every quantizer flag combination.
func families() []*s2.Decoder {
	f32 := &s2.Decoder{Kind: s2.DFloat32}
	coord := &s2.Decoder{Kind: s2.DCoord}
	out := []*s2.Decoder{
		{Kind: s2.DBool}, {Kind: s2.DComponent}, {Kind: s2.DFixed8}, {Kind: s2.DFixed8Signed},
		{Kind: s2.DUvarint32}, {Kind: s2.DVarint32}, {Kind: s2.DAbilitySlot}, {Kind: s2.DUvarint64},
		{Kind: s2.DFixed64}, f32, coord, {Kind: s2.DSimTime}, {Kind: s2.DRuneTime},
		{Kind: s2.DNormal3}, {Kind: s2.DQAnglePrecise}, {Kind: s2.DQAngleFloat},
		{Kind: s2.DQAngleCoord}, {Kind: s2.DString}, {Kind: s2.DBinaryBlock},
		{Kind: s2.DQAnglePitchYaw, Bits: 8}, {Kind: s2.DQAnglePitchYaw, Bits: 16},
		{Kind: s2.DQAngleBits, Bits: 10}, {Kind: s2.DQAngleBits, Bits: 32},
		{Kind: s2.DVector, N: 2, Elem: f32}, {Kind: s2.DVector, N: 3, Elem: coord},
		{Kind: s2.DVector, N: 4, Elem: f32},
	}
	for _, bits := range []int32{1, 8, 10, 15, 18, 20, 31} {
		for flags := int32(0); flags < 16; flags++ {
			q := s2.NewQuantized(bits, flags, -4096, 4096)
			out = append(out, &s2.Decoder{Kind: s2.DQuantized, Q: q})
		}
	}
	q := s2.NewQuantized(12, int32(s2.QEncodeIntegers), 0, 1024)
	out = append(out, &s2.Decoder{Kind: s2.DVector, N: 3, Elem: &s2.Decoder{Kind: s2.DQuantized, Q: q}})
	return out
}

// roundTripValues reads values of d from random bits at every offset and checks that
// writing them reproduces the bits exactly.
func roundTripValues(t *testing.T, d *s2.Decoder, rng *rand.Rand) int {
	t.Helper()
	ok := 0
	buf := make([]byte, 96)
	for i := 0; i < 400; i++ {
		for j := range buf {
			buf[j] = byte(rng.Uint32())
		}
		if d.Kind == s2.DBinaryBlock {
			buf[0], buf[1] = byte(rng.IntN(16))<<1, 0 // keep the block inside the buffer
		}
		off := i % 8
		r := bitio.NewReader(buf)
		r.Seek(off)
		v, err := s2.ReadValue(r, d)
		if err != nil {
			continue // random bits need not form a value (unterminated string or varint)
		}
		var w bitio.Writer
		w.WriteBits(0, off)
		v.Write(&w)
		n := r.Pos() - off
		if w.Len()-off != n {
			t.Fatalf("%v: value of %d bits wrote %d", d.Kind, n, w.Len()-off)
		}
		out := w.Bytes()
		for k := 0; k < n; k++ {
			if bitio.Bits64(out, off+k, 1) != bitio.Bits64(buf, off+k, 1) {
				t.Fatalf("%v at offset %d: bit %d differs", d.Kind, off, k)
			}
		}
		if got, err := s2.ReadValue(v.Reader(), d); err != nil || !got.Equal(v) {
			t.Fatalf("%v: value does not re-read (%v)", d.Kind, err)
		}
		ok++
	}
	return ok
}

func TestValueFamilies(t *testing.T) {
	rng := rand.New(rand.NewPCG(5, 5))
	for _, d := range families() {
		if roundTripValues(t, d, rng) == 0 {
			t.Errorf("%v: no random input decoded", d.Kind)
		}
	}
}

func TestQuantizedRaw(t *testing.T) {
	rng := rand.New(rand.NewPCG(6, 6))
	for _, bits := range []int32{4, 10, 18} {
		for flags := int32(0); flags < 16; flags++ {
			q := s2.NewQuantized(bits, flags, -100, 300)
			for i := 0; i < 200; i++ {
				var w bitio.Writer
				w.WriteBits64(rng.Uint64(), 64)
				w.WriteBits64(rng.Uint64(), 64)
				r := bitio.NewReader(w.Bytes())
				v, err := q.ReadRaw(r)
				if err != nil {
					t.Fatal(err)
				}
				var w2 bitio.Writer
				q.WriteRaw(&w2, v)
				if w2.Len() != r.Pos() {
					t.Fatalf("bits %d flags %d: raw of %d bits wrote %d", bits, flags, r.Pos(), w2.Len())
				}
				if f := q.Float(v); f < q.Low-1e-3 || f > q.High+1e-3 {
					if !(v.Zero && f == 0) {
						t.Fatalf("bits %d flags %d: %v outside [%v, %v]", bits, flags, f, q.Low, q.High)
					}
				}
			}
		}
	}
}

// TestSchemaFamilies round-trips every distinct decoder of the replay's schema and checks
// the time typing of the fields rebasing depends on.
func TestSchemaFamilies(t *testing.T) {
	sg := testdemo.Signon(t)
	seen := map[string]*s2.Decoder{}
	key := func(d *s2.Decoder) string {
		var b strings.Builder
		for ; d != nil; d = d.Elem {
			fmt.Fprintf(&b, "%v/%d/%d", d.Kind, d.Bits, d.N)
			if d.Q != nil {
				fmt.Fprintf(&b, "/q%d,%d,%g,%g", d.Q.Bits, d.Q.Flags, d.Q.Low, d.Q.High)
			}
			b.WriteByte(';')
		}
		return b.String()
	}
	kinds := map[s2.DecKind]bool{}
	times := map[s2.TimeKind]int{}
	for _, ser := range sg.Schema.Serializers {
		for _, f := range ser.Fields {
			for _, d := range []*s2.Decoder{f.Dec, f.Base, f.Child} {
				if d != nil {
					seen[key(d)] = d
					kinds[d.Kind] = true
				}
			}
			times[f.Time]++
			if (f.Name == "m_flSimulationTime" || f.Name == "m_flAnimTime") && f.Dec.Kind != s2.DSimTime {
				t.Errorf("%s.%s decodes as %v, want simtime", ser.Name, f.Name, f.Dec.Kind)
			}
		}
	}
	rng := rand.New(rand.NewPCG(7, 7))
	keys := make([]string, 0, len(seen))
	for k := range seen {
		keys = append(keys, k)
	}
	slices.Sort(keys)
	for _, k := range keys {
		if roundTripValues(t, seen[k], rng) == 0 {
			t.Errorf("%s: no random input decoded", k)
		}
	}
	t.Logf("%d decoder configurations over %d kinds; fields typed GameTime_t %d, GameTick_t %d",
		len(seen), len(kinds), times[s2.TimeGameTime], times[s2.TimeGameTick])
	if len(seen) < 30 || times[s2.TimeGameTime] == 0 || times[s2.TimeGameTick] == 0 {
		t.Fatal("schema is missing expected encoder families or time types")
	}
}
