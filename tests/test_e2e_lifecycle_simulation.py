"""End-to-end Python <-> Shared-Memory lifecycle simulation tests.

Exercises real NativeBridge SHM buffers, real Controller lifecycle methods,
real Project save/load serialization, and real autosave recovery without
requiring a live Deadlock game process:

  (a) start_stage(custom_map=...) contract and wire publishing across 25+ SHM
      wire blocks (sandbox, lights, light mounts, custom mesh, rig, anim
      layers, anim timeline, dense anim, stage FX + ext + CP, constraints,
      camera cuts + timing, object picker, map edits, weather + lens + atmo +
      atmo ext, post-FX + optics, optical DOF, Wave-2 blocks, kill feed,
      physical shake, POV smooth, projectile follow v2, FX filter, demo
      workspace, cinema + shake keys, hero trails, confetti/particles flags,
      debug view, anim audio).
  (b) All 4 hot-switch transitions (Replay->Stage, Stage->Stage,
      Stage->Replay, Replay->Replay), asserting every SHM block returns to
      neutral/inactive and bridge._last_camera_cuts never leaks into the next
      world.
  (c) Timeout fail-closed behavior in _stop_active_world_for_switch (demo_stop)
      and _wait_hideout_ready (DOLLY_STAGE_READY).
  (d) Replay Lift cancellation, Deadlock-exit detection, PID-tokenized
      request/stop generation, bridge heartbeat/fault handling, Live Take
      truncated_by_limit propagation, and C++ native hardening invariants.
  (e) Full Stage & Replay project save -> reload round-trip verifying
      stage_map, exposure_pin, stage_map_events_paused, map_edits, weather,
      and autosave recovery.
"""
from __future__ import annotations

from dataclasses import replace
import json
from pathlib import Path
import struct
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest import mock

from dolly import (
    actor_look_wire,
    anim_layers,
    anim_timeline,
    autosave,
    camera_cuts,
    cinema,
    controller as ctrl_mod,
    custom_maps,
    custom_mesh_wire,
    demo_workspace_wire,
    dense_anim,
    dxr_sun_wire,
    editor_dof,
    editor_wire,
    follow_camera,
    fx_filter,
    hero_take_recorder as htr,
    killfeed_wire,
    light_mount_wire,
    map_edits,
    native_bridge as nb,
    object_model,
    object_wire,
    optical_dof,
    phys_shake_wire,
    post_fx,
    pov_smooth_wire,
    proj_follow_wire,
    replay_event_wire,
    replay_events,
    replay_lift,
    rig_pose,
    shot_timing,
    stage_constraints,
    stage_fx,
    stage_mode,
    wave2_wire,
    weather,
)
from dolly.console import ConsoleError
from dolly.path import CameraCut, Keyframe, Project, ShotCamera

ROOT = Path(__file__).resolve().parents[1]


class _SimulatedNativePeer:
    """Writes genuine seqlocked DLYSTAT1 and DLYSBXS1 blocks into SHM."""

    def __init__(self, buf: bytearray, game_pid: int = 42424) -> None:
        self.buf = buf
        self.game_pid = game_pid
        self.status_seq = 0
        self.sandbox_seq = 0
        self.frame_count = 200
        self.tick = 1200
        self.state_code = 5  # stopped
        self.error_code = 0
        self.message = b"Ready"
        self.demo_name = b"replays/match_a.dem"
        self.world_ready = True
        self.world_generation = 1
        self.loading_models = 0
        self.write_status(ack_command=0)
        self.write_sandbox_status()

    def current_control_command(self) -> int:
        hdr = nb.CONTROL.unpack_from(self.buf, 0)
        return int(hdr[3])

    def write_status(self, *, ack_command: int | None = None, state_code: int | None = None,
                     message: bytes | None = None) -> None:
        if ack_command is None:
            ack_command = self.current_control_command()
        if state_code is not None:
            self.state_code = state_code
        if message is not None:
            self.message = message
        self.status_seq += 2
        pose = (100.0, 200.0, 64.0, 0.0, 90.0, 0.0, 1.0)
        packed = nb.STATUS.pack(
            nb.STATUS_MAGIC,
            self.status_seq,
            nb.ABI,
            self.state_code,
            self.game_pid,
            ack_command,
            self.error_code,
            self.frame_count,
            10.0,
            10.0,
            0.0,
            self.tick,
            0,
            *pose,
            *pose,
            90.0,
            90.0,
            self.frame_count,
            self.message,
            self.demo_name,
            16.6,
            16.6,
            0,
            0,
            0,
            0.0,
        )
        self.buf[nb.CONTROL_BYTES:nb.CONTROL_BYTES + nb.STATUS.size] = packed

    def write_sandbox_status(self) -> None:
        self.sandbox_seq += 2
        packed = object_wire.SCENE_SANDBOX_STATUS.pack(
            object_wire.SCENE_SANDBOX_STATUS_MAGIC,
            self.sandbox_seq,
            object_wire.SCENE_SANDBOX_STATUS_ABI,
            1,  # available
            1 if self.world_ready else 0,
            0,  # spawned_props
            0,  # spawned_lights
            self.loading_models,
            0,  # failed_models
            0,  # pending_items
            0,  # rejected_rows
            self.world_generation,
            0,  # last_error
            self.frame_count,
            0,  # model_cache_entries
            0,  # last_owner_handle
            0,  # rigged_characters
            0x12345678,  # world_ptr
            b"",
        )
        off = object_wire.SCENE_SANDBOX_STATUS_OFFSET
        self.buf[off:off + object_wire.SCENE_SANDBOX_STATUS.size] = packed


class _AutoAckNativeBridge(nb.NativeBridge):
    """Real NativeBridge backed by bytearray(MAPPING_BYTES) with auto-ack peer."""

    def __init__(self, game_pid: int = 42424) -> None:
        self._raw_buf = bytearray(nb.MAPPING_BYTES)
        self.peer = _SimulatedNativePeer(self._raw_buf, game_pid=game_pid)
        super().__init__(
            self._raw_buf,
            token="e2e-lifecycle",
            editor_pid=9999,
            clock=time.monotonic,
            sleep=lambda _s: None,
            start_heartbeat=False,
        )
        self.bind_game(game_pid)

    def _publish(self, mode, payload=b"", *, increment=True):
        cmd = super()._publish(mode, payload, increment=increment)
        if mode == 0:
            self.peer.write_status(ack_command=cmd, state_code=5)
        elif mode in (1, 3, 4):
            self.peer.write_status(ack_command=cmd, state_code=2)
        elif mode == 2:
            self.peer.write_status(ack_command=cmd, state_code=3)
        return cmd


class _FakeProcess:
    def __init__(self, alive: bool = True) -> None:
        self._alive = alive

    def poll(self):
        return None if self._alive else 0


