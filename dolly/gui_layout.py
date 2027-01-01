"""Compatibility adapters wiring DollyApp to independent desktop page views."""
from __future__ import annotations

import tkinter as tk


class VirtualTree:
    """Headless selection and item store matching ttk.Treeview calls used by
    DollyApp and in-game editor dispatch while legacy desktop tabs are deferred."""

    def __init__(self):
        self._items: list[str] = []
        self._values: dict[str, tuple] = {}
        self._selection: tuple[str, ...] = ()

    def get_children(self, _item=""):
        return tuple(self._items)

    def delete(self, *items):
        if not items:
            return
        drop = {str(item) for item in items}
        self._items = [iid for iid in self._items if iid not in drop]
        for iid in drop:
            self._values.pop(iid, None)
        self._selection = tuple(iid for iid in self._selection if iid not in drop)

    def insert(self, _parent, index, iid=None, values=(), **_kw):
        key = str(len(self._items)) if iid is None else str(iid)
        if key in self._values:
            self._items = [item for item in self._items if item != key]
        if index == "end" or not isinstance(index, int):
            self._items.append(key)
        else:
            self._items.insert(max(0, min(len(self._items), index)), key)
        self._values[key] = tuple(values)
        return key

    def item(self, iid, option=None, **_kw):
        values = self._values.get(str(iid), ())
        if option == "values":
            return values
        if option is None:
            return {"values": values}
        return ""

    def selection(self):
        return self._selection

    def selection_set(self, *items):
        if len(items) == 1 and isinstance(items[0], (list, tuple, set)):
            items = tuple(items[0])
        wanted = [str(item) for item in items if str(item) in self._values]
        self._selection = tuple(wanted)

    def selection_remove(self, *items):
        drop = {str(item) for item in items}
        self._selection = tuple(iid for iid in self._selection if iid not in drop)

    def see(self, _item):
        return None

    def focus(self, _item=None):
        return self._selection[0] if self._selection else ""

    def exists(self, item):
        return str(item) in self._values


def init_legacy_editor_stubs(app):
    """Initialize lightweight state and headless tree stores for deferred
    legacy Camera, Look, and Scene tabs so project loading, controller polling,
    exporting, and in-game F8 dispatch never require their Tk widgets."""
    root = app.root
    app._legacy_tabs_built = set()
    app.camera_view = None
    app.look_view = None
    app.scene_view = None
    app.camera_page = None
    app.look_page = None
    app.scene_page = None
    app.camera_curve_workspace = None
    app.position_curve = None
    app.rotation_curve = None
    app.aspect_curve = None
    app.capture_buttons = []
    app._attach_players = {}
    app.camera_tree = VirtualTree()
    app.track_tree = VirtualTree()
    app.value_tree = VirtualTree()
    app.setup_tree = VirtualTree()
    app.fixed_dialog = None
    app.attach_enabled = tk.BooleanVar(root, value=False)
    app.attach_player = tk.StringVar(root, value="")
    app.attach_point = tk.StringVar(root, value="Eyes")
    app.attach_bone = tk.StringVar(root, value="head")
    app.attach_vars = {
        name: tk.StringVar(root, value="0")
        for name in ("x", "y", "z", "pitch", "yaw", "roll")
    }
    app.attach_smoothing = tk.StringVar(root, value="0")
    app.attach_hide = tk.BooleanVar(root, value=True)
    app.attach_lock_vertical_aim = tk.BooleanVar(root, value=False)
    app.attach_clearance = tk.StringVar(root, value="Exact offset")
    app.source_blend = tk.StringVar(root, value="0")
    app.citadel_enabled = tk.BooleanVar(root, value=False)
    app.citadel_sensor = tk.DoubleVar(root, value=1.0)
    app.citadel_sensor_text = tk.StringVar(root, value="Sensor size · 1.00")
    app.citadel_focus_internal = tk.DoubleVar(root, value=0.0)
    app.citadel_focus_text = tk.StringVar(root, value="Focus distance · 200 in")


