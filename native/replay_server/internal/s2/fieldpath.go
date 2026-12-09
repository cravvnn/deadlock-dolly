package s2

import (
	"errors"

	"dolly/replay_server/internal/bitio"
)

// Field-path ops, in Huffman leaf order.
const (
	OpPlusOne = iota
	OpPlusTwo
	OpPlusThree
	OpPlusFour
	OpPlusN
	OpPushOneLeftDeltaZeroRightZero
	OpPushOneLeftDeltaZeroRightNonZero
	OpPushOneLeftDeltaOneRightZero
	OpPushOneLeftDeltaOneRightNonZero
	OpPushOneLeftDeltaNRightZero
	OpPushOneLeftDeltaNRightNonZero
	OpPushOneLeftDeltaNRightNonZeroPack6Bits
	OpPushOneLeftDeltaNRightNonZeroPack8Bits
	OpPushTwoLeftDeltaZero
	OpPushTwoPack5LeftDeltaZero
	OpPushThreeLeftDeltaZero
	OpPushThreePack5LeftDeltaZero
	OpPushTwoLeftDeltaOne
	OpPushTwoPack5LeftDeltaOne
	OpPushThreeLeftDeltaOne
	OpPushThreePack5LeftDeltaOne
	OpPushTwoLeftDeltaN
	OpPushTwoPack5LeftDeltaN
	OpPushThreeLeftDeltaN
	OpPushThreePack5LeftDeltaN
	OpPushN
	OpPushNAndNonTopological
	OpPopOnePlusOne
	OpPopOnePlusN
	OpPopAllButOnePlusOne
	OpPopAllButOnePlusN
	OpPopAllButOnePlusNPack3Bits
	OpPopAllButOnePlusNPack6Bits
	OpPopNPlusOne
	OpPopNPlusN
	OpPopNAndNonTopographical
	OpNonTopoComplex
	OpNonTopoPenultimatePlusOne
	OpNonTopoComplexPack4Bits
	OpFieldPathEncodeFinish
	NumOps
)

// OpWeights are the field-path Huffman weights.
var OpWeights = [NumOps]int{
	36271, 10334, 1375, 646, 4128, 35, 3, 521, 2942, 560, 471, 10530, 251, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 310, 2, 0, 1837, 149, 300, 634, 0, 0, 1, 76, 271, 99, 25474,
}

// OpNames are the field-path op names.
var OpNames = [NumOps]string{
	"PlusOne", "PlusTwo", "PlusThree", "PlusFour", "PlusN",
	"PushOneLeftDeltaZeroRightZero", "PushOneLeftDeltaZeroRightNonZero",
	"PushOneLeftDeltaOneRightZero", "PushOneLeftDeltaOneRightNonZero",
	"PushOneLeftDeltaNRightZero", "PushOneLeftDeltaNRightNonZero",
	"PushOneLeftDeltaNRightNonZeroPack6Bits", "PushOneLeftDeltaNRightNonZeroPack8Bits",
	"PushTwoLeftDeltaZero", "PushTwoPack5LeftDeltaZero", "PushThreeLeftDeltaZero",
	"PushThreePack5LeftDeltaZero", "PushTwoLeftDeltaOne", "PushTwoPack5LeftDeltaOne",
	"PushThreeLeftDeltaOne", "PushThreePack5LeftDeltaOne", "PushTwoLeftDeltaN",
	"PushTwoPack5LeftDeltaN", "PushThreeLeftDeltaN", "PushThreePack5LeftDeltaN", "PushN",
	"PushNAndNonTopological", "PopOnePlusOne", "PopOnePlusN", "PopAllButOnePlusOne",
	"PopAllButOnePlusN", "PopAllButOnePlusNPack3Bits", "PopAllButOnePlusNPack6Bits",
	"PopNPlusOne", "PopNPlusN", "PopNAndNonTopographical", "NonTopoComplex",
	"NonTopoPenultimatePlusOne", "NonTopoComplexPack4Bits", "FieldPathEncodeFinish",
}

// huffman node: leaf when op >= 0.
type hnode struct {
	w, order    int
	op          int
	left, right *hnode
}

// Code is one op's Huffman code: Len bits, emitted low bit first from the root.
type Code struct {
	Bits uint32
	Len  int
}

var (
	fpRoot  *hnode
	fpCodes [NumOps]Code
	// fpTable decodes 8 bits at a time: entry = op<<8 | length for codes of at most 8 bits.
	fpTable [256]uint16
)

func init() {
	fpRoot = buildHuffman(OpWeights[:])
	var walk func(n *hnode, bits uint32, depth int)
	walk = func(n *hnode, bits uint32, depth int) {
		if n.op >= 0 {
			fpCodes[n.op] = Code{Bits: bits, Len: depth}
			return
		}
		walk(n.left, bits, depth+1)
		walk(n.right, bits|1<<uint(depth), depth+1)
	}
	walk(fpRoot, 0, 0)
	for op, c := range fpCodes {
		if c.Len > 8 {
			continue
		}
		for hi := 0; hi < 1<<uint(8-c.Len); hi++ {
			fpTable[int(c.Bits)|hi<<uint(c.Len)] = uint16(op<<8 | c.Len)
		}
	}
}

