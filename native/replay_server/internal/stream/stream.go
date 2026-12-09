// Package stream carries the packets the engine sends a client during live playback. Phase 1
// writes packets to micro-demo files only; this package holds the types a live transport
// will share with it.
package stream

// Packet is one tick of output: the CDemoPacket data payload (bit-packed messages) and the
// ticks it is stamped with.
type Packet struct {
	// Tick is the output tick, counted from the start of the stream.
	Tick uint32
	// ServerTick is the server tick written to net_Tick and PacketEntities.
	ServerTick uint32
	// Full marks a packet that carries a non-delta entity frame.
	Full bool
	Data []byte
}

// Sink receives packets in tick order.
type Sink interface {
	Send(p Packet) error
}
