// Package tracks extracts hero and chess piece position tracks from a Deadlock .dem
// replay in parallel across DEM_FullPacket segments, skipping non-target entity classes
// without allocating per-entity field trees.
package tracks

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"math"
	"os"
	"runtime"
	"sort"
	"strconv"
	"sync"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/bitio"
	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/tables"
)

const defaultMaxCoord float32 = 16384

type Sample struct {
	Tick   uint32
	Serial int32
	Alive  bool
	Pos    [3]float32
}

type targetField struct {
	path s2.Path
	dec  *s2.Decoder
	ok   bool
}

type targetBinding struct {
	class     *s2.Class
	classID   int32
	lifeState targetField
	cell      [3]targetField
	vec       [3]targetField
}

type trackState struct {
	lifeState uint32
	cell      [3]float32
	vec       [3]float32
	haveMask  uint8
}

type trackEnt struct {
	classID int32
	serial  int32
	active  bool
	kind    uint8 // 0 = other, 1 = hero, 2 = chess piece
	state   trackState
}

var bodyOriginBases = []string{
	"CBodyComponent.m_skeletonInstance.m_vecOrigin",
	"m_CBodyComponent.m_skeletonInstance.m_vecOrigin",
	"CBodyComponent",
	"m_CBodyComponent",
}

func resolveFirstField(c *s2.Class, names ...string) targetField {
	for _, name := range names {
		p, ok := c.PathOf(name)
		if !ok {
			continue
		}
		leaf, ok := c.Serializer.Resolve(p)
		if ok && leaf.Dec != nil {
			return targetField{path: p, dec: leaf.Dec, ok: true}
		}
	}
	return targetField{}
}

func bindTarget(c *s2.Class) *targetBinding {
	if c == nil || c.Serializer == nil {
		return nil
	}
	b := &targetBinding{
		class:     c,
		classID:   c.ID,
		lifeState: resolveFirstField(c, "m_lifeState"),
	}
	cellAxes := [3]string{"cellX", "cellY", "cellZ"}
	vecAxes := [3]string{"X", "Y", "Z"}
	for axis := 0; axis < 3; axis++ {
		cNames := make([]string, 0, len(bodyOriginBases))
		vNames := make([]string, 0, len(bodyOriginBases))
		for _, base := range bodyOriginBases {
			cNames = append(cNames, base+".m_"+cellAxes[axis])
			vNames = append(vNames, base+".m_vec"+vecAxes[axis])
		}
		b.cell[axis] = resolveFirstField(c, cNames...)
		b.vec[axis] = resolveFirstField(c, vNames...)
	}
	return b
}

func decodeFloat32(dec *s2.Decoder, v s2.Value) (float32, bool) {
	if dec == nil || !v.IsSet() {
		return 0, false
	}
	switch dec.Kind {
	case s2.DFloat32:
		return v.Float32(), true
	case s2.DQuantized:
		raw, err := dec.Q.ReadRaw(v.Reader())
		if err != nil {
			return 0, false
		}
		return dec.Q.Float(raw), true
	case s2.DCoord:
		c, err := v.Reader().ReadCoordRaw()
		if err != nil {
			return 0, false
		}
		return c.Float(), true
	case s2.DUvarint32, s2.DSimTime, s2.DAbilitySlot, s2.DUvarint64:
		x, ok := v.Uvarint()
		return float32(x), ok
	case s2.DVarint32:
		x, ok := v.Uvarint()
		if !ok {
			return 0, false
		}
		return float32(bitio.UnZigZag32(uint32(x))), true
	case s2.DFixed8:
		return float32(uint8(v.W)), true
	case s2.DFixed8Signed:
		return float32(int8(v.W)), true
	case s2.DBool:
		if v.W != 0 {
			return 1, true
		}
		return 0, true
	}
	return 0, false
}

func decodeUint32(dec *s2.Decoder, v s2.Value) (uint32, bool) {
	if dec == nil || !v.IsSet() {
		return 0, false
	}
	switch dec.Kind {
	case s2.DUvarint32, s2.DSimTime, s2.DAbilitySlot, s2.DUvarint64:
		x, ok := v.Uvarint()
		return uint32(x), ok
	case s2.DVarint32:
		x, ok := v.Uvarint()
		if !ok {
			return 0, false
		}
		return uint32(bitio.UnZigZag32(uint32(x))), true
	case s2.DFixed8:
		return uint32(uint8(v.W)), true
	case s2.DFixed8Signed:
		return uint32(int8(v.W)), true
	case s2.DBool:
		return uint32(v.W & 1), true
	}
	return 0, false
}

