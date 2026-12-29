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

type Options struct {
	Stride  uint32
	Workers int
	DeltasInMemory bool
	ChunkCache int
}

type Blob struct {
	Index  int32
	Class  int32
	Serial uint32
	Extra  uint32
	Chunk  uint32
	Off, N uint32
	Active bool
}

type blobRef struct {
	ix *Index
	id uint32
}

func (r blobRef) Bytes() []byte { return r.ix.BlobBytes(r.id) }

func (ix *Index) BlobBytes(id uint32) []byte {
	b := &ix.Blobs[id]
	raw := ix.chunks.get(ix, b.Chunk)
	return raw[b.Off : b.Off+b.N : b.Off+b.N]
}

type chunkEntry struct {
	chunk uint32
	raw   []byte
	prev  *chunkEntry
	next  *chunkEntry
}

type chunkCall struct {
	done chan struct{}
	raw  []byte
}

type chunkCache struct {
	mu       sync.Mutex
	budget   int
	used     int
	m        map[uint32]*chunkEntry
	inflight map[uint32]*chunkCall
	head     *chunkEntry
	tail     *chunkEntry
}

func newChunkCache(budget int) *chunkCache {
	return &chunkCache{
		budget:   budget,
		m:        map[uint32]*chunkEntry{},
		inflight: map[uint32]*chunkCall{},
	}
}

func (cc *chunkCache) unlink(e *chunkEntry) {
	if e.prev != nil {
		e.prev.next = e.next
	} else {
		cc.head = e.next
	}
	if e.next != nil {
		e.next.prev = e.prev
	} else {
		cc.tail = e.prev
	}
	e.prev, e.next = nil, nil
}

func (cc *chunkCache) pushFront(e *chunkEntry) {
	e.prev = nil
	e.next = cc.head
	if cc.head != nil {
		cc.head.prev = e
	} else {
		cc.tail = e
	}
	cc.head = e
}

func (cc *chunkCache) get(ix *Index, c uint32) []byte {
	cc.mu.Lock()
	if e, ok := cc.m[c]; ok {
		if cc.head != e {
			cc.unlink(e)
			cc.pushFront(e)
		}
		raw := e.raw
		cc.mu.Unlock()
		return raw
	}
	if call, ok := cc.inflight[c]; ok {
		cc.mu.Unlock()
		<-call.done
		return call.raw
	}
	call := &chunkCall{done: make(chan struct{})}
	cc.inflight[c] = call
	cc.mu.Unlock()

	src := ix.Chunks[c]
	var dst []byte
	if dl, err := s2c.DecodedLen(src); err == nil && dl > 0 {
		dst = make([]byte, dl)
	}
	raw, err := s2c.Decode(dst, src)
	if err != nil {
		cc.mu.Lock()
		delete(cc.inflight, c)
		close(call.done)
		cc.mu.Unlock()
		panic(fmt.Sprintf("index: corrupt keyframe chunk %d: %v", c, err))
	}

	cc.mu.Lock()
	call.raw = raw
	delete(cc.inflight, c)
	close(call.done)
	if e, ok := cc.m[c]; ok {
		cc.mu.Unlock()
		return e.raw
	}
	e := &chunkEntry{chunk: c, raw: raw}
	cc.m[c] = e
	cc.pushFront(e)
	cc.used += len(raw)
	for cc.used > cc.budget && len(cc.m) > 1 && cc.tail != nil {
		old := cc.tail
		cc.unlink(old)
		cc.used -= len(old.raw)
		delete(cc.m, old.chunk)
	}
	cc.mu.Unlock()
	return raw
}

type Keyframe struct {
	Tick       uint32
	ServerTick uint32
	Ents   []uint32
	Tables *tables.Snapshot
}

type Segment struct {
	Start, End int64
	Tick       uint32
}

type Stats struct {
	Records     int
	Messages    int
	Keyframes   int
	UniqueBlobs int
	BlobBytes   int64
	ChunkBytes  int64
	DeltaBytes  int64
	ParticleMsg int
	SpawnGroupLoads int
	Elapsed         time.Duration
}