def build_library(app):
    from .ui.library_page import LibraryActions, LibraryPage, LibraryState

    state = LibraryState(
        camera_driver=app.camera_driver,
        demo_path=app.demo_path,
        game_path=app.game_path,
        hotkey_enabled=app.hotkey_enabled,
        hotkey_label=app.hotkey_label,
        path_summary=app.path_summary,
        project_text=app.project_text,
        replay_search=app.replay_search,
        replay_sort=app.replay_sort,
        startup_progress=app.startup_progress,
        session_mode=app.session_mode,
        stage_map=app.stage_map,
        skip_game_mods=getattr(app, "skip_game_mods", None),
        classic_map_no_snow=getattr(app, "classic_map_no_snow", None),
        custom_map_vpk=getattr(app, "custom_map_vpk", None),
        custom_map_note=getattr(app, "custom_map_note", None),
    )
    commands = LibraryActions(
        browse_demo=app._browse_demo,
        browse_game=app._browse_game,
        cancel_startup=app._cancel_startup,
        filter_replays=app._filter_replays,
        refresh_replays=app._refresh_replays,
        repair_replay=app._repair_selected_replay,
        select_replay=app._select_replay,
        start_editing_session=app._start_editing_session,
        toggle_capture_hotkey=app._toggle_capture_hotkey,
        tree=app._tree,
        use_selected_replay=app._use_selected_replay,
        new=app.new,
        open=app.open,
        rename=app.rename,
        save=app.save,
        stop_session=lambda: app._session_operation("Stopping", app.controller.stop),
        save_as=lambda: app.save(save_as=True),
        save_skip_game_mods=getattr(app, "_save_skip_game_mods", None),
        save_classic_map_no_snow=getattr(app, "_save_classic_map_no_snow", None),
        open_seasonal_map_dialog=getattr(app, "_open_seasonal_map_dialog", None),
        open_fast_replay_panel=getattr(app, "_open_fast_replay_panel", None),
        open_recent_shot=getattr(app, "_open_recent_demo_shot", None),
        fetch_match_replay=getattr(app, "_open_match_fetch_dialog", None),
        browse_custom_map=getattr(app, "_browse_custom_map", None),
        clear_custom_map=getattr(app, "_clear_custom_map", None),
    )
    view = LibraryPage(app.setup_tab, state, commands)
    app.library_view = view
    app.cancel_startup_button = view.cancel_startup_button
    app.home_camera_driver_combo = view.home_camera_driver_combo
    app.library_page = view.library_page
    app.play_replay_button = view.play_replay_button
    app.replay_tree = view.replay_tree
    app.selected_replay_text = view.selected_replay_text
    app.startup_bar = view.startup_bar
    app.stage_map_combo = view.stage_map_combo
    app.skip_game_mods_toggle = view.skip_game_mods_toggle
    app.classic_map_no_snow_toggle = view.classic_map_no_snow_toggle
    app.seasonal_map_button = view.seasonal_map_button
    app.fetch_match_button = view.fetch_match_button
    refresh_seasonal = getattr(app, "_refresh_seasonal_map_status", None)
    if callable(refresh_seasonal):
        refresh_seasonal()
    app._build_advanced_startup()


def build_camera(app):
    from .gui import ASPECT_PRESETS, FIELD_LABELS, FIELDS
    from .ui.camera_page import CameraActions, CameraPage, CameraState

    state = CameraState(
        capture_mode=app.capture_mode,
        segment_seconds=app.segment_seconds,
        hotkey_label=app.hotkey_label,
        hotkey_enabled=app.hotkey_enabled,
        project_text=app.project_text,
        path_summary=app.path_summary,
        lens_interpolation=app.lens_interpolation,
        interpolation=app.interpolation,
        selected_text=app.selected_text,
        standard_aspect=app.standard_aspect,
        key_vars=app.key_vars,
        aspect_presets=tuple(ASPECT_PRESETS),
        tree_fields=FIELDS,
        tree_labels=FIELD_LABELS,
    )
    commands = CameraActions(
        start_path_here=app._start_path_here,
        capture_here=app.capture_here,
        replace_camera_here=app._replace_camera_here,
        replace_camera_time_here=app._replace_camera_time_here,
        show_keybinds=app._show_keybinds,
        capture_mode_changed=app._capture_mode_changed,
        toggle_capture_hotkey=app._toggle_capture_hotkey,
        tree=app._tree,
        select_key=app._select_key,
        delete_key=app._delete_key,
        apply_options=app._apply_options,
        open_coordinates=app._open_coordinates,
        open_camera_rigs=app._open_camera_rigs,
        update_key=app._update_key,
        reset_aspect=app._reset_aspect,
        apply_selected=app._apply_selected,
        open_bone_picker=app._open_bone_picker,
        cancel_bone_picker=app._cancel_bone_picker,
        attach_point_picker=app._attach_point_picker,
        apply_attach=app._apply_attach,
        change_unified_curve=app._change_unified_curve,
        select_curve_key=app._select_curve_key,
        reset_rotation_curve=app._reset_rotation_curve,
        change_camera_tangent=app._change_camera_tangent,
        change_camera_ease=app._change_camera_ease,
        change_speed_curve=app._change_speed_curve,
        preview_camera_curve=app._preview_camera_curve,
        curve_context=lambda: (app.shot_history.session_id, app.shot_history.revision),
        anim_curve_context=app._anim_curve_context,
        edit_anim_curve=app._edit_anim_curve,
    )
    view = CameraPage(app.camera_tab, state, commands)
    app.camera_view = view
    for name in ("camera_page", "playback_host", "capture_card", "cameras_card", "curves_card", "selected_card",
                 "attach_card", "capture_buttons", "capture_hotkey_checkbox", "segment_entry",
                 "camera_tree", "camera_curve_workspace", "position_curve", "rotation_curve", "aspect_curve",
                 "camera_curve_tabs", "path_curve_mode", "lens_curve_mode", "lens_entry", "standard_combo",
                 "more_button", "attach_checkbox", "attach_player_combo", "attach_point_combo", "attach_bone_combo",
                 "bone_row", "attach_note", "attach_enabled", "attach_player", "attach_point", "attach_bone",
                 "attach_vars", "attach_smoothing", "attach_hide", "attach_clearance", "source_blend",
                 "attach_lock_vertical_aim",
                 "timeline_view"):
        setattr(app, name, getattr(view, name))
    app.capture_hotkey_checkboxes.append(view.capture_hotkey_checkbox)
    app._attach_players = {}
    app._playback_hosts[str(app.camera_tab)] = view.playback_host