func validPos(x, y, z float32) bool {
	fx, fy, fz := float64(x), float64(y), float64(z)
	return !math.IsNaN(fx+fy+fz) && !math.IsInf(fx+fy+fz, 0) &&
		math.Abs(fx) <= 1e6 && math.Abs(fy) <= 1e6 && math.Abs(fz) <= 1e6
}

func coordFromCell(cell, vec, maxCoord float32) float32 {
	return float32(int32(cell)*512-int32(maxCoord)) + vec
}

// PieceSlot packs a Source 2 entity index (14 bits) and serial (17 bits) into a unique
// per-incarnation uint32 so a reused entity index never joins two different chess pieces.
func PieceSlot(entIdx, serial int32) uint32 {
	return (uint32(serial&0x1ffff) << 14) | uint32(entIdx&0x3fff)
}

func appendSample(bySlot map[uint32][]Sample, slot uint32, next Sample) {
	list := bySlot[slot]
	if n := len(list); n > 0 && list[n-1].Tick == next.Tick {
		list[n-1] = next
	} else {
		list = append(list, next)
	}
	bySlot[slot] = list
}

func (b *targetBinding) applyField(st *trackState, p s2.Path, v s2.Value) {
	if b.lifeState.ok && p == b.lifeState.path {
		if u, ok := decodeUint32(b.lifeState.dec, v); ok {
			st.lifeState = u
		}
		return
	}
	for axis := 0; axis < 3; axis++ {
		if b.cell[axis].ok && p == b.cell[axis].path {
			if f, ok := decodeFloat32(b.cell[axis].dec, v); ok {
				st.cell[axis] = f
				st.haveMask |= 1 << uint(axis)
			}
			return
		}
		if b.vec[axis].ok && p == b.vec[axis].path {
			if f, ok := decodeFloat32(b.vec[axis].dec, v); ok {
				st.vec[axis] = f
				st.haveMask |= 1 << uint(axis+3)
			}
			return
		}
	}
}

func (b *targetBinding) readFields(r *bitio.Reader, st *trackState, pathsBuf *[]s2.Path) error {
	paths, err := s2.ReadPaths(r, *pathsBuf, nil)
	if err != nil {
		return err
	}
	*pathsBuf = paths
	ser := b.class.Serializer
	for _, p := range paths {
		leaf, ok := ser.Resolve(p)
		if !ok || leaf.Dec == nil {
			return s2.ErrBadFieldPath
		}
		// Only capture raw bits for our 7 tracked fields; skip all other fields without Span/CopyBits.
		tracked := (b.lifeState.ok && p == b.lifeState.path) ||
			(b.cell[0].ok && p == b.cell[0].path) ||
			(b.cell[1].ok && p == b.cell[1].path) ||
			(b.cell[2].ok && p == b.cell[2].path) ||
			(b.vec[0].ok && p == b.vec[0].path) ||
			(b.vec[1].ok && p == b.vec[1].path) ||
			(b.vec[2].ok && p == b.vec[2].path)
		if tracked {
			v, err := s2.ReadValue(r, leaf.Dec)
			if err != nil {
				return err
			}
			b.applyField(st, p, v)
		} else {
			if err := leaf.Dec.Skip(r); err != nil {
				return err
			}
		}
	}
	return nil
}

func skipEntityFields(r *bitio.Reader, c *s2.Class, pathsBuf *[]s2.Path) error {
	paths, err := s2.ReadPaths(r, *pathsBuf, nil)
	if err != nil {
		return err
	}
	*pathsBuf = paths
	ser := c.Serializer
	if ser == nil {
		return entity.ErrUnknownClass
	}
	for _, p := range paths {
		leaf, ok := ser.Resolve(p)
		if !ok || leaf.Dec == nil {
			return s2.ErrBadFieldPath
		}
		if err := leaf.Dec.Skip(r); err != nil {
			return err
		}
	}
	return nil
}

type baselineCache struct {
	heroKey  string
	pieceKey string
	heroRaw  []byte
	pieceRaw []byte
	heroSt   trackState
	pieceSt  trackState
}

func (bc *baselineCache) applyTable(t *tables.Table, heroBind, pieceBind *targetBinding) {
	if t == nil {
		return
	}
	for _, e := range t.Entries {
		if e == nil {
			continue
		}
		if heroBind != nil && e.Key == bc.heroKey {
			bc.setHero(e.Value, heroBind)
		} else if pieceBind != nil && e.Key == bc.pieceKey {
			bc.setPiece(e.Value, pieceBind)
		}
	}
}

