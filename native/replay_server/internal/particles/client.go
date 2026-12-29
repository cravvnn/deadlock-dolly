package particles

import (
	"maps"
	"slices"

	"github.com/paralin/s2replay/protocol"
)

type Client struct {
	next         uint32
	byReplay     map[uint32]uint32
	live         map[uint32]uint32
	hash         map[uint32]uint64
	fading       map[uint32]uint64
	fadingOrder  []uint32
	liveShared   bool
	fadingShared bool
}

func (c *Client) cowLive() {
	if !c.liveShared {
		return
	}
	c.byReplay = maps.Clone(c.byReplay)
	c.live = maps.Clone(c.live)
	c.hash = maps.Clone(c.hash)
	c.liveShared = false
}

func (c *Client) cowFading() {
	if !c.fadingShared {
		return
	}
	c.fading = maps.Clone(c.fading)
	c.fadingOrder = slices.Clone(c.fadingOrder)
	c.fadingShared = false
}

// Snapshot returns a copy-on-write handle sharing maps until either side mutates.
func (c *Client) Snapshot() *Client {
	c.liveShared = true
	c.fadingShared = true
	return &Client{
		next:         c.next,
		byReplay:     c.byReplay,
		live:         c.live,
		hash:         c.hash,
		fading:       c.fading,
		fadingOrder:  c.fadingOrder,
		liveShared:   true,
		fadingShared: true,
	}
}

const maxFading = 2048

const maxControlledSkip float32 = 5.0

func NewClient(first uint32) *Client {
	return &Client{next: first, byReplay: map[uint32]uint32{}, live: map[uint32]uint32{},
		hash: map[uint32]uint64{}, fading: map[uint32]uint64{}}
}

func (c *Client) Adopt(replay uint32) {
	c.cowLive()
	c.byReplay[replay] = replay
	c.live[replay] = replay
	if replay >= c.next {
		c.next = replay + 1
	}
}

func (c *Client) AdoptHash(replay uint32, hash uint64) {
	c.Adopt(replay)
	c.hash[replay] = hash
}

func (c *Client) Alloc(replay uint32) uint32 { return c.AllocHash(replay, 0) }

func (c *Client) AllocHash(replay uint32, hash uint64) uint32 {
	c.cowLive()
	ci := c.next
	c.next++
	if old, ok := c.byReplay[replay]; ok {
		delete(c.live, old)
		delete(c.hash, old)
	}
	c.byReplay[replay] = ci
	c.live[ci] = replay
	c.hash[ci] = hash
	return ci
}

func (c *Client) Lookup(replay uint32) (uint32, bool) {
	ci, ok := c.byReplay[replay]
	return ci, ok
}

func (c *Client) Released(replay uint32) {
	if ci, ok := c.byReplay[replay]; ok {
		c.cowLive()
		delete(c.live, ci)
		delete(c.byReplay, replay)
		if h, ok := c.hash[ci]; ok {
			delete(c.hash, ci)
			c.fade(ci, h)
		}
	}
}

func (c *Client) fade(ci uint32, hash uint64) {
	c.cowFading()
	if _, exists := c.fading[ci]; !exists {
		c.fadingOrder = append(c.fadingOrder, ci)
	}
	c.fading[ci] = hash
	if len(c.fading) <= maxFading {
		return
	}
	for len(c.fading) > maxFading && len(c.fadingOrder) > 0 {
		oldest := c.fadingOrder[0]
		c.fadingOrder = c.fadingOrder[1:]
		delete(c.fading, oldest)
	}
}

func (c *Client) Purge(f Filter) [][]byte {
	var ids []uint32
	for ci, h := range c.fading {
		if f.Suppressed(h) {
			ids = append(ids, ci)
		}
	}
	if len(ids) == 0 {
		return nil
	}
	c.cowFading()
	slices.Sort(ids)
	out := make([][]byte, 0, len(ids))
	for _, ci := range ids {
		delete(c.fading, ci)
		out = append(out, DestroyMsg(ci, true))
	}
	if len(c.fading) == 0 {
		c.fadingOrder = nil
	}
	return out
}

func (c *Client) Live() int { return len(c.live) }

func (c *Client) Next() uint32 { return c.next }

func (c *Client) Translate(msg []byte) ([]byte, error) {
	return c.TranslateFiltered(msg, Filter{})
}

func CreateHash(msg []byte) (uint64, error) {
	m := &protocol.CUserMsg_ParticleManager{}
	if err := m.UnmarshalVT(msg); err != nil {
		return 0, err
	}
	return m.GetCreateParticle().GetParticleNameIndex(), nil
}

