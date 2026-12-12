#include "dolly_rail_kit.hpp"
#include "dolly_rail_icons.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace dolly::rail_kit {
namespace icons = dolly::rail_icons;
namespace {

struct Column {
    float x, w, y;
};
struct Row {
    float top, h, gap, x, end;
    bool active;
};
struct Cols {
    Column parent;
    float gap, leftW, top, bottomLeft;
};
struct TipEntry {
    std::string label, text;
};
struct ItemsOverride {
    std::string id, closedFormat, emptyText;
    std::vector<std::string> items;
    std::vector<const char*> ptrs;
};
} // namespace
struct ContextState {
    float scale = 1;
    ImVec2 origin, absPos, exact;
    std::vector<Column> cols;
    std::vector<Cols> colsStack;
    Row row{};
    bool abs = false;
    float maxY = 0;
    FooterSlotFn footer = nullptr;
    std::vector<TipEntry> tips;
    std::vector<ItemsOverride> overrides;
    ListLook list;
    TooltipLook tooltip;
    ImFont* fonts[6]{};
    float atlas_scale = 1;
    std::unordered_map<ImGuiID, HoverPress> hover_state;
};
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
// Frame scratch alias, only used under the overlay render lock and restored by Scope.
ContextState* active = nullptr;
#define g (*active)
float S() {
    return g.scale;
}

ImVec2 ToScreen(float x, float y) {
    return ImVec2(g.origin.x + std::round(x * g.scale), g.origin.y + std::round(y * g.scale));
}

ImDrawList* DL() {
    return ImGui::GetWindowDrawList();
}
ImU32 C(const ImVec4& c) {
    return theme::U32(c);
}

float WidthRange(const char* b, const char* e, Role r) {
    ImFont* f = fonts::Get(r);
    return f->CalcTextSizeA(fonts::PixelSize(r) * g.scale, FLT_MAX, 0.0f, b, e).x / g.scale;
}

void DrawRange(ImDrawList* dl, Role r, const char* b, const char* e, ImVec2 topLeft, float lh,
               ImU32 col) {
    ImFont* f = fonts::Get(r);
    float base = topLeft.y + fonts::BaselineOffset(r, lh) * g.scale;
    ImVec2 pos(std::floor(topLeft.x + 0.5f),
               std::round(base) -
                   std::round(f->Ascent * (fonts::PixelSize(r) * g.scale / f->FontSize)));
    dl->AddText(f, fonts::PixelSize(r) * g.scale, pos, col, b, e);
}

// Polyline in design px relative to `o` (screen px), stroked with round caps.
void Stroke(ImDrawList* dl, ImVec2 o, std::initializer_list<ImVec2> pts, float th, ImU32 col,
            bool caps = true) {
    const float s = g.scale;
    dl->PathClear();
    for (const ImVec2& p : pts)
        dl->PathLineTo(ImVec2(o.x + p.x * s, o.y + p.y * s));
    dl->PathStroke(col, 0, th * s);
    if (caps) {
        const ImVec2* first = pts.begin();
        const ImVec2* last = pts.end() - 1;
        dl->AddCircleFilled(ImVec2(o.x + first->x * s, o.y + first->y * s), th * s * 0.5f, col, 12);
        dl->AddCircleFilled(ImVec2(o.x + last->x * s, o.y + last->y * s), th * s * 0.5f, col, 12);
        for (const ImVec2* p = first + 1; p < last; ++p) // round joins
            dl->AddCircleFilled(ImVec2(o.x + p->x * s, o.y + p->y * s), th * s * 0.5f, col, 12);
    }
}

// Inside stroke of a rounded rect (Figma strokeAlign INSIDE), 1 design px.
void InsideStroke(ImDrawList* dl, const ImRect& r, float radius, ImU32 col) {
    const float s = g.scale, t = 1.0f * s;
    dl->AddRect(ImVec2(r.Min.x + t * 0.5f - 0.5f, r.Min.y + t * 0.5f - 0.5f),
                ImVec2(r.Max.x - t * 0.5f + 0.5f, r.Max.y - t * 0.5f + 0.5f), col,
                radius * s - t * 0.5f, 0, t);
}

struct AlphaScope {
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

// ---- hooks registered by scene files ----------------------------------------------------------

std::vector<TipEntry>& Tips() {
    return g.tips;
}

// Tooltip registered for the label [b, e), or null.
const char* TipFor(const char* b, const char* e) {
    if (Tips().empty() || !b)
        return nullptr;
    const size_t n = (size_t)(e - b);
    for (const TipEntry& t : Tips())
        if (t.label.size() == n && !memcmp(t.label.data(), b, n))
            return t.text.c_str();
    return nullptr;
}
const char* TipFor(const char* label) {
    return label ? TipFor(label, ImGui::FindRenderedTextEnd(label)) : nullptr;
}

bool HoverRect(const ImRect& r) {
    return ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(r.Min, r.Max);
}

std::vector<ItemsOverride>& ItemOverrides() {
    return g.overrides;
}

const ItemsOverride* FindItems(const char* id) {
    for (const ItemsOverride& o : ItemOverrides())
        if (o.id == id)
            return &o;
    return nullptr;
}

// Width a widget of requested width `w` gets at the current layout position (Place's rules, no side effects).
float ResolveWidth(float w) {
    const Column& c = g.cols.back();
    if (g.abs)
        return w <= 0.0f ? c.w + w - g.absPos.x : w;
    if (g.row.active) {
        float avail = g.row.end - g.row.x;
        return w == 0.0f ? avail : (w < 0.0f ? avail + w : w);
    }
    return w == 0.0f ? c.w : (w < 0.0f ? c.w + w : w);
}

} // namespace

// ---- scale & regions ------------------------------------------------------------------------
Context::Context() : state(std::make_unique<ContextState>()) {}
Context::~Context() = default;
Scope::Scope(Context& context) : previous_(active) {
    active = context.state.get();
}
Scope::~Scope() {
    active = previous_;
}
void SetFonts(ImFont* body, ImFont* medium, ImFont* small, ImFont* chip, ImFont* title,
              float atlas_scale, ImFont* label) {
    g.atlas_scale = atlas_scale;
    g.fonts[0] = body;
    g.fonts[1] = medium;
    g.fonts[2] = small;
    g.fonts[3] = chip;
    g.fonts[4] = title;
    g.fonts[5] = label ? label : medium;
}
ImFont* ActiveFont(unsigned role) {
    return role < 6 && g.fonts[role] ? g.fonts[role] : ImGui::GetFont();
}
float AtlasScale() {
    return g.atlas_scale;
}
void SetScale(float s) {
    g.scale = s;
}
float Scale() {
    return g.scale;
}
float ExactWindowFontScale(const ImFont* font, float px) {
    const ImGuiWindow* window = ImGui::GetCurrentWindowRead();
    const float parents =
        window && window->FontWindowScaleParents > 0.0f ? window->FontWindowScaleParents : 1.0f;
    const float base = font->FontSize * font->Scale * ImGui::GetIO().FontGlobalScale;
    return base > 0.0f ? px / (base * parents) : 1.0f;
}

void BeginRegion(ImVec2 o, float w) {
    g.origin = ImVec2(std::round(o.x), std::round(o.y));
    g.cols.assign(1, Column{0.0f, w, 0.0f});
    g.colsStack.clear();
    g.row = Row{};
    g.abs = false;
    g.maxY = 0.0f;
}

float EndRegion() {
    float h = g.maxY;
    if (!g.cols.empty() && g.cols[0].y > h)
        h = g.cols[0].y;
    return h;
}

// ---- layout ---------------------------------------------------------------------------------
void VGap(float h) {
    if (!g.cols.empty() && !g.row.active)
        g.cols.back().y += h;
}

void BeginRow(float height, float gap) {
    Column& c = g.cols.back();
    g.row = Row{c.y, height, gap, c.x, c.x + c.w, true};
}

void EndRow() {
    if (!g.row.active)
        return;
    Column& c = g.cols.back();
    c.y = g.row.top + g.row.h;
    if (c.y > g.maxY)
        g.maxY = c.y;
    g.row.active = false;
}

void HGap(float w) {
    if (g.row.active)
        g.row.x += w;
}
void Spring(float trailing) {
    if (g.row.active)
        g.row.x = g.row.end - trailing;
}

void BeginColumns(float gap, float leftW) {
    Column parent = g.cols.back();
    float lw = leftW > 0.0f ? leftW : (parent.w - gap) * 0.5f;
    g.colsStack.push_back(Cols{parent, gap, lw, parent.y, parent.y});
    g.cols.push_back(Column{parent.x, lw, parent.y});
}

void NextColumn() {
    if (g.colsStack.empty())
        return;
    Cols& cs = g.colsStack.back();
    cs.bottomLeft = g.cols.back().y;
    g.cols.back() =
        Column{cs.parent.x + cs.leftW + cs.gap, cs.parent.w - cs.leftW - cs.gap, cs.top};
}

void EndColumns() {
    if (g.colsStack.empty())
        return;
    Cols cs = g.colsStack.back();
    g.colsStack.pop_back();
    float bottom = g.cols.back().y > cs.bottomLeft ? g.cols.back().y : cs.bottomLeft;
    g.cols.pop_back();
    g.cols.back().y = bottom;
}

