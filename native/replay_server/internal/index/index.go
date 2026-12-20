package index

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"os"
	"runtime"
	"slices"
	"sort"
	"sync"
	"time"

	s2c "github.com/klauspost/compress/s2"
	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/particles"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/tables"
)

// DefaultStride is the keyframe spacing in ticks (1 s at 64 Hz).
const DefaultStride = 64

// Options tune Build.
type Options struct {
	Stride  uint32
	Workers int
	// DeltasInMemory keeps every tick's entity and string-table messages in RAM. Otherwise
	// seeks read the ticks after a keyframe straight from the replay file.
	DeltasInMemory bool
	// ChunkCache is the byte budget of decompressed keyframe chunks.
	ChunkCache int
}

// Blob is one entity of a keyframe: identity plus where its canonical packed fields live.
// Blob data is stored snappy-compressed in per-keyframe chunks; keyframes share unchanged
// blobs. Blobs hold no pointers, so the collector never scans the keyframe store.
type Blob struct {
	Index  int32
	Class  int32
	Serial uint32
	Extra  uint32
	Chunk  uint32
	Off, N uint32
	Active bool
}

// blobRef is a keyframe blob seen as entity.Packed; equal refs are the same blob.
type blobRef struct {
	ix *Index
	id uint32
}

// Bytes implements entity.Packed.
func (r blobRef) Bytes() []byte { return r.ix.BlobBytes(r.id) }

// BlobBytes returns a blob's packed fields.
func (ix *Index) BlobBytes(id uint32) []byte {
	b := &ix.Blobs[id]
	raw := ix.chunks.get(ix, b.Chunk)
	return raw[b.Off : b.Off+b.N : b.Off+b.N]
}

// chunkCache keeps recently used chunks decompressed, up to a byte budget.
type chunkCache struct {
	mu     sync.Mutex
	budget int
	used   int
	m      map[uint32][]byte
	order  []uint32
}

func newChunkCache(budget int) *chunkCache {
	return &chunkCache{budget: budget, m: map[uint32][]byte{}}
}

func (cc *chunkCache) get(ix *Index, c uint32) []byte {
	cc.mu.Lock()
	if raw, ok := cc.m[c]; ok {
		cc.mu.Unlock()
		return raw
	}
	cc.mu.Unlock()
	raw, err := s2c.Decode(nil, ix.Chunks[c])
	if err != nil {
		panic(fmt.Sprintf("index: corrupt keyframe chunk %d: %v", c, err))
	}
	cc.mu.Lock()
	defer cc.mu.Unlock()
	if have, ok := cc.m[c]; ok {
		return have
	}
	cc.m[c] = raw
	cc.order = append(cc.order, c)
	cc.used += len(raw)
	for cc.used > cc.budget && len(cc.order) > 1 {
		old := cc.order[0]
		cc.order = cc.order[1:]
		cc.used -= len(cc.m[old])
		delete(cc.m, old)
	}
	return raw
}

// Keyframe is the full replay state after every record of Tick.
type Keyframe struct {
	Tick       uint32
	ServerTick uint32
	// Ents are blob ids in entity index order.
	Ents   []uint32
	Tables *tables.Snapshot
}

// Segment is a run of records one worker indexes: the first starts after signon, the rest at
// a DEM_FullPacket.
type Segment struct {
	Start, End int64
	Tick       uint32
}

// Stats describes a build.
type Stats struct {
	Records     int
	Messages    int
	Keyframes   int
	UniqueBlobs int
	BlobBytes   int64
	ChunkBytes  int64
	DeltaBytes  int64
	ParticleMsg int
	// SpawnGroupLoads counts net_SpawnGroup_Load messages after signon.
	SpawnGroupLoads int
	Elapsed         time.Duration
}

// SpawnGroupMsg is a post-signon spawn-group message (e.g. net_SpawnGroup_Load delivered
// on tick 1 instead of DEM_SpawnGroups in signon) needed to load the world in stub demos.
type SpawnGroupMsg struct {
	Tick uint32
	Kind int32
	Data []byte
}

