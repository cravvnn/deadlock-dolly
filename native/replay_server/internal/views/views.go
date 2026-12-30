// Package views extracts compact per-player POV view streams (eye angles,
// velocity, crouch/ground state, and weapon-fire / ability-cast ticks) from
// Deadlock .dem replays in parallel across DEM_FullPacket segments.
package views

import (
	"bufio"
	"bytes"
	"cmp"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"math"
	"os"
	"path/filepath"
	"runtime"
	"slices"
	"sort"
	"strconv"
	"sync"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/bitio"
	"dolly/replay_server/internal/demofile"
	"dolly/replay_server/internal/entity"
	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/particles"
	"dolly/replay_server/internal/s2"
	"dolly/replay_server/internal/tables"
)

const (
	// FileMagic identifies the DLYVWS01 binary view stream format.
	FileMagic = "DLYVWS01"
	// FileABI is the binary layout version for DLYVWS01.
	FileABI uint32 = 1

	// StateAlive indicates m_lifeState == 0 on the pawn.
	StateAlive uint32 = 1 << 0
	// StateCrouched indicates the pawn is ducked/crouched.
	StateCrouched uint32 = 1 << 1
	// StateOnGround indicates the pawn is grounded (FL_ONGROUND or valid m_hGroundEntity).
	StateOnGround uint32 = 1 << 2
	// StateFired indicates a weapon fire event occurred on this tick.
	StateFired uint32 = 1 << 3
	// StateAbilityCast indicates an ability cast event occurred on this tick.
	StateAbilityCast uint32 = 1 << 4
	// StateCameraValid indicates valid eye/camera angles were observed.
	StateCameraValid uint32 = 1 << 5

	// EventWeaponFire marks a GE_FireBullets weapon shot tick.
	EventWeaponFire uint32 = 1
	// EventAbilityCast marks an ability cast or channel start tick.
	EventAbilityCast uint32 = 2

	defaultMaxCoord     float32 = 16384
	defaultTickRate     float32 = 64.0
	entityIndexMask     uint64  = 0x3FFF
	maxControllerSlot   int32   = 64
	invalidHandle24     uint64  = 0xFFFFFF
	invalidHandle32     uint64  = 0xFFFFFFFF
	flagOnGround        uint32  = 1 << 0
	flagDucking         uint32  = 1 << 1
	msgImportantAbility         = int32(protocol.CitadelUserMessageIds_k_EUserMsg_ImportantAbilityUsed)
	msgAbilityNotify            = int32(protocol.CitadelUserMessageIds_k_EUserMsg_AbilityNotify)
)

// Sample is one per-tick POV state record for a single player slot.
type Sample struct {
	Tick        int32
	Pitch       float32
	Yaw         float32
	Roll        float32
	VX          float32
	VY          float32
	VZ          float32
	GroundSpeed float32
	StateFlags  uint32
}

// Event is one timestamped weapon-fire or ability-cast tick for a player slot.
type Event struct {
	Tick int32
	Kind uint32
}

// Track holds all chronologically sorted POV samples and combat events for one slot.
type Track struct {
	Slot      uint32
	PawnIndex uint32
	FirstTick uint32
	LastTick  uint32
	Samples   []Sample
	Events    []Event
}

// Stream is the extracted set of player view tracks from one demo file.
type Stream struct {
	TickRate  float32
	FirstTick uint32
	LastTick  uint32
	Tracks    []Track
}

// Options configures demo view extraction.
type Options struct {
	// Slot restricts output to one controller slot (1..64) or pawn entity index when > 0.
	Slot uint32
	// Workers caps parallel segment workers; <= 0 uses GOMAXPROCS.
	Workers int
}

type boundField struct {
	path s2.Path
	dec  *s2.Decoder
	ok   bool
}

type pawnBinding struct {
	class       *s2.Class
	classID     int32
	controller  boundField
	lifeState   boundField
	flags       boundField
	groundEnt   boundField
	ducked      boundField
	toggleDuck  boundField
	clientCam   boundField
	eyeAngles   boundField
	vel         [3]boundField
	deltaVel    [3]boundField
	cell        [3]boundField
	vec         [3]boundField
	channelling boundField
	castDelay   boundField
	tracked     map[s2.Path]uint8
}

const (
	tfController uint8 = iota + 1
	tfLifeState
	tfFlags
	tfGroundEnt
	tfDucked
	tfToggleDuck
	tfClientCam
	tfEyeAngles
	tfVelX
	tfVelY
	tfVelZ
	tfDeltaVelX
	tfDeltaVelY
	tfDeltaVelZ
	tfCellX
	tfCellY
	tfCellZ
	tfVecX
	tfVecY
	tfVecZ
	tfChannelling
	tfCastDelay
)

type pawnState struct {
	slot            uint32
	lifeState       uint32
	flags           uint32
	groundHandle    uint64
	ducked          bool
	toggleDuck      bool
	hasClientCam    bool
	clientCam       [3]float32
	hasEyeAngles    bool
	eyeAngles       [3]float32
	hasVelMask      uint8
	vel             [3]float32
	hasDeltaVelMask uint8
	deltaVel        [3]float32
	hasOriginMask   uint8
	cell            [3]float32
	vec             [3]float32
	prevPosValid    bool
	prevPosTick     uint32
	prevPos         [3]float32
	channelHandle   uint64
	castDelayHandle uint64
}

type segEnt struct {
	classID int32
	active  bool
	isPawn  bool
	state   pawnState
}

type rawEvent struct {
	tick     int32
	entIndex int32
	kind     uint32
}

type segOut struct {
	samples     map[uint32][]Sample
	events      map[uint32][]Event
	pawnBySlot  map[uint32]uint32
	firstTick   uint32
	lastTick    uint32
	haveTick    bool
}

var bodyOriginBases = []string{
	"CBodyComponent.m_skeletonInstance.m_vecOrigin",
	"m_CBodyComponent.m_skeletonInstance.m_vecOrigin",
	"CBodyComponent",
	"m_CBodyComponent",
}

func resolveField(c *s2.Class, names ...string) boundField {
	if c == nil || c.Serializer == nil {
		return boundField{}
	}
	for _, name := range names {
		p, ok := c.PathOf(name)
		if !ok {
			continue
		}
		leaf, ok := c.Serializer.Resolve(p)
		if ok && leaf.Dec != nil {
			return boundField{path: p, dec: leaf.Dec, ok: true}
		}
	}
	return boundField{}
}