float Avail() {
    return g.row.active ? g.row.end - g.row.x : g.cols.back().w;
}

void At(float x, float y) {
    g.abs = true;
    g.absPos = ImVec2(x, y);
}

float CursorY() {
    return g.cols.empty() ? 0.0f : g.cols.back().y;
}

ImRect Place(float w, float h) {
    Column& c = g.cols.back();
    float x, y;
    if (g.abs) {
        if (w <= 0.0f)
            w = c.w + w - g.absPos.x;
        x = g.absPos.x;
        y = g.absPos.y;
        g.abs = false;
    } else if (g.row.active) {
        float avail = g.row.end - g.row.x;
        if (w == 0.0f)
            w = avail;
        else if (w < 0.0f)
            w = avail + w;
        x = g.row.x;
        y = g.row.top + (g.row.h - h) * 0.5f;
        g.row.x += w + g.row.gap;
    } else {
        if (w == 0.0f)
            w = c.w;
        else if (w < 0.0f)
            w = c.w + w;
        x = c.x;
        y = c.y;
        c.y += h;
    }
    if (y + h > g.maxY)
        g.maxY = y + h;
    g.exact = ImVec2(g.origin.x + x * g.scale, g.origin.y + y * g.scale);
    ImRect r(ToScreen(x, y), ToScreen(x + w, y + h));
    ImGui::SetCursorScreenPos(r.Min);
    ImGui::ItemSize(r.GetSize());
    return r;
}

// ---- text -----------------------------------------------------------------------------------
float TextWidth(const char* text, Role r) {
    return WidthRange(text, ImGui::FindRenderedTextEnd(text), r);
}

void PaintText(ImDrawList* dl, Role r, const char* text, ImVec2 topLeft, float lh, ImU32 col) {
    DrawRange(dl, r, text, ImGui::FindRenderedTextEnd(text), topLeft, lh, col);
}

void Text(const char* text, const ImVec4& col, Role r, float lh, float w, Align a) {
    const char* end = ImGui::FindRenderedTextEnd(text);
    float tw = WidthRange(text, end, r);
    if (w == HUG)
        w = std::ceil(tw);
    ImRect rr = Place(w, lh);
    ImGui::ItemAdd(rr, 0);
    float x = rr.Min.x;
    if (a == Align::Center)
        x = rr.Min.x + (rr.GetWidth() - tw * S()) * 0.5f;
    else if (a == Align::Right)
        x = rr.Max.x - tw * S();
    DrawRange(DL(), r, text, end, ImVec2(x, rr.Min.y), lh, C(col));
    if (const char* tip = TipFor(text, end))
        if (HoverRect(rr))
            ShowTooltip(tip);
}

// ---- composites -----------------------------------------------------------------------------
void SectionTitle(const char* title, const char* info, const char* detail) {
    BeginRow(18.0f, 6.0f);
    Text(title, theme::text_primary, Role::Title, 18.0f);
    if (info)
        InfoIcon(info);
    if (detail) {
        float dw = std::ceil(TextWidth(detail));
        Spring(dw);
        Text(detail, theme::text_dim, Role::Body, 18.0f, dw);
    }
    EndRow();
}

void Divider() {
    ImRect r = Place(0.0f, 1.0f);
    DL()->AddRectFilled(r.Min, r.Max, C(theme::border_default));
}

void FooterRow(const char* status) {
    // Figma Rail / Footer row [design reference] (widths from the component so the row matches exactly).
    constexpr float kTrailing = 29.0f + 8.0f + 47.0f; // F7 chip, gap, Console
    BeginRow(30.0f, 8.0f);
    Button("Stop / restore", 104.0f);
    ShortcutChip("Backspace", 74.0f);
    if (g.footer)
        g.footer(status, Avail() - kTrailing - 8.0f);
    else if (status)
        Text(status, theme::text_dim, Role::Body, 18.0f, 94.0f);
    Spring(kTrailing);
    ShortcutChip("F7", 29.0f);
    Text("Console", theme::text_muted, Role::Body, 18.0f, 47.0f);
    // Layout button removed (Kara: "remove layout since you cant use it anymore").
    EndRow();
}

namespace {
// Pixel-snapped, parity-matched vector "(i)" glyph shared by InfoIcon (13 px),
// StaticInfoIcon (13 px) and PaintInfoButton (16 px). Using a filled rect for
// the stem (instead of AddLine, which offsets endpoints by +0.5 px) keeps the
// dot and stem strictly coaxial at every DPI.
void PaintInfoGlyph(ImDrawList* dl, ImVec2 origin, float boxDesign, bool filledButton,
                    float hover_t, ImU32 customCol = 0) {
    const float s = S();
    const float D = std::max(8.0f, std::round(boxDesign * s));
    const float ox = std::round(origin.x);
    const float oy = std::round(origin.y);
    const ImVec2 c(ox + D * 0.5f, oy + D * 0.5f);
    const float t = std::max(1.0f, std::round(1.0f * s));

    ImU32 ink = customCol;
    if (filledButton) {
        dl->AddCircleFilled(
            c, D * 0.5f, C(theme::Mix(theme::button_default, theme::button_hover, hover_t)), 32);
        // AddCircle subtracts 0.5 px from its radius internally, so add +0.5 px back.
        dl->AddCircle(c, (D - t) * 0.5f + 0.5f,
                      C(theme::Mix(theme::border_default, theme::text_muted, hover_t)), 32, t);
        if (ink == 0)
            ink = C(theme::Mix(theme::text_muted, theme::text_primary, hover_t));
    } else {
        // A17: no blue hover indicator on (i) info icon; ink fades text_dim -> text_primary.
        if (ink == 0)
            ink = C(theme::Mix(theme::text_dim, theme::text_primary, hover_t));
        dl->AddCircle(c, (D - t) * 0.5f + 0.5f, ink, 32, t);
    }

    int wInt = std::max(1, int(std::round((filledButton ? 1.4f : 1.1f) * s)));
    if ((wInt ^ int(D)) & 1)
        ++wInt;
    const float halfW = float(wInt) * 0.5f;
    const float stemTop = std::round(c.y - (filledButton ? 1.1f : 0.9f) * s);
    const float stemBot = std::round(c.y + (filledButton ? 3.8f : 2.9f) * s);
    dl->AddRectFilled(ImVec2(c.x - halfW, stemTop), ImVec2(c.x + halfW, stemBot), ink,
                      std::min(halfW, 0.5f * s));
    const float dotY = std::round(c.y - (filledButton ? 3.4f : 2.6f) * s);
    const float dotR = std::max(halfW + 0.15f * s, (filledButton ? 0.95f : 0.72f) * s);
    dl->AddCircleFilled(ImVec2(c.x, dotY), dotR, ink, 16);
}
} // namespace

void StaticInfoIcon(ImDrawList* dl, ImVec2 o, ImU32 col) {
    PaintInfoGlyph(dl, o, 13.0f, false, 0.0f, col);
}

HoverPress HoverT(ImGuiID id, bool hovered, bool held) {
    if (!active)
        return {hovered ? 1.0f : 0.0f, held ? 1.0f : 0.0f};
    const float dt = ImGui::GetIO().DeltaTime;
    auto& hp = g.hover_state[id];
    hp.hover = Fade(hp.hover, hovered ? 1.0f : 0.0f, dt);
    hp.press = held ? 1.0f : Fade(hp.press, 0.0f, dt);
    return hp;
}