// Index is the seekable model of one replay.
type Index struct {
	Path      string
	Signon    *Signon
	Stride    uint32
	Keyframes []*Keyframe
	// Blocks[k] holds the PacketEntities and string-table messages of ticks (k*Stride, (k+1)*Stride].
	Blocks    [][]byte
	Segments  []Segment
	FirstTick uint32
	LastTick  uint32
	Particles *particles.Index
	// SpawnGroupMsgs holds post-signon spawn-group messages in tick order.
	SpawnGroupMsgs []SpawnGroupMsg
	// TickOffsets[t] is the file offset of the first record with tick >= t.
	TickOffsets []int64
	// Tail holds the records after DEM_Stop's tick: DEM_Stop, DEM_SpawnGroups, DEM_FileInfo.
	Tail  []demofile.Record
	Masks *Masks
	// Blobs is every keyframe blob; Chunks holds their compressed data.
	Blobs    []Blob
	Chunks   [][]byte
	Stats    Stats
	baseline *SharedBaselines
	chunks   *chunkCache
	file     *os.File
	inMemory bool
}

// Close releases the replay file.
func (ix *Index) Close() error {
	if ix.file != nil {
		return ix.file.Close()
	}
	return nil
}

// SharedBaselines caches decoded baselines by their immutable table entry, across seeks.
type SharedBaselines struct {
	mu    sync.Mutex
	cache map[*tables.Entry]*entity.Fields
}