// buildHuffman builds the tree with the engine's tie-break: among equal weights the most
// recently created node (highest order) is taken first, and zero weights count as one.
func buildHuffman(weights []int) *hnode {
	nodes := make([]*hnode, 0, len(weights))
	for i, w := range weights {
		if w == 0 {
			w = 1
		}
		nodes = append(nodes, &hnode{w: w, order: i, op: i})
	}
	order := len(weights)
	pick := func() *hnode {
		m := 0
		for i := 1; i < len(nodes); i++ {
			if nodes[i].w < nodes[m].w || nodes[i].w == nodes[m].w && nodes[i].order > nodes[m].order {
				m = i
			}
		}
		n := nodes[m]
		nodes = append(nodes[:m], nodes[m+1:]...)
		return n
	}
	for len(nodes) > 1 {
		l := pick()
		r := pick()
		nodes = append(nodes, &hnode{w: l.w + r.w, order: order, op: -1, left: l, right: r})
		order++
	}
	return nodes[0]
}

// OpCode returns an op's Huffman code.
func OpCode(op int) Code { return fpCodes[op] }

// ErrBadFieldPath reports a field-path stream that does not decode to valid paths.
var ErrBadFieldPath = errors.New("s2: malformed field path")

// fpState is a field path under construction; components may go negative transiently.
type fpState struct {
	p    [MaxDepth]int32
	last int
}

func (s *fpState) push(v int32) error {
	if s.last+1 >= MaxDepth {
		return ErrBadFieldPath
	}
	s.last++
	s.p[s.last] = v
	return nil
}

func (s *fpState) pop(n int) {
	if n > s.last {
		n = s.last
	}
	for ; n > 0; n-- {
		s.p[s.last] = 0
		s.last--
	}
}

func (s *fpState) path() (Path, error) {
	var p Path
	p.N = uint8(s.last + 1)
	for i := 0; i <= s.last; i++ {
		if s.p[i] < 0 || s.p[i] > 0xffff {
			return p, ErrBadFieldPath
		}
		p.P[i] = uint16(s.p[i])
	}
	return p, nil
}

// ReadOp reads one Huffman-coded op.
func ReadOp(r *bitio.Reader) (int, error) {
	if r.Remaining() >= 8 {
		e := fpTable[bitio.Bits64(r.Buf(), r.Pos(), 8)]
		if e != 0 {
			r.Skip(int(e & 0xff))
			return int(e >> 8), nil
		}
	}
	n := fpRoot
	for n.op < 0 {
		b, err := r.ReadBool()
		if err != nil {
			return 0, err
		}
		if b {
			n = n.right
		} else {
			n = n.left
		}
	}
	return n.op, nil
}

// ReadPaths decodes one entity's field paths into dst[:0]. If ops is non-nil every decoded
// op is appended to it.
func ReadPaths(r *bitio.Reader, dst []Path, ops *[]uint8) ([]Path, error) {
	dst = dst[:0]
	s := fpState{p: [MaxDepth]int32{-1}}
	for {
		op, err := ReadOp(r)
		if err != nil {
			return nil, err
		}
		if ops != nil {
			*ops = append(*ops, uint8(op))
		}
		if op == OpFieldPathEncodeFinish {
			return dst, nil
		}
		if err := applyOp(r, &s, op); err != nil {
			return nil, err
		}
		p, err := s.path()
		if err != nil {
			return nil, err
		}
		dst = append(dst, p)
	}
}

func fp(r *bitio.Reader) (int32, error) {
	v, err := r.ReadUBitVarFP()
	return int32(v), err
}