void Notice(const char* text, const ImVec4& textCol, float w) {
    // Same geometry as the Campaths notice (drawer_campaths.cpp): one line = 32 tall, text at (31, 8).
    const float s = S(), width = ResolveWidth(w);
    ImFont* f = fonts::Get(Role::Body);
    const char* end = text + strlen(text);
    struct Line {
        const char* b;
        const char* e;
    };
    std::vector<Line> lines;
    for (const char* p = text; p < end;) {
        const char* e = f->CalcWordWrapPositionA(fonts::PixelSize(Role::Body) * S() / f->FontSize,
                                                 p, end, (width - 41.0f) * s);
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
    ImRect r = Place(width, 16.0f * lines.size() + 16.0f);
    ImGui::ItemAdd(r, 0);
    ImDrawList* dl = DL();
    dl->AddRectFilled(r.Min, r.Max, C(theme::bg_field), 4.0f * s);
    InsideStroke(dl, r, 4.0f, C(theme::border_default));
    StaticInfoIcon(dl, ImVec2(r.Min.x + 10.0f * s, r.Min.y + 9.5f * s), C(theme::text_muted));
    for (size_t i = 0; i < lines.size(); ++i)
        DrawRange(dl, Role::Body, lines[i].b, lines[i].e,
                  ImVec2(r.Min.x + 31.0f * s, r.Min.y + (8.0f + 16.0f * i) * s), 16.0f, C(textCol));
}

// ---- widgets --------------------------------------------------------------------------------
// A disabled widget still owns the mouse (like ImGui's disabled items): pressing it never drags the
// drawer behind it (drawers drag by their empty background).
static bool ClaimHover(const ImRect& r, ImGuiID id) {
    return ImGui::ItemHoverable(r, id, GImGui->CurrentItemFlags);
}

bool Button(const char* label, float w, Btn type, bool disabled, Align align) {
    const char* end = ImGui::FindRenderedTextEnd(label);
    float tw = WidthRange(label, end, Role::Body);
    if (w == HUG)
        w = std::ceil(type == Btn::Quiet ? tw : tw + 26.0f);
    ImRect r = Place(w, 30.0f);
    ImGuiID id = ImGui::GetID(label);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool hov = false, held = false, pressed = false;
    if (!disabled)
        pressed = SafeButtonBehavior(r, id, &hov, &held);
    else
        hov = ClaimHover(r, id); // the colours below test `disabled` first
    if (hov) {
        if (!disabled)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (const char* tip = TipFor(label, end))
            ShowTooltip(tip);
    }
    const HoverPress hp = HoverT(id, !disabled && hov, !disabled && held);
    ImVec4 fill(0, 0, 0, 0), text = theme::text_primary;
    switch (type) {
    case Btn::Secondary:
        fill = disabled ? theme::bg_field
                        : theme::Mix(theme::Mix(theme::button_default, theme::button_hover, hp.hover),
                                     theme::button_pressed, hp.press);
        text = disabled ? theme::text_dim : theme::text_primary;
        break;
    case Btn::Primary:
        fill = disabled ? theme::bg_field
                        : theme::Mix(theme::Mix(theme::accent_default, theme::accent_hover, hp.hover),
                                     theme::accent_pressed, hp.press);
        text = disabled ? theme::text_dim : theme::text_on_accent;
        break;
    case Btn::Quiet:
        text = disabled ? theme::text_dim
                        : theme::Mix(theme::text_muted, theme::text_primary,
                                     std::max(hp.hover, hp.press));
        break;
    case Btn::Field:
        fill = theme::bg_field;
        text = theme::text_primary;
        break;
    }
    ImDrawList* dl = DL();
    if (fill.w > 0.0f)
        dl->AddRectFilled(r.Min, r.Max, C(fill), 4.0f * S());
    float x = r.Min.x + (r.GetWidth() - tw * S()) * 0.5f;
    if (align == Align::Left)
        x = r.Min.x + (type == Btn::Quiet ? 0.0f : 13.0f * S());
    else if (align == Align::Right)
        x = r.Max.x - 13.0f * S() - tw * S();
    DrawRange(dl, Role::Body, label, end, ImVec2(x, r.Min.y + 6.0f * S()), 18.0f, C(text));
    return pressed;
}

bool ChevronButton(const char* idStr, Dir dir, bool disabled, bool fieldFill) {
    ImRect r = Place(30.0f, 30.0f);
    ImGuiID id = ImGui::GetID(idStr);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool hov = false, held = false, pressed = false;
    if (!disabled)
        pressed = SafeButtonBehavior(r, id, &hov, &held);
    else
        ClaimHover(r, id);
    if (hov && !disabled)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const HoverPress hp = HoverT(id, !disabled && hov, !disabled && held);
    const ImVec4 rest_fill = fieldFill ? theme::bg_field : theme::button_default;
    ImVec4 fill = disabled ? theme::bg_field : theme::Mix(rest_fill, theme::button_hover, hp.hover);
    ImDrawList* dl = DL();
    dl->AddRectFilled(r.Min, r.Max, C(fill), 4.0f * S());
    ImU32 col = C(disabled ? theme::text_dim : theme::text_primary);
    // Figma: 7x4 chevron "M0 0 L3.5 4 L7 0" rotated -90 / +90, stroke 1, round caps.
    if (dir == Dir::Left)
        Stroke(dl, r.Min, {ImVec2(17, 11.5f), ImVec2(13, 15), ImVec2(17, 18.5f)}, 1.0f, col);
    else
        Stroke(dl, r.Min, {ImVec2(13, 11.5f), ImVec2(17, 15), ImVec2(13, 18.5f)}, 1.0f, col);
    return pressed;
}

bool ArrowButton(const char* idStr, Dir dir, bool quiet, bool disabled) {
    ImRect r = Place(30.0f, 30.0f);
    ImGuiID id = ImGui::GetID(idStr);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool hov = false, held = false, pressed = false;
    if (!disabled)
        pressed = SafeButtonBehavior(r, id, &hov, &held);
    else
        ClaimHover(r, id);
    if (hov && !disabled)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImDrawList* dl = DL();
    if (!quiet)
        dl->AddRectFilled(r.Min, r.Max, C(disabled ? theme::bg_field : theme::button_default),
                          4.0f * S());
    ImU32 col = C(disabled ? theme::text_dim : quiet ? theme::text_muted : theme::text_primary);
    if (dir == Dir::Left)
        Stroke(dl, ImVec2(r.Min.x + 13.3f * S(), r.Min.y + 12 * S()),
               {ImVec2(3, 0), ImVec2(0, 3), ImVec2(3, 6)}, 1.4f, col);
    else
        Stroke(dl, ImVec2(r.Min.x + 13.8f * S(), r.Min.y + 12 * S()),
               {ImVec2(0, 0), ImVec2(3, 3), ImVec2(0, 6)}, 1.4f, col);
    return pressed;
}

static void FieldChrome(ImDrawList* dl, const ImRect& r) {
    dl->AddRectFilled(r.Min, r.Max, C(theme::bg_field), 4.0f * S());
}

bool Dropdown(const char* idStr, int* current, const char* const* items, int count, float w,
              bool disabled) {
    ImRect r = Place(w, 30.0f);
    ImGuiID id = ImGui::GetID(idStr);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool hov = false, held = false;
    char popupId[64];
    snprintf(popupId, sizeof(popupId), "##dd%08x", id);
    if (!disabled && SafeButtonBehavior(r, id, &hov, &held) && !ImGui::IsPopupOpen(popupId))
        ImGui::OpenPopup(popupId); // like ImGui::BeginCombo: clicking the open dropdown closes it
    if (disabled)
        hov = ClaimHover(r, id);
    if (hov && !disabled)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (hov && !ImGui::IsPopupOpen(popupId))
        if (const char* tip = TipFor(idStr))
            ShowTooltip(tip);

    // Figma data from a scene file (OverrideItems) replaces the drawer's own list.
    const ItemsOverride* ov = FindItems(idStr);
    const char* const* listItems = items;
    int listCount = count;
    const char* emptyText = nullptr;
    if (ov && !ov->ptrs.empty()) {
        listItems = ov->ptrs.data();
        listCount = (int)ov->ptrs.size();
    } else if (ov && !ov->emptyText.empty()) {
        listCount = 0;
        emptyText = ov->emptyText.c_str();
    }
    {
        AlphaScope dim(disabled);
        ImDrawList* dl = DL();
        FieldChrome(dl, r);
        const char* value = "";
        if (current && *current >= 0) {
            if (listItems != items && listCount > 0)
                value = listItems[*current < listCount ? *current : listCount - 1];
            else if (*current < count)
                value = items[*current];
        }
        char formatted[128];
        if (ov && !ov->closedFormat.empty()) {
            snprintf(formatted, sizeof(formatted), ov->closedFormat.c_str(), value);
            value = formatted;
        }
        dl->PushClipRect(r.Min, ImVec2(r.Max.x - 29.0f * S(), r.Max.y), true);
        PaintText(dl, Role::BodyMedium, value, ImVec2(r.Min.x + 13.0f * S(), r.Min.y + 6.0f * S()),
                  18.0f, C(theme::text_muted));
        dl->PopClipRect();
        // Figma chevron "M0 0 L4 4 L8 0", 8x4 at (w - 21, 13), stroke 1.4 round.
        Stroke(dl, ImVec2(r.Max.x - 21.0f * S(), r.Min.y + 13.0f * S()),
               {ImVec2(0, 0), ImVec2(4, 4), ImVec2(8, 0)}, 1.4f, C(theme::text_muted));
    }

    // Popup list: DropdownListLook() (default: Figma menu style, bg/surface, 1 px border/default, radius 6, rows 30).
    bool changed = false;
    const ListLook& L = DropdownListLook();
    const int rows = emptyText ? 1 : listCount;
    const float s = S(), pad = L.pad * s, rowH = L.rowH * s;
    const float pitch = rowH + L.rowGap * s; // row to row (rowGap: group D)
    const float popW = r.GetWidth(),
                popH = rowH * rows + (rows > 1 ? L.rowGap * s * (rows - 1) : 0.0f) + pad * 2.0f;
    ImVec2 pos(r.Min.x, r.Max.y + L.gap * s);
    if (pos.y + popH > ImGui::GetIO().DisplaySize.y)
        pos.y = r.Min.y - L.gap * s - popH;
    ImGui::SetNextWindowPos(pos);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    if (ImGui::BeginPopup(popupId, ImGuiWindowFlags_NoBackground |
                                       ImGuiWindowFlags_NoScrollWithMouse |
                                       ImGuiWindowFlags_NoScrollbar)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImRect box(p, ImVec2(p.x + popW, p.y + popH));
        if (L.shadow.w > 0.0f)
            DropShadow(dl, box, L.radius, L.shadow, L.shadowBlur, L.shadowY);
        dl->AddRectFilled(box.Min, box.Max, C(L.bg), L.radius * s);
        if (L.border.w > 0.0f)
            InsideStroke(dl, box, L.radius, C(L.border));
        const float textY = (L.rowH - 18.0f) * 0.5f * s;
        if (emptyText) {
            PaintText(dl, L.role, emptyText,
                      ImVec2(box.Min.x + pad + L.textX * s, box.Min.y + pad + textY), 18.0f,
                      C(L.textEmpty));
        }
        for (int i = 0; i < listCount; ++i) {
            ImRect ir(ImVec2(box.Min.x + pad, box.Min.y + pad + pitch * i),
                      ImVec2(box.Max.x - pad, box.Min.y + pad + pitch * i + rowH));
            ImGui::PushID(i);
            ImGuiID iid = ImGui::GetID("##item");
            ImGui::ItemAdd(ir, iid);
            bool ih = false, ihd = false;
            if (SafeButtonBehavior(ir, iid, &ih, &ihd)) {
                *current = i;
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
            bool sel = current && *current == i;
            if (ih || sel)
                dl->AddRectFilled(ir.Min, ir.Max, C(ih ? L.rowHover : L.rowSelected),
                                  L.rowRadius * s);
            PaintText(dl, L.role, listItems[i], ImVec2(ir.Min.x + L.textX * s, ir.Min.y + textY),
                      18.0f, C(ih || sel ? L.textSelected : L.text));
        }
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy(ImVec2(popW, popH));
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    return changed;
}

void Field(const char* value, float w, bool disabled) {
    ImRect r = Place(w, 30.0f);
    ImGui::ItemAdd(r, 0);
    AlphaScope dim(disabled);
    ImDrawList* dl = DL();
    FieldChrome(dl, r);
    dl->PushClipRect(r.Min, r.Max, true);
    PaintText(dl, Role::BodyMedium, value, ImVec2(r.Min.x + 13.0f * S(), r.Min.y + 6.0f * S()),
              18.0f, C(theme::text_muted));
    dl->PopClipRect();
}

bool InputField(const char* idStr, char* buf, int bufSize, float w) {
    ImRect r = Place(w, 30.0f);
    FieldChrome(DL(), r);
    ImFont* f = fonts::Get(Role::BodyMedium);
    const float previous_scale = ImGui::GetCurrentWindow()->FontWindowScale;
    ImGui::SetWindowFontScale(ExactWindowFontScale(f, fonts::PixelSize(Role::BodyMedium) * S()));
    // Put the text on Field's Figma baseline (centring the font box would land it 1 px lower).
    float lineTop =
        std::round(r.Min.y + (6.0f + fonts::BaselineOffset(Role::BodyMedium, 18.0f)) * S()) -
        std::round(f->Ascent * (fonts::PixelSize(Role::BodyMedium) * S() / f->FontSize));
    ImGui::PushFont(f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(13.0f * S(), lineTop - r.Min.y));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f * S());
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, theme::text_muted);
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, theme::accent_default);
    ImGui::SetCursorScreenPos(r.Min);
    ImGui::SetNextItemWidth(r.GetWidth());
    bool changed = ImGui::InputText(idStr, buf, (size_t)bufSize);
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
    ImGui::SetWindowFontScale(previous_scale);
    return changed;
}