func bindPawn(c *s2.Class) *pawnBinding {
	if c == nil || c.Serializer == nil {
		return nil
	}
	b := &pawnBinding{
		class:       c,
		classID:     c.ID,
		controller:  resolveField(c, "m_hController"),
		lifeState:   resolveField(c, "m_lifeState"),
		flags:       resolveField(c, "m_fFlags"),
		groundEnt:   resolveField(c, "m_hGroundEntity"),
		ducked:      resolveField(c, "m_pMovementServices.m_bDucked", "m_bDucked"),
		toggleDuck:  resolveField(c, "m_pMovementServices.m_bToggleDuckActive"),
		clientCam:   resolveField(c, "m_angClientCamera"),
		eyeAngles:   resolveField(c, "m_angEyeAngles"),
		channelling: resolveField(c, "m_CCitadelAbilityComponent.m_hChannellingAbility"),
		castDelay:   resolveField(c, "m_CCitadelAbilityComponent.m_hCastDelayingAbility"),
		tracked:     make(map[s2.Path]uint8, 24),
	}
	axes := [3]string{"X", "Y", "Z"}
	cellAxes := [3]string{"cellX", "cellY", "cellZ"}
	for i := 0; i < 3; i++ {
		b.vel[i] = resolveField(c, "m_vecVelocity.m_vec"+axes[i], "m_vecAbsVelocity.m_vec"+axes[i])
		b.deltaVel[i] = resolveField(c, "m_pMovementServices.m_vPositionDeltaVelocity.m_vec"+axes[i])
		cNames := make([]string, 0, len(bodyOriginBases))
		vNames := make([]string, 0, len(bodyOriginBases))
		for _, base := range bodyOriginBases {
			cNames = append(cNames, base+".m_"+cellAxes[i])
			vNames = append(vNames, base+".m_vec"+axes[i])
		}
		b.cell[i] = resolveField(c, cNames...)
		b.vec[i] = resolveField(c, vNames...)
	}
	reg := func(f boundField, id uint8) {
		if f.ok {
			b.tracked[f.path] = id
		}
	}
	reg(b.controller, tfController)
	reg(b.lifeState, tfLifeState)
	reg(b.flags, tfFlags)
	reg(b.groundEnt, tfGroundEnt)
	reg(b.ducked, tfDucked)
	reg(b.toggleDuck, tfToggleDuck)
	reg(b.clientCam, tfClientCam)
	reg(b.eyeAngles, tfEyeAngles)
	reg(b.vel[0], tfVelX)
	reg(b.vel[1], tfVelY)
	reg(b.vel[2], tfVelZ)
	reg(b.deltaVel[0], tfDeltaVelX)
	reg(b.deltaVel[1], tfDeltaVelY)
	reg(b.deltaVel[2], tfDeltaVelZ)
	reg(b.cell[0], tfCellX)
	reg(b.cell[1], tfCellY)
	reg(b.cell[2], tfCellZ)
	reg(b.vec[0], tfVecX)
	reg(b.vec[1], tfVecY)
	reg(b.vec[2], tfVecZ)
	reg(b.channelling, tfChannelling)
	reg(b.castDelay, tfCastDelay)
	return b
}

func wrap180(deg float32) float32 {
	if math.IsNaN(float64(deg)) || math.IsInf(float64(deg), 0) {
		return 0
	}
	v := float64(deg)
	v -= 360.0 * math.Floor((v+180.0)/360.0)
	return float32(v)
}

func decodeFloat32(dec *s2.Decoder, v s2.Value) (float32, bool) {
	if dec == nil || !v.IsSet() {
		return 0, false
	}
	switch dec.Kind {
	case s2.DFloat32:
		return v.Float32(), true
	case s2.DQuantized:
		raw, err := dec.Q.ReadRaw(v.Reader())
		if err != nil {
			return 0, false
		}
		return dec.Q.Float(raw), true
	case s2.DCoord:
		c, err := v.Reader().ReadCoordRaw()
		if err != nil {
			return 0, false
		}
		return c.Float(), true
	case s2.DUvarint32, s2.DSimTime, s2.DAbilitySlot, s2.DUvarint64:
		x, ok := v.Uvarint()
		return float32(x), ok
	case s2.DVarint32:
		x, ok := v.Uvarint()
		if !ok {
			return 0, false
		}
		return float32(bitio.UnZigZag32(uint32(x))), true
	case s2.DFixed8:
		return float32(uint8(v.W)), true
	case s2.DFixed8Signed:
		return float32(int8(v.W)), true
	case s2.DBool:
		if v.W != 0 {
			return 1, true
		}
		return 0, true
	}
	return 0, false
}

func decodeUint64(dec *s2.Decoder, v s2.Value) (uint64, bool) {
	if dec == nil || !v.IsSet() {
		return 0, false
	}
	switch dec.Kind {
	case s2.DBool:
		return v.W & 1, true
	case s2.DFixed8, s2.DFixed64:
		return v.W, true
	case s2.DFixed8Signed:
		return uint64(int64(int8(v.W))), true
	case s2.DUvarint32, s2.DUvarint64, s2.DSimTime, s2.DAbilitySlot:
		return v.Uvarint()
	case s2.DVarint32:
		u, ok := v.Uvarint()
		if !ok {
			return 0, false
		}
		return uint64(int64(bitio.UnZigZag32(uint32(u)))), true
	}
	return 0, false
}

func decodeQAngle(dec *s2.Decoder, v s2.Value) ([3]float32, bool) {
	if dec == nil || !v.IsSet() {
		return [3]float32{}, false
	}
	r := v.Reader()
	switch dec.Kind {
	case s2.DQAngleBits:
		p, err1 := r.ReadAngle(dec.Bits)
		y, err2 := r.ReadAngle(dec.Bits)
		rl, err3 := r.ReadAngle(dec.Bits)
		if err1 != nil || err2 != nil || err3 != nil {
			return [3]float32{}, false
		}
		return [3]float32{
			wrap180(bitio.AngleFloat(p, dec.Bits)),
			wrap180(bitio.AngleFloat(y, dec.Bits)),
			wrap180(bitio.AngleFloat(rl, dec.Bits)),
		}, true
	case s2.DQAnglePitchYaw:
		p, err1 := r.ReadAngle(dec.Bits)
		y, err2 := r.ReadAngle(dec.Bits)
		if err1 != nil || err2 != nil {
			return [3]float32{}, false
		}
		return [3]float32{
			wrap180(bitio.AngleFloat(p, dec.Bits)),
			wrap180(bitio.AngleFloat(y, dec.Bits)),
			0,
		}, true
	case s2.DQAngleFloat:
		p, err1 := r.ReadFloat32()
		y, err2 := r.ReadFloat32()
		rl, err3 := r.ReadFloat32()
		if err1 != nil || err2 != nil || err3 != nil {
			return [3]float32{}, false
		}
		return [3]float32{wrap180(p), wrap180(y), wrap180(rl)}, true
	case s2.DQAnglePrecise:
		q, err := r.ReadQAnglePrecise()
		if err != nil {
			return [3]float32{}, false
		}
		var out [3]float32
		for i := 0; i < 3; i++ {
			if q.Has[i] {
				out[i] = wrap180(float32(q.V[i])*360.0/float32(1<<20) - 180.0)
			}
		}
		return out, true
	case s2.DQAngleCoord:
		var has [3]bool
		for i := 0; i < 3; i++ {
			b, err := r.ReadBool()
			if err != nil {
				return [3]float32{}, false
			}
			has[i] = b
		}
		var out [3]float32
		for i := 0; i < 3; i++ {
			if has[i] {
				c, err := r.ReadCoord()
				if err != nil {
					return [3]float32{}, false
				}
				out[i] = wrap180(c)
			}
		}
		return out, true
	}
	return [3]float32{}, false
}

func validHandle(h uint64) bool {
	return h != 0 && h != invalidHandle24 && h != invalidHandle32
}

