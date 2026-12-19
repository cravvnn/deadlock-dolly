#include "dolly_rail_fields.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>
namespace dolly::rail_fields {
namespace kit = rail_kit;
namespace theme = rail_theme;
namespace fonts = rail_fonts;
namespace {
bool SafeButtonBehavior(const ImRect& rect, ImGuiID id, bool* hovered, bool* held,
                        ImGuiButtonFlags flags = 0) {
    if (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled) {
        *hovered = *held = false;
        if (GImGui->ActiveId == id)
            ImGui::ClearActiveID();
        return false;
    }
    return ImGui::ButtonBehavior(rect, id, hovered, held, flags);
}

float S() {
    return kit::Scale();
}
ImU32 C(const ImVec4& c) {
    return theme::U32(c);
}

// Polyline in design px from `o` (screen px) with round caps and joins (the kit's chevrons).
void Stroke(ImDrawList* dl, ImVec2 o, std::initializer_list<ImVec2> pts, float th, ImU32 col) {
    const float s = S();
    dl->PathClear();
    for (const ImVec2& p : pts)
        dl->PathLineTo(ImVec2(o.x + p.x * s, o.y + p.y * s));
    dl->PathStroke(col, 0, th * s);
    for (const ImVec2& p : pts)
        dl->AddCircleFilled(ImVec2(o.x + p.x * s, o.y + p.y * s), th * s * 0.5f, col, 12);
}

struct AlphaScope { // the kit's own disabled look: 50 %
    bool on;
    explicit AlphaScope(bool dim) : on(dim) {
        if (on)
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
    }
    ~AlphaScope() {
        if (on)
            ImGui::PopStyleVar();
    }
};

// ---- value mapping and modifiers (scrub::ToT / FromT via the Map type) -------------------------------------------
// ImGui sliders round a dragged value to the precision its format shows ("%.0f" -> whole numbers).
double RoundToFormat(double v, const char* fmt) {
    return scrub::Snap(v, scrub::FormatQuantum(fmt));
}

// The scrub keys held by the active widget `id`. An Alt held for snapping is claimed until its release, so letting
// go of it never toggles ImGui's keyboard menu layer. Alt is read from raw key state because claiming it hides it
// from io.KeyAlt on subsequent frames of the hold.
scrub::Mods HeldMods(ImGuiID id) {
    const ImGuiIO& io = ImGui::GetIO();
    const bool alt = ImGui::GetKeyData(ImGuiMod_Alt)->Down;
    if (alt)
        ImGui::SetKeyOwner(ImGuiMod_Alt, id, ImGuiInputFlags_LockUntilRelease);
    return scrub::FromKeys(io.KeyCtrl, io.KeyShift, alt);
}

// Value text of a readout; never "-0.00".
void FormatValue(char (&out)[32], const char* fmt, float v) {
    snprintf(out, sizeof(out), fmt, v);
    if (!strncmp(out, "-0", 2) && std::atof(out) == 0.0)
        memmove(out, out + 1, strlen(out));
}

// Readout and track rects drawn this frame, keyed by the row label (rendered-UI regressions).
std::unordered_map<ImGuiID, ReadoutRects>& Readouts() {
    static std::unordered_map<ImGuiID, ReadoutRects> map;
    return map;
}

TypeInRects& LastTypeInRects() {
    static TypeInRects rects;
    return rects;
}

// The inline number entry of a slider readout / drag field: ImGui's own TempInput (the real overlay's sliders do
// the same), drawn in the Field look over `bb`. `open` starts it this frame without a click inside `bb` (a click
// on the readout, the release of a click on a drag field): InputText takes the active id from a nav activation
// that prefers text input, so the text is focused and selected at once. Enter or a click elsewhere applies, Esc
// cancels; while it is open ImGui reports WantTextInput, so Escape never reaches the drawer or sandbox cancel.
//
// The text is drawn exactly like PaintText: the kit's BodyMedium size (ExactWindowFontScale divides out the
// window font scale a scrolling drawer's child inherits, which otherwise scaled it twice: blurry, oversized and
// cut off), its baseline centred in the box the kit way and on a whole pixel. The box is at least 24 design px
// tall and snapped to whole pixels, so the accent stroke and the selection stay sharp at any UI scale.
void TypeIn(const ImRect& area, ImGuiID id, const char* label, ImGuiDataType type, void* v,
            const char* fmt, const void* vmin, const void* vmax, float padX, bool open) {
    ImGuiContext& g = *GImGui;
    const float s = S();
    const float minHeight = std::round(24.0f * s);
    const float cy = (area.Min.y + area.Max.y) * 0.5f;
    const float height = std::max(std::round(area.GetHeight()), minHeight);
    const float top = std::round(cy - height * 0.5f);
    const ImRect bb(ImVec2(std::round(area.Min.x), top),
                    ImVec2(std::round(area.Max.x), top + height));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float stroke = std::max(1.0f, std::round(s));
    dl->AddRectFilled(bb.Min, bb.Max, C(theme::bg_field_soft), 4.0f * s);
    // Inside stroke on whole pixels (a 1 px line centred on a pixel edge smears over two).
    dl->AddRect(ImVec2(bb.Min.x + stroke * 0.5f, bb.Min.y + stroke * 0.5f),
                ImVec2(bb.Max.x - stroke * 0.5f, bb.Max.y - stroke * 0.5f), C(theme::accent_default),
                4.0f * s - stroke * 0.5f, 0, stroke);
    ImFont* f = fonts::Get(kit::Role::BodyMedium);
    const float px = fonts::PixelSize(kit::Role::BodyMedium) * s;
    const float previous_scale = ImGui::GetCurrentWindow()->FontWindowScale;
    ImGui::SetWindowFontScale(kit::ExactWindowFontScale(f, px));
    ImGui::PushFont(f);
    // PaintText's baseline: the font's ascent + descent box centred in the line, on a whole pixel.
    const float lineTop =
        std::round(bb.Min.y + fonts::BaselineOffset(kit::Role::BodyMedium, height / s) * s) -
        std::round(f->Ascent * (px / f->FontSize));
    const float padY = std::clamp(lineTop - bb.Min.y, 0.0f, std::max(0.0f, height - px));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::round(padX * s), padY));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f * s);
    LastTypeInRects() = TypeInRects{bb, ImGui::GetFontSize(), px, bb.Min.y + padY};
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, theme::text_primary);
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, theme::accent_default);
    const ImGuiID navId = g.NavActivateId;
    const ImGuiActivateFlags navFlags = g.NavActivateFlags;
    if (open) {
        g.NavActivateId = id;
        g.NavActivateFlags = ImGuiActivateFlags_PreferInput;
    }
    ImGui::TempInputScalar(bb, id, label, type, v, fmt, vmin, vmax);
    if (open) {
        g.NavActivateId = navId;
        g.NavActivateFlags = navFlags;
    }
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
    ImGui::SetWindowFontScale(previous_scale);
}