bool Slider(const char* idStr, float* v, float vmin, float vmax, float w, bool disabled) {
    ImRect r = Place(w, 12.0f);
    ImGuiID id = ImGui::GetID(idStr);
    if (!ImGui::ItemAdd(r, id))
        return false;
    const float s = S();
    bool changed = false;
    if (!disabled) {
        bool hov = false, held = false;
        SafeButtonBehavior(r, id, &hov, &held, ImGuiButtonFlags_PressedOnClick);
        if (held && vmax > vmin) {
            float t = (ImGui::GetIO().MousePos.x - r.Min.x - 6.0f * s) / (r.GetWidth() - 12.0f * s);
            t = t < 0 ? 0 : (t > 1 ? 1 : t);
            float nv = vmin + (vmax - vmin) * t;
            if (nv != *v) {
                *v = nv;
                changed = true;
            }
        }
    } else {
        ClaimHover(r, id);
    }
    AlphaScope dim(disabled);
    float t = vmax > vmin ? (*v - vmin) / (vmax - vmin) : 0.0f;
    t = t < 0 ? 0 : (t > 1 ? 1 : t);
    // Figma: 4 px track (radius 2) with accent fill up to a 12 px white thumb kept inside the track.
    // The thumb snaps to whole design px, like the Figma slider fills.
    float thumbX = r.Min.x + std::round(t * (r.GetWidth() / s - 12.0f)) * s;
    ImDrawList* dl = DL();
    ImVec2 a(r.Min.x, r.Min.y + 4.0f * s), b(r.Max.x, r.Min.y + 8.0f * s);
    dl->AddRectFilled(a, b, C(theme::button_default), 2.0f * s);
    if (thumbX + 6.0f * s > a.x)
        dl->AddRectFilled(a, ImVec2(thumbX + 6.0f * s, b.y), C(theme::accent_default), 2.0f * s,
                          ImDrawFlags_RoundCornersLeft);
    dl->AddCircleFilled(ImVec2(thumbX + 6.0f * s, r.Min.y + 6.0f * s), 6.0f * s,
                        C(theme::text_primary), 32);
    return changed;
}

bool SliderRow(const char* label, float* v, float vmin, float vmax, const char* fmt,
               bool disabled) {
    char value[32];
    snprintf(value, sizeof(value), fmt, *v);
    BeginRow(18.0f, 8.0f);
    Text(label, theme::text_muted);
    float vw = std::ceil(TextWidth(value));
    Spring(vw);
    Text(value, theme::text_primary, Role::Body, 18.0f, vw);
    EndRow();
    VGap(10.0f);
    ImGui::PushID(label);
    bool changed = Slider("##slider", v, vmin, vmax, 0.0f, disabled);
    ImGui::PopID();
    return changed;
}

bool Checkbox(const char* label, bool* v, bool disabled) {
    const char* end = ImGui::FindRenderedTextEnd(label);
    float tw = WidthRange(label, end, Role::Body);
    ImRect r = Place(std::ceil(17.0f + tw), 18.0f);
    ImGuiID id = ImGui::GetID(label);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool changed = false, hov = false;
    if (!disabled) {
        bool held = false;
        if (SafeButtonBehavior(r, id, &hov, &held)) {
            *v = !*v;
            changed = true;
        }
    } else {
        hov = ClaimHover(r, id);
    }
    if (hov) {
        if (!disabled)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (const char* tip = TipFor(label, end))
            ShowTooltip(tip);
    }
    AlphaScope dim(disabled);
    const float s = S();
    ImDrawList* dl = DL();
    ImRect box(ImVec2(r.Min.x, r.Min.y + 3.0f * s),
               ImVec2(r.Min.x + 12.0f * s, r.Min.y + 15.0f * s));
    if (*v) {
        dl->AddRectFilled(box.Min, box.Max, C(theme::accent_default), 4.0f * s);
        // Figma check "M0 2 L2 4 L6 0" at (3, 4) inside the box, stroke 1, butt caps.
        Stroke(dl, ImVec2(box.Min.x + 3.0f * s, box.Min.y + 4.0f * s),
               {ImVec2(0, 2), ImVec2(2, 4), ImVec2(6, 0)}, 1.0f, C(theme::text_on_accent), false);
    } else {
        // Kara contrast rule (>= 3:1 on #0f1012 card & #16171a field): #666972 rim (~3.46:1).
        dl->AddRectFilled(box.Min, box.Max, C(theme::bg_field), 4.0f * s);
        InsideStroke(dl, box, 4.0f, C(theme::Rgb(0x666972)));
    }
    DrawRange(dl, Role::Body, label, end, ImVec2(r.Min.x + 17.0f * s, r.Min.y), 18.0f,
              C(theme::text_primary));
    return changed;
}

namespace {
bool DisclosureRow(const char* label, bool* open, Role role, float hit_width = HUG,
                   float pad_top = 0.0f, float pad_bottom = 0.0f) {
    const char* end = ImGui::FindRenderedTextEnd(label);
    float tw = WidthRange(label, end, role);
    const bool banded = hit_width != HUG || pad_top > 0.0f || pad_bottom > 0.0f;
    ImRect r = Place(hit_width == HUG ? std::ceil(14.0f + tw) : hit_width, 18.0f);
    const float s = S();
    ImRect hit_r = r;
    if (banded) {
        hit_r.Min.y -= pad_top * s;
        hit_r.Max.y += pad_bottom * s;
    }
    ImGuiID id = ImGui::GetID(label);
    if (!ImGui::ItemAdd(hit_r, id))
        return false;
    bool hov = false, held = false, toggled = false;
    if (SafeButtonBehavior(hit_r, id, &hov, &held)) {
        *open = !*open;
        toggled = true;
    }
    if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (const char* tip = TipFor(label, end))
            ShowTooltip(tip);
    }
    ImDrawList* dl = DL();
    if (banded && hov)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const HoverPress hp = HoverT(id, hov, held);
    const ImVec4 rest_ink = *open ? theme::text_primary : theme::text_muted;
    const ImVec4 hover_ink =
        *open ? theme::Mix(theme::text_primary, ImVec4(1.0f, 1.0f, 1.0f, 1.0f), 0.25f)
              : theme::Mix(theme::text_muted, ImVec4(1.0f, 1.0f, 1.0f, 1.0f), 0.35f);
    const ImVec4 hover_boost = theme::Mix(rest_ink, hover_ink, hp.hover);
    ImU32 chev = C(hover_boost);
    ImVec2 box(r.Min.x, r.Min.y + 5.0f * s); // 8x8 chevron frame centred in the 18 px row
    if (*open)
        Stroke(dl, ImVec2(box.x + 1.5f * s, box.y + 3.0f * s),
               {ImVec2(0, 0), ImVec2(2.5f, 2.5f), ImVec2(5, 0)}, 1.4f, chev);
    else
        Stroke(dl, ImVec2(box.x + 3.0f * s, box.y + 1.5f * s),
               {ImVec2(0, 0), ImVec2(2.5f, 2.5f), ImVec2(0, 5)}, 1.4f, chev);
    DrawRange(dl, role, label, end, ImVec2(r.Min.x + 14.0f * s, r.Min.y), 18.0f, C(hover_boost));
    return toggled;
}
} // namespace