class _SimulatedLifecycleController(ctrl_mod.Controller):
    """Real Controller subclass with simulated console/process and real NativeBridge SHM."""

    def __init__(self, bridge: _AutoAckNativeBridge, *, stage_map=None, demo=None,
                 custom_map=None) -> None:
        super().__init__()
        self._bridge = bridge
        self._proc = _FakeProcess(alive=True)
        self._session = SimpleNamespace(
            process=self._proc,
            pid=bridge.game_pid,
            custom_map=custom_map,
            owns_console_port=lambda: True,
            restore_gameinfo=lambda: None,
            handoff_cleanup=lambda: None,
        )
        self._console = object()
        self._stage_map = stage_map
        self._demo = Path(demo) if demo else None
        self._native_active = True
        self._native_manual = False
        self._game_ui_visible = False
        self._fast_on = stage_map is None
        self._fast = SimpleNamespace(
            pause=lambda: self.log.append("fast.pause"),
            play=lambda rate=1.0: self.log.append(("fast.play", rate)),
            current=lambda: {"tick": 12000},
            settle_scrub=lambda paused=False: self.log.append(("fast.settle", paused)),
            seek=lambda tick, wait=True: self.log.append(("fast.seek", tick)),
        )
        self.log: list = []
        self.console_commands: list[str] = []
        self.demo_info_response: str | Exception = "Error - Not currently playing back a demo."
        self.hideout_ready_error: Exception | None = None
        self.current_player_hero: str = stage_mode.STAGE_HERO

    def _native_bridge(self):
        return self._bridge

    def _fast_active(self):
        return bool(self._fast_on)

    def _close_fast_replay(self):
        self._fast_on = False
        self.log.append("close_fast")

    def _release_replay_camera(self):
        self.log.append("release_replay_camera")

    def _request(self, command, timeout=4.0, allow_error=False):
        self.console_commands.append(command)
        if command == "demo_info":
            if isinstance(self.demo_info_response, Exception):
                raise self.demo_info_response
            return self.demo_info_response
        if command == "echo DOLLY_STAGE_READY":
            if self.hideout_ready_error is not None:
                raise self.hideout_ready_error
            return "DOLLY_STAGE_READY"
        if command.startswith("map "):
            self._bridge.peer.world_generation += 1
            self._bridge.peer.frame_count += 120
            self._bridge.peer.world_ready = True
            self._bridge.peer.write_status()
            self._bridge.peer.write_sandbox_status()
            return ""
        if command == stage_mode.STAGE_PLAYER_QUERY:
            return f"Entity 'player' : '{self.current_player_hero}'"
        if any(k in command for k in stage_mode.NPC_OFF_CVARS) and " " not in command.split(";")[0]:
            return "\n".join(f"{k} = 1" for k in stage_mode.NPC_OFF_CVARS)
        if any(k in command for k in stage_mode.STAGE_QUIET_CVARS) and " " not in command.split(";")[0]:
            return "\n".join(f"{k} = 1" for k in stage_mode.STAGE_QUIET_CVARS)
        return ""

    def _finish_replay_startup(self, bridge, initial_frame, cancel_event):
        self.log.append(("finish_replay_startup", str(self._demo)))
        self._fast_on = True

    def _reassert_session_look_cvars(self, include_heavy=False, best_effort=True):
        self.log.append("reassert_look")

    def probe(self):
        self.log.append(("probe", self._stage_map, str(self._demo) if self._demo else None))
        return {}


def _build_rich_project(*, stage_map: str = "dl_midtown", session_mode: str = "stage") -> Project:
    """Build a validated Project exercising every major Stage/Replay feature."""
    bone_key = rig_pose.key_text(rig_pose.bone_key("arm_lower_L"))
    hero = object_model.PlacedObject(
        library_id="stock_prop",
        model="models/heroes_wip/abrams/abrams.vmdl_c",
        position=[100.0, 200.0, 64.0],
        angles=[0.0, 90.0, 0.0],
        scale=1.0,
        kind="prop",
        name="Abrams",
        uid=10,
        rig_pose={"preset": "idle", "bones": {bone_key: [25.0, -10.0, 5.0]}},
    )
    mesh = object_model.PlacedObject(
        library_id="custom_mesh",
        model="",
        position=[240.0, 180.0, 48.0],
        angles=[5.0, 45.0, 0.0],
        scale=1.25,
        kind="custom_mesh",
        name="Custom Crate",
        uid=11,
        mesh_path="C:/tmp/crate_custom.glb",
        mesh_shader="lit_npr",
        mesh_emissive=0.5,
        mesh_emissive_color=[1.0, 0.4, 0.1],
    )
    light = object_model.PlacedObject(
        library_id="spot_light",
        position=[150.0, 150.0, 180.0],
        angles=[35.0, 120.0, 0.0],
        kind="light",
        name="Key Spot",
        light_type="spot",
        color=[1.0, 0.9, 0.75],
        intensity=5.0,
        radius=900.0,
        softness=0.5,
        volumetric_fog=True,
        luminaire_scale=1.5,
        uid=12,
        mount_mode="chase",
        mount_target_uid=10,
        mount_anchor="chest",
        mount_offset=[0.0, 60.0, 80.0],
        isolation_mode="specific_hero",
        isolation_target_uid=10,
        beam_haze=True,
        beam_haze_intensity=0.8,
    )

    tl: dict = {}
    tl, _ = anim_timeline.capture_move(
        tl, 10, 0.0, {"position": [100.0, 200.0, 64.0], "angles": [0.0, 90.0, 0.0], "scale": 1.0, "visible": True}
    )
    tl, _ = anim_timeline.capture_move(
        tl, 10, 2.0, {"position": [220.0, 240.0, 64.0], "angles": [0.0, 120.0, 0.0], "scale": 1.0, "visible": True}
    )
    cues: list[dict] = []
    for idx in range(36):
        cues, _ = stage_fx.add_cue(
            cues,
            f"particles/abilities/haze/fx_{idx:02d}.vpcf",
            start_s=idx * 0.05,
            duration_s=0.5,
            position=(float(idx * 5), 0.0, 64.0),
        )
    cues[0]["cp_tracks"] = {
        "0": {"keys": [{"t": 0.0, "value": [10.0, 20.0, 30.0]}, {"t": 0.5, "value": [50.0, 60.0, 70.0]}]}
    }
    constraints, _ = stage_constraints.add_constraint(
        [],
        slave_uid=11,
        target_uid=10,
        kind="parent",
        target_anchor="origin",
        influence=0.9,
        maintain_offset=True,
        offset_pos=(10.0, 0.0, 0.0),
    )
    dense_stream = dense_anim.build_stream_from_poses(
        10,
        [
            (0.0, {"preset": "idle", "bones": {bone_key: [10.0, 0.0, 0.0]}}),
            (0.5, {"preset": "idle", "bones": {bone_key: [45.0, 0.0, 0.0]}}),
        ],
        fps=30.0,
    )
    tl = dict(tl)
    tl["fx"] = cues
    tl["constraints"] = constraints
    tl["dense_streams"] = [dense_stream]
    tl["layers"], _ = anim_layers.add_layer([], 10, name="Recoil", mode="additive")
    tl = anim_timeline.validate(tl)

    me_state = map_edits.MAP_EDITS_DEFAULT
    me_state = me_state.select_or_touch((100.0, 200.0, 32.0), (48.0, 48.0, 64.0), label="StreetCrate")
    uid1 = me_state.rows[0].uid
    me_state = me_state.set_hidden(uid1, True)
    me_state = me_state.toggle_lamp_mute((320.0, -80.0, 96.0), 420.0, label="LampPost")
    me_state = replace(me_state, invert_map=True, map_name=stage_map or "dl_midtown").normalized()

    w = weather.WeatherSettings(
        preset="rain_storm",
        intensity=1.4,
        lens_rain=True,
        wet_ground=0.65,
        fog_alpha=0.45,
        fog_color=(0.35, 0.45, 0.6),
        fog_start=120.0,
        fog_end=2600.0,
        sky="midnight_moon",
        sky_exposure=1.3,
        sky_tint=(0.8, 0.85, 1.0),
    )
    pfx = post_fx.PostFx(
        lut_enabled=True,
        lut_intensity=0.8,
        halation_enabled=True,
        halation_amount=0.6,
        flare_enabled=True,
        warp_mode="fisheye",
        grain_enabled=True,
        vignette_enabled=True,
        moustache_enabled=True,
        warp_k1=-0.12,
        glass_edge_enabled=True,
        edge_ca=0.4,
    )
    proj = Project(
        name="E2E Lifecycle Shot",
        stage_map=stage_map,
        session_mode=session_mode,
        exposure_pin=1.75,
        stage_map_events_paused=(session_mode == "stage"),
        keyframes=[
            Keyframe(time=0.0, x=0.0, y=0.0, z=120.0, pitch=5.0, yaw=45.0, roll=0.0, fov=75.0),
            Keyframe(time=3.0, x=240.0, y=100.0, z=140.0, pitch=8.0, yaw=95.0, roll=2.0, fov=65.0),
        ],
        cameras=[
            ShotCamera(id=0, name="Cam A", keyframes=[]),
            ShotCamera(
                id=1,
                name="Cam B",
                keyframes=[
                    Keyframe(time=0.0, x=300.0, y=-150.0, z=180.0, pitch=12.0, yaw=135.0, roll=0.0, fov=50.0),
                    Keyframe(time=3.0, x=320.0, y=-120.0, z=170.0, pitch=10.0, yaw=145.0, roll=0.0, fov=55.0),
                ],
            ),
        ],
        camera_cuts=[
            CameraCut(cam_id=0, start_s=0.0, duration_s=1.5),
            CameraCut(cam_id=1, start_s=1.5, duration_s=1.5),
        ],
        objects=[hero, mesh, light],
        anim_timeline=tl,
        weather=w,
        post_fx=pfx,
        optical_dof=optical_dof.OpticalDof(enabled=True, aperture_fstop=2.0, focal_length_mm=85.0),
        kill_feed=killfeed_wire.KillFeedConfig(enabled=True, projectile_follow=True, max_rows=4),
        physical_shake=phys_shake_wire.PhysicalShakeConfig(enabled=True, physical_mode=True, amount=0.7),
        pov_smoothing=pov_smooth_wire.PovSmoothConfig(enabled=True, amount=0.65, lookahead_ms=140.0),
        proj_follow_v2=proj_follow_wire.ProjFollowV2Settings(
            slot_mask=7, attach_aiming=True, aiming_fov=55.0, invert_map=True
        ),
        map_edits=me_state,
        actor_look=actor_look_wire.ActorLookConfig(
            overrides=(actor_look_wire.preset_override(actor_look_wire.PRESET_CEL_NPR, uid=10),)
        ),
        dxr_sun=dxr_sun_wire.preset_config(dxr_sun_wire.PRESET_GOLDEN, enabled=True),
        fx_filter=fx_filter.FxFilter(hide_all=True),
        cinema=cinema.CinemaSettings(look_at_uid=10, focus_uid=10, shake_preset="handheld", shake_intensity=0.8),
        confetti_enabled=True,
    )
    proj.validate()
    return proj