func handleToControllerSlot(h uint64) uint32 {
	if !validHandle(h) {
		return 0
	}
	idx := int32(h & entityIndexMask)
	if idx <= 0 || idx > maxControllerSlot {
		return 0
	}
	return uint32(idx)
}

func (b *pawnBinding) applyField(st *pawnState, id uint8, dec *s2.Decoder, v s2.Value) (abilityStarted bool) {
	switch id {
	case tfController:
		if u, ok := decodeUint64(dec, v); ok {
			if slot := handleToControllerSlot(u); slot != 0 {
				st.slot = slot
			}
		}
	case tfLifeState:
		if u, ok := decodeUint64(dec, v); ok {
			st.lifeState = uint32(u)
		}
	case tfFlags:
		if u, ok := decodeUint64(dec, v); ok {
			st.flags = uint32(u)
		}
	case tfGroundEnt:
		if u, ok := decodeUint64(dec, v); ok {
			st.groundHandle = u
		}
	case tfDucked:
		if u, ok := decodeUint64(dec, v); ok {
			st.ducked = u != 0
		}
	case tfToggleDuck:
		if u, ok := decodeUint64(dec, v); ok {
			st.toggleDuck = u != 0
		}
	case tfClientCam:
		if ang, ok := decodeQAngle(dec, v); ok {
			st.clientCam = ang
			st.hasClientCam = true
		}
	case tfEyeAngles:
		if ang, ok := decodeQAngle(dec, v); ok {
			st.eyeAngles = ang
			st.hasEyeAngles = true
		}
	case tfVelX, tfVelY, tfVelZ:
		if f, ok := decodeFloat32(dec, v); ok {
			axis := id - tfVelX
			st.vel[axis] = f
			st.hasVelMask |= 1 << axis
		}
	case tfDeltaVelX, tfDeltaVelY, tfDeltaVelZ:
		if f, ok := decodeFloat32(dec, v); ok {
			axis := id - tfDeltaVelX
			st.deltaVel[axis] = f
			st.hasDeltaVelMask |= 1 << axis
		}
	case tfCellX, tfCellY, tfCellZ:
		if f, ok := decodeFloat32(dec, v); ok {
			axis := id - tfCellX
			st.cell[axis] = f
			st.hasOriginMask |= 1 << axis
		}
	case tfVecX, tfVecY, tfVecZ:
		if f, ok := decodeFloat32(dec, v); ok {
			axis := id - tfVecX
			st.vec[axis] = f
			st.hasOriginMask |= 1 << (axis + 3)
		}
	case tfChannelling:
		if u, ok := decodeUint64(dec, v); ok {
			if validHandle(u) && u != st.channelHandle {
				abilityStarted = true
			}
			st.channelHandle = u
		}
	case tfCastDelay:
		if u, ok := decodeUint64(dec, v); ok {
			if validHandle(u) && u != st.castDelayHandle {
				abilityStarted = true
			}
			st.castDelayHandle = u
		}
	}
	return abilityStarted
}

func (b *pawnBinding) readFields(r *bitio.Reader, st *pawnState, pathsBuf *[]s2.Path) (abilityStarted bool, err error) {
	paths, err := s2.ReadPaths(r, *pathsBuf, nil)
	if err != nil {
		return false, err
	}
	*pathsBuf = paths
	ser := b.class.Serializer
	for _, p := range paths {
		leaf, ok := ser.Resolve(p)
		if !ok || leaf.Dec == nil {
			return false, s2.ErrBadFieldPath
		}
		if id, tracked := b.tracked[p]; tracked {
			v, err := s2.ReadValue(r, leaf.Dec)
			if err != nil {
				return false, err
			}
			if b.applyField(st, id, leaf.Dec, v) {
				abilityStarted = true
			}
		} else {
			if err := leaf.Dec.Skip(r); err != nil {
				return false, err
			}
		}
	}
	return abilityStarted, nil
}

func skipEntityFields(r *bitio.Reader, c *s2.Class, pathsBuf *[]s2.Path) error {
	paths, err := s2.ReadPaths(r, *pathsBuf, nil)
	if err != nil {
		return err
	}
	*pathsBuf = paths
	if c == nil || c.Serializer == nil {
		return entity.ErrUnknownClass
	}
	for _, p := range paths {
		leaf, ok := c.Serializer.Resolve(p)
		if !ok || leaf.Dec == nil {
			return s2.ErrBadFieldPath
		}
		if err := leaf.Dec.Skip(r); err != nil {
			return err
		}
	}
	return nil
}

func coordFromCell(cell, vec, maxCoord float32) float32 {
	return float32(int32(cell)*512-int32(maxCoord)) + vec
}

func finite3(v [3]float32) bool {
	return !math.IsNaN(float64(v[0]+v[1]+v[2])) && !math.IsInf(float64(v[0]+v[1]+v[2]), 0)
}

func sampleFromPawn(tick uint32, st *pawnState, maxCoord, tickRate float32) (Sample, bool) {
	var ang [3]float32
	camValid := false
	switch {
	case st.hasClientCam:
		ang = st.clientCam
		camValid = true
	case st.hasEyeAngles:
		ang = st.eyeAngles
		camValid = true
	}
	if !camValid && st.hasVelMask == 0 && st.hasOriginMask != 0x3f {
		return Sample{}, false
	}

	var vel [3]float32
	switch {
	case st.hasVelMask != 0 && finite3(st.vel):
		vel = st.vel
	case st.hasDeltaVelMask != 0 && finite3(st.deltaVel):
		vel = st.deltaVel
	case st.hasOriginMask == 0x3f:
		pos := [3]float32{
			coordFromCell(st.cell[0], st.vec[0], maxCoord),
			coordFromCell(st.cell[1], st.vec[1], maxCoord),
			coordFromCell(st.cell[2], st.vec[2], maxCoord),
		}
		if finite3(pos) {
			if st.prevPosValid && tick > st.prevPosTick && tick-st.prevPosTick <= 16 {
				dt := float32(tick-st.prevPosTick) / tickRate
				if dt > 0 {
					vel = [3]float32{
						(pos[0] - st.prevPos[0]) / dt,
						(pos[1] - st.prevPos[1]) / dt,
						(pos[2] - st.prevPos[2]) / dt,
					}
				}
			}
			st.prevPos = pos
			st.prevPosTick = tick
			st.prevPosValid = true
		}
	}

	var flags uint32
	if st.lifeState == 0 {
		flags |= StateAlive
	}
	if st.ducked || st.toggleDuck || (st.flags&flagDucking) != 0 {
		flags |= StateCrouched
	}
	if (st.flags&flagOnGround) != 0 || validHandle(st.groundHandle) {
		flags |= StateOnGround
	}
	if camValid {
		flags |= StateCameraValid
	}
	gs := float32(math.Hypot(float64(vel[0]), float64(vel[1])))
	if math.IsNaN(float64(gs)) || math.IsInf(float64(gs), 0) {
		gs = 0
	}
	return Sample{
		Tick:        int32(tick),
		Pitch:       ang[0],
		Yaw:         ang[1],
		Roll:        ang[2],
		VX:          vel[0],
		VY:          vel[1],
		VZ:          vel[2],
		GroundSpeed: gs,
		StateFlags:  flags,
	}, true
}