bool Disclosure(const char* label, bool* open) { return DisclosureRow(label, open, Role::Body); }

bool SectionDisclosure(const char* label, bool* open, float hit_width, float pad_top,
                       float pad_bottom) {
    return DisclosureRow(label, open, Role::Title, hit_width, pad_top, pad_bottom);
}

bool Tab(const char* label, bool selected, float w, bool disabled) {
    const char* end = ImGui::FindRenderedTextEnd(label);
    float tw = WidthRange(label, end, Role::Body);
    if (w == HUG)
        w = std::ceil(tw + 26.0f);
    ImRect r = Place(w, 30.0f);
    ImGuiID id = ImGui::GetID(label);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool hov = false, held = false, pressed = false;
    if (!disabled)
        pressed = SafeButtonBehavior(r, id, &hov, &held);
    else
        hov = ClaimHover(r, id);
    if (hov) {
        if (!disabled)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (const char* tip = TipFor(label, end))
            ShowTooltip(tip);
    }
    ImDrawList* dl = DL();
    if (selected && !disabled)
        dl->AddRectFilled(r.Min, r.Max, C(theme::button_default), 4.0f * S());
    const float tx = std::floor(r.Min.x + (r.GetWidth() - tw * S()) * 0.5f);
    const ImVec4 text = disabled ? theme::text_dim
                        : selected ? theme::text_primary
                                   : theme::text_muted;
    DrawRange(dl, Role::Body, label, end, ImVec2(tx, r.Min.y + 6.0f * S()), 18.0f, C(text));
    return pressed;
}

void ShortcutChip(const char* keys, float w) {
    float tw = TextWidth(keys, Role::Chip);
    if (w == HUG)
        w = std::ceil(tw + 16.0f);
    ImRect r = Place(w, 20.0f);
    ImGui::ItemAdd(r, 0);
    ImDrawList* dl = DL();
    InsideStroke(dl, r, 4.0f, C(theme::border_default));
    float x = r.Min.x + (r.GetWidth() - tw * S()) * 0.5f;
    PaintText(dl, Role::Chip, keys, ImVec2(x, r.Min.y + 3.0f * S()), 14.0f, C(theme::text_muted));
    if (const char* tip = TipFor(keys))
        if (HoverRect(r))
            ShowTooltip(tip);
}

bool Keycap(const char* idStr, const char* keys, float w, KeycapState st) {
    ImRect r = Place(w, 30.0f);
    ImGuiID id = ImGui::GetID(idStr);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool hov = false, held = false;
    bool pressed = SafeButtonBehavior(r, id, &hov, &held);
    ImDrawList* dl = DL();
    FieldChrome(dl, r);
    if (st == KeycapState::Listening)
        InsideStroke(dl, r, 4.0f, C(theme::accent_default));
    float tw = TextWidth(keys, Role::BodyMedium);
    PaintText(dl, Role::BodyMedium, keys,
              ImVec2(r.Min.x + (r.GetWidth() - tw * S()) * 0.5f, r.Min.y + 6.0f * S()), 18.0f,
              C(st == KeycapState::Empty ? theme::text_dim : theme::text_primary));
    return pressed;
}

void InfoIcon(const char* tooltip) {
    ImRect r = Place(13.0f, 13.0f);
    ImGuiID id = ImGui::GetID(tooltip ? tooltip : "##info");
    if (!ImGui::ItemAdd(r, id))
        return;
    bool hov = ClaimHover(r, id); // pressing the icon never drags the drawer
    PaintInfoGlyph(DL(), r.Min, 13.0f, false, HoverT(id, hov, false).hover);
    if (hov && tooltip)
        ShowTooltip(tooltip);
}

void PaintInfinity(ImDrawList* dl, ImVec2 centre, float width, ImU32 col, float thickness) {
    if (!dl || !(width > 0.0f))
        return;
    // Bernoulli's lemniscate x = a cos t / (1 + sin^2 t), y = a sin t cos t / (1 + sin^2 t).
    constexpr int kPoints = 32;
    ImVec2 points[kPoints];
    const float a = width * 0.5f;
    for (int i = 0; i < kPoints; ++i) {
        const float angle = 6.2831853f * float(i) / float(kPoints);
        const float s = std::sin(angle), c = std::cos(angle);
        const float d = 1.0f + s * s;
        points[i] = ImVec2(centre.x + a * c / d, centre.y + a * s * c / d * 1.15f);
    }
    dl->AddPolyline(points, kPoints, col, ImDrawFlags_Closed, thickness);
}

void PaintInfoButton(ImDrawList* dl, ImVec2 o, bool hovered) {
    PaintInfoGlyph(dl, o, kInfoButtonSize, true, hovered ? 1.0f : 0.0f);
}

bool InfoButton(const char* id, const char* tooltip) {
    ImRect r = Place(kInfoButtonSize, kInfoButtonSize);
    const ImGuiID gid = ImGui::GetID(id ? id : "##info-button");
    if (!ImGui::ItemAdd(r, gid))
        return false;
    const bool hov = ClaimHover(r, gid); // pressing it never drags the drawer
    PaintInfoGlyph(DL(), r.Min, kInfoButtonSize, true, HoverT(gid, hov, false).hover);
    if (hov && tooltip)
        ShowTooltip(tooltip);
    return hov;
}

void ItemTooltip(const char* text) {
    if (text && ImGui::IsItemHovered())
        ShowTooltip(text);
}

namespace {
ImRect& HelpCardRect() {
    static ImRect rect(0, 0, 0, 0);
    return rect;
}
int& HelpCardFrame() {
    static int frame = -1;
    return frame;
}
} // namespace

bool LastHelpCard(ImRect* out) {
    if (HelpCardFrame() != ImGui::GetFrameCount() || HelpCardRect().GetWidth() <= 0.0f)
        return false;
    if (out)
        *out = HelpCardRect();
    return true;
}

namespace {
// Shared measure + paint helper for HelpRow::keys with opt-in `[Key]` chips.
// Starting the closing `]` search at `p + 2` lets literal `[[]` and `[]]` render
// `[` and `]` keycaps with zero escape syntax.
float HelpKeysLayout(ImDrawList* dl, const char* keys, ImVec2 originScreen, float rowH) {
    if (!keys || !*keys)
        return 0.0f;
    const float s = S();
    const bool hasChip = strchr(keys, '[') != nullptr;
    if (!hasChip) {
        const float w = WidthRange(keys, keys + strlen(keys), Role::BodyMedium);
        if (dl)
            PaintText(dl, Role::BodyMedium, keys, originScreen, rowH, C(theme::text_primary));
        return w;
    }
    constexpr float kChipH = 16.0f, kChipPad = 5.0f, kChipMinW = 18.0f, kChipGap = 3.0f;
    const float t = ImMax(1.0f, std::round(s));
    const float chipY = std::round(originScreen.y + (rowH - kChipH) * 0.5f * s);
    const float chipHpx = std::round(kChipH * s);
    float x = 0.0f;
    bool prevWasChip = false;
    const char* p = keys;
    while (*p) {
        if (*p == '[' && p[1] != '\0') {
            const char* close = strchr(p + 2, ']');
            if (close) {
                if (prevWasChip)
                    x += kChipGap;
                const char* tb = p + 1;
                const char* te = close;
                const float tw = WidthRange(tb, te, Role::Chip);
                const float cw = ImMax(kChipMinW, std::ceil(tw + 2.0f * kChipPad));
                if (dl) {
                    const float x0 = std::round(originScreen.x + x * s);
                    const float x1 = std::round(x0 + cw * s);
                    const ImVec2 a(x0 + t * 0.5f, chipY + t * 0.5f);
                    const ImVec2 b(x1 - t * 0.5f, chipY + chipHpx - t * 0.5f);
                    const float r = ImMax(0.0f, 3.5f * s - t * 0.5f);
                    // A Kara keycap: a dark bottom bevel under a slightly
                    // raised face, a light keyline and a faint top highlight.
                    dl->AddRectFilled(a, b, C(theme::Rgb(0x0C0E12)), r);
                    dl->AddRectFilled(a, ImVec2(b.x, b.y - t), C(theme::Rgb(0x242833)), r);
                    dl->AddRect(a, b, C(theme::Rgb(0x464C5A)), r, 0, t);
                    dl->AddLine(ImVec2(a.x + r, a.y + t), ImVec2(b.x - r, a.y + t),
                                C(theme::Rgb(0xFFFFFF, 0.08f)), t);
                    const float tx = std::floor(x0 + (x1 - x0 - tw * s) * 0.5f);
                    DrawRange(dl, Role::Chip, tb, te, ImVec2(tx, chipY), kChipH,
                              C(theme::text_primary));
                }
                x += cw;
                prevWasChip = true;
                p = close + 1;
                continue;
            }
        }
        const char* start = p;
        ++p;
        while (*p && *p != '[')
            ++p;
        const float tw = WidthRange(start, p, Role::BodyMedium);
        if (dl) {
            // Short punctuation connectors (" / ", " + ", ", ") read calmer in muted ink;
            // prose gestures ("Drag ", "hold") stay crisp primary ink.
            bool punctOnly = true;
            for (const char* q = start; q < p; ++q) {
                if (*q != ' ' && *q != '/' && *q != '+' && *q != ',' && *q != '-') {
                    punctOnly = false;
                    break;
                }
            }
            DrawRange(dl, Role::BodyMedium, start, p, ImVec2(originScreen.x + x * s, originScreen.y),
                      rowH, C(punctOnly ? theme::text_muted : theme::text_primary));
        }
        x += tw;
        prevWasChip = false;
    }
    return x;
}
} // namespace

