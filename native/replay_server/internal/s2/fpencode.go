package s2

import "dolly/replay_server/internal/bitio"

// opChoice is one way to move from one path to the next.
type opChoice struct {
	op   int
	cost int
	// a and b are the op's integer operands; their meaning depends on op.
	a, b int32
}

func codeLen(op int) int { return fpCodes[op].Len }

func writeOp(w *bitio.Writer, op int) {
	c := fpCodes[op]
	w.WriteBits(c.Bits, c.Len)
}

func varint32Bits(v int32) int { return bitio.UvarintBits(uint64(bitio.ZigZag32(v))) }

// WritePaths encodes paths, in order, as field-path ops followed by FieldPathEncodeFinish.
func WritePaths(w *bitio.Writer, paths []Path) {
	prev := fpState{p: [MaxDepth]int32{-1}}
	for _, p := range paths {
		c := chooseOp(&prev, p)
		emitOp(w, &prev, p, c)
		prev.last = int(p.N) - 1
		for i := range prev.p {
			if i <= prev.last {
				prev.p[i] = int32(p.P[i])
			} else {
				prev.p[i] = 0
			}
		}
	}
	writeOp(w, OpFieldPathEncodeFinish)
}

// PathsBits returns the encoded size of paths.
func PathsBits(paths []Path) int {
	var w bitio.Writer
	WritePaths(&w, paths)
	return w.Len()
}

func better(best *opChoice, c opChoice) {
	if c.cost < best.cost {
		*best = c
	}
}