func (bc *baselineCache) setHero(raw []byte, b *targetBinding) {
	bc.heroRaw = raw
	bc.heroSt = trackState{}
	if len(raw) > 0 && b != nil {
		var paths []s2.Path
		_ = b.readFields(bitio.NewReader(raw), &bc.heroSt, &paths)
	}
}

func (bc *baselineCache) setPiece(raw []byte, b *targetBinding) {
	bc.pieceRaw = raw
	bc.pieceSt = trackState{}
	if len(raw) > 0 && b != nil {
		var paths []s2.Path
		_ = b.readFields(bitio.NewReader(raw), &bc.pieceSt, &paths)
	}
}

type segSeed struct {
	heroRaw  []byte
	pieceRaw []byte
}

var errBadWire = errors.New("tracks: malformed protobuf")

func skipWireField(b []byte, wire uint64) ([]byte, error) {
	switch wire {
	case 0:
		_, m := binary.Uvarint(b)
		if m <= 0 {
			return nil, errBadWire
		}
		return b[m:], nil
	case 1:
		if len(b) < 8 {
			return nil, errBadWire
		}
		return b[8:], nil
	case 5:
		if len(b) < 4 {
			return nil, errBadWire
		}
		return b[4:], nil
	case 2:
		l, m := binary.Uvarint(b)
		if m <= 0 || l > uint64(len(b)-m) {
			return nil, errBadWire
		}
		return b[m+int(l):], nil
	}
	return nil, errBadWire
}

func scanStringTableItem(b []byte) (key, val []byte, hasVal bool, err error) {
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return nil, nil, false, errBadWire
		}
		b = b[n:]
		wire := tag & 7
		if wire == 2 {
			l, m := binary.Uvarint(b)
			if m <= 0 || l > uint64(len(b)-m) {
				return nil, nil, false, errBadWire
			}
			body := b[m : m+int(l)]
			switch tag >> 3 {
			case 1:
				key = body
			case 2:
				val = body
				hasVal = true
			}
			b = b[m+int(l):]
			continue
		}
		if b, err = skipWireField(b, wire); err != nil {
			return nil, nil, false, err
		}
	}
	return key, val, hasVal, nil
}

// scanStringTableForBaselines inspects one CDemoStringTablesTableT without unmarshaling
// unrelated tables, returning raw baseline bytes for heroKey and pieceKey if present.
func scanStringTableForBaselines(b []byte, heroKey, pieceKey string) (heroRaw, pieceRaw []byte, hasHero, hasPiece bool, err error) {
	// First locate table_name (field 1); in practice it is always the very first field.
	var name []byte
	var itemsStart []byte
	scan := b
	for len(scan) > 0 {
		tag, n := binary.Uvarint(scan)
		if n <= 0 {
			return nil, nil, false, false, errBadWire
		}
		field, wire := tag>>3, tag&7
		if field == 1 && wire == 2 {
			l, m := binary.Uvarint(scan[n:])
			if m <= 0 || l > uint64(len(scan)-n-m) {
				return nil, nil, false, false, errBadWire
			}
			name = scan[n+m : n+m+int(l)]
			if string(name) != "instancebaseline" {
				return nil, nil, false, false, nil
			}
			if itemsStart == nil {
				itemsStart = scan[n+m+int(l):]
			}
			break
		}
		if field == 2 && wire == 2 && itemsStart == nil {
			itemsStart = scan
		}
		rest, err := skipWireField(scan[n:], wire)
		if err != nil {
			return nil, nil, false, false, err
		}
		scan = rest
	}
	if string(name) != "instancebaseline" {
		return nil, nil, false, false, nil
	}
	for len(itemsStart) > 0 {
		tag, n := binary.Uvarint(itemsStart)
		if n <= 0 {
			return nil, nil, false, false, errBadWire
		}
		itemsStart = itemsStart[n:]
		wire := tag & 7
		if tag>>3 == 2 && wire == 2 {
			l, m := binary.Uvarint(itemsStart)
			if m <= 0 || l > uint64(len(itemsStart)-m) {
				return nil, nil, false, false, errBadWire
			}
			k, v, hv, err := scanStringTableItem(itemsStart[m : m+int(l)])
			if err != nil {
				return nil, nil, false, false, err
			}
			if heroKey != "" && len(k) == len(heroKey) && string(k) == heroKey {
				if hv {
					heroRaw = v
				} else {
					heroRaw = nil
				}
				hasHero = true
			} else if pieceKey != "" && len(k) == len(pieceKey) && string(k) == pieceKey {
				if hv {
					pieceRaw = v
				} else {
					pieceRaw = nil
				}
				hasPiece = true
			}
			itemsStart = itemsStart[m+int(l):]
			continue
		}
		if itemsStart, err = skipWireField(itemsStart, wire); err != nil {
			return nil, nil, false, false, err
		}
	}
	return heroRaw, pieceRaw, hasHero, hasPiece, nil
}

