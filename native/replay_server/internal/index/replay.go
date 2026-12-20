// Package index builds the seekable model of a replay: a shared signon prefix, then one
// worker per DEM_FullPacket segment producing keyframes, deltas, string-table snapshots and
// the particle interval table.
package index

import (
	"fmt"
	"strconv"
	"sync"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/tables"
)

// Packet message kinds the replay server reads.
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
)

// Baselines decodes instance baselines from the instancebaseline table, caching each class's
// tree by the entry it came from.
type Baselines struct {
	Schema *s2.Schema
	Tables *tables.Tables
	// Shared, when set, caches decoded baselines across states.
	Shared *SharedBaselines
	mu     sync.Mutex
	cache  map[int32]baseline
	keys   map[string]int
	keysOf *tables.Table
}

type baseline struct {
	entry  *tables.Entry
	fields *entity.Fields
}

// Baseline implements entity.Baselines.
func (b *Baselines) Baseline(classID int32) (*entity.Fields, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	t := b.Tables.ByName("instancebaseline")
	if t == nil {
		return nil, nil
	}
	if b.keysOf != t || len(b.keys) != len(t.Entries) {
		b.keys = make(map[string]int, len(t.Entries))
		for i, e := range t.Entries {
			if e != nil {
				b.keys[e.Key] = i
			}
		}
		b.keysOf = t
	}
	i, ok := b.keys[strconv.Itoa(int(classID))]
	if !ok {
		return nil, nil
	}
	e := t.Entries[i]
	if c, ok := b.cache[classID]; ok && c.entry == e {
		return c.fields, nil
	}
	class := b.Schema.Classes[classID]
	if class == nil {
		return nil, entity.ErrUnknownClass
	}
	var f *entity.Fields
	if b.Shared != nil {
		b.Shared.mu.Lock()
		f = b.Shared.cache[e]
		b.Shared.mu.Unlock()
	}
	if f == nil {
		var err error
		if f, err = entity.DecodeFields(b.Schema, class, e.Value); err != nil {
			return nil, fmt.Errorf("baseline of %s: %w", class.Name, err)
		}
		if b.Shared != nil {
			b.Shared.mu.Lock()
			b.Shared.cache[e] = f
			b.Shared.mu.Unlock()
		}
	}
	if b.cache == nil {
		b.cache = map[int32]baseline{}
	}
	b.cache[classID] = baseline{entry: e, fields: f}
	return f, nil
}

// Signon is the replay's parsed prefix: everything before the first playback record.
type Signon struct {
	Schema *s2.Schema
	// Tables holds the string tables as signon leaves them.
	Tables *tables.Snapshot
	// Records are the raw signon records, verbatim, including the file header.
	Records []demofile.Record
	Header  *protocol.CDemoFileHeader
	// End is the file offset of the first playback record.
	End int64
	// ServerInfo is the signon svc_ServerInfo.
	ServerInfo *protocol.CSVCMsg_ServerInfo
}

// ReadSignon reads records up to and including DEM_SyncTick.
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
