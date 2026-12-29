package index

import (
	"fmt"
	"strconv"
	"sync"
	"sync/atomic"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/tables"
)

const (
	MsgTick                     = int32(protocol.NET_Messages_net_Tick)
	MsgSpawnGroupLoad           = int32(protocol.NET_Messages_net_SpawnGroup_Load)
	MsgSpawnGroupManifestUpdate = int32(protocol.NET_Messages_net_SpawnGroup_ManifestUpdate)
	MsgSpawnGroupSetCreation    = int32(protocol.NET_Messages_net_SpawnGroup_SetCreationTick)
	MsgSpawnGroupUnload         = int32(protocol.NET_Messages_net_SpawnGroup_Unload)
	MsgServerInfo               = int32(protocol.SVC_Messages_svc_ServerInfo)
	MsgClassInfo                = int32(protocol.SVC_Messages_svc_ClassInfo)
	MsgCreateStringTable        = int32(protocol.SVC_Messages_svc_CreateStringTable)
	MsgUpdateStringTable        = int32(protocol.SVC_Messages_svc_UpdateStringTable)
	MsgPacketEntities           = int32(protocol.SVC_Messages_svc_PacketEntities)
	MsgUserCmds                 = int32(protocol.SVC_Messages_svc_UserCmds)
	MsgParticleManager          = int32(protocol.EBaseUserMessages_UM_ParticleManager)
	MsgFireBullets              = int32(protocol.ECitadelGameEvents_GE_FireBullets)
)

type Baselines struct {
	Schema *s2.Schema
	Tables *tables.Tables
	Shared *SharedBaselines
	view   atomic.Pointer[baselineView]
	mu     sync.Mutex
	dec    entity.Decoder
}

type baseline struct {
	entry  *tables.Entry
	fields *entity.Fields
	flat   entity.Flat
}

type baselineView struct {
	ibIdx   int
	tbl     *tables.Table
	ver     uint64
	entries []*tables.Entry
	slots   []atomic.Pointer[baseline]
}

var emptyBaseline baseline

func (b *Baselines) ResetView() { b.view.Store(nil) }

func (b *Baselines) lookup(classID int32) (baseline, error) {
	if classID < 0 || b.Tables == nil {
		return baseline{}, nil
	}
	if v := b.view.Load(); v != nil && v.ibIdx < len(b.Tables.List) && b.Tables.List[v.ibIdx] == v.tbl && b.Tables.Version[v.ibIdx] == v.ver {
		if int(classID) < len(v.slots) {
			if bl := v.slots[classID].Load(); bl != nil {
				return *bl, nil
			}
		}
	}
	return b.lookupSlow(classID)
}

func (b *Baselines) lookupSlow(classID int32) (baseline, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	t := b.Tables.ByName("instancebaseline")
	if t == nil {
		return baseline{}, nil
	}
	ibIdx := int(t.ID)
	ver := b.Tables.Version[ibIdx]
	v := b.view.Load()
	if v == nil || v.ibIdx != ibIdx || v.tbl != t || v.ver != ver {
		n := int(b.Schema.MaxClasses) + 1
		if n < len(b.Schema.Classes)+1 {
			n = len(b.Schema.Classes) + 1
		}
		if int(classID)+1 > n {
			n = int(classID) + 1
		}
		entries := make([]*tables.Entry, n)
		for _, e := range t.Entries {
			if e == nil {
				continue
			}
			cid, err := strconv.Atoi(e.Key)
			if err != nil || cid < 0 {
				continue
			}
			if cid >= len(entries) {
				grown := make([]*tables.Entry, cid+1)
				copy(grown, entries)
				entries = grown
			}
			entries[cid] = e
		}
		nv := &baselineView{
			ibIdx:   ibIdx,
			tbl:     t,
			ver:     ver,
			entries: entries,
			slots:   make([]atomic.Pointer[baseline], len(entries)),
		}
		if v != nil {
			limit := min(len(v.slots), len(nv.slots))
			for cid := 0; cid < limit; cid++ {
				if old := v.slots[cid].Load(); old != nil && old.entry == nv.entries[cid] {
					nv.slots[cid].Store(old)
				}
			}
		}
		b.view.Store(nv)
		v = nv
	}
	if int(classID) >= len(v.entries) {
		return baseline{}, nil
	}
	if bl := v.slots[classID].Load(); bl != nil {
		return *bl, nil
	}
	e := v.entries[classID]
	if e == nil {
		v.slots[classID].Store(&emptyBaseline)
		return baseline{}, nil
	}
	class := b.Schema.Classes[classID]
	if class == nil {
		return baseline{}, entity.ErrUnknownClass
	}
	var f *entity.Fields
	var fl entity.Flat
	var hit bool
	if b.Shared != nil {
		f, fl, hit = b.Shared.get(classID, e.Value)
	}
	if !hit {
		var err error
		if f, err = entity.DecodeFieldsWith(&b.dec, class, e.Value); err != nil {
			return baseline{}, fmt.Errorf("baseline of %s: %w", class.Name, err)
		}
		fl = make(entity.Flat, 0, f.Count())
		f.Walk(func(p s2.Path, val s2.Value) { fl = append(fl, entity.KV{Path: p, Value: val}) })
		if b.Shared != nil {
			f, fl = b.Shared.put(classID, e.Value, f, fl)
		}
	}
	res := &baseline{entry: e, fields: f, flat: fl}
	v.slots[classID].Store(res)
	return *res, nil
}