def _publish_all_shm_blocks(bridge: _AutoAckNativeBridge, project: Project) -> None:
    """Publish active non-default state across all 25+ SHM wire blocks."""
    bridge.configure_scene_sandbox(
        project.objects,
        active=True,
        selected=0,
        anim=project.anim_timeline,
        anim_playhead=0.5,
        cameras=project,
    )
    bridge.configure_object_picker(project.objects, active=True, preview=True, selected=0)
    bridge.configure_map_edits(project.map_edits)
    bridge.set_weather(project.weather, start_tick=1200)
    bridge.set_weather_map(project.stage_map or "dl_midtown")
    bridge.set_particles(True, 320.0, True, "confetti", 2.0)
    bridge.set_hero_trails("C:/tmp/trails.bin", 1.0, 4.0, "match_a.dem")
    bridge.configure_post_fx(project.post_fx)
    bridge.configure_optical_dof(project.optical_dof)
    bridge.configure_wave2_post_fx({"anamorphic_squeeze": 1.33, "grade_gain": 1.15})
    bridge.configure_wave2_camera({"clip_guard": True, "clip_margin": 12.0})
    bridge.configure_wave2_shader_curves(
        [{"shader": "Bloom", "param": "Intensity", "keys": [(0.0, 0.5), (1.0, 1.2)]}]
    )
    bridge.configure_wave2_cut_attach({0: {"enabled": True, "target_handle": 1001, "role_id": 1}})
    bridge.configure_killfeed(project.kill_feed, followed_userid=7, followed_team=2)
    bridge.configure_phys_shake(project.physical_shake)
    bridge.configure_pov_smooth(project.pov_smoothing)
    bridge.configure_proj_follow_v2(project.proj_follow_v2)
    bridge.configure_actor_look(project.actor_look)
    bridge.configure_dxr_sun(project.dxr_sun)
    bridge.configure_fx_filter((), project.fx_filter, available=True, stage=True, revision=3, tick=1200)
    bridge.configure_demo_workspace(flags=1, in_tick=1000, out_tick=2000)
    bridge.configure_cinema(project.cinema)
    bridge.configure_anim_audio({"name": "track.wav", "has_audio": True, "duration_s": 5.0})
    bridge.configure_editor_debug_view(2, available=True, exposure_pin=1.75)
    bridge.configure_replay_events(
        replay_events.KillIndex(
            status=2,
            total_ticks=4000,
            kills=((1200, 1, 2),),
            players=((1, "Abrams"), (2, "Haze")),
            message="1 player kills, 1 deaths in this replay",
        )
    )
    bridge.configure_editor_follow(
        follow_camera.FollowSettings(distance=180.0, shoulder=40.0, height=12.0, custom_offsets=True),
        available=True,
        active=True,
        pending=True,
        show_hud=True,
    )
    bridge.configure_editor_dof(
        (1.0, 1.0, 50.0, 100.0, 500.0, 1000.0, 1.0, 2.0, 0.5, 0.25, 0.1),
        enabled=True,
    )
    bridge.configure_editor_citadel_dof(1.8, 450.0, available=True, enabled=True)