// Hover / press handling shared by the slider and the drag fields. Ctrl is a scrub modifier (fine), so a Ctrl+click
// starts a drag like any other press and never opens the number entry.
struct PressResult {
    bool type = false;  // open the number entry now (keyboard activation, or a double-click on a field)
    bool right = false; // right-click: reset
};
PressResult Press(const ImRect& r, ImGuiID id, bool disabled, bool doubleClickTypes) {
    ImGuiContext& g = *GImGui;
    PressResult p;
    const bool hovered =
        ImGui::ItemHoverable(r, id, g.LastItemData.ItemFlags); // also claims hover when disabled
    if (disabled || (g.CurrentItemFlags & ImGuiItemFlags_Disabled))
        return p;
    if (g.NavActivateId == id) {
        p.type = true;
        return p;
    }
    if (!hovered)
        return p;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        p.right = true;
        return p;
    }
    if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        return p;
    if (doubleClickTypes && g.IO.MouseClickedCount[ImGuiMouseButton_Left] == 2) {
        p.type = true;
        return p;
    }
    ImGui::SetActiveID(id, ImGui::GetCurrentWindow());
    ImGui::SetFocusID(id, ImGui::GetCurrentWindow());
    ImGui::FocusWindow(ImGui::GetCurrentWindow());
    return p;
}

// A slider's number readout is a scrub target of its own: press and drag left / right scrubs the value (the scrub
// keys apply), a double-click or a keyboard activation opens the number entry, right-click resets. A single click
// that never drags changes nothing.
struct ReadoutHit {
    ImGuiID id = 0;
    bool type = false;  // open the number entry now
    bool right = false; // right-click: reset
    bool hovered = false;
};
ReadoutHit ReadoutItem(const ImRect& r, ImGuiID id, bool disabled) {
    ImGuiContext& g = *GImGui;
    ReadoutHit h;
    h.id = id;
    if (!ImGui::ItemAdd(r, id))
        return h;
    if (disabled || (g.CurrentItemFlags & ImGuiItemFlags_Disabled)) {
        if (g.ActiveId == id)
            ImGui::ClearActiveID();
        return h;
    }
    if (g.NavActivateId == id) {
        h.type = true;
        return h;
    }
    const bool over = ImGui::ItemHoverable(r, id, g.LastItemData.ItemFlags);
    h.hovered = (over && g.ActiveId == 0) || g.ActiveId == id;
    if (!h.hovered)
        return h;
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (!over || g.ActiveId == id)
        return h;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        h.right = true;
    } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (g.IO.MouseClickedCount[ImGuiMouseButton_Left] == 2) {
            h.type = true;
        } else {
            ImGui::SetActiveID(id, ImGui::GetCurrentWindow());
            ImGui::SetFocusID(id, ImGui::GetCurrentWindow());
            ImGui::FocusWindow(ImGui::GetCurrentWindow());
        }
    }
    return h;
}

// Readout scrub position: the value itself on a linear slider, the unclamped log position on a Log / Log1p slider
// (so a value typed past vmax keeps scrubbing proportionally to its size).
double ReadoutToU(double v, float vmin, float vmax, scrub::Map m) {
    switch (m) {
    case scrub::Map::Log:
        if (vmin > 0.0f && vmax > vmin)
            return std::log(std::max(v, double(vmin)) / vmin) / std::log(double(vmax) / vmin);
        return 0.0;
    case scrub::Map::Log1p:
        return vmax > 0.0f ? std::log1p(std::max(v, 0.0)) / std::log1p(double(vmax)) : 0.0;
    default:
        return v;
    }
}
double ReadoutFromU(double u, float vmin, float vmax, scrub::Map m) {
    switch (m) {
    case scrub::Map::Log:
        if (vmin > 0.0f && vmax > vmin)
            return vmin * std::pow(double(vmax) / vmin, u);
        return vmin;
    case scrub::Map::Log1p:
        return std::expm1(u * std::log1p(std::max(double(vmax), 0.0)));
    default:
        return u;
    }
}
} // namespace

// Readout drag speed in scrub units per design px: a full linear range over 200 px, a whole log track over 200 px.
double ReadoutScrubSpeed(float vmin, float vmax, scrub::Map map) {
    if (map != scrub::Map::Linear)
        return 1.0 / 200.0;
    const double span = std::abs(double(vmax) - double(vmin));
    return span > 0.0 && std::isfinite(span) ? span / 200.0 : 0.01;
}