func (c *Client) TranslateFiltered(msg []byte, f Filter) ([]byte, error) {
	typ, idx := TypeIndex(msg)
	switch typ {
	case Create:
		h, err := CreateHash(msg)
		if err != nil {
			return nil, err
		}
		if f.Suppressed(h) {
			if old, ok := c.byReplay[idx]; ok {
				c.cowLive()
				delete(c.live, old)
				delete(c.hash, old)
				delete(c.byReplay, idx)
			}
			return nil, nil
		}
		return WithIndex(msg, c.AllocHash(idx, h))
	case DestroyInvolve, DestroyNamed, FreezeInvolving:
		return msg, nil
	}
	ci, ok := c.Lookup(idx)
	if !ok {
		return nil, nil
	}
	if typ == Release {
		c.Released(idx)
	}
	return WithIndex(msg, ci)
}

type Plan struct {
	Teardown [][]byte
	Controlled [][]byte
	FireAndForget [][]byte
	Count int
}

func (p *Plan) Messages() [][]byte {
	out := make([][]byte, 0, len(p.Teardown)+len(p.Controlled)+len(p.FireAndForget))
	out = append(out, p.Teardown...)
	out = append(out, p.Controlled...)
	return append(out, p.FireAndForget...)
}

func (c *Client) PlanSeek(ix *Index, t uint32, tickRate float32) (*Plan, error) {
	return c.PlanSeekFiltered(ix, t, tickRate, Filter{})
}

func (c *Client) PlanSeekFiltered(ix *Index, t uint32, tickRate float32, f Filter) (*Plan, error) {
	p := &Plan{}
	live := make([]uint32, 0, len(c.live))
	for ci := range c.live {
		live = append(live, ci)
	}
	slices.Sort(live)
	for _, ci := range live {
		p.Teardown = append(p.Teardown, DestroyMsg(ci, true), ReleaseMsg(ci))
	}
	if len(c.fading) > 0 {
		fading := make([]uint32, 0, len(c.fading))
		for ci := range c.fading {
			fading = append(fading, ci)
		}
		slices.Sort(fading)
		for _, ci := range fading {
			p.Teardown = append(p.Teardown, DestroyMsg(ci, true))
		}
	}
	if c.liveShared {
		c.live = make(map[uint32]uint32)
		c.byReplay = make(map[uint32]uint32)
		c.hash = make(map[uint32]uint64)
		c.liveShared = false
	} else {
		clear(c.live)
		clear(c.byReplay)
		clear(c.hash)
	}
	if c.fadingShared {
		c.fading = make(map[uint32]uint64)
		c.fadingOrder = nil
		c.fadingShared = false
	} else {
		clear(c.fading)
		c.fadingOrder = c.fadingOrder[:0]
	}
	var active []*Rec
	for _, r := range ix.Active(t) {
		if !f.Suppressed(r.NameHash) {
			active = append(active, r)
		}
	}
	for i := len(active) - 1; i >= 0; i-- {
		r := active[i]
		if r.Controlled(t) {
			continue
		}
		msgs, err := c.recreate(ix, r, t)
		if err != nil {
			return nil, err
		}
		ci, _ := c.Lookup(r.Index)
		msgs = append(msgs, SkipMsg(ci, float32(t-r.Create)/tickRate), ReleaseMsg(ci))
		c.Released(r.Index)
		p.FireAndForget = append(p.FireAndForget, msgs...)
		p.Count++
	}
	for _, r := range active {
		if !r.Controlled(t) {
			continue
		}
		msgs, err := c.recreate(ix, r, t)
		if err != nil {
			return nil, err
		}
		if !r.Signon && t > r.Create && tickRate > 0 {
			ci, _ := c.Lookup(r.Index)
			age := min(float32(t-r.Create)/tickRate, maxControlledSkip)
			msgs = append(msgs, SkipMsg(ci, age))
		}
		p.Controlled = append(p.Controlled, msgs...)
		p.Count++
	}
	return p, nil
}

func (c *Client) recreate(ix *Index, r *Rec, t uint32) ([][]byte, error) {
	ci := c.AllocHash(r.Index, r.NameHash)
	create, err := WithIndex(ix.msgBytes(r.createOff, r.createLen), ci)
	if err != nil {
		return nil, err
	}
	out := [][]byte{create}
	events := ix.recEvents(r)
	latest := map[uint64]int{}
	for i, e := range events {
		if e.Tick > t {
			break
		}
		if !cumulative[e.Type] {
			latest[e.Key] = i
		}
	}
	for i, e := range events {
		if e.Tick > t {
			break
		}
		if !cumulative[e.Type] && latest[e.Key] != i {
			continue
		}
		m, err := WithIndex(ix.msgBytes(e.MsgOff, e.MsgLen), ci)
		if err != nil {
			return nil, err
		}
		out = append(out, m)
	}
	return out, nil
}

func (c *Client) Clone() *Client {
	return &Client{next: c.next, byReplay: maps.Clone(c.byReplay), live: maps.Clone(c.live),
		hash: maps.Clone(c.hash), fading: maps.Clone(c.fading), fadingOrder: slices.Clone(c.fadingOrder)}
}