namespace {
ImTextureID gHelpBackdrop = 0, gHelpEmblem = 0;
// Recolours the vertices `dl` gained since `first` with a vertical blend from
// `top` to `bottom` across [y0, y1] (a gradient that keeps the shape's
// rounded corners).
void ShadeVertical(ImDrawList* dl, int first, float y0, float y1, const ImVec4& top,
                   const ImVec4& bottom) {
    const float span = ImMax(1.0f, y1 - y0);
    for (int i = first; i < dl->VtxBuffer.Size; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        const float f = ImClamp((v.pos.y - y0) / span, 0.0f, 1.0f);
        v.col = C(ImVec4(top.x + (bottom.x - top.x) * f, top.y + (bottom.y - top.y) * f,
                         top.z + (bottom.z - top.z) * f, top.w + (bottom.w - top.w) * f));
    }
}
} // namespace

void SetHelpCardArt(ImTextureID backdrop, ImTextureID emblem) {
    gHelpBackdrop = backdrop;
    gHelpEmblem = emblem;
}

void ShowHelpCard(const char* title, const HelpSection* sections, int count,
                  const ImRect& anchor) {
    if (!sections || count <= 0)
        return;
    // Design px: 16 padding; a 20 px Oracle Title header with a caption pill,
    // a hairline and 10 px of air; sections on their own sub-cards (10 px side
    // and 8 px top / bottom padding, a 14 px Chip header + 4 px, 18 px rows),
    // 8 px between sub-cards, 14 px between gesture and action columns, 12 px
    // between the two card columns.
    const float s = S();
    constexpr float kPad = 16.0f, kTitle = 20.0f, kTitleGap = 10.0f, kHeader = 14.0f,
                    kHeaderGap = 4.0f, kRow = 18.0f, kSectionGap = 8.0f, kKeyGap = 14.0f,
                    kColumnGap = 12.0f, kSubPadX = 10.0f, kSubPadY = 8.0f, kPipW = 3.0f,
                    kPipGap = 6.0f, kRadius = 8.0f;
    static constexpr const char* kCaption = "Shortcuts & gestures";
    auto upper = [](const char* text, char* out, std::size_t capacity) {
        std::size_t n = 0;
        for (; text && text[n] && n + 1 < capacity; ++n)
            out[n] = (text[n] >= 'a' && text[n] <= 'z') ? char(text[n] - 32) : text[n];
        out[n] = 0;
    };
    float keysW[2]{}, actionW[2]{}, headerW[2]{}, height[2]{};
    bool used[2]{};
    for (int i = 0; i < count; ++i) {
        const HelpSection& section = sections[i];
        const int rows = section.rows && section.count > 0 ? section.count : 0;
        const int c = section.column ? 1 : 0;
        if (used[c])
            height[c] += kSectionGap;
        used[c] = true;
        height[c] += 2.0f * kSubPadY + kHeader + kHeaderGap + kRow * float(rows);
        if (section.title) {
            char caps[64];
            upper(section.title, caps, sizeof(caps));
            headerW[c] = ImMax(headerW[c], kPipW + kPipGap + TextWidth(caps, Role::Chip));
        }
        for (int r = 0; r < rows; ++r) {
            if (section.rows[r].keys)
                keysW[c] = ImMax(keysW[c], HelpKeysLayout(nullptr, section.rows[r].keys, ImVec2(), kRow));
            if (section.rows[r].action)
                actionW[c] = ImMax(actionW[c], TextWidth(section.rows[r].action, Role::Body));
        }
    }
    float colW[2]{};
    for (int c = 0; c < 2; ++c)
        colW[c] = used[c] ? std::ceil(ImMax(keysW[c] + kKeyGap + actionW[c], headerW[c]) +
                                      2.0f * kSubPadX)
                          : 0.0f;
    const float captionW = TextWidth(kCaption, Role::Small) + 16.0f;
    const float headW = title ? TextWidth(title, Role::Title) + 16.0f + captionW : 0.0f;
    const float innerW =
        ImMax(colW[0] + (used[0] && used[1] ? kColumnGap : 0.0f) + colW[1], headW);
    const float innerH = (title ? kTitle + kTitleGap : 0.0f) + ImMax(height[0], height[1]);
    const ImVec2 size(std::round((innerW + 2.0f * kPad) * s), std::round((innerH + 2.0f * kPad) * s));
    const ImVec2 disp = ImGui::GetIO().DisplaySize;
    const float margin = 8.0f * s, gap = 8.0f * s;
    ImVec2 at(anchor.Max.x + 4.0f * s - size.x, anchor.Min.y - gap - size.y);
    if (at.y < margin)
        at.y = anchor.Max.y + gap;
    at.x = ImClamp(at.x, margin, ImMax(margin, disp.x - margin - size.x));
    at.y = ImClamp(at.y, margin, ImMax(margin, disp.y - margin - size.y));
    at = ImVec2(std::round(at.x), std::round(at.y));
    HelpCardRect() = ImRect(at, ImVec2(at.x + size.x, at.y + size.y));
    HelpCardFrame() = ImGui::GetFrameCount();
    ImGui::SetNextWindowPos(at);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));
    if (ImGui::BeginTooltip()) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImRect box(p, ImVec2(p.x + size.x, p.y + size.y));
        const float t = ImMax(1.0f, std::round(s));
        const float rr = kRadius * s;
        // Layered drop shadow: a wide soft ambient pool and a tight contact edge.
        DropShadow(dl, box, kRadius, ImVec4(0, 0, 0, 0.50f), 30.0f, 10.0f);
        DropShadow(dl, box, kRadius, ImVec4(0, 0, 0, 0.35f), 8.0f, 2.0f);
        // Deep navy-slate base, Kara's halftone backdrop tinted across it
        // (cover-fit, so its dots keep their aspect), then a vertical vignette
        // keeping the text razor-sharp.
        dl->AddRectFilled(box.Min, box.Max, C(theme::Rgb(0x0E131B, 0.98f)), rr);
        if (gHelpBackdrop) {
            constexpr float kArtAspect = 1010.0f / 162.0f;
            const float aspect = size.x / ImMax(1.0f, size.y);
            const float u = ImMin(1.0f, aspect / kArtAspect);
            dl->AddImageRounded(gHelpBackdrop, box.Min, box.Max, ImVec2(0.0f, 0.0f),
                                ImVec2(u, 1.0f), C(ImVec4(1, 1, 1, 0.50f)), rr);
        }
        {
            const int first = dl->VtxBuffer.Size;
            dl->AddRectFilled(box.Min, box.Max, IM_COL32_WHITE, rr);
            ShadeVertical(dl, first, box.Min.y, box.Max.y, ImVec4(0.02f, 0.03f, 0.05f, 0.10f),
                          ImVec4(0.01f, 0.01f, 0.02f, 0.42f));
        }
        // The Deadlock compass emblem, a soft atmospheric watermark in the
        // bottom-right corner (the wheel cropped square from playback_art, aspect kept).
        if (gHelpEmblem) {
            const float e = std::round(ImMin(size.y * 0.72f, size.x * 0.48f));
            const ImVec2 e0(box.Max.x - e, box.Max.y - e);
            dl->AddImageRounded(gHelpEmblem, e0, box.Max, ImVec2(0.339f, 0.0f),
                                ImVec2(0.661f, 1.0f), C(ImVec4(1, 1, 1, 0.58f)), rr,
                                ImDrawFlags_RoundCornersBottomRight);
        }
        // A cobalt hairline along the top, brightest at its centre, and the
        // refined outer border (border/default cooled toward slate).
        {
            const float y = box.Min.y + t;
            const float x0 = box.Min.x + rr, x1 = box.Max.x - rr, xm = (x0 + x1) * 0.5f;
            const ImU32 clear = C(ImVec4(theme::accent_hover.x, theme::accent_hover.y,
                                         theme::accent_hover.z, 0.0f));
            const ImU32 lit = C(ImVec4(theme::accent_hover.x, theme::accent_hover.y,
                                       theme::accent_hover.z, 0.70f));
            dl->AddRectFilledMultiColor(ImVec2(x0, y), ImVec2(xm, y + t), clear, lit, lit, clear);
            dl->AddRectFilledMultiColor(ImVec2(xm, y), ImVec2(x1, y + t), lit, clear, clear, lit);
        }
        const ImVec2 ia(box.Min.x + t * 0.5f, box.Min.y + t * 0.5f);
        const ImVec2 ib(box.Max.x - t * 0.5f, box.Max.y - t * 0.5f);
        dl->AddRect(ia, ib, C(theme::Mix(theme::border_default, theme::Rgb(0x4A5670), 0.35f)),
                    ImMax(0.0f, rr - t * 0.5f), 0, t);
        float top = kPad;
        if (title) {
            PaintText(dl, Role::Title, title, ImVec2(p.x + kPad * s, p.y + top * s), kTitle,
                      C(theme::text_primary));
            // The caption pill, right-aligned on the title line.
            const float pillH = 18.0f;
            const ImVec2 c1(std::round(p.x + size.x - kPad * s),
                            std::round(p.y + (top + (kTitle - pillH) * 0.5f + pillH) * s));
            const ImVec2 c0(std::round(c1.x - captionW * s), std::round(c1.y - pillH * s));
            dl->AddRectFilled(c0, c1, C(theme::Rgb(0xFFFFFF, 0.05f)), pillH * 0.5f * s);
            dl->AddRect(ImVec2(c0.x + t * 0.5f, c0.y + t * 0.5f),
                        ImVec2(c1.x - t * 0.5f, c1.y - t * 0.5f), C(theme::Rgb(0xFFFFFF, 0.09f)),
                        pillH * 0.5f * s, 0, t);
            PaintText(dl, Role::Small, kCaption, ImVec2(c0.x + 8.0f * s, c0.y + 2.0f * s), 14,
                      C(theme::text_muted));
            top += kTitle + kTitleGap * 0.5f;
            // A hairline fading from cobalt into the border.
            const float hy = std::round(p.y + top * s);
            const float hx0 = p.x + kPad * s, hx1 = p.x + size.x - kPad * s;
            dl->AddRectFilledMultiColor(
                ImVec2(hx0, hy), ImVec2(hx1, hy + t),
                C(ImVec4(theme::accent_default.x, theme::accent_default.y, theme::accent_default.z,
                         0.55f)),
                C(theme::Rgb(0xFFFFFF, 0.04f)), C(theme::Rgb(0xFFFFFF, 0.04f)),
                C(ImVec4(theme::accent_default.x, theme::accent_default.y, theme::accent_default.z,
                         0.55f)));
            top += kTitleGap * 0.5f;
        }
        const ImU32 subFill = C(ImVec4(15.0f / 255.0f, 18.0f / 255.0f, 24.0f / 255.0f, 0.62f));
        const ImU32 subEdge = C(theme::Rgb(0xFFFFFF, 0.06f));
        const ImU32 headInk = C(theme::Mix(theme::text_primary, theme::accent_hover, 0.45f));
        const ImU32 pipInk = C(theme::accent_hover);
        const ImU32 actionInk = C(theme::Rgb(0xB4BAC6));
        float y[2]{top, top};
        bool started[2]{};
        for (int i = 0; i < count; ++i) {
            const HelpSection& section = sections[i];
            const int rows = section.rows && section.count > 0 ? section.count : 0;
            const int c = section.column ? 1 : 0;
            const float x = kPad + (c && used[0] ? colW[0] + kColumnGap : 0.0f);
            if (started[c])
                y[c] += kSectionGap;
            started[c] = true;
            const float subH = 2.0f * kSubPadY + kHeader + kHeaderGap + kRow * float(rows);
            const ImVec2 s0(std::round(p.x + x * s), std::round(p.y + y[c] * s));
            const ImVec2 s1(std::round(p.x + (x + colW[c]) * s), std::round(p.y + (y[c] + subH) * s));
            dl->AddRectFilled(s0, s1, subFill, 6.0f * s);
            dl->AddRect(ImVec2(s0.x + t * 0.5f, s0.y + t * 0.5f),
                        ImVec2(s1.x - t * 0.5f, s1.y - t * 0.5f), subEdge, 6.0f * s - t * 0.5f, 0,
                        t);
            const float ix = x + kSubPadX;
            float iy = y[c] + kSubPadY;
            if (section.title) {
                char caps[64];
                upper(section.title, caps, sizeof(caps));
                dl->AddRectFilled(ImVec2(std::round(p.x + ix * s), std::round(p.y + (iy + 2.0f) * s)),
                                  ImVec2(std::round(p.x + (ix + kPipW) * s),
                                         std::round(p.y + (iy + kHeader - 2.0f) * s)),
                                  pipInk, 1.5f * s);
                PaintText(dl, Role::Chip, caps, ImVec2(p.x + (ix + kPipW + kPipGap) * s, p.y + iy * s),
                          kHeader, headInk);
            }
            iy += kHeader + kHeaderGap;
            for (int r = 0; r < rows; ++r) {
                if (section.rows[r].keys)
                    HelpKeysLayout(dl, section.rows[r].keys, ImVec2(p.x + ix * s, p.y + iy * s),
                                   kRow);
                if (section.rows[r].action)
                    PaintText(dl, Role::Body, section.rows[r].action,
                              ImVec2(p.x + (ix + keysW[c] + kKeyGap) * s, p.y + iy * s), kRow,
                              actionInk);
                iy += kRow;
            }
            y[c] += subH;
        }
        ImGui::Dummy(size);
        ImGui::EndTooltip();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