type SpawnGroupMsg struct {
	Tick uint32
	Kind int32
	Data []byte
}

type Index struct {
	Path      string
	Signon    *Signon
	Stride    uint32
	Keyframes []*Keyframe
	Blocks    [][]byte
	Segments  []Segment
	FirstTick      uint32
	LastTick       uint32
	Particles      *particles.Index
	FireBullets    []particles.BulletEvent
	SpawnGroupMsgs []SpawnGroupMsg
	// TickOffsets[t] is the file offset of the first record with tick >= t.
	TickOffsets []int64
	Tail  []demofile.Record
	Masks *Masks
	Blobs    []Blob
	Chunks   [][]byte
	Stats    Stats
	baseline *SharedBaselines
	chunks   *chunkCache
	file     *os.File
	inMemory bool
}

func (ix *Index) Close() error {
	if ix.file != nil {
		return ix.file.Close()
	}
	return nil
}

type baselineKey struct {
	classID int32
	hash    uint64
	length  int
}

type sharedBaseline struct {
	raw    []byte
	fields *entity.Fields
	flat   entity.Flat
}

type SharedBaselines struct {
	mu    sync.RWMutex
	cache map[baselineKey][]sharedBaseline
}

func fnv64a(b []byte) uint64 {
	var h uint64 = 14695981039346656037
	for _, c := range b {
		h ^= uint64(c)
		h *= 1099511628211
	}
	return h
}

func (sb *SharedBaselines) get(classID int32, raw []byte) (*entity.Fields, entity.Flat, bool) {
	key := baselineKey{classID: classID, hash: fnv64a(raw), length: len(raw)}
	sb.mu.RLock()
	list := sb.cache[key]
	for i := range list {
		if bytes.Equal(list[i].raw, raw) {
			f, fl := list[i].fields, list[i].flat
			sb.mu.RUnlock()
			return f, fl, true
		}
	}
	sb.mu.RUnlock()
	return nil, nil, false
}