// One readout drag frame: `dx` screen px at UI scale `scale`. Ctrl 0.1x, Shift 10x, Alt snaps to o.snapStep (or the
// slider's automatic step); a modifier change re-anchors at the current value. Rounded to `fmt`, clamped to
// vmin .. vmax unless o.unclamped_entry.
float ReadoutScrubStep(scrub::FieldScrub& sc, float current, float dx, float scale, float vmin,
                       float vmax, const char* fmt, const SliderOpts& o, scrub::Mods mods) {
    if (mods.bits() != sc.mods) {
        sc.mods = mods.bits();
        sc.start = ReadoutToU(current, vmin, vmax, o.map);
        sc.accum = 0.0;
    }
    sc.accum += double(dx) / double(std::max(scale, 1e-3f)) *
                ReadoutScrubSpeed(vmin, vmax, o.map) * scrub::FieldRate(mods);
    double v = ReadoutFromU(sc.start + sc.accum, vmin, vmax, o.map);
    const double q = scrub::FormatQuantum(fmt);
    if (mods.snap) {
        const double step = o.snapStep > 0.0f
                                ? double(o.snapStep)
                                : scrub::AutoSnapStep(vmin, vmax, o.map, v,
                                                      scrub::AngularFormat(fmt), q);
        v = scrub::Snap(v, step);
    } else if (q > 0.0) {
        v = scrub::Snap(v, q);
    }
    if (!std::isfinite(v))
        return current;
    if (!o.unclamped_entry) {
        const double lo = o.hasHardLimits ? double(o.hardMin) : double(vmin);
        const double hi = o.hasHardLimits ? double(o.hardMax) : double(vmax);
        v = std::clamp(v, lo, hi);
    } else if (o.map == scrub::Map::Log)
        v = std::max(v, double(vmin));
    else if (o.map == scrub::Map::Log1p)
        v = std::max(v, 0.0);
    const float out = v == 0.0 ? 0.0f : float(v);
    return std::isfinite(out) ? out : current;
}
namespace {

// Readout text right-aligned in `r`. Hovered, a quiet pill in the track colour sits behind it and the text goes to
// full white: a discoverable "drag to scrub, double-click to type" cue that changes no row height or spacing.
void PaintReadout(const ImRect& r, const char* text, const ImVec4& col, bool hovered) {
    const float s = S();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float x = r.Max.x - kit::TextWidth(text) * s;
    if (hovered) {
        // The pill may overhang the column by its padding; the drawer has margin to spare.
        const ImVec2 a(x - 5.0f * s, r.Min.y - 1.0f * s), b(r.Max.x + 5.0f * s, r.Max.y + 1.0f * s);
        dl->PushClipRect(a, b, false);
        dl->AddRectFilled(a, b, C(theme::button_default), 4.0f * s);
        dl->PopClipRect();
    }
    kit::PaintText(dl, kit::Role::Body, text, ImVec2(x, r.Min.y), 18.0f,
                   C(hovered ? theme::text_primary : col));
}

// Slider look of kit::Slider (Figma: 4 px track radius 2, accent fill up to a 12 px white thumb on whole px).
// Disabled (o.disabled, or inside a dimmed Greyed scope) the track is one layer at `o.disabledAlpha`
// (kit.css .dk-slider.is-disabled .dk-slider__track { opacity: .5 }; look.js lines .4): each part is blended
// against the card once and drawn opaque at the alpha outside the dim, so the thumb is one solid colour
// (#6F7071 at .4) and never shows the fill through it.
void DrawSlider(const ImRect& r, float t, const SliderOpts& o) {
    const float s = S();
    const float thumbX = r.Min.x + std::round(t * (r.GetWidth() / s - 12.0f)) * s;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiContext& gc = *GImGui;
    float dim = 1.0f, base = gc.Style.Alpha;
    if (o.disabled) {
        dim = o.disabledAlpha;
    } else if ((gc.CurrentItemFlags & ImGuiItemFlags_Disabled) &&
               gc.Style.Alpha < gc.DisabledAlphaBackup * 0.999f) {
        dim = o.disabledAlpha;
        base = gc.DisabledAlphaBackup;
    }
    dim = ImClamp(dim, 0.0f, 1.0f);
    const float saved = gc.Style.Alpha;
    gc.Style.Alpha = base;
    auto col = [&](const ImVec4& c) {
        return C(dim < 1.0f ? theme::Mix(theme::bg_surface, c, dim) : c);
    };
    const ImVec2 a(r.Min.x, r.Min.y + 4.0f * s), b(r.Max.x, r.Min.y + 8.0f * s);
    dl->AddRectFilled(a, b, col(theme::button_default), 2.0f * s);
    if (!o.hideFill && thumbX + 6.0f * s > a.x)
        dl->AddRectFilled(a, ImVec2(thumbX + 6.0f * s, b.y), col(theme::accent_default), 2.0f * s,
                          ImDrawFlags_RoundCornersLeft);
    dl->AddCircleFilled(ImVec2(thumbX + 6.0f * s, r.Min.y + 6.0f * s), 6.0f * s,
                        col(theme::text_primary), 32);
    gc.Style.Alpha = saved;
}

void SavePreType(ImGuiID id, float v) {
    ImGui::GetStateStorage()->SetFloat(id ^ 0x51e0u, v);
}
float LoadPreType(ImGuiID id, float fallback) {
    return ImGui::GetStateStorage()->GetFloat(id ^ 0x51e0u, fallback);
}
void SavePreType(ImGuiID id, double v) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    ImGuiStorage* st = ImGui::GetStateStorage();
    st->SetInt(id ^ 0x51e0u, int(bits & 0xFFFFFFFFu));
    st->SetInt(id ^ 0x51e1u, int(bits >> 32));
}
double LoadPreType(ImGuiID id, double fallback) {
    std::uint64_t fb = 0;
    std::memcpy(&fb, &fallback, sizeof(fb));
    ImGuiStorage* st = ImGui::GetStateStorage();
    const std::uint64_t lo = std::uint32_t(st->GetInt(id ^ 0x51e0u, int(fb & 0xFFFFFFFFu)));
    const std::uint64_t hi = std::uint32_t(st->GetInt(id ^ 0x51e1u, int(fb >> 32)));
    const std::uint64_t bits = lo | (hi << 32);
    double out = fallback;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

template <typename T>
void FinishTypeIn(ImGuiID id, T* v, T before, Edit& e) {
    if (!std::isfinite(*v))
        *v = before;
    e.active = e.typing = true;
    e.changed = *v != before;
    if (ImGui::IsItemDeactivated()) {
        e.active = e.typing = false;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            *v = LoadPreType(id, before);
            e.changed = false;
            e.released = false;
        } else {
            e.released = true;
        }
    }
}