def build_look(app):
    from .debug_view import DEBUG_VIEW_IDS, DEBUG_VIEW_LABELS
    from .particles import PARTICLE_INTENSITY_MAX, PARTICLE_INTENSITY_MIN, PARTICLE_LABELS
    from .ui.look_page import LookActions, LookPage, LookState

    state = LookState(
        confetti_enabled=app.confetti_enabled,
        particles_preset=app.particles_preset,
        particles_intensity=app.particles_intensity,
        confetti_spawn_height=app.confetti_spawn_height,
        confetti_despawn_on_ground=app.confetti_despawn_on_ground,
        track_name=app.track_name,
        track_mode=app.track_mode,
        restore_value=app.restore_value,
        track_time=app.track_time,
        track_value=app.track_value,
        particle_labels=tuple(PARTICLE_LABELS[name] for name in PARTICLE_LABELS),
        intensity_unit=f"x ({PARTICLE_INTENSITY_MIN:g}–{PARTICLE_INTENSITY_MAX:g})",
        debug_view=app.debug_view,
        debug_view_labels=tuple(DEBUG_VIEW_LABELS[key] for key in DEBUG_VIEW_IDS),
    )
    commands = LookActions(
        citadel_dof_preset=app._dof_preset,
        remove_track=app._remove_track,
        select_track=app._select_track,
        create_track=app._create_track,
        update_track=app._update_track,
        select_value=app._select_value,
        put_value=app._put_value,
        delete_value=app._delete_value,
        particles_changed=app._particles_changed,
        toggle_citadel_dof=app._toggle_citadel_dof,
        sensor_changed=app._citadel_sensor_changed,
        sensor_commit=app._citadel_sensor_commit,
        focus_changed=app._citadel_focus_changed,
        focus_commit=app._citadel_focus_commit,
        show_fixed_values=app._show_fixed_values,
        debug_view_changed=app._debug_view_changed,
        tree=app._tree,
    )
    view = LookPage(app.cvar_tab, state, commands)
    app.look_view = view
    for name in ("look_page", "track_tree", "value_tree", "citadel_dof_checkbox", "citadel_sensor_scale",
                 "citadel_focus_scale", "citadel_enabled", "citadel_sensor", "citadel_sensor_text",
                 "citadel_focus_internal", "citadel_focus_text", "debug_card", "debug_view_combo"):
        setattr(app, name, getattr(view, name))
    app._playback_hosts[str(app.cvar_tab)] = view.playback_host


