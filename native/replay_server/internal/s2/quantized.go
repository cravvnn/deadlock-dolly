package s2

import (
	"math"

	"dolly/replay_server/internal/bitio"
)

// Quantized float encode flags.
const (
	QRoundDown      uint32 = 1 << 0
	QRoundUp        uint32 = 1 << 1
	QEncodeZero     uint32 = 1 << 2
	QEncodeIntegers uint32 = 1 << 3
)

// Quantized describes a CNetworkedQuantizedFloat encoder after Source 2's flag validation.
// Only Bits and Flags shape the wire; Low, High and the multipliers convert to floats.
type Quantized struct {
	Bits       int
	Flags      uint32
	Low, High  float32
	highLowMul float32
	decMul     float32
}

// NewQuantized derives the effective encoder the way the engine does: flags that cannot
// apply are dropped, integer encoding widens the bit count, and round/zero flags whose value
// the quantizer already hits exactly are cleared.
func NewQuantized(bitCount, flags int32, low, high float32) *Quantized {
	q := &Quantized{Bits: int(bitCount), Flags: uint32(flags), Low: low, High: high}
	q.validateFlags()
	steps := uint32(1) << uint(q.Bits)
	if q.Flags&QRoundDown != 0 {
		q.High -= (q.High - q.Low) / float32(steps)
	} else if q.Flags&QRoundUp != 0 {
		q.Low += (q.High - q.Low) / float32(steps)
	}
	if q.Flags&QEncodeIntegers != 0 {
		delta := q.High + q.Low
		if delta < 1 {
			delta = 1
		}
		rng := uint32(1) << uint(math.Ceil(math.Log2(float64(delta))))
		for uint32(1)<<uint(q.Bits) <= rng {
			q.Bits++
		}
		steps = 1 << uint(q.Bits)
		q.High = q.Low + float32(rng) - float32(rng)/float32(steps)
	}
	q.assignMultipliers(steps)
	if q.Flags&QRoundDown != 0 && q.quantize(q.Low) == q.Low {
		q.Flags &^= QRoundDown
	}
	if q.Flags&QRoundUp != 0 && q.quantize(q.High) == q.High {
		q.Flags &^= QRoundUp
	}
	if q.Flags&QEncodeZero != 0 && q.quantize(0) == 0 {
		q.Flags &^= QEncodeZero
	}
	return q
}

func (q *Quantized) validateFlags() {
	if q.Flags == 0 {
		return
	}
	if (q.Low == 0 && q.Flags&QRoundDown != 0) || (q.High == 0 && q.Flags&QRoundUp != 0) {
		q.Flags &^= QEncodeZero
	}
	if q.Low == 0 && q.Flags&QEncodeZero != 0 {
		q.Flags |= QRoundUp
		q.Flags &^= QEncodeZero
	}
	if q.High == 0 && q.Flags&QEncodeZero != 0 {
		q.Flags |= QRoundDown
		q.Flags &^= QEncodeZero
	}
	if q.Low > 0 || q.High < 0 {
		q.Flags &^= QEncodeZero
	}
	if q.Flags&QEncodeIntegers != 0 {
		q.Flags &^= QRoundUp | QRoundDown | QEncodeZero
	}
}

func (q *Quantized) assignMultipliers(steps uint32) {
	rng := q.High - q.Low
	high := uint32(1)<<uint(q.Bits) - 1
	if q.Bits == 32 {
		high = 0xfffffffe
	}
	if math.Abs(float64(rng)) <= 0 {
		q.highLowMul = float32(high)
	} else {
		q.highLowMul = float32(high) / rng
	}
	if q.highLowMul*rng > float32(high) {
		for _, mult := range []float32{0.9999, 0.99, 0.9, 0.8, 0.7} {
			q.highLowMul = float32(high) / rng * mult
			if q.highLowMul*rng <= float32(high) {
				break
			}
		}
	}
	q.decMul = 1 / float32(steps-1)
}

func (q *Quantized) quantize(v float32) float32 {
	if v < q.Low {
		return q.Low
	}
	if v > q.High {
		return q.High
	}
	i := uint32((v - q.Low) * q.highLowMul)
	out := q.Low + (q.High-q.Low)*float32(i)*q.decMul
	if math.Abs(float64(out)) < 1e-6 {
		return 0
	}
	return out
}

// QuantizedRaw is the wire form of a quantized float: which of the special-value flags fired
// (if any) and otherwise the integer step.
type QuantizedRaw struct {
	Low, High, Zero bool
	Step            uint32
}

// ReadRaw reads a quantized value without converting it.
func (q *Quantized) ReadRaw(r *bitio.Reader) (QuantizedRaw, error) {
	var v QuantizedRaw
	var err error
	if q.Flags&QRoundDown != 0 {
		if v.Low, err = r.ReadBool(); err != nil || v.Low {
			return v, err
		}
	}
	if q.Flags&QRoundUp != 0 {
		if v.High, err = r.ReadBool(); err != nil || v.High {
			return v, err
		}
	}
	if q.Flags&QEncodeZero != 0 {
		if v.Zero, err = r.ReadBool(); err != nil || v.Zero {
			return v, err
		}
	}
	v.Step, err = r.ReadBits(q.Bits)
	return v, err
}

// WriteRaw writes a quantized value's wire form.
func (q *Quantized) WriteRaw(w *bitio.Writer, v QuantizedRaw) {
	if q.Flags&QRoundDown != 0 {
		w.WriteBool(v.Low)
		if v.Low {
			return
		}
	}
	if q.Flags&QRoundUp != 0 {
		w.WriteBool(v.High)
		if v.High {
			return
		}
	}
	if q.Flags&QEncodeZero != 0 {
		w.WriteBool(v.Zero)
		if v.Zero {
			return
		}
	}
	w.WriteBits(v.Step, q.Bits)
}

// Float converts a raw quantized value.
func (q *Quantized) Float(v QuantizedRaw) float32 {
	switch {
	case v.Low:
		return q.Low
	case v.High:
		return q.High
	case v.Zero:
		return 0
	}
	return q.Low + (q.High-q.Low)*float32(v.Step)*q.decMul
}
