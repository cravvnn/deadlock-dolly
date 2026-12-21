#pragma once
#include "dolly_rail_kit.hpp"
#include "dolly_scrub_math.hpp"
namespace dolly::rail_fields {
namespace kit = rail_kit;
namespace theme = rail_theme;
namespace fonts = rail_fonts;
struct Greyed {
    bool on;
    explicit Greyed(bool dim);
    Greyed(bool disabled, bool dim_visual);
    ~Greyed();
    Greyed(const Greyed&) = delete;
    Greyed& operator=(const Greyed&) = delete;
};
struct Inert {
    bool on;
    explicit Inert(bool disabled);
    ~Inert();
    Inert(const Inert&) = delete;
    Inert& operator=(const Inert&) = delete;
};

struct Edit {
    bool changed = false;
    bool active = false;
    bool released =
        false; // the edit ended this frame: commit (release, Enter, click away, right-click reset)
    bool typing = false;
    bool hovered = false;
};

using Map = scrub::Map;

struct SliderOpts {
    Map map = Map::Linear;
    bool hasReset = false;
    float reset = 0.0f;
    bool disabled = false;
    bool hideFill = false;         // omit blue track fill (e.g., Wind Direction compass slider)
    const char* typeFmt = nullptr;
    bool unclamped_entry = false;
    bool hasHardLimits = false;
    float hardMin = 0.0f;
    float hardMax = 0.0f;
    float snapStep = 0.0f;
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

Edit Slider(const char* id, float* v, float vmin, float vmax, float w,
            const SliderOpts& o = SliderOpts{});
double ReadoutScrubSpeed(float vmin, float vmax, Map map);
float ReadoutScrubStep(scrub::FieldScrub& sc, float current, float dx, float scale, float vmin,
                       float vmax, const char* fmt, const SliderOpts& o, scrub::Mods mods);
// Slider `w` wide plus its value readout (`valueW`, right-aligned) in the current row.
Edit SliderValue(const char* id, float* v, float vmin, float vmax, float w, const char* fmt,
                 float valueW, const ImVec4& valueColor, const SliderOpts& o = SliderOpts{});
Edit SliderRow(const char* label, float* v, float vmin, float vmax, const char* fmt,
               const SliderOpts& o = SliderOpts{});
// "Distance | slider | 135": label (labelW), 10, slider 275, 10, value right-aligned in 44 (Follow / Bone rows).
// Drag the value to scrub, double-click it to type; the entry spans the track and the value.
Edit SliderLine(const char* label, float* v, float vmin, float vmax, const char* fmt,
                float labelW = 64.0f, float indent = 0.0f, const SliderOpts& o = SliderOpts{});

Edit DragField(const char* id, double* v, double speed, double reset, float w = 0.0f,
               bool disabled = false, double snapStep = 0.0, bool centered = false,
               const char* suffix = nullptr);

Edit DragCell(const char* id, const ImRect& r, float* v, float speed, float vmin, float vmax,
              const char* fmt, bool disabled, float snapStep = 0.0f);

struct ReadoutRects {
    ImRect value;
    ImRect track;
};
bool FindReadout(const char* label, ReadoutRects* out);

struct TypeInRects {
    ImRect box;
    float font_px = 0.0f;
    float kit_px = 0.0f;
    float text_top = 0.0f;
};
bool LastTypeIn(TypeInRects* out);

int Combo(const char* id, int current, const char* const* items, int count, const char* closedText,
          float w = 0.0f, bool disabled = false, const char* emptyText = nullptr);
void Placeholder(const char* text, bool disabled = false);

void Wrapped(const char* text, const ImVec4& color, kit::Role role = kit::Role::Body,
             float line_height = 16);
void Truncated(const char* text, float width, const ImVec4& color, float line_height = 16);
}