def build_scene(app):
    from . import skybox, vpk_models
    from . import weather as w
    from .ui.scene_page import (BUILD_UP_INFO, LENS_MOTION_INFO, WET_GROUND_INFO, Control,
                                SceneActions, ScenePage, SceneState)

    controls = {
        "Weather": (
            Control("intensity", "Intensity", w.INTENSITY_MIN, w.INTENSITY_MAX, "{:.2f}", widest="0.00"),
            Control("build_up", "Build-up", w.BUILD_UP_MIN, w.BUILD_UP_MAX, "{:.0f}", " s", widest="000",
                    info=BUILD_UP_INFO),
            Control("gusts", "Gusts", w.GUSTS_MIN, w.GUSTS_MAX, "{:.2f}", widest="0.00")),
        "Precipitation": (
            Control("flake_size", "Size", w.FLAKE_SIZE_MIN, w.FLAKE_SIZE_MAX, "{:.2f}", "x", widest="0.00"),
            Control("density", "Density", w.DENSITY_MIN, w.DENSITY_MAX, "{:.2f}", "x", widest="0.00")),
        "Wind": (
            Control("wind_direction", "Direction", 0.0, 360.0, "{:.0f}", "°", widest="000"),
            Control("wind_speed", "Speed", w.WIND_SPEED_MIN, w.WIND_SPEED_MAX, "{:.0f}", " u/s", widest="000")),
        "Ground and Haze": (
            Control("coating", "Coating", w.COATING_MIN, w.COATING_MAX, "{:.2f}", widest="0.00"),
            Control("height_ceiling", "Ceiling", w.HEIGHT_CEILING_MIN, w.HEIGHT_CEILING_MAX, "{:.0f}", " u",
                    widest="000"),
            Control("wet_ground", "Wet ground", w.WET_GROUND_MIN, w.WET_GROUND_MAX, "{:.2f}",
                    widest="0.00", info=WET_GROUND_INFO)),
        "Lens": (
            Control("lens_amount", "Amount", w.LENS_AMOUNT_MIN, w.LENS_AMOUNT_MAX, "{:.2f}", widest="0.00"),
            Control("lens_size", "Drop size", w.LENS_SIZE_MIN, w.LENS_SIZE_MAX, "{:.2f}", "x", widest="0.00"),
            Control("lens_slide", "Slide", w.LENS_SLIDE_MIN, w.LENS_SLIDE_MAX, "{:.2f}", widest="0.00"),
            Control("lens_trails", "Trails", w.LENS_TRAILS_MIN, w.LENS_TRAILS_MAX, "{:.2f}", widest="0.00"),
            Control("lens_refraction", "Refraction", w.LENS_REFRACTION_MIN, w.LENS_REFRACTION_MAX,
                    "{:.2f}", widest="0.00"),
            Control("lens_softness", "Softness", w.LENS_SOFTNESS_MIN, w.LENS_SOFTNESS_MAX, "{:.2f}",
                    widest="0.00"),
            Control("lens_motion_reaction", "Motion reaction", w.LENS_MOTION_MIN, w.LENS_MOTION_MAX,
                    "{:.2f}", widest="0.00", info=LENS_MOTION_INFO)),
    }
    state = SceneState(
        preset=app.weather_preset,
        values=app.weather_values,
        include_in_effects=app.weather_include_effects,
        hero_wakes=app.weather_hero_wakes,
        lens_rain=app.weather_lens_rain,
        hero_tracks=app.weather_hero_tracks,
        quality=app.weather_quality,
        quality_labels=tuple(w.WEATHER_QUALITY_LABELS[q] for q in w.WEATHER_QUALITY_IDS),
        preset_labels=tuple(w.WEATHER_LABELS[preset] for preset in w.WEATHER_IDS),
        controls=controls,
        mode=app.scene_mode,
        category=app.scene_object_category,
        category_labels=vpk_models.CATEGORY_FILTERS,
        catalog_status=app.scene_catalog_status,
        object_count=app.scene_object_count,
        object_vars=app.scene_object_vars,
        atmosphere=app.atmosphere_values,
        atmosphere_controls=(
            Control("fog_alpha", "Opacity", 0.0, 100.0, "{:.0f}", "%", widest="000",
                    info="0% turns the fog layer off."),
            Control("fog_start", "Start", w.FOG_START_MIN, w.FOG_START_MAX, "{:.0f}", " u",
                    widest="00000", info="No fog nearer than this."),
            Control("fog_end", "End", w.FOG_END_MIN, w.FOG_END_MAX, "{:.0f}", " u", widest="00000",
                    info="The fog is nearly full at this distance."),
            Control("sky_yaw", "Yaw", w.SKY_YAW_MIN, w.SKY_YAW_MAX, "{:.0f}", "\u00b0", widest="000"),
            Control("sky_exposure", "Exposure", w.SKY_EXPOSURE_MIN, w.SKY_EXPOSURE_MAX, "{:.2f}", "x",
                    widest="0.00")),
        fog_color=app.fog_color_text,
        sky=app.sky_choice,
        sky_labels=tuple(skybox.SKY_LABELS[sky] for sky in skybox.SKY_IDS),
        sky_status=app.sky_status,
    )
    view = ScenePage(app.scene_tab, state, SceneActions(
        weather_changed=app._weather_changed,
        mode_changed=app._scene_mode_changed,
        catalog_changed=app._scene_catalog_changed,
        add_prop=app._scene_add_prop,
        add_light=app._scene_add_light,
        select_object=app._scene_select_object,
        delete_object=app._scene_delete_object,
        duplicate_object=app._scene_duplicate_object,
        clear_objects=app._scene_clear_objects,
        confirm_clear=app._scene_confirm_clear,
        toggle_favorite=app._scene_toggle_favorite,
        focus_camera=app._scene_focus_camera,
        aim_from_camera=app._scene_aim_from_camera,
        object_changed=app._scene_object_changed,
        key_object=app._scene_key_object,
        request_thumbnails=app._scene_request_thumbnails,
        thumbnail_file=app._scene_thumbnail_file,
        atmosphere_changed=app._atmosphere_changed,
        fog_color_pick=app._fog_color_pick,
        fog_reset=lambda: app._atmosphere_reset(sky=False),
        sky_browse=app._sky_browse,
        sky_reset=lambda: app._atmosphere_reset(sky=True),
        import_custom_mesh=app._scene_import_custom_mesh,
        add_custom_mesh=app._scene_add_custom_mesh,
        add_text3d=app._scene_add_text3d,
        list_custom_meshes=app._scene_list_custom_meshes,
    ))
    app.scene_view = view
    app.scene_page = view.scene_page
    app._playback_hosts[str(app.scene_tab)] = view.playback_host


