package particles

import (
	"maps"
	"slices"

	"github.com/paralin/s2replay/protocol"
)

// Client mirrors the particles a client holds and maps replay particle indices to the indices
// the client knows them by. Client indices are handed out from a monotonic counter and never
// reused, so a re-emitted particle cannot collide with one still fading out.
type Client struct {
	next uint32
	// byReplay maps a replay index to its live client index.
	byReplay map[uint32]uint32
	// live is the set of client indices the server still controls.
	live map[uint32]uint32
	// hash is the system of each client index the server controls; fading holds the
	// system of released ones that may still show, so a filter change can destroy them.
	hash   map[uint32]uint64
	fading map[uint32]uint64
}

// maxFading bounds the released particles a client mirror remembers.
const maxFading = 2048

// maxControlledSkip caps SKIP_TO_TIME on re-created server-controlled particles so a seek
// advances past frame-0 spawn bursts and halos without simulating minutes of a persistent
// system in one frame.
const maxControlledSkip float32 = 5.0

// NewClient returns a mirror whose fresh indices start at first.
func NewClient(first uint32) *Client {
	return &Client{next: first, byReplay: map[uint32]uint32{}, live: map[uint32]uint32{},
		hash: map[uint32]uint64{}, fading: map[uint32]uint64{}}
}

// Adopt maps a replay index to the same client index, for particles the client got verbatim
// (signon particles).
func (c *Client) Adopt(replay uint32) {
	c.byReplay[replay] = replay
	c.live[replay] = replay
	if replay >= c.next {
		c.next = replay + 1
	}
}

// AdoptHash is Adopt for a particle of system hash.
func (c *Client) AdoptHash(replay uint32, hash uint64) {
	c.Adopt(replay)
	c.hash[replay] = hash
}

// Alloc gives a replay particle a fresh client index.
func (c *Client) Alloc(replay uint32) uint32 { return c.AllocHash(replay, 0) }

// AllocHash is Alloc for a particle of system hash.
func (c *Client) AllocHash(replay uint32, hash uint64) uint32 {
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

// Lookup returns a replay particle's client index.
func (c *Client) Lookup(replay uint32) (uint32, bool) {
	ci, ok := c.byReplay[replay]
	return ci, ok
}

// Released drops a replay particle: the server gives up its index.
func (c *Client) Released(replay uint32) {
	if ci, ok := c.byReplay[replay]; ok {
		delete(c.live, ci)
		delete(c.byReplay, replay)
		if h, ok := c.hash[ci]; ok {
			delete(c.hash, ci)
			c.fade(ci, h)
		}
	}
}

// fade remembers a released particle, forgetting the oldest past maxFading.
func (c *Client) fade(ci uint32, hash uint64) {
	c.fading[ci] = hash
	if len(c.fading) <= maxFading {
		return
	}
	oldest := ci
	for k := range c.fading {
		oldest = min(oldest, k)
	}
	delete(c.fading, oldest)
}

// Purge destroys at once every released particle of a suppressed system that may still
// show; the server no longer controls them, so a seek's teardown leaves them alone.
func (c *Client) Purge(f Filter) [][]byte {
	var ids []uint32
	for ci, h := range c.fading {
		if f.Suppressed(h) {
			ids = append(ids, ci)
		}
	}
	slices.Sort(ids)
	out := make([][]byte, 0, len(ids))
	for _, ci := range ids {
		delete(c.fading, ci)
		out = append(out, DestroyMsg(ci, true))
	}
	return out
}

// Live returns the number of client particles the server still controls.
func (c *Client) Live() int { return len(c.live) }

// Next returns the next client index Alloc will hand out.
func (c *Client) Next() uint32 { return c.next }

// Translate rewrites a streamed replay particle message for the client. Creates get a fresh
// client index; messages for particles the client does not hold are dropped (nil).
func (c *Client) Translate(msg []byte) ([]byte, error) {
	return c.TranslateFiltered(msg, Filter{})
}

// CreateHash reads the system of a CREATE message.
func CreateHash(msg []byte) (uint64, error) {
	m := &protocol.CUserMsg_ParticleManager{}
	if err := m.UnmarshalVT(msg); err != nil {
		return 0, err
	}
	return m.GetCreateParticle().GetParticleNameIndex(), nil
}

// TranslateFiltered is Translate under a filter: a create of a suppressed system is
// dropped and gets no client index, so every later message for it is dropped too.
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
				// The replay reused an index the client still holds: that one ended.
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

// Plan is the particle part of a seek.
type Plan struct {
	// Teardown destroys and releases every particle the client holds.
	Teardown [][]byte
	// Controlled re-creates particles the server still controls at the target.
	Controlled [][]byte
	// FireAndForget re-creates released particles that are still showing, newest first, each
	// skipped ahead to its age.
	FireAndForget [][]byte
	// Count is the number of particles re-created.
	Count int
}

// Messages returns every message of the plan in emission order.
func (p *Plan) Messages() [][]byte {
	out := make([][]byte, 0, len(p.Teardown)+len(p.Controlled)+len(p.FireAndForget))
	out = append(out, p.Teardown...)
	out = append(out, p.Controlled...)
	return append(out, p.FireAndForget...)
}

// PlanSeek tears down the client's particles and re-creates those showing at tick t. tickRate
// converts ages to seconds.
func (c *Client) PlanSeek(ix *Index, t uint32, tickRate float32) (*Plan, error) {
	return c.PlanSeekFiltered(ix, t, tickRate, Filter{})
}

// PlanSeekFiltered is PlanSeek under a filter: suppressed systems are not re-created.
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
	clear(c.live)
	clear(c.byReplay)
	clear(c.hash)
	clear(c.fading)
	var active []*Rec
	for _, r := range ix.Active(t) {
		if !f.Suppressed(r.NameHash) {
			active = append(active, r)
		}
	}
	// Newest fire-and-forget first, so a frame-budgeted stream drops the oldest.
	for i := len(active) - 1; i >= 0; i-- {
		r := active[i]
		if r.Controlled(t) {
			continue
		}
		msgs, err := c.recreate(r, t)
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
		msgs, err := c.recreate(r, t)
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

// recreate emits a particle's create and the latest state of each control point and flag at
// or before t, under a fresh client index.
func (c *Client) recreate(r *Rec, t uint32) ([][]byte, error) {
	ci := c.AllocHash(r.Index, r.NameHash)
	create, err := WithIndex(r.CreateMsg, ci)
	if err != nil {
		return nil, err
	}
	out := [][]byte{create}
	latest := map[uint64]int{}
	for i, e := range r.Events {
		if e.Tick > t {
			break
		}
		if !cumulative[e.Type] {
			latest[e.Key] = i
		}
	}
	for i, e := range r.Events {
		if e.Tick > t {
			break
		}
		if !cumulative[e.Type] && latest[e.Key] != i {
			continue
		}
		m, err := WithIndex(e.Msg, ci)
		if err != nil {
			return nil, err
		}
		out = append(out, m)
	}
	return out, nil
}

// Clone returns an independent copy.
func (c *Client) Clone() *Client {
	return &Client{next: c.next, byReplay: maps.Clone(c.byReplay), live: maps.Clone(c.live),
		hash: maps.Clone(c.hash), fading: maps.Clone(c.fading)}
}
