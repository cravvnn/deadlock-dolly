// Package tables tracks every network string table, takes cheap copy-on-write snapshots and
// encodes the svc_UpdateStringTable records that move a client from one snapshot to another.
package tables

import (
	"errors"

	"github.com/klauspost/compress/snappy"
	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/bitio"
)

const (
	keyHistory     = 32
	maxIndex       = 1<<20 - 1
	maxKeyBytes    = 1 << 10
	maxValueBytes  = 1<<17 - 1
	maxDecoded     = 1 << 20
	maxTableData   = 1 << 24
	flagCompressed = 0x1
)

var (
	ErrUnknownTable = errors.New("tables: unknown string table")
	ErrBadData      = errors.New("tables: malformed string table data")
)

// Entry is one immutable table entry.
type Entry struct {
	Key   string
	Value []byte
	// HasValue distinguishes an empty value from no value.
	HasValue bool
}

// Table is one string table. A table taken into a snapshot is shared and is copied before
// its next change.
type Table struct {
	ID              int32
	Name            string
	Flags           int32
	UserDataFixed   bool
	UserDataBits    int32
	VarintBitCounts bool
	Entries         []*Entry
	Clientside      []*Entry
	shared          bool
}

func (t *Table) clone() *Table {
	c := *t
	c.Entries = append([]*Entry(nil), t.Entries...)
	c.Clientside = append([]*Entry(nil), t.Clientside...)
	c.shared = false
	return &c
}

// Tables is the set of tables, by id (creation order) and name.
type Tables struct {
	List   []*Table
	byName map[string]int
	// Version increments on every change to a table, by table id.
	Version []uint64
}

// New returns an empty set.
func New() *Tables { return &Tables{byName: map[string]int{}} }

// ByName returns a table.
func (ts *Tables) ByName(name string) *Table {
	if i, ok := ts.byName[name]; ok {
		return ts.List[i]
	}
	return nil
}

// mutable returns table i, copying it first if a snapshot shares it.
func (ts *Tables) mutable(i int) *Table {
	t := ts.List[i]
	if t.shared {
		t = t.clone()
		ts.List[i] = t
	}
	ts.Version[i]++
	return t
}

func (ts *Tables) getOrCreate(name string) int {
	if i, ok := ts.byName[name]; ok {
		return i
	}
	i := len(ts.List)
	ts.List = append(ts.List, &Table{ID: int32(i), Name: name})
	ts.Version = append(ts.Version, 1)
	ts.byName[name] = i
	return i
}

// Snapshot is an immutable view of every table.
type Snapshot struct {
	Tables []*Table
}

// Snapshot shares the current tables; later changes copy.
func (ts *Tables) Snapshot() *Snapshot {
	s := &Snapshot{Tables: make([]*Table, len(ts.List))}
	for i, t := range ts.List {
		t.shared = true
		s.Tables[i] = t
	}
	return s
}

// Restore makes a set from a snapshot.
func Restore(s *Snapshot) *Tables {
	ts := &Tables{byName: map[string]int{}}
	for i, t := range s.Tables {
		ts.List = append(ts.List, t)
		ts.Version = append(ts.Version, 1)
		ts.byName[t.Name] = i
	}
	return ts
}

// ByName returns a snapshot table.
func (s *Snapshot) ByName(name string) *Table {
	for _, t := range s.Tables {
		if t.Name == name {
			return t
		}
	}
	return nil
}

// ApplyCreate applies svc_CreateStringTable.
func (ts *Tables) ApplyCreate(msg *protocol.CSVCMsg_CreateStringTable) (int, error) {
	i := ts.getOrCreate(msg.GetName())
	t := ts.mutable(i)
	t.Flags = msg.GetFlags()
	t.UserDataFixed = msg.GetUserDataFixedSize()
	t.UserDataBits = msg.GetUserDataSizeBits()
	t.VarintBitCounts = msg.GetUsingVarintBitcounts()
	buf := msg.GetStringData()
	if msg.GetDataCompressed() {
		n, err := snappy.DecodedLen(buf)
		if err != nil || n > maxTableData {
			return i, ErrBadData
		}
		if buf, err = snappy.Decode(nil, buf); err != nil {
			return i, err
		}
	}
	items, err := t.Parse(buf, int(msg.GetNumEntries()))
	if err != nil {
		return i, err
	}
	t.merge(items)
	return i, nil
}