// Build indexes the replay at path.
func Build(path string, opt Options) (*Index, error) {
	start := time.Now()
	if opt.Stride == 0 {
		opt.Stride = DefaultStride
	}
	if opt.Workers <= 0 {
		opt.Workers = runtime.GOMAXPROCS(0)
	}
	r, err := demofile.Open(path)
	if err != nil {
		return nil, err
	}
	sg, err := ReadSignon(r)
	if err != nil {
		r.Close()
		return nil, err
	}
	if opt.ChunkCache <= 0 {
		opt.ChunkCache = 32 << 20
	}
	ix := &Index{Path: path, Signon: sg, Stride: opt.Stride, Masks: NewMasks(sg.Schema),
		baseline: &SharedBaselines{cache: map[*tables.Entry]*entity.Fields{}},
		chunks:   newChunkCache(opt.ChunkCache), inMemory: opt.DeltasInMemory}

	// Frame the records without reading payloads.
	segs := []Segment{{Start: sg.End}}
	var offsets []int64
	var end int64
	haveFirst := false
	for {
		rec, err := r.NextHeader()
		if err == io.EOF {
			break
		}
		if err != nil {
			r.Close()
			return nil, err
		}
		ix.Stats.Records++
		if rec.Tick == demofile.SignonTick {
			continue
		}
		if rec.Kind == demofile.Stop {
			end = rec.Offset
			ix.LastTick = max(ix.LastTick, rec.Tick)
			break
		}
		if !haveFirst {
			ix.FirstTick = rec.Tick
			segs[0].Tick = rec.Tick
			haveFirst = true
		}
		for uint32(len(offsets)) <= rec.Tick {
			offsets = append(offsets, rec.Offset)
		}
		if rec.Kind == demofile.FullPacket && rec.Tick > ix.FirstTick {
			segs[len(segs)-1].End = rec.Offset
			segs = append(segs, Segment{Start: rec.Offset, Tick: rec.Tick})
		}
		ix.LastTick = max(ix.LastTick, rec.Tick)
	}
	for {
		rec, err := r.Next()
		if err != nil {
			break
		}
		ix.Tail = append(ix.Tail, rec)
	}
	r.Close()
	if end == 0 {
		return nil, errors.New("index: replay has no DEM_Stop")
	}
	segs[len(segs)-1].End = end
	ix.Segments = segs
	ix.TickOffsets = offsets
	if stop, err := ix.stopRecord(path, end); err == nil {
		ix.Tail = append([]demofile.Record{stop}, ix.Tail...)
	}

	seeds, err := ix.segmentTables(segs)
	if err != nil {
		return nil, err
	}

	nk := int(ix.LastTick/opt.Stride) + 1
	ix.Keyframes = make([]*Keyframe, nk)
	ix.Blocks = make([][]byte, nk)
	results := make([]*segResult, len(segs))
	errs := make([]error, len(segs))
	var wg sync.WaitGroup
	sem := make(chan struct{}, opt.Workers)
	// Longest segments first keeps the tail of the schedule short.
	order := make([]int, len(segs))
	for i := range order {
		order[i] = i
	}
	sort.Slice(order, func(a, b int) bool {
		sa, sb := segs[order[a]], segs[order[b]]
		return sa.End-sa.Start > sb.End-sb.Start
	})
	for _, i := range order {
		wg.Add(1)
		sem <- struct{}{}
		go func(i int) {
			defer wg.Done()
			defer func() { <-sem }()
			next := uint32(1<<32 - 1)
			if i+1 < len(segs) {
				next = segs[i+1].Tick
			}
			results[i], errs[i] = ix.indexSegment(segs[i], next, seeds[i])
		}(i)
	}
	wg.Wait()
	for i, err := range errs {
		if err != nil {
			return nil, fmt.Errorf("segment %d: %w", i, err)
		}
	}
	pb := particles.NewBuilder()
	for _, res := range results {
		blobBase, chunkBase := uint32(len(ix.Blobs)), uint32(len(ix.Chunks))
		for _, b := range res.blobs {
			b.Chunk += chunkBase
			ix.Blobs = append(ix.Blobs, b)
		}
		ix.Chunks = append(ix.Chunks, res.chunks...)
		for _, ikf := range res.keyframes {
			for i := range ikf.kf.Ents {
				ikf.kf.Ents[i] += blobBase
			}
			ix.Keyframes[ikf.slot] = ikf.kf
		}
		for k, b := range res.blocks {
			ix.Blocks[k] = b
			ix.Stats.DeltaBytes += int64(len(b))
		}
		for _, pm := range res.particles {
			if err := pb.Add(pm.tick, pm.data, false); err != nil {
				return nil, err
			}
		}
		ix.SpawnGroupMsgs = append(ix.SpawnGroupMsgs, res.spawnGroups...)
		ix.Stats.Messages += res.messages
		ix.Stats.ParticleMsg += len(res.particles)
		ix.Stats.SpawnGroupLoads += res.spawnGroupLoads
		ix.Stats.UniqueBlobs += res.uniqueBlobs
		ix.Stats.BlobBytes += res.blobBytes
		ix.Stats.ChunkBytes += res.chunkBytes
	}
	slices.SortStableFunc(ix.SpawnGroupMsgs, func(a, b SpawnGroupMsg) int {
		if a.Tick < b.Tick {
			return -1
		}
		if a.Tick > b.Tick {
			return 1
		}
		return 0
	})
	firstSlot := int(ix.FirstTick / opt.Stride)
	if firstSlot < len(ix.Keyframes) && ix.Keyframes[firstSlot] != nil {
		for k := 0; k < firstSlot; k++ {
			ix.Keyframes[k] = ix.Keyframes[firstSlot]
		}
	}
	for k, kf := range ix.Keyframes {
		if kf == nil {
			return nil, fmt.Errorf("index: missing keyframe at tick %d", k*int(opt.Stride))
		}
	}
	ix.Particles = pb.Build()
	if !ix.inMemory {
		if ix.file, err = os.Open(path); err != nil {
			return nil, err
		}
	}
	ix.Stats.Keyframes = len(ix.Keyframes)
	ix.Stats.Elapsed = time.Since(start)
	return ix, nil
}

func (ix *Index) stopRecord(path string, off int64) (demofile.Record, error) {
	f, err := os.Open(path)
	if err != nil {
		return demofile.Record{}, err
	}
	defer f.Close()
	if _, err := f.Seek(off, io.SeekStart); err != nil {
		return demofile.Record{}, err
	}
	return demofile.NewSectionReader(f, off).Next()
}

type particleMsg struct {
	tick uint32
	data []byte
}

type indexedKeyframe struct {
	slot int
	kf   *Keyframe
}

type segResult struct {
	keyframes []indexedKeyframe
	blobs     []Blob
	chunks    [][]byte
	blocks    map[int][]byte
	particles []particleMsg
	// spawnGroups holds post-signon spawn-group messages in record order.
	spawnGroups []SpawnGroupMsg
	// spawnGroupLoads counts net_SpawnGroup_Load after signon.
	spawnGroupLoads int
	messages        int
	uniqueBlobs     int
	blobBytes       int64
	chunkBytes      int64
}