// One slider at `r` (12 tall); the number entry opens over `typeBox` when its `readout` is double-clicked.
//   drag           the thumb follows the pointer
//   Ctrl / Shift   0.1x / 2.5x relative to the press; Alt snaps to clean steps
//   any modifier change mid-drag re-anchors at the current value and pointer: no jump
//   right-click    resets (track or readout)
Edit SliderAt(const ImRect& r, const ImRect& typeBox, ImGuiID id, const char* label, float* v,
              float vmin, float vmax, const char* fmt, const SliderOpts& o,
              const ReadoutHit* readout = nullptr) {
    ImGuiContext& g = *GImGui;
    Edit e;
    const bool track_visible = ImGui::ItemAdd(r, id);
    const bool readout_active = readout && readout->id != 0 && g.ActiveId == readout->id;
    bool typing = ImGui::TempInputIsActive(id);
    if (!track_visible && !typing && !readout_active &&
        !(readout && (readout->type || readout->right)))
        return e;
    bool open = false;
    if (!typing) {
        const PressResult p = track_visible ? Press(r, id, o.disabled, false) : PressResult{};
        if (p.type || (readout && readout->type)) {
            typing = open = true;
            if (readout && g.ActiveId == readout->id)
                ImGui::ClearActiveID();
        } else if ((p.right || (readout && readout->right)) && o.hasReset) {
            *v = o.reset;
            e.changed = e.released = true;
        }
    }
    if (typing) {
        const float before = *v;
        if (open)
            SavePreType(id, before);
        float entryMin = o.hasHardLimits ? o.hardMin : vmin;
        float entryMax = o.hasHardLimits ? o.hardMax : vmax;
        TypeIn(typeBox, id, label, ImGuiDataType_Float, v, o.typeFmt ? o.typeFmt : fmt,
               o.unclamped_entry ? nullptr : &entryMin, o.unclamped_entry ? nullptr : &entryMax, 8.0f,
               open);
        FinishTypeIn(id, v, before, e);
        return e;
    }
    if (readout && readout->id != 0 && g.ActiveId == readout->id) {
        // Readout scrub: horizontal travel past half the drag threshold moves the value; a release without travel
        // is a plain click and changes nothing.
        const ImGuiID rid = readout->id;
        ImGuiStorage* st = ImGui::GetStateStorage();
        const scrub::Mods mods = HeldMods(rid);
        scrub::FieldScrub sc;
        bool moved = false;
        if (g.ActiveIdIsJustActivated) {
            sc = scrub::FieldBegin(ReadoutToU(*v, vmin, vmax, o.map), mods);
        } else {
            sc.start = st->GetFloat(rid ^ 0x5d01u, float(ReadoutToU(*v, vmin, vmax, o.map)));
            sc.accum = st->GetFloat(rid ^ 0x5d02u, 0.0f);
            sc.mods = unsigned(st->GetInt(rid ^ 0x5d03u, int(mods.bits())));
            moved = st->GetBool(rid ^ 0x5d05u, false);
        }
        if (g.IO.MouseDown[ImGuiMouseButton_Left] && !o.disabled) {
            if (ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left,
                                                g.IO.MouseDragThreshold * 0.5f) &&
                g.IO.MouseDelta.x != 0.0f) {
                const float nv =
                    ReadoutScrubStep(sc, *v, g.IO.MouseDelta.x, S(), vmin, vmax, fmt, o, mods);
                if (nv != *v) {
                    *v = nv;
                    e.changed = true;
                    moved = true;
                }
            }
            e.active = true;
        } else {
            ImGui::ClearActiveID();
            e.released = moved;
            moved = false;
        }
        st->SetFloat(rid ^ 0x5d01u, float(sc.start));
        st->SetFloat(rid ^ 0x5d02u, float(sc.accum));
        st->SetInt(rid ^ 0x5d03u, int(sc.mods));
        st->SetBool(rid ^ 0x5d05u, moved);
    }
    if (track_visible && g.ActiveId == id) {
        const float s = S();
        const float x = g.IO.MousePos.x - r.Min.x - 6.0f * s;
        const float w = std::max(1.0f, r.GetWidth() - 12.0f * s);
        const float current = scrub::ToT(*v, vmin, vmax, o.map);
        const scrub::Mods mods = HeldMods(id);
        ImGuiStorage* st = ImGui::GetStateStorage();
        scrub::SliderScrub sc;
        if (g.ActiveIdIsJustActivated) {
            sc = scrub::SliderBegin(x, w, current, mods);
        } else {
            sc.anchorX = st->GetFloat(id ^ 0x5c01u, x);
            sc.anchorT = st->GetFloat(id ^ 0x5c02u, current);
            sc.mods = unsigned(st->GetInt(id ^ 0x5c03u, int(mods.bits())));
        }
        if (g.IO.MouseDown[ImGuiMouseButton_Left] && !o.disabled) {
            const float t = scrub::SliderUpdate(sc, x, w, current, mods);
            const float nv = scrub::SliderValue(t, vmin, vmax, o.map, mods, o.snapStep, fmt);
            if (nv != *v) {
                *v = nv;
                e.changed = true;
            }
            e.active = true;
        } else {
            ImGui::ClearActiveID();
            e.released = true;
        }
        st->SetFloat(id ^ 0x5c01u, sc.anchorX);
        st->SetFloat(id ^ 0x5c02u, sc.anchorT);
        st->SetInt(id ^ 0x5c03u, int(sc.mods));
    }
    if (track_visible)
        DrawSlider(r, scrub::ToT(*v, vmin, vmax, o.map), o);
    return e;
}