func applyOp(r *bitio.Reader, s *fpState, op int) error {
	switch op {
	case OpPlusOne:
		s.p[s.last]++
	case OpPlusTwo:
		s.p[s.last] += 2
	case OpPlusThree:
		s.p[s.last] += 3
	case OpPlusFour:
		s.p[s.last] += 4
	case OpPlusN:
		v, err := fp(r)
		if err != nil {
			return err
		}
		s.p[s.last] += v + 5
	case OpPushOneLeftDeltaZeroRightZero:
		return s.push(0)
	case OpPushOneLeftDeltaZeroRightNonZero:
		v, err := fp(r)
		if err != nil {
			return err
		}
		return s.push(v)
	case OpPushOneLeftDeltaOneRightZero:
		s.p[s.last]++
		return s.push(0)
	case OpPushOneLeftDeltaOneRightNonZero:
		s.p[s.last]++
		v, err := fp(r)
		if err != nil {
			return err
		}
		return s.push(v)
	case OpPushOneLeftDeltaNRightZero:
		v, err := fp(r)
		if err != nil {
			return err
		}
		s.p[s.last] += v
		return s.push(0)
	case OpPushOneLeftDeltaNRightNonZero:
		v, err := fp(r)
		if err != nil {
			return err
		}
		s.p[s.last] += v + 2
		v, err = fp(r)
		if err != nil {
			return err
		}
		return s.push(v + 1)
	case OpPushOneLeftDeltaNRightNonZeroPack6Bits, OpPushOneLeftDeltaNRightNonZeroPack8Bits:
		n := 3
		if op == OpPushOneLeftDeltaNRightNonZeroPack8Bits {
			n = 4
		}
		l, err := r.ReadBits(n)
		if err != nil {
			return err
		}
		rt, err := r.ReadBits(n)
		if err != nil {
			return err
		}
		s.p[s.last] += int32(l) + 2
		return s.push(int32(rt) + 1)
	case OpPushTwoLeftDeltaZero, OpPushTwoPack5LeftDeltaZero, OpPushThreeLeftDeltaZero, OpPushThreePack5LeftDeltaZero,
		OpPushTwoLeftDeltaOne, OpPushTwoPack5LeftDeltaOne, OpPushThreeLeftDeltaOne, OpPushThreePack5LeftDeltaOne,
		OpPushTwoLeftDeltaN, OpPushTwoPack5LeftDeltaN, OpPushThreeLeftDeltaN, OpPushThreePack5LeftDeltaN:
		k := op - OpPushTwoLeftDeltaZero
		count := 2 + (k/2)%2
		packed := k%2 == 1
		switch k / 4 {
		case 1:
			s.p[s.last]++
		case 2:
			v, err := r.ReadUBitVar()
			if err != nil {
				return err
			}
			s.p[s.last] += int32(v) + 2
		}
		for i := 0; i < count; i++ {
			var v int32
			var err error
			if packed {
				var u uint32
				u, err = r.ReadBits(5)
				v = int32(u)
			} else {
				v, err = fp(r)
			}
			if err != nil {
				return err
			}
			if err := s.push(v); err != nil {
				return err
			}
		}
	case OpPushN:
		n, err := r.ReadUBitVar()
		if err != nil {
			return err
		}
		v, err := r.ReadUBitVar()
		if err != nil {
			return err
		}
		s.p[s.last] += int32(v)
		for i := 0; i < int(n); i++ {
			v, err := fp(r)
			if err != nil {
				return err
			}
			if err := s.push(v); err != nil {
				return err
			}
		}
	case OpPushNAndNonTopological:
		for i := 0; i <= s.last; i++ {
			b, err := r.ReadBool()
			if err != nil {
				return err
			}
			if b {
				d, err := r.ReadVarint32()
				if err != nil {
					return err
				}
				s.p[i] += d + 1
			}
		}
		n, err := r.ReadUBitVar()
		if err != nil {
			return err
		}
		for i := 0; i < int(n); i++ {
			v, err := fp(r)
			if err != nil {
				return err
			}
			if err := s.push(v); err != nil {
				return err
			}
		}
	case OpPopOnePlusOne:
		s.pop(1)
		s.p[s.last]++
	case OpPopOnePlusN:
		v, err := fp(r)
		if err != nil {
			return err
		}
		s.pop(1)
		s.p[s.last] += v + 1
	case OpPopAllButOnePlusOne:
		s.pop(s.last)
		s.p[0]++
	case OpPopAllButOnePlusN:
		v, err := fp(r)
		if err != nil {
			return err
		}
		s.pop(s.last)
		s.p[0] += v + 1
	case OpPopAllButOnePlusNPack3Bits, OpPopAllButOnePlusNPack6Bits:
		n := 3
		if op == OpPopAllButOnePlusNPack6Bits {
			n = 6
		}
		v, err := r.ReadBits(n)
		if err != nil {
			return err
		}
		s.pop(s.last)
		s.p[0] += int32(v) + 1
	case OpPopNPlusOne:
		v, err := fp(r)
		if err != nil {
			return err
		}
		s.pop(int(v))
		s.p[s.last]++
	case OpPopNPlusN:
		n, err := fp(r)
		if err != nil {
			return err
		}
		d, err := r.ReadVarint32()
		if err != nil {
			return err
		}
		s.pop(int(n))
		s.p[s.last] += d
	case OpPopNAndNonTopographical:
		n, err := fp(r)
		if err != nil {
			return err
		}
		s.pop(int(n))
		return nonTopo(r, s, 0)
	case OpNonTopoComplex:
		return nonTopo(r, s, 0)
	case OpNonTopoPenultimatePlusOne:
		if s.last == 0 {
			s.p[0]++
		} else {
			s.p[s.last-1]++
		}
	case OpNonTopoComplexPack4Bits:
		return nonTopo(r, s, 4)
	default:
		return ErrBadFieldPath
	}
	return nil
}

func nonTopo(r *bitio.Reader, s *fpState, bits int) error {
	for i := 0; i <= s.last; i++ {
		b, err := r.ReadBool()
		if err != nil {
			return err
		}
		if !b {
			continue
		}
		if bits == 0 {
			d, err := r.ReadVarint32()
			if err != nil {
				return err
			}
			s.p[i] += d
		} else {
			v, err := r.ReadBits(bits)
			if err != nil {
				return err
			}
			s.p[i] += int32(v) - 7
		}
	}
	return nil
}
