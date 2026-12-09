package index

import (
	"fmt"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/tables"
)

// Entities is one decoded svc_PacketEntities.
type Entities struct {
	Msg *protocol.CSVCMsg_PacketEntities
	Ops []entity.Op
	// Full marks a non-delta frame.
	Full bool
	// InFullPacket marks the frame of a DEM_FullPacket record.
	InFullPacket bool
}

// Player applies playback records to entity and string-table state.
type Player struct {
	Schema    *s2.Schema
	Tables    *tables.Tables
	State     *entity.State
	Baselines *Baselines
	Dec       entity.Decoder
	msgs      []demofile.Message
	// Tick is the record tick of the last applied record.
	Tick uint32
	// ServerTick is the server_tick of the last applied PacketEntities.
	ServerTick uint32
	// OnEntities runs after a PacketEntities is decoded and before it is applied.
	OnEntities func(rec *demofile.Record, e *Entities) error
	// OnMessage runs for every packet message, before it is applied.
	OnMessage func(rec *demofile.Record, m demofile.Message, full bool) error
	// OnTables runs after a DEM_FullPacket string-table snapshot is applied.
	OnTables func(rec *demofile.Record, msg *protocol.CDemoStringTables) error
	// Touched receives each entity index a PacketEntities changes.
	Touched func(int32)
}

// NewPlayer returns a player starting from the signon state.
func NewPlayer(sg *Signon) *Player {
	ts := tables.Restore(sg.Tables)
	b := &Baselines{Schema: sg.Schema, Tables: ts}
	return &Player{Schema: sg.Schema, Tables: ts, Baselines: b, State: entity.NewState(sg.Schema, b)}
}

// Apply applies one record.
func (p *Player) Apply(rec *demofile.Record) error {
	if rec.Tick != demofile.SignonTick {
		p.Tick = rec.Tick
	}
	switch rec.Kind {
	case demofile.Packet, demofile.SignonPacket:
		m := &protocol.CDemoPacket{}
		if err := m.UnmarshalVT(rec.Payload); err != nil {
			return err
		}
		return p.packet(rec, m.GetData(), false)
	case demofile.FullPacket:
		m := &protocol.CDemoFullPacket{}
		if err := m.UnmarshalVT(rec.Payload); err != nil {
			return err
		}
		if st := m.GetStringTable(); st != nil {
			p.Tables.ApplyDemo(st)
			if p.OnTables != nil {
				if err := p.OnTables(rec, st); err != nil {
					return err
				}
			}
		}
		if pk := m.GetPacket(); pk != nil {
			return p.packet(rec, pk.GetData(), true)
		}
	}
	return nil
}

func (p *Player) packet(rec *demofile.Record, data []byte, full bool) error {
	msgs, err := demofile.Messages(data, p.msgs[:0])
	if err != nil {
		return err
	}
	p.msgs = msgs
	for _, m := range msgs {
		if p.OnMessage != nil {
			if err := p.OnMessage(rec, m, full); err != nil {
				return err
			}
		}
		switch m.Kind {
		case MsgCreateStringTable:
			ct := &protocol.CSVCMsg_CreateStringTable{}
			if err := ct.UnmarshalVT(m.Data); err != nil {
				return err
			}
			if _, err := p.Tables.ApplyCreate(ct); err != nil {
				return err
			}
		case MsgUpdateStringTable:
			ut := &protocol.CSVCMsg_UpdateStringTable{}
			if err := ut.UnmarshalVT(m.Data); err != nil {
				return err
			}
			if _, _, err := p.Tables.ApplyUpdate(ut); err != nil {
				return err
			}
		case MsgPacketEntities:
			pe := &protocol.CSVCMsg_PacketEntities{}
			if err := pe.UnmarshalVT(m.Data); err != nil {
				return err
			}
			if err := p.entities(rec, pe, full); err != nil {
				return fmt.Errorf("tick %d: %w", rec.Tick, err)
			}
		}
	}
	return nil
}

func (p *Player) entities(rec *demofile.Record, pe *protocol.CSVCMsg_PacketEntities, inFull bool) error {
	data := pe.GetEntityData()
	if len(data) == 0 {
		data = pe.GetSerializedEntities()
	}
	isFull := !pe.GetLegacyIsDelta()
	st := p.State
	if isFull {
		// A full frame decodes against an empty entity list.
		st = entity.NewState(p.Schema, p.Baselines)
	}
	ops, err := p.Dec.Parse(st, data, int(pe.GetUpdatedEntries()))
	if err != nil {
		return err
	}
	e := &Entities{Msg: pe, Ops: ops, Full: isFull, InFullPacket: inFull}
	if p.OnEntities != nil {
		if err := p.OnEntities(rec, e); err != nil {
			return err
		}
	}
	p.ServerTick = pe.GetServerTick()
	if isFull {
		return p.State.ApplyFullFrame(ops, p.Touched)
	}
	return p.State.Apply(ops, p.Touched)
}

// ApplyMessage applies one stored entity or string-table message to a restored state.
func ApplyMessage(st *entity.State, ts *tables.Tables, dec *entity.Decoder, m demofile.Message, serverTick *uint32) error {
	switch m.Kind {
	case MsgCreateStringTable:
		ct := &protocol.CSVCMsg_CreateStringTable{}
		if err := ct.UnmarshalVT(m.Data); err != nil {
			return err
		}
		_, err := ts.ApplyCreate(ct)
		return err
	case MsgUpdateStringTable:
		ut := &protocol.CSVCMsg_UpdateStringTable{}
		if err := ut.UnmarshalVT(m.Data); err != nil {
			return err
		}
		_, _, err := ts.ApplyUpdate(ut)
		return err
	case MsgPacketEntities:
		pe := &protocol.CSVCMsg_PacketEntities{}
		if err := pe.UnmarshalVT(m.Data); err != nil {
			return err
		}
		data := pe.GetEntityData()
		if len(data) == 0 {
			data = pe.GetSerializedEntities()
		}
		full := !pe.GetLegacyIsDelta()
		src := st
		if full {
			src = entity.NewState(st.Schema, st.Baselines)
		}
		ops, err := dec.Parse(src, data, int(pe.GetUpdatedEntries()))
		if err != nil {
			return err
		}
		if serverTick != nil {
			*serverTick = pe.GetServerTick()
		}
		if full {
			return st.ApplyFullFrame(ops, nil)
		}
		return st.Apply(ops, nil)
	}
	return nil
}