// ApplyUpdate applies svc_UpdateStringTable and returns the changed items.
func (ts *Tables) ApplyUpdate(msg *protocol.CSVCMsg_UpdateStringTable) (int, []Item, error) {
	i := int(msg.GetTableId())
	if i < 0 || i >= len(ts.List) {
		return i, nil, ErrUnknownTable
	}
	items, err := ts.List[i].Parse(msg.GetStringData(), int(msg.GetNumChangedEntries()))
	if err != nil {
		return i, nil, err
	}
	ts.mutable(i).merge(items)
	return i, items, nil
}

// ApplyDemo applies a CDemoStringTables snapshot, as signon and DEM_FullPacket carry.
func (ts *Tables) ApplyDemo(msg *protocol.CDemoStringTables) {
	for _, in := range msg.GetTables() {
		i := ts.getOrCreate(in.GetTableName())
		t := ts.mutable(i)
		if in.TableFlags != nil {
			t.Flags = in.GetTableFlags()
		}
		for j, it := range in.GetItems() {
			for len(t.Entries) <= j {
				t.Entries = append(t.Entries, nil)
			}
			if it.Str == nil && it.Data == nil {
				t.Entries[j] = nil // a gap: see Demo
				continue
			}
			t.Entries[j] = &Entry{Key: it.GetStr(), Value: it.GetData(), HasValue: it.Data != nil}
		}
		t.Clientside = t.Clientside[:0]
		for _, it := range in.GetItemsClientside() {
			t.Clientside = append(t.Clientside, &Entry{Key: it.GetStr(), Value: it.GetData(), HasValue: it.Data != nil})
		}
	}
}

// Demo returns the snapshot as a CDemoStringTables message. A client sent entries out of
// order holds gaps; they become items without key or data, which ApplyDemo restores as gaps.
func (s *Snapshot) Demo() *protocol.CDemoStringTables {
	out := &protocol.CDemoStringTables{}
	for _, t := range s.Tables {
		pt := &protocol.CDemoStringTablesTableT{TableName: ptr(t.Name), TableFlags: ptr(t.Flags)}
		for _, e := range t.Entries {
			pt.Items = append(pt.Items, demoItem(e))
		}
		for _, e := range t.Clientside {
			pt.ItemsClientside = append(pt.ItemsClientside, demoItem(e))
		}
		out.Tables = append(out.Tables, pt)
	}
	return out
}

func demoItem(e *Entry) *protocol.CDemoStringTablesItemsT {
	it := &protocol.CDemoStringTablesItemsT{}
	if e == nil {
		return it
	}
	it.Str = ptr(e.Key)
	if e.HasValue {
		it.Data = e.Value
		if it.Data == nil {
			it.Data = []byte{}
		}
	}
	return it
}

func ptr[T any](v T) *T { return &v }

// Item is one decoded table record.
type Item struct {
	Index    int32
	Key      string
	HasKey   bool
	Value    []byte
	HasValue bool
}

func (t *Table) merge(items []Item) {
	for _, it := range items {
		for int(it.Index) >= len(t.Entries) {
			t.Entries = append(t.Entries, nil)
		}
		old := t.Entries[it.Index]
		e := &Entry{}
		if old != nil {
			*e = *old
		}
		if it.HasKey {
			e.Key = it.Key
		}
		if it.HasValue {
			e.Value, e.HasValue = it.Value, true
		}
		t.Entries[it.Index] = e
	}
}