// OpenSegment returns a reader over a segment's records.
func OpenSegment(path string, seg Segment) (*demofile.Reader, *os.File, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, nil, err
	}
	return demofile.NewSectionReader(io.NewSectionReader(f, seg.Start, seg.End-seg.Start), seg.Start), f, nil
}

// blockWriter collects one block's tick records.
type blockWriter struct {
	buf  []byte
	tick uint32
	n    int
	head int
}

func (b *blockWriter) begin(tick uint32) {
	b.tick = tick
	b.head = len(b.buf)
	b.buf = binary.LittleEndian.AppendUint32(b.buf, tick)
	b.buf = binary.LittleEndian.AppendUint16(b.buf, 0)
	b.n = 0
}

func (b *blockWriter) add(kind int32, data []byte) {
	b.buf = binary.AppendUvarint(b.buf, uint64(kind))
	b.buf = binary.AppendUvarint(b.buf, uint64(len(data)))
	b.buf = append(b.buf, data...)
	b.n++
	binary.LittleEndian.PutUint16(b.buf[b.head+4:], uint16(b.n))
}

// BlockTick is one tick of a delta block.
type BlockTick struct {
	Tick uint32
	Msgs []demofile.Message
}

// ReadBlock decodes a block.
func ReadBlock(data []byte) ([]BlockTick, error) {
	raw, err := s2c.Decode(nil, data)
	if err != nil {
		return nil, err
	}
	var out []BlockTick
	for len(raw) > 0 {
		if len(raw) < 6 {
			return nil, errors.New("index: bad block")
		}
		bt := BlockTick{Tick: binary.LittleEndian.Uint32(raw)}
		n := int(binary.LittleEndian.Uint16(raw[4:]))
		raw = raw[6:]
		for ; n > 0; n-- {
			k, a := binary.Uvarint(raw)
			l, b := binary.Uvarint(raw[a:])
			if a <= 0 || b <= 0 || int(l) > len(raw)-a-b {
				return nil, errors.New("index: bad block")
			}
			bt.Msgs = append(bt.Msgs, demofile.Message{Kind: int32(k), Data: raw[a+b : a+b+int(l)]})
			raw = raw[a+b+int(l):]
		}
		out = append(out, bt)
	}
	return out, nil
}

// segmentTables returns the string tables each segment starts from. A DEM_FullPacket
// snapshot holds only some tables, so a segment starts from signon with every earlier
// snapshot applied in order. Only the snapshots are read.
func (ix *Index) segmentTables(segs []Segment) ([]*tables.Snapshot, error) {
	snaps := make([]*protocol.CDemoStringTables, len(segs))
	errs := make([]error, len(segs))
	var wg sync.WaitGroup
	for i := 1; i < len(segs); i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			r, f, err := OpenSegment(ix.Path, segs[i])
			if err != nil {
				errs[i] = err
				return
			}
			defer f.Close()
			rec, err := r.Next()
			if err != nil {
				errs[i] = err
				return
			}
			fp := &protocol.CDemoFullPacket{}
			if err := fp.UnmarshalVT(rec.Payload); err != nil {
				errs[i] = err
				return
			}
			snaps[i] = fp.GetStringTable()
		}(i)
	}
	wg.Wait()
	out := make([]*tables.Snapshot, len(segs))
	ts := tables.Restore(ix.Signon.Tables)
	out[0] = ts.Snapshot()
	for i := 1; i < len(segs); i++ {
		if errs[i] != nil {
			return nil, fmt.Errorf("segment %d snapshot: %w", i, errs[i])
		}
		if snaps[i] != nil {
			ts.ApplyDemo(snaps[i])
		}
		out[i] = ts.Snapshot()
	}
	return out, nil
}