// extractFullPacket scans a CDemoFullPacket in raw wire bytes, pulling only heroKey/pieceKey
// from "instancebaseline" (skipping all other string tables) and slicing CDemoPacket.data.
func extractFullPacket(payload []byte, heroKey, pieceKey string, wantPacket bool) (heroRaw, pieceRaw, pktData []byte, hasHero, hasPiece bool, err error) {
	b := payload
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return nil, nil, nil, false, false, errBadWire
		}
		b = b[n:]
		wire := tag & 7
		if wire == 2 {
			l, m := binary.Uvarint(b)
			if m <= 0 || l > uint64(len(b)-m) {
				return nil, nil, nil, false, false, errBadWire
			}
			body := b[m : m+int(l)]
			switch tag >> 3 {
			case 1: // string_table (CDemoStringTables)
				st := body
				for len(st) > 0 {
					stag, sn := binary.Uvarint(st)
					if sn <= 0 {
						return nil, nil, nil, false, false, errBadWire
					}
					st = st[sn:]
					swire := stag & 7
					if stag>>3 == 1 && swire == 2 {
						sl, sm := binary.Uvarint(st)
						if sm <= 0 || sl > uint64(len(st)-sm) {
							return nil, nil, nil, false, false, errBadWire
						}
						hr, pr, hh, hp, err := scanStringTableForBaselines(st[sm:sm+int(sl)], heroKey, pieceKey)
						if err != nil {
							return nil, nil, nil, false, false, err
						}
						if hh {
							heroRaw, hasHero = hr, true
						}
						if hp {
							pieceRaw, hasPiece = pr, true
						}
						st = st[sm+int(sl):]
						continue
					}
					if st, err = skipWireField(st, swire); err != nil {
						return nil, nil, nil, false, false, err
					}
				}
			case 2: // packet (CDemoPacket)
				if wantPacket {
					pd, err := demofile.PacketData(body)
					if err != nil {
						return nil, nil, nil, false, false, err
					}
					pktData = pd
				}
			}
			b = b[m+int(l):]
			continue
		}
		if b, err = skipWireField(b, wire); err != nil {
			return nil, nil, nil, false, false, err
		}
	}
	return heroRaw, pieceRaw, pktData, hasHero, hasPiece, nil
}

func updateTableID(b []byte) (int32, bool) {
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return 0, false
		}
		b = b[n:]
		wire := tag & 7
		if tag>>3 == 1 && wire == 0 {
			v, m := binary.Uvarint(b)
			if m <= 0 {
				return 0, false
			}
			return int32(v), true
		}
		var err error
		if b, err = skipWireField(b, wire); err != nil {
			return 0, false
		}
	}
	return 0, true
}

func isTrackMessage(kind int32) bool {
	return kind == index.MsgPacketEntities || kind == index.MsgUpdateStringTable || kind == index.MsgCreateStringTable
}

type segOut struct {
	heroes map[uint32][]Sample
	pieces map[uint32][]Sample
	last   uint32
}

