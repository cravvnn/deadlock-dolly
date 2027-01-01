"""Export page (Figma [design reference]): explicit variables/actions, with locally owned widgets.

The page is a two-column :class:`.kit_page.KitPage` bento like Camera and Look
(613 + 297 design px, 20 apart). The main column holds Video Export (source,
destination and the capture essentials, with audio and camera files behind one
disclosure), Recording right under it, one Advanced card (Encoder & quality and
FFmpeg runtime, both folded shut) and the Screenshot card. The side column holds
Output Passes and, when wired, Blender Scene (.blend). A narrow window stacks them in
one column. EXR sequence and Clean World plate show only under their own pass,
following the variables so a toggle from either UI shows or hides them. Every
card button is canvas-drawn (N21); fields, dropdowns and checkboxes are kit ttk
widgets placed on their card. ``screenshot_ui.build`` fills the Screenshot card,
so this module never imports the export backend.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
import tkinter as tk
from tkinter import ttk

from . import kit_fields
from .kit_page import ColumnSpec, KitPage

TITLE = "Export"
SUBTITLE = "Set the camera source, output file and passes, then record the shot as video or take a high-res still."

POV_INFO = ("Select a hero in Follow, then pause at the start. "
            "F8 hides or shows Dolly's overlay. Game HUD follows your Follow drawer choices.")
# Shown under Camera Source while Player POV is the source: the creator quick
# path that records Deadlock's live Follow / Player POV view with no camera path.
POV_HINT = "Player POV (Follow): records the live followed hero view without a camera path."
AUDIO_INFO = "Reconstructed audio installs a verified helper automatically on first use."
PROCESSING_INFO = ("Background leaves more CPU time for editing while building the Players MOV. "
                   "Faster modes use more CPU.")
SCRATCH_INFO = ("Blank uses the output folder. Raw Players files need a fast drive with free space. "
                "Failed or cancelled captures are kept in their own folders.")
SCREENSHOT_INFO = ("Captures the current paused view: plate.png, hero_alpha.png, hero_rgba.png, "
                   "hero_isolated.png and depth.exr in one folder beside the output file. "
                   "Hero = every player and their equipment, no NPCs.")
LAUNCH_HINT = "Launch a replay to export a camera."
BLENDER_EXPORT_INFO = ("Exports the current Stage or Replay shot directly to an editable Blender (.blend) scene "
                   "for Cycles and EEVEE, including rigged heroes, shot-sliced map geometry, and a "
                   "behind-camera shadow & reflection shell. Requires Blender 4.2 LTS or newer.")
ANIM_MOD_EXPORT_INFO = ("Exports a Stage hero's animation as a playable Deadlock override .vpk "
                        "replacing a chosen stock clip (matches original FPS and length, keeps "
                        "the hero skeleton untouched, and verifies playback accuracy).")
PASSES_INFO = "Color video always records first. Ticked passes are extra takes recorded automatically after it."
AOV_INFO = ("Scene-linear 16-bit half-float OpenEXR passes captured pre-tonemap from Deadlock DX11 "
            "for Nuke, Blender, After Effects, and DaVinci Resolve compositing.")
AOV_NORMAL_CHOICES = ("Off", "World Normals (mat_debug)", "Depth Normals (0-pass)")
AOV_COMPRESSION_CHOICES = ("ZIP16", "ZIPS", "None")
DEPTH_INFO = ("Depth and its extra passes use 100% render scale; your scale is restored afterward. "
              "EXR sequences write lossless ZIP16-compressed 32-bit float Z OpenEXR frames.")
PLAYERS_ALPHA_INFO = ("Exports players.mov in Apple ProRes 4444 (ap4h) with straight alpha transparency. "
                      "Open in After Effects, Premiere Pro, DaVinci Resolve, Blender, or VLC "
                      "(Windows Media Player does not decode ProRes 4444).")
RECORDING_INFO = ("With passes ticked: Record video records the color take. When it finishes, Dolly records "
                  "each ticked pass in turn; you do not need to press Finish again.")

SOURCES = ("Camera path", "Player POV")
POV_SECONDS = ("1", "2", "5", "10", "15", "30", "60", "120")
PROCESSING_MODES = ("Background", "Balanced", "Fast")
FPS_CHOICES = ("30", "60", "120", "300", "600")
SPEED_CHOICES = ("0.05", "0.1", "0.25", "0.5", "1", "2", "4")
CLEAN_PLATE_INFO = "Records the World layer without Lens Rain or ReShade."
BLUR_CHOICES = ("Off", "4×", "8×", "16×", "32×")
SHUTTER_CHOICES = ("90°", "180°", "360°")
SHUTTER_PROFILE_CHOICES = ("Box", "Trapezoid", "Bell")
ODT_CHOICES = ("Deadlock", "AgX", "ACES", "Custom LUT")
MOTION_BLUR_INFO = ("Blends several game frames into each video frame. The game renders more "
                    "frames per video frame, so the take takes longer to record.")
BLUR_NEEDS_FIXED = "Requires Fixed-step export"
BLUR_NO_PLAYERS = "Not available with the Players layer"
BLUR_NO_HDR_AOV = "Not available with HDR EXR AOVs"


def speed_curve_hint(project, speed) -> str:
    if project is None or not getattr(project, "speed_keys", None):
        return ""
    from .. import speed_curve
    try:
        gain = float(speed)
        seconds = speed_curve.out_duration(project, gain)
    except (TypeError, ValueError, ZeroDivisionError):
        return ""
    return f"Speed curve active: output {speed_curve.format_seconds(seconds)} at {gain:g}x."

EXPORT_COLUMNS = ColumnSpec(main=613, side=297, gap=20, main_min=520, side_min=297)
BENTO_GAP = 20
LABEL_WIDTH = 85


@dataclass(frozen=True)
class ExportState:
    ffmpeg_path: tk.Variable
    video_bitrate: tk.Variable
    video_codec: tk.Variable
    video_format: tk.Variable
    player_processing: tk.Variable
    players_scratch: tk.Variable
    video_depth: tk.Variable
    video_depth_exr: tk.Variable
    video_export_speed: tk.Variable
    video_fixed_step: tk.Variable
    video_fps: tk.Variable
    video_game_audio: tk.Variable
    video_layer_effects: tk.Variable
    video_layer_players: tk.Variable
    video_layer_world: tk.Variable
    video_path: tk.Variable
    video_pov_duration: tk.Variable
    video_reconstructed_audio: tk.Variable
    video_source: tk.Variable
    video_status_text: tk.Variable
    video_ae_camera: tk.Variable
    video_usd_camera: tk.Variable
    codec_choices: tuple[str, ...]
    format_choices: tuple[str, ...]
    bitrate_choices: tuple[str, ...]
    video_hlae_camera: "tk.Variable | None" = None
    video_sfx_ref: "tk.Variable | None" = None
    video_clean_world_plate: "tk.Variable | None" = None
    video_world_hide_shadows: "tk.Variable | None" = None
    video_players_edge_aa: "tk.Variable | None" = None
    video_layer_npcs: "tk.Variable | None" = None
    video_layer_sky: "tk.Variable | None" = None
    export_loop_range: "tk.Variable | None" = None
    speed_curve_project: "Callable[[], object] | None" = None
    # B-18 Motion blur row: the samples / shutter-angle dropdown variables and
    # () -> the muted limit line ("" when the choice fits).
    video_shutter_samples: "tk.Variable | None" = None
    video_shutter_angle: "tk.Variable | None" = None
    video_shutter_profile: "tk.Variable | None" = None
    video_shutter_centered: "tk.Variable | None" = None
    video_shutter_linear: "tk.Variable | None" = None
    video_odt_mode: "tk.Variable | None" = None
    motion_blur_limit: "Callable[[], str] | None" = None
    video_output_template: "tk.Variable | None" = None
    output_template_choices: tuple[str, ...] = ()
    video_timing_sidecar: "tk.Variable | None" = None
    video_save_project: "tk.Variable | None" = None
    video_aov_beauty_hdr: "tk.Variable | None" = None
    video_aov_players_hdr: "tk.Variable | None" = None
    video_aov_normal_mode: "tk.Variable | None" = None
    video_aov_emission: "tk.Variable | None" = None
    video_aov_shadows: "tk.Variable | None" = None
    video_aov_shadow_ao: "tk.Variable | None" = None
    video_aov_compression: "tk.Variable | None" = None
    video_aov_multipart: "tk.Variable | None" = None
    video_aov_crypto_hero: "tk.Variable | None" = None
    video_aov_crypto_object: "tk.Variable | None" = None
    video_aov_crypto_material: "tk.Variable | None" = None


@dataclass(frozen=True)
class ExportActions:
    browse_ffmpeg: Callable[..., object]
    browse_players_scratch: Callable[..., object]
    browse_video: Callable[..., object]
    depth_toggled: Callable[..., object]
    layer_toggled: Callable[..., object]
    open_output_folder: Callable[..., object]
    play: Callable[..., object]
    save_ffmpeg_preference: Callable[..., object]
    start_video_recording: Callable[..., object]
    stop_video_recording: Callable[..., object]
    use_bundled_ffmpeg: Callable[..., object]
    video_source_changed: Callable[..., object]
    discard_recording: Callable[..., object]
    export_blender: Callable[..., object] | None = None
    cancel_blender: Callable[..., object] | None = None
    export_animation_mod: Callable[..., object] | None = None
    export_loop_range_changed: Callable[..., object] | None = None
    output_template_changed: Callable[..., object] | None = None
    render_queue_actions: object | None = None
    film_strip_callbacks: object | None = None


class ExportPage:
    def __init__(self, parent, state: ExportState, commands: ExportActions):
        page = self.export_page = KitPage(parent, columns=EXPORT_COLUMNS, fade=True)
        page.pack(fill="both", expand=True)
        page.CARD_GAP = BENTO_GAP
        self.page = page
        self._traces = []
        main, side = page.columns()
        self._build_recording(main, state, commands)
        self._build_video_export(main, state, commands)
        self.screenshot_card = main.add_card("Screenshot (High-Res Still)", info=SCREENSHOT_INFO)
        self.film_strip_panel = None
        if commands.film_strip_callbacks is not None:
            from ..film_gui import FilmStripCard
            fcard = main.add_card(
                "Film Sequence (.dlyfilm)",
                info="Sequence Replay and Stage shots, 4-way hot-switch without relaunching, and stitch into one MP4 + .otio/.edl.",
            )
            self.film_strip_panel = FilmStripCard(fcard, callbacks=commands.film_strip_callbacks)
        self.render_queue_card = None
        if commands.render_queue_actions is not None:
            from .render_queue_ui import RenderQueueCard
            qcard = main.add_card(
                "Render Queue",
                info="Crash-safe sequential batch queue with WAL checkpointing and per-item resume/retry.",
            )
            self.render_queue_card = RenderQueueCard(qcard, commands.render_queue_actions)
        self._build_passes(side, state, commands)
        self._build_advanced(side, state, commands)
        self._build_blender_export(side, commands)
        self._build_anim_mod_export(side, commands)
        page.bento(None)
        page.bind("<Destroy>", self._destroyed, add="+")
        page.watch_focus()

    def _build_video_export(self, main, state, commands):
        card = self.video_export_card = main.add_card("Video Export")
        self.camera_source_card = self.video_destination_card = self.export_capture_card = card
        row = card.row()
        row.label("Source", width=LABEL_WIDTH)
        row.gap(10)
        self.video_source_combo = row.combo(state.video_source, SOURCES, on_select=commands.video_source_changed)
        row = self.video_pov_controls = card.row()
        row.label("Replay seconds", info=POV_INFO)
        row.gap(10)
        self.video_pov_duration_combo = row.combo(state.video_pov_duration, POV_SECONDS, width=80, state="normal")
        row.set_visible(False)
        self.video_pov_hint = card.text(POV_HINT, top=6)
        self.video_pov_hint.set_visible(False)
        self.video_range_row = self.video_range_check = self.video_range_text = None
        self.video_pov_range_row = None
        if state.export_loop_range is not None:
            row = self.video_range_row = card.row(height=18, top=8)
            self.video_range_check = row.check("Use In/Out range", state.export_loop_range,
                                               commands.export_loop_range_changed)
            row.gap(10)
            self.video_range_text = tk.StringVar(row.host)
            row.label(textvariable=self.video_range_text)
            row.set_visible(False)
            pov_row = self.video_pov_range_row = card.row(height=18, top=8)
            pov_row.label("Timeline range", width=LABEL_WIDTH)
            pov_row.gap(10)
            pov_row.label(textvariable=self.video_range_text, tone="text")
            pov_row.set_visible(False)

        row = card.row(top=15)
        row.label("Format", width=LABEL_WIDTH)
        row.gap(10)
        self.video_format_combo = row.combo(state.video_format, state.format_choices)
        row = card.row()
        row.label("Output file", width=LABEL_WIDTH)
        row.gap(10)
        self.video_path_entry = row.entry(state.video_path, elide=True)
        row.gap(10)
        self.video_browse_button = row.button("Browse...", commands.browse_video)
        row.gap(10)
        row.button("Open output folder", commands.open_output_folder)
        self.video_output_template_combo = None
        if state.video_output_template is not None and state.output_template_choices:
            row = card.row()
            row.label("Naming", width=LABEL_WIDTH)
            row.gap(10)
            self.video_output_template_combo = row.combo(
                state.video_output_template, state.output_template_choices,
                on_select=commands.output_template_changed)

        row = card.row(top=15)
        row.label("Video FPS", width=LABEL_WIDTH)
        row.gap(10)
        self.video_fps_combo = row.combo(state.video_fps, FPS_CHOICES, width=90)
        row.gap(20)
        row.label("Export speed")
        row.gap(10)
        self.video_speed_combo = row.combo(state.video_export_speed, SPEED_CHOICES)
        self._speed_curve_project = state.speed_curve_project
        self._video_export_speed = state.video_export_speed
        self.video_speed_hint_text = tk.StringVar(master=self.page)
        self.video_speed_hint = card.text(textvariable=self.video_speed_hint_text, top=6)
        self.video_speed_hint.set_visible(False)
        if state.speed_curve_project is not None:
            self._trace(state.video_export_speed, lambda *_args: self.sync_speed_curve())
            self.page.bind("<Map>", lambda _event: self.sync_speed_curve(), add="+")
        self.video_fixed_checkbox = card.row(height=18).check(
            "Fixed-step export (frame-accurate)", state.video_fixed_step)
        self._build_motion_blur(card, state)

        audio_row = card.row(height=18, top=12)
        self.video_game_audio_check = audio_row.check("Include game audio", state.video_game_audio)
        audio_row.gap(20)
        self.video_reconstructed_audio_check = audio_row.check(
            "Include reconstructed audio", state.video_reconstructed_audio)
        audio_row.gap(5)
        self.video_audio_info = audio_row.info(AUDIO_INFO)

        files = self.video_files_disclosure = card.disclosure("Camera & project files", top=15)
        section = self.video_camera_options = files.body.section()
        row = section.row(height=18)
        self.video_ae_camera_check = row.check("Export After Effects camera (.jsx)", state.video_ae_camera)
        row.gap(20)
        self.video_usd_camera_check = row.check("Export USD camera (.usda)", state.video_usd_camera)
        self.video_hlae_camera_check = None
        if state.video_hlae_camera is not None:
            self.video_hlae_camera_check = section.row(height=18).check(
                "Export HLAE camera (.xml)", state.video_hlae_camera)
        self.video_sfx_ref_check = None
        if state.video_sfx_ref is not None:
            self.video_sfx_ref_check = section.row(height=18).check(
                "Export reference SFX (.wav)", state.video_sfx_ref)
        self.video_timing_sidecar_check = None
        self.video_save_project_check = None
        if state.video_timing_sidecar is not None or state.video_save_project is not None:
            row = section.row(height=18)
            if state.video_timing_sidecar is not None:
                self.video_timing_sidecar_check = row.check(
                    "Write NLE timing sidecar (metadata/)", state.video_timing_sidecar)
            if state.video_timing_sidecar is not None and state.video_save_project is not None:
                row.gap(20)
            if state.video_save_project is not None:
                self.video_save_project_check = row.check(
                    "Save reloadable shot project (.dolly.json)", state.video_save_project)

    def _build_motion_blur(self, card, state):
        self.video_blur_combo = self.video_shutter_combo = None
        self.video_shutter_profile_combo = self.video_odt_combo = None
        self.video_blur_row = self.video_blur_opts_row = self.video_blur_limit = None
        if state.video_shutter_samples is None or state.video_shutter_angle is None:
            return
        self._blur_state = state
        row = self.video_blur_row = card.row(top=10)
        row.label("Motion blur", width=LABEL_WIDTH, info=MOTION_BLUR_INFO)
        row.gap(10)
        self.video_blur_combo = row.combo(state.video_shutter_samples, BLUR_CHOICES, width=90)
        row.gap(10)
        self.video_shutter_combo = row.combo(state.video_shutter_angle, SHUTTER_CHOICES, width=90)
        row.gap(10)
        self.video_blur_note_text = tk.StringVar(master=self.page)
        row.label(textvariable=self.video_blur_note_text)
        if state.video_shutter_profile is not None or state.video_shutter_linear is not None:
            opt = self.video_blur_opts_row = card.row(top=6)
            opt.gap(LABEL_WIDTH + 10)
            if state.video_shutter_profile is not None:
                self.video_shutter_profile_combo = opt.combo(
                    state.video_shutter_profile, SHUTTER_PROFILE_CHOICES, width=96)
                opt.gap(10)
            if state.video_shutter_centered is not None:
                opt.check("Centered", state.video_shutter_centered)
                opt.gap(10)
            if state.video_shutter_linear is not None:
                opt.check("Scene-linear HDR", state.video_shutter_linear)
                opt.gap(10)
            if state.video_odt_mode is not None:
                self.video_odt_combo = opt.combo(state.video_odt_mode, ODT_CHOICES, width=102)
            opt.set_visible(False)
        self.video_blur_limit_text = tk.StringVar(master=self.page)
        self.video_blur_limit = card.text(textvariable=self.video_blur_limit_text, top=6)
        self.video_blur_limit.set_visible(False)
        for variable in (state.video_shutter_samples, state.video_shutter_angle, state.video_fixed_step,
                         state.video_layer_players, state.video_layer_npcs, state.video_fps,
                         state.video_export_speed, state.video_source, state.video_aov_beauty_hdr,
                         state.video_aov_players_hdr, state.video_aov_emission, state.video_aov_shadows,
                         state.video_aov_normal_mode, state.video_shutter_profile,
                         state.video_shutter_centered, state.video_shutter_linear, state.video_odt_mode):
            if variable is not None:
                self._trace(variable, lambda *_args: self.sync_motion_blur())
        self.page.bind("<Map>", lambda _event: self.sync_motion_blur(), add="+")
        self.sync_motion_blur()

    def sync_motion_blur(self) -> None:
        """Enable the Motion blur row only where it applies and show the limit line."""
        state = getattr(self, "_blur_state", None)
        if state is None or self.video_blur_combo is None:
            return
        try:
            reason = "" if state.video_fixed_step.get() else BLUR_NEEDS_FIXED
            on = state.video_shutter_samples.get() not in ("", "Off")
            self.video_blur_combo.configure(state="disabled" if reason else "readonly")
            self.video_shutter_combo.configure(
                state="readonly" if on and not reason else "disabled")
            if self.video_blur_opts_row is not None:
                self.video_blur_opts_row.set_visible(bool(on and not reason))
            self.video_blur_note_text.set(reason)
            limit = ""
            if not reason and on and callable(state.motion_blur_limit):
                limit = state.motion_blur_limit() or ""
            if self.video_blur_limit_text.get() != limit:
                self.video_blur_limit_text.set(limit)
            self.video_blur_limit.set_visible(bool(limit))
        except tk.TclError:
            pass

    def _build_recording(self, main, state, commands):
        card = self.recording_card = main.add_card("Recording", info=RECORDING_INFO)
        row = card.row()
        row.button("Play shot", commands.play)
        row.gap(10)
        self.video_start_button = row.button("Record video", commands.start_video_recording, kind="primary")
        row.gap(10)
        self.video_stop_button = row.button("Finish recording", commands.stop_video_recording, state="disabled")
        row.gap(10)
        self.video_cancel_button = row.button("Discard recording", commands.discard_recording, state="disabled")
        card.text(textvariable=state.video_status_text, top=15)
        self.export_camera_note = card.text("Camera: Free path", top=4)

    def _build_advanced(self, side, state, commands):
        card = self.advanced_card = side.add_card("Advanced")
        self.encoder_card = self.ffmpeg_card = card
        encoder = self.encoder_disclosure = card.disclosure("Encoder & quality")
        combos = []
        row = encoder.body.row(height=18)
        row.label("Encoder")
        combos.append(encoder.body.row(top=4).combo(state.video_codec, state.codec_choices))
        row = encoder.body.row(top=10)
        row.label("Bitrate", width=68)
        row.gap(8)
        combos.append(row.combo(state.video_bitrate, state.bitrate_choices))
        row = encoder.body.row(height=18, top=10)
        row.label("Players processing", info=PROCESSING_INFO)
        combos.append(encoder.body.row(top=4).combo(state.player_processing, PROCESSING_MODES))
        self.video_codec_combo, self.video_bitrate_combo, self.player_processing_combo = combos
        row = encoder.body.row(height=18, top=10)
        row.label("Players scratch folder", info=SCRATCH_INFO)
        self.players_scratch_entry = encoder.body.row(top=4).entry(state.players_scratch, elide=True)
        kit_fields.placeholder(self.players_scratch_entry, state.players_scratch, "Output folder")
        scratch_flow = encoder.body.flow(top=8)
        self.players_scratch_browse = scratch_flow.button(
            "Browse scratch folder...", commands.browse_players_scratch)

        ffmpeg = self.ffmpeg_disclosure = card.disclosure("FFmpeg runtime", top=15)
        ffmpeg.body.row(height=18).label("Executable")
        self.ffmpeg_path_entry = ffmpeg.body.row(top=4).entry(state.ffmpeg_path, elide=True)
        flow = ffmpeg.body.flow(top=8)
        self.ffmpeg_browse_button = flow.button("Browse FFmpeg...", commands.browse_ffmpeg)
        flow.button("Save path", commands.save_ffmpeg_preference)
        flow.button("Use bundled FFmpeg", commands.use_bundled_ffmpeg)

    def _build_passes(self, side, state, commands):
        card = self.export_passes_card = side.add_card("Output Passes", info=PASSES_INFO)
        self.video_depth_checkbox = card.row(height=18).check(
            "Depth master (.mov)", state.video_depth, commands.depth_toggled, info=DEPTH_INFO)
        row = self.video_depth_exr_row = card.row(height=18)
        row.gap(17)
        self.video_depth_exr_checkbox = row.check("EXR sequence (float)", state.video_depth_exr)
        self.video_depth_exr_checkbox.configure(state="normal" if state.video_depth.get() else "disabled")
        self.video_layer_checkboxes = [
            card.row(height=18, top=15).check("World layer", state.video_layer_world, commands.layer_toggled),
        ]
        self.video_clean_world_checkbox = None
        self.video_clean_world_row = None
        if state.video_clean_world_plate is not None:
            row = self.video_clean_world_row = card.row(height=18)
            row.gap(17)
            self.video_clean_world_checkbox = row.check(
                "Clean World plate", state.video_clean_world_plate, commands.layer_toggled, info=CLEAN_PLATE_INFO)
            self.video_clean_world_checkbox.configure(
                state="normal" if state.video_layer_world.get() else "disabled")
        self.video_world_hide_shadows_row = None
        self.video_world_hide_shadows_checkbox = None
        if state.video_world_hide_shadows is not None:
            row = self.video_world_hide_shadows_row = card.row(height=18)
            row.gap(17)
            self.video_world_hide_shadows_checkbox = row.check(
                "Hide dynamic shadows", state.video_world_hide_shadows, commands.layer_toggled)
            self.video_world_hide_shadows_checkbox.configure(
                state="normal" if state.video_layer_world.get() else "disabled")
        self.video_layer_checkboxes.append(
            card.row(height=18).check("Players layer (alpha)", state.video_layer_players,
                                      commands.layer_toggled, info=PLAYERS_ALPHA_INFO))
        self.video_players_edge_aa_row = None
        self.video_players_edge_aa_checkbox = None
        if state.video_players_edge_aa is not None:
            row = self.video_players_edge_aa_row = card.row(height=18)
            row.gap(17)
            self.video_players_edge_aa_checkbox = row.check(
                "Smooth silhouette edges (AA)", state.video_players_edge_aa)
        if state.video_layer_npcs is not None:
            self.video_layer_checkboxes.append(
                card.row(height=18).check("NPCs layer (alpha)", state.video_layer_npcs, commands.layer_toggled))
        self.video_layer_checkboxes.append(
            card.row(height=18).check("Effects layer (alpha)", state.video_layer_effects, commands.layer_toggled))
        if state.video_layer_sky is not None:
            self.video_layer_checkboxes.append(
                card.row(height=18).check("Sky layer (skybox matte)", state.video_layer_sky, commands.layer_toggled))
        self.aov_disclosure = None
        self.video_aov_shadow_ao_row = None
        self.video_aov_shadow_ao_checkbox = None
        self._video_aov_shadows = state.video_aov_shadows
        if state.video_aov_beauty_hdr is not None:
            aov = self.aov_disclosure = card.disclosure("Cinema HDR EXR & AOVs", top=15)
            aov.body.row(height=18).check(
                "Beauty HDR EXR (pre-tonemap)", state.video_aov_beauty_hdr, commands.layer_toggled, info=AOV_INFO)
            if state.video_aov_players_hdr is not None:
                aov.body.row(height=18).check(
                    "Players HDR EXR (linear alpha)", state.video_aov_players_hdr, commands.layer_toggled)
            if state.video_aov_emission is not None:
                aov.body.row(height=18).check(
                    "Emission HDR EXR", state.video_aov_emission, commands.layer_toggled)
            if state.video_aov_shadows is not None:
                aov.body.row(height=18).check(
                    "Dynamic Shadows EXR (multiply)", state.video_aov_shadows, commands.layer_toggled)
                if state.video_aov_shadow_ao is not None:
                    ao_row = self.video_aov_shadow_ao_row = aov.body.row(height=18)
                    ao_row.gap(17)
                    self.video_aov_shadow_ao_checkbox = ao_row.check(
                        "Include SSAO / DF-AO", state.video_aov_shadow_ao)
                    self._trace(state.video_aov_shadows, lambda *_args: self.sync_pass_options())
            if state.video_aov_normal_mode is not None:
                aov.body.row(height=18, top=8).label("World normals")
                aov.body.row(top=4).combo(state.video_aov_normal_mode, AOV_NORMAL_CHOICES)
                self._trace(state.video_aov_normal_mode, lambda *_args: commands.layer_toggled())
            if state.video_aov_compression is not None:
                aov.body.row(height=18, top=8).label("EXR compression")
                aov.body.row(top=4).combo(state.video_aov_compression, AOV_COMPRESSION_CHOICES)
            if (state.video_aov_crypto_hero is not None
                    or state.video_aov_crypto_object is not None
                    or state.video_aov_crypto_material is not None):
                aov.body.row(height=18, top=8).label("Cryptomatte v1.2.0 (float32)")
                if state.video_aov_crypto_hero is not None:
                    aov.body.row(height=18).check(
                        "Crypto Hero", state.video_aov_crypto_hero, commands.layer_toggled)
                if state.video_aov_crypto_object is not None:
                    aov.body.row(height=18).check(
                        "Crypto Object", state.video_aov_crypto_object, commands.layer_toggled)
                if state.video_aov_crypto_material is not None:
                    aov.body.row(height=18).check(
                        "Crypto Material", state.video_aov_crypto_material, commands.layer_toggled)
            if state.video_aov_multipart is not None:
                aov.body.row(height=18, top=8).check(
                    "Pack into Multi-Part EXR", state.video_aov_multipart)
        self._video_depth = state.video_depth
        self._video_layer_world = state.video_layer_world
        self._video_layer_players = state.video_layer_players
        self._video_layer_npcs = state.video_layer_npcs
        self._video_aov_players_hdr = state.video_aov_players_hdr
        self._trace(state.video_depth, lambda *_args: self.sync_pass_options())
        self._trace(state.video_layer_world, lambda *_args: self.sync_pass_options())
        self._trace(state.video_layer_players, lambda *_args: self.sync_pass_options())
        if state.video_layer_npcs is not None:
            self._trace(state.video_layer_npcs, lambda *_args: self.sync_pass_options())
        if state.video_aov_players_hdr is not None:
            self._trace(state.video_aov_players_hdr, lambda *_args: self.sync_pass_options())
        self.sync_pass_options()

    def _build_blender_export(self, side, commands):
        self.blender_card = None
        if commands.export_blender is None:
            return
        card = self.blender_card = side.add_card("Blender Scene (.blend)", info=BLENDER_EXPORT_INFO)
        row = card.row()
        self.blender_export_button = row.button("Export to Blender...", commands.export_blender,
                                                   state="normal")
        row.gap(10)
        self.blender_cancel_button = row.button("Cancel export", commands.cancel_blender,
                                                   state="disabled")
        self.blender_status_text = tk.StringVar(master=self.page, value="Ready: exports Stage or Replay shots to .blend.")
        card.text(textvariable=self.blender_status_text, top=15)

    def _build_anim_mod_export(self, side, commands):
        self.anim_mod_card = None
        self.anim_mod_export_button = None
        self.anim_mod_status_text = None
        if commands.export_animation_mod is None:
            return
        card = self.anim_mod_card = side.add_card("Animation Mod (.vpk)", info=ANIM_MOD_EXPORT_INFO)
        row = card.row()
        self.anim_mod_export_button = row.button(
            "Export Animation Mod (.vpk)...", commands.export_animation_mod, state="normal"
        )
        self.anim_mod_status_text = tk.StringVar(
            master=self.page,
            value="Ready: exports a Stage hero animation as a playable override .vpk.",
        )
        card.text(textvariable=self.anim_mod_status_text, top=15)
    def sync_pass_options(self) -> None:
        try:
            depth_on = bool(self._video_depth.get())
            self.video_depth_exr_row.set_visible(depth_on)
            self.video_depth_exr_checkbox.configure(state="normal" if depth_on else "disabled")
            if self.video_clean_world_row is not None and self.video_clean_world_checkbox is not None:
                world_on = bool(self._video_layer_world.get())
                self.video_clean_world_row.set_visible(world_on)
                self.video_clean_world_checkbox.configure(state="normal" if world_on else "disabled")
            if self.video_world_hide_shadows_row is not None and self.video_world_hide_shadows_checkbox is not None:
                world_on = bool(self._video_layer_world.get())
                self.video_world_hide_shadows_row.set_visible(world_on)
                self.video_world_hide_shadows_checkbox.configure(state="normal" if world_on else "disabled")
            if self.video_players_edge_aa_row is not None and self.video_players_edge_aa_checkbox is not None:
                aa_on = bool(
                    self._video_layer_players.get()
                    or (self._video_layer_npcs is not None and self._video_layer_npcs.get())
                    or (self._video_aov_players_hdr is not None and self._video_aov_players_hdr.get())
                )
                self.video_players_edge_aa_row.set_visible(aa_on)
                self.video_players_edge_aa_checkbox.configure(state="normal" if aa_on else "disabled")
            if (self.video_aov_shadow_ao_row is not None
                    and self.video_aov_shadow_ao_checkbox is not None
                    and self._video_aov_shadows is not None):
                sh_on = bool(self._video_aov_shadows.get())
                self.video_aov_shadow_ao_row.set_visible(sh_on)
                self.video_aov_shadow_ao_checkbox.configure(state="normal" if sh_on else "disabled")
        except tk.TclError:
            pass

    def sync_speed_curve(self) -> None:
        source = self._speed_curve_project
        try:
            text = speed_curve_hint(source() if callable(source) else None, self._video_export_speed.get())
            if self.video_speed_hint_text.get() != text:
                self.video_speed_hint_text.set(text)
            self.video_speed_hint.set_visible(bool(text))
        except tk.TclError:
            pass

    def _trace(self, variable, callback):
        self._traces.append((variable, variable.trace_add("write", callback)))

    def _destroyed(self, event):
        if event.widget is not self.page:
            return
        for variable, token in self._traces:
            try:
                variable.trace_remove("write", token)
            except tk.TclError:
                pass
        self._traces = []