def build_playback(app, parent):
    from .ui.playback_card import PlaybackActions, PlaybackCard, PlaybackState

    state = PlaybackState(
        shot_time=app.shot_time,
        time_text=app.time_text,
        speed=app.speed,
        hide_hud=app.hide_hud,
        frozen=app.frozen,
        seek_relief=app.seek_relief,
        rate=app.rate,
        smoothing=app.smoothing,
    )
    commands = PlaybackActions(
        slide=app._slide,
        set_dragging=lambda flag: setattr(app, "dragging", flag),
        play=app._play,
        pause=lambda: app._session_operation("Pausing", app.controller.pause),
        stop=lambda: app._session_operation("Stopping", app.controller.stop),
        apply_playback_speed=app._apply_playback_speed,
        set_seek_relief=app._set_seek_relief,
        apply_frame=app._apply_frame,
        seek=app._seek,
    )
    view = PlaybackCard(parent, state, commands)
    app.playback_view = view
    for name in ("timeline_frame", "timeline_body", "slider", "time_entry", "speed_combo", "rate_combo",
                 "smoothing_row", "smoothing_combo", "playback_disclosure", "play_button", "pause_button",
                 "stop_button", "preview_frame_button", "seek_button"):
        setattr(app, name, getattr(view, name))
    app._smoothing_packed = True


def build_settings(app):
    from .ui.settings_page import SettingsActions, SettingsPage, SettingsState

    state = SettingsState(
        game_path=app.game_path,
        replay_folder=app.replay_folder,
        reshade_runtime_path=app.reshade_runtime_path,
        reshade_status_text=app.reshade_status_text,
        show_log=app.show_log,
        auto_updates_initial=app.app_settings.auto_updates,
        allow_mod_overrides_initial=app.app_settings.allow_mod_overrides,
        discord_presence_initial=app.app_settings.discord_presence,
        nvidia_dlss_initial=app.app_settings.nvidia_dlss,
        ui_scale_initial=getattr(app.app_settings, "ui_scale", "auto"),
        show_legacy_desktop_editors_initial=bool(getattr(app.app_settings, "full_editor", False)),
        show_legacy_desktop_editors=getattr(app, "show_legacy_desktop_editors", None),
    )
    commands = SettingsActions(
        browse_game=app._browse_game,
        browse_replay_folder=app._browse_replay_folder,
        browse_reshade=app._browse_reshade,
        browse_reshade_library=app._browse_reshade_library,
        check_updates=app._check_updates,
        configure_reshade=app._configure_reshade,
        diagnostics=app._diagnostics,
        disable_reshade=app._disable_reshade,
        forget_reshade=app._forget_reshade,
        open_advanced_startup=app._open_advanced_startup,
        open_launch_options=app._open_launch_options,
        recover_game_config=app._recover_game_config,
        save_layout_paths=app._save_layout_paths,
        save_mod_preference=app._save_mod_preference,
        save_update_preference=app._save_update_preference,
        save_discord_preference=app._save_discord_preference,
        save_dlss_preference=app._save_dlss_preference,
        select_reshade_runtime=app._select_reshade_runtime,
        toggle_log=app._toggle_log,
        show_reshade_keybinds=lambda: app._show_keybinds("reshade"),
        open_reshade_custom_folder=app._open_reshade_custom_folder,
        open_reshade_log=getattr(app, "_open_reshade_log", None),
        configure_reshade_depth=getattr(app, "_configure_reshade_depth", None),
        refresh_previews=getattr(app, "_refresh_character_previews", None),
        save_ui_scale=getattr(app, "_save_ui_scale_preference", None),
        restart_app=getattr(app, "_restart_for_ui_scale", None),
        save_legacy_editors=getattr(app, "_save_legacy_editors_preference", None),
    )
    view = SettingsPage(app.settings_tab, state, commands, root=app.root, on_error=app._error)
    app.settings_view = view
    app.legacy_editors_checkbox = view.legacy_editors_checkbox
    app.auto_updates = view.auto_updates
    app.nvidia_dlss = view.nvidia_dlss
    app.discord_presence = view.discord_presence
    app.discord_status = view.discord_status
    app.allow_mod_overrides = view.allow_mod_overrides
    app.graphics_profiles = view.graphics_profiles
    app.reshade_browse_button = view.reshade_browse_button
    app.reshade_library_button = view.reshade_library_button
    app.reshade_custom_folder_button = view.reshade_custom_folder_button
    app.reshade_log_button = view.reshade_log_button
    app.reshade_depth_button = view.reshade_depth_button
    app.reshade_card = view.reshade_card
    app.reshade_configure_button = view.reshade_configure_button
    app.reshade_disable_button = view.reshade_disable_button
    app.reshade_forget_button = view.reshade_forget_button
    app.reshade_path_entry = view.reshade_path_entry
    app.settings_page = view.settings_page
    app.update_check_button = view.update_check_button
    app.update_status = view.update_status
    app.game_card = view.game_card
    app.profiles_card = view.profiles_card
    app.updates_card = view.updates_card
    app.display_card = view.display_card
    app.ui_scale_choice = view.ui_scale_choice
    app.ui_scale_combo = view.ui_scale_combo
    app.ui_scale_status = view.ui_scale_status
    app.tools_card = view.tools_card


