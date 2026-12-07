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
# The Add light row's volumetric plume button and the placed list's type label.
PLUME_LABEL = "Plume"

MODE_WEATHER = "weather"
MODE_OBJECTS = "objects"


@dataclass(frozen=True)
class Control:
    """One weather slider: its caption, variable, range and how its value reads."""
    key: str
    label: str
    low: float
    high: float
    fmt: str            # str.format spec for the caption value, e.g. "{:.2f}"
    unit: str = ""
    widest: str = ""    # the widest caption value, so the slider never moves
    info: str = ""      # the caption's info bubble, if any


@dataclass
class SceneState:
    preset: tk.Variable
    values: dict        # Control.key -> tk.DoubleVar
    include_in_effects: tk.Variable
    hero_wakes: tk.Variable
    lens_rain: tk.Variable
    preset_labels: tuple
    controls: dict      # card title -> tuple[Control, ...]
    hero_tracks: tk.Variable | None = None
    quality: tk.Variable | None = None
    quality_labels: tuple = ("Standard", "High")
    # Scene sandbox (Objects and lights). Every field is optional so an older
    # embedder that only knows weather still builds a page.
    mode: tk.Variable | None = None
    category: tk.Variable | None = None
    catalog_status: tk.Variable | None = None
    object_count: tk.Variable | None = None
    object_vars: dict = field(default_factory=dict)
    # vpk_models.CATEGORY_FILTERS (the stock catalog's own categories).
    category_labels: tuple = ("All", "Favorites", "Props", "Street", "Architecture",
                              "Vehicles", "Foliage", "Misc", "Characters")
    light_labels: tuple = ("Omni", "Spot", "Directional", "Ortho", "Barn")
    max_objects: int = 64
    # Sky and fog (optional: without them the page has no Sky and fog card).
    atmosphere: dict = field(default_factory=dict)   # Control.key -> tk.DoubleVar
    atmosphere_controls: tuple = ()
    fog_color: tk.Variable | None = None             # "#RRGGBB" shown on the card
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
        row.gap(14)
        self.mode_hint = tk.StringVar(page, "Weather for the shot.")
        row.label(textvariable=self.mode_hint, tone="dim")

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
        self.preset_combo = row.widget(
            ttk.Combobox(row.host, textvariable=state.preset, values=tuple(state.preset_labels),
                         state="readonly", style="Kit.TCombobox"), width="fill")
        self.preset_combo.bind("<<ComboboxSelected>>", lambda _event: commands.weather_changed(), add="+")
        quality_var = state.quality if state.quality is not None else tk.StringVar(page, state.quality_labels[0])
        qrow = weather.row(top=8)
        qrow.label("Quality", width=55, info=QUALITY_INFO)
        qrow.gap(10)
        self.quality_combo = qrow.widget(
            ttk.Combobox(qrow.host, textvariable=quality_var, values=tuple(state.quality_labels),
                         state="readonly", style="Kit.TCombobox"), width="fill")
        self.quality_combo.bind("<<ComboboxSelected>>", lambda _event: commands.weather_changed(), add="+")
        self.notice = tk.StringVar(page, OFF_NOTICE)
        weather.row(height=18).label(textvariable=self.notice, tone="dim")
        sliders(weather, state.controls["Weather"])

        precip = self.precip_card = side.add_card("Precipitation", info=PRECIP_INFO)
        sliders(precip, state.controls["Precipitation"])

        wind = self.wind_card = main.add_card("Wind", info=WIND_INFO)
        sliders(wind, state.controls["Wind"])
        row = wind.row(top=10, height=18)
        self.hero_checkbox = row.widget(
            ttk.Checkbutton(row.host, text="Hero wakes", variable=state.hero_wakes,
                            command=commands.weather_changed, style="Kit.TCheckbutton"))
        row.gap(5)
        row.info(HERO_INFO)

        ground = self.ground_card = side.add_card("Ground and Haze", info=GROUND_INFO)
        sliders(ground, state.controls["Ground and Haze"])
        row = ground.row(top=10, height=18)
        self.effects_checkbox = row.widget(
            ttk.Checkbutton(row.host, text="Include in Effects layer", variable=state.include_in_effects,
                            command=commands.weather_changed, style="Kit.TCheckbutton"))
        row.gap(5)
        row.info(EFFECTS_INFO)
        row = ground.row(top=10, height=18)
        tracks = state.hero_tracks if state.hero_tracks is not None else tk.BooleanVar(page, True)
        self.tracks_checkbox = row.widget(
            ttk.Checkbutton(row.host, text="Hero tracks", variable=tracks,
                            command=commands.weather_changed, style="Kit.TCheckbutton"))
        row.gap(5)
        row.info(TRAILS_INFO)
        self.trails_status = tk.StringVar(page, TRAILS_NONE)
        ground.row(top=5, height=18).label(textvariable=self.trails_status, tone="dim")

        lens = self.lens_card = main.add_card("Lens", info=LENS_INFO)
        row = lens.row(height=18)
        self.lens_checkbox = row.widget(
            ttk.Checkbutton(row.host, text="Rain on the lens", variable=state.lens_rain,
                            command=commands.weather_changed, style="Kit.TCheckbutton"))
        sliders(lens, state.controls["Lens"], first_top=10)

        # Sky and fog: kept out of self.sliders, which grey while the weather is Off.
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
            self.sky_combo = row.widget(
                ttk.Combobox(row.host, textvariable=state.sky, values=tuple(state.sky_labels),
                             state="readonly", style="Kit.TCombobox"), width="fill")
            self.sky_combo.bind("<<ComboboxSelected>>", lambda _event: commands.atmosphere_changed(),
                                add="+")
            row.gap(CLUSTER_GAP)
            self.sky_browse_button = row.button("Browse\u2026", lambda: commands.sky_browse())
            if state.sky_status is not None:
                atmo.row(top=5, height=18).label(textvariable=state.sky_status, tone="dim")
            sliders(atmo, sky_controls, first_top=8, values=state.atmosphere,
                    target=self.atmosphere_sliders, changed=commands.atmosphere_changed)
            row = atmo.row(top=10)
            self.sky_reset_button = row.button("Reset sky", lambda: commands.sky_reset())
            page.bento([((mode_card, weather), (precip,)), ((wind, lens), (ground, atmo))])
        else:
            page.bento([((mode_card, weather), (precip,)), ((wind, lens), (ground,))])

        self._build_objects(page, state, commands)
        self.playback_host = page.host_card("Shot Playback", where="dock", art=art.playback_art)
        page.bind("<Destroy>", self._cancel_thumbs, add="+")
        page.watch_focus()
        self.set_mode(MODE_WEATHER)

    # -- objects and lights ---------------------------------------------------------------------
    def _object_var(self, state, name, factory, value):
        variable = state.object_vars.get(name)
        if variable is None:
            variable = state.object_vars[name] = factory(self.scene_page, value=value)
        return variable

    def _build_objects(self, page, state, commands):
        s = page.scale
        self._catalog_status = state.catalog_status or tk.StringVar(page, "Open Objects and lights.")
        self._object_count = state.object_count or tk.StringVar(page, "0 / 64")

        catalog = self.catalog_card = page.add_card("Stock models", info=CATALOG_INFO,
                                                    edge="card_edge_pinned")
        row = catalog.row()
        row.label("Search", width=55)
        row.gap(10)
        self.catalog_search = row.widget(
            ttk.Entry(row.host, textvariable=self._object_var(state, "search", tk.StringVar, "")),
            width="fill")
        self.catalog_search.bind("<KeyRelease>", lambda _event: commands.catalog_changed(), add="+")
        self._category = state.category or tk.StringVar(page, "All")
        self.category_buttons: dict[str, ttk.Button] = {}
        for index, label in enumerate(state.category_labels):
            if index % 4 == 0:
                row = catalog.row(top=SECTION_GAP if index == 0 else TIGHT_GAP)
                row.label("Filter" if index == 0 else "", width=55)
                row.gap(10)
            button = row.widget(
                ttk.Button(row.host, text=label, style="Kit.Tab.TButton",
                           command=lambda value=label: self._category_changed(value)), width=92)
            self.category_buttons[label] = button
            row.gap(CLUSTER_GAP)
        row = catalog.row(top=SECTION_GAP)
        row.label("", width=55)
        row.gap(10)
        row.label(textvariable=self._catalog_status, tone="dim", wrap=True)

        self.catalog_tree = ttk.Treeview(catalog.host, columns=("category",),
                                         show="tree headings", height=6,
                                         selectmode="browse")
        self.catalog_tree.heading("#0", text="Model", anchor="w")
        self.catalog_tree.heading("category", text="Category", anchor="w")
        self.catalog_tree.column("#0", width=px(s, 260), minwidth=px(s, 180), stretch=True)
        self.catalog_tree.column("category", width=px(s, 90), minwidth=px(s, 70), stretch=False)
        self.catalog_tree.configure(style="Kit.Treeview")
        self.catalog_tree.bind("<<TreeviewSelect>>", self._catalog_selected)
        catalog.block(self.catalog_tree, top=SECTION_GAP, height=170, bleed_left=0)

        row = catalog.row(top=SECTION_GAP, height=96)
        row.label("Preview", width=55)
        row.gap(10)
        self.preview_label = tk.Label(row.host, background=ui_theme.TOKENS["field"], borderwidth=0,
                                      highlightthickness=0)
        row.widget(self.preview_label, width=96, height=96)
        row.gap(14)
        self.add_prop_button = row.button("Add prop", lambda: commands.add_prop(), kind="primary")
        row.gap(CLUSTER_GAP)
        self.favorite_button = row.button(
            "☆ Favorite", lambda: self._toggle_favorite(), state="disabled")

        row = catalog.row(top=SECTION_GAP)
        row.label("Add light", width=55)
        row.gap(10)
        for label in state.light_labels:
            row.widget(
                ttk.Button(row.host, text=label, style="Kit.Tab.TButton",
                           command=lambda value=label: commands.add_light(value)), width=84)
            row.gap(CLUSTER_GAP)
        # A volumetric plume of smoke, steam or mist (drawn with the weather off too).
        self.add_plume_button = row.widget(
            ttk.Button(row.host, text=PLUME_LABEL, style="Kit.Tab.TButton",
                       command=lambda: commands.add_light(PLUME_LABEL)), width=84)

        placed = self.placed_card = page.add_card("Placed objects", info=PLACED_INFO,
                                                  edge="card_edge_pinned")
        row = placed.trailing
        self.placed_count = row.label("", textvariable=self._object_count, tone="dim")
        self.placed_tree = ttk.Treeview(placed.host, columns=("kind", "name"), show="headings",
                                        height=5, selectmode="browse")
        self.placed_tree.heading("kind", text="Type", anchor="w")
        self.placed_tree.heading("name", text="Name", anchor="w")
        self.placed_tree.column("kind", width=px(s, 90), minwidth=px(s, 70), stretch=False)
        self.placed_tree.column("name", width=px(s, 460), minwidth=px(s, 200), stretch=True)
        self.placed_tree.configure(style="Kit.Treeview")
        self.placed_tree.bind("<<TreeviewSelect>>", self._placed_selected)
        placed.block(self.placed_tree, top=SECTION_GAP, height=130)
        row = placed.row(top=SECTION_GAP)
        self.delete_object_button = row.button("Delete selected object",
                                               lambda: commands.delete_object())
        row.gap(CLUSTER_GAP)
        self.duplicate_object_button = row.button("Duplicate",
                                                  lambda: commands.duplicate_object())
        row.gap(14)
        self.clear_objects_button = row.button("Clear all", lambda: self._clear_objects())
        placed.row(top=ROW_GAP, height=18).label(
            text="Select a row to inspect it. Include in Players is off unless you turn it on.",
            tone="dim")

        inspector = self.inspector_card = page.add_card("Selected object", info=INSPECTOR_INFO,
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
        ):
            variables[name] = self._object_var(state, name, factory, value)

        row = inspector.row()
        row.label("Name", width=55)
        row.gap(10)
        self.name_entry = row.widget(ttk.Entry(row.host, textvariable=variables["name"],
                                                style="Kit.TEntry"), width="fill")
        row = inspector.row(top=SECTION_GAP)
        row.label("Light", width=55)
        row.gap(10)
        self.light_combo = row.widget(
            ttk.Combobox(row.host, textvariable=variables["light_type"],
                         values=tuple(state.light_labels), state="readonly",
                         style="Kit.TCombobox"), width=110)
        row.gap(14)
        self.visible_checkbox = row.widget(
            ttk.Checkbutton(row.host, text="Visible", variable=variables["visible"],
                            command=lambda: commands.object_changed("flags"),
                            style="Kit.TCheckbutton"))
        row.gap(10)
        self.shadows_checkbox = row.widget(
            ttk.Checkbutton(row.host, text="Shadows", variable=variables["cast_shadows"],
                            command=lambda: commands.object_changed("flags"),
                            style="Kit.TCheckbutton"))
        row.gap(10)
        # Omni, spot and barn lights scatter in the map's volumetric fog.
        self.fog_checkbox = row.widget(
            ttk.Checkbutton(row.host, text="Fog", variable=variables["volumetric_fog"],
                            command=lambda: commands.object_changed("flags"),
                            style="Kit.TCheckbutton"))

        for title, keys, top, with_scale in (
            ("Position", ("pos_x", "pos_y", "pos_z"), SECTION_GAP, False),
            ("Angles", ("ang_pitch", "ang_yaw", "ang_roll"), ROW_GAP, True),
        ):
            row = inspector.row(top=top)
            row.label(title, width=55)
            row.gap(10)
            for key in keys:
                self._entries[key] = row.widget(
                    ttk.Entry(row.host, textvariable=variables[key], style="Kit.TEntry"), width=80)
                row.gap(CLUSTER_GAP)
            if with_scale:
                row.gap(8)
                row.label("Scale", width=40)
                row.gap(CLUSTER_GAP)
                self._entries["scale"] = row.widget(
                    ttk.Entry(row.host, textvariable=variables["scale"], style="Kit.TEntry"),
                    width=70)

        for key in ("pos_x", "pos_y", "pos_z", "ang_pitch", "ang_yaw", "ang_roll", "scale"):
            entry = self._entries[key]
            entry.bind("<Return>", lambda _event: commands.object_changed("transform"), add="+")
            entry.bind("<FocusOut>", lambda _event: commands.object_changed("transform"), add="+")
        self.name_entry.bind("<Return>", lambda _event: commands.object_changed("transform"), add="+")
        self.name_entry.bind("<FocusOut>", lambda _event: commands.object_changed("transform"), add="+")

        row = inspector.row(top=SECTION_GAP)
        row.label("Camera", width=55, info=CAMERA_INFO)
        row.gap(10)
        self.focus_camera_button = row.button("Focus camera", lambda: commands.focus_camera())
        row.gap(CLUSTER_GAP)
        self.aim_from_camera_button = row.button("Aim from camera",
                                                 lambda: commands.aim_from_camera())

        row = inspector.row(top=SECTION_GAP, height=18)
        row.label("Include in Players layer", width=170, info=PLAYERS_INFO)
        row.gap(8)
        self.players_checkbox = row.widget(
            ttk.Checkbutton(row.host, text="", variable=variables["include_in_players"],
                            command=lambda: commands.object_changed("flags"),
                            style="Kit.TCheckbutton"))

        self.light_combo.bind("<<ComboboxSelected>>",
                              lambda _event: commands.object_changed("light_type"), add="+")
        row = inspector.row(top=SECTION_GAP)
        row.label("Colour", width=55)
        row.gap(10)
        for key in ("color_r", "color_g", "color_b"):
            entry = self._entries[key] = row.widget(
                ttk.Entry(row.host, textvariable=variables[key], style="Kit.TEntry"), width=70)
            entry.bind("<Return>", lambda _event: commands.object_changed("color"), add="+")
            entry.bind("<FocusOut>", lambda _event: commands.object_changed("color"), add="+")
            row.gap(CLUSTER_GAP)
        row.label("0–1", width=30, tone="dim")

        sliders = []
        self._slider_labels = {}
        for idx, (key, label, low, high) in enumerate((
            ("intensity", "Intensity", 0.0, 100.0),
            ("radius", "Radius", 16.0, 16384.0),
            ("inner_cone", "Inner cone", 0.0, 89.0),
            ("outer_cone", "Outer cone", 1.0, 89.5),
        )):
            row = inspector.row(top=SECTION_GAP if idx == 0 else ROW_GAP)
            self._slider_labels[key] = row.label(label, width=80)
            row.gap(10)
            slider = row.widget(
                KitSlider(row.host, from_=low, to=high, variable=variables[key],
                          command=lambda _value: None), width="fill")
            sliders.append(slider)
            slider.bind("<ButtonRelease-1>",
                        lambda _event, w=slider, name=key:
                            commands.object_changed(name) if str(w.cget("state")) != "disabled" else None,
                        add="+")
            slider.bind("<KeyRelease>",
                        lambda _event, w=slider, name=key:
                            commands.object_changed(name) if str(w.cget("state")) != "disabled" else None,
                        add="+")

        # Softness 0-100 % (Blender's light Radius / spot Blend), with a key
        # diamond that keys the light's look at the Anim playhead.
        row = inspector.row(top=ROW_GAP)
        self._slider_labels["softness"] = row.label("Softness", width=80, info=SOFTNESS_INFO)
        row.gap(10)
        self.softness_slider = row.widget(
            KitSlider(row.host, from_=0.0, to=100.0, variable=variables["softness"],
                      command=lambda _value: None), width="fill")
        sliders.append(self.softness_slider)
        self.softness_slider.bind(
            "<ButtonRelease-1>",
            lambda _event, w=self.softness_slider:
                commands.object_changed("softness") if str(w.cget("state")) != "disabled" else None,
            add="+")
        self.softness_slider.bind(
            "<KeyRelease>",
            lambda _event, w=self.softness_slider:
                commands.object_changed("softness") if str(w.cget("state")) != "disabled" else None,
            add="+")
        row.gap(CLUSTER_GAP)
        self.softness_key_button = row.button("\u25c6", lambda: commands.key_object("softness"),
                                              width=30)

        # Spot, omni and barn: the one-click Soft reflection look.
        row = inspector.row(top=ROW_GAP)
        row.label("Look", width=80)
        row.gap(10)
        self.soft_reflection_button = row.button(
            "Soft reflection", lambda: commands.object_changed("soft_reflection"))
        row.gap(6)
        row.info(SOFT_REFLECTION_INFO)

        # A prop or character shares the transform, flags and camera controls;
        # the light type, colour, intensity, radius, cones, softness and the
        # Soft reflection look apply to lights only.
        self._light_controls = [self.light_combo, self.softness_key_button,
                                self.soft_reflection_button, self.fog_checkbox,
                                *(self._entries[key] for key in ("color_r", "color_g", "color_b"))]
        self._inspector_controls = [self.name_entry, self.visible_checkbox,
                                    self.shadows_checkbox, self.players_checkbox,
                                    self.focus_camera_button, self.aim_from_camera_button,
                                    *(entry for key, entry in self._entries.items()
                                      if key not in ("color_r", "color_g", "color_b"))]
        self._inspector_sliders = sliders
        self.catalog_rows = []
        self._set_inspector_enabled(False)
        self._sync_category_styles()

    def _set_inspector_enabled(self, enabled: bool, *, light: bool = False, sun: bool = False,
                               plume: bool = False):
        """Enable the inspector for a selected object. The light-only controls
        follow ``light`` (off for a prop or character); Soft reflection also
        needs a light that is not a sun (directional / ortho). A volumetric
        ``plume`` shares the colour, intensity (density), radius, cone and
        softness (jet speed) controls, never the light type, Soft reflection
        or Fog."""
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
        if plume:
            apply([getattr(self, "shadows_checkbox", None),
                   getattr(self, "players_checkbox", None)], False)
        lights = list(getattr(self, "_light_controls", []))
        soft = getattr(self, "soft_reflection_button", None)
        fog = getattr(self, "fog_checkbox", None)
        combo = getattr(self, "light_combo", None)
        light_only = {id(widget) for widget in (soft, fog, combo) if widget is not None}
        apply([widget for widget in lights if id(widget) not in light_only],
              enabled and (light or plume))
        apply([combo] if combo in lights else [], enabled and light)
        apply([soft] if soft in lights else [], enabled and light and not sun)
        apply([fog] if fog in lights else [], enabled and light and not sun)
        apply(getattr(self, "_inspector_sliders", []), enabled and (light or plume))
        slider_labels = getattr(self, "_slider_labels", {})
        for key, light_lbl, plume_lbl in (
            ("intensity", "Intensity", "Density"),
            ("softness", "Softness", "Jet speed"),
        ):
            lbl_widget = slider_labels.get(key)
            if lbl_widget is not None:
                try:
                    lbl_widget.configure(text=plume_lbl if plume else light_lbl)
                except tk.TclError:
                    pass

    # -- mode ------------------------------------------------------------------------------------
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
        for card in (self.catalog_card, self.placed_card, self.inspector_card):
            card.set_visible(objects)
        try:
            self.weather_tab.configure(style="Kit.Tab.TButton" if objects else "Kit.Tab.Selected.TButton")
            self.objects_tab.configure(style="Kit.Tab.Selected.TButton" if objects else "Kit.Tab.TButton")
        except tk.TclError:
            pass
        self.mode_hint.set("Stock props and Dolly lights." if objects else "Weather for the shot.")
        self.scene_page.layout()

    def mode(self) -> str:
        return self._mode

    # -- catalog ---------------------------------------------------------------------------------
    def refresh_catalog(self, rows, total: int, message: str = "") -> None:
        tree = getattr(self, "catalog_tree", None)
        if tree is None:
            return
        self._sync_category_styles()
        self._refreshing = True
        try:
            for item in tree.get_children():
                tree.delete(item)
            self._catalog = {}
            self._thumb_images = {}
            self._thumb_polls = 0
            for row in list(rows)[:200]:
                self._catalog[row.id] = row
                label = f"★ {row.name}" if row.favorite else row.name
                tree.insert("", "end", iid=str(row.id), text=label,
                            values=(row.category,))
            if self._thumb_job is not None:
                try:
                    self.scene_page.after_cancel(self._thumb_job)
                except (tk.TclError, ValueError):
                    pass
                self._thumb_job = None
            status = message or f"{total:,} stock models. Showing {len(self._catalog)}."
            if self._catalog_status.get() != status:
                self._catalog_status.set(status)
            if self._catalog:
                self._commands.request_thumbnails(list(self._catalog.values())[:40])
                self._schedule_thumbs()
            self._sync_favorite_button()
        finally:
            self._refreshing = False

    def selected_catalog(self):
        tree = getattr(self, "catalog_tree", None)
        if tree is None:
            return None
        selection = tree.selection()
        if not selection:
            return None
        try:
            return self._catalog.get(int(selection[0]))
        except ValueError:
            return None

    def select_catalog(self, model_id):
        """Select one catalog row by id (used after a favorite toggle)."""
        tree = getattr(self, "catalog_tree", None)
        if tree is None:
            return None
        try:
            iid = str(int(model_id))
        except (TypeError, ValueError):
            return None
        if iid not in tree.get_children():
            self._sync_favorite_button()
            return None
        self._refreshing = True
        try:
            tree.selection_set(iid)
            tree.see(iid)
        finally:
            self._refreshing = False
        row = self._catalog.get(int(iid))
        if row is not None:
            self._show_preview(row)
            self._load_thumbs()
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

    def _category_changed(self, label):
        self._category.set(label)
        self._sync_category_styles()
        self._commands.catalog_changed()

    def _sync_category_styles(self):
        current = str(self._category.get()) if getattr(self, "_category", None) else "All"
        for label, button in self.category_buttons.items():
            try:
                button.configure(style="Kit.Tab.Selected.TButton" if label == current
                                 else "Kit.Tab.TButton")
            except tk.TclError:
                pass

    def _catalog_selected(self, _event=None):
        if self._refreshing:
            return
        row = self.selected_catalog()
        self._sync_favorite_button()
        if row is None:
            return
        self._show_preview(row)
        self._load_thumbs()

    def _show_preview(self, row) -> None:
        self._preview_image = None
        self.preview_label.configure(image="")
        path = self._commands.thumbnail_file(row.model, row.category)
        if not path:
            return
        try:
            image = tk.PhotoImage(master=self.scene_page, file=str(path))
        except tk.TclError:
            return
        self._preview_image = image
        self.preview_label.configure(image=image)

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
        tree = getattr(self, "catalog_tree", None)
        if tree is None or self._mode != MODE_OBJECTS:
            return
        pending = False
        for iid in tree.get_children()[:80]:
            if iid in self._thumb_images:
                continue
            row = self._catalog.get(int(iid))
            if row is None:
                continue
            path = self._commands.thumbnail_file(row.model, row.category)
            if not path:
                pending = True
                continue
            try:
                image = tk.PhotoImage(master=self.scene_page, file=str(path)).subsample(4)
            except tk.TclError:
                continue
            self._thumb_images[iid] = image
            tree.item(iid, image=image)
        selected = self.selected_catalog()
        if selected is not None and self._preview_image is None:
            self._show_preview(selected)
        if pending and self._thumb_polls < 20:
            self._thumb_polls += 1
            self._thumb_job = self.scene_page.after(200, self._load_thumbs)

    # -- placed objects --------------------------------------------------------------------------
    def refresh_objects(self, objects, selected: int = -1) -> None:
        count = getattr(self, "_object_count", None)
        if count is not None:
            count.set(f"{len(objects)} / {self._state.max_objects}")
        tree = getattr(self, "placed_tree", None)
        if tree is None:
            return
        self._refreshing = True
        self._selected_object = selected
        try:
            for item in tree.get_children():
                tree.delete(item)
            for index, obj in enumerate(objects):
                label = getattr(obj, "name", "") or self._object_name(obj)
                kind = ("Light" if getattr(obj, "is_light", False)
                        else PLUME_LABEL if getattr(obj, "is_plume", False) else "Prop")
                if kind == "Light":
                    from ..vpk_thumbnails import LIGHT_LABELS
                    kind = LIGHT_LABELS.get(getattr(obj, "light_type", "spot"), "Light")
                tree.insert("", "end", iid=str(index), values=(kind, label))
            if 0 <= selected < len(objects):
                tree.selection_set(str(selected))
                tree.see(str(selected))
                obj = objects[selected]
                self._fill_object(obj)
                is_light = bool(getattr(obj, "is_light", False))
                sun = getattr(obj, "light_type", "") in ("directional", "ortho")
                self._set_inspector_enabled(True, light=is_light, sun=sun,
                                            plume=bool(getattr(obj, "is_plume", False)))
            else:
                tree.selection_remove(*tree.selection())
                self._set_inspector_enabled(False)
        finally:
            self._refreshing = False

    @staticmethod
    def _object_name(obj) -> str:
        model = getattr(obj, "model", "") or ""
        if model:
            from ..vpk_models import display_name
            return display_name(model)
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
        }
        from ..vpk_thumbnails import LIGHT_LABELS
        values["light_type"] = LIGHT_LABELS.get(getattr(obj, "light_type", "spot"), "Spot")
        for name, value in values.items():
            variable = variables.get(name)
            if variable is None:
                continue
            try:
                variable.set(f"{value:g}" if isinstance(value, (int, float))
                             and not isinstance(value, bool) else value)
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

    # -- weather compatibility -------------------------------------------------------------------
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
        """Grey weather-only controls while the weather is Off (wet ground works standalone)."""
        # The lens sliders also wait for their own switch, as the drawer greys them.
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