func (ix *Index) indexSegment(seg Segment, next uint32, seed *tables.Snapshot) (*segResult, error) {
	r, f, err := OpenSegment(ix.Path, seg)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	res := &segResult{blocks: map[int][]byte{}}
	pl := NewPlayer(ix.Signon)
	pl.Tables = tables.Restore(seed)
	pl.Baselines.Tables = pl.Tables
	pl.Baselines.Shared = ix.baseline
	dirty := make([]bool, entity.MaxEntities)
	pl.Touched = func(i int32) { dirty[i] = true }
	S := ix.Stride
	var bw blockWriter
	block := -1
	flush := func() {
		if block >= 0 && len(bw.buf) > 0 {
			res.blocks[block] = s2c.EncodeSnappy(nil, bw.buf)
		}
		bw.buf = nil
	}
	cur := uint32(0)
	have := false
	var packer entity.Packer
	var arena, zbuf []byte
	const none = ^uint32(0)
	prev := make([]uint32, entity.MaxEntities)
	for i := range prev {
		prev[i] = none
	}
	slotTick := func(k int) uint32 {
		t := uint32(k) * S
		if t < ix.FirstTick {
			return ix.FirstTick
		}
		return t
	}
	nextK := int(seg.Tick / S)
	for slotTick(nextK) < seg.Tick {
		nextK++
	}
	emitKeyframe := func(slot int, t uint32) {
		kf := &Keyframe{Tick: t, ServerTick: pl.ServerTick, Tables: pl.Tables.Snapshot()}
		kf.Ents = make([]uint32, 0, pl.State.Count())
		chunkID := uint32(len(res.chunks))
		arena = arena[:0]
		for i, e := range pl.State.Ents {
			if e == nil {
				prev[i] = none
				continue
			}
			id := prev[i]
			if id == none || dirty[i] || res.blobs[id].Class != e.Class.ID || res.blobs[id].Serial != e.Serial || res.blobs[id].Active != e.Active {
				off := len(arena)
				arena = packer.Pack(arena, e.Fields)
				id = uint32(len(res.blobs))
				res.blobs = append(res.blobs, Blob{Index: int32(i), Class: e.Class.ID, Serial: e.Serial, Extra: e.Extra,
					Active: e.Active, Chunk: chunkID, Off: uint32(off), N: uint32(len(arena) - off)})
				res.uniqueBlobs++
				res.blobBytes += int64(len(arena) - off)
				prev[i] = id
			}
			dirty[i] = false
			kf.Ents = append(kf.Ents, id)
		}
		if n := s2c.MaxEncodedLen(len(arena)); cap(zbuf) < n {
			zbuf = make([]byte, n)
		}
		z := bytes.Clone(s2c.EncodeSnappy(zbuf[:cap(zbuf)], arena))
		res.chunks = append(res.chunks, z)
		res.chunkBytes += int64(len(z))
		kf.Ents = slices.Clip(kf.Ents)
		res.keyframes = append(res.keyframes, indexedKeyframe{slot: slot, kf: kf})
	}
	flushKeyframes := func(curTick, limit uint32) {
		for {
			target := slotTick(nextK)
			if target >= limit || target >= next {
				return
			}
			emitKeyframe(nextK, curTick)
			nextK++
		}
	}
	pl.OnMessage = func(rec *demofile.Record, m demofile.Message, full bool) error {
		res.messages++
		if full {
			return nil
		}
		switch m.Kind {
		case MsgSpawnGroupLoad:
			tick := rec.Tick
			if tick == demofile.SignonTick {
				tick = 0
			}
			res.spawnGroupLoads++
			res.spawnGroups = append(res.spawnGroups, SpawnGroupMsg{tick, m.Kind, append([]byte(nil), m.Data...)})
		case MsgSpawnGroupManifestUpdate, MsgSpawnGroupSetCreation:
			tick := rec.Tick
			if tick == demofile.SignonTick {
				tick = 0
			}
			res.spawnGroups = append(res.spawnGroups, SpawnGroupMsg{tick, m.Kind, append([]byte(nil), m.Data...)})
		case MsgParticleManager:
			res.particles = append(res.particles, particleMsg{rec.Tick, append([]byte(nil), m.Data...)})
		case MsgPacketEntities, MsgUpdateStringTable, MsgCreateStringTable:
			if rec.Tick == 0 || !ix.inMemory {
				return nil
			}
			k := int((rec.Tick - 1) / S)
			if k != block {
				flush()
				block = k
			}
			if bw.buf == nil || bw.tick != rec.Tick {
				bw.begin(rec.Tick)
			}
			bw.add(m.Kind, m.Data)
		}
		return nil
	}
	for {
		rec, err := r.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, err
		}
		if have && rec.Tick != cur {
			flushKeyframes(cur, rec.Tick)
		}
		if err := pl.Apply(&rec); err != nil {
			return nil, err
		}
		cur, have = rec.Tick, true
	}
	if have {
		limit := next
		if limit == ^uint32(0) {
			limit = ix.LastTick + 1
		}
		flushKeyframes(cur, limit)
	}
	flush()
	return res, nil
}