def _read_shm_snapshot(buf: bytearray, bridge: _AutoAckNativeBridge) -> dict:
    """Unpack every major SHM wire block directly from the raw shared-memory bytes."""
    ctrl_hdr = nb.CONTROL.unpack_from(buf, 0)
    ctrl_flags = int(ctrl_hdr[8])
    sb_len = len(object_wire.pack_sandbox(0, []))
    lgt_ext_len = len(object_wire.pack_light_ext(0, []))
    lgt_mnt_len = len(light_mount_wire.pack_light_mounts([], sequence=0))
    cmesh_len = len(custom_mesh_wire.pack_custom_meshes([], sequence=0))
    rig_len = len(object_wire.pack_rig(0, []))
    cnm_len = len(cinema.pack(0, cinema.CINEMA_DEFAULT))
    sb = object_wire.unpack_sandbox(
        bytes(buf[object_wire.SCENE_SANDBOX_OFFSET:object_wire.SCENE_SANDBOX_OFFSET + sb_len])
    )
    lgt_ext = object_wire.unpack_light_ext(
        bytes(buf[object_wire.SCENE_LIGHT_EXT_OFFSET:object_wire.SCENE_LIGHT_EXT_OFFSET + lgt_ext_len])
    )
    lgt_mnt = light_mount_wire.unpack_light_mounts(
        bytes(buf[light_mount_wire.OFFSET:light_mount_wire.OFFSET + lgt_mnt_len])
    )
    cmesh = custom_mesh_wire.unpack_custom_meshes(
        bytes(buf[custom_mesh_wire.OFFSET:custom_mesh_wire.OFFSET + cmesh_len])
    )
    rig_blk = object_wire.unpack_rig(
        bytes(buf[object_wire.SCENE_RIG_OFFSET:object_wire.SCENE_RIG_OFFSET + rig_len])
    )
    layers_blk = anim_layers.unpack(
        bytes(buf[object_wire.SCENE_ANIM_LAYERS_OFFSET:object_wire.SCENE_ANIM_LAYERS_OFFSET + object_wire.SCENE_ANIM_LAYERS_PAGE_BYTES])
    )
    fx_base = stage_fx.unpack(bytes(buf[stage_fx.FX_OFFSET:stage_fx.FX_OFFSET + stage_fx.BLOCK_BYTES]))
    fx_ext = stage_fx.unpack_ext(bytes(buf[stage_fx.EXT_OFFSET:stage_fx.EXT_OFFSET + stage_fx.EXT_BLOCK_BYTES]))
    fx_cp = stage_fx.unpack_cp(bytes(buf[stage_fx.CP_OFFSET:stage_fx.CP_OFFSET + stage_fx.CP_BLOCK_BYTES]))
    con_blk = stage_constraints.unpack(
        bytes(buf[stage_constraints.OFFSET:stage_constraints.OFFSET + stage_constraints.BLOCK_BYTES])
    )
    cuts_blk = camera_cuts.unpack(bytes(buf[camera_cuts.CUTS_OFFSET:camera_cuts.CUTS_OFFSET + camera_cuts.BLOCK_BYTES]))
    tme_blk = shot_timing.unpack(bytes(buf[shot_timing.WIRE_OFFSET:shot_timing.WIRE_OFFSET + shot_timing.BLOCK_BYTES]))
    me_blk = map_edits.unpack_map_edit_wire(buf[map_edits.OFFSET:map_edits.OFFSET + map_edits.WIRE_SIZE])
    w_raw = struct.unpack_from(weather.WIRE_FORMAT, buf, nb.WEATHER_OFFSET)
    lens_raw = struct.unpack_from(weather.LENS_WIRE_FORMAT, buf, nb.LENS_WIRE_OFFSET)
    atmo_raw = struct.unpack_from(weather.ATMO_WIRE_FORMAT, buf, nb.ATMO_WIRE_OFFSET)
    trails_raw = struct.unpack_from(weather.TRAILS_WIRE_FORMAT, buf, nb.TRAILS_WIRE_OFFSET)
    pfx_blk = post_fx.unpack_wire(bytes(buf[post_fx.WIRE_OFFSET:post_fx.WIRE_OFFSET + post_fx.WIRE.size]))
    pfx_opt = post_fx.unpack_optics_wire(
        bytes(buf[post_fx.OPTICS_WIRE_OFFSET:post_fx.OPTICS_WIRE_OFFSET + post_fx.OPTICS_WIRE.size])
    )
    odof_blk = optical_dof.OpticalDof.unpack_wire(
        bytes(buf[optical_dof.WIRE_OFFSET:optical_dof.WIRE_OFFSET + optical_dof.WIRE_STRUCT.size])
    )
    kf_blk = killfeed_wire.unpack(bytes(buf[killfeed_wire.OFFSET:killfeed_wire.OFFSET + killfeed_wire.WIRE_STRUCT.size]))
    shk_blk = phys_shake_wire.unpack(bytes(buf[phys_shake_wire.OFFSET:phys_shake_wire.OFFSET + phys_shake_wire.WIRE_BYTES]))
    pov_blk = pov_smooth_wire.unpack(bytes(buf[pov_smooth_wire.OFFSET:pov_smooth_wire.OFFSET + pov_smooth_wire.WIRE_BYTES]))
    prj_blk = proj_follow_wire.unpack_proj_follow_v2(
        buf[proj_follow_wire.OFFSET:proj_follow_wire.OFFSET + proj_follow_wire.WIRE_SIZE]
    )
    al_blk = actor_look_wire.unpack(
        bytes(buf[actor_look_wire.OFFSET:actor_look_wire.OFFSET + actor_look_wire.BLOCK_BYTES])
    )
    dxr_blk = dxr_sun_wire.unpack(
        bytes(buf[dxr_sun_wire.OFFSET:dxr_sun_wire.OFFSET + dxr_sun_wire.WIRE_BYTES])
    )
    fxf_blk = fx_filter.unpack(bytes(buf[fx_filter.WIRE_OFFSET:fx_filter.WIRE_OFFSET + fx_filter.BLOCK_BYTES]))
    dws_blk = demo_workspace_wire.unpack(
        bytes(buf[demo_workspace_wire.WIRE_OFFSET:demo_workspace_wire.WIRE_OFFSET + demo_workspace_wire.BLOCK_BYTES])
    )
    cnm_blk = cinema.unpack(bytes(buf[cinema.CINEMA_OFFSET:cinema.CINEMA_OFFSET + cnm_len]))
    dbg_raw = editor_wire.DEBUG_VIEW_CONFIG.unpack_from(buf, editor_wire.DEBUG_VIEW_OFFSET)
    re_raw = replay_event_wire.HEADER.unpack_from(buf, replay_event_wire.OFFSET)
    fl_raw = editor_wire.FOLLOW_CONFIG.unpack_from(buf, editor_wire.FOLLOW_OFFSET)
    dof_raw = editor_wire.DOF_CONFIG.unpack_from(buf, editor_wire.DOF_OFFSET)
    cdof_raw = editor_wire.CITADEL_DOF.unpack_from(buf, editor_wire.CITADEL_DOF_OFFSET)
    w2_cut = wave2_wire.unpack_cut_attach(
        bytes(buf[wave2_wire.CUT_ATTACH_OFFSET:wave2_wire.CUT_ATTACH_OFFSET + wave2_wire.CUT_ATTACH_BYTES])
    )
    w2_shc = wave2_wire.unpack_shader_curves(
        bytes(buf[wave2_wire.SHADER_CURVES_OFFSET:wave2_wire.SHADER_CURVES_OFFSET + wave2_wire.SHADER_CURVES_BYTES])
    )
    return {
        "confetti_enabled": bool(ctrl_flags & nb.CONFETTI_FLAG),
        "sandbox_active": bool(sb and sb["active"]),
        "sandbox_objects": int(sb["count"]) if sb else 0,
        "light_ext_count": len(lgt_ext["rows"]) if lgt_ext else 0,
        "light_mount_count": len(lgt_mnt["rows"]) if lgt_mnt else 0,
        "custom_mesh_count": len(cmesh["rows"]) if cmesh else 0,
        "rig_count": len(rig_blk["poses"]) if rig_blk else 0,
        "anim_layers_count": len(layers_blk["layers"]) if layers_blk else 0,
        "dense_anim_active": bridge._dense_anim_key is not None,
        "stage_fx_base_count": len(fx_base["cues"]) if fx_base else 0,
        "stage_fx_ext_count": len(fx_ext["cues"]) if fx_ext else 0,
        "stage_fx_cp_tracks": len(fx_cp["tracks"]) if fx_cp else 0,
        "constraints_count": len(con_blk[1]) if con_blk else 0,
        "camera_cuts_count": len(cuts_blk["cuts"]) if cuts_blk else 0,
        "timing_cuts_count": len(tme_blk["blends"]) if tme_blk else 0,
        "last_camera_cuts": bridge._last_camera_cuts,
        "map_edits_rows": len(me_blk["state"].rows) if me_blk and me_blk.get("state") else 0,
        "map_edits_invert": bool(me_blk and me_blk.get("state") and me_blk["state"].invert_map),
        "weather_preset": int(w_raw[3]),
        "weather_map": w_raw[12].split(b"\0", 1)[0].decode("ascii", errors="ignore"),
        "lens_rain_flags": int(lens_raw[3]),
        "atmo_flags": int(atmo_raw[3]),
        "trails_store": trails_raw[7].split(b"\0", 1)[0].decode("utf-8", errors="ignore"),
        "post_fx_lut": bool(pfx_blk and pfx_blk[0].lut_enabled),
        "post_fx_optics_moustache": bool(pfx_opt and pfx_opt.get("moustache_enabled")),
        "optical_dof_enabled": bool(odof_blk.enabled),
        "killfeed_enabled": bool(kf_blk and kf_blk["config"].enabled),
        "phys_shake_enabled": bool(shk_blk and shk_blk.enabled),
        "pov_smooth_enabled": bool(pov_blk and pov_blk.enabled),
        "proj_follow_aiming": bool(prj_blk and prj_blk["settings"].attach_aiming),
        "proj_follow_invert": bool(prj_blk and prj_blk["settings"].invert_map),
        "actor_look_count": len(al_blk.overrides),
        "actor_look_active": bool(al_blk.active),
        "dxr_sun_enabled": bool(dxr_blk.enabled),
        "fx_filter_hide_all": bool(fxf_blk and (int(fxf_blk.get("flags", 0)) & fx_filter.FLAG_HIDE_ALL)),
        "demo_ws_loop": bool(dws_blk and dws_blk.get("in_tick") is not None),
        "cinema_look_uid": int(cnm_blk.look_at_uid) if cnm_blk else 0,
        "debug_view_index": int(dbg_raw[3]),
        "replay_events_status": int(re_raw[3]),
        "replay_events_kills": int(re_raw[4]),
        "replay_events_players": int(re_raw[5]),
        "follow_flags": int(fl_raw[3]),
        "follow_options": int(fl_raw[4]),
        "editor_dof_enabled": bool(dof_raw[3]),
        "citadel_dof_available": bool(cdof_raw[3]),
        "citadel_dof_enabled": bool(cdof_raw[4]),
        "wave2_cut_attach_count": len(w2_cut),
        "wave2_shader_curves_count": len(w2_shc),
    }


