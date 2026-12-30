"""Scene page view: the shot's weather or its objects and lights.

Built on the page kit (:mod:`.kit_page`) like Look: two columns and 20 px bento
gutters, with the shared Shot Playback card pinned at the bottom. A Scene-mode
card at the top switches between the two halves of the in-game Scene drawer:

- **Weather**: the cards mirror the drawer's sections one to one (preset,
  intensity, build-up and gusts; precipitation; wind; ground and haze; lens).
- **Objects and lights**: a searchable stock VPK catalog (category filter,
  thumbnail rows, light tiles), the shot's placed-object list and a selected
  object inspector for transform and light parameters.

Both editors change the same per-shot ``Project.weather`` and
``Project.objects``: an edit in game updates this page and an edit here reaches
the game straight away.

Wiring lives in ``gui_layout.py``; this module never imports the application
controller.
"""
from __future__ import annotations

from collections.abc import Callable
from collections import OrderedDict
from dataclasses import dataclass, field
import math
import tkinter as tk
from tkinter import ttk

from . import art, fonts
from .. import ui_theme
from .kit_controls import KitSlider
from .kit_page import ColumnSpec, KitPage
from .scale import px

TITLE = "Scene"
SUBTITLE = "Weather, props and lights for the shot, drawn by Dolly in game."
SCENE_COLUMNS = ColumnSpec(main=613, side=297, gap=20, main_min=520, side_min=297)
BENTO_GAP = 20
CAPTION_MIN = 120
# Kara's uniform spacing rules for both Scene halves (Law of Proximity):
#   TIGHT_GAP   = 4  only inside an atomic cluster (2nd row of filter tabs)
#   CLUSTER_GAP = 6  horizontal spacing inside an atomic cluster (tabs, XYZ, RGB)
#   ROW_GAP     = 6  sibling controls in the same section
#   SECTION_GAP = 12 distinct control groups inside one card
TIGHT_GAP = 4
CLUSTER_GAP = 6
ROW_GAP = 6
SECTION_GAP = 12

WEATHER_INFO = "Saved with the shot. Playback, scrubbing and export match exactly."
QUALITY_INFO = "Weather detail for live preview and video exports. High adds finer sand, reflections and puddle ripples."
WIND_INFO = "Moves haze, flakes and drifts around the map. Direction is where the wind blows toward."
PRECIP_INFO = "Snow, rain, sand and ash flakes. Fog and haze presets have none."
GROUND_INFO = "Coating settles where open sky is above; haze rises to the ceiling."
BUILD_UP_INFO = "Seconds from the shot start for snow, sand or wetness to settle. 0 starts settled."
SOFTNESS_INFO = ("Feathers the light, like Blender's light Radius and spot Blend: a softer cone "
                 "edge, a larger source and a gentler fade toward its range. 0 % is the hard "
                 "light. \u25c6 keys the light's look at the Anim playhead.")
LENS_MOTION_INFO = ("Camera moves push the drops: dolly forward for more hits, strafe or turn "
                    "to drag them, and fast moves streak and shed water. Follows the authored "
                    "path, so every render matches. 0 is off.")
WET_GROUND_INFO = ("Darkens flat ground with a glossy sky and sun sheen and fills puddles; hero "
                   "footsteps ripple and splash. Works with or without a weather preset; wetter in "
                   "rain. 0 is off.")
SOFT_REFLECTION_INFO = ("Sets a broad, soft highlight look with gentle intensity \u2014 great for "
                        "subtle rim and specular reflections. One Undo step.")
HERO_INFO = "Heroes part the wind, haze and flakes around them."
EFFECTS_INFO = "Weather is always in Color and World, never in Players or Depth."
ATMOSPHERE_INFO = ("A fog layer and a swapped sky for the shot. Both work with the weather Off: "
                   "the fog tints the far scene (and any weather haze), the sky replaces only "
                   "the map's far sky. Saved with the shot.")
LENS_INFO = ("Water drops land on the lens while the shot rains, run down and leave trails. "
             "Under a roof no new drops land. Drawn on Color and World only.")
TRAILS_INFO = ("Heroes leave footprints in snow, sand, dust and ash, and ripple and splash on "
               "wet ground. Dolly reads where they walk from the replay when you open it, and keeps "
               "it in its own file beside the map data. The replay itself is never changed.")
TRAILS_NONE = "Hero tracks: appear as the shot plays."
OFF_NOTICE = "Pick a preset to turn on wind, flakes and haze."
ON_NOTICE = "Also in game: F8 → Scene. Both edit the same shot."

CATALOG_INFO = ("Only Deadlock's stock pak01_dir.vpk is browsed. Models are cached in "
                "Dolly's local folder and thumbnails render in the background.")
PLACED_INFO = "Also in game: F8 → Scene → Objects and lights. Both edit the same shot."
INSPECTOR_INFO = "Lights are drawn by Dolly; props place the stock model in the scene."
CAMERA_INFO = ("Focus camera moves only the paused view to frame this object. "
               "Aim from camera points this object along your current view.")
PLAYERS_INFO = "Off by default: custom lights stay in Color and World, never the Players layer."
PLUME_LABEL = "Plume"
FOG_VOLUME_LABEL = "Fog volume"

MODE_WEATHER = "weather"
MODE_OBJECTS = "objects"


@dataclass(frozen=True)
class Control:
    key: str
    label: str
    low: float
    high: float
    fmt: str
    unit: str = ""
    widest: str = ""
    info: str = ""


@dataclass
class SceneState:
    preset: tk.Variable
    values: dict
    include_in_effects: tk.Variable
    hero_wakes: tk.Variable
    lens_rain: tk.Variable
    preset_labels: tuple
    controls: dict
    hero_tracks: tk.Variable | None = None
    quality: tk.Variable | None = None
    quality_labels: tuple = ("Standard", "High")
    mode: tk.Variable | None = None
    category: tk.Variable | None = None
    catalog_status: tk.Variable | None = None
    object_count: tk.Variable | None = None
    object_vars: dict = field(default_factory=dict)
    category_labels: tuple = ("All", "Favorites", "Props", "Street", "Architecture",
                              "Vehicles", "Foliage", "Misc", "Characters")
    light_labels: tuple = ("Omni", "Spot", "Directional", "Ortho", "Barn")
    max_objects: int = 64
    atmosphere: dict = field(default_factory=dict)
    atmosphere_controls: tuple = ()
    fog_color: tk.Variable | None = None
    sky: tk.Variable | None = None
    sky_labels: tuple = ()
    sky_status: tk.Variable | None = None


@dataclass(frozen=True)
class SceneActions:
    weather_changed: Callable[..., object]
    mode_changed: Callable[..., object] = lambda *_a: None
    catalog_changed: Callable[..., object] = lambda *_a: None
    add_prop: Callable[..., object] = lambda *_a: None
    add_light: Callable[..., object] = lambda *_a: None
    select_object: Callable[..., object] = lambda *_a: None
    delete_object: Callable[..., object] = lambda *_a: None
    duplicate_object: Callable[..., object] = lambda *_a: None
    clear_objects: Callable[..., object] = lambda *_a: None
    confirm_clear: Callable[..., object] = lambda *_a: False
    toggle_favorite: Callable[..., object] = lambda *_a: None
    focus_camera: Callable[..., object] = lambda *_a: None
    aim_from_camera: Callable[..., object] = lambda *_a: None
    object_changed: Callable[..., object] = lambda *_a: None
    key_object: Callable[..., object] = lambda *_a: None
    request_thumbnails: Callable[..., object] = lambda *_a: None
    thumbnail_file: Callable[..., object] = lambda *_a: ""
    atmosphere_changed: Callable[..., object] = lambda *_a: None
    fog_color_pick: Callable[..., object] = lambda *_a: None
    fog_reset: Callable[..., object] = lambda *_a: None
    sky_browse: Callable[..., object] = lambda *_a: None
    sky_reset: Callable[..., object] = lambda *_a: None
    import_custom_mesh: Callable[..., object] = lambda *_a: None
    add_custom_mesh: Callable[..., object] = lambda *_a: None
    add_text3d: Callable[..., object] = lambda *_a: None
    list_custom_meshes: Callable[..., object] = lambda *_a: ()


