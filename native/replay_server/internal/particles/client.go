package particles

import "slices"

// Client mirrors the particles a client holds and maps replay particle indices to the indices
// the client knows them by. Client indices are handed out from a monotonic counter and never
// reused, so a re-emitted particle cannot collide with one still fading out.
type Client struct {
	next uint32
	// byReplay maps a replay index to its live client index.
	byReplay map[uint32]uint32
	// live is the set of client indices the server still controls.
	live map[uint32]uint32
}

// NewClient returns a mirror whose fresh indices start at first.
func NewClient(first uint32) *Client {
	return &Client{next: first, byReplay: map[uint32]uint32{}, live: map[uint32]uint32{}}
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

// Alloc gives a replay particle a fresh client index.
func (c *Client) Alloc(replay uint32) uint32 {
	ci := c.next
	c.next++
	if old, ok := c.byReplay[replay]; ok {
		delete(c.live, old)
	}
	c.byReplay[replay] = ci
	c.live[ci] = replay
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
	}
}

// Live returns the number of client particles the server still controls.
func (c *Client) Live() int { return len(c.live) }

// Next returns the next client index Alloc will hand out.
func (c *Client) Next() uint32 { return c.next }

// Translate rewrites a streamed replay particle message for the client. Creates get a fresh
// client index; messages for particles the client does not hold are dropped (nil).
func (c *Client) Translate(msg []byte) ([]byte, error) {
	typ, idx := TypeIndex(msg)
	switch typ {
	case Create:
		return WithIndex(msg, c.Alloc(idx))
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
	p := &Plan{}
	live := make([]uint32, 0, len(c.live))
	for ci := range c.live {
		live = append(live, ci)
	}
	slices.Sort(live)
	for _, ci := range live {
		p.Teardown = append(p.Teardown, DestroyMsg(ci, true), ReleaseMsg(ci))
	}
	clear(c.live)
	clear(c.byReplay)
	active := ix.Active(t)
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
		p.Controlled = append(p.Controlled, msgs...)
		p.Count++
	}
	return p, nil
}

// recreate emits a particle's create and the latest state of each control point and flag at
// or before t, under a fresh client index.
func (c *Client) recreate(r *Rec, t uint32) ([][]byte, error) {
	ci := c.Alloc(r.Index)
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
	out := &Client{next: c.next, byReplay: make(map[uint32]uint32, len(c.byReplay)), live: make(map[uint32]uint32, len(c.live))}
	for k, v := range c.byReplay {
		out.byReplay[k] = v
	}
	for k, v := range c.live {
		out.live[k] = v
	}
	return out
}