def build_export(app):
    from .file_ops import OUTPUT_TEMPLATE_PRESETS
    from .ui.export_page import ExportActions, ExportPage, ExportState
    from .video_export import CODEC_CHOICES, CONTAINER_CHOICES, BITRATE_PRESETS

    state = ExportState(
        ffmpeg_path=app.ffmpeg_path,
        video_bitrate=app.video_bitrate,
        video_codec=app.video_codec,
        video_format=app.video_format,
        player_processing=app.player_processing,
        players_scratch=app.players_scratch,
        video_depth=app.video_depth,
        video_depth_exr=app.video_depth_exr,
        video_export_speed=app.video_export_speed,
        video_fixed_step=app.video_fixed_step,
        video_fps=app.video_fps,
        video_game_audio=app.video_game_audio,
        video_layer_effects=app.video_layer_effects,
        video_layer_players=app.video_layer_players,
        video_layer_npcs=getattr(app, "video_layer_npcs", None),
        video_layer_world=app.video_layer_world,
        video_clean_world_plate=app.video_clean_world_plate,
        video_world_hide_shadows=getattr(app, "video_world_hide_shadows", None),
        video_players_edge_aa=getattr(app, "video_players_edge_aa", None),
        video_layer_sky=app.video_layer_sky,
        video_path=app.video_path,
        video_pov_duration=app.video_pov_duration,
        video_reconstructed_audio=app.video_reconstructed_audio,
        video_source=app.video_source,
        video_status_text=app.video_status_text,
        video_ae_camera=app.video_ae_camera,
        video_usd_camera=app.video_usd_camera,
        video_hlae_camera=getattr(app, "video_hlae_camera", None),
        video_sfx_ref=app.video_sfx_ref,
        export_loop_range=getattr(app, "export_loop_range", None),
        speed_curve_project=lambda: getattr(app, "project", None),
        video_shutter_samples=getattr(app, "video_shutter_samples", None),
        video_shutter_angle=getattr(app, "video_shutter_angle", None),
        video_shutter_profile=getattr(app, "video_shutter_profile", None),
        video_shutter_centered=getattr(app, "video_shutter_centered", None),
        video_shutter_linear=getattr(app, "video_shutter_linear", None),
        video_odt_mode=getattr(app, "video_odt_mode", None),
        motion_blur_limit=getattr(app, "_motion_blur_limit_text", None),
        video_output_template=getattr(app, "video_output_template", None),
        output_template_choices=tuple(label for label, _tpl in OUTPUT_TEMPLATE_PRESETS),
        video_timing_sidecar=getattr(app, "video_timing_sidecar", None),
        video_save_project=getattr(app, "video_save_project", None),
        video_aov_beauty_hdr=getattr(app, "video_aov_beauty_hdr", None),
        video_aov_players_hdr=getattr(app, "video_aov_players_hdr", None),
        video_aov_normal_mode=getattr(app, "video_aov_normal_mode", None),
        video_aov_emission=getattr(app, "video_aov_emission", None),
        video_aov_shadows=getattr(app, "video_aov_shadows", None),
        video_aov_shadow_ao=getattr(app, "video_aov_shadow_ao", None),
        video_aov_compression=getattr(app, "video_aov_compression", None),
        video_aov_multipart=getattr(app, "video_aov_multipart", None),
        video_aov_crypto_hero=getattr(app, "video_aov_crypto_hero", None),
        video_aov_crypto_object=getattr(app, "video_aov_crypto_object", None),
        video_aov_crypto_material=getattr(app, "video_aov_crypto_material", None),
        codec_choices=tuple(c[1] for c in CODEC_CHOICES),
        format_choices=tuple(label for _key, label in CONTAINER_CHOICES),
        bitrate_choices=tuple(BITRATE_PRESETS),
    )
    from . import render_queue_gui, film_gui
    commands = ExportActions(
        browse_ffmpeg=app._browse_ffmpeg,
        browse_players_scratch=app._browse_players_scratch,
        browse_video=app._browse_video,
        depth_toggled=app._depth_toggled,
        layer_toggled=app._layer_toggled,
        open_output_folder=app._open_output_folder,
        play=app._play,
        save_ffmpeg_preference=app._save_ffmpeg_preference,
        start_video_recording=app._start_video_recording,
        stop_video_recording=app._stop_video_recording,
        use_bundled_ffmpeg=app._use_bundled_ffmpeg,
        video_source_changed=app._video_source_changed,
        discard_recording=lambda: app._stop_video_recording(cancel=True),
        export_blender=app._export_blender,
        cancel_blender=app._cancel_blender_export,
        export_animation_mod=app.export_animation_mod,
        export_loop_range_changed=getattr(app, "_export_loop_range_changed", None),
        output_template_changed=getattr(app, "_output_template_changed", None),
        render_queue_actions=render_queue_gui.build_render_queue_actions(app),
        film_strip_callbacks=_build_desktop_film_strip_callbacks(app),
    )
    view = ExportPage(app.export_tab, state, commands)
    app.export_view = view
    app.film_strip_panel = getattr(view, "film_strip_panel", None)
    app.render_queue_card = getattr(view, "render_queue_card", None)
    from . import screenshot_ui
    screenshot_ui.build(app, card=view.screenshot_card)
    app.export_camera_note = view.export_camera_note
    app.export_capture_card = view.export_capture_card
    app.export_page = view.export_page
    app.export_passes_card = view.export_passes_card
    app.camera_source_card = view.camera_source_card
    app.encoder_card = view.encoder_card
    app.screenshot_card = view.screenshot_card
    app.ffmpeg_card = view.ffmpeg_card
    app.recording_card = view.recording_card
    app.ffmpeg_browse_button = view.ffmpeg_browse_button
    app.ffmpeg_path_entry = view.ffmpeg_path_entry
    app.video_bitrate_combo = view.video_bitrate_combo
    app.video_browse_button = view.video_browse_button
    app.video_cancel_button = view.video_cancel_button
    app.video_codec_combo = view.video_codec_combo
    app.video_format_combo = view.video_format_combo
    app.video_format_combo.bind("<<ComboboxSelected>>", lambda _event: app._format_changed())
    app.video_codec_combo.bind("<<ComboboxSelected>>", lambda _event: app._codec_changed())
    app.player_processing_combo = view.player_processing_combo
    app.players_scratch_entry = view.players_scratch_entry
    app.players_scratch_browse = view.players_scratch_browse
    app.video_depth_checkbox = view.video_depth_checkbox
    app.video_depth_exr_checkbox = view.video_depth_exr_checkbox
    app.video_fixed_checkbox = view.video_fixed_checkbox
    app.video_blur_combo = getattr(view, "video_blur_combo", None)
    app.video_shutter_combo = getattr(view, "video_shutter_combo", None)
    app.video_fps_combo = view.video_fps_combo
    app.video_game_audio_check = view.video_game_audio_check
    app.video_audio_info = getattr(view, "video_audio_info", None)
    app.video_layer_checkboxes = view.video_layer_checkboxes
    app.video_clean_world_checkbox = getattr(view, "video_clean_world_checkbox", None)
    app.video_path_entry = view.video_path_entry
    app.video_path_entry.bind("<FocusOut>", app._remember_export_folder, add="+")
    app.video_path_entry.bind("<Return>", app._remember_export_folder, add="+")
    app.video_pov_controls = view.video_pov_controls
    app.video_pov_hint = getattr(view, "video_pov_hint", None)
    app.video_camera_options = view.video_camera_options
    app.video_pov_duration_combo = view.video_pov_duration_combo
    app.video_pov_duration_combo.bind("<<ComboboxSelected>>", app._pov_duration_changed)
    app.video_pov_duration_combo.bind("<FocusOut>", app._pov_duration_changed, add="+")
    app.video_pov_duration_combo.bind("<Return>", app._pov_duration_changed, add="+")
    app.video_reconstructed_audio_check = view.video_reconstructed_audio_check
    app.video_ae_camera_check = view.video_ae_camera_check
    app.video_usd_camera_check = view.video_usd_camera_check
    app.video_hlae_camera_check = getattr(view, "video_hlae_camera_check", None)
    app.video_sfx_ref_check = view.video_sfx_ref_check
    app.video_output_template_combo = getattr(view, "video_output_template_combo", None)
    app.video_timing_sidecar_check = getattr(view, "video_timing_sidecar_check", None)
    app.video_save_project_check = getattr(view, "video_save_project_check", None)
    app.video_source_combo = view.video_source_combo
    app.video_speed_combo = view.video_speed_combo
    app.video_start_button = view.video_start_button
    app.video_stop_button = view.video_stop_button
    app.blender_card = view.blender_card
    if view.blender_card is not None:
        app.blender_export_button = view.blender_export_button
        app.blender_cancel_button = view.blender_cancel_button
        app.blender_status_text = view.blender_status_text
    app.anim_mod_card = getattr(view, "anim_mod_card", None)
    app.anim_mod_export_button = getattr(view, "anim_mod_export_button", None)
    app.anim_mod_status_text = getattr(view, "anim_mod_status_text", None)