// chooseOp picks the cheapest op that turns prev into q.
func chooseOp(prev *fpState, q Path) opChoice {
	a := prev.last + 1
	b := int(q.N)
	best := opChoice{cost: 1 << 30}

	// prefixEq reports whether prev and q agree on components [0, n).
	prefixEq := func(n int) bool {
		for i := 0; i < n; i++ {
			if prev.p[i] != int32(q.P[i]) {
				return false
			}
		}
		return true
	}
	qv := func(i int) int32 { return int32(q.P[i]) }

	switch {
	case b == a:
		last := a - 1
		if prefixEq(last) {
			d := qv(last) - prev.p[last]
			switch {
			case d >= 1 && d <= 4:
				better(&best, opChoice{op: OpPlusOne + int(d) - 1, cost: codeLen(OpPlusOne + int(d) - 1)})
			case d >= 5:
				better(&best, opChoice{op: OpPlusN, cost: codeLen(OpPlusN) + bitio.UBitVarFPBits(int(d-5)), a: d - 5})
			}
		}
		if a >= 2 && prefixEq(a-2) && qv(a-2) == prev.p[a-2]+1 && qv(a-1) == prev.p[a-1] {
			better(&best, opChoice{op: OpNonTopoPenultimatePlusOne, cost: codeLen(OpNonTopoPenultimatePlusOne)})
		}
		// NonTopoComplex and its packed form handle any same-depth move.
		cost, pack := codeLen(OpNonTopoComplex), codeLen(OpNonTopoComplexPack4Bits)
		packOK := true
		for i := 0; i < a; i++ {
			d := qv(i) - prev.p[i]
			cost++
			pack++
			if d != 0 {
				cost += varint32Bits(d)
				pack += 4
				if d < -7 || d > 8 {
					packOK = false
				}
			}
		}
		better(&best, opChoice{op: OpNonTopoComplex, cost: cost})
		if packOK {
			better(&best, opChoice{op: OpNonTopoComplexPack4Bits, cost: pack})
		}

	case b > a:
		last := a - 1
		if prefixEq(last) && qv(last) >= prev.p[last] && b-a <= 3 {
			d := qv(last) - prev.p[last]
			pushed := func(from int) bool {
				for i := from; i < b; i++ {
					if q.P[i] >= 1<<5 {
						return false
					}
				}
				return true
			}
			if b == a+1 {
				x := qv(a)
				switch {
				case d == 0 && x == 0:
					better(&best, opChoice{op: OpPushOneLeftDeltaZeroRightZero, cost: codeLen(OpPushOneLeftDeltaZeroRightZero)})
				case d == 0:
					better(&best, opChoice{op: OpPushOneLeftDeltaZeroRightNonZero, cost: codeLen(OpPushOneLeftDeltaZeroRightNonZero) + bitio.UBitVarFPBits(int(x))})
				}
				if d == 1 && x == 0 {
					better(&best, opChoice{op: OpPushOneLeftDeltaOneRightZero, cost: codeLen(OpPushOneLeftDeltaOneRightZero)})
				}
				if d == 1 {
					better(&best, opChoice{op: OpPushOneLeftDeltaOneRightNonZero, cost: codeLen(OpPushOneLeftDeltaOneRightNonZero) + bitio.UBitVarFPBits(int(x))})
				}
				if x == 0 {
					better(&best, opChoice{op: OpPushOneLeftDeltaNRightZero, cost: codeLen(OpPushOneLeftDeltaNRightZero) + bitio.UBitVarFPBits(int(d))})
				}
				if d >= 2 && x >= 1 {
					better(&best, opChoice{op: OpPushOneLeftDeltaNRightNonZero, cost: codeLen(OpPushOneLeftDeltaNRightNonZero) + bitio.UBitVarFPBits(int(d-2)) + bitio.UBitVarFPBits(int(x-1))})
					if d-2 < 8 && x-1 < 8 {
						better(&best, opChoice{op: OpPushOneLeftDeltaNRightNonZeroPack6Bits, cost: codeLen(OpPushOneLeftDeltaNRightNonZeroPack6Bits) + 6})
					}
					if d-2 < 16 && x-1 < 16 {
						better(&best, opChoice{op: OpPushOneLeftDeltaNRightNonZeroPack8Bits, cost: codeLen(OpPushOneLeftDeltaNRightNonZeroPack8Bits) + 8})
					}
				}
			} else {
				count := b - a
				base := OpPushTwoLeftDeltaZero
				if count == 3 {
					base = OpPushThreeLeftDeltaZero
				}
				fpCost := 0
				for i := a; i < b; i++ {
					fpCost += bitio.UBitVarFPBits(int(q.P[i]))
				}
				packCost := 5 * count
				canPack := pushed(a)
				var lead []int
				var leadCost int
				switch {
				case d == 0:
					lead, leadCost = []int{base}, 0
				case d == 1:
					lead, leadCost = []int{base + 4}, 0
				case d >= 2:
					lead, leadCost = []int{base + 8}, bitio.UBitVarBits(uint32(d-2))
				}
				for _, op := range lead {
					better(&best, opChoice{op: op, cost: codeLen(op) + leadCost + fpCost, a: d})
					if canPack {
						better(&best, opChoice{op: op + 1, cost: codeLen(op+1) + leadCost + packCost, a: d})
					}
				}
			}
			cost := codeLen(OpPushN) + bitio.UBitVarBits(uint32(b-a)) + bitio.UBitVarBits(uint32(d))
			for i := a; i < b; i++ {
				cost += bitio.UBitVarFPBits(int(q.P[i]))
			}
			better(&best, opChoice{op: OpPushN, cost: cost, a: d})
		}
		cost := codeLen(OpPushNAndNonTopological) + bitio.UBitVarBits(uint32(b-a))
		for i := 0; i < a; i++ {
			cost++
			if d := qv(i) - prev.p[i]; d != 0 {
				cost += varint32Bits(d - 1)
			}
		}
		for i := a; i < b; i++ {
			cost += bitio.UBitVarFPBits(int(q.P[i]))
		}
		better(&best, opChoice{op: OpPushNAndNonTopological, cost: cost})

	default: // b < a: pop a-b components.
		k := int32(a - b)
		last := b - 1
		if prefixEq(last) {
			d := qv(last) - prev.p[last]
			if k == 1 && d == 1 {
				better(&best, opChoice{op: OpPopOnePlusOne, cost: codeLen(OpPopOnePlusOne)})
			}
			if k == 1 && d >= 1 {
				better(&best, opChoice{op: OpPopOnePlusN, cost: codeLen(OpPopOnePlusN) + bitio.UBitVarFPBits(int(d-1))})
			}
			if b == 1 && d == 1 {
				better(&best, opChoice{op: OpPopAllButOnePlusOne, cost: codeLen(OpPopAllButOnePlusOne)})
			}
			if b == 1 && d >= 1 {
				better(&best, opChoice{op: OpPopAllButOnePlusN, cost: codeLen(OpPopAllButOnePlusN) + bitio.UBitVarFPBits(int(d-1))})
				if d-1 < 8 {
					better(&best, opChoice{op: OpPopAllButOnePlusNPack3Bits, cost: codeLen(OpPopAllButOnePlusNPack3Bits) + 3})
				}
				if d-1 < 64 {
					better(&best, opChoice{op: OpPopAllButOnePlusNPack6Bits, cost: codeLen(OpPopAllButOnePlusNPack6Bits) + 6})
				}
			}
			if d == 1 {
				better(&best, opChoice{op: OpPopNPlusOne, cost: codeLen(OpPopNPlusOne) + bitio.UBitVarFPBits(int(k))})
			}
			better(&best, opChoice{op: OpPopNPlusN, cost: codeLen(OpPopNPlusN) + bitio.UBitVarFPBits(int(k)) + varint32Bits(d)})
		}
		cost := codeLen(OpPopNAndNonTopographical) + bitio.UBitVarFPBits(int(k))
		for i := 0; i < b; i++ {
			cost++
			if d := qv(i) - prev.p[i]; d != 0 {
				cost += varint32Bits(d)
			}
		}
		better(&best, opChoice{op: OpPopNAndNonTopographical, cost: cost})
	}
	return best
}

