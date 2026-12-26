package particles_test

import (
	"testing"

	"github.com/paralin/s2replay/protocol"

	"dolly/replay_server/internal/particles"
)

func f32(v float32) *float32 { return &v }
func i32(v int32) *int32     { return &v }
func u32p(v uint32) *uint32  { return &v }
func u64p(v uint64) *uint64  { return &v }
func strp(v string) *string  { return &v }

func createWithAttach(idx uint32, name uint64, ent uint32, attachType int32, cfg string) []byte {
	typ := protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_CREATE
	cp := &protocol.CUserMsg_ParticleManager_CreateParticle{
		ParticleNameIndex: &name,
		EntityHandle:      &ent,
		AttachType:        &attachType,
	}
	if cfg != "" {
		cp.ControlPointConfiguration = strp(cfg)
	}
	b, _ := (&protocol.CUserMsg_ParticleManager{
		Type:           &typ,
		Index:          &idx,
		CreateParticle: cp,
	}).MarshalVT()
	return b
}

func updateTransformVec(idx uint32, cp int32, x, y, z float32) []byte {
	typ := protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_UPDATE_TRANSFORM
	b, _ := (&protocol.CUserMsg_ParticleManager{
		Type:  &typ,
		Index: &idx,
		UpdateParticleTransform: &protocol.CUserMsg_ParticleManager_UpdateParticleTransform{
			ControlPoint: &cp,
			Position:     &protocol.CMsgVector{X: f32(x), Y: f32(y), Z: f32(z)},
		},
	}).MarshalVT()
	return b
}

func updateEnt(idx uint32, cp int32, ent uint32, attachType int32, ox, oy, oz float32) []byte {
	typ := protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_UPDATE_ENT
	b, _ := (&protocol.CUserMsg_ParticleManager{
		Type:  &typ,
		Index: &idx,
		UpdateParticleEnt: &protocol.CUserMsg_ParticleManager_UpdateParticleEnt{
			ControlPoint:   &cp,
			EntityHandle:   &ent,
			AttachType:     &attachType,
			OffsetPosition: &protocol.CMsgVector{X: f32(ox), Y: f32(oy), Z: f32(oz)},
		},
	}).MarshalVT()
	return b
}

func updateEntityPos(idx uint32, ent uint32, x, y, z float32) []byte {
	typ := protocol.PARTICLE_MESSAGE_GAME_PARTICLE_MANAGER_EVENT_UPDATE_ENTITY_POSITION
	b, _ := (&protocol.CUserMsg_ParticleManager{
		Type:  &typ,
		Index: &idx,
		UpdateEntityPosition: &protocol.CUserMsg_ParticleManager_UpdateEntityPosition{
			EntityHandle: &ent,
			Position:     &protocol.CMsgVector{X: f32(x), Y: f32(y), Z: f32(z)},
		},
	}).MarshalVT()
	return b
}

func TestLiftSpanParticlesAndFilters(t *testing.T) {
	beamPath := "particles/abilities/bebop/bebop_beam.vpcf"
	uiPath := "particles/ui/hud_warning.vpcf"
	hiddenPath := "particles/abilities/dynamo/dynamo_singularity.vpcf"
	worldPath := "particles/world/fire/fire_large.vpcf"
	skyPath := "particles/skybox/clouds_ambient.vpcf"

	beamHash := particles.ResourceHash(beamPath)
	uiHash := particles.ResourceHash(uiPath)
	hiddenHash := particles.ResourceHash(hiddenPath)
	worldHash := particles.ResourceHash(worldPath)
	skyHash := particles.ResourceHash(skyPath)
	unknownHash := uint64(0xdeadbeefcafebabe)

	names := particles.Names{
		beamHash:   beamPath,
		uiHash:     uiPath,
		hiddenHash: hiddenPath,
		worldHash:  worldPath,
		skyHash:    skyPath,
	}

	b := particles.NewBuilder()
	add := func(tick uint32, msg []byte, signon bool) {
		if err := b.Add(tick, msg, signon); err != nil {
			t.Fatal(err)
		}
	}

	// 1. Hero-attached ability beam created before span, active through span with moving CP1.
	add(80, createWithAttach(1, beamHash, 42, 4, "muzzle_fx"), false)
	add(90, updateTransformVec(1, 1, 100, 200, 50), false)
	add(110, updateTransformVec(1, 1, 150, 220, 60), false)
	add(130, updateTransformVec(1, 1, 200, 240, 70), false)
	add(150, particles.DestroyMsg(1, false), false)

	// 2. UI particle -> excluded.
	add(105, createWithAttach(2, uiHash, 42, 0, ""), false)
	// 3. Skybox particle -> excluded.
	add(105, createWithAttach(3, skyHash, 0xffffff, 0, ""), false)
	// 4. Hidden particle -> excluded by Filter.
	add(105, createWithAttach(4, hiddenHash, 42, 0, ""), false)
	// 5. Unknown hash -> excluded.
	add(105, createWithAttach(5, unknownHash, 42, 0, ""), false)
	// 6. Signon ambient particle -> excluded.
	add(0, createWithAttach(6, worldHash, 0xffffff, 0, ""), true)
	// 7. World fire active inside span with UpdateEntityPosition + UpdateParticleEnt offset.
	add(115, createWithAttach(7, worldHash, 0xffffff, 0, ""), false)
	add(115, updateEntityPos(7, 0xffffff, 500, -100, 32), false)
	add(120, updateEnt(7, 0, 99, 2, 1, 2, 3), false)
	// 8. Particle destroyed strictly before startTick -> excluded.
	add(10, createWithAttach(8, worldHash, 0xffffff, 0, ""), false)
	add(50, particles.DestroyMsg(8, true), false)

	ix := b.Build()
	flt := particles.NewFilter(false, []uint64{hiddenHash}, 0)

	res := ix.LiftSpan(100, 200, names, flt, nil, 64.0, 145, 450)
	if res.StartTick != 100 || res.EndTick != 200 {
		t.Fatalf("unexpected span bounds: %+v", res)
	}
	if len(res.Particles) != 2 {
		t.Fatalf("got %d particles, want 2: %+v", len(res.Particles), res.Particles)
	}

	// Ability particle attached to hero 42 should be prioritized first.
	p0 := res.Particles[0]
	if p0.Path != beamPath || p0.EntityHandle != 42 || p0.AttachmentName != "muzzle_fx" {
		t.Fatalf("unexpected p0: %+v", p0)
	}
	if len(p0.CpSamples) != 3 {
		t.Fatalf("expected 3 CP1 samples (pre-span clamped + 2 in-span), got %d: %+v", len(p0.CpSamples), p0.CpSamples)
	}
	if p0.CpSamples[0].Tick != 100 || p0.CpSamples[0].CP != 1 || p0.CpSamples[0].Pos != [3]float32{100, 200, 50} {
		t.Fatalf("unexpected pre-span clamped CP sample: %+v", p0.CpSamples[0])
	}

	p1 := res.Particles[1]
	if p1.Path != worldPath || p1.EntityHandle != 99 || p1.Offset != [3]float32{1, 2, 3} {
		t.Fatalf("unexpected p1: %+v", p1)
	}
	if len(p1.CpSamples) != 1 || p1.CpSamples[0].Pos != [3]float32{500, -100, 32} {
		t.Fatalf("unexpected p1 CP0 samples: %+v", p1.CpSamples)
	}
}

