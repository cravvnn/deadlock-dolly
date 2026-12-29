package index

import (
	"fmt"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/tables"
)

type Entities struct {
	Msg *protocol.CSVCMsg_PacketEntities
	Ops []entity.Op
	Full bool
	InFullPacket bool
}

type Player struct {
	Schema      *s2.Schema
	Tables      *tables.Tables
	State       *entity.State
	Baselines   *Baselines
	Dec         entity.Decoder
	msgScratch  []byte
	pe          protocol.CSVCMsg_PacketEntities
	Tick        uint32
	ServerTick  uint32
	WantMessage func(kind int32) bool
	OnEntities  func(rec *demofile.Record, e *Entities) error
	OnMessage   func(rec *demofile.Record, m demofile.Message, full bool) error
	OnTables    func(rec *demofile.Record, msg *protocol.CDemoStringTables) error
	Touched     func(int32)
}

func NewPlayer(sg *Signon) *Player {
	ts := tables.Restore(sg.Tables)
	b := &Baselines{Schema: sg.Schema, Tables: ts}
	return &Player{Schema: sg.Schema, Tables: ts, Baselines: b, State: entity.NewState(sg.Schema, b)}
}

func (p *Player) Apply(rec *demofile.Record) error {
	if rec.Tick != demofile.SignonTick {
		p.Tick = rec.Tick
	}
	switch rec.Kind {
	case demofile.Packet, demofile.SignonPacket:
		data, err := demofile.PacketData(rec.Payload)
		if err != nil {
			return err
		}
		return p.packet(rec, data, false)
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

func isCorePlayerMsg(kind int32) bool {
	return kind == MsgPacketEntities || kind == MsgUpdateStringTable || kind == MsgCreateStringTable
}

func (p *Player) packet(rec *demofile.Record, data []byte, full bool) error {
	var want func(int32) bool
	switch {
	case p.WantMessage != nil:
		want = p.WantMessage
	case p.OnMessage == nil:
		want = isCorePlayerMsg
	}
	return demofile.ForEachMessage(data, want, &p.msgScratch, func(kind int32, payload []byte) error {
		if p.OnMessage != nil {
			if err := p.OnMessage(rec, demofile.Message{Kind: kind, Data: payload}, full); err != nil {
				return err
			}
		}
		switch kind {
		case MsgCreateStringTable:
			ct := &protocol.CSVCMsg_CreateStringTable{}
			if err := ct.UnmarshalVT(payload); err != nil {
				return err
			}
			if _, err := p.Tables.ApplyCreate(ct); err != nil {
				return err
			}
		case MsgUpdateStringTable:
			ut := &protocol.CSVCMsg_UpdateStringTable{}
			if err := ut.UnmarshalVT(payload); err != nil {
				return err
			}
			if _, _, err := p.Tables.ApplyUpdate(ut); err != nil {
				return err
			}
		case MsgPacketEntities:
			var pe *protocol.CSVCMsg_PacketEntities
			if p.OnEntities == nil {
				p.pe.Reset()
				pe = &p.pe
			} else {
				pe = &protocol.CSVCMsg_PacketEntities{}
			}
			if err := pe.UnmarshalVT(payload); err != nil {
				return err
			}
			if err := p.entities(rec, pe, full); err != nil {
				return fmt.Errorf("tick %d: %w", rec.Tick, err)
			}
		}
		return nil
	})
}

func (p *Player) entities(rec *demofile.Record, pe *protocol.CSVCMsg_PacketEntities, inFull bool) error {
	data := pe.GetEntityData()
	if len(data) == 0 {
		data = pe.GetSerializedEntities()
	}
	isFull := !pe.GetLegacyIsDelta()
	st := p.State
	if isFull {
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
		return p.State.ApplyFullFrameWith(&p.Dec, ops, p.Touched)
	}
	return p.State.ApplyWith(&p.Dec, ops, p.Touched)
}

func ApplyMessage(st *entity.State, ts *tables.Tables, dec *entity.Decoder, m demofile.Message, serverTick *uint32) error {
	return applyMessageTemplate(st, ts, dec, m, serverTick, nil)
}

func applyMessageTemplate(st *entity.State, ts *tables.Tables, dec *entity.Decoder, m demofile.Message, serverTick *uint32, tmpl **protocol.CSVCMsg_PacketEntities) error {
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
		if tmpl != nil && *tmpl == nil {
			*tmpl = &protocol.CSVCMsg_PacketEntities{
				MaxEntries:                    pe.MaxEntries,
				ActiveSpawngroupHandle:        pe.ActiveSpawngroupHandle,
				MaxSpawngroupCreationsequence: pe.MaxSpawngroupCreationsequence,
				LastCmdNumberExecuted:         pe.LastCmdNumberExecuted,
				CqStarvedCommandTicks:         pe.CqStarvedCommandTicks,
				CqDiscardedCommandTicks:       pe.CqDiscardedCommandTicks,
			}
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
			return st.ApplyFullFrameWith(dec, ops, nil)
		}
		return st.ApplyWith(dec, ops, nil)
	}
	return nil
}