func appendSample(bySlot map[uint32][]Sample, slot uint32, next Sample) {
	list := bySlot[slot]
	if n := len(list); n > 0 && list[n-1].Tick == next.Tick {
		next.StateFlags |= list[n-1].StateFlags & (StateFired | StateAbilityCast)
		list[n-1] = next
	} else {
		list = append(list, next)
	}
	bySlot[slot] = list
}

var errBadWire = errors.New("views: malformed protobuf")

func skipWireField(b []byte, wire uint64) ([]byte, error) {
	switch wire {
	case 0:
		_, m := binary.Uvarint(b)
		if m <= 0 {
			return nil, errBadWire
		}
		return b[m:], nil
	case 1:
		if len(b) < 8 {
			return nil, errBadWire
		}
		return b[8:], nil
	case 5:
		if len(b) < 4 {
			return nil, errBadWire
		}
		return b[4:], nil
	case 2:
		l, m := binary.Uvarint(b)
		if m <= 0 || l > uint64(len(b)-m) {
			return nil, errBadWire
		}
		return b[m+int(l):], nil
	}
	return nil, errBadWire
}

func scanStringTableItem(b []byte) (key, val []byte, hasVal bool, err error) {
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return nil, nil, false, errBadWire
		}
		b = b[n:]
		wire := tag & 7
		if wire == 2 {
			l, m := binary.Uvarint(b)
			if m <= 0 || l > uint64(len(b)-m) {
				return nil, nil, false, errBadWire
			}
			body := b[m : m+int(l)]
			switch tag >> 3 {
			case 1:
				key = body
			case 2:
				val = body
				hasVal = true
			}
			b = b[m+int(l):]
			continue
		}
		if b, err = skipWireField(b, wire); err != nil {
			return nil, nil, false, err
		}
	}
	return key, val, hasVal, nil
}

func scanStringTableBaseline(b []byte, pawnKey string) ([]byte, bool, error) {
	var name []byte
	var itemsStart []byte
	scan := b
	for len(scan) > 0 {
		tag, n := binary.Uvarint(scan)
		if n <= 0 {
			return nil, false, errBadWire
		}
		field, wire := tag>>3, tag&7
		if field == 1 && wire == 2 {
			l, m := binary.Uvarint(scan[n:])
			if m <= 0 || l > uint64(len(scan)-n-m) {
				return nil, false, errBadWire
			}
			name = scan[n+m : n+m+int(l)]
			if string(name) != "instancebaseline" {
				return nil, false, nil
			}
			if itemsStart == nil {
				itemsStart = scan[n+m+int(l):]
			}
			break
		}
		if field == 2 && wire == 2 && itemsStart == nil {
			itemsStart = scan
		}
		rest, err := skipWireField(scan[n:], wire)
		if err != nil {
			return nil, false, err
		}
		scan = rest
	}
	if string(name) != "instancebaseline" {
		return nil, false, nil
	}
	var out []byte
	has := false
	for len(itemsStart) > 0 {
		tag, n := binary.Uvarint(itemsStart)
		if n <= 0 {
			return nil, false, errBadWire
		}
		itemsStart = itemsStart[n:]
		wire := tag & 7
		if tag>>3 == 2 && wire == 2 {
			l, m := binary.Uvarint(itemsStart)
			if m <= 0 || l > uint64(len(itemsStart)-m) {
				return nil, false, errBadWire
			}
			k, v, hv, err := scanStringTableItem(itemsStart[m : m+int(l)])
			if err != nil {
				return nil, false, err
			}
			if len(k) == len(pawnKey) && string(k) == pawnKey {
				if hv {
					out = v
				} else {
					out = nil
				}
				has = true
			}
			itemsStart = itemsStart[m+int(l):]
			continue
		}
		var err error
		if itemsStart, err = skipWireField(itemsStart, wire); err != nil {
			return nil, false, err
		}
	}
	return out, has, nil
}

func extractFullPacket(payload []byte, pawnKey string, wantPacket bool) (pawnRaw, pktData []byte, hasPawn bool, err error) {
	b := payload
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return nil, nil, false, errBadWire
		}
		b = b[n:]
		wire := tag & 7
		if wire == 2 {
			l, m := binary.Uvarint(b)
			if m <= 0 || l > uint64(len(b)-m) {
				return nil, nil, false, errBadWire
			}
			body := b[m : m+int(l)]
			switch tag >> 3 {
			case 1:
				st := body
				for len(st) > 0 {
					stag, sn := binary.Uvarint(st)
					if sn <= 0 {
						return nil, nil, false, errBadWire
					}
					st = st[sn:]
					swire := stag & 7
					if stag>>3 == 1 && swire == 2 {
						sl, sm := binary.Uvarint(st)
						if sm <= 0 || sl > uint64(len(st)-sm) {
							return nil, nil, false, errBadWire
						}
						pr, hp, err := scanStringTableBaseline(st[sm:sm+int(sl)], pawnKey)
						if err != nil {
							return nil, nil, false, err
						}
						if hp {
							pawnRaw, hasPawn = pr, true
						}
						st = st[sm+int(sl):]
						continue
					}
					if st, err = skipWireField(st, swire); err != nil {
						return nil, nil, false, err
					}
				}
			case 2:
				if wantPacket {
					pd, err := demofile.PacketData(body)
					if err != nil {
						return nil, nil, false, err
					}
					pktData = pd
				}
			}
			b = b[m+int(l):]
			continue
		}
		if b, err = skipWireField(b, wire); err != nil {
			return nil, nil, false, err
		}
	}
	return pawnRaw, pktData, hasPawn, nil
}

func updateTableID(b []byte) (int32, bool) {
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return 0, false
		}
		b = b[n:]
		wire := tag & 7
		if tag>>3 == 1 && wire == 0 {
			v, m := binary.Uvarint(b)
			if m <= 0 {
				return 0, false
			}
			return int32(v), true
		}
		var err error
		if b, err = skipWireField(b, wire); err != nil {
			return 0, false
		}
	}
	return 0, true
}

func isViewMessage(kind int32) bool {
	return kind == index.MsgPacketEntities ||
		kind == index.MsgCreateStringTable ||
		kind == index.MsgUpdateStringTable ||
		kind == index.MsgFireBullets ||
		kind == msgImportantAbility ||
		kind == msgAbilityNotify
}