func (sb *SharedBaselines) put(classID int32, raw []byte, f *entity.Fields, fl entity.Flat) (*entity.Fields, entity.Flat) {
	key := baselineKey{classID: classID, hash: fnv64a(raw), length: len(raw)}
	sb.mu.Lock()
	defer sb.mu.Unlock()
	list := sb.cache[key]
	for i := range list {
		if bytes.Equal(list[i].raw, raw) {
			return list[i].fields, list[i].flat
		}
	}
	sb.cache[key] = append(list, sharedBaseline{raw: raw, fields: f, flat: fl})
	return f, fl
}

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
		baseline: &SharedBaselines{cache: map[baselineKey][]sharedBaseline{}},
		chunks:   newChunkCache(opt.ChunkCache), inMemory: opt.DeltasInMemory}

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
	order := make([]int, len(segs))
	for i := range order {
		order[i] = i
	}
	sort.Slice(order, func(a, b int) bool {
		sa, sb := segs[order[a]], segs[order[b]]
		return sa.End-sa.Start > sb.End-sb.Start
	})
	jobs := make(chan int, len(order))
	for _, i := range order {
		jobs <- i
	}
	close(jobs)
	nWorkers := min(opt.Workers, len(segs))
	var wg sync.WaitGroup
	for w := 0; w < nWorkers; w++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			ws := &segWorker{
				pl:    NewPlayer(ix.Signon),
				dirty: make([]bool, entity.MaxEntities),
				prev:  make([]uint32, entity.MaxEntities),
			}
			ws.pl.Baselines.Shared = ix.baseline
			for i := range jobs {
				next := uint32(1<<32 - 1)
				if i+1 < len(segs) {
					next = segs[i+1].Tick
				}
				results[i], errs[i] = ix.indexSegment(ws, segs[i], next, seeds[i])
			}
		}()
	}
	wg.Wait()
	for i, err := range errs {
		if err != nil {
			return nil, fmt.Errorf("segment %d: %w", i, err)
		}
	}
	totalBlobs, totalChunks := 0, 0
	var totalChunkBytes int64
	for _, res := range results {
		totalBlobs += len(res.blobs)
		totalChunks += len(res.chunkLens)
		totalChunkBytes += res.chunkBytes
	}
	ix.Blobs = make([]Blob, 0, totalBlobs)
	ix.Chunks = make([][]byte, 0, totalChunks)
	chunkArena := make([]byte, 0, totalChunkBytes)
	pb := particles.NewBuilder()
	for _, res := range results {
		blobBase, chunkBase := uint32(len(ix.Blobs)), uint32(len(ix.Chunks))
		for _, b := range res.blobs {
			b.Chunk += chunkBase
			ix.Blobs = append(ix.Blobs, b)
		}
		segBase := len(chunkArena)
		chunkArena = append(chunkArena, res.chunkArena...)
		pos := segBase
		for _, clen := range res.chunkLens {
			end := pos + int(clen)
			ix.Chunks = append(ix.Chunks, chunkArena[pos:end:end])
			pos = end
		}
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
			if err := pb.Add(pm.tick, res.partArena[pm.off:pm.off+pm.length], false); err != nil {
				return nil, err
			}
		}
		ix.FireBullets = append(ix.FireBullets, res.bullets...)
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
	slices.SortStableFunc(ix.FireBullets, func(a, b particles.BulletEvent) int {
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
	r := demofile.NewSectionReaderSize(f, off, 4096)
	defer r.Close()
	return r.Next()
}

type particleMsg struct {
	tick   uint32
	off    uint32
	length uint32
}

type indexedKeyframe struct {
	slot int
	kf   *Keyframe
}

type segResult struct {
	keyframes       []indexedKeyframe
	blobs           []Blob
	chunkArena      []byte
	chunkLens       []uint32
	blocks          map[int][]byte
	particles       []particleMsg
	partArena       []byte
	bullets         []particles.BulletEvent
	spawnGroups     []SpawnGroupMsg
	spawnGroupLoads int
	messages        int
	uniqueBlobs     int
	blobBytes       int64
	chunkBytes      int64
}

func OpenSegment(path string, seg Segment) (*demofile.Reader, *os.File, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, nil, err
	}
	return demofile.NewSectionReader(io.NewSectionReader(f, seg.Start, seg.End-seg.Start), seg.Start), f, nil
}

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

type BlockTick struct {
	Tick uint32
	Msgs []demofile.Message
}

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
			defer r.Close()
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

type segWorker struct {
	pl     *Player
	dirty  []bool
	prev   []uint32
	packer entity.Packer
	arena  []byte
	zbuf   []byte
	rawBuf []byte
	decBuf []byte
}