// Drag scrub shared by DragField and DragCell. Each screen px past half the drag threshold moves the value by
// `speed` (Ctrl 0.1x, Shift 10x, Alt snaps; a modifier change re-anchors), then `apply` rounds / clamps it.
// Returns true when the press was released as a click (under 3 px of travel); typing opens only on a double-click.
template <typename Apply>
bool Scrub(ImGuiID id, double* value, double speed, double snapStep, bool disabled, Edit& e,
           Apply apply) {
    ImGuiContext& g = *GImGui;
    if (g.ActiveId != id)
        return false;
    ImGuiStorage* st = ImGui::GetStateStorage();
    const scrub::Mods mods = HeldMods(id);
    scrub::FieldScrub sc;
    double pressValue;
    bool moved = false;
    if (g.ActiveIdIsJustActivated) {
        sc = scrub::FieldBegin(*value, mods);
        pressValue = *value;
    } else {
        sc.start = st->GetFloat(id ^ 0x51a1u, float(*value));
        sc.accum = st->GetFloat(id ^ 0x51a2u, 0.0f);
        sc.mods = unsigned(st->GetInt(id ^ 0x51a3u, int(mods.bits())));
        pressValue = st->GetFloat(id ^ 0x51a4u, float(*value));
        moved = st->GetBool(id ^ 0x51a5u, false);
    }
    bool click = false;
    if (g.IO.MouseDown[ImGuiMouseButton_Left] && !disabled) {
        if (ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left,
                                            g.IO.MouseDragThreshold * 0.5f)) {
            const double nv =
                apply(scrub::FieldUpdate(sc, *value, g.IO.MouseDelta.x, speed, mods, snapStep));
            if (nv != *value) {
                *value = nv;
                e.changed = true;
                moved = true;
            }
        }
        e.active = true;
    } else {
        ImGui::ClearActiveID();
        click = !disabled && !moved &&
                scrub::IsClick(g.IO.MouseDragMaxDistanceSqr[ImGuiMouseButton_Left]) &&
                float(*value) == float(pressValue);
        e.released = moved;
        moved = false;
    }
    st->SetFloat(id ^ 0x51a1u, float(sc.start));
    st->SetFloat(id ^ 0x51a2u, float(sc.accum));
    st->SetInt(id ^ 0x51a3u, int(sc.mods));
    st->SetFloat(id ^ 0x51a4u, float(pressValue));
    st->SetBool(id ^ 0x51a5u, moved);
    return click;
}

} // namespace
Greyed::Greyed(bool dim) : Greyed(dim, dim) {}

Greyed::Greyed(bool disabled, bool dim_visual) : on(disabled) {
    if (!on)
        return;
    ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, dim_visual ? 0.45f : 1.0f);
    ImGui::BeginDisabled();
}

Greyed::~Greyed() {
    if (!on)
        return;
    ImGui::EndDisabled();
    ImGui::PopStyleVar();
}

Inert::Inert(bool disabled) : on(disabled) {
    if (!on)
        return;
    ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.0f);
    ImGui::BeginDisabled();
}

Inert::~Inert() {
    if (!on)
        return;
    ImGui::EndDisabled();
    ImGui::PopStyleVar();
}

bool LastTypeIn(TypeInRects* out) {
    if (LastTypeInRects().font_px <= 0.0f)
        return false;
    if (out)
        *out = LastTypeInRects();
    return true;
}

bool FindReadout(const char* label, ReadoutRects* out) {
    const auto found = Readouts().find(ImHashStr(label));
    if (found == Readouts().end())
        return false;
    if (out)
        *out = found->second;
    return true;
}

// ---- widgets ----------------------------------------------------------------------------------------------------
Edit Slider(const char* id, float* v, float vmin, float vmax, float w, const SliderOpts& o) {
    const ImRect r = kit::Place(w, 12.0f);
    const float s = S();
    const ImRect box(ImVec2(r.Min.x, r.Min.y - 5.0f * s), ImVec2(r.Max.x, r.Max.y + 5.0f * s));
    return SliderAt(r, box, ImGui::GetID(id), id, v, vmin, vmax, "%.2f", o);
}

Edit SliderValue(const char* id, float* v, float vmin, float vmax, float w, const char* fmt,
                 float valueW, const ImVec4& valueColor, const SliderOpts& o) {
    ImGui::PushID(id);
    const ImGuiID sid = ImGui::GetID("##slider");
    const ImRect r = kit::Place(w, 12.0f);
    const ImRect value = kit::Place(valueW, 18.0f);
    const ReadoutHit hit = ReadoutItem(value, ImGui::GetID("##value"), o.disabled);
    const float s = S();
    const float cy = (r.Min.y + r.Max.y) * 0.5f;
    const ImRect box(ImVec2(r.Min.x, cy - 12.0f * s), ImVec2(value.Max.x, cy + 12.0f * s));
    Readouts()[ImHashStr(id)] = ReadoutRects{value, r};
    const Edit e = SliderAt(r, box, sid, "##slider", v, vmin, vmax, fmt, o, &hit);
    if (!e.typing) {
        char text[32];
        FormatValue(text, fmt, *v);
        PaintReadout(value, text, o.disabled ? theme::text_dim : valueColor, hit.hovered);
    }
    ImGui::PopID();
    return e;
}