// Extract parses demoPath in parallel across DEM_FullPacket segments and returns
// per-player POV view samples and fire/cast event ticks.
func Extract(demoPath string, opt Options) (*Stream, error) {
	// Open the demo and decode signon schema, tick rate, and class bindings.
	r, err := demofile.Open(demoPath)
	if err != nil {
		return nil, err
	}
	sg, err := index.ReadSignon(r)
	if err != nil {
		r.Close()
		return nil, err
	}

	tickRate := defaultTickRate
	if sg.Schema.TickInterval > 0 {
		rate := 1.0 / sg.Schema.TickInterval
		if rate >= 1.0 && rate <= 512.0 {
			tickRate = rate
		}
	}
	maxCoord := defaultMaxCoord
	if sg.ServerInfo != nil {
		if cfg := sg.ServerInfo.GetGameSessionConfig(); cfg != nil && cfg.GetMaxCoord() > 0 {
			maxCoord = cfg.GetMaxCoord()
		}
	}

	// Scan DEM record headers to partition the file into FullPacket segments.
	segs := []index.Segment{{Start: sg.End}}
	var end int64
	haveFirst := false
	var firstTick uint32
	for {
		rec, err := r.NextHeader()
		if err == io.EOF {
			break
		}
		if err != nil {
			r.Close()
			return nil, err
		}
		if rec.Tick == demofile.SignonTick {
			continue
		}
		if rec.Kind == demofile.Stop {
			end = rec.Offset
			break
		}
		if !haveFirst {
			firstTick = rec.Tick
			segs[0].Tick = rec.Tick
			haveFirst = true
		}
		if rec.Kind == demofile.FullPacket && rec.Tick > firstTick {
			segs[len(segs)-1].End = rec.Offset
			segs = append(segs, index.Segment{Start: rec.Offset, Tick: rec.Tick})
		}
	}
	if end == 0 {
		if info, statErr := os.Stat(demoPath); statErr == nil {
			end = info.Size()
		}
	}
	r.Close()
	if end <= sg.End {
		return &Stream{TickRate: tickRate}, nil
	}
	segs[len(segs)-1].End = end

	pawnBind := bindPawn(sg.Schema.ClassesByNam["CCitadelPlayerPawn"])
	if pawnBind == nil {
		return &Stream{TickRate: tickRate}, nil
	}
	pawnKey := strconv.Itoa(int(pawnBind.classID))

	// Collect per-segment instancebaseline seeds for CCitadelPlayerPawn in parallel.
	type snapDelta struct {
		raw []byte
		has bool
	}
	deltas := make([]snapDelta, len(segs))
	snapErrs := make([]error, len(segs))
	snapWorkers := runtime.GOMAXPROCS(0)
	if snapWorkers < 1 {
		snapWorkers = 1
	}
	snapSem := make(chan struct{}, snapWorkers)
	var swg sync.WaitGroup
	for i := 1; i < len(segs); i++ {
		swg.Add(1)
		snapSem <- struct{}{}
		go func(i int) {
			defer swg.Done()
			defer func() { <-snapSem }()
			sr, sf, err := index.OpenSegment(demoPath, segs[i])
			if err != nil {
				snapErrs[i] = err
				return
			}
			defer sr.Close()
			defer sf.Close()
			var rec demofile.Record
			var rawBuf, decBuf []byte
			if err := sr.NextReuse(&rec, &rawBuf, &decBuf); err != nil {
				snapErrs[i] = err
				return
			}
			pr, _, hp, err := extractFullPacket(rec.Payload, pawnKey, false)
			if err != nil {
				snapErrs[i] = err
				return
			}
			if hp {
				deltas[i].raw = bytes.Clone(pr)
				deltas[i].has = true
			}
		}(i)
	}
	swg.Wait()

	seeds := make([][]byte, len(segs))
	var curRaw []byte
	var signonIB *tables.Table
	if ib := sg.Tables.ByName("instancebaseline"); ib != nil {
		signonIB = ib
		for _, e := range ib.Entries {
			if e != nil && e.Key == pawnKey {
				curRaw = e.Value
				break
			}
		}
	}
	seeds[0] = curRaw
	for i := 1; i < len(segs); i++ {
		if snapErrs[i] != nil {
			return nil, fmt.Errorf("views: segment %d snapshot: %w", i, snapErrs[i])
		}
		if deltas[i].has {
			curRaw = deltas[i].raw
		}
		seeds[i] = curRaw
	}

	// Process all segments in parallel, longest first for load balance.
	workers := opt.Workers
	if workers <= 0 {
		workers = runtime.GOMAXPROCS(0)
	}
	if workers < 1 {
		workers = 1
	}
	order := make([]int, len(segs))
	for i := range order {
		order[i] = i
	}
	sort.Slice(order, func(a, b int) bool {
		sa, sb := segs[order[a]], segs[order[b]]
		return sa.End-sa.Start > sb.End-sb.Start
	})

	outs := make([]segOut, len(segs))
	errs := make([]error, len(segs))
	var wg sync.WaitGroup
	sem := make(chan struct{}, workers)
	for _, i := range order {
		wg.Add(1)
		sem <- struct{}{}
		go func(i int) {
			defer wg.Done()
			defer func() { <-sem }()
			outs[i], errs[i] = readSegment(
				demoPath, segs[i], sg.Schema, sg.Tables, signonIB,
				seeds[i], pawnBind, pawnKey, maxCoord, tickRate, opt.Slot,
			)
		}(i)
	}
	wg.Wait()
	for i, err := range errs {
		if err != nil {
			return nil, fmt.Errorf("views: segment %d: %w", i, err)
		}
	}

	// Merge per-segment outputs into chronologically sorted per-slot tracks.
	return mergeSegments(outs, tickRate), nil
}