def _build_desktop_film_strip_callbacks(app):
    """Connect desktop ExportPage's FilmStripPanel to 4-way hot switcher, Render Queue, and DLYFLM01."""
    from pathlib import Path
    import secrets
    from . import editor_publication, film as film_mod, film_gui
    from .render_queue import RenderQueueEngine, default_desktop_queue_dir
    from .video_export import safe_stem

    def _on_add_current(film_obj):
        proj = getattr(app, "project", None)
        if proj is None:
            return None
        shot_path = getattr(app, "file_path", None)
        if shot_path is None or not Path(shot_path).is_file():
            fdir = default_desktop_queue_dir() / "film_shots"
            fdir.mkdir(parents=True, exist_ok=True)
            stem = safe_stem(getattr(proj, "name", "") or "shot")
            shot_path = fdir / f"{stem}_{secrets.token_hex(3)}.dolly.json"
            proj.save(shot_path)
        ctrl = getattr(app, "controller", None)
        stage_map = getattr(ctrl, "_stage_map", None) if ctrl is not None else None
        demo_path = str(getattr(ctrl, "_demo", "") or "") if (ctrl is not None and not stage_map) else ""
        return film_mod.film_shot_from_project(
            proj, shot_path, demo_path=demo_path or None, stage_map=stage_map
        )

    def _on_jump_to_shot(shot):
        from . import editor_dispatch, film_wire as fwire
        ctrl = getattr(app, "controller", None)
        bridge = ctrl._native_bridge() if (ctrl is not None and callable(getattr(ctrl, "_native_bridge", None))) else None
        publish_fn = getattr(app, "_publish_editor_state", None)
        if not callable(publish_fn):
            publish_fn = lambda: None
        editor_dispatch._dispatch_film_strip_action(
            app,
            {
                "action": "film_strip_action",
                "value": 1.0,
                "pose": [float(fwire.shot_hash32(shot.shot_id)), 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
            },
            bridge,
            publish_fn,
        )

    def _on_queue_and_stitch(film_obj, film_path):
        out_raw = app.video_path.get().strip() if hasattr(app, "video_path") else ""
        out_dir = Path(out_raw).parent if out_raw else default_desktop_queue_dir()
        out_path = out_dir / f"{safe_stem(film_obj.name or 'film')}_stitched.mp4"
        engine = getattr(app, "render_queue_engine", None)
        if engine is None:
            qdir = default_desktop_queue_dir()
            engine = RenderQueueEngine([], state_path=qdir / "desktop_queue.state.json")
            app.render_queue_engine = engine
        staged_custom = getattr(getattr(app.controller, "_session", None), "custom_map", None) or {}
        staged_map = staged_custom.get("map_name") if isinstance(staged_custom, dict) else None
        base_dir = Path(film_path).parent if film_path else None
        added = engine.enqueue_film(
            film_obj,
            output_path=out_path,
            film_path=film_path,
            base_dir=base_dir,
            staged_custom_map=staged_map,
        )
        if callable(getattr(app, "_refresh_render_queue_ui", None)):
            app._refresh_render_queue_ui()
        if callable(getattr(app, "_queue_start_runner", None)):
            app._queue_start_runner()
        try:
            bridge = app.controller._native_bridge() if hasattr(app, "controller") else None
            editor_publication.publish_render_queue(app, bridge=bridge, force=True)
        except Exception:
            pass
        if hasattr(app, "status_text"):
            app.status_text.set(f"Queued {len(added) - 1} shot(s) + stitch -> {out_path.name}.")

    def _on_film_changed(film_obj, film_path, preflight_report):
        app.active_film = film_obj
        app.active_film_path = film_path
        app._film_preflight_report = preflight_report
        panel = getattr(app, "film_strip_panel", None)
        app._film_dirty = bool(getattr(panel, "dirty", True))
        try:
            bridge = app.controller._native_bridge() if hasattr(app, "controller") else None
            editor_publication.publish_film_strip(app, bridge=bridge, force=True)
        except Exception:
            pass

    return film_gui.FilmStripCallbacks(
        on_add_current_shot=_on_add_current,
        on_jump_to_shot=_on_jump_to_shot,
        on_queue_and_stitch=_on_queue_and_stitch,
        on_film_changed=_on_film_changed,
    )