class E2ELifecycleSimulationTests(unittest.TestCase):
    def _make_demo(self, root: Path, name: str) -> Path:
        p = root / name
        p.write_bytes(b"PBDEMS2\0" + b"\0" * 64)
        return p

    # (a) start_stage(custom_map=...) contract and wire publishing across all 20+ SHM blocks.
    def test_start_stage_custom_map_contract_and_all_shm_blocks(self) -> None:
        bridge = _AutoAckNativeBridge(game_pid=42424)
        try:
            with tempfile.TemporaryDirectory() as td:
                vpk = Path(td) / "greenscreen_arena.vpk"
                vpk.write_bytes(b"VPK\0")
                custom_spec = custom_maps.CustomMapSpec(
                    map_name="greenscreen_arena",
                    source_path=vpk,
                    format_kind="single_vpk",
                    shard_paths=(vpk,),
                    weather_supported=True,
                    weather_note="",
                )
                ctrl = _SimulatedLifecycleController(bridge, stage_map=None)
                ctrl._session = None
                launch_calls: list[dict] = []

                def _fake_launch(game_path, demo, protocol, *, native=False, launch_options="",
                                 allow_mod_overrides=False, stage=None, **options):
                    launch_calls.append({"stage": stage, "options": options, "native": native})
                    ctrl._stage_map = stage
                    ctrl._session = SimpleNamespace(
                        process=ctrl._proc,
                        pid=bridge.game_pid,
                        custom_map={"map_name": stage},
                        owns_console_port=lambda: True,
                        restore_gameinfo=lambda: None,
                        handoff_cleanup=lambda: None,
                    )

                ctrl.launch = _fake_launch
                ctrl.connect = lambda: True
                ctrl._automatic_hideout_check = lambda _f: {"ok": True}
                ctrl.initialize_unlocker = lambda: None
                ctrl._wait_dashboard_preload = lambda _f, _ce: None
                ctrl._apply_default_scene_appearance = lambda: None
                ctrl.toggle_console = lambda _v: None
                ctrl._record_native_renderer = lambda: None

                with mock.patch.object(stage_mode, "STAGE_NPC_CLEAR_SETTLE_SECONDS", 0.0):
                    st = ctrl.start_stage(
                        "C:/Deadlock/game/bin/win64/deadlock.exe",
                        stage_map=None,
                        custom_map=custom_spec,
                    )

                self.assertEqual(len(launch_calls), 1)
                self.assertEqual(launch_calls[0]["stage"], "greenscreen_arena")
                self.assertIs(launch_calls[0]["options"]["custom_map"], custom_spec)
                self.assertIn("map greenscreen_arena", ctrl.console_commands)
                self.assertIn("sv_cheats 1", ctrl.console_commands)
                self.assertEqual(st.get("startup_stage"), "editing_ready")
                # Weather map was published into SHM for the mounted custom map.
                w_hdr = struct.unpack_from(weather.WIRE_FORMAT, bridge._raw_buf, nb.WEATHER_OFFSET)
                self.assertEqual(w_hdr[12].split(b"\0", 1)[0].decode("ascii"), "greenscreen_arena")

                # Reject native=False on start_stage.
                with self.assertRaises(ValueError):
                    ctrl.start_stage("C:/Deadlock/game/bin/win64/deadlock.exe", "dl_midtown", native=False)

                # Publish all 25+ SHM wire blocks from a rich Stage project and verify raw SHM bytes.
                project = _build_rich_project(stage_map="greenscreen_arena", session_mode="stage")
                _publish_all_shm_blocks(bridge, project)
                snap = _read_shm_snapshot(bridge._raw_buf, bridge)
                self.assertTrue(snap["confetti_enabled"])
                self.assertTrue(snap["sandbox_active"])
                self.assertEqual(snap["sandbox_objects"], 3)
                self.assertGreaterEqual(snap["light_ext_count"], 1)
                self.assertEqual(snap["light_mount_count"], 1)
                self.assertEqual(snap["custom_mesh_count"], 1)
                self.assertGreaterEqual(snap["rig_count"], 1)
                self.assertEqual(snap["anim_layers_count"], 1)
                self.assertTrue(snap["dense_anim_active"])
                self.assertEqual(snap["stage_fx_base_count"], 32)
                self.assertEqual(snap["stage_fx_ext_count"], 4)
                self.assertGreaterEqual(snap["stage_fx_cp_tracks"], 1)
                self.assertEqual(snap["constraints_count"], 1)
                self.assertEqual(snap["camera_cuts_count"], 2)
                self.assertIs(snap["last_camera_cuts"], project)
                self.assertEqual(snap["map_edits_rows"], 2)
                self.assertTrue(snap["map_edits_invert"])
                self.assertGreater(snap["weather_preset"], 0)
                self.assertEqual(snap["weather_map"], "greenscreen_arena")
                self.assertGreater(snap["lens_rain_flags"], 0)
                self.assertGreater(snap["atmo_flags"], 0)
                self.assertEqual(snap["trails_store"], "C:/tmp/trails.bin")
                self.assertTrue(snap["post_fx_lut"])
                self.assertTrue(snap["post_fx_optics_moustache"])
                self.assertTrue(snap["optical_dof_enabled"])
                self.assertTrue(snap["killfeed_enabled"])
                self.assertTrue(snap["phys_shake_enabled"])
                self.assertTrue(snap["pov_smooth_enabled"])
                self.assertTrue(snap["proj_follow_aiming"])
                self.assertTrue(snap["proj_follow_invert"])
                self.assertEqual(snap["actor_look_count"], 1)
                self.assertTrue(snap["actor_look_active"])
                self.assertTrue(snap["dxr_sun_enabled"])
                self.assertTrue(snap["fx_filter_hide_all"])
                self.assertTrue(snap["demo_ws_loop"])
                self.assertEqual(snap["cinema_look_uid"], 10)
                self.assertEqual(snap["debug_view_index"], 2)
                self.assertEqual(snap["replay_events_status"], 2)
                self.assertEqual(snap["replay_events_kills"], 1)
                self.assertEqual(snap["replay_events_players"], 2)
                self.assertGreater(snap["follow_flags"], 0)
                self.assertGreater(snap["follow_options"], 0)
                self.assertTrue(snap["editor_dof_enabled"])
                self.assertTrue(snap["citadel_dof_available"])
                self.assertTrue(snap["citadel_dof_enabled"])
                self.assertEqual(snap["wave2_cut_attach_count"], 1)
                self.assertEqual(snap["wave2_shader_curves_count"], 1)
        finally:
            bridge.close()

    # (b) All 4 hot-switch transitions reset EVERY SHM block and clear _last_camera_cuts.
    def test_four_way_hotswitch_resets_all_shm_blocks_and_prevents_camera_cut_leak(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            demo_a = self._make_demo(root, "match_a.dem")
            demo_b = self._make_demo(root, "match_b.dem")

            transitions = [
                ("Replay->Stage", None, demo_a, "stage", None, "dl_midtown"),
                ("Stage->Stage", "dl_midtown", None, "stage", None, "dl_hideout"),
                ("Stage->Replay", "dl_midtown", None, "replay", demo_a, "dl_midtown"),
                ("Replay->Replay", None, demo_a, "replay", demo_b, "dl_midtown"),
            ]
            for label, init_stage, init_demo, target_mode, target_demo, target_map in transitions:
                with self.subTest(transition=label):
                    bridge = _AutoAckNativeBridge(game_pid=42424)
                    try:
                        ctrl = _SimulatedLifecycleController(
                            bridge, stage_map=init_stage, demo=init_demo
                        )
                        rich = _build_rich_project(
                            stage_map=init_stage or "dl_midtown",
                            session_mode="stage" if init_stage else "replay",
                        )
                        _publish_all_shm_blocks(bridge, rich)
                        before = _read_shm_snapshot(bridge._raw_buf, bridge)
                        self.assertTrue(before["sandbox_active"])
                        self.assertEqual(before["camera_cuts_count"], 2)
                        self.assertIs(before["last_camera_cuts"], rich)

                        with mock.patch.object(stage_mode, "STAGE_NPC_CLEAR_SETTLE_SECONDS", 0.0):
                            ctrl.switch_session_for_shot(
                                target_mode,
                                demo_path=target_demo,
                                stage_map=target_map,
                            )

                        after = _read_shm_snapshot(bridge._raw_buf, bridge)
                        self.assertFalse(after["confetti_enabled"], label)
                        self.assertFalse(after["sandbox_active"], label)
                        self.assertEqual(after["sandbox_objects"], 0, label)
                        self.assertEqual(after["light_ext_count"], 0, label)
                        self.assertEqual(after["light_mount_count"], 0, label)
                        self.assertEqual(after["custom_mesh_count"], 0, label)
                        self.assertEqual(after["rig_count"], 0, label)
                        self.assertEqual(after["anim_layers_count"], 0, label)
                        self.assertFalse(after["dense_anim_active"], label)
                        self.assertEqual(after["stage_fx_base_count"], 0, label)
                        self.assertEqual(after["stage_fx_ext_count"], 0, label)
                        self.assertEqual(after["stage_fx_cp_tracks"], 0, label)
                        self.assertEqual(after["constraints_count"], 0, label)
                        self.assertEqual(after["camera_cuts_count"], 0, label)
                        self.assertIsNone(after["last_camera_cuts"], label)
                        self.assertEqual(after["map_edits_rows"], 0, label)
                        self.assertFalse(after["map_edits_invert"], label)
                        self.assertEqual(after["weather_preset"], 0, label)
                        self.assertEqual(after["lens_rain_flags"], 0, label)
                        self.assertEqual(after["atmo_flags"], 0, label)
                        self.assertEqual(after["trails_store"], "", label)
                        self.assertFalse(after["post_fx_lut"], label)
                        self.assertFalse(after["post_fx_optics_moustache"], label)
                        self.assertFalse(after["optical_dof_enabled"], label)
                        self.assertFalse(after["killfeed_enabled"], label)
                        self.assertFalse(after["phys_shake_enabled"], label)
                        self.assertFalse(after["pov_smooth_enabled"], label)
                        self.assertFalse(after["proj_follow_aiming"], label)
                        self.assertFalse(after["proj_follow_invert"], label)
                        self.assertEqual(after["actor_look_count"], 0, label)
                        self.assertFalse(after["actor_look_active"], label)
                        self.assertFalse(after["dxr_sun_enabled"], label)
                        self.assertFalse(after["fx_filter_hide_all"], label)
                        self.assertFalse(after["demo_ws_loop"], label)
                        self.assertEqual(after["cinema_look_uid"], 0, label)
                        self.assertEqual(after["debug_view_index"], 0, label)
                        self.assertEqual(after["replay_events_status"], 0, label)
                        self.assertEqual(after["replay_events_kills"], 0, label)
                        self.assertEqual(after["replay_events_players"], 0, label)
                        self.assertEqual(after["follow_flags"], 0, label)
                        self.assertEqual(after["follow_options"], 0, label)
                        self.assertFalse(after["editor_dof_enabled"], label)
                        self.assertFalse(after["citadel_dof_available"], label)
                        self.assertFalse(after["citadel_dof_enabled"], label)
                        self.assertEqual(after["wave2_cut_attach_count"], 0, label)
                        self.assertEqual(after["wave2_shader_curves_count"], 0, label)
                        if target_mode == "stage":
                            self.assertEqual(after["weather_map"], target_map, label)
                        else:
                            self.assertEqual(after["weather_map"], "", label)

                        # Subsequent configure_scene_sandbox call omitting cameras= must NOT re-publish stale cuts.
                        bridge.configure_scene_sandbox([], active=True)
                        recheck = _read_shm_snapshot(bridge._raw_buf, bridge)
                        self.assertEqual(recheck["camera_cuts_count"], 0, label)
                        self.assertIsNone(recheck["last_camera_cuts"], label)
                    finally:
                        bridge.close()

            # Same-demo Replay->Replay and same-map Stage->Stage reuse fast paths must also clear
            # cached camera cuts so stale cuts never bleed into the reused world.
            fast_paths = [
                ("Replay->Replay same demo", None, demo_a, "replay", demo_a, "dl_midtown"),
                ("Stage->Stage same map", "dl_midtown", None, "stage", None, "dl_midtown"),
            ]
            for label, init_stage, init_demo, target_mode, target_demo, target_map in fast_paths:
                with self.subTest(transition=label):
                    bridge = _AutoAckNativeBridge(game_pid=42424)
                    try:
                        ctrl = _SimulatedLifecycleController(
                            bridge, stage_map=init_stage, demo=init_demo
                        )
                        rich = _build_rich_project(
                            stage_map=init_stage or "dl_midtown",
                            session_mode="stage" if init_stage else "replay",
                        )
                        _publish_all_shm_blocks(bridge, rich)
                        before = _read_shm_snapshot(bridge._raw_buf, bridge)
                        self.assertEqual(before["camera_cuts_count"], 2, label)
                        self.assertIs(before["last_camera_cuts"], rich, label)

                        ctrl.switch_session_for_shot(
                            target_mode,
                            demo_path=target_demo,
                            stage_map=target_map,
                        )
                        after = _read_shm_snapshot(bridge._raw_buf, bridge)
                        self.assertEqual(after["camera_cuts_count"], 0, label)
                        self.assertEqual(after["timing_cuts_count"], 0, label)
                        self.assertIsNone(after["last_camera_cuts"], label)

                        # Subsequent configure_scene_sandbox omitting cameras= must not re-publish stale cuts.
                        bridge.configure_scene_sandbox([], active=True)
                        recheck = _read_shm_snapshot(bridge._raw_buf, bridge)
                        self.assertEqual(recheck["camera_cuts_count"], 0, label)
                        self.assertIsNone(recheck["last_camera_cuts"], label)
                    finally:
                        bridge.close()

    # (c) Timeout fail-closed behavior in _stop_active_world_for_switch and _wait_hideout_ready.
    def test_timeout_fail_closed_for_demo_stop_and_hideout_ready(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            demo_a = self._make_demo(Path(td), "stuck.dem")

            # 1. demo_info stays playing=True past 15 s deadline -> raises RuntimeError.
            bridge = _AutoAckNativeBridge(game_pid=42424)
            try:
                ctrl = _SimulatedLifecycleController(bridge, stage_map=None, demo=demo_a)
                ctrl.demo_info_response = "Playing back demo: 'replays/stuck.dem' at tick 500"
                clock = [0.0]

                def _fake_monotonic():
                    val = clock[0]
                    clock[0] += 4.0
                    return val

                with mock.patch.object(ctrl_mod.time, "monotonic", side_effect=_fake_monotonic), \
                     mock.patch.object(ctrl_mod.time, "sleep", lambda _s: None):
                    with self.assertRaises(RuntimeError) as ctx:
                        ctrl._stop_active_world_for_switch(bridge, target_is_stage=True)
                self.assertIn("Timed out waiting for Deadlock to stop the active replay", str(ctx.exception))
            finally:
                bridge.close()

            # 2. _wait_hideout_ready expires past 20 s without DOLLY_STAGE_READY -> raises RuntimeError.
            bridge2 = _AutoAckNativeBridge(game_pid=42424)
            try:
                ctrl2 = _SimulatedLifecycleController(bridge2, stage_map=stage_mode.HIDEOUT_MAP)
                ctrl2.hideout_ready_error = ConsoleError("Hideout console still reloading")
                clock2 = [0.0]

                def _fake_monotonic2():
                    val = clock2[0]
                    clock2[0] += 6.0
                    return val

                with mock.patch.object(ctrl_mod.time, "monotonic", side_effect=_fake_monotonic2), \
                     mock.patch.object(ctrl_mod.time, "sleep", lambda _s: None):
                    with self.assertRaises(RuntimeError) as ctx2:
                        ctrl2._wait_hideout_ready(bridge2)
                self.assertIn(
                    "Timed out waiting for Hideout to settle after switching sessions",
                    str(ctx2.exception),
                )
            finally:
                bridge2.close()

            # 3. _wait_hideout_ready also fails closed when world_ready stays False past 20 s.
            bridge3 = _AutoAckNativeBridge(game_pid=42424)
            try:
                bridge3.peer.world_ready = False
                bridge3.peer.write_sandbox_status()
                ctrl3 = _SimulatedLifecycleController(bridge3, stage_map=stage_mode.HIDEOUT_MAP)
                clock3 = [0.0]

                def _fake_monotonic3():
                    val = clock3[0]
                    clock3[0] += 7.0
                    return val

                with mock.patch.object(ctrl_mod.time, "monotonic", side_effect=_fake_monotonic3), \
                     mock.patch.object(ctrl_mod.time, "sleep", lambda _s: None):
                    with self.assertRaises(RuntimeError) as ctx3:
                        ctrl3._wait_hideout_ready(bridge3)
                self.assertIn("Timed out waiting for Hideout to settle", str(ctx3.exception))
            finally:
                bridge3.close()

    # (d) Replay Lift cancellation, Deadlock-exit detection, PID tokens, and Live Take truncation.
    def test_replay_lift_cancel_exit_pid_token_and_live_take_truncation(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            cache = Path(td)

            # 1. PID-tokenized write_lift_request + backwards compatibility when absent/0.
            _, req_no_pid, _ = replay_lift.write_lift_request(
                request_id=10, start_tick=100, end_tick=200, cache_dir=cache
            )
            self.assertNotIn("target_pid=", req_no_pid.read_text(encoding="utf-8"))

            _, req_with_pid, _ = replay_lift.write_lift_request(
                request_id=11, start_tick=100, end_tick=200, cache_dir=cache, target_pid=42424
            )
            self.assertIn("target_pid=42424", req_with_pid.read_text(encoding="utf-8"))

            # 2. Replay Lift cancellation stops promptly, cleans request.txt, and touches real SHM heartbeat.
            bridge = _AutoAckNativeBridge(game_pid=42424)
            try:
                ctrl = _SimulatedLifecycleController(bridge, stage_map=None, demo=cache / "a.dem")
                written_paths: dict[str, Path] = {}
                real_write = replay_lift.write_lift_request
                cancel_ev = threading.Event()
                hb_before = bridge._heartbeat

                def _capture_write(**kw):
                    kw["cache_dir"] = cache
                    req_id, req_path, out_file = real_write(**kw)
                    written_paths["req"] = req_path
                    written_paths["req_text"] = req_path.read_text(encoding="utf-8")
                    # Cancel asynchronously shortly after request starts.
                    threading.Timer(0.05, cancel_ev.set).start()
                    return req_id, req_path, out_file

                t0 = time.monotonic()
                with mock.patch("dolly.replay_lift.write_lift_request", side_effect=_capture_write):
                    with self.assertRaises(RuntimeError) as ctx:
                        ctrl.lift_replay_span_to_stage(save=False, timeout_s=10.0, cancel_event=cancel_ev)
                elapsed = time.monotonic() - t0
                self.assertIn("cancelled", str(ctx.exception).lower())
                self.assertLess(elapsed, 2.0)
                self.assertIn("target_pid=42424", written_paths["req_text"])
                self.assertFalse(written_paths["req"].exists())
                self.assertGreater(bridge._heartbeat, hb_before)
            finally:
                bridge.close()

            # 3. Replay Lift detects Deadlock exit promptly in the wait loop.
            bridge2 = _AutoAckNativeBridge(game_pid=42424)
            try:
                ctrl2 = _SimulatedLifecycleController(bridge2, stage_map=None, demo=cache / "b.dem")
                req_box: list[Path] = []
                real_write = replay_lift.write_lift_request

                def _capture_exit(**kw):
                    kw["cache_dir"] = cache
                    req_id, req_path, out_file = real_write(**kw)
                    req_box.append(req_path)
                    # Simulate Deadlock exiting during wait loop.
                    ctrl2._proc._alive = False
                    return req_id, req_path, out_file

                with mock.patch("dolly.replay_lift.write_lift_request", side_effect=_capture_exit):
                    with self.assertRaises(RuntimeError) as ctx2:
                        ctrl2.lift_replay_span_to_stage(save=False, timeout_s=10.0)
                self.assertIn("Deadlock closed", str(ctx2.exception))
                self.assertFalse(req_box[0].exists())
            finally:
                bridge2.close()

            # 4. Replay Lift detects native bridge fault promptly.
            bridge3 = _AutoAckNativeBridge(game_pid=42424)
            try:
                ctrl3 = _SimulatedLifecycleController(bridge3, stage_map=None, demo=cache / "c.dem")
                real_write = replay_lift.write_lift_request

                def _capture_fault(**kw):
                    kw["cache_dir"] = cache
                    req_id, req_path, out_file = real_write(**kw)
                    bridge3.peer.write_status(state_code=6, message=b"Simulated native fault")
                    return req_id, req_path, out_file

                with mock.patch("dolly.replay_lift.write_lift_request", side_effect=_capture_fault):
                    with self.assertRaises(RuntimeError) as ctx3:
                        ctrl3.lift_replay_span_to_stage(save=False, timeout_s=10.0)
                self.assertIn("Simulated native fault", str(ctx3.exception))
            finally:
                bridge3.close()

            # 5. Live Take PID-tokenized start.txt / stop.txt + 600s default + truncated_by_limit handling.
            bridge4 = _AutoAckNativeBridge(game_pid=51515)
            try:
                ctrl4 = _SimulatedLifecycleController(bridge4, stage_map="dl_midtown")
                live_dir = cache / "live_take"
                ctrl4._live_take_cache_dir = lambda: live_dir
                req_id = ctrl4._start_native_live_take(
                    sample_hz=30.0,
                    capture_vfx=True,
                    target_model="models/heroes_wip/abrams/abrams.vmdl_c",
                )
                self.assertIsNotNone(req_id)
                start_text = (live_dir / "start.txt").read_text(encoding="utf-8")
                self.assertIn("target_pid=51515", start_text)
                self.assertIn("max_duration_s=600.0", start_text)
                self.assertIn("max_samples=18000", start_text)

                # Write a truncated native capture JSON before stop returns.
                out_file = ctrl4._native_live_take_output
                bone_hex = rig_pose.key_text(rig_pose.bone_key("arm_lower_L"))
                trunc_payload = {
                    "version": 1,
                    "request_id": req_id,
                    "cancelled": False,
                    "truncated_by_limit": True,
                    "error": "Live hero take reached the 600s maximum duration limit and was truncated.",
                    "sample_hz": 30,
                    "frames": [
                        {
                            "t": 0.0,
                            "origin": [0.0, 0.0, 0.0],
                            "angles": [0.0, 0.0, 0.0],
                            "eye_angles": [0.0, 0.0, 0.0],
                            "eye_z": 64.0,
                            "bones": [[bone_hex, 15.0, 0.0, 0.0]],
                        },
                        {
                            "t": 0.5,
                            "origin": [40.0, 0.0, 0.0],
                            "angles": [0.0, 15.0, 0.0],
                            "eye_angles": [0.0, 15.0, 0.0],
                            "eye_z": 64.0,
                            "bones": [[bone_hex, 30.0, 0.0, 0.0]],
                        },
                    ],
                    "vfx": [],
                }
                out_file.write_text(json.dumps(trunc_payload), encoding="utf-8")

                # Verify stop_hero_take_recording emits target_pid in stop.txt & surfaces truncation notice.
                rec = ctrl4.stage_hero_take_recorder()
                rec.start(actor_uid=10, hero_id="abrams", start_time_s=0.0)
                rec.record_pose(0.0, 0.0, 0.0, 0.0, t=0.0)
                ctrl4.stop_hero_take_recording(cancel=False)
                stop_text = (live_dir / "stop.txt").read_text(encoding="utf-8")
                self.assertIn("target_pid=51515", stop_text)
                self.assertIn("truncated", str(ctrl4._state.get("message", "")).lower())

                native_cap = ctrl4.consume_native_live_take()
                self.assertIsNotNone(native_cap)
                self.assertTrue(native_cap["truncated_by_limit"])
                _tl, summary = htr.bake_native_live_take_to_timeline({}, 10, native_cap, start_time_s=0.0)
                self.assertTrue(summary.truncated_by_limit)
                self.assertIn("600s", summary.warning)
                self.assertGreaterEqual(summary.dense_frames_written, 2)
            finally:
                bridge4.close()

            # 6. Native C++ hardening invariants present in touched C++ headers/sources.
            lift_hpp = (ROOT / "native" / "include" / "dolly_replay_lift.hpp").read_text(encoding="utf-8")
            take_hpp = (ROOT / "native" / "include" / "dolly_live_take.hpp").read_text(encoding="utf-8")
            bridge_cpp = (ROOT / "native" / "src" / "bridge_win.cpp").read_text(encoding="utf-8")
            self.assertIn("target_pid", lift_hpp)
            self.assertIn("parse_target_pid", lift_hpp)
            self.assertIn("kDefaultMaxDurationSeconds = 600.0", take_hpp)
            self.assertIn("truncated_by_limit", take_hpp)
            self.assertIn("parse_max_duration_s", take_hpp)
            self.assertIn("inject_truncated_by_limit_json", take_hpp)
            self.assertIn("gReplayLiftFlushThread", bridge_cpp)
            self.assertIn("gLiveTakeFlushThread", bridge_cpp)
            self.assertIn("cancel_replay_lift_session()", bridge_cpp)
            self.assertIn("cancel_live_take_session()", bridge_cpp)
            self.assertIn("clear_stale_capture_ipc_files()", bridge_cpp)
            self.assertNotIn("sCachedVpkLib", bridge_cpp)

    # (e) Full Stage & Replay project save -> reload round-trip + autosave recovery.
    def test_stage_and_replay_project_roundtrip_and_autosave_recovery(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)

            # 1. Stage project save -> reload round-trip.
            stage_proj = _build_rich_project(stage_map="dl_midtown", session_mode="stage")
            stage_file = root / "stage_shot.dolly.json"
            stage_proj.save(stage_file)
            loaded_stage = Project.load(stage_file)
            self.assertEqual(loaded_stage.stage_map, "dl_midtown")
            self.assertEqual(loaded_stage.session_mode, "stage")
            self.assertAlmostEqual(loaded_stage.exposure_pin, 1.75, places=4)
            self.assertTrue(loaded_stage.stage_map_events_paused)
            self.assertEqual(loaded_stage.map_edits.rows, stage_proj.map_edits.rows)
            self.assertEqual(loaded_stage.map_edits.invert_map, stage_proj.map_edits.invert_map)
            self.assertEqual(loaded_stage.map_edits.map_name, stage_proj.map_edits.map_name)
            self.assertEqual(loaded_stage.actor_look, stage_proj.actor_look)
            self.assertEqual(loaded_stage.dxr_sun, stage_proj.dxr_sun)
            self.assertEqual(loaded_stage.weather, stage_proj.weather)
            self.assertEqual(len(loaded_stage.objects), 3)
            self.assertEqual(len(loaded_stage.camera_cuts), 2)
            self.assertEqual(len(loaded_stage.anim_timeline.get("fx", ())), 36)
            self.assertEqual(len(loaded_stage.anim_timeline.get("constraints", ())), 1)
            self.assertEqual(len(loaded_stage.anim_timeline.get("dense_streams", ())), 1)

            # 2. Replay project save -> reload round-trip.
            replay_proj = _build_rich_project(stage_map="", session_mode="replay")
            replay_proj.exposure_pin = 0.75
            replay_proj.stage_map_events_paused = False
            replay_file = root / "replay_shot.dolly.json"
            replay_proj.save(replay_file)
            loaded_replay = Project.load(replay_file)
            self.assertEqual(loaded_replay.stage_map, "")
            self.assertEqual(loaded_replay.session_mode, "replay")
            self.assertAlmostEqual(loaded_replay.exposure_pin, 0.75, places=4)
            self.assertFalse(loaded_replay.stage_map_events_paused)
            self.assertEqual(loaded_replay.map_edits.rows, replay_proj.map_edits.rows)
            self.assertEqual(loaded_replay.map_edits.invert_map, replay_proj.map_edits.invert_map)
            self.assertEqual(loaded_replay.weather, replay_proj.weather)
            self.assertEqual(loaded_replay.kill_feed, replay_proj.kill_feed)
            self.assertEqual(loaded_replay.physical_shake, replay_proj.physical_shake)
            self.assertEqual(loaded_replay.pov_smoothing, replay_proj.pov_smoothing)
            self.assertEqual(loaded_replay.proj_follow_v2, replay_proj.proj_follow_v2)
            self.assertEqual(loaded_replay.actor_look, replay_proj.actor_look)
            self.assertEqual(loaded_replay.dxr_sun, replay_proj.dxr_sun)

            # 3. Autosave write -> read metadata -> load recovery -> clear.
            autosave_root = root / "autosave_box"
            saved_as = autosave.write_autosave(
                stage_proj,
                file_path=stage_file,
                session_mode="stage",
                stage_map="dl_midtown",
                root=autosave_root,
            )
            self.assertTrue(saved_as.is_file())
            meta = autosave.read_autosave_meta(root=autosave_root)
            self.assertIsNotNone(meta)
            self.assertEqual(meta["session_mode"], "stage")
            self.assertEqual(meta["stage_map"], "dl_midtown")
            self.assertEqual(meta["file_path"], str(stage_file))

            recovered, rec_meta = autosave.load_autosave(root=autosave_root)
            self.assertEqual(rec_meta["stage_map"], "dl_midtown")
            self.assertEqual(recovered.stage_map, "dl_midtown")
            self.assertAlmostEqual(recovered.exposure_pin, 1.75, places=4)
            self.assertTrue(recovered.stage_map_events_paused)
            self.assertEqual(recovered.map_edits.rows, stage_proj.map_edits.rows)
            self.assertEqual(recovered.map_edits.invert_map, stage_proj.map_edits.invert_map)
            self.assertEqual(recovered.map_edits.map_name, stage_proj.map_edits.map_name)
            self.assertEqual(recovered.actor_look, stage_proj.actor_look)
            self.assertEqual(recovered.dxr_sun, stage_proj.dxr_sun)
            self.assertEqual(recovered.weather, stage_proj.weather)

            autosave.clear_autosave(root=autosave_root)
            self.assertIsNone(autosave.read_autosave_meta(root=autosave_root))


if __name__ == "__main__":
    unittest.main()