func readSegment(
	path string,
	seg index.Segment,
	schema *s2.Schema,
	signonTables *tables.Snapshot,
	signonIB *tables.Table,
	seedRaw []byte,
	pawnBind *pawnBinding,
	pawnKey string,
	maxCoord float32,
	tickRate float32,
	filterSlot uint32,
) (segOut, error) {
	r, f, err := index.OpenSegment(path, seg)
	if err != nil {
		return segOut{}, err
	}
	defer r.Close()
	defer f.Close()

	out := segOut{
		samples:    map[uint32][]Sample{},
		events:     map[uint32][]Event{},
		pawnBySlot: map[uint32]uint32{},
	}

	tableIDs := map[string]int32{}
	var nextTableID int32
	if signonTables != nil {
		for _, t := range signonTables.Tables {
			if t != nil {
				tableIDs[t.Name] = t.ID
			}
		}
		nextTableID = int32(len(signonTables.Tables))
	}
	var ibTable *tables.Table
	ibTableID := int32(-1)
	if signonIB != nil {
		cp := *signonIB
		cp.Entries = nil
		cp.Clientside = nil
		ibTable = &cp
		ibTableID = signonIB.ID
	}

	var baseState pawnState
	setBaseline := func(raw []byte) {
		baseState = pawnState{}
		if len(raw) > 0 {
			var paths []s2.Path
			_, _ = pawnBind.readFields(bitio.NewReader(raw), &baseState, &paths)
		}
	}
	setBaseline(seedRaw)

	ents := make([]segEnt, entity.MaxEntities)
	pawnToSlot := map[int32]uint32{}
	var pendingEvents []rawEvent
	var pathsBuf []s2.Path
	var msgScratch []byte
	var pe protocol.CSVCMsg_PacketEntities
	var br bitio.Reader
	var fullKeep [entity.MaxEntities]bool

	recordTickBounds := func(tick uint32) {
		if !out.haveTick {
			out.firstTick = tick
			out.lastTick = tick
			out.haveTick = true
			return
		}
		if tick < out.firstTick {
			out.firstTick = tick
		}
		if tick > out.lastTick {
			out.lastTick = tick
		}
	}

	slotForPawn := func(entIdx int32, st *pawnState) uint32 {
		if st.slot != 0 {
			pawnToSlot[entIdx] = st.slot
			return st.slot
		}
		if known, ok := pawnToSlot[entIdx]; ok && known != 0 {
			return known
		}
		return uint32(entIdx)
	}

	wantSlot := func(slot uint32, entIdx int32) bool {
		if filterSlot == 0 {
			return true
		}
		return slot == filterSlot || uint32(entIdx) == filterSlot
	}

	recordPawnSample := func(tick uint32, entIdx int32, st *pawnState, abilityStarted bool) {
		slot := slotForPawn(entIdx, st)
		if !wantSlot(slot, entIdx) {
			return
		}
		if samp, ok := sampleFromPawn(tick, st, maxCoord, tickRate); ok {
			if abilityStarted {
				samp.StateFlags |= StateAbilityCast
				out.events[slot] = append(out.events[slot], Event{Tick: int32(tick), Kind: EventAbilityCast})
			}
			appendSample(out.samples, slot, samp)
			out.pawnBySlot[slot] = uint32(entIdx)
			recordTickBounds(tick)
		}
	}

	applyPacketEntities := func(tick uint32, pe *protocol.CSVCMsg_PacketEntities) error {
		data := pe.GetEntityData()
		se := pe.GetSerializedEntities()
		if len(data) == 0 {
			data = se
			se = nil
		}
		isFull := !pe.GetLegacyIsDelta()
		updates := int(pe.GetUpdatedEntries())

		hasSizes := len(se) > 0
		sePos := 0
		nextSize := func() (uint32, bool) {
			if !hasSizes || sePos >= len(se) {
				return 0, false
			}
			v, n := binary.Uvarint(se[sePos:])
			if n <= 0 {
				hasSizes = false
				return 0, false
			}
			sePos += n
			return uint32(v), true
		}

		if isFull {
			clear(fullKeep[:])
		}

		br.Reset(data)
		idx := int32(-1)
		for ; updates > 0; updates-- {
			off, err := br.ReadUBitVar()
			if err != nil {
				return err
			}
			idx += int32(off) + 1
			if idx < 0 || idx >= entity.MaxEntities {
				return entity.ErrBadIndex
			}
			cmd, err := br.ReadBits(2)
			if err != nil {
				return err
			}
			switch cmd {
			case entity.CmdCreate:
				if isFull {
					fullKeep[idx] = true
				}
				cid, err := br.ReadBits(schema.ClassIDBits)
				if err != nil {
					return err
				}
				if _, err := br.ReadBits(entity.SerialBits); err != nil {
					return err
				}
				if _, err := br.ReadUvarint32(); err != nil {
					return err
				}
				classID := int32(cid)
				isPawn := classID == pawnBind.classID
				ents[idx] = segEnt{
					classID: classID,
					active:  true,
					isPawn:  isPawn,
				}
				if isPawn {
					ents[idx].state = baseState
				}
				sz, okSz := nextSize()
				if !isPawn {
					if okSz && int(sz) <= br.Remaining() {
						if err := br.Skip(int(sz)); err != nil {
							return err
						}
					} else {
						cls := schema.Classes[classID]
						if cls == nil {
							return entity.ErrUnknownClass
						}
						if err := skipEntityFields(&br, cls, &pathsBuf); err != nil {
							return err
						}
					}
					continue
				}
				startPos := br.Pos()
				abStarted, err := pawnBind.readFields(&br, &ents[idx].state, &pathsBuf)
				if err != nil {
					return err
				}
				if okSz && br.Pos()-startPos != int(sz) {
					hasSizes = false
				}
				recordPawnSample(tick, idx, &ents[idx].state, abStarted)

			case entity.CmdUpdate:
				if isFull {
					fullKeep[idx] = true
				}
				e := &ents[idx]
				if !e.active {
					return entity.ErrUnknownEntity
				}
				sz, okSz := nextSize()
				if !e.isPawn {
					if okSz && int(sz) <= br.Remaining() {
						if err := br.Skip(int(sz)); err != nil {
							return err
						}
					} else {
						cls := schema.Classes[e.classID]
						if cls == nil {
							return entity.ErrUnknownEntity
						}
						if err := skipEntityFields(&br, cls, &pathsBuf); err != nil {
							return err
						}
					}
					continue
				}
				startPos := br.Pos()
				abStarted, err := pawnBind.readFields(&br, &e.state, &pathsBuf)
				if err != nil {
					return err
				}
				if okSz && br.Pos()-startPos != int(sz) {
					hasSizes = false
				}
				recordPawnSample(tick, idx, &e.state, abStarted)

			case entity.CmdLeave:
				ents[idx].active = false
			case entity.CmdDelete:
				ents[idx] = segEnt{}
			}
		}

		if isFull {
			for i := range ents {
				if ents[i].active && !fullKeep[i] {
					ents[i] = segEnt{}
				}
			}
		}
		return nil
	}

	recordEvent := func(tick uint32, entIdx int32, kind uint32) {
		if entIdx <= 0 || entIdx >= entity.MaxEntities {
			return
		}
		if ents[entIdx].isPawn && ents[entIdx].state.slot != 0 {
			slot := ents[entIdx].state.slot
			if wantSlot(slot, entIdx) {
				out.events[slot] = append(out.events[slot], Event{Tick: int32(tick), Kind: kind})
			}
			return
		}
		pendingEvents = append(pendingEvents, rawEvent{
			tick:     int32(tick),
			entIndex: entIdx,
			kind:     kind,
		})
	}

	applyPacket := func(tick uint32, data []byte) error {
		return demofile.ForEachMessage(data, isViewMessage, &msgScratch, func(kind int32, payload []byte) error {
			switch kind {
			case index.MsgCreateStringTable:
				ct := &protocol.CSVCMsg_CreateStringTable{}
				if err := ct.UnmarshalVT(payload); err != nil {
					return err
				}
				name := ct.GetName()
				id, existed := tableIDs[name]
				if !existed {
					id = nextTableID
					nextTableID++
					tableIDs[name] = id
				}
				if name == "instancebaseline" {
					ts := tables.New()
					if localID, err := ts.ApplyCreate(ct); err == nil {
						t := ts.List[localID]
						for _, entry := range t.Entries {
							if entry != nil && entry.Key == pawnKey {
								setBaseline(entry.Value)
								break
							}
						}
						cp := *t
						cp.ID = id
						cp.Entries = nil
						cp.Clientside = nil
						ibTable = &cp
						ibTableID = id
					}
				}
			case index.MsgUpdateStringTable:
				if ibTable == nil {
					return nil
				}
				if tid, ok := updateTableID(payload); ok && tid != ibTableID {
					return nil
				}
				ut := &protocol.CSVCMsg_UpdateStringTable{}
				if err := ut.UnmarshalVT(payload); err != nil {
					return err
				}
				if ut.GetTableId() != ibTableID {
					return nil
				}
				if items, err := ibTable.Parse(ut.GetStringData(), int(ut.GetNumChangedEntries())); err == nil {
					for _, it := range items {
						if it.Key == pawnKey && it.HasValue {
							setBaseline(it.Value)
						}
					}
				}
			case index.MsgPacketEntities:
				pe.Reset()
				if err := pe.UnmarshalVT(payload); err != nil {
					return err
				}
				if err := applyPacketEntities(tick, &pe); err != nil {
					return fmt.Errorf("tick %d: %w", tick, err)
				}
			case index.MsgFireBullets:
				if ev, err := particles.DecodeFireBullets(tick, payload); err == nil && ev.ShooterEntity != 0 {
					entIdx := int32(uint64(ev.ShooterEntity) & entityIndexMask)
					recordEvent(tick, entIdx, EventWeaponFire)
				}
			case msgImportantAbility:
				var msg protocol.CCitadelUserMessage_ImportantAbilityUsed
				if err := msg.UnmarshalVT(payload); err == nil {
					h := msg.GetCaster()
					if !validHandle(uint64(h)) {
						h = msg.GetPlayer()
					}
					if validHandle(uint64(h)) {
						entIdx := int32(uint64(h) & entityIndexMask)
						recordEvent(tick, entIdx, EventAbilityCast)
					}
				}
			case msgAbilityNotify:
				var msg protocol.CCitadelUserMessage_AbilityNotify
				if err := msg.UnmarshalVT(payload); err == nil {
					att := msg.GetEntindexAttacker()
					if att > 0 && att < entity.MaxEntities {
						entIdx := int32(uint64(att) & entityIndexMask)
						recordEvent(tick, entIdx, EventAbilityCast)
					}
				}
			}
			return nil
		})
	}

	var rec demofile.Record
	var rawBuf, decBuf []byte
	for {
		err := r.NextReuse(&rec, &rawBuf, &decBuf)
		if err == io.EOF {
			break
		}
		if err != nil {
			return segOut{}, err
		}
		tick := rec.Tick
		if tick == demofile.SignonTick {
			tick = 0
		}
		switch rec.Kind {
		case demofile.Packet, demofile.SignonPacket:
			data, err := demofile.PacketData(rec.Payload)
			if err != nil {
				return segOut{}, err
			}
			if len(data) > 0 {
				if err := applyPacket(tick, data); err != nil {
					return segOut{}, err
				}
			}
		case demofile.FullPacket:
			pr, pktData, hp, err := extractFullPacket(rec.Payload, pawnKey, true)
			if err != nil {
				return segOut{}, err
			}
			if hp {
				setBaseline(pr)
			}
			if len(pktData) > 0 {
				if err := applyPacket(tick, pktData); err != nil {
					return segOut{}, err
				}
			}
		}
	}

	// Resolve pending weapon-fire and ability-cast events to controller slots.
	for _, ev := range pendingEvents {
		var slot uint32
		if ev.entIndex > 0 && ev.entIndex <= maxControllerSlot {
			slot = uint32(ev.entIndex)
		}
		if mapped, ok := pawnToSlot[ev.entIndex]; ok && mapped != 0 {
			slot = mapped
		}
		if slot == 0 {
			continue
		}
		if !wantSlot(slot, ev.entIndex) {
			continue
		}
		out.events[slot] = append(out.events[slot], Event{Tick: ev.tick, Kind: ev.kind})
	}
	return out, nil
}