func (ix *Index) indexSegment(ws *segWorker, seg Segment, next uint32, seed *tables.Snapshot) (*segResult, error) {
	r, f, err := OpenSegment(ix.Path, seg)
	if err != nil {
		return nil, err
	}
	defer r.Close()
	defer f.Close()
	res := &segResult{blocks: map[int][]byte{}}
	pl := ws.pl
	pl.State.Reset()
	pl.ServerTick = 0
	pl.Tick = 0
	pl.Tables = tables.Restore(seed)
	pl.Baselines.Tables = pl.Tables
	pl.Baselines.ResetView()
	dirty := ws.dirty
	clear(dirty)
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
	const none = ^uint32(0)
	prev := ws.prev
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
		chunkID := uint32(len(res.chunkLens))
		ws.arena = ws.arena[:0]
		for i, e := range pl.State.Ents {
			if e == nil {
				prev[i] = none
				continue
			}
			id := prev[i]
			if id == none || dirty[i] || res.blobs[id].Class != e.Class.ID || res.blobs[id].Serial != e.Serial || res.blobs[id].Active != e.Active {
				off := len(ws.arena)
				ws.arena = ws.packer.Pack(ws.arena, e.Fields)
				id = uint32(len(res.blobs))
				res.blobs = append(res.blobs, Blob{Index: int32(i), Class: e.Class.ID, Serial: e.Serial, Extra: e.Extra,
					Active: e.Active, Chunk: chunkID, Off: uint32(off), N: uint32(len(ws.arena) - off)})
				res.uniqueBlobs++
				res.blobBytes += int64(len(ws.arena) - off)
				prev[i] = id
			}
			dirty[i] = false
			kf.Ents = append(kf.Ents, id)
		}
		if n := s2c.MaxEncodedLen(len(ws.arena)); cap(ws.zbuf) < n {
			ws.zbuf = make([]byte, n)
		}
		z := s2c.EncodeSnappy(ws.zbuf[:cap(ws.zbuf)], ws.arena)
		res.chunkArena = append(res.chunkArena, z...)
		res.chunkLens = append(res.chunkLens, uint32(len(z)))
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
	pl.WantMessage = func(kind int32) bool {
		res.messages++
		switch kind {
		case MsgCreateStringTable, MsgUpdateStringTable, MsgPacketEntities,
			MsgSpawnGroupLoad, MsgSpawnGroupManifestUpdate, MsgSpawnGroupSetCreation,
			MsgParticleManager, MsgFireBullets:
			return true
		}
		return false
	}
	pl.OnMessage = func(rec *demofile.Record, m demofile.Message, full bool) error {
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
			off := uint32(len(res.partArena))
			res.partArena = append(res.partArena, m.Data...)
			res.particles = append(res.particles, particleMsg{tick: rec.Tick, off: off, length: uint32(len(m.Data))})
		case MsgFireBullets:
			if ev, err := particles.DecodeFireBullets(rec.Tick, m.Data); err == nil {
				res.bullets = append(res.bullets, ev)
			}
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
	var rec demofile.Record
	for {
		err := r.NextReuse(&rec, &ws.rawBuf, &ws.decBuf)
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

type Target struct {
	Tick       uint32
	ServerTick uint32
	State      *entity.State
	Tables     *tables.Tables
	Template   *protocol.CSVCMsg_PacketEntities
}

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

func (ix *Index) OpenReaderAt(start, end int64) (*demofile.Reader, io.Closer, error) {
	if ix.file != nil {
		return demofile.NewSectionReaderSize(io.NewSectionReader(ix.file, start, end-start), start, end-start), nil, nil
	}
	f, err := os.Open(ix.Path)
	if err != nil {
		return nil, nil, err
	}
	return demofile.NewSectionReaderSize(io.NewSectionReader(f, start, end-start), start, end-start), f, nil
}

func (ix *Index) replayFile(tg *Target, dec *entity.Decoder, from, to uint32) error {
	if int64(from) >= int64(len(ix.TickOffsets)) {
		return nil
	}
	start := ix.TickOffsets[int64(from)]
	end := ix.Segments[len(ix.Segments)-1].End
	if next := int64(to) + 1; next < int64(len(ix.TickOffsets)) {
		end = ix.TickOffsets[next]
	}
	r, c, err := ix.OpenReaderAt(start, end)
	if err != nil {
		return err
	}
	defer r.Close()
	if c != nil {
		defer c.Close()
	}
	var rec demofile.Record
	var rawBuf, decBuf, msgScratch []byte
	want := func(kind int32) bool {
		return kind == MsgPacketEntities || kind == MsgUpdateStringTable || kind == MsgCreateStringTable
	}
	for {
		err := r.NextReuse(&rec, &rawBuf, &decBuf)
		if err == io.EOF {
			return nil
		}
		if err != nil {
			return err
		}
		if rec.Tick > to || rec.Kind != demofile.Packet {
			continue
		}
		data, err := demofile.PacketData(rec.Payload)
		if err != nil {
			return err
		}
		err = demofile.ForEachMessage(data, want, &msgScratch, func(kind int32, payload []byte) error {
			var tmpl **protocol.CSVCMsg_PacketEntities
			if rec.Tick == to && tg.Template == nil {
				tmpl = &tg.Template
			}
			if err := applyMessageTemplate(tg.State, tg.Tables, dec, demofile.Message{Kind: kind, Data: payload}, &tg.ServerTick, tmpl); err != nil {
				return fmt.Errorf("tick %d: %w", rec.Tick, err)
			}
			return nil
		})
		if err != nil {
			return err
		}
	}
}

func (ix *Index) SchemaOf() *s2.Schema { return ix.Signon.Schema }
