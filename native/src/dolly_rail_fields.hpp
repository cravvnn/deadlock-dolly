#pragma once
#include "dolly_rail_kit.hpp"
#include "dolly_scrub_math.hpp"
namespace dolly::rail_fields {
namespace kit = rail_kit;
namespace theme = rail_theme;
namespace fonts = rail_fonts;
// ---- layout scopes -----------------------------------------------------------------------------------------------
// Kara's greyed group (a section at 45 %, inert): Waiting for replay / Working, depth of field without cameras.
struct Greyed {
    bool on;
    explicit Greyed(bool dim);
    Greyed(bool disabled, bool dim_visual);
    ~Greyed();
    Greyed(const Greyed&) = delete;
    Greyed& operator=(const Greyed&) = delete;
};
// Inert without a look of its own: the widgets inside draw their own disabled look (the real BeginDisabled).
struct Inert {
    bool on;
    explicit Inert(bool disabled);
    ~Inert();
    Inert(const Inert&) = delete;
    Inert& operator=(const Inert&) = delete;
};

// ---- widgets -------------------------------------------------------------------------------------------------------
// One edit of a slider / drag field this frame.
struct Edit {
    bool changed = false; // the value moved this frame (dragging, typing, right-click reset)
    bool active = false;  // being dragged or typed in
    bool released =
        false; // the edit ended this frame: commit (release, Enter, click away, right-click reset)
    bool typing = false; // the number entry is open (the caller skips drawing its own value text)
    bool hovered = false;
};

// Log: logarithmic track (min > 0); Log1p: logarithmic from 0 (focus distance, wind speed).
using Map = scrub::Map;

struct SliderOpts {
    Map map = Map::Linear;
    bool hasReset = false; // right-click resets to `reset`
    float reset = 0.0f;
    bool disabled = false;         // the slider's own disabled look (50 %)
    // Opacity of the track, fill and thumb when disabled (here or inside a dimmed Greyed scope): every part is
    // blended against the card once and drawn opaque, so the thumb is one solid colour (kit.css .5; look.js .4).
    float disabledAlpha = 0.5f;
    bool hideFill = false;         // omit blue track fill (e.g., Wind Direction compass slider)
    const char* typeFmt = nullptr; // format of the typed entry (default: the value format)
    bool unclamped_entry = false;  // Snap can author offsets beyond the fine slider range.
    bool hasHardLimits = false;    // Wider click-to-type / readout overshoot bounds [hardMin, hardMax]
    float hardMin = 0.0f;
    float hardMax = 0.0f;
    float snapStep = 0.0f;         // Alt-drag step; 0 picks scrub::AutoSnapStep from range / format
    SliderOpts& DisabledAlpha(float a) {
        disabledAlpha = a;
        return *this;
    }
    SliderOpts& Hard(float lo, float hi) {
        hasHardLimits = true;
        hardMin = lo;
        hardMax = hi;
        return *this;
    }
};
inline SliderOpts Opts(Map m = Map::Linear) {
    SliderOpts o;
    o.map = m;
    return o;
}
inline SliderOpts Resets(float v, bool disabled = false) {
    SliderOpts o;
    o.hasReset = true;
    o.reset = v;
    o.disabled = disabled;
    return o;
}
inline SliderOpts Resets(float v, Map m) {
    SliderOpts o = Resets(v);
    o.map = m;
    return o;
}
inline SliderOpts Snaps(float step, Map m = Map::Linear) {
    SliderOpts o;
    o.map = m;
    o.snapStep = step;
    return o;
}

// Unified scrub keys on every slider, drag field and drag cell:
//   Ctrl  slow / fine   (sliders and fields 0.1x)
//   Shift fast / coarse (sliders 2.5x, fields 10x)
//   Alt   snap to clean steps while dragging
// A modifier going down or up mid-drag re-anchors at the current value: nothing jumps. Ctrl never opens typing.

// Kit slider (Figma 4 px track, 12 px thumb) without a readout: drag with the scrub keys, right-click reset.
// 12 tall, `w` as kit widths.
Edit Slider(const char* id, float* v, float vmin, float vmax, float w,
            const SliderOpts& o = SliderOpts{});
// Slider readouts (SliderValue / SliderRow / SliderLine): press and drag the number left / right to scrub it with
// the scrub keys (Ctrl 0.1x, Shift 10x, Alt snaps); double-click it to type a value (Enter or a click elsewhere
// applies, Esc cancels). A single click changes nothing; right-click the track or readout resets.
// Readout drag speed in scrub units per design px (value units on linear sliders, track position on log ones).
double ReadoutScrubSpeed(float vmin, float vmax, Map map);
// One readout drag frame of `dx` screen px at UI scale `scale` (the widget and the unit tests share it).
float ReadoutScrubStep(scrub::FieldScrub& sc, float current, float dx, float scale, float vmin,
                       float vmax, const char* fmt, const SliderOpts& o, scrub::Mods mods);
// Slider `w` wide plus its value readout (`valueW`, right-aligned) in the current row.
Edit SliderValue(const char* id, float* v, float vmin, float vmax, float w, const char* fmt,
                 float valueW, const ImVec4& valueColor, const SliderOpts& o = SliderOpts{});
// "Movement speed ... 400": label + value row, the slider 15 px below (kit::SliderRow's layout, Kara .dk-slider--stacked). Drag the value to
// scrub it, double-click it to type over it. fmt == nullptr: no value text (the label carries it).
Edit SliderRow(const char* label, float* v, float vmin, float vmax, const char* fmt,
               const SliderOpts& o = SliderOpts{});
// "Distance | slider | 135": label (labelW), 10, slider 275, 10, value right-aligned in 44 (Follow / Bone rows).
// Drag the value to scrub, double-click it to type; the entry spans the track and the value.
Edit SliderLine(const char* label, float* v, float vmin, float vmax, const char* fmt,
                float labelW = 64.0f, float indent = 0.0f, const SliderOpts& o = SliderOpts{});

// Field look (Dolly / Field): drag sideways with the scrub keys (Alt snaps to `snapStep`, 0 = speed x 10). A
// double-click (or keyboard activation) types; a single click changes nothing; right-click resets to `reset`,
// applies when released.
// Kara .dk-num: #0E0E0E + #29292D, 500 12 / 18 #A6A6A6 value 13 in; `centered` = the replay bar's number box
// (white value, centred). In a row it is the row's height up to 34; placed by At() it stays 30 unless `h` > 0
// sets the height (the prototype's is 34). `unit` is drawn right after the value ("\xC2\xB0" for FOV).
Edit DragField(const char* id, double* v, double speed, double reset, float w = 0.0f,
               bool disabled = false, double snapStep = 0.0, bool centered = false,
               const char* unit = nullptr, float h = 0.0f);

// The real overlay's chrome-less DragFloat cells (Campaths Arrive / Bank) over the screen rect `r`: drag sideways
// with the scrub keys, double-click to type in a field over the cell, clamped to
// vmin .. vmax. The caller draws the value text unless e.typing. Call ImGui::SetNextItemAllowOverlap() on the
// row item first.
Edit DragCell(const char* id, const ImRect& r, float* v, float speed, float vmin, float vmax,
              const char* fmt, bool disabled, float snapStep = 0.0f);

// Screen rects of the readout and track a labelled slider drew last (rendered-UI regressions).
struct ReadoutRects {
    ImRect value;
    ImRect track;
};
bool FindReadout(const char* label, ReadoutRects* out);

// The inline number entry drawn last (rendered-UI regressions): its whole-pixel
// box, the font size ImGui laid the text out at, the kit's own size for that
// text, and the top of the text line.
struct TypeInRects {
    ImRect box;
    float font_px = 0.0f;
    float kit_px = 0.0f;
    float text_top = 0.0f;
};
bool LastTypeIn(TypeInRects* out);

// Dropdown with its closed text chosen by the caller (kit::Dropdown shows the item): "Point: Bone" over the items
// "Eyes", "Weapon", "Bone Picker...". Same look as kit::Dropdown and kit::DropdownListLook(). Returns the picked
// index (also when it is the current one: "Bone Picker..." reopens the picker), -1 when nothing was picked.
// 34 tall (a shorter row's height; a 32 row gets the .dk-dd--32 look); the list is at least kit::kMenuMinWidth wide.
int Combo(const char* id, int current, const char* const* items, int count, const char* closedText,
          float w = 0.0f, bool disabled = false, const char* emptyText = nullptr);
// Placeholder in the last kit::Dropdown's closed field ("Select a hero..." while nothing is picked).
void Placeholder(const char* text, bool disabled = false);

void Wrapped(const char* text, const ImVec4& color, kit::Role role = kit::Role::Body,
             float line_height = 16);
void Truncated(const char* text, float width, const ImVec4& color, float line_height = 16);
} // namespace dolly::rail_fields