// Read parses a Deadlock .dem replay in parallel across DEM_FullPacket segments and
// returns per-slot hero and chess piece samples plus the highest observed sample tick.
func Read(path, heroClass, chessPieceClass string, maxReplayTicks uint32) (map[uint32][]Sample, map[uint32][]Sample, uint32, error) {
	r, err := demofile.Open(path)
	if err != nil {
		return nil, nil, 0, err
	}
	sg, err := index.ReadSignon(r)
	if err != nil {
		r.Close()
		return nil, nil, 0, err
	}
	maxCoord := defaultMaxCoord
	if sg.ServerInfo != nil {
		if cfg := sg.ServerInfo.GetGameSessionConfig(); cfg != nil && cfg.GetMaxCoord() > 0 {
			maxCoord = cfg.GetMaxCoord()
		}
	}

	segs := []index.Segment{{Start: sg.End}}
	var end int64
	haveFirst := false
	var firstTick uint32
	for {
		rec, err := r.NextHeader()
		if err == io.EOF {
			break
		}
		if err != nil {
			r.Close()
			return nil, nil, 0, err
		}
		if rec.Tick == demofile.SignonTick {
			continue
		}
		if rec.Kind == demofile.Stop {
			end = rec.Offset
			break
		}
		if !haveFirst {
			firstTick = rec.Tick
			segs[0].Tick = rec.Tick
			haveFirst = true
		}
		if rec.Kind == demofile.FullPacket && rec.Tick > firstTick {
			segs[len(segs)-1].End = rec.Offset
			segs = append(segs, index.Segment{Start: rec.Offset, Tick: rec.Tick})
		}
	}
	if end == 0 {
		if info, statErr := os.Stat(path); statErr == nil {
			end = info.Size()
		}
	}
	r.Close()
	if end == 0 {
		return nil, nil, 0, errors.New("replay has no records")
	}
	segs[len(segs)-1].End = end

	heroBind := bindTarget(sg.Schema.ClassesByNam[heroClass])
	pieceBind := bindTarget(sg.Schema.ClassesByNam[chessPieceClass])
	if heroBind == nil && pieceBind == nil {
		return map[uint32][]Sample{}, map[uint32][]Sample{}, 0, nil
	}

	var heroKey, pieceKey string
	if heroBind != nil {
		heroKey = strconv.Itoa(int(heroBind.classID))
	}
	if pieceBind != nil {
		pieceKey = strconv.Itoa(int(pieceBind.classID))
	}

	// Scan only "instancebaseline" for heroKey/pieceKey from each DEM_FullPacket in parallel.
	type snapDelta struct {
		heroRaw  []byte
		pieceRaw []byte
		hasHero  bool
		hasPiece bool
	}
	deltas := make([]snapDelta, len(segs))
	snapErrs := make([]error, len(segs))
	var swg sync.WaitGroup
	for i := 1; i < len(segs); i++ {
		swg.Add(1)
		go func(i int) {
			defer swg.Done()
			sr, sf, err := index.OpenSegment(path, segs[i])
			if err != nil {
				snapErrs[i] = err
				return
			}
			defer sr.Close()
			defer sf.Close()
			var rec demofile.Record
			var rawBuf, decBuf []byte
			if err := sr.NextReuse(&rec, &rawBuf, &decBuf); err != nil {
				snapErrs[i] = err
				return
			}
			hr, pr, _, hh, hp, err := extractFullPacket(rec.Payload, heroKey, pieceKey, false)
			if err != nil {
				snapErrs[i] = err
				return
			}
			if hh {
				deltas[i].heroRaw = bytes.Clone(hr)
				deltas[i].hasHero = true
			}
			if hp {
				deltas[i].pieceRaw = bytes.Clone(pr)
				deltas[i].hasPiece = true
			}
		}(i)
	}
	swg.Wait()

	seeds := make([]segSeed, len(segs))
	var curHero, curPiece []byte
	var signonIB *tables.Table
	if ib := sg.Tables.ByName("instancebaseline"); ib != nil {
		signonIB = ib
		for _, e := range ib.Entries {
			if e == nil {
				continue
			}
			if heroKey != "" && e.Key == heroKey {
				curHero = e.Value
			} else if pieceKey != "" && e.Key == pieceKey {
				curPiece = e.Value
			}
		}
	}
	seeds[0] = segSeed{heroRaw: curHero, pieceRaw: curPiece}
	for i := 1; i < len(segs); i++ {
		if snapErrs[i] != nil {
			return nil, nil, 0, fmt.Errorf("segment %d snapshot: %w", i, snapErrs[i])
		}
		if deltas[i].hasHero {
			curHero = deltas[i].heroRaw
		}
		if deltas[i].hasPiece {
			curPiece = deltas[i].pieceRaw
		}
		seeds[i] = segSeed{heroRaw: curHero, pieceRaw: curPiece}
	}

	// Process all segments in parallel (longest segments first for load balance).
	workers := runtime.GOMAXPROCS(0)
	if workers < 1 {
		workers = 1
	}
	order := make([]int, len(segs))
	for i := range order {
		order[i] = i
	}
	sort.Slice(order, func(a, b int) bool {
		sa, sb := segs[order[a]], segs[order[b]]
		return sa.End-sa.Start > sb.End-sb.Start
	})

	outs := make([]segOut, len(segs))
	errs := make([]error, len(segs))
	var wg sync.WaitGroup
	sem := make(chan struct{}, workers)
	for _, i := range order {
		wg.Add(1)
		sem <- struct{}{}
		go func(i int) {
			defer wg.Done()
			defer func() { <-sem }()
			outs[i], errs[i] = readSegment(path, segs[i], sg.Schema, sg.Tables, signonIB, seeds[i], heroBind, pieceBind, maxCoord, maxReplayTicks)
		}(i)
	}
	wg.Wait()

	for i, err := range errs {
		if err != nil {
			return nil, nil, 0, fmt.Errorf("segment %d: %w", i, err)
		}
	}

	heroCounts := map[uint32]int{}
	pieceCounts := map[uint32]int{}
	var last uint32
	for _, o := range outs {
		if o.last > last {
			last = o.last
		}
		for slot, list := range o.heroes {
			heroCounts[slot] += len(list)
		}
		for slot, list := range o.pieces {
			pieceCounts[slot] += len(list)
		}
	}
	heroes := make(map[uint32][]Sample, len(heroCounts))
	for slot, n := range heroCounts {
		heroes[slot] = make([]Sample, 0, n)
	}
	pieces := make(map[uint32][]Sample, len(pieceCounts))
	for slot, n := range pieceCounts {
		pieces[slot] = make([]Sample, 0, n)
	}
	for _, o := range outs {
		for slot, list := range o.heroes {
			dst := heroes[slot]
			for _, s := range list {
				if n := len(dst); n > 0 && dst[n-1].Tick == s.Tick {
					dst[n-1] = s
				} else {
					dst = append(dst, s)
				}
			}
			heroes[slot] = dst
		}
		for slot, list := range o.pieces {
			dst := pieces[slot]
			for _, s := range list {
				if n := len(dst); n > 0 && dst[n-1].Tick == s.Tick {
					dst[n-1] = s
				} else {
					dst = append(dst, s)
				}
			}
			pieces[slot] = dst
		}
	}
	return heroes, pieces, last, nil
}