// Parse decodes n string-table records with t's settings.
func (t *Table) Parse(buf []byte, n int) ([]Item, error) {
	if n < 0 || n > maxIndex+1 || n > len(buf)*8 {
		return nil, ErrBadData
	}
	r := bitio.NewReader(buf)
	items := make([]Item, 0, n)
	keys := make([]string, 0, keyHistory)
	index := int32(-1)
	for ; n > 0; n-- {
		incr, err := r.ReadBool()
		if err != nil {
			return nil, err
		}
		if incr {
			index++
		} else {
			v, err := r.ReadUvarint32()
			if err != nil {
				return nil, err
			}
			if v >= maxIndex {
				return nil, ErrBadData
			}
			index += int32(v) + 2
		}
		if index > maxIndex {
			return nil, ErrBadData
		}
		it := Item{Index: index}
		if it.HasKey, err = r.ReadBool(); err != nil {
			return nil, err
		}
		if it.HasKey {
			useHistory, err := r.ReadBool()
			if err != nil {
				return nil, err
			}
			key := ""
			if useHistory {
				pos, err := r.ReadBits(5)
				if err != nil {
					return nil, err
				}
				size, err := r.ReadBits(5)
				if err != nil {
					return nil, err
				}
				if int(pos) < len(keys) {
					prev := keys[pos]
					if int(size) < len(prev) {
						key = prev[:size]
					} else {
						key = prev
					}
				}
			}
			suffix, err := r.ReadStringMax(maxKeyBytes - len(key))
			if err != nil {
				return nil, err
			}
			key += suffix
			if len(keys) >= keyHistory {
				copy(keys, keys[1:])
				keys = keys[:len(keys)-1]
			}
			keys = append(keys, key)
			it.Key = key
		}
		if it.HasValue, err = r.ReadBool(); err != nil {
			return nil, err
		}
		if it.HasValue {
			bits := int(t.UserDataBits)
			compressed := false
			if !t.UserDataFixed {
				if t.Flags&flagCompressed != 0 {
					if compressed, err = r.ReadBool(); err != nil {
						return nil, err
					}
				}
				var size uint32
				if t.VarintBitCounts {
					size, err = r.ReadUBitVar()
				} else {
					size, err = r.ReadBits(17)
				}
				if err != nil {
					return nil, err
				}
				bits = int(size) * 8
			}
			if bits > maxValueBytes*8 {
				return nil, ErrBadData
			}
			v, err := r.ReadBitsAsBytes(bits)
			if err != nil {
				return nil, err
			}
			if compressed {
				dl, err := snappy.DecodedLen(v)
				if err != nil || dl > maxDecoded {
					return nil, ErrBadData
				}
				if v, err = snappy.Decode(nil, v); err != nil {
					return nil, err
				}
			}
			it.Value = v
		}
		items = append(items, it)
	}
	return items, nil
}

// Encode writes items, which must be in increasing index order, with t's settings. Keys are
// written in full and values uncompressed.
func (t *Table) Encode(items []Item) []byte {
	var w bitio.Writer
	index := int32(-1)
	for _, it := range items {
		if it.Index == index+1 {
			w.WriteBool(true)
		} else {
			w.WriteBool(false)
			w.WriteUvarint32(uint32(it.Index - index - 2))
		}
		index = it.Index
		w.WriteBool(it.HasKey)
		if it.HasKey {
			w.WriteBool(false)
			w.WriteString(it.Key)
		}
		w.WriteBool(it.HasValue)
		if !it.HasValue {
			continue
		}
		if t.UserDataFixed {
			w.WriteBitString(it.Value, int(t.UserDataBits))
			continue
		}
		if t.Flags&flagCompressed != 0 {
			w.WriteBool(false)
		}
		if t.VarintBitCounts {
			w.WriteUBitVar(uint32(len(it.Value)))
		} else {
			w.WriteBits(uint32(len(it.Value)), 17)
		}
		w.WriteBytes(it.Value)
	}
	return append([]byte(nil), w.Bytes()...)
}

// Update is one svc_UpdateStringTable to send.
type Update struct {
	TableID int32
	Items   []Item
}

// Message returns the update as a protobuf message for table t.
func (u Update) Message(t *Table) *protocol.CSVCMsg_UpdateStringTable {
	return &protocol.CSVCMsg_UpdateStringTable{
		TableId:           ptr(u.TableID),
		NumChangedEntries: ptr(int32(len(u.Items))),
		StringData:        t.Encode(u.Items),
	}
}

// Diff lists the updates that turn a client holding from into to. Tables from does not know
// are skipped: they need a create, which only signon carries. Every entry of a table resend
// selects is written, changed or not.
func Diff(from, to *Snapshot, resend func(*Table) bool) []Update {
	var out []Update
	for i, t := range to.Tables {
		if i >= len(from.Tables) || from.Tables[i].Name != t.Name {
			continue
		}
		f := from.Tables[i]
		all := resend != nil && resend(t)
		if f == t && !all {
			continue
		}
		var items []Item
		for j, e := range t.Entries {
			if e == nil {
				continue
			}
			var old *Entry
			if j < len(f.Entries) {
				old = f.Entries[j]
			}
			same := old == e || old != nil && old.Key == e.Key && old.HasValue == e.HasValue && string(old.Value) == string(e.Value)
			if same && !all {
				continue
			}
			it := Item{Index: int32(j), Value: e.Value, HasValue: e.HasValue}
			if old == nil || old.Key != e.Key {
				it.Key, it.HasKey = e.Key, true
			}
			if !it.HasValue && old != nil && old.HasValue {
				it.Value, it.HasValue = []byte{}, true
			}
			items = append(items, it)
		}
		if len(items) > 0 {
			out = append(out, Update{TableID: int32(i), Items: items})
		}
	}
	return out
}