Edit SliderRow(const char* label, float* v, float vmin, float vmax, const char* fmt,
               const SliderOpts& o) {
    ImGui::PushID(label);
    const ImGuiID id = ImGui::GetID("##slider");
    const bool typing = ImGui::TempInputIsActive(id);
    const float s = S();
    ReadoutHit hit;
    ImRect value;
    kit::BeginRow(18.0f, 8.0f);
    kit::Text(label, o.disabled ? theme::text_dim : theme::text_muted);
    if (fmt) {
        char text[32];
        FormatValue(text, fmt, *v);
        const float vw = std::ceil(kit::TextWidth(text));
        kit::Spring(vw);
        value = kit::Place(vw, 18.0f);
        hit = ReadoutItem(value, ImGui::GetID("##value"), o.disabled);
        if (!typing)
            PaintReadout(value, text, o.disabled ? theme::text_dim : theme::text_primary,
                         hit.hovered);
    }
    kit::EndRow();
    kit::VGap(15.0f); // Kara .dk-slider--stacked: gap 15 between the head and the track
    const ImRect r = kit::Place(0.0f, 12.0f);
    // The entry opens over the value it edits: a right-aligned field on the label row.
    ImRect box(ImVec2(r.Min.x, r.Min.y - 5.0f * s), ImVec2(r.Max.x, r.Max.y + 5.0f * s));
    if (fmt) {
        const float cy = (value.Min.y + value.Max.y) * 0.5f;
        const float bw = std::max(96.0f * s, value.GetWidth() + 26.0f * s);
        box = ImRect(ImVec2(value.Max.x - bw, cy - 12.0f * s), ImVec2(value.Max.x, cy + 12.0f * s));
        Readouts()[ImHashStr(label)] = ReadoutRects{value, r};
    }
    const Edit e = SliderAt(r, box, id, "##slider", v, vmin, vmax, fmt ? fmt : "%.0f", o,
                            fmt ? &hit : nullptr);
    ImGui::PopID();
    return e;
}

Edit SliderLine(const char* label, float* v, float vmin, float vmax, const char* fmt, float labelW,
                float indent, const SliderOpts& o) {
    kit::BeginRow(18.0f, 10.0f);
    if (indent > 0.0f)
        kit::HGap(indent);
    kit::Text(label, o.disabled ? theme::text_dim : theme::text_muted, kit::Role::Body, 18.0f,
              labelW);
    ImGui::PushID(label);
    const ImGuiID id = ImGui::GetID("##slider");
    const float sliderW = std::max(72.0f, kit::Avail() - 64.0f);
    const ImRect r = kit::Place(sliderW, 12.0f);
    const ImRect value = kit::Place(54.0f, 18.0f);
    const ReadoutHit hit = ReadoutItem(value, ImGui::GetID("##value"), o.disabled);
    const float s = S();
    // The entry spans the track and the value: room for long numbers, centred on the row.
    const float cy = (r.Min.y + r.Max.y) * 0.5f;
    const ImRect box(ImVec2(r.Min.x, cy - 12.0f * s), ImVec2(value.Max.x, cy + 12.0f * s));
    Readouts()[ImHashStr(label)] = ReadoutRects{value, r};
    const Edit e = SliderAt(r, box, id, "##slider", v, vmin, vmax, fmt, o, &hit);
    if (!e.typing) {
        char text[32];
        FormatValue(text, fmt, *v);
        PaintReadout(value, text, o.disabled ? theme::text_dim : theme::text_primary, hit.hovered);
    }
    ImGui::PopID();
    kit::EndRow();
    return e;
}