func mergeSegments(outs []segOut, tickRate float32) *Stream {
	sampleCounts := map[uint32]int{}
	eventCounts := map[uint32]int{}
	pawnBySlot := map[uint32]uint32{}
	var globalFirst, globalLast uint32
	haveGlobal := false

	for _, o := range outs {
		if o.haveTick {
			if !haveGlobal {
				globalFirst, globalLast, haveGlobal = o.firstTick, o.lastTick, true
			} else {
				if o.firstTick < globalFirst {
					globalFirst = o.firstTick
				}
				if o.lastTick > globalLast {
					globalLast = o.lastTick
				}
			}
		}
		for slot, list := range o.samples {
			sampleCounts[slot] += len(list)
		}
		for slot, list := range o.events {
			eventCounts[slot] += len(list)
		}
		for slot, pawn := range o.pawnBySlot {
			if pawn != 0 {
				pawnBySlot[slot] = pawn
			}
		}
	}

	slots := make([]uint32, 0, len(sampleCounts))
	for slot := range sampleCounts {
		slots = append(slots, slot)
	}
	slices.Sort(slots)

	tracks := make([]Track, 0, len(slots))
	for _, slot := range slots {
		samples := make([]Sample, 0, sampleCounts[slot])
		events := make([]Event, 0, eventCounts[slot])
		for _, o := range outs {
			for _, s := range o.samples[slot] {
				if n := len(samples); n > 0 && samples[n-1].Tick == s.Tick {
					s.StateFlags |= samples[n-1].StateFlags & (StateFired | StateAbilityCast)
					samples[n-1] = s
				} else {
					samples = append(samples, s)
				}
			}
			events = append(events, o.events[slot]...)
		}
		if len(samples) == 0 {
			continue
		}
		slices.SortFunc(samples, func(a, b Sample) int { return cmp.Compare(a.Tick, b.Tick) })
		samples = compactSamples(samples)
		events = compactEvents(events)
		tagEventFlags(samples, events)

		tracks = append(tracks, Track{
			Slot:      slot,
			PawnIndex: pawnBySlot[slot],
			FirstTick: uint32(max(0, samples[0].Tick)),
			LastTick:  uint32(max(0, samples[len(samples)-1].Tick)),
			Samples:   samples,
			Events:    events,
		})
	}

	return &Stream{
		TickRate:  tickRate,
		FirstTick: globalFirst,
		LastTick:  globalLast,
		Tracks:    tracks,
	}
}

func compactSamples(in []Sample) []Sample {
	if len(in) <= 1 {
		return in
	}
	out := in[:1]
	for _, s := range in[1:] {
		last := &out[len(out)-1]
		if s.Tick == last.Tick {
			s.StateFlags |= last.StateFlags & (StateFired | StateAbilityCast)
			*last = s
		} else {
			out = append(out, s)
		}
	}
	return out
}

func compactEvents(in []Event) []Event {
	if len(in) == 0 {
		return nil
	}
	slices.SortFunc(in, func(a, b Event) int {
		if c := cmp.Compare(a.Tick, b.Tick); c != 0 {
			return c
		}
		return cmp.Compare(a.Kind, b.Kind)
	})
	out := in[:1]
	for _, ev := range in[1:] {
		last := out[len(out)-1]
		if ev.Tick == last.Tick && ev.Kind == last.Kind {
			continue
		}
		out = append(out, ev)
	}
	return out
}

func tagEventFlags(samples []Sample, events []Event) {
	si := 0
	for _, ev := range events {
		for si < len(samples) && samples[si].Tick < ev.Tick {
			si++
		}
		if si < len(samples) && samples[si].Tick == ev.Tick {
			switch ev.Kind {
			case EventWeaponFire:
				samples[si].StateFlags |= StateFired
			case EventAbilityCast:
				samples[si].StateFlags |= StateAbilityCast
			}
		}
	}
}