func TestDecodeFireBulletsAndTracerSpan(t *testing.T) {
	tracerPath := "particles/weapon_fx/haze/haze_tracer.vpcf"
	tracerHash := particles.ResourceHash(tracerPath)
	names := particles.Names{tracerHash: tracerPath}

	raw, err := (&protocol.CMsgFireBullets{
		Origin:        &protocol.CMsgVector{X: f32(10), Y: f32(20), Z: f32(64)},
		Angles:        &protocol.CMsgQAngle{X: f32(-2.5), Y: f32(90.0), Z: f32(0)},
		ShooterEntity: i32(101),
		MaxRange:      f32(2200),
		MuzzleNumber:  i32(2),
		TracerReplacement: &protocol.CMsgFireBullets_TracerAssignment{
			TracerResourceId: u64p(tracerHash),
		},
	}).MarshalVT()
	if err != nil {
		t.Fatal(err)
	}

	ev, err := particles.DecodeFireBullets(150, raw)
	if err != nil {
		t.Fatal(err)
	}
	if ev.Tick != 150 || ev.ShooterEntity != 101 || ev.TracerHash != tracerHash || ev.MaxRange != 2200 || ev.MuzzleNumber != 2 {
		t.Fatalf("decoded bullet mismatch: %+v", ev)
	}

	bullets := []particles.BulletEvent{
		{Tick: 90, Origin: [3]float32{0, 0, 0}, Angles: [3]float32{0, 0, 0}, ShooterEntity: 101},
		ev,
		{Tick: 180, Origin: [3]float32{30, 40, 64}, Angles: [3]float32{0, 180, 0}, ShooterEntity: 102, MaxRange: 1500},
		{Tick: 250, Origin: [3]float32{0, 0, 0}, Angles: [3]float32{0, 0, 0}, ShooterEntity: 101},
	}

	ix := particles.NewBuilder().Build()
	res := ix.LiftSpan(100, 200, names, particles.Filter{}, bullets, 64.0, 145, 450)
	if len(res.Tracers) != 2 {
		t.Fatalf("got %d tracers, want 2: %+v", len(res.Tracers), res.Tracers)
	}
	if res.Tracers[0].TracerPath != tracerPath || res.Tracers[0].ShooterEntity != 101 {
		t.Fatalf("unexpected first tracer: %+v", res.Tracers[0])
	}
	if res.Tracers[1].TracerPath != "" || res.Tracers[1].ShooterEntity != 102 {
		t.Fatalf("unexpected second tracer: %+v", res.Tracers[1])
	}

	// Verify max_tracers stride-sampling cap.
	many := make([]particles.BulletEvent, 600)
	for i := range many {
		many[i] = particles.BulletEvent{Tick: uint32(100 + i/6), Origin: [3]float32{float32(i), 0, 64}}
	}
	capped := ix.LiftSpan(100, 200, names, particles.Filter{}, many, 64.0, 145, 25)
	if len(capped.Tracers) != 25 {
		t.Fatalf("got %d capped tracers, want 25", len(capped.Tracers))
	}
	if capped.Tracers[0].Tick != 100 || capped.Tracers[24].Tick != many[599].Tick {
		t.Fatalf("stride sampling lost span endpoints: first=%d last=%d", capped.Tracers[0].Tick, capped.Tracers[24].Tick)
	}
}