// emitOp writes op c, which must move prev to q.
func emitOp(w *bitio.Writer, prev *fpState, q Path, c opChoice) {
	a := prev.last + 1
	b := int(q.N)
	qv := func(i int) int32 { return int32(q.P[i]) }
	writeOp(w, c.op)
	switch c.op {
	case OpPlusN:
		w.WriteUBitVarFP(int(c.a))
	case OpPushOneLeftDeltaZeroRightNonZero, OpPushOneLeftDeltaOneRightNonZero:
		w.WriteUBitVarFP(int(qv(a)))
	case OpPushOneLeftDeltaNRightZero:
		w.WriteUBitVarFP(int(qv(a-1) - prev.p[a-1]))
	case OpPushOneLeftDeltaNRightNonZero:
		w.WriteUBitVarFP(int(qv(a-1) - prev.p[a-1] - 2))
		w.WriteUBitVarFP(int(qv(a) - 1))
	case OpPushOneLeftDeltaNRightNonZeroPack6Bits, OpPushOneLeftDeltaNRightNonZeroPack8Bits:
		n := 3
		if c.op == OpPushOneLeftDeltaNRightNonZeroPack8Bits {
			n = 4
		}
		w.WriteBits(uint32(qv(a-1)-prev.p[a-1]-2), n)
		w.WriteBits(uint32(qv(a)-1), n)
	case OpPushTwoLeftDeltaZero, OpPushTwoPack5LeftDeltaZero, OpPushThreeLeftDeltaZero, OpPushThreePack5LeftDeltaZero,
		OpPushTwoLeftDeltaOne, OpPushTwoPack5LeftDeltaOne, OpPushThreeLeftDeltaOne, OpPushThreePack5LeftDeltaOne,
		OpPushTwoLeftDeltaN, OpPushTwoPack5LeftDeltaN, OpPushThreeLeftDeltaN, OpPushThreePack5LeftDeltaN:
		k := c.op - OpPushTwoLeftDeltaZero
		if k/4 == 2 {
			w.WriteUBitVar(uint32(c.a - 2))
		}
		for i := a; i < b; i++ {
			if k%2 == 1 {
				w.WriteBits(uint32(q.P[i]), 5)
			} else {
				w.WriteUBitVarFP(int(q.P[i]))
			}
		}
	case OpPushN:
		w.WriteUBitVar(uint32(b - a))
		w.WriteUBitVar(uint32(c.a))
		for i := a; i < b; i++ {
			w.WriteUBitVarFP(int(q.P[i]))
		}
	case OpPushNAndNonTopological:
		for i := 0; i < a; i++ {
			d := qv(i) - prev.p[i]
			w.WriteBool(d != 0)
			if d != 0 {
				w.WriteVarint32(d - 1)
			}
		}
		w.WriteUBitVar(uint32(b - a))
		for i := a; i < b; i++ {
			w.WriteUBitVarFP(int(q.P[i]))
		}
	case OpPopOnePlusN, OpPopAllButOnePlusN:
		w.WriteUBitVarFP(int(qv(b-1) - prev.p[b-1] - 1))
	case OpPopAllButOnePlusNPack3Bits:
		w.WriteBits(uint32(qv(0)-prev.p[0]-1), 3)
	case OpPopAllButOnePlusNPack6Bits:
		w.WriteBits(uint32(qv(0)-prev.p[0]-1), 6)
	case OpPopNPlusOne:
		w.WriteUBitVarFP(a - b)
	case OpPopNPlusN:
		w.WriteUBitVarFP(a - b)
		w.WriteVarint32(qv(b-1) - prev.p[b-1])
	case OpPopNAndNonTopographical:
		w.WriteUBitVarFP(a - b)
		writeNonTopo(w, prev, q, b, 0)
	case OpNonTopoComplex:
		writeNonTopo(w, prev, q, b, 0)
	case OpNonTopoComplexPack4Bits:
		writeNonTopo(w, prev, q, b, 4)
	}
}

func writeNonTopo(w *bitio.Writer, prev *fpState, q Path, n, bits int) {
	for i := 0; i < n; i++ {
		d := int32(q.P[i]) - prev.p[i]
		w.WriteBool(d != 0)
		if d == 0 {
			continue
		}
		if bits == 0 {
			w.WriteVarint32(d)
		} else {
			w.WriteBits(uint32(d+7), bits)
		}
	}
}