// WriteBinary serializes s into the compact DLYVWS01 binary stream format.
func WriteBinary(w io.Writer, s *Stream) error {
	if s == nil {
		return errors.New("views: nil stream")
	}
	var hdr [32]byte
	copy(hdr[0:8], FileMagic)
	binary.LittleEndian.PutUint32(hdr[8:12], FileABI)
	binary.LittleEndian.PutUint32(hdr[12:16], math.Float32bits(s.TickRate))
	binary.LittleEndian.PutUint32(hdr[16:20], uint32(len(s.Tracks)))
	binary.LittleEndian.PutUint32(hdr[20:24], s.FirstTick)
	binary.LittleEndian.PutUint32(hdr[24:28], s.LastTick)
	binary.LittleEndian.PutUint32(hdr[28:32], 0)
	if _, err := w.Write(hdr[:]); err != nil {
		return err
	}

	var th [32]byte
	var sb [36]byte
	var eb [8]byte
	for i := range s.Tracks {
		tr := &s.Tracks[i]
		binary.LittleEndian.PutUint32(th[0:4], tr.Slot)
		binary.LittleEndian.PutUint32(th[4:8], tr.PawnIndex)
		binary.LittleEndian.PutUint32(th[8:12], uint32(len(tr.Samples)))
		binary.LittleEndian.PutUint32(th[12:16], uint32(len(tr.Events)))
		binary.LittleEndian.PutUint32(th[16:20], tr.FirstTick)
		binary.LittleEndian.PutUint32(th[20:24], tr.LastTick)
		binary.LittleEndian.PutUint32(th[24:28], 0)
		binary.LittleEndian.PutUint32(th[28:32], 0)
		if _, err := w.Write(th[:]); err != nil {
			return err
		}
		for _, sp := range tr.Samples {
			binary.LittleEndian.PutUint32(sb[0:4], uint32(sp.Tick))
			binary.LittleEndian.PutUint32(sb[4:8], math.Float32bits(sp.Pitch))
			binary.LittleEndian.PutUint32(sb[8:12], math.Float32bits(sp.Yaw))
			binary.LittleEndian.PutUint32(sb[12:16], math.Float32bits(sp.Roll))
			binary.LittleEndian.PutUint32(sb[16:20], math.Float32bits(sp.VX))
			binary.LittleEndian.PutUint32(sb[20:24], math.Float32bits(sp.VY))
			binary.LittleEndian.PutUint32(sb[24:28], math.Float32bits(sp.VZ))
			binary.LittleEndian.PutUint32(sb[28:32], math.Float32bits(sp.GroundSpeed))
			binary.LittleEndian.PutUint32(sb[32:36], sp.StateFlags)
			if _, err := w.Write(sb[:]); err != nil {
				return err
			}
		}
		for _, ev := range tr.Events {
			binary.LittleEndian.PutUint32(eb[0:4], uint32(ev.Tick))
			binary.LittleEndian.PutUint32(eb[4:8], ev.Kind)
			if _, err := w.Write(eb[:]); err != nil {
				return err
			}
		}
	}
	return nil
}

// WriteFile writes s atomically to outPath in DLYVWS01 binary format.
func WriteFile(outPath string, s *Stream) error {
	dir := filepath.Dir(outPath)
	tmp, err := os.CreateTemp(dir, ".dolly-views-*.tmp")
	if err != nil {
		return err
	}
	tmpPath := tmp.Name()
	bw := bufio.NewWriterSize(tmp, 256*1024)
	if err := WriteBinary(bw, s); err != nil {
		_ = tmp.Close()
		_ = os.Remove(tmpPath)
		return err
	}
	if err := bw.Flush(); err != nil {
		_ = tmp.Close()
		_ = os.Remove(tmpPath)
		return err
	}
	if err := tmp.Close(); err != nil {
		_ = os.Remove(tmpPath)
		return err
	}
	if err := os.Rename(tmpPath, outPath); err != nil {
		_ = os.Remove(tmpPath)
		return err
	}
	return nil
}

// ReadBinary decodes a DLYVWS01 binary view stream.
func ReadBinary(r io.Reader) (*Stream, error) {
	var hdr [32]byte
	if _, err := io.ReadFull(r, hdr[:]); err != nil {
		return nil, err
	}
	if string(hdr[0:8]) != FileMagic {
		return nil, errors.New("views: invalid DLYVWS01 magic")
	}
	if binary.LittleEndian.Uint32(hdr[8:12]) != FileABI {
		return nil, errors.New("views: unsupported DLYVWS01 abi")
	}
	tickRate := math.Float32frombits(binary.LittleEndian.Uint32(hdr[12:16]))
	trackCount := binary.LittleEndian.Uint32(hdr[16:20])
	if trackCount > 256 {
		return nil, errors.New("views: track count exceeds limit")
	}
	stream := &Stream{
		TickRate:  tickRate,
		FirstTick: binary.LittleEndian.Uint32(hdr[20:24]),
		LastTick:  binary.LittleEndian.Uint32(hdr[24:28]),
		Tracks:    make([]Track, trackCount),
	}

	var th [32]byte
	var sb [36]byte
	var eb [8]byte
	for ti := range stream.Tracks {
		if _, err := io.ReadFull(r, th[:]); err != nil {
			return nil, err
		}
		sampleCount := binary.LittleEndian.Uint32(th[8:12])
		eventCount := binary.LittleEndian.Uint32(th[12:16])
		if sampleCount > 2_000_000 || eventCount > 2_000_000 {
			return nil, errors.New("views: sample or event count exceeds limit")
		}
		tr := Track{
			Slot:      binary.LittleEndian.Uint32(th[0:4]),
			PawnIndex: binary.LittleEndian.Uint32(th[4:8]),
			FirstTick: binary.LittleEndian.Uint32(th[16:20]),
			LastTick:  binary.LittleEndian.Uint32(th[20:24]),
			Samples:   make([]Sample, sampleCount),
			Events:    make([]Event, eventCount),
		}
		for si := range tr.Samples {
			if _, err := io.ReadFull(r, sb[:]); err != nil {
				return nil, err
			}
			tr.Samples[si] = Sample{
				Tick:        int32(binary.LittleEndian.Uint32(sb[0:4])),
				Pitch:       math.Float32frombits(binary.LittleEndian.Uint32(sb[4:8])),
				Yaw:         math.Float32frombits(binary.LittleEndian.Uint32(sb[8:12])),
				Roll:        math.Float32frombits(binary.LittleEndian.Uint32(sb[12:16])),
				VX:          math.Float32frombits(binary.LittleEndian.Uint32(sb[16:20])),
				VY:          math.Float32frombits(binary.LittleEndian.Uint32(sb[20:24])),
				VZ:          math.Float32frombits(binary.LittleEndian.Uint32(sb[24:28])),
				GroundSpeed: math.Float32frombits(binary.LittleEndian.Uint32(sb[28:32])),
				StateFlags:  binary.LittleEndian.Uint32(sb[32:36]),
			}
		}
		for ei := range tr.Events {
			if _, err := io.ReadFull(r, eb[:]); err != nil {
				return nil, err
			}
			tr.Events[ei] = Event{
				Tick: int32(binary.LittleEndian.Uint32(eb[0:4])),
				Kind: binary.LittleEndian.Uint32(eb[4:8]),
			}
		}
		stream.Tracks[ti] = tr
	}
	return stream, nil
}