bool InfoButton(const char* id, const char* title, const HelpSection* sections, int count) {
    ImRect r = Place(kInfoButtonSize, kInfoButtonSize);
    const ImGuiID gid = ImGui::GetID(id ? id : "##info-button");
    if (!ImGui::ItemAdd(r, gid))
        return false;
    const bool hov = ClaimHover(r, gid);
    PaintInfoButton(DL(), r.Min, hov);
    if (hov && sections && count > 0)
        ShowHelpCard(title, sections, count, r);
    return hov;
}

namespace {
struct TooltipLine {
    const char* b;
    const char* e;
    float height = 16.0f;
    float indent = 0.0f;
    bool bullet = false;
    bool secondary = false;
};
// Kara's Info bubble lines for `text` at the current scale: explicit '\n'
// paragraphs first (ImFont's word wrap only measures across them, so they
// would draw more lines than were counted), each wrapped at 300 design px (or
// the display, if narrower) with the one Body size used for both the wrap and
// the measured width. Blank lines become a 6 px paragraph gap (and mark later
// paragraphs muted), and `- ` lines get a crisp bullet + hanging indent.
float LayoutTooltip(const char* text, std::vector<TooltipLine>& lines) {
    lines.clear();
    const float s = S();
    ImFont* f = fonts::Get(Role::Body);
    const float size = fonts::PixelSize(Role::Body) * s;
    const float scale = size / f->FontSize;
    const ImVec2 disp = ImGui::GetIO().DisplaySize;
    float wrap = 300.0f * s;
    if (disp.x > 0.0f) // the bubble's 24 px padding and a margin each side stay on screen
        wrap = ImMax(40.0f * s, ImMin(wrap, disp.x - 40.0f * s));
    float maxW = 0.0f;
    bool afterBlank = false;
    const char* end = text ? text + strlen(text) : text;
    for (const char* para = text; para && para <= end;) {
        const char* stop = static_cast<const char*>(memchr(para, '\n', size_t(end - para)));
        const char* next = stop ? stop + 1 : nullptr;
        if (!stop)
            stop = end;
        const char* pend = stop;
        if (pend > para && pend[-1] == '\r')
            --pend;
        if (pend == para && next) { // blank line: compact 6 px paragraph gap
            lines.push_back({para, para, 6.0f, 0.0f, false, afterBlank});
            afterBlank = true;
        }
        bool isBullet = (pend - para >= 2 && para[0] == '-' && para[1] == ' ');
        const char* p = isBullet ? para + 2 : para;
        const float indent = isBullet ? 12.0f : 0.0f;
        const float lineWrap = ImMax(40.0f * s, wrap - indent * s);
        bool firstInPara = true;
        while (p < pend) {
            const char* e = f->CalcWordWrapPositionA(scale, p, pend, lineWrap);
            if (e <= p) { // a single glyph wider than the wrap: take one whole UTF-8 character
                unsigned int c = 0;
                e = p + ImMax(1, ImTextCharFromUtf8(&c, p, pend));
            }
            const char* le = e;
            while (le > p && le[-1] == ' ')
                --le;
            lines.push_back({p, le, 16.0f, indent, isBullet && firstInPara, afterBlank});
            maxW = ImMax(maxW, indent * s + f->CalcTextSizeA(size, FLT_MAX, 0.0f, p, le).x);
            firstInPara = false;
            p = e;
            while (p < pend && *p == ' ')
                ++p;
        }
        if (!next)
            break;
        para = next;
    }
    while (!lines.empty() && lines.back().b == lines.back().e) // no trailing blank lines
        lines.pop_back();
    if (Tooltips().fullWrapWidth && lines.size() > 1)
        maxW = ImMax(maxW, wrap);
    return maxW;
}
ImVec2 TooltipBox(float maxW, const std::vector<TooltipLine>& lines) {
    const float s = S();
    float h = 0.0f;
    for (const TooltipLine& l : lines)
        h += l.height;
    return ImVec2(std::ceil(maxW + 24.0f * s), std::round((h + 16.0f) * s));
}
ImRect& TooltipRect() {
    static ImRect rect(0, 0, 0, 0);
    return rect;
}
int& TooltipFrame() {
    static int frame = -1;
    return frame;
}
} // namespace