func readSegment(
	path string,
	seg index.Segment,
	schema *s2.Schema,
	signonTables *tables.Snapshot,
	signonIB *tables.Table,
	seed segSeed,
	heroBind, pieceBind *targetBinding,
	maxCoord float32,
	maxReplayTicks uint32,
) (segOut, error) {
	r, f, err := index.OpenSegment(path, seg)
	if err != nil {
		return segOut{}, err
	}
	defer r.Close()
	defer f.Close()

	out := segOut{
		heroes: map[uint32][]Sample{},
		pieces: map[uint32][]Sample{},
	}

	tableIDs := map[string]int32{}
	var nextTableID int32
	if signonTables != nil {
		for _, t := range signonTables.Tables {
			if t != nil {
				tableIDs[t.Name] = t.ID
			}
		}
		nextTableID = int32(len(signonTables.Tables))
	}
	var ibTable *tables.Table
	ibTableID := int32(-1)
	if signonIB != nil {
		cp := *signonIB
		cp.Entries = nil
		cp.Clientside = nil
		ibTable = &cp
		ibTableID = signonIB.ID
	}

	var bc baselineCache
	if heroBind != nil {
		bc.heroKey = strconv.Itoa(int(heroBind.classID))
		if len(seed.heroRaw) > 0 {
			bc.setHero(seed.heroRaw, heroBind)
		}
	}
	if pieceBind != nil {
		bc.pieceKey = strconv.Itoa(int(pieceBind.classID))
		if len(seed.pieceRaw) > 0 {
			bc.setPiece(seed.pieceRaw, pieceBind)
		}
	}

	heroID := int32(-1)
	if heroBind != nil {
		heroID = heroBind.classID
	}
	pieceID := int32(-1)
	if pieceBind != nil {
		pieceID = pieceBind.classID
	}

	ents := make([]trackEnt, entity.MaxEntities)
	activePieces := map[int32]struct{}{}
	var pathsBuf []s2.Path
	var msgScratch []byte
	var pe protocol.CSVCMsg_PacketEntities
	var br bitio.Reader
	var fullKeep [entity.MaxEntities]bool

	var lastPieceTick uint32
	havePieceTick := false

	samplePieces := func(tick uint32) {
		if len(activePieces) == 0 || tick > maxReplayTicks {
			return
		}
		for idx := range activePieces {
			e := &ents[idx]
			if !e.active || e.kind != 2 {
				delete(activePieces, idx)
				continue
			}
			if e.state.haveMask != 0x3f {
				continue
			}
			px := coordFromCell(e.state.cell[0], e.state.vec[0], maxCoord)
			py := coordFromCell(e.state.cell[1], e.state.vec[1], maxCoord)
			pz := coordFromCell(e.state.cell[2], e.state.vec[2], maxCoord)
			if !validPos(px, py, pz) {
				continue
			}
			slot := PieceSlot(idx, e.serial)
			appendSample(out.pieces, slot, Sample{
				Tick:   tick,
				Serial: e.serial,
				Alive:  e.state.lifeState == 0,
				Pos:    [3]float32{px, py, pz},
			})
		}
	}

	applyPacketEntities := func(tick uint32, pe *protocol.CSVCMsg_PacketEntities) error {
		data := pe.GetEntityData()
		se := pe.GetSerializedEntities()
		if len(data) == 0 {
			data = se
			se = nil
		}
		isFull := !pe.GetLegacyIsDelta()
		updates := int(pe.GetUpdatedEntries())

		// Attempt fast-skip using SerializedEntities per-entity bit lengths when available.
		hasSizes := len(se) > 0
		sePos := 0
		nextSize := func() (uint32, bool) {
			if !hasSizes || sePos >= len(se) {
				return 0, false
			}
			v, n := binary.Uvarint(se[sePos:])
			if n <= 0 {
				hasSizes = false
				return 0, false
			}
			sePos += n
			return uint32(v), true
		}

		// For full frames, prepare a clean slate; existing entries not updated will be cleared.
		if isFull {
			clear(fullKeep[:])
		}

		br.Reset(data)
		idx := int32(-1)
		heroTickSampled := false
		for ; updates > 0; updates-- {
			off, err := br.ReadUBitVar()
			if err != nil {
				return err
			}
			idx += int32(off) + 1
			if idx < 0 || idx >= entity.MaxEntities {
				return entity.ErrBadIndex
			}
			cmd, err := br.ReadBits(2)
			if err != nil {
				return err
			}
			switch cmd {
			case entity.CmdCreate:
				if isFull {
					fullKeep[idx] = true
				}
				cid, err := br.ReadBits(schema.ClassIDBits)
				if err != nil {
					return err
				}
				serial, err := br.ReadBits(entity.SerialBits)
				if err != nil {
					return err
				}
				if _, err := br.ReadUvarint32(); err != nil {
					return err
				}
				classID := int32(cid)
				var kind uint8
				var st trackState
				if classID == heroID {
					kind = 1
					st = bc.heroSt
				} else if classID == pieceID {
					kind = 2
					st = bc.pieceSt
				}
				ents[idx] = trackEnt{
					classID: classID,
					serial:  int32(serial),
					active:  true,
					kind:    kind,
					state:   st,
				}
				sz, okSz := nextSize()
				if kind == 0 {
					delete(activePieces, idx)
					if okSz && int(sz) <= br.Remaining() {
						if err := br.Skip(int(sz)); err != nil {
							return err
						}
					} else {
						cls := schema.Classes[classID]
						if cls == nil {
							return entity.ErrUnknownClass
						}
						if err := skipEntityFields(&br, cls, &pathsBuf); err != nil {
							return err
						}
					}
					continue
				}
				var bind *targetBinding
				if kind == 1 {
					delete(activePieces, idx)
					bind = heroBind
				} else {
					activePieces[idx] = struct{}{}
					bind = pieceBind
				}
				startPos := br.Pos()
				if err := bind.readFields(&br, &ents[idx].state, &pathsBuf); err != nil {
					return err
				}
				if okSz && br.Pos()-startPos != int(sz) {
					// If SerializedEntities ever disagrees with actual field bits, disable fast skip.
					hasSizes = false
				}
				if kind == 1 && tick <= maxReplayTicks && ents[idx].state.haveMask == 0x3f {
					e := &ents[idx]
					px := coordFromCell(e.state.cell[0], e.state.vec[0], maxCoord)
					py := coordFromCell(e.state.cell[1], e.state.vec[1], maxCoord)
					pz := coordFromCell(e.state.cell[2], e.state.vec[2], maxCoord)
					if validPos(px, py, pz) {
						if tick > out.last {
							out.last = tick
						}
						heroTickSampled = true
						appendSample(out.heroes, uint32(idx), Sample{
							Tick:   tick,
							Serial: e.serial,
							Alive:  e.state.lifeState == 0,
							Pos:    [3]float32{px, py, pz},
						})
					}
				}
			case entity.CmdUpdate:
				if isFull {
					fullKeep[idx] = true
				}
				e := &ents[idx]
				classID := e.classID
				e.active = true
				sz, okSz := nextSize()
				if e.kind == 0 {
					if okSz && int(sz) <= br.Remaining() {
						if err := br.Skip(int(sz)); err != nil {
							return err
						}
					} else {
						cls := schema.Classes[classID]
						if cls == nil {
							return entity.ErrUnknownEntity
						}
						if err := skipEntityFields(&br, cls, &pathsBuf); err != nil {
							return err
						}
					}
					continue
				}
				var bind *targetBinding
				if e.kind == 1 {
					bind = heroBind
				} else {
					activePieces[idx] = struct{}{}
					bind = pieceBind
				}
				startPos := br.Pos()
				if err := bind.readFields(&br, &e.state, &pathsBuf); err != nil {
					return err
				}
				if okSz && br.Pos()-startPos != int(sz) {
					hasSizes = false
				}
				if e.kind == 1 && tick <= maxReplayTicks && e.state.haveMask == 0x3f {
					px := coordFromCell(e.state.cell[0], e.state.vec[0], maxCoord)
					py := coordFromCell(e.state.cell[1], e.state.vec[1], maxCoord)
					pz := coordFromCell(e.state.cell[2], e.state.vec[2], maxCoord)
					if validPos(px, py, pz) {
						if tick > out.last {
							out.last = tick
						}
						heroTickSampled = true
						appendSample(out.heroes, uint32(idx), Sample{
							Tick:   tick,
							Serial: e.serial,
							Alive:  e.state.lifeState == 0,
							Pos:    [3]float32{px, py, pz},
						})
					}
				}
			case entity.CmdLeave:
				ents[idx].active = false
				delete(activePieces, idx)
			case entity.CmdDelete:
				ents[idx] = trackEnt{}
				delete(activePieces, idx)
			}
		}

		if isFull {
			for i := range ents {
				if ents[i].active && !fullKeep[i] {
					ents[i] = trackEnt{}
					delete(activePieces, int32(i))
				}
			}
		}

		if heroTickSampled && (!havePieceTick || tick != lastPieceTick) {
			havePieceTick = true
			lastPieceTick = tick
			samplePieces(tick)
		}
		return nil
	}

	applyPacket := func(tick uint32, data []byte) error {
		return demofile.ForEachMessage(data, isTrackMessage, &msgScratch, func(kind int32, payload []byte) error {
			switch kind {
			case index.MsgCreateStringTable:
				ct := &protocol.CSVCMsg_CreateStringTable{}
				if err := ct.UnmarshalVT(payload); err != nil {
					return err
				}
				name := ct.GetName()
				id, existed := tableIDs[name]
				if !existed {
					id = nextTableID
					nextTableID++
					tableIDs[name] = id
				}
				if name == "instancebaseline" {
					ts := tables.New()
					if localID, err := ts.ApplyCreate(ct); err == nil {
						t := ts.List[localID]
						bc.applyTable(t, heroBind, pieceBind)
						cp := *t
						cp.ID = id
						cp.Entries = nil
						cp.Clientside = nil
						ibTable = &cp
						ibTableID = id
					}
				}
			case index.MsgUpdateStringTable:
				if ibTable == nil {
					return nil
				}
				if tid, ok := updateTableID(payload); ok && tid != ibTableID {
					return nil
				}
				ut := &protocol.CSVCMsg_UpdateStringTable{}
				if err := ut.UnmarshalVT(payload); err != nil {
					return err
				}
				if ut.GetTableId() != ibTableID {
					return nil
				}
				if items, err := ibTable.Parse(ut.GetStringData(), int(ut.GetNumChangedEntries())); err == nil {
					for _, it := range items {
						if heroBind != nil && it.Key == bc.heroKey && it.HasValue {
							bc.setHero(it.Value, heroBind)
						} else if pieceBind != nil && it.Key == bc.pieceKey && it.HasValue {
							bc.setPiece(it.Value, pieceBind)
						}
					}
				}
			case index.MsgPacketEntities:
				pe.Reset()
				if err := pe.UnmarshalVT(payload); err != nil {
					return err
				}
				if err := applyPacketEntities(tick, &pe); err != nil {
					return fmt.Errorf("tick %d: %w", tick, err)
				}
			}
			return nil
		})
	}

	var rec demofile.Record
	var rawBuf, decBuf []byte
	for {
		err := r.NextReuse(&rec, &rawBuf, &decBuf)
		if err == io.EOF {
			break
		}
		if err != nil {
			return segOut{}, err
		}
		tick := rec.Tick
		if tick == demofile.SignonTick {
			tick = 0
		}
		switch rec.Kind {
		case demofile.Packet, demofile.SignonPacket:
			data, err := demofile.PacketData(rec.Payload)
			if err != nil {
				return segOut{}, err
			}
			if err := applyPacket(tick, data); err != nil {
				return segOut{}, err
			}
		case demofile.FullPacket:
			hr, pr, pktData, hh, hp, err := extractFullPacket(rec.Payload, bc.heroKey, bc.pieceKey, true)
			if err != nil {
				return segOut{}, err
			}
			if hh && heroBind != nil {
				bc.setHero(hr, heroBind)
			}
			if hp && pieceBind != nil {
				bc.setPiece(pr, pieceBind)
			}
			if len(pktData) > 0 {
				if err := applyPacket(tick, pktData); err != nil {
					return segOut{}, err
				}
			}
		}
	}
	return out, nil
}