func (b *Baselines) Baseline(classID int32) (*entity.Fields, error) {
	c, err := b.lookup(classID)
	return c.fields, err
}

func (b *Baselines) BaselineFlat(classID int32) (entity.Flat, error) {
	c, err := b.lookup(classID)
	return c.flat, err
}

type Signon struct {
	Schema *s2.Schema
	Tables *tables.Snapshot
	Records []demofile.Record
	Header  *protocol.CDemoFileHeader
	// End is the file offset of the first playback record.
	End int64
	ServerInfo *protocol.CSVCMsg_ServerInfo
}

func ReadSignon(r *demofile.Reader) (*Signon, error) {
	sg := &Signon{Schema: s2.NewSchema()}
	ts := tables.New()
	var msgs []demofile.Message
	for {
		rec, err := r.Next()
		if err != nil {
			return nil, err
		}
		sg.Records = append(sg.Records, rec)
		switch rec.Kind {
		case demofile.FileHeader:
			h := &protocol.CDemoFileHeader{}
			if err := h.UnmarshalVT(rec.Payload); err != nil {
				return nil, err
			}
			sg.Header = h
		case demofile.SendTables:
			m := &protocol.CDemoSendTables{}
			if err := m.UnmarshalVT(rec.Payload); err != nil {
				return nil, err
			}
			if err := sg.Schema.ApplySendTables(m.GetData()); err != nil {
				return nil, err
			}
		case demofile.ClassInfo:
			m := &protocol.CDemoClassInfo{}
			if err := m.UnmarshalVT(rec.Payload); err != nil {
				return nil, err
			}
			sg.Schema.ApplyClassInfo(m)
		case demofile.StringTables:
			m := &protocol.CDemoStringTables{}
			if err := m.UnmarshalVT(rec.Payload); err != nil {
				return nil, err
			}
			ts.ApplyDemo(m)
		case demofile.SignonPacket, demofile.Packet:
			m := &protocol.CDemoPacket{}
			if err := m.UnmarshalVT(rec.Payload); err != nil {
				return nil, err
			}
			if msgs, err = demofile.Messages(m.GetData(), msgs); err != nil {
				return nil, err
			}
			for _, msg := range msgs {
				switch msg.Kind {
				case MsgServerInfo:
					si := &protocol.CSVCMsg_ServerInfo{}
					if err := si.UnmarshalVT(msg.Data); err != nil {
						return nil, err
					}
					sg.ServerInfo = si
					sg.Schema.ApplyServerInfo(si)
				case MsgCreateStringTable:
					ct := &protocol.CSVCMsg_CreateStringTable{}
					if err := ct.UnmarshalVT(msg.Data); err != nil {
						return nil, err
					}
					if _, err := ts.ApplyCreate(ct); err != nil {
						return nil, err
					}
				case MsgUpdateStringTable:
					ut := &protocol.CSVCMsg_UpdateStringTable{}
					if err := ut.UnmarshalVT(msg.Data); err != nil {
						return nil, err
					}
					if _, _, err := ts.ApplyUpdate(ut); err != nil {
						return nil, err
					}
				}
			}
		case demofile.SyncTick:
			sg.End = r.Offset()
			sg.Tables = ts.Snapshot()
			return sg, nil
		}
	}
}