// Restore builds a live state from a keyframe. Entities stay packed until touched.
func (ix *Index) Restore(kf *Keyframe) (*entity.State, *tables.Tables) {
	ts := tables.Restore(kf.Tables)
	b := &Baselines{Schema: ix.Signon.Schema, Tables: ts, Shared: ix.baseline}
	st := entity.NewState(ix.Signon.Schema, b)
	for _, id := range kf.Ents {
		bl := &ix.Blobs[id]
		st.Ents[bl.Index] = &entity.Entity{Index: bl.Index, Class: ix.Signon.Schema.Classes[bl.Class],
			Serial: bl.Serial, Extra: bl.Extra, Active: bl.Active, Ref: blobRef{ix, id}}
	}
	return st, ts
}

// Target is the replay state at one tick.
type Target struct {
	Tick       uint32
	ServerTick uint32
	State      *entity.State
	Tables     *tables.Tables
}

// StateAt rebuilds the replay state after every record of tick t: the keyframe at or before
// t, then at most Stride-1 ticks of deltas.
func (ix *Index) StateAt(t uint32) (*Target, error) {
	if t < ix.FirstTick {
		t = ix.FirstTick
	}
	if t > ix.LastTick {
		t = ix.LastTick
	}
	k := t / ix.Stride
	kf := ix.Keyframes[k]
	st, ts := ix.Restore(kf)
	tg := &Target{Tick: t, ServerTick: kf.ServerTick, State: st, Tables: ts}
	if t <= kf.Tick {
		return tg, nil
	}
	var dec entity.Decoder
	if !ix.inMemory {
		if err := ix.replayFile(tg, &dec, kf.Tick+1, t); err != nil {
			return nil, err
		}
		return tg, nil
	}
	if ix.Blocks[k] == nil {
		return tg, nil
	}
	ticks, err := ReadBlock(ix.Blocks[k])
	if err != nil {
		return nil, err
	}
	for _, bt := range ticks {
		if bt.Tick > t {
			break
		}
		for _, m := range bt.Msgs {
			if err := ApplyMessage(st, ts, &dec, m, &tg.ServerTick); err != nil {
				return nil, fmt.Errorf("tick %d: %w", bt.Tick, err)
			}
		}
	}
	return tg, nil
}

// replayFile applies the entity and string-table messages of ticks [from, to] read from the
// replay file.
func (ix *Index) replayFile(tg *Target, dec *entity.Decoder, from, to uint32) error {
	if int64(from) >= int64(len(ix.TickOffsets)) {
		return nil
	}
	start := ix.TickOffsets[int64(from)]
	end := ix.Segments[len(ix.Segments)-1].End
	if next := int64(to) + 1; next < int64(len(ix.TickOffsets)) {
		end = ix.TickOffsets[next]
	}
	r := demofile.NewSectionReader(io.NewSectionReader(ix.file, start, end-start), start)
	var msgs []demofile.Message
	for {
		rec, err := r.Next()
		if err == io.EOF {
			return nil
		}
		if err != nil {
			return err
		}
		if rec.Tick > to || rec.Kind != demofile.Packet {
			continue
		}
		pk := &protocol.CDemoPacket{}
		if err := pk.UnmarshalVT(rec.Payload); err != nil {
			return err
		}
		if msgs, err = demofile.Messages(pk.GetData(), msgs); err != nil {
			return err
		}
		for _, m := range msgs {
			if err := ApplyMessage(tg.State, tg.Tables, dec, m, &tg.ServerTick); err != nil {
				return fmt.Errorf("tick %d: %w", rec.Tick, err)
			}
		}
	}
}

// SchemaOf returns the replay schema.
func (ix *Index) SchemaOf() *s2.Schema { return ix.Signon.Schema }