Edit DragField(const char* idStr, double* v, double speed, double reset, float w, bool disabled,
               double snapStep, bool centered, const char* unit, float h) {
    Edit e;
    // Kara .dk-num is 34 tall; in a row it takes the row's height up to 34. Placed by At() (the fixed
    // bar / anim / curve layouts) it keeps the old 30 unless `h` asks for another height.
    const float rowH = kit::RowHeight();
    const float fh = h > 0.0f ? h : rowH > 0.0f ? std::min(34.0f, rowH) : 30.0f;
    const ImRect r = kit::Place(w, fh);
    const ImGuiID id = ImGui::GetID(idStr);
    if (!ImGui::ItemAdd(r, id))
        return e;
    bool typing = ImGui::TempInputIsActive(id);
    bool open = false;
    if (!typing) {
        const PressResult p = Press(r, id, disabled, true);
        if (p.type) {
            typing = open = true;
        } else if (p.right) {
            *v = reset;
            e.changed = e.released = true;
        }
    }
    if (!typing) {
        Scrub(id, v, speed, snapStep, disabled, e,
              [](double nv) { return std::round(nv * 100.0) / 100.0; });
        if (!disabled && (GImGui->HoveredId == id || GImGui->ActiveId == id))
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
    if (typing) {
        const double before = *v;
        if (open)
            SavePreType(id, before);
        TypeIn(r, id, idStr, ImGuiDataType_Double, v, "%.2f", nullptr, nullptr,
               centered ? 5.0f : 13.0f, open);
        FinishTypeIn(id, v, before, e);
        return e;
    }
    // Kara kit.css .dk-num: #0E0E0E + 1 px #29292D, padding 0 12, 500 12 / 18 #A6A6A6, the whole
    // field at 50 % when disabled. `centered`: the replay bar's number box (Blend, FOV), the value
    // white and centred. `unit` follows the value ("90.00" + "\xC2\xB0").
    AlphaScope dim(disabled);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float s = S();
    dl->AddRectFilled(r.Min, r.Max, C(theme::bg_field), 4.0f * s);
    const float bt = std::max(1.0f, std::round(s));
    dl->AddRect(ImVec2(r.Min.x + bt * 0.5f, r.Min.y + bt * 0.5f),
                ImVec2(r.Max.x - bt * 0.5f, r.Max.y - bt * 0.5f), C(theme::border_default),
                std::max(0.0f, 4.0f * s - bt * 0.5f), 0, bt);
    char text[48];
    snprintf(text, sizeof(text), "%.2f%s", *v, unit ? unit : "");
    const float tw = kit::TextWidth(text, kit::Role::BodyMedium) * s;
    const float room = r.GetWidth() - 26.0f * s;
    const float tx = centered ? std::round(r.Min.x + (r.GetWidth() - std::min(tw, room)) * 0.5f)
                              : r.Min.x + 13.0f * s;
    kit::PaintFit(dl, kit::Role::BodyMedium, text,
                  ImVec2(tx, r.Min.y + (r.GetHeight() - 18.0f * s) * 0.5f), 18.0f,
                  C(centered ? theme::text_primary : theme::text_muted), room);
    return e;
}

Edit DragCell(const char* idStr, const ImRect& r, float* v, float speed, float vmin, float vmax,
              const char* fmt, bool disabled, float snapStep) {
    ImGuiContext& g = *GImGui;
    Edit e;
    const ImGuiID id = ImGui::GetID(idStr);
    if (!ImGui::ItemAdd(r, id))
        return e;
    bool typing = ImGui::TempInputIsActive(id);
    bool open = false;
    if (!typing && Press(r, id, disabled, true).type)
        typing = open = true;
    e.hovered = !disabled && g.HoveredId == id;
    if (!typing) {
        double value = *v;
        Scrub(id, &value, speed, snapStep, disabled, e, [&](double nv) {
            return double(std::clamp(float(RoundToFormat(nv, fmt)), vmin, vmax));
        });
        *v = float(value);
        if (!disabled && (g.HoveredId == id || g.ActiveId == id))
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
    if (typing) {
        const float before = *v;
        if (open)
            SavePreType(id, before);
        TypeIn(r, id, idStr, ImGuiDataType_Float, v, fmt, &vmin, &vmax, 4.0f, open);
        FinishTypeIn(id, v, before, e);
        return e;
    }
    return e;
}

int Combo(const char* idStr, int current, const char* const* items, int count,
          const char* closedText, float w, bool disabled, const char* emptyText) {
    const float openRowH = kit::RowHeight();
    const float bh = openRowH > 0.0f ? std::min(34.0f, openRowH) : 34.0f;
    const ImRect r = kit::Place(w, bh);
    const ImGuiID id = ImGui::GetID(idStr);
    if (!ImGui::ItemAdd(r, id))
        return -1;
    char popupId[64];
    snprintf(popupId, sizeof(popupId), "##dwc%08x", id);
    bool hov = false, held = false;
    if (!disabled && SafeButtonBehavior(r, id, &hov, &held) && !ImGui::IsPopupOpen(popupId))
        ImGui::OpenPopup(popupId);
    if (disabled)
        ImGui::ItemHoverable(r, id, GImGui->LastItemData.ItemFlags);
    const float s = S();
    {
        // The kit::Dropdown look (Kara .dk-dd): 1 px rim + padding 12, 500 12 / 18 white value ending
        // in "..." 10 px before the 8 x 4 #A6A6A6 chevron (W-21 .. W-13); the whole field at 50 %
        // when disabled, the value #A6A6A6. In a 32 row .dk-dd--32: #17171A, no rim, value #A6A6A6.
        AlphaScope dim(disabled);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const bool small = std::abs(bh - 32.0f) < 0.01f;
        dl->AddRectFilled(r.Min, r.Max, C(small ? theme::bg_field_soft : theme::bg_field), 4.0f * s);
        const float bt = std::max(1.0f, std::round(s));
        if (!small)
            dl->AddRect(ImVec2(r.Min.x + bt * 0.5f, r.Min.y + bt * 0.5f),
                        ImVec2(r.Max.x - bt * 0.5f, r.Max.y - bt * 0.5f),
                        C(theme::border_default), std::max(0.0f, 4.0f * s - bt * 0.5f), 0, bt);
        kit::PaintFit(dl, kit::Role::BodyMedium, closedText ? closedText : "",
                      ImVec2(r.Min.x + 13.0f * s, r.Min.y + (r.GetHeight() - 18.0f * s) * 0.5f),
                      18.0f, C((disabled || small) ? theme::text_muted : theme::text_primary),
                      r.GetWidth() - 44.0f * s);
        Stroke(dl, ImVec2(r.Max.x - 21.0f * s,
                          r.Min.y + std::round((r.GetHeight() / s - 4.0f) * 0.5f) * s),
               {ImVec2(0, 0), ImVec2(4, 4), ImVec2(8, 0)}, 1.4f, C(theme::text_muted));
    }
    // Open list: kit::DropdownListLook() (Kara's list look when group D sets it).
    int picked = -1;
    const kit::ListLook& L = kit::DropdownListLook();
    const bool empty = count <= 0;
    const int rows = empty ? 1 : count;
    const float pad = L.pad * s, rowH = L.rowH * s, pitch = rowH + L.rowGap * s;
    // Kara kit.js dropdown: at least kMenuMinWidth wide, under the field (above it without room).
    const float popW = std::max(r.GetWidth(), kit::kMenuMinWidth * s);
    const float innerH = rowH * rows + (rows > 1 ? L.rowGap * s * (rows - 1) : 0.0f);
    const float contentH = innerH + pad * 2.0f;
    const float displayH = ImGui::GetIO().DisplaySize.y;
    const float maxPopH =
        displayH > 40.0f * s ? std::min(320.0f * s, displayH - 24.0f * s) : 320.0f * s;
    const float popH = std::min(contentH, maxPopH);
    const bool scrollable = contentH > popH + 0.5f;
    const ImVec2 pos = kit::PlaceMenu(r, ImVec2(popW, popH), L.gap * s);
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(popW, popH));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    if (ImGui::BeginPopup(popupId, ImGuiWindowFlags_NoBackground |
                                       ImGuiWindowFlags_NoScrollWithMouse |
                                       ImGuiWindowFlags_NoScrollbar)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImRect box(p, ImVec2(p.x + popW, p.y + popH));
        const bool appearing = ImGui::IsWindowAppearing();
        kit::MenuPop pop(dl, box, r, appearing);
        if (L.shadow.w > 0.0f)
            kit::DropShadow(dl, box, L.radius, L.shadow, L.shadowBlur, L.shadowY);
        dl->AddRectFilled(box.Min, box.Max, C(L.bg), L.radius * s);
        if (L.border.w > 0.0f) {
            const float t = 1.0f * s;
            dl->AddRect(ImVec2(box.Min.x + t * 0.5f - 0.5f, box.Min.y + t * 0.5f - 0.5f),
                        ImVec2(box.Max.x - t * 0.5f + 0.5f, box.Max.y - t * 0.5f + 0.5f),
                        C(L.border), L.radius * s - t * 0.5f, 0, t);
        }
        const float textY = (L.rowH - 18.0f) * 0.5f * s;
        auto draw_rows = [&](ImDrawList* list, float originX, float originY, float rightX) {
            if (empty) {
                kit::PaintText(list, L.role, emptyText ? emptyText : "",
                               ImVec2(originX + L.textX * s, originY + textY), 18.0f,
                               C(L.textEmpty));
                return;
            }
            for (int i = 0; i < count; ++i) {
                const ImRect ir(ImVec2(originX, originY + pitch * i),
                                ImVec2(rightX, originY + pitch * i + rowH));
                ImGui::PushID(i);
                const ImGuiID iid = ImGui::GetID("##item");
                ImGui::ItemAdd(ir, iid);
                bool ih = false, ihd = false;
                if (SafeButtonBehavior(ir, iid, &ih, &ihd)) {
                    picked = i;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
                const bool sel = i == current;
                if (ih || sel)
                    list->AddRectFilled(ir.Min, ir.Max, C(ih ? L.rowHover : L.rowSelected),
                                        L.rowRadius * s);
                kit::PaintFit(list, L.role, items[i], ImVec2(ir.Min.x + L.textX * s, ir.Min.y + textY),
                              18.0f, C(ih || sel ? L.textSelected : L.text),
                              ir.GetWidth() - 2.0f * L.textX * s);
            }
        };
        if (scrollable) {
            const float viewH = std::max(1.0f, popH - pad * 2.0f);
            ImGui::SetCursorScreenPos(ImVec2(box.Min.x, box.Min.y + pad));
            if (ImGui::BeginChild("##combo-scroll", ImVec2(popW, viewH), 0,
                                  ImGuiWindowFlags_NoBackground)) {
                if (ImGui::IsWindowAppearing() && current >= 0 && current < count) {
                    const float target = std::max(0.0f, pitch * current - (viewH - rowH) * 0.5f);
                    ImGui::SetScrollY(target);
                }
                const ImVec2 cp = ImGui::GetCursorScreenPos();
                const float sbW = ImGui::GetStyle().ScrollbarSize;
                kit::MenuPop rowsPop(ImGui::GetWindowDrawList(), box, r, appearing);
                draw_rows(ImGui::GetWindowDrawList(), cp.x + pad, cp.y, cp.x + popW - pad - sbW);
                ImGui::SetCursorScreenPos(cp);
                ImGui::Dummy(ImVec2(std::max(1.0f, popW - sbW), innerH));
            }
            ImGui::EndChild();
        } else {
            draw_rows(dl, box.Min.x + pad, box.Min.y + pad, box.Max.x - pad);
            ImGui::SetCursorScreenPos(p);
            ImGui::Dummy(ImVec2(popW, popH));
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    return picked;
}

void Placeholder(const char* text, bool disabled) {
    const ImRect r(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    if (r.GetWidth() <= 0.0f)
        return;
    const float s = S();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(r.Min, ImVec2(r.Max.x - 29.0f * s, r.Max.y), true);
    ImVec4 col = theme::text_muted;
    if (disabled)
        col.w *= 0.5f;
    kit::PaintText(dl, kit::Role::BodyMedium, text,
                   ImVec2(r.Min.x + 13.0f * s, r.Min.y + (r.GetHeight() - 18.0f * s) * 0.5f), 18.0f,
                   C(col));
    dl->PopClipRect();
}

void Truncated(const char* text, float w, const ImVec4& col, float lineHeight) {
    if (!text || w <= 0.0f)
        return;
    const ImRect r = kit::Place(w, lineHeight);
    ImGui::ItemAdd(r, 0);
    std::string shown = text;
    const bool cut = kit::TextWidth(text) > w;
    if (cut) {
        // ASCII: the rail fonts carry Latin-1 only, so U+2026 would draw as "?".
        static const char* const kEllipsis = "...";
        const float ew = kit::TextWidth(kEllipsis);
        size_t n = shown.size();
        while (n > 0 && kit::TextWidth(shown.substr(0, n).c_str()) + ew > w) {
            --n;
            while (n > 0 && (shown[n] & 0xC0) == 0x80)
                --n; // whole UTF-8 characters
        }
        while (n > 0 && shown[n - 1] == ' ')
            --n;
        shown = shown.substr(0, n) + kEllipsis;
    }
    kit::PaintText(ImGui::GetWindowDrawList(), kit::Role::Body, shown.c_str(), r.Min, lineHeight,
                   C(col));
    if (cut && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(r.Min, r.Max))
        kit::ShowTooltip(text);
}

void Wrapped(const char* text, const ImVec4& col, kit::Role role, float lineHeight) {
    const float s = S();
    const float width = kit::Avail();
    ImFont* f = fonts::Get(role);
    const char* end = text + strlen(text);
    struct Line {
        const char* b;
        const char* e;
    };
    std::vector<Line> lines;
    for (const char* p = text; p < end;) {
        const char* e =
            f->CalcWordWrapPositionA(fonts::PixelSize(role) * s / f->FontSize, p, end, width * s);
        if (e == p)
            e = p + 1;
        const char* le = e;
        while (le > p && (le[-1] == ' ' || le[-1] == '\n'))
            --le;
        lines.push_back({p, le});
        p = e;
        while (p < end && (*p == ' ' || *p == '\n'))
            ++p;
    }
    if (lines.empty())
        lines.push_back({text, text});
    const ImRect r = kit::Place(0.0f, lineHeight * lines.size());
    ImGui::ItemAdd(r, 0);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string line(lines[i].b, lines[i].e);
        kit::PaintText(dl, role, line.c_str(), ImVec2(r.Min.x, r.Min.y + lineHeight * i * s),
                       lineHeight, C(col));
    }
}

// ---- footer -----------------------------------------------------------------------------------------------------

} // namespace dolly::rail_fields