ImVec2 MeasureTooltip(const char* text, int* lineCount) {
    std::vector<TooltipLine> lines;
    const float maxW = LayoutTooltip(text, lines);
    if (lineCount)
        *lineCount = int(lines.size());
    return TooltipBox(maxW, lines);
}

ImVec2 PlaceTooltip(ImVec2 mouse, ImVec2 size, ImVec2 disp) {
    const TooltipLook& look = Tooltips();
    const float s = S();
    ImVec2 at(std::round(mouse.x + look.offset.x * s), std::round(mouse.y + look.offset.y * s));
    if (at.x + size.x > disp.x)
        at.x = disp.x - size.x;
    if (at.y + size.y > disp.y) // near the bottom: above the pointer
        at.y = std::round(mouse.y - 4.0f * s - size.y);
    // Every edge stays inside the display (the top-left wins on a display
    // smaller than the bubble).
    at.x = ImMax(0.0f, ImMin(at.x, disp.x - size.x));
    at.y = ImMax(0.0f, ImMin(at.y, disp.y - size.y));
    return at;
}

bool LastTooltip(ImRect* out) {
    if (TooltipFrame() != ImGui::GetFrameCount() || TooltipRect().GetWidth() <= 0.0f)
        return false;
    if (out)
        *out = TooltipRect();
    return true;
}

void ShowTooltip(const char* text) {
    // Kara Info bubble: bg/field, 1 px border/default inside stroke, soft shadow,
    // radius 7, padding 8/12, Inter 12 / 16 line height, wraps at 300.
    if (!text)
        return;
    const float s = S();
    std::vector<TooltipLine> lines;
    const float maxW = LayoutTooltip(text, lines);
    if (lines.empty())
        return;
    const ImVec2 size = TooltipBox(maxW, lines);
    const TooltipLook& look = Tooltips();
    if (look.atOffset) // group D: Kara's spot next to the software cursor, kept on screen (above the pointer near the bottom)
        ImGui::SetNextWindowPos(
            PlaceTooltip(ImGui::GetIO().MousePos, size, ImGui::GetIO().DisplaySize));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));
    if (ImGui::BeginTooltip()) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        const ImRect box(p, ImVec2(p.x + size.x, p.y + size.y));
        if (look.shadow.w > 0.0f)
            DropShadow(dl, box, 7.0f, look.shadow, look.shadowBlur, look.shadowY);
        else
            DropShadow(dl, box, 7.0f, ImVec4(0, 0, 0, 0.45f), 18.0f, 4.0f);
        const float t = ImMax(1.0f, std::round(s));
        const ImVec2 ia(box.Min.x + t * 0.5f, box.Min.y + t * 0.5f);
        const ImVec2 ib(box.Max.x - t * 0.5f, box.Max.y - t * 0.5f);
        const float rr = ImMax(0.0f, 7.0f * s - t * 0.5f);
        dl->AddRectFilled(ia, ib, C(theme::bg_field), rr);
        dl->AddRect(ia, ib, C(theme::border_default), rr, 0, t);
        TooltipRect() = box;
        TooltipFrame() = ImGui::GetFrameCount();
        float y = 8.0f;
        for (const TooltipLine& line : lines) {
            if (line.b < line.e) {
                if (line.bullet)
                    dl->AddCircleFilled(
                        ImVec2(std::round(p.x + 15.5f * s), std::round(p.y + (y + 8.0f) * s)),
                        ImMax(1.5f, 1.8f * s), C(theme::text_muted), 12);
                DrawRange(dl, Role::Body, line.b, line.e,
                          ImVec2(p.x + (12.0f + line.indent) * s, p.y + y * s), 16.0f,
                          C(line.secondary ? theme::text_muted : theme::text_primary));
            }
            y += line.height;
        }
        ImGui::Dummy(size);
        ImGui::EndTooltip();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

void SetFooterSlot(FooterSlotFn fn) {
    g.footer = fn;
}

void RegisterTooltip(const char* label, const char* text) {
    for (TipEntry& t : Tips())
        if (t.label == label) {
            t.text = text;
            return;
        }
    Tips().push_back(TipEntry{label, text});
}

ListLook& DropdownListLook() {
    return g.list;
}

TooltipLook& Tooltips() {
    return g.tooltip;
}

void DropShadow(ImDrawList* dl, const ImRect& r, float radius, const ImVec4& col, float blur,
                float offsetY) {
    // Gaussian blur (sigma = blur / 2, as Figma) approximated by stacked rounded rects, outermost first: each layer's
    // alpha makes the accumulated coverage at its edge follow 0.5 * erfc(d / (sigma * sqrt 2)) of the colour's alpha.
    const float s = S();
    if (col.w <= 0.0f || blur <= 0.0f)
        return;
    const float sigma = blur * 0.5f * s, step = ImMax(1.0f, sigma / 6.0f);
    const ImVec2 a(r.Min.x, r.Min.y + offsetY * s), b(r.Max.x, r.Max.y + offsetY * s);
    const float inner =
        -ImMin(2.0f * sigma, ImMax(0.0f, ImMin(b.x - a.x, b.y - a.y) * 0.5f - 1.0f));
    dl->PushClipRectFullScreen();
    float covered = 0.0f;
    for (float e = 3.0f * sigma; e >= inner; e -= step) {
        const float want = col.w * 0.5f * std::erfc(e / (sigma * 1.41421356f));
        const float k = 1.0f - (1.0f - want) / (1.0f - covered);
        covered = want;
        if (k <= 0.0f)
            continue;
        ImVec4 c = col;
        c.w = k;
        dl->AddRectFilled(ImVec2(a.x - e, a.y - e), ImVec2(b.x + e, b.y + e), C(c),
                          ImMax(0.0f, radius * s + e));
    }
    dl->PopClipRect();
}

void OverrideItems(const char* id, const char* const* items, int count, const char* closedFormat,
                   const char* emptyText) {
    ItemsOverride o;
    o.id = id;
    for (int i = 0; i < count; ++i)
        o.items.push_back(items[i]);
    if (closedFormat)
        o.closedFormat = closedFormat;
    if (emptyText)
        o.emptyText = emptyText;
    std::vector<ItemsOverride>& all = ItemOverrides();
    bool replaced = false;
    for (ItemsOverride& e : all)
        if (!replaced && e.id == o.id) {
            e = std::move(o);
            replaced = true;
        }
    if (!replaced)
        all.push_back(std::move(o));
    for (ItemsOverride& e :
         all) { // pointers into the stored strings (the vector may have moved them)
        e.ptrs.clear();
        for (const std::string& s : e.items)
            e.ptrs.push_back(s.c_str());
    }
}

void Placeholder(const char* name, float height) {
    ImRect r = Place(0.0f, height);
    ImGui::ItemAdd(r, 0);
    ImDrawList* dl = DL();
    InsideStroke(dl, r, 4.0f, C(theme::border_default));
    char label[96];
    snprintf(label, sizeof(label), "%s drawer (stub)", name);
    float tw = TextWidth(label);
    PaintText(dl, Role::Body, label,
              ImVec2(r.Min.x + (r.GetWidth() - tw * S()) * 0.5f,
                     r.Min.y + (r.GetHeight() - 18.0f * S()) * 0.5f),
              18.0f, C(theme::text_dim));
}

} // namespace kit

namespace dolly::rail_fonts {
ImFont* Get(Role role) {
    return rail_kit::ActiveFont(unsigned(role));
}
float PixelSize(Role role) {
    return Get(role)->FontSize / rail_kit::AtlasScale();
}
float BaselineOffset(Role role, float line) {
    const float size = role == Role::Title                         ? 18.f
                       : role == Role::Small || role == Role::Chip ? 11.f
                                                                   : 12.f;
    // Inter's design metrics; Oracle Title/Label use their own ascent/descent ratios.
    const auto* font = Get(role);
    const bool oracle = role == Role::Title || role == Role::Label;
    const float asc = oracle ? font->Ascent / rail_kit::AtlasScale() / size : .96875f;
    const float desc = oracle ? -font->Descent / rail_kit::AtlasScale() / size : .2412f;
    return (line - (asc + desc) * size) * .5f + asc * size;
}
}