class ScenePage:
    def __init__(self, parent, state: SceneState, commands: SceneActions):
        page = self.scene_page = KitPage(parent, columns=SCENE_COLUMNS, pinned=True, fade=True)
        page.pack(fill="both", expand=True)
        s = page.scale
        page.CARD_GAP = BENTO_GAP
        main, side = page.columns()
        self.sliders: dict[str, KitSlider] = {}
        self.captions: dict[str, tk.StringVar] = {}
        self._state = state
        self._commands = commands
        self._mode = MODE_WEATHER
        self._thumb_images: dict[str, tk.Image] = {}
        self._preview_image = None
        self._thumb_job = None
        self._thumb_polls = 0
        self._refreshing = False
        self._selected_object = -1
        self._catalog: dict[int, object] = {}
        body = fonts.font(page, "body")

        mode_card = self.mode_card = main.add_card("Scene", info=SUBTITLE)
        row = mode_card.row(height=30)
        self.weather_tab = row.widget(
            ttk.Button(row.host, text="Weather", style="Kit.Tab.Selected.TButton",
                       command=lambda: self._mode_changed(MODE_WEATHER)), width=110)
        row.gap(CLUSTER_GAP)
        self.objects_tab = row.widget(
            ttk.Button(row.host, text="Objects and lights", style="Kit.Tab.TButton",
                       command=lambda: self._mode_changed(MODE_OBJECTS)), width=170)
        self.mode_hint = tk.StringVar(page, "")

        def caption_width(controls):
            widest = max(body.measure(self._caption(c, c.widest or c.fmt.format(c.high))) for c in controls)
            return max(CAPTION_MIN, math.ceil(widest / s))

        def sliders(card, controls, first_top=None, values=None, target=None, changed=None):
            values = state.values if values is None else values
            target = self.sliders if target is None else target
            changed = commands.weather_changed if changed is None else changed
            width = caption_width(controls)
            for index, control in enumerate(controls):
                variable = values[control.key]
                text = self.captions[control.key] = tk.StringVar(page, self._caption(control, variable.get()))
                variable.trace_add("write", lambda *_a, c=control, v=variable, t=text:
                                   t.set(self._caption(c, self._safe(v, c))))
                row = card.row(top=first_top if index == 0 else 5)
                row.label(textvariable=text, width=width, info=control.info or None)
                row.gap(10)
                slider = row.widget(
                    KitSlider(row.host, from_=control.low, to=control.high, variable=variable,
                              command=lambda _value: None), width="fill")
                slider.bind("<ButtonRelease-1>", lambda _event: changed(), add="+")
                slider.bind("<KeyRelease>", lambda _event: changed(), add="+")
                target[control.key] = slider

        weather = self.weather_card = main.add_card("Weather", info=WEATHER_INFO)
        row = weather.row()
        row.label("Preset", width=55)
        row.gap(10)
        self.preset_combo = row.combo(state.preset, tuple(state.preset_labels),
                                      on_select=lambda _event: commands.weather_changed())
        quality_var = state.quality if state.quality is not None else tk.StringVar(page, state.quality_labels[0])
        qrow = weather.row(top=8)
        qrow.label("Quality", width=55, info=QUALITY_INFO)
        qrow.gap(10)
        self.quality_combo = qrow.combo(quality_var, tuple(state.quality_labels),
                                        on_select=lambda _event: commands.weather_changed())
        self.notice = tk.StringVar(page, OFF_NOTICE)
        weather.row(height=18).label(textvariable=self.notice, tone="dim")
        sliders(weather, state.controls["Weather"])

        precip = self.precip_card = side.add_card("Precipitation", info=PRECIP_INFO)
        sliders(precip, state.controls["Precipitation"])

        wind = self.wind_card = main.add_card("Wind", info=WIND_INFO)
        sliders(wind, state.controls["Wind"])
        self.hero_checkbox = wind.row(top=10, height=18).check(
            "Hero wakes", state.hero_wakes, commands.weather_changed, info=HERO_INFO)

        ground = self.ground_card = side.add_card("Ground and Haze", info=GROUND_INFO)
        sliders(ground, state.controls["Ground and Haze"])
        self.effects_checkbox = ground.row(top=10, height=18).check(
            "Include in Effects layer", state.include_in_effects, commands.weather_changed, info=EFFECTS_INFO)
        tracks = state.hero_tracks if state.hero_tracks is not None else tk.BooleanVar(page, True)
        self.tracks_checkbox = ground.row(top=10, height=18).check(
            "Hero tracks", tracks, commands.weather_changed, info=TRAILS_INFO)
        self.trails_status = tk.StringVar(page, TRAILS_NONE)
        ground.row(top=5, height=18).label(textvariable=self.trails_status, tone="dim")

        lens = self.lens_card = main.add_card("Lens", info=LENS_INFO)
        self.lens_checkbox = lens.row(height=18).check(
            "Rain on the lens", state.lens_rain, commands.weather_changed)
        sliders(lens, state.controls["Lens"], first_top=10)

        self.atmosphere_sliders: dict[str, KitSlider] = {}
        self.atmosphere_card = None
        if state.atmosphere_controls and state.sky is not None and state.fog_color is not None:
            atmo = self.atmosphere_card = side.add_card("Sky and Fog", info=ATMOSPHERE_INFO)
            row = atmo.row()
            row.label("Fog", width=55)
            row.gap(10)
            row.label(textvariable=state.fog_color, tone="muted")
            row.gap(10)
            self.fog_color_button = row.button("Colour\u2026", lambda: commands.fog_color_pick())
            row.gap(CLUSTER_GAP)
            self.fog_reset_button = row.button("Reset", lambda: commands.fog_reset())
            fog_controls = tuple(c for c in state.atmosphere_controls if c.key.startswith("fog_"))
            sky_controls = tuple(c for c in state.atmosphere_controls if c.key.startswith("sky_"))
            sliders(atmo, fog_controls, first_top=8, values=state.atmosphere,
                    target=self.atmosphere_sliders, changed=commands.atmosphere_changed)
            row = atmo.row(top=12)
            row.label("Sky", width=55)
            row.gap(10)
            self.sky_combo = row.combo(state.sky, tuple(state.sky_labels),
                                       on_select=lambda _event: commands.atmosphere_changed())
            row.gap(CLUSTER_GAP)
            self.sky_browse_button = row.button("Browse\u2026", lambda: commands.sky_browse())
            if state.sky_status is not None:
                atmo.row(top=5, height=18).label(textvariable=state.sky_status, tone="dim")
            sliders(atmo, sky_controls, first_top=8, values=state.atmosphere,
                    target=self.atmosphere_sliders, changed=commands.atmosphere_changed)
            self.sky_reset_button = atmo.row(top=10).button("Reset sky", lambda: commands.sky_reset())
        self._weather_bento = (
            [((mode_card, weather), (precip,)), ((wind, lens), (ground, self.atmosphere_card))]
            if self.atmosphere_card is not None
            else [((mode_card, weather), (precip,)), ((wind, lens), (ground,))]
        )
        self._build_objects(page, main, side, state, commands)
        self._objects_bento = [((mode_card, self.catalog_card),
                                (self.placed_card, self.inspector_card, self.light_card,
                                 self.custom_mesh_card))]
        page.bento(self._weather_bento)
        self.playback_host = page.host_card("Shot Playback", where="dock", art=art.playback_art)
        page.bind("<Destroy>", self._cancel_thumbs, add="+")
        page.watch_focus()
        self.set_mode(MODE_WEATHER)

    def _object_var(self, state, name, factory, value):
        variable = state.object_vars.get(name)
        if variable is None:
            variable = state.object_vars[name] = factory(self.scene_page, value=value)
        return variable

    def _build_objects(self, page, main, side, state, commands):
        s = page.scale
        t = ui_theme.TOKENS
        self._catalog_status = state.catalog_status or tk.StringVar(page, "Open Objects and lights.")
        self._object_count = state.object_count or tk.StringVar(page, "0 / 64")
        self._catalog_source = "props"
        self._char_subcategory = tk.StringVar(page, "Heroes")
        self._selected_model_id: int | None = None
        self._selected_light_label: str | None = None
        self._selected_custom_id: str | None = None
        self._custom_rows: list = []
        self._tile_rects: list[tuple[int, int, int, int, str, object]] = []
        self._tile_star_rects: list[tuple[int, int, int, int, int]] = []
        self._tile_items: dict[tuple[str, object], dict] = {}
        self._tile_hover_key: tuple[str, object] | None = None
        self._tile_rows: list = []
        self._grid_thumbs: OrderedDict[str, tk.Image] = OrderedDict()
        self._placed_tree_rows: list[tuple[str, str]] = []

        catalog = self.catalog_card = main.add_card("Asset browser", info=CATALOG_INFO,
                                                    edge="card_edge_pinned")
        catalog.trailing.label("", textvariable=self._catalog_status, tone="dim")

        row = catalog.row(height=30)
        self.source_buttons: dict[str, ttk.Button] = {}
        for idx, (src_key, src_label) in enumerate((
            ("props", "Props"), ("characters", "Characters"),
            ("lights", "Lights"), ("custom", "Custom"),
        )):
            if idx:
                row.gap(CLUSTER_GAP)
            btn = row.widget(
                ttk.Button(row.host, text=src_label,
                           style="Kit.Tab.Selected.TButton" if idx == 0 else "Kit.Tab.TButton",
                           command=lambda k=src_key: self._source_changed(k)),
                width=100)
            self.source_buttons[src_key] = btn

        row = catalog.row(top=SECTION_GAP)
        self._search_var = self._object_var(state, "search", tk.StringVar, "")
        self.catalog_search = row.entry(self._search_var)
        self._search_trace = self._search_var.trace_add(
            "write", lambda *_args: None if self._refreshing else commands.catalog_changed())
        self.catalog_search.bind("<Destroy>", lambda _e: self._cleanup_search_trace(), add="+")
        row.gap(CLUSTER_GAP)
        self._category = state.category or tk.StringVar(page, "All")
        from .. import vpk_models
        self._filter_var = tk.StringVar(page, self._category.get() or "All")
        self.category_combo = row.combo(self._filter_var, vpk_models.PROP_CATEGORY_FILTERS,
                                        width=156, on_select=self._filter_combo_selected)
        self.category_buttons: dict[str, ttk.Button] = {}

        grid_host = tk.Frame(catalog.host, background=t["field"], borderwidth=0,
                             highlightthickness=1, highlightbackground=t["edge"])
        self._grid_vbar = tk.Canvas(grid_host, width=px(s, 12), background=t["bg"],
                                    highlightthickness=0, borderwidth=0)
        self._grid_vbar.pack(side="right", fill="y")
        self._grid_vbar_frac = (0.0, 1.0)
        self._grid_vbar_drag: tuple[float, float] | None = None
        self._grid_vbar_hover = False
        self._grid_vbar.bind("<Configure>", lambda _e: self._draw_grid_vbar(), add="+")
        self._grid_vbar.bind("<ButtonPress-1>", self._grid_vbar_press, add="+")
        self._grid_vbar.bind("<B1-Motion>", self._grid_vbar_drag_move, add="+")
        self._grid_vbar.bind("<ButtonRelease-1>", self._grid_vbar_release, add="+")
        self._grid_vbar.bind("<Enter>", lambda _e: self._set_vbar_hover(True), add="+")
        self._grid_vbar.bind("<Leave>", lambda _e: self._set_vbar_hover(False), add="+")
        self._grid_vbar.bind("<MouseWheel>", self._grid_wheel, add="+")
        self.catalog_grid = tk.Canvas(grid_host, background=t["field"], highlightthickness=0,
                                      borderwidth=0, takefocus=1, yscrollincrement=24)
        self.catalog_grid.pack(side="left", fill="both", expand=True)
        self.catalog_grid.configure(yscrollcommand=self._grid_scrolled)
        self.catalog_grid.bind("<Configure>", lambda _e: self._redraw_tile_grid(), add="+")
        self.catalog_grid.bind("<Button-1>", self._grid_click, add="+")
        self.catalog_grid.bind("<Double-Button-1>", self._grid_double_click, add="+")
        self.catalog_grid.bind("<Motion>", self._grid_motion, add="+")
        self.catalog_grid.bind("<Leave>", self._grid_leave, add="+")
        self.catalog_grid.bind("<MouseWheel>", self._grid_wheel, add="+")
        self._catalog_grid_block = catalog.block(grid_host, top=SECTION_GAP, height=400,
                                                 bleed_left=0)

        row = catalog.row(top=SECTION_GAP)
        self.add_prop_button = row.button("Add to scene", lambda: self._add_selected_asset(),
                                          kind="primary")
        row.gap(CLUSTER_GAP)
        self.favorite_button = row.button(
            "☆ Favorite", lambda: self._toggle_favorite(), state="disabled")
        row.gap(CLUSTER_GAP)
        self.import_mesh_button = row.button(
            "Import .glb/.obj...", lambda: commands.import_custom_mesh())
        row.gap(CLUSTER_GAP)
        self.add_text3d_button = row.button(
            "+ 3D Text", lambda: commands.add_text3d())
        row.gap(12)
        self._selected_asset_var = tk.StringVar(page, "Double-click a tile or click Add to place.")
        row.label(textvariable=self._selected_asset_var, tone="dim")
        self.add_plume_button = None

        placed = self.placed_card = side.add_card("Placed objects", info=PLACED_INFO,
                                                  edge="card_edge_pinned")
        placed.trailing.label("", textvariable=self._object_count, tone="dim")
        self.placed_tree, self._placed_tree_block = placed.treeview(
            (("kind", "Type", 64, 54, False, "w"), ("name", "Name", 175, 100, True, "w")),
            block_height=150, top=SECTION_GAP, on_select=self._placed_selected,
        )
        row = placed.row(top=SECTION_GAP)
        self.duplicate_object_button = row.button("Duplicate",
                                                  lambda: commands.duplicate_object())
        row.gap(CLUSTER_GAP)
        self.delete_object_button = row.button("Delete", lambda: commands.delete_object())
        row.gap(CLUSTER_GAP)
        self.clear_objects_button = row.button("Clear", lambda: self._clear_objects())

        inspector = self.inspector_card = side.add_card("Selected object", info=INSPECTOR_INFO,
                                                        edge="card_edge_pinned")
        self._entries = {}
        variables = {}
        for name, factory, value in (
            ("name", tk.StringVar, ""),
            ("pos_x", tk.StringVar, "0"), ("pos_y", tk.StringVar, "0"),
            ("pos_z", tk.StringVar, "0"), ("ang_pitch", tk.StringVar, "0"),
            ("ang_yaw", tk.StringVar, "0"), ("ang_roll", tk.StringVar, "0"),
            ("scale", tk.StringVar, "1"),
            ("light_type", tk.StringVar, "Spot"),
            ("color_r", tk.StringVar, "1.00"), ("color_g", tk.StringVar, "0.85"),
            ("color_b", tk.StringVar, "0.65"),
            ("intensity", tk.DoubleVar, 3.0), ("radius", tk.DoubleVar, 640.0),
            ("inner_cone", tk.DoubleVar, 22.0), ("outer_cone", tk.DoubleVar, 42.0),
            ("softness", tk.DoubleVar, 0.0),
            ("cast_shadows", tk.BooleanVar, True),
            ("include_in_players", tk.BooleanVar, False),
            ("visible", tk.BooleanVar, True),
            ("volumetric_fog", tk.BooleanVar, False),
            ("attach_camera", tk.BooleanVar, False),
            ("natural_falloff", tk.BooleanVar, False),
            ("mesh_shader", tk.StringVar, "Lit NPR"),
            ("mesh_unlit", tk.BooleanVar, False),
            ("mesh_emissive_r", tk.StringVar, "1.00"),
            ("mesh_emissive_g", tk.StringVar, "1.00"),
            ("mesh_emissive_b", tk.StringVar, "1.00"),
            ("mesh_emissive", tk.DoubleVar, 0.0),
            ("mesh_roughness", tk.DoubleVar, 0.55),
            ("mesh_metallic", tk.DoubleVar, 0.0),
            ("mesh_outline", tk.DoubleVar, 0.0),
            ("text3d_content", tk.StringVar, ""),
            ("text3d_font", tk.StringVar, "Segoe UI"),
            ("text3d_size", tk.DoubleVar, 24.0),
            ("text3d_extrude", tk.DoubleVar, 4.0),
            ("text3d_bevel", tk.DoubleVar, 0.5),
        ):
            variables[name] = self._object_var(state, name, factory, value)

        on_transform = lambda _event: commands.object_changed("transform")
        on_flags = lambda: commands.object_changed("flags")
        row = inspector.row()
        row.label("Name", width=44)
        row.gap(6)
        self.name_entry = row.entry(variables["name"], on_commit=on_transform)

        row = inspector.row(top=SECTION_GAP, height=20)
        self.visible_checkbox = row.check("Visible", variables["visible"], on_flags)
        row.gap(10)
        self.shadows_checkbox = row.check("Shadows", variables["cast_shadows"], on_flags)
        row.gap(10)
        self.players_checkbox = row.check("Players", variables["include_in_players"], on_flags)

        for title, keys, top in (
            ("Pos", ("pos_x", "pos_y", "pos_z"), SECTION_GAP),
            ("Rot", ("ang_pitch", "ang_yaw", "ang_roll"), ROW_GAP),
        ):
            row = inspector.row(top=top)
            row.label(title, width=44)
            row.gap(6)
            for idx, key in enumerate(keys):
                if idx:
                    row.gap(TIGHT_GAP)
                self._entries[key] = row.entry(variables[key], width=64, on_commit=on_transform)

        row = inspector.row(top=ROW_GAP)
        row.label("Scale", width=44)
        row.gap(6)
        self._entries["scale"] = row.entry(variables["scale"], width=64, on_commit=on_transform)
        row.gap(CLUSTER_GAP)
        self.focus_camera_button = row.button("Focus", lambda: commands.focus_camera())
        row.gap(TIGHT_GAP)
        self.aim_from_camera_button = row.button("Aim", lambda: commands.aim_from_camera())

        light_card = self.light_card = side.add_card("Light", edge="card_edge_pinned")
        row = light_card.row()
        row.label("Type", width=44)
        row.gap(6)
        self.light_combo = row.combo(variables["light_type"], tuple(state.light_labels), width=124,
                                     on_select=lambda _event: commands.object_changed("light_type"))
        row.gap(10)
        self.fog_checkbox = row.check("Fog", variables["volumetric_fog"], on_flags)
        row = light_card.row(top=ROW_GAP, height=20)
        self.attach_camera_checkbox = row.check("Camera mount", variables["attach_camera"], on_flags)
        row.gap(10)
        self.natural_falloff_checkbox = row.check("Natural falloff", variables["natural_falloff"], on_flags)

        from .color_picker import KaraColorSwatch, LIGHT_COLOR_PRESETS

        row = light_card.row(top=SECTION_GAP)
        row.label("Colour", width=44)
        row.gap(6)
        on_color = lambda _event=None: commands.object_changed("color")
        self.light_color_swatch = row.widget(
            KaraColorSwatch(
                row.host,
                variables["color_r"], variables["color_g"], variables["color_b"],
                on_commit=on_color, presets=LIGHT_COLOR_PRESETS,
            ),
            width=106,
        )
        for key in ("color_r", "color_g", "color_b"):
            self._entries[key] = self.light_color_swatch

        sliders = []
        self._slider_labels = {}
        for idx, (key, label, low, high, info) in enumerate((
            ("intensity", "Intensity", 0.0, 100.0, None),
            ("radius", "Radius", 16.0, 16384.0, None),
            ("inner_cone", "Inner", 0.0, 89.0, None),
            ("outer_cone", "Outer", 1.0, 89.5, None),
            ("softness", "Softness", 0.0, 100.0, SOFTNESS_INFO),
        )):
            row = light_card.row(top=SECTION_GAP if idx == 0 else ROW_GAP)
            self._slider_labels[key] = row.label(label, width=62, **({"info": info} if info else {}))
            row.gap(6)
            slider = row.widget(
                KitSlider(row.host, from_=low, to=high, variable=variables[key],
                          command=lambda _value: None), width="fill")
            sliders.append(slider)
            for ev in ("<ButtonRelease-1>", "<KeyRelease>"):
                slider.bind(ev,
                            lambda _event, w=slider, name=key:
                                commands.object_changed(name) if str(w.cget("state")) != "disabled" else None,
                            add="+")
            if key == "softness":
                self.softness_slider = slider
                row.gap(TIGHT_GAP)
                self.softness_key_button = row.button("\u25c6", lambda: commands.key_object("softness"),
                                                      width=28)

        row = light_card.row(top=ROW_GAP)
        self.soft_reflection_button = row.button(
            "Soft reflection", lambda: commands.object_changed("soft_reflection"))
        row.gap(6)
        row.info(SOFT_REFLECTION_INFO)

        from ..custom_mesh import FONT_PRESETS
        cm_card = self.custom_mesh_card = side.add_card("Custom mesh / 3D Text",
                                                        edge="card_edge_pinned")
        on_mesh_look = lambda *_args: commands.object_changed("mesh_look")
        row = cm_card.row()
        row.label("Shader", width=52)
        row.gap(6)
        self.mesh_shader_combo = row.combo(
            variables["mesh_shader"], ("Lit NPR", "Lit PBR", "Unlit"), width=112,
            on_select=on_mesh_look)
        row.gap(10)
        self.mesh_unlit_checkbox = row.check("Unlit", variables["mesh_unlit"], on_mesh_look)

        row = cm_card.row(top=SECTION_GAP)
        row.label("Tint", width=52)
        row.gap(6)
        self.mesh_tint_swatch = row.widget(
            KaraColorSwatch(
                row.host,
                variables["color_r"], variables["color_g"], variables["color_b"],
                on_commit=on_color,
            ),
            width=106,
        )

        row = cm_card.row(top=ROW_GAP)
        row.label("Emissive", width=52)
        row.gap(6)
        self.mesh_emissive_swatch = row.widget(
            KaraColorSwatch(
                row.host,
                variables["mesh_emissive_r"], variables["mesh_emissive_g"],
                variables["mesh_emissive_b"],
                on_commit=on_mesh_look,
            ),
            width=106,
        )

        self._mesh_sliders = []
        for idx, (key, label, low, high) in enumerate((
            ("mesh_emissive", "Glow", 0.0, 20.0),
            ("mesh_roughness", "Rough", 0.0, 1.0),
            ("mesh_metallic", "Metal", 0.0, 1.0),
            ("mesh_outline", "Outline", 0.0, 4.0),
        )):
            row = cm_card.row(top=SECTION_GAP if idx == 0 else ROW_GAP)
            row.label(label, width=52)
            row.gap(6)
            sl = row.widget(
                KitSlider(row.host, from_=low, to=high, variable=variables[key],
                          command=lambda _v: None), width="fill")
            self._mesh_sliders.append(sl)
            for ev in ("<ButtonRelease-1>", "<KeyRelease>"):
                sl.bind(ev, lambda _e, w=sl: on_mesh_look() if str(w.cget("state")) != "disabled" else None,
                        add="+")

        row = cm_card.row(top=SECTION_GAP)
        row.label("Text", width=52)
        row.gap(6)
        self.text3d_content_entry = row.entry(variables["text3d_content"], on_commit=on_mesh_look)

        row = cm_card.row(top=ROW_GAP)
        row.label("Font", width=52)
        row.gap(6)
        self.text3d_font_combo = row.combo(variables["text3d_font"], FONT_PRESETS, width=148,
                                           on_select=on_mesh_look)

        self._text3d_sliders = []
        for idx, (key, label, low, high) in enumerate((
            ("text3d_size", "Size", 1.0, 512.0),
            ("text3d_extrude", "Depth", 0.0, 128.0),
            ("text3d_bevel", "Bevel", 0.0, 16.0),
        )):
            row = cm_card.row(top=ROW_GAP)
            row.label(label, width=52)
            row.gap(6)
            sl = row.widget(
                KitSlider(row.host, from_=low, to=high, variable=variables[key],
                          command=lambda _v: None), width="fill")
            self._text3d_sliders.append(sl)
            for ev in ("<ButtonRelease-1>", "<KeyRelease>"):
                sl.bind(ev, lambda _e, w=sl: on_mesh_look() if str(w.cget("state")) != "disabled" else None,
                        add="+")

        self._custom_mesh_controls = [
            self.mesh_shader_combo, self.mesh_unlit_checkbox,
            self.mesh_tint_swatch, self.mesh_emissive_swatch,
            *self._mesh_sliders,
        ]
        self._text3d_controls = [
            self.text3d_content_entry, self.text3d_font_combo, *self._text3d_sliders,
        ]

        self._light_controls = [self.light_combo, self.softness_key_button,
                                self.soft_reflection_button, self.fog_checkbox,
                                self.light_color_swatch]
        self._inspector_controls = [self.name_entry, self.visible_checkbox,
                                    self.shadows_checkbox, self.players_checkbox,
                                    self.focus_camera_button, self.aim_from_camera_button,
                                    *(entry for key, entry in self._entries.items()
                                      if key not in ("color_r", "color_g", "color_b"))]
        self._inspector_sliders = sliders
        self.catalog_rows = []
        self._inspector_visible = False
        self._light_visible = False
        self._custom_mesh_visible = False
        self._set_inspector_enabled(False)
        self._sync_category_styles()

    def _set_inspector_enabled(self, enabled: bool, *, light: bool = False, sun: bool = False,
                               plume: bool = False, fog_volume: bool = False,
                               custom_mesh: bool = False, text3d: bool = False):
        def apply(widgets, on):
            for widget in widgets:
                if widget is None:
                    continue
                try:
                    widget.configure(state=("readonly" if isinstance(widget, ttk.Combobox)
                                            else "normal") if on else "disabled")
                except tk.TclError:
                    pass
        apply(getattr(self, "_inspector_controls", []), enabled)
        if plume or fog_volume:
            apply([getattr(self, "shadows_checkbox", None),
                   getattr(self, "players_checkbox", None)], False)
        lights = list(getattr(self, "_light_controls", []))
        soft = getattr(self, "soft_reflection_button", None)
        fog = getattr(self, "fog_checkbox", None)
        combo = getattr(self, "light_combo", None)
        light_only = {id(widget) for widget in (soft, fog, combo) if widget is not None}
        apply([widget for widget in lights if id(widget) not in light_only],
              enabled and (light or plume or fog_volume))
        apply([combo] if combo in lights else [], enabled and light)
        apply([soft] if soft in lights else [], enabled and light and not sun)
        apply([fog] if fog in lights else [], enabled and light and not sun)
        apply(getattr(self, "_inspector_sliders", []), enabled and (light or plume or fog_volume))
        slider_labels = getattr(self, "_slider_labels", {})
        for key, light_lbl, plume_lbl, fog_lbl in (
            ("intensity", "Intensity", "Density", "Density"),
            ("softness", "Softness", "Jet speed", "Edge falloff"),
        ):
            lbl_widget = slider_labels.get(key)
            if lbl_widget is not None:
                try:
                    lbl_widget.configure(
                        text=fog_lbl if fog_volume else (plume_lbl if plume else light_lbl))
                except tk.TclError:
                    pass
        show_inspector = self._mode == MODE_OBJECTS and enabled
        show_light = show_inspector and (light or plume or fog_volume)
        show_custom_mesh = show_inspector and custom_mesh
        apply(getattr(self, "_custom_mesh_controls", []), enabled and custom_mesh)
        apply(getattr(self, "_text3d_controls", []), enabled and custom_mesh and text3d)
        inspector_card = getattr(self, "inspector_card", None)
        light_card = getattr(self, "light_card", None)
        custom_mesh_card = getattr(self, "custom_mesh_card", None)
        layout_needed = False
        if inspector_card is not None and show_inspector != getattr(self, "_inspector_visible", False):
            self._inspector_visible = show_inspector
            inspector_card.set_visible(show_inspector)
            layout_needed = True
        if light_card is not None and show_light != getattr(self, "_light_visible", False):
            self._light_visible = show_light
            light_card.set_visible(show_light)
            layout_needed = True
        if custom_mesh_card is not None and show_custom_mesh != getattr(self, "_custom_mesh_visible", False):
            self._custom_mesh_visible = show_custom_mesh
            custom_mesh_card.set_visible(show_custom_mesh)
            layout_needed = True
        if layout_needed:
            self.scene_page.layout()

    def _mode_changed(self, mode):
        self._commands.mode_changed(mode)

    def set_mode(self, mode: str) -> None:
        mode = MODE_OBJECTS if str(mode) == MODE_OBJECTS else MODE_WEATHER
        self._mode = mode
        objects = mode == MODE_OBJECTS
        for card in (self.weather_card, self.precip_card, self.wind_card, self.ground_card,
                     self.lens_card, self.atmosphere_card):
            if card is not None:
                card.set_visible(not objects)
        for card in (self.catalog_card, self.placed_card):
            card.set_visible(objects)
        has_sel = getattr(self, "_selected_object", -1) >= 0
        self._inspector_visible = objects and has_sel
        self.inspector_card.set_visible(self._inspector_visible)
        light_card = getattr(self, "light_card", None)
        if light_card is not None:
            light_card.set_visible(objects and has_sel and getattr(self, "_light_visible", False))
        custom_mesh_card = getattr(self, "custom_mesh_card", None)
        if custom_mesh_card is not None:
            custom_mesh_card.set_visible(objects and has_sel and getattr(self, "_custom_mesh_visible", False))
        try:
            self.weather_tab.configure(style="Kit.Tab.TButton" if objects else "Kit.Tab.Selected.TButton")
            self.objects_tab.configure(style="Kit.Tab.Selected.TButton" if objects else "Kit.Tab.TButton")
        except tk.TclError:
            pass
        self.mode_hint.set("")
        if objects:
            self.scene_page.bento(
                self._objects_bento,
                grow={self.catalog_card: self._catalog_grid_block,
                      self.placed_card: self._placed_tree_block})
        else:
            self.scene_page.bento(None)

    def mode(self) -> str:
        return self._mode

    def catalog_source(self) -> str:
        return self._catalog_source

    def character_subcategory(self) -> str:
        return str(self._char_subcategory.get() or "Heroes")

    def _source_changed(self, source: str) -> None:
        if source not in ("props", "characters", "lights", "custom"):
            return
        self._catalog_source = source
        self.catalog_grid.yview_moveto(0.0)
        self._sync_category_styles()
        if source == "lights":
            self._selected_light_label = self._selected_light_label or "Spot"
            self._redraw_tile_grid()
            self._sync_favorite_button()
            return
        if source == "custom":
            self._custom_rows = list(self._commands.list_custom_meshes() or ())
            self._catalog_status.set(f"{len(self._custom_rows)} custom meshes")
            self._redraw_tile_grid()
            self._sync_favorite_button()
            return
        self._commands.catalog_changed()

    def _filter_combo_selected(self, _event=None) -> None:
        value = str(self._filter_var.get())
        if self._catalog_source == "characters":
            self._char_subcategory.set(value)
        elif self._catalog_source == "props":
            self._category.set(value)
        self._commands.catalog_changed()

    def _add_selected_asset(self) -> None:
        if self._catalog_source == "lights":
            label = self._selected_light_label or "Spot"
            self._commands.add_light(label)
        elif self._catalog_source == "custom":
            if self._selected_custom_id == "__text3d__":
                self._commands.add_text3d()
            elif self._selected_custom_id:
                self._commands.add_custom_mesh(self._selected_custom_id)
            else:
                self._commands.import_custom_mesh()
        else:
            self._commands.add_prop()

    def _grid_scrolled(self, first, last):
        try:
            self._grid_vbar_frac = (max(0.0, min(1.0, float(first))),
                                    max(0.0, min(1.0, float(last))))
        except (TypeError, ValueError):
            self._grid_vbar_frac = (0.0, 1.0)
        self._draw_grid_vbar()

    def _set_vbar_hover(self, hovered: bool):
        if self._grid_vbar_hover != hovered:
            self._grid_vbar_hover = hovered
            self._draw_grid_vbar()

    def _draw_grid_vbar(self):
        bar = getattr(self, "_grid_vbar", None)
        if bar is None:
            return
        bar.delete("all")
        w = max(bar.winfo_width(), 10)
        h = max(bar.winfo_height(), 20)
        first, last = self._grid_vbar_frac
        t = ui_theme.TOKENS
        pad = 2
        track_h = max(1, h - 2 * pad)
        if last - first >= 0.999:
            return
        span = max(24.0, (last - first) * track_h)
        y0 = pad + first * (track_h - span) / max(1e-6, 1.0 - (last - first))
        y1 = min(h - pad, y0 + span)
        fill = (t["accent"] if self._grid_vbar_drag is not None
                else t["muted"] if self._grid_vbar_hover else t["button_hover"])
        bar.create_rectangle(2, y0, w - 2, y1, fill=fill, outline="")

    def _grid_vbar_press(self, event):
        first, last = self._grid_vbar_frac
        if last - first >= 0.999:
            return
        h = max(self._grid_vbar.winfo_height(), 20)
        pad = 2
        track_h = max(1, h - 2 * pad)
        span = max(24.0, (last - first) * track_h)
        y0 = pad + first * (track_h - span) / max(1e-6, 1.0 - (last - first))
        y1 = min(h - pad, y0 + span)
        if y0 <= event.y <= y1:
            self._grid_vbar_drag = (event.y, first)
        else:
            frac = max(0.0, min(1.0 - (last - first),
                                (event.y - pad - span * 0.5) / max(1.0, track_h - span)
                                * (1.0 - (last - first))))
            self.catalog_grid.yview_moveto(frac)
            self._grid_vbar_drag = (event.y, frac)
        self._draw_grid_vbar()

    def _grid_vbar_drag_move(self, event):
        if self._grid_vbar_drag is None:
            return
        first, last = self._grid_vbar_frac
        visible = last - first
        if visible >= 0.999:
            return
        h = max(self._grid_vbar.winfo_height(), 20)
        track_h = max(1, h - 4)
        span = max(24.0, visible * track_h)
        start_y, start_first = self._grid_vbar_drag
        delta = (event.y - start_y) / max(1.0, track_h - span) * (1.0 - visible)
        target = max(0.0, min(1.0 - visible, start_first + delta))
        self.catalog_grid.yview_moveto(target)
        self._draw_grid_vbar()

    def _grid_vbar_release(self, _event):
        if self._grid_vbar_drag is not None:
            self._grid_vbar_drag = None
            self._draw_grid_vbar()

    def _grid_wheel(self, event):
        if self.catalog_grid.yview() != (0.0, 1.0):
            units = -3 if event.delta > 0 else 3
            self.catalog_grid.yview_scroll(units, "units")
            self._draw_grid_vbar()
            return "break"
        return None

    def _load_tile_image(self, path, size: int):
        key = f"{path}|{size}"
        cached = self._grid_thumbs.get(key)
        if cached is not None:
            self._grid_thumbs.move_to_end(key)
            return cached
        try:
            from PIL import Image, ImageTk
            with Image.open(path) as img:
                resized = img.convert("RGBA").resize((size, size), Image.Resampling.LANCZOS)
                photo = ImageTk.PhotoImage(resized, master=self.scene_page)
        except Exception:
            try:
                photo = tk.PhotoImage(master=self.scene_page, file=str(path))
            except tk.TclError:
                return None
        self._grid_thumbs[key] = photo
        self._grid_thumbs.move_to_end(key)
        while len(self._grid_thumbs) > 256:
            self._grid_thumbs.popitem(last=False)
        return photo

    def _light_thumb_path(self, label: str):
        from ..vpk_thumbnails import LIGHT_LABEL_TO_TYPE, ensure_light_thumbnail
        light_type = LIGHT_LABEL_TO_TYPE.get(label)
        if not light_type:
            return None
        try:
            return ensure_light_thumbnail(light_type)
        except Exception:
            return None

    def _update_tile_visual(self, key) -> None:
        if key is None:
            return
        entry = self._tile_items.get(key)
        canvas = getattr(self, "catalog_grid", None)
        if entry is None or canvas is None:
            return
        t = ui_theme.TOKENS
        selected = entry["selected"]
        hovered = self._tile_hover_key == key
        fill = t["panel"] if not (selected or hovered) else t["button_hover"]
        outline = t["accent"] if selected else (t["edge"] if not hovered else t["muted"])
        try:
            canvas.itemconfigure(entry["card"], fill=fill, outline=outline,
                                 width=2 if selected else 1)
            canvas.itemconfigure(entry["label"],
                                 fill=t["text"] if (selected or hovered) else t["muted"])
            star_id = entry.get("star")
            if star_id is not None:
                show_star = bool(entry["favorite"] or hovered or selected)
                canvas.itemconfigure(star_id, state="normal" if show_star else "hidden")
        except tk.TclError:
            pass

    def _redraw_tile_grid(self) -> None:
        canvas = getattr(self, "catalog_grid", None)
        if canvas is None:
            return
        canvas.delete("all")
        self._tile_rects.clear()
        self._tile_star_rects.clear()
        self._tile_items.clear()
        s = self.scene_page.scale
        t = ui_theme.TOKENS
        width = max(canvas.winfo_width(), px(s, 520))
        pad = px(s, 8)
        gap = px(s, 8)
        usable = max(px(s, 200), width - 2 * pad)
        cols = max(3, usable // px(s, 108))
        tile_w = max(px(s, 86), (usable - gap * (cols - 1)) // cols)
        tile_h = px(s, 110)
        thumb_sz = px(s, 70)
        small_font = fonts.font(self.scene_page, "small")

        if self._catalog_source == "lights":
            items = [("light", lbl) for lbl in (*self._state.light_labels, PLUME_LABEL, FOG_VOLUME_LABEL)]
        elif self._catalog_source == "custom":
            items = [("text3d", "3D Text")] + [("custom", entry) for entry in self._custom_rows]
        else:
            items = [("model", row) for row in self._tile_rows]

        if not items:
            canvas.create_text(
                pad + usable // 2, px(s, 48),
                text=self._catalog_status.get() or "No models match this filter.",
                fill=t["dim"], font=fonts.font(self.scene_page, "body"))
            canvas.configure(scrollregion=(0, 0, width, px(s, 100)))
            self._draw_grid_vbar()
            return

        for idx, (kind, item) in enumerate(items):
            r, c = divmod(idx, cols)
            x0 = pad + c * (tile_w + gap)
            y0 = pad + r * (tile_h + gap)
            x1 = x0 + tile_w
            y1 = y0 + tile_h
            key = (kind, item.id if kind in ("model", "custom") else item)
            selected = ((kind == "model" and self._selected_model_id == item.id)
                        or (kind == "light" and self._selected_light_label == item)
                        or (kind == "text3d" and self._selected_custom_id == "__text3d__")
                        or (kind == "custom" and self._selected_custom_id == item.id))
            hovered = self._tile_hover_key == key
            fill = t["panel"] if not (selected or hovered) else t["button_hover"]
            outline = t["accent"] if selected else (t["edge"] if not hovered else t["muted"])
            card_id = canvas.create_rectangle(x0, y0, x1, y1, fill=fill, outline=outline,
                                              width=2 if selected else 1)

            img_x = x0 + (tile_w - thumb_sz) // 2
            img_y = y0 + px(s, 8)
            canvas.create_rectangle(img_x, img_y, img_x + thumb_sz, img_y + thumb_sz,
                                    fill=t["bg"], outline="")
            if kind == "model":
                thumb_path = self._commands.thumbnail_file(item.model, item.category)
            elif kind == "custom":
                from .. import custom_mesh
                p = custom_mesh.thumbnail_abs_path(item)
                thumb_path = str(p) if p is not None else ""
            elif kind == "light":
                thumb_path = self._light_thumb_path(item)
            else:
                thumb_path = ""
            if thumb_path:
                photo = self._load_tile_image(thumb_path, thumb_sz)
                if photo is not None:
                    canvas.create_image(img_x + thumb_sz // 2, img_y + thumb_sz // 2,
                                        image=photo, anchor="center")
            elif kind == "text3d":
                canvas.create_text(img_x + thumb_sz // 2, img_y + thumb_sz // 2,
                                   text="3D", fill=t["accent"],
                                   font=fonts.font(self.scene_page, "title"), anchor="center")

            label = item.name if kind in ("model", "custom") else item
            max_label_w = max(px(s, 32), tile_w - px(s, 10))
            if small_font.measure(label) > max_label_w:
                ell = "…"
                lo, hi = 0, len(label)
                while lo < hi:
                    mid = (lo + hi + 1) // 2
                    if small_font.measure(label[:mid].rstrip() + ell) <= max_label_w:
                        lo = mid
                    else:
                        hi = mid - 1
                label = label[:lo].rstrip() + ell
            label_id = canvas.create_text(
                (x0 + x1) // 2, y1 - px(s, 15), text=label,
                fill=t["text"] if (selected or hovered) else t["muted"],
                font=small_font, anchor="center")

            star_id = None
            favorite = False
            if kind == "model":
                favorite = bool(item.favorite)
                if getattr(item, "mod_pack", ""):
                    bx0, by0 = img_x + px(s, 2), img_y + px(s, 2)
                    bx1, by1 = bx0 + px(s, 30), by0 + px(s, 14)
                    canvas.create_rectangle(bx0, by0, bx1, by1, fill=t["panel_alt"],
                                            outline=t["accent"], width=1)
                    canvas.create_text((bx0 + bx1) // 2, (by0 + by1) // 2,
                                       text="Mod", fill=t["text"], font=small_font,
                                       anchor="center")
                sx0, sy0, sx1, sy1 = x1 - px(s, 22), y0 + px(s, 3), x1 - px(s, 3), y0 + px(s, 22)
                star_id = canvas.create_text(
                    (sx0 + sx1) // 2, (sy0 + sy1) // 2,
                    text="★" if favorite else "☆",
                    fill=t["warn"] if favorite else t["dim"],
                    font=small_font, anchor="center",
                    state="normal" if (favorite or hovered or selected) else "hidden")
                self._tile_star_rects.append((sx0, sy0, sx1, sy1, item.id))

            self._tile_items[key] = {
                "card": card_id,
                "label": label_id,
                "star": star_id,
                "selected": selected,
                "favorite": favorite,
            }
            self._tile_rects.append((x0, y0, x1, y1, kind, item))

        total_rows = (len(items) + cols - 1) // cols
        total_h = pad * 2 + total_rows * tile_h + max(0, total_rows - 1) * gap
        canvas.configure(scrollregion=(0, 0, width, max(total_h, px(s, 120))))
        self._draw_grid_vbar()

    def _grid_hit(self, event):
        cx = self.catalog_grid.canvasx(event.x)
        cy = self.catalog_grid.canvasy(event.y)
        for sx0, sy0, sx1, sy1, mid in self._tile_star_rects:
            if sx0 <= cx <= sx1 and sy0 <= cy <= sy1:
                return ("star", mid)
        for x0, y0, x1, y1, kind, item in self._tile_rects:
            if x0 <= cx <= x1 and y0 <= cy <= y1:
                return (kind, item)
        return (None, None)

    @staticmethod
    def _format_asset_label(row) -> str:
        from ..vpk_models import tooltip_alias
        label = row.name
        alias = tooltip_alias(row.name, getattr(row, "model", ""))
        if alias:
            label += f" · Internal name: {alias}"
        pack = getattr(row, "mod_pack", "")
        return f"{label} · Mod: {pack}" if pack else label

    def _grid_click(self, event):
        kind, item = self._grid_hit(event)
        if kind == "star":
            row = self._catalog.get(item)
            if row is not None:
                self._selected_model_id = row.id
                self._commands.toggle_favorite(row)
            return
        if kind == "model":
            self._selected_model_id = item.id
            self._selected_asset_var.set(self._format_asset_label(item))
            self._sync_favorite_button()
            self._redraw_tile_grid()
        elif kind == "light":
            self._selected_light_label = item
            self._selected_asset_var.set(
                "Volumetric plume" if item == PLUME_LABEL
                else "Localized fog volume" if item == FOG_VOLUME_LABEL
                else f"{item} light")
            self._sync_favorite_button()
            self._redraw_tile_grid()
        elif kind == "text3d":
            self._selected_custom_id = "__text3d__"
            self._selected_asset_var.set("Procedural 3D Text · Double-click to place")
            self._sync_favorite_button()
            self._redraw_tile_grid()
        elif kind == "custom":
            self._selected_custom_id = item.id
            self._selected_asset_var.set(
                f"{item.name} · {item.triangle_count:,} tris · {item.fmt.upper()}")
            self._sync_favorite_button()
            self._redraw_tile_grid()

    def _grid_double_click(self, event):
        kind, item = self._grid_hit(event)
        if kind == "model":
            self._selected_model_id = item.id
            self._commands.add_prop()
        elif kind == "light":
            self._selected_light_label = item
            self._commands.add_light(item)
        elif kind == "text3d":
            self._selected_custom_id = "__text3d__"
            self._commands.add_text3d()
        elif kind == "custom":
            self._selected_custom_id = item.id
            self._commands.add_custom_mesh(item.id)

    def _grid_motion(self, event):
        kind, item = self._grid_hit(event)
        if kind == "star":
            row = self._catalog.get(item)
            new_hover = ("model", row.id) if row is not None else None
        elif kind in ("model", "light", "custom", "text3d"):
            new_hover = (kind, item.id if kind in ("model", "custom") else item)
        else:
            new_hover = None
        if new_hover != self._tile_hover_key:
            old_hover = self._tile_hover_key
            self._tile_hover_key = new_hover
            if self._tile_items:
                self._update_tile_visual(old_hover)
                self._update_tile_visual(new_hover)
            else:
                self._redraw_tile_grid()

    def _grid_leave(self, _event=None):
        if self._tile_hover_key is not None:
            old_hover = self._tile_hover_key
            self._tile_hover_key = None
            if self._tile_items:
                self._update_tile_visual(old_hover)
            else:
                self._redraw_tile_grid()

    def refresh_catalog(self, rows, total: int, message: str = "") -> None:
        self._sync_category_styles()
        self._refreshing = True
        try:
            self._tile_rows = list(rows)[:200]
            self._catalog = {row.id: row for row in self._tile_rows}
            if self._selected_model_id not in self._catalog:
                self._selected_model_id = self._tile_rows[0].id if self._tile_rows else None
            self._thumb_polls = 0
            if self._thumb_job is not None:
                try:
                    self.scene_page.after_cancel(self._thumb_job)
                except (tk.TclError, ValueError):
                    pass
                self._thumb_job = None
            status = message or f"{total:,} models · {len(self._catalog)} shown"
            if self._catalog_status.get() != status:
                self._catalog_status.set(status)
            sel = self.selected_catalog()
            if sel is not None and self._catalog_source != "lights":
                self._selected_asset_var.set(self._format_asset_label(sel))
            elif self._catalog_source != "lights":
                self._selected_asset_var.set("Double-click a tile or click Add to place.")
            if self._tile_rows:
                self._commands.request_thumbnails(self._tile_rows[:120])
                self._schedule_thumbs()
            self.catalog_grid.yview_moveto(0.0)
            self._redraw_tile_grid()
            self._sync_favorite_button()
        finally:
            self._refreshing = False

    def selected_catalog(self):
        if self._selected_model_id is None:
            return None
        return self._catalog.get(self._selected_model_id)

    def select_catalog(self, model_id):
        try:
            mid = int(model_id)
        except (TypeError, ValueError):
            return None
        row = self._catalog.get(mid)
        if row is None:
            self._sync_favorite_button()
            return None
        self._selected_model_id = mid
        self._selected_asset_var.set(self._format_asset_label(row))
        self._redraw_tile_grid()
        self._sync_favorite_button()
        return row

    def _toggle_favorite(self):
        row = self.selected_catalog()
        if row is not None:
            self._commands.toggle_favorite(row)

    def _sync_favorite_button(self):
        button = getattr(self, "favorite_button", None)
        if button is None:
            return
        if self._catalog_source == "lights":
            try:
                button.configure(text="☆ Favorite", state="disabled")
            except tk.TclError:
                pass
            return
        row = self.selected_catalog()
        try:
            if row is None:
                button.configure(text="☆ Favorite", state="disabled")
            else:
                button.configure(text="★ Favorited" if row.favorite else "☆ Favorite",
                                 state="normal")
        except tk.TclError:
            pass

    def _clear_objects(self):
        tree = getattr(self, "placed_tree", None)
        if tree is None or not tree.get_children():
            return
        if not self._commands.confirm_clear():
            return
        self._commands.clear_objects()

    def _sync_category_styles(self):
        from .. import vpk_models
        for key, btn in getattr(self, "source_buttons", {}).items():
            try:
                btn.configure(style="Kit.Tab.Selected.TButton" if key == self._catalog_source
                              else "Kit.Tab.TButton")
            except tk.TclError:
                pass
        combo = getattr(self, "category_combo", None)
        if combo is not None:
            try:
                if self._catalog_source == "lights":
                    combo.configure(values=("All lights",), state="disabled")
                    self._filter_var.set("All lights")
                elif self._catalog_source == "custom":
                    combo.configure(values=("All custom",), state="disabled")
                    self._filter_var.set("All custom")
                elif self._catalog_source == "characters":
                    combo.configure(values=vpk_models.CHARACTER_SUBCATEGORIES, state="readonly")
                    cur = str(self._char_subcategory.get() or "Heroes")
                    if cur not in vpk_models.CHARACTER_SUBCATEGORIES:
                        cur = "Heroes"
                    self._filter_var.set(cur)
                else:
                    combo.configure(values=vpk_models.PROP_CATEGORY_FILTERS, state="readonly")
                    cur = str(self._category.get() or "All")
                    if cur not in vpk_models.PROP_CATEGORY_FILTERS:
                        cur = "All"
                        self._category.set("All")
                    self._filter_var.set(cur)
            except tk.TclError:
                pass

    def _cleanup_search_trace(self):
        trace = getattr(self, "_search_trace", None)
        var = getattr(self, "_search_var", None)
        if trace is not None and var is not None:
            self._search_trace = None
            try:
                var.trace_remove("write", trace)
            except (tk.TclError, ValueError):
                pass

    def _cancel_thumbs(self, _event=None):
        if self._thumb_job is not None:
            try:
                self.scene_page.after_cancel(self._thumb_job)
            except (tk.TclError, ValueError):
                pass
            self._thumb_job = None

    def _schedule_thumbs(self):
        if self._thumb_job is not None:
            return
        self._thumb_job = self.scene_page.after(150, self._load_thumbs)

    def _load_thumbs(self):
        self._thumb_job = None
        if self._mode != MODE_OBJECTS or self._catalog_source == "lights":
            return
        pending = False
        loaded_any = False
        s = self.scene_page.scale
        thumb_sz = px(s, 70)
        for row in self._tile_rows[:60]:
            path = self._commands.thumbnail_file(row.model, row.category)
            if not path:
                pending = True
                continue
            key = f"{path}|{thumb_sz}"
            if key not in self._grid_thumbs:
                if self._load_tile_image(path, thumb_sz) is not None:
                    loaded_any = True
        if loaded_any:
            self._redraw_tile_grid()
        if pending and self._thumb_polls < 20:
            self._thumb_polls += 1
            self._thumb_job = self.scene_page.after(200, self._load_thumbs)

    def refresh_objects(self, objects, selected: int = -1) -> None:
        count = getattr(self, "_object_count", None)
        if count is not None:
            count_text = f"{len(objects)} / {self._state.max_objects}"
            if count.get() != count_text:
                count.set(count_text)
        tree = getattr(self, "placed_tree", None)
        if tree is None:
            return
        self._refreshing = True
        self._selected_object = selected
        try:
            from ..vpk_thumbnails import LIGHT_LABELS
            desired_rows: list[tuple[str, str]] = []
            for obj in objects:
                label = getattr(obj, "name", "") or self._object_name(obj)
                kind = ("Light" if getattr(obj, "is_light", False)
                        else PLUME_LABEL if getattr(obj, "is_plume", False)
                        else "Fog" if getattr(obj, "is_fog_volume", False)
                        else "3D Text" if getattr(obj, "is_text3d", False)
                        else "Mesh" if getattr(obj, "is_custom_mesh", False)
                        else "Hero" if getattr(obj, "is_character", False)
                        else "Prop")
                if kind == "Light":
                    kind = LIGHT_LABELS.get(getattr(obj, "light_type", "spot"), "Light")
                desired_rows.append((kind, label))

            existing_ids = list(tree.get_children())
            prev_rows = getattr(self, "_placed_tree_rows", [])
            if len(existing_ids) != len(prev_rows):
                prev_rows = [None] * len(existing_ids)

            if len(existing_ids) > len(desired_rows):
                tree.delete(*existing_ids[len(desired_rows):])
            for index, row_vals in enumerate(desired_rows):
                iid = str(index)
                if index < len(existing_ids) and existing_ids[index] == iid:
                    if prev_rows[index] != row_vals:
                        tree.item(iid, values=row_vals)
                else:
                    if index < len(existing_ids):
                        tree.delete(*existing_ids[index:])
                        existing_ids = existing_ids[:index]
                    tree.insert("", "end", iid=iid, values=row_vals)
            self._placed_tree_rows = desired_rows

            if 0 <= selected < len(objects):
                sel_iid = str(selected)
                if tree.selection() != (sel_iid,):
                    tree.selection_set(sel_iid)
                tree.see(sel_iid)
                obj = objects[selected]
                self._fill_object(obj)
                is_light = bool(getattr(obj, "is_light", False))
                sun = getattr(obj, "light_type", "") in ("directional", "ortho")
                self._set_inspector_enabled(True, light=is_light, sun=sun,
                                            plume=bool(getattr(obj, "is_plume", False)),
                                            fog_volume=bool(getattr(obj, "is_fog_volume", False)),
                                            custom_mesh=bool(getattr(obj, "is_custom_mesh", False)),
                                            text3d=bool(getattr(obj, "is_text3d", False)))
            else:
                cur_sel = tree.selection()
                if cur_sel:
                    tree.selection_remove(*cur_sel)
                self._set_inspector_enabled(False)
        finally:
            self._refreshing = False

    @staticmethod
    def _object_name(obj) -> str:
        model = getattr(obj, "model", "") or ""
        if model:
            from ..vpk_models import library_display_name
            return library_display_name(model)
        from ..object_library import object_label
        return object_label(getattr(obj, "library_id", "object"))

    def _fill_object(self, obj) -> None:
        variables = self._state.object_vars
        values = {
            "name": getattr(obj, "name", ""),
            "pos_x": getattr(obj, "position", [0, 0, 0])[0],
            "pos_y": getattr(obj, "position", [0, 0, 0])[1],
            "pos_z": getattr(obj, "position", [0, 0, 0])[2],
            "ang_pitch": getattr(obj, "angles", [0, 0, 0])[0],
            "ang_yaw": getattr(obj, "angles", [0, 0, 0])[1],
            "ang_roll": getattr(obj, "angles", [0, 0, 0])[2],
            "scale": getattr(obj, "scale", 1.0),
            "color_r": getattr(obj, "color", [1, .85, .65])[0],
            "color_g": getattr(obj, "color", [1, .85, .65])[1],
            "color_b": getattr(obj, "color", [1, .85, .65])[2],
            "intensity": getattr(obj, "intensity", 3.0),
            "radius": getattr(obj, "radius", 640.0),
            "inner_cone": getattr(obj, "inner_cone", 22.0),
            "outer_cone": getattr(obj, "outer_cone", 42.0),
            "softness": round(float(getattr(obj, "softness", 0.0) or 0.0) * 100.0, 2),
            "cast_shadows": getattr(obj, "cast_shadows", True),
            "include_in_players": getattr(obj, "include_in_players", False),
            "visible": getattr(obj, "visible", True),
            "volumetric_fog": bool(getattr(obj, "volumetric_fog", False)),
            "attach_camera": bool(getattr(obj, "attach_camera", False)),
            "natural_falloff": bool(getattr(obj, "natural_falloff", False)),
            "mesh_shader": {"lit_npr": "Lit NPR", "lit_pbr": "Lit PBR", "unlit": "Unlit"}.get(
                getattr(obj, "mesh_shader", "lit_npr"), "Lit NPR"),
            "mesh_unlit": bool(getattr(obj, "mesh_unlit", False)),
            "mesh_emissive_r": (getattr(obj, "mesh_emissive_color", [1, 1, 1]) or [1, 1, 1])[0],
            "mesh_emissive_g": (getattr(obj, "mesh_emissive_color", [1, 1, 1]) or [1, 1, 1])[1],
            "mesh_emissive_b": (getattr(obj, "mesh_emissive_color", [1, 1, 1]) or [1, 1, 1])[2],
            "mesh_emissive": float(getattr(obj, "mesh_emissive", 0.0) or 0.0),
            "mesh_roughness": float(getattr(obj, "mesh_roughness", 0.55)),
            "mesh_metallic": float(getattr(obj, "mesh_metallic", 0.0) or 0.0),
            "mesh_outline": float(getattr(obj, "mesh_outline", 0.0) or 0.0),
            "text3d_content": str(getattr(obj, "text3d_content", "") or ""),
            "text3d_font": str(getattr(obj, "text3d_font", "Segoe UI") or "Segoe UI"),
            "text3d_size": float(getattr(obj, "text3d_size", 24.0) or 24.0),
            "text3d_extrude": float(getattr(obj, "text3d_extrude", 4.0) or 4.0),
            "text3d_bevel": float(getattr(obj, "text3d_bevel", 0.5) or 0.5),
        }
        from ..vpk_thumbnails import LIGHT_LABELS
        values["light_type"] = LIGHT_LABELS.get(getattr(obj, "light_type", "spot"), "Spot")
        for name, value in values.items():
            variable = variables.get(name)
            if variable is None:
                continue
            try:
                formatted = (f"{value:g}" if isinstance(value, (int, float))
                             and not isinstance(value, bool) else value)
                if variable.get() != formatted:
                    variable.set(formatted)
            except (tk.TclError, ValueError):
                pass

    def _placed_selected(self, _event=None):
        if self._refreshing:
            return
        tree = getattr(self, "placed_tree", None)
        if tree is None:
            return
        selection = tree.selection()
        if not selection:
            return
        try:
            index = int(selection[0])
        except ValueError:
            return
        if index == self._selected_object:
            return
        self._commands.select_object(index)

    @staticmethod
    def _safe(variable, control):
        try:
            return float(variable.get())
        except (tk.TclError, ValueError):
            return control.low

    @staticmethod
    def _safe_flag(variable) -> bool:
        try:
            return bool(variable.get())
        except (tk.TclError, ValueError):
            return False

    @staticmethod
    def _caption(control: Control, value) -> str:
        text = value if isinstance(value, str) else control.fmt.format(float(value))
        return f"{control.label} \u00b7 {text}{control.unit}"

    def set_enabled(self, enabled: bool) -> None:
        lens_on = enabled and self._safe_flag(self._state.lens_rain)
        lens_keys = {control.key for control in self._state.controls.get("Lens", ())}
        wet_control = next((c for c in self._state.controls.get("Ground and Haze", ())
                            if c.key == "wet_ground"), None)
        wet_var = self._state.values.get("wet_ground")
        wet_on = wet_control is not None and wet_var is not None and self._safe(wet_var, wet_control) > 0.0
        for key, slider in self.sliders.items():
            on = True if key == "wet_ground" else (lens_on if key in lens_keys else enabled)
            slider.configure(state="normal" if on else "disabled")
        for box in (self.hero_checkbox, self.effects_checkbox, self.lens_checkbox):
            box.state(["!disabled"] if enabled else ["disabled"])
        self.tracks_checkbox.state(["!disabled"] if (enabled or wet_on) else ["disabled"])
        self.quality_combo.configure(state="readonly" if enabled else "disabled")
        self.notice.set(ON_NOTICE if enabled else OFF_NOTICE)
