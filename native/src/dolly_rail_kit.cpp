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
}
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
    float exact_px[6]{};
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
        for (const ImVec2* p = first + 1; p < last; ++p)
            dl->AddCircleFilled(ImVec2(o.x + p->x * s, o.y + p->y * s), th * s * 0.5f, col, 12);
    }
}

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

std::vector<TipEntry>& Tips() {
    return g.tips;
}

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

}

Context::Context() : state(std::make_unique<ContextState>()) {}
Context::~Context() = default;
Scope::Scope(Context& context) : previous_(active) {
    active = context.state.get();
}
Scope::~Scope() {
    active = previous_;
}
void SetFonts(ImFont* body, ImFont* medium, ImFont* small, ImFont* chip, ImFont* title,
              float atlas_scale, ImFont* label, const float* exact_design_px) {
    g.atlas_scale = atlas_scale;
    g.fonts[0] = body;
    g.fonts[1] = medium;
    g.fonts[2] = small;
    g.fonts[3] = chip;
    g.fonts[4] = title;
    g.fonts[5] = label ? label : medium;
    for (unsigned i = 0; i < 6; ++i)
        g.exact_px[i] = exact_design_px ? exact_design_px[i] : 0.0f;
}
ImFont* ActiveFont(unsigned role) {
    return role < 6 && g.fonts[role] ? g.fonts[role] : ImGui::GetFont();
}
float AtlasScale() {
    return g.atlas_scale;
}
float ExactFontPixelSize(unsigned role) {
    return role < 6 ? g.exact_px[role] : 0.0f;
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

void BeginInset(float pad) {
    Column parent = g.cols.back();
    g.cols.push_back(Column{parent.x + pad, std::max(0.0f, parent.w - 2.0f * pad), parent.y + pad});
}

void EndInset(float pad) {
    if (g.cols.size() <= 1)
        return;
    float bottom = g.cols.back().y + pad;
    g.cols.pop_back();
    g.cols.back().y = bottom;
    if (bottom > g.maxY)
        g.maxY = bottom;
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

ImVec2 CursorScreenPos() {
    if (g.cols.empty())
        return g.origin;
    const Column& c = g.cols.back();
    return ToScreen(c.x, c.y);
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
    constexpr float kTrailing = 29.0f + 8.0f + 47.0f;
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
    EndRow();
}

namespace {
void PaintInfoGlyph(ImDrawList* dl, ImVec2 origin, float boxDesign, bool filledButton,
                    float hover_t, ImU32 customCol = 0) {
    const float s = S();
    const float D = std::max(8.0f, std::round(boxDesign * s));
    const float ox = std::round(origin.x);
    const float oy = std::round(origin.y);
    const ImVec2 c(ox + D * 0.5f, oy + D * 0.5f);
    const float t = std::max(1.0f, std::round(1.0f * s));

    ImU32 ink = customCol;
    if (ink == 0)
        ink = C(theme::Mix(filledButton ? theme::text_muted : theme::text_dim, theme::text_primary,
                           hover_t));
    dl->AddCircle(c, (D - t) * 0.5f + 0.5f, ink, 32, t);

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
}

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
    dl->AddRectFilled(r.Min, r.Max, C(theme::bg_field_soft), 4.0f * s);
    InsideStroke(dl, r, 4.0f, C(theme::border_default));
    StaticInfoIcon(dl, ImVec2(r.Min.x + 10.0f * s, r.Min.y + 9.5f * s), C(theme::text_muted));
    for (size_t i = 0; i < lines.size(); ++i)
        DrawRange(dl, Role::Body, lines[i].b, lines[i].e,
                  ImVec2(r.Min.x + 31.0f * s, r.Min.y + (8.0f + 16.0f * i) * s), 16.0f, C(textCol));
}

static bool ClaimHover(const ImRect& r, ImGuiID id) {
    return ImGui::ItemHoverable(r, id, GImGui->CurrentItemFlags);
}

bool Button(const char* label, float w, Btn type, bool disabled, Align align,
            const char* inlineShortcut) {
    const char* end = ImGui::FindRenderedTextEnd(label);
    float tw = WidthRange(label, end, Role::Body);
    const float scw = (inlineShortcut && inlineShortcut[0]) ? TextWidth(inlineShortcut, Role::Body) : 0.0f;
    if (w == HUG)
        w = std::ceil(type == Btn::Quiet || type == Btn::Danger
                          ? tw
                          : tw + 32.0f + (scw > 0.0f ? scw + 12.0f : 0.0f));
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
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
    const HoverPress hp = HoverT(id, !disabled && hov, !disabled && held);
    ImVec4 fill(0, 0, 0, 0), text = theme::text_primary;
    switch (type) {
    case Btn::Secondary:
        fill = disabled ? theme::bg_field_soft
                        : theme::Mix(theme::Mix(theme::button_default, theme::button_hover, hp.hover),
                                     theme::button_pressed, hp.press);
        text = disabled ? theme::text_dim : theme::text_primary;
        break;
    case Btn::Primary:
        fill = disabled ? theme::bg_field_soft
                        : theme::Mix(theme::Mix(theme::accent_default, theme::accent_hover, hp.hover),
                                     theme::accent_pressed, hp.press);
        text = disabled ? theme::text_dim : theme::text_on_accent;
        break;
    case Btn::Quiet:
        text = disabled ? theme::text_dim
                        : theme::Mix(theme::text_muted, theme::text_primary,
                                     std::max(hp.hover, hp.press));
        break;
    case Btn::Danger:
        if (!disabled && (hp.hover > 0.01f || hp.press > 0.01f)) {
            fill = theme::Mix(theme::button_default, theme::button_pressed, hp.press);
            fill.w *= std::max(hp.hover, hp.press);
        }
        text = disabled ? theme::text_dim
                        : theme::Mix(theme::danger, ImVec4(1.0f, 0.56f, 0.50f, 1.0f),
                                     std::max(hp.hover, hp.press));
        break;
    case Btn::Field:
        fill = disabled ? theme::bg_field_soft
                        : theme::Mix(theme::Mix(theme::bg_field_soft, theme::button_default, hp.hover),
                                     theme::button_pressed, hp.press);
        text = disabled ? theme::text_dim : theme::text_primary;
        break;
    }
    ImDrawList* dl = DL();
    const float s = S();
    if (fill.w > 0.0f) {
        dl->AddRectFilled(r.Min, r.Max, C(fill), 4.0f * s);
    }
    const float textY = r.Min.y + (r.GetHeight() - 18.0f * s) * 0.5f;
    if (scw > 0.0f) {
        const float padX = 16.0f * s;
        DrawRange(dl, Role::Body, label, end, ImVec2(r.Min.x + padX, textY), 18.0f, C(text));
        const ImVec4 scCol = (type == Btn::Primary && !disabled) ? theme::primary_shortcut : theme::text_dim;
        PaintText(dl, Role::Body, inlineShortcut, ImVec2(r.Max.x - padX - scw * s, textY), 18.0f,
                  C(scCol));
    } else {
        float x = r.Min.x + (r.GetWidth() - tw * s) * 0.5f;
        if (align == Align::Left)
            x = r.Min.x + ((type == Btn::Quiet || type == Btn::Danger) ? 0.0f : 16.0f * s);
        else if (align == Align::Right)
            x = r.Max.x - 16.0f * s - tw * s;
        DrawRange(dl, Role::Body, label, end, ImVec2(x, textY), 18.0f, C(text));
    }
    return pressed;
}

namespace {
bool DirButton(const char* idStr, Dir dir, bool quiet, bool disabled, bool fieldFill,
               float strokeW) {
    ImRect r = Place(34.0f, 34.0f);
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
    ImDrawList* dl = DL();
    if (!quiet) {
        const ImVec4 rest = fieldFill ? theme::bg_field_soft : theme::button_default;
        const ImVec4 fill = disabled ? theme::bg_field_soft
                                     : theme::Mix(theme::Mix(rest, theme::button_hover, hp.hover),
                                                  theme::button_pressed, hp.press);
        dl->AddRectFilled(r.Min, r.Max, C(fill), 4.0f * S());
    }
    const ImU32 col = C(disabled ? theme::icon_disabled
                                 : quiet ? theme::Mix(theme::text_muted, theme::text_primary, hp.hover)
                                         : theme::text_primary);
    if (strokeW <= 1.1f) {
        if (dir == Dir::Left)
            Stroke(dl, r.Min, {ImVec2(19, 13.5f), ImVec2(15, 17), ImVec2(19, 20.5f)}, strokeW, col);
        else
            Stroke(dl, r.Min, {ImVec2(15, 13.5f), ImVec2(19, 17), ImVec2(15, 20.5f)}, strokeW, col);
    } else if (dir == Dir::Left) {
        Stroke(dl, ImVec2(r.Min.x + 15.3f * S(), r.Min.y + 14.0f * S()),
               {ImVec2(3, 0), ImVec2(0, 3), ImVec2(3, 6)}, strokeW, col);
    } else {
        Stroke(dl, ImVec2(r.Min.x + 15.8f * S(), r.Min.y + 14.0f * S()),
               {ImVec2(0, 0), ImVec2(3, 3), ImVec2(0, 6)}, strokeW, col);
    }
    return pressed;
}

bool DrawListPopup(const char* popupId, const ImRect& anchor, int* current,
                   const char* const* items, int count, const char* emptyText, float minPopW,
                   bool defaultShadow, bool onlyOnChange, const char* itemId) {
    bool changed = false;
    const ListLook& L = DropdownListLook();
    const int rows = emptyText ? 1 : std::max(1, count);
    const float s = S(), pad = L.pad * s, rowH = L.rowH * s, pitch = rowH + L.rowGap * s;
    const float popW = std::max(anchor.GetWidth(), minPopW * s);
    const float popH = rowH * rows + (rows > 1 ? L.rowGap * s * (rows - 1) : 0.0f) + pad * 2.0f;
    const float dispH = ImGui::GetIO().DisplaySize.y;
    ImVec2 pos(anchor.Min.x, anchor.Max.y + L.gap * s);
    if (dispH > 0.0f && pos.y + popH > dispH - (defaultShadow ? 8.0f * s : 0.0f))
        pos.y = anchor.Min.y - L.gap * s - popH;
    if (defaultShadow && dispH > 0.0f) {
        const float minY = 8.0f * s;
        pos.y = std::clamp(pos.y, minY, std::max(minY, dispH - popH - 8.0f * s));
    }
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(popW, popH));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    if (ImGui::BeginPopup(popupId, ImGuiWindowFlags_NoBackground |
                                       ImGuiWindowFlags_NoScrollWithMouse |
                                       ImGuiWindowFlags_NoScrollbar)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImRect box(p, ImVec2(p.x + popW, p.y + popH));
        if (L.shadow.w > 0.0f || defaultShadow)
            DropShadow(dl, box, L.radius, L.shadow.w > 0.0f ? L.shadow : ImVec4(0, 0, 0, 0.45f),
                       L.shadow.w > 0.0f ? L.shadowBlur : 18.0f,
                       L.shadow.w > 0.0f ? L.shadowY : 4.0f);
        dl->AddRectFilled(box.Min, box.Max, C(L.bg), L.radius * s);
        if (L.border.w > 0.0f)
            InsideStroke(dl, box, L.radius, C(L.border));
        const float textY = (L.rowH - 18.0f) * 0.5f * s;
        if (emptyText)
            PaintText(dl, L.role, emptyText,
                      ImVec2(box.Min.x + pad + L.textX * s, box.Min.y + pad + textY), 18.0f,
                      C(L.textEmpty));
        for (int i = 0; i < count; ++i) {
            ImRect ir(ImVec2(box.Min.x + pad, box.Min.y + pad + pitch * i),
                      ImVec2(box.Max.x - pad, box.Min.y + pad + pitch * i + rowH));
            ImGui::PushID(i);
            bool ih = false, ihd = false;
            ImGuiID iid = ImGui::GetID(itemId);
            ImGui::ItemAdd(ir, iid);
            if (SafeButtonBehavior(ir, iid, &ih, &ihd)) {
                if (current && (!onlyOnChange || *current != i)) {
                    *current = i;
                    changed = true;
                }
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
            if (ih && defaultShadow)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            const bool sel = current && *current == i;
            if (ih || sel)
                dl->AddRectFilled(ir.Min, ir.Max, C(ih ? L.rowHover : L.rowSelected),
                                  L.rowRadius * s);
            PaintText(dl, L.role, items[i], ImVec2(ir.Min.x + L.textX * s, ir.Min.y + textY),
                      18.0f, C(ih || sel ? L.textSelected : L.text));
        }
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy(ImVec2(popW, popH));
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    return changed;
}
}

bool ChevronButton(const char* idStr, Dir dir, bool disabled, bool fieldFill) {
    return DirButton(idStr, dir, false, disabled, fieldFill, 1.0f);
}

bool ArrowButton(const char* idStr, Dir dir, bool quiet, bool disabled) {
    return DirButton(idStr, dir, quiet, disabled, false, 1.4f);
}

static void FieldChrome(ImDrawList* dl, const ImRect& r) {
    dl->AddRectFilled(r.Min, r.Max, C(theme::bg_field), 4.0f * S());
    InsideStroke(dl, r, 4.0f, C(theme::border_default));
}

bool Dropdown(const char* idStr, int* current, const char* const* items, int count, float w,
              bool disabled, ImTextureID leadingIcon) {
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
    ImGuiID id = ImGui::GetID(idStr);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool hov = false, held = false;
    char popupId[64];
    snprintf(popupId, sizeof(popupId), "##dd%08x", id);
    if (!disabled && SafeButtonBehavior(r, id, &hov, &held) && !ImGui::IsPopupOpen(popupId))
        ImGui::OpenPopup(popupId);
    if (disabled)
        hov = ClaimHover(r, id);
    if (hov && !disabled)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (hov && !ImGui::IsPopupOpen(popupId))
        if (const char* tip = TipFor(idStr))
            ShowTooltip(tip);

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
        const float s = S();
        float textLeft = 12.0f;
        if (leadingIcon) {
            // Kara picture picker rule: 8 px left inset, 20x20 icon, 8 px gap.
            const ImVec2 p0(r.Min.x + 8.0f * s, r.Min.y + 7.0f * s);
            const ImVec2 p1(p0.x + 20.0f * s, p0.y + 20.0f * s);
            dl->AddImageRounded(leadingIcon, p0, p1, ImVec2(0, 0), ImVec2(1, 1),
                                C(ImVec4(1, 1, 1, 1)), 4.0f * s);
            textLeft = 36.0f;
        }
        dl->PushClipRect(r.Min, ImVec2(r.Max.x - 28.0f * s, r.Max.y), true);
        PaintText(dl, Role::BodyMedium, value, ImVec2(r.Min.x + textLeft * s, r.Min.y + 8.0f * s),
                  18.0f, C(disabled ? theme::text_dim : theme::text_primary));
        dl->PopClipRect();
        Stroke(dl, ImVec2(r.Max.x - 20.0f * s, r.Min.y + 15.0f * s),
               {ImVec2(0, 0), ImVec2(4, 4), ImVec2(8, 0)}, 1.4f,
               C(disabled ? theme::icon_disabled : theme::text_muted));
    }

    return DrawListPopup(popupId, r, current, listItems, listCount, emptyText, 0.0f, false, false,
                         "##item");
}

void Field(const char* value, float w, bool disabled) {
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
    ImGui::ItemAdd(r, 0);
    AlphaScope dim(disabled);
    ImDrawList* dl = DL();
    FieldChrome(dl, r);
    dl->PushClipRect(r.Min, r.Max, true);
    PaintText(dl, Role::BodyMedium, value, ImVec2(r.Min.x + 12.0f * S(), r.Min.y + 8.0f * S()),
              18.0f, C(disabled ? theme::text_dim : theme::text_primary));
    dl->PopClipRect();
}

bool InputField(const char* idStr, char* buf, int bufSize, float w) {
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
    FieldChrome(DL(), r);
    ImFont* f = fonts::Get(Role::BodyMedium);
    const float previous_scale = ImGui::GetCurrentWindow()->FontWindowScale;
    ImGui::SetWindowFontScale(ExactWindowFontScale(f, fonts::PixelSize(Role::BodyMedium) * S()));
    float lineTop =
        std::round(r.Min.y + (8.0f + fonts::BaselineOffset(Role::BodyMedium, 18.0f)) * S()) -
        std::round(f->Ascent * (fonts::PixelSize(Role::BodyMedium) * S() / f->FontSize));
    ImGui::PushFont(f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(13.0f * S(), lineTop - r.Min.y));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f * S());
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, theme::text_primary);
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, theme::accent_default);
    ImGui::SetCursorScreenPos(r.Min);
    ImGui::SetNextItemWidth(r.GetWidth());
    bool changed = ImGui::InputText(idStr, buf, (size_t)bufSize);
    if (ImGui::IsItemActive())
        InsideStroke(DL(), r, 4.0f, C(theme::accent_default));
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
    ImRect r = Place(std::ceil(20.0f + tw), 18.0f);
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
        dl->AddRectFilled(box.Min, box.Max, C(theme::button_default), 4.0f * s);
        InsideStroke(dl, box, 4.0f, C(theme::check_on_rim));
        Stroke(dl, ImVec2(box.Min.x + 3.0f * s, box.Min.y + 4.0f * s),
               {ImVec2(0, 2), ImVec2(2, 4), ImVec2(6, 0)}, 1.2f, C(theme::text_primary), false);
    } else {
        dl->AddRectFilled(box.Min, box.Max, C(theme::bg_field_soft), 4.0f * s);
        InsideStroke(dl, box, 4.0f, C(disabled ? theme::border_default : theme::check_rim));
    }
    DrawRange(dl, Role::Body, label, end, ImVec2(r.Min.x + 20.0f * s, r.Min.y), 18.0f,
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
    const HoverPress hp = HoverT(id, hov, held);
    const ImVec4 rest_ink = *open ? theme::text_primary : theme::text_muted;
    const ImVec4 hover_ink =
        *open ? theme::Mix(theme::text_primary, ImVec4(1.0f, 1.0f, 1.0f, 1.0f), 0.25f)
              : theme::Mix(theme::text_muted, ImVec4(1.0f, 1.0f, 1.0f, 1.0f), 0.35f);
    const ImVec4 hover_boost = theme::Mix(rest_ink, hover_ink, hp.hover);
    ImU32 chev = C(hover_boost);
    ImVec2 box(r.Min.x, r.Min.y + 5.0f * s);
    if (*open)
        Stroke(dl, ImVec2(box.x + 1.5f * s, box.y + 3.0f * s),
               {ImVec2(0, 0), ImVec2(2.5f, 2.5f), ImVec2(5, 0)}, 1.4f, chev);
    else
        Stroke(dl, ImVec2(box.x + 3.0f * s, box.y + 1.5f * s),
               {ImVec2(0, 0), ImVec2(2.5f, 2.5f), ImVec2(0, 5)}, 1.4f, chev);
    DrawRange(dl, role, label, end, ImVec2(r.Min.x + 14.0f * s, r.Min.y), 18.0f, C(hover_boost));
    return toggled;
}
}

bool Disclosure(const char* label, bool* open) { return DisclosureRow(label, open, Role::Body); }

bool SectionDisclosure(const char* label, bool* open, float hit_width, float pad_top,
                       float pad_bottom, const char* summary) {
    const char* end = ImGui::FindRenderedTextEnd(label);
    const float w = (hit_width == HUG || hit_width == 0.0f) ? 0.0f : hit_width;
    ImRect r = Place(w, 24.0f);
    const float s = S();
    ImRect hit_r = r;
    if (pad_top > 0.0f || pad_bottom > 0.0f) {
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
    const HoverPress hp = HoverT(id, hov, held);
    ImDrawList* dl = DL();
    const ImVec4 titleCol = *open ? theme::text_primary
                                  : theme::Mix(theme::text_muted, theme::text_primary, hp.hover);
    DrawRange(dl, Role::Title, label, end, ImVec2(r.Min.x, r.Min.y + 3.0f * s), 18.0f, C(titleCol));
    const float boxSz = 24.0f * s;
    const ImRect cbox(ImVec2(r.Max.x - boxSz, r.Min.y), ImVec2(r.Max.x, r.Min.y + boxSz));
    if (summary && summary[0]) {
        const float sw = TextWidth(summary, Role::Small) * s;
        PaintText(dl, Role::Small, summary,
                  ImVec2(cbox.Min.x - 8.0f * s - sw, r.Min.y + 5.0f * s), 14.0f,
                  C(theme::text_dim));
    }
    const float boxAlpha = *open ? std::max(hp.hover, hp.press) : 1.0f;
    if (boxAlpha > 0.01f) {
        ImVec4 bg = theme::Mix(theme::button_default, theme::button_hover, hp.hover);
        bg.w *= boxAlpha;
        dl->AddRectFilled(cbox.Min, cbox.Max, C(bg), 4.0f * s);
        ImVec4 ic = theme::text_primary;
        ic.w *= boxAlpha;
        if (*open)
            Stroke(dl, ImVec2(cbox.Min.x + 8.0f * s, cbox.Min.y + 10.0f * s),
                   {ImVec2(0, 0), ImVec2(4, 4), ImVec2(8, 0)}, 1.4f, C(ic));
        else
            Stroke(dl, ImVec2(cbox.Min.x + 10.0f * s, cbox.Min.y + 8.0f * s),
                   {ImVec2(0, 0), ImVec2(4, 4), ImVec2(0, 8)}, 1.4f, C(ic));
    }
    return toggled;
}

bool Tab(const char* label, bool selected, float w, bool disabled) {
    const char* end = ImGui::FindRenderedTextEnd(label);
    float tw = WidthRange(label, end, Role::Body);
    if (w == HUG)
        w = std::ceil(tw + 26.0f);
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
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
    const HoverPress hp = HoverT(id, !disabled && hov, !disabled && held);
    ImDrawList* dl = DL();
    if (selected && !disabled)
        dl->AddRectFilled(r.Min, r.Max, C(theme::button_default), 4.0f * S());
    const float tx = std::floor(r.Min.x + (r.GetWidth() - tw * S()) * 0.5f);
    const ImVec4 text = disabled ? theme::text_dim
                        : selected ? theme::text_primary
                                   : theme::Mix(theme::text_muted, theme::text_hover, hp.hover);
    DrawRange(dl, Role::Body, label, end, ImVec2(tx, r.Min.y + 8.0f * S()), 18.0f, C(text));
    return pressed;
}

void ShortcutChip(const char* keys, float w) {
    float tw = TextWidth(keys, Role::Chip);
    if (w == HUG)
        w = std::ceil(tw + 16.0f);
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
    ImGui::ItemAdd(r, 0);
    ImDrawList* dl = DL();
    dl->AddRectFilled(r.Min, r.Max, C(theme::bg_field), 4.0f * S());
    InsideStroke(dl, r, 4.0f, C(theme::border_chip));
    float x = r.Min.x + (r.GetWidth() - tw * S()) * 0.5f;
    PaintText(dl, Role::Chip, keys, ImVec2(x, r.Min.y + 10.0f * S()), 14.0f, C(theme::text_muted));
    if (const char* tip = TipFor(keys))
        if (HoverRect(r))
            ShowTooltip(tip);
}

namespace {
int StepperArrows(ImDrawList* dl, const ImRect& r, float divX, const char* idStr, bool pDis,
                  bool nDis, int nextVal, bool* outOpenDd = nullptr, ImRect* outDdRect = nullptr,
                  bool ddDisabled = false) {
    const float s = S();
    const ImRect prevRect(ImVec2(divX + 2.0f * s, r.Min.y + 3.0f * s),
                          ImVec2(divX + 30.0f * s, r.Max.y - 3.0f * s));
    const ImRect nextRect(ImVec2(divX + 30.0f * s, r.Min.y + 3.0f * s),
                          ImVec2(divX + 58.0f * s, r.Max.y - 3.0f * s));
    int result = 0;
    ImGui::PushID(idStr);
    if (outOpenDd && outDdRect) {
        ImGuiID ddId = ImGui::GetID("dd");
        bool ddHov = false, ddHeld = false;
        if (ImGui::ItemAdd(*outDdRect, ddId)) {
            if (!ddDisabled && SafeButtonBehavior(*outDdRect, ddId, &ddHov, &ddHeld))
                *outOpenDd = true;
            if (ddDisabled)
                ddHov = ClaimHover(*outDdRect, ddId);
            if (ddHov && !ddDisabled)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
    }
    auto hit_arrow = [&](const char* key, const ImRect& ar, bool dis, int code, bool& hov,
                         bool& held) -> ImGuiID {
        ImGuiID aid = ImGui::GetID(key);
        if (ImGui::ItemAdd(ar, aid)) {
            if (!dis && SafeButtonBehavior(ar, aid, &hov, &held))
                result = code;
            if (hov && !dis)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        return aid;
    };
    bool pHov = false, pHeld = false, nHov = false, nHeld = false;
    const ImGuiID prevId = hit_arrow("prev", prevRect, pDis, -1, pHov, pHeld);
    const ImGuiID nextId = hit_arrow("next", nextRect, nDis, nextVal, nHov, nHeld);
    ImGui::PopID();
    auto paint_arrow = [&](ImGuiID aid, const ImRect& ar, bool dis, bool hov, bool held,
                           bool isPrev) {
        const HoverPress hp = HoverT(aid, !dis && hov, !dis && held);
        if (hp.hover > 0.01f || hp.press > 0.01f) {
            ImVec4 bg = theme::Mix(theme::button_default, theme::button_pressed, hp.press);
            bg.w *= std::max(hp.hover, hp.press);
            dl->AddRectFilled(ar.Min, ar.Max, C(bg), 4.0f * s);
        }
        const ImVec4 col = dis ? theme::icon_disabled
                               : theme::Mix(theme::text_muted, theme::text_primary, hp.hover);
        if (isPrev)
            Stroke(dl, ImVec2(ar.Min.x + 12.0f * s, ar.Min.y + 10.0f * s),
                   {ImVec2(4, 0), ImVec2(0, 4), ImVec2(4, 8)}, 1.3f, C(col));
        else
            Stroke(dl, ImVec2(ar.Min.x + 12.0f * s, ar.Min.y + 10.0f * s),
                   {ImVec2(0, 0), ImVec2(4, 4), ImVec2(0, 8)}, 1.3f, C(col));
    };
    paint_arrow(prevId, prevRect, pDis, pHov, pHeld, true);
    paint_arrow(nextId, nextRect, nDis, nHov, nHeld, false);
    return result;
}
}

int JoinedStepper(const char* idStr, int* current, const char* const* items, int count, float w,
                  bool disabled, ImTextureID leadingIcon, bool prevDisabled, bool nextDisabled) {
    const float s = S();
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
    ImGuiID baseId = ImGui::GetID(idStr);
    ImRect ddRect(r.Min, ImVec2(r.Max.x - 60.0f * s, r.Max.y));
    const float divX = std::round(ddRect.Max.x);
    ImDrawList* dl = DL();
    char popupId[64];
    snprintf(popupId, sizeof(popupId), "##jsdd%08x", baseId);
    bool open_dd = false;
    int result = 0;
    {
        AlphaScope dim(disabled);
        FieldChrome(dl, r);
        dl->AddLine(ImVec2(divX, r.Min.y + 1.0f * s), ImVec2(divX, r.Max.y - 1.0f * s),
                    C(theme::border_default), std::max(1.0f, std::round(s)));
        result = StepperArrows(dl, r, divX, idStr, disabled || prevDisabled || count <= 1,
                               disabled || nextDisabled || count <= 1, 2, &open_dd, &ddRect,
                               disabled);
        const char* value = (current && *current >= 0 && *current < count) ? items[*current] : "";
        float textLeft = 12.0f;
        if (leadingIcon) {
            const ImVec2 p0(ddRect.Min.x + 8.0f * s, ddRect.Min.y + 7.0f * s);
            dl->AddImageRounded(leadingIcon, p0, ImVec2(p0.x + 20.0f * s, p0.y + 20.0f * s),
                                ImVec2(0, 0), ImVec2(1, 1), C(ImVec4(1, 1, 1, 1)), 4.0f * s);
            textLeft = 36.0f;
        }
        dl->PushClipRect(ddRect.Min, ImVec2(ddRect.Max.x - 24.0f * s, ddRect.Max.y), true);
        PaintText(dl, Role::BodyMedium, value,
                  ImVec2(ddRect.Min.x + textLeft * s, ddRect.Min.y + 8.0f * s), 18.0f,
                  C(disabled ? theme::text_dim : theme::text_primary));
        dl->PopClipRect();
        Stroke(dl, ImVec2(ddRect.Max.x - 16.0f * s, ddRect.Min.y + 15.0f * s),
               {ImVec2(0, 0), ImVec2(4, 4), ImVec2(8, 0)}, 1.4f,
               C(disabled ? theme::icon_disabled : theme::text_muted));
    }
    if (open_dd && !ImGui::IsPopupOpen(popupId))
        ImGui::OpenPopup(popupId);
    if (DrawListPopup(popupId, r, current, items, count, nullptr, 160.0f, true, true, "##jitem"))
        result = 1;
    return result;
}

namespace {
void PushPopupMenuStyle(float s) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(std::round(8.0f * s), std::round(6.0f * s)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(std::round(10.0f * s), std::round(5.0f * s)));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(std::round(8.0f * s), std::round(4.0f * s)));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 5.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 8.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, std::max(1.0f, std::round(s)));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, theme::bg_surface);
    ImGui::PushStyleColor(ImGuiCol_Border, theme::border_default);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, theme::bg_rail_selected);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, theme::button_pressed);
    ImGui::PushStyleColor(ImGuiCol_Separator, theme::border_soft);
    ImGui::PushStyleColor(ImGuiCol_Text, theme::text_primary);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, theme::text_dim);
}
bool FinishPopupMenu(bool open, float s) {
    if (open) {
        ImFont* f = fonts::Get(Role::Body);
        ImGui::PushFont(f);
        ImGui::SetWindowFontScale(ExactWindowFontScale(f, fonts::PixelSize(Role::Body) * s));
    } else {
        ImGui::PopStyleColor(7);
        ImGui::PopStyleVar(6);
    }
    return open;
}
}

bool BeginPopupMenu(const char* id, ImGuiWindowFlags flags) {
    const float s = S();
    PushPopupMenuStyle(s);
    return FinishPopupMenu(ImGui::BeginPopup(id, flags), s);
}

bool BeginPopupContextMenu(const char* id, ImGuiPopupFlags popup_flags) {
    const float s = S();
    PushPopupMenuStyle(s);
    return FinishPopupMenu(ImGui::BeginPopupContextItem(id, popup_flags), s);
}

void EndPopupMenu() {
    ImGui::PopFont();
    ImGui::EndPopup();
    ImGui::PopStyleColor(7);
    ImGui::PopStyleVar(6);
}

int JoinedTextStepper(const char* idStr, const char* text, float w, bool disabled,
                      bool prevDisabled, bool nextDisabled) {
    const float s = S();
    if (w == HUG)
        w = std::ceil(TextWidth(text ? text : "", Role::BodyMedium) + 24.0f + 60.0f);
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
    const float divX = std::round(r.Max.x - 60.0f * s);
    ImDrawList* dl = DL();
    AlphaScope dim(disabled);
    FieldChrome(dl, r);
    dl->AddLine(ImVec2(divX, r.Min.y + 1.0f * s), ImVec2(divX, r.Max.y - 1.0f * s),
                C(theme::border_default), std::max(1.0f, std::round(s)));
    dl->PushClipRect(r.Min, ImVec2(divX - 4.0f * s, r.Max.y), true);
    PaintText(dl, Role::BodyMedium, text ? text : "",
              ImVec2(r.Min.x + 12.0f * s, r.Min.y + 8.0f * s), 18.0f,
              C(disabled ? theme::text_dim : theme::text_primary));
    dl->PopClipRect();
    return StepperArrows(dl, r, divX, idStr, disabled || prevDisabled, disabled || nextDisabled, 1);
}

bool Segmented(const char* idStr, int* current, const char* const* labels, int count, float w,
               bool disabled) {
    if (!labels || count <= 0)
        return false;
    const float s = S();
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
    ImDrawList* dl = DL();
    AlphaScope dim(disabled);
    dl->AddRectFilled(r.Min, r.Max, C(theme::bg_field), 6.0f * s);
    InsideStroke(dl, r, 6.0f, C(theme::border_chip));
    const float pad = 3.0f * s;
    const float gap = 2.0f * s;
    const float innerW = std::max(1.0f, r.GetWidth() - pad * 2.0f - gap * std::max(0, count - 1));
    float textW[16]{};
    float cellW[16]{};
    float cellX[16]{};
    const int n = std::min(count, 16);
    float sumText = 0.0f;
    for (int i = 0; i < n; ++i) {
        textW[i] = std::ceil(TextWidth(labels[i], Role::Body) * s);
        sumText += textW[i];
    }
    const float padEach = std::max(4.0f * s, (innerW - sumText) / float(n));
    float sumFinal = 0.0f;
    for (int i = 0; i < n; ++i) {
        cellW[i] = textW[i] + padEach;
        sumFinal += cellW[i];
    }
    if (sumFinal > innerW) {
        const float scaleDown = innerW / std::max(1.0f, sumFinal);
        for (int i = 0; i < n; ++i)
            cellW[i] *= scaleDown;
    }
    float runX = r.Min.x + pad;
    for (int i = 0; i < n; ++i) {
        cellX[i] = runX;
        runX += cellW[i] + gap;
    }
    bool changed = false;
    ImGui::PushID(idStr);
    ImGuiStorage* st = ImGui::GetStateStorage();
    ImGuiID thumbKey = ImGui::GetID("##thumb_off_x");
    ImGuiID thumbWKey = ImGui::GetID("##thumb_w");
    const int active = (current && *current >= 0 && *current < n) ? *current : 0;
    const float targetOffX = cellX[active] - r.Min.x;
    const float targetW = cellW[active];
    float thumbOffX = st->GetFloat(thumbKey, targetOffX);
    float thumbW = st->GetFloat(thumbWKey, targetW);
    if (thumbOffX < 0.0f || thumbOffX > r.GetWidth() || thumbW <= 1.0f) {
        thumbOffX = targetOffX;
        thumbW = targetW;
    }
    const float dt = std::min(ImGui::GetIO().DeltaTime, 0.05f);
    const float kLerp = 1.0f - std::exp(-dt * 28.0f);
    thumbOffX += (targetOffX - thumbOffX) * kLerp;
    thumbW += (targetW - thumbW) * kLerp;
    if (std::abs(targetOffX - thumbOffX) < 0.3f)
        thumbOffX = targetOffX;
    if (std::abs(targetW - thumbW) < 0.3f)
        thumbW = targetW;
    st->SetFloat(thumbKey, thumbOffX);
    st->SetFloat(thumbWKey, thumbW);
    dl->AddRectFilled(ImVec2(r.Min.x + thumbOffX, r.Min.y + pad),
                      ImVec2(r.Min.x + thumbOffX + thumbW, r.Max.y - pad),
                      C(theme::button_default), 4.0f * s);
    for (int i = 0; i < n; ++i) {
        const ImRect cell(ImVec2(cellX[i], r.Min.y + pad),
                          ImVec2(cellX[i] + cellW[i], r.Max.y - pad));
        ImGuiID cid = ImGui::GetID(i);
        bool hov = false, held = false;
        if (ImGui::ItemAdd(cell, cid)) {
            if (!disabled && SafeButtonBehavior(cell, cid, &hov, &held)) {
                if (current && *current != i) {
                    *current = i;
                    changed = true;
                }
            }
            if (hov && !disabled)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        const HoverPress hp = HoverT(cid, !disabled && hov, !disabled && held);
        const bool sel = (i == active);
        const ImVec4 ink = disabled ? theme::text_dim
                           : sel ? theme::text_primary
                                 : theme::Mix(theme::text_muted, theme::text_hover, hp.hover);
        const float tw = TextWidth(labels[i], Role::Body) * s;
        PaintText(dl, Role::Body, labels[i],
                  ImVec2(std::floor(cell.Min.x + (cell.GetWidth() - tw) * 0.5f),
                         cell.Min.y + (cell.GetHeight() - 18.0f * s) * 0.5f),
                  18.0f, C(ink));
    }
    ImGui::PopID();
    return changed;
}

bool UnderlineTabs(const char* idStr, int* current, const char* const* labels, int count,
                   float gap) {
    if (!labels || count <= 0)
        return false;
    const float s = S();
    ImRect r = Place(0.0f, 26.0f);
    ImDrawList* dl = DL();
    dl->AddLine(ImVec2(r.Min.x, r.Max.y - 1.0f), ImVec2(r.Max.x, r.Max.y - 1.0f),
                C(theme::border_default), std::max(1.0f, std::round(s)));
    bool changed = false;
    const int active = (current && *current >= 0 && *current < count) ? *current : 0;
    float x = r.Min.x;
    ImGui::PushID(idStr);
    for (int i = 0; i < count; ++i) {
        const float tw = std::ceil(TextWidth(labels[i], Role::Body) * s);
        const ImRect cell(ImVec2(x, r.Min.y), ImVec2(x + tw, r.Max.y));
        ImGuiID cid = ImGui::GetID(i);
        bool hov = false, held = false;
        if (ImGui::ItemAdd(cell, cid)) {
            if (SafeButtonBehavior(cell, cid, &hov, &held) && current && *current != i) {
                *current = i;
                changed = true;
            }
            if (hov)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        const HoverPress hp = HoverT(cid, hov, held);
        const bool sel = (i == active);
        const ImVec4 ink = sel ? theme::text_primary
                               : theme::Mix(theme::text_muted, theme::text_hover, hp.hover);
        PaintText(dl, Role::Body, labels[i], ImVec2(x, r.Min.y + 2.0f * s), 18.0f, C(ink));
        if (sel) {
            dl->AddRectFilled(ImVec2(x, r.Max.y - 2.0f * s), ImVec2(x + tw, r.Max.y),
                              C(theme::text_primary), 1.0f * s);
        }
        x += tw + gap * s;
    }
    ImGui::PopID();
    return changed;
}

bool BeginListWell(const char* idStr, float w, float h) {
    const float s = S();
    ImRect r = Place(w, h);
    ImDrawList* dl = DL();
    dl->AddRectFilled(r.Min, r.Max, C(theme::bg_field_soft), 4.0f * s);
    InsideStroke(dl, r, 4.0f, C(theme::border_default));
    ImGui::SetCursorScreenPos(ImVec2(r.Min.x + 1.0f * s, r.Min.y + 1.0f * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, theme::border_default);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, theme::button_hover);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, theme::text_muted);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, std::max(2.0f, 3.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    const ImVec2 inner(std::max(1.0f, r.GetWidth() - 2.0f * s),
                       std::max(1.0f, r.GetHeight() - 2.0f * s));
    return ImGui::BeginChild(idStr, inner, false, ImGuiWindowFlags_AlwaysUseWindowPadding);
}

void EndListWell() {
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(5);
}

bool ListRow(const char* idStr, const char* primary, const char* secondary, const char* trailing,
             bool selected, float rowHeight, ImTextureID leadingIcon, bool* outHovered,
             ImRect* outRect) {
    const float s = S();
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = std::round(rowHeight * s);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImRect r(p, ImVec2(p.x + w, p.y + h));
    if (outRect)
        *outRect = r;
    const bool clicked = ImGui::InvisibleButton(idStr, ImVec2(std::max(1.0f, w), h));
    const bool hov = ImGui::IsItemHovered();
    if (outHovered)
        *outHovered = hov;
    if (hov)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (selected)
        dl->AddRectFilled(r.Min, r.Max, C(theme::list_selected));
    else if (hov)
        dl->AddRectFilled(r.Min, r.Max, C(theme::list_hover));
    dl->AddLine(ImVec2(r.Min.x, r.Max.y - 1.0f), ImVec2(r.Max.x, r.Max.y - 1.0f),
                C(theme::border_default), std::max(1.0f, std::round(s)));
    float left = r.Min.x + 8.0f * s;
    if (leadingIcon) {
        const float ico = 22.0f * s;
        const float iy = r.Min.y + (h - ico) * 0.5f;
        dl->AddImageRounded(leadingIcon, ImVec2(left, iy), ImVec2(left + ico, iy + ico),
                            ImVec2(0, 0), ImVec2(1, 1), C(ImVec4(1, 1, 1, 1)), 11.0f * s);
        left += ico + 8.0f * s;
    }
    float right = r.Max.x - 8.0f * s;
    if (trailing && trailing[0]) {
        const float tw = TextWidth(trailing, Role::Small) * s;
        PaintText(dl, Role::Small, trailing, ImVec2(right - tw, r.Min.y + (h - 14.0f * s) * 0.5f),
                  14.0f, C(theme::text_dim));
        right -= tw + 8.0f * s;
    }
    dl->PushClipRect(ImVec2(left, r.Min.y), ImVec2(std::max(left + 4.0f, right), r.Max.y), true);
    const ImVec4 pCol = (selected || hov) ? theme::text_primary : theme::text_muted;
    if (secondary && secondary[0]) {
        PaintText(dl, Role::Body, primary ? primary : "", ImVec2(left, r.Min.y + 7.0f * s), 18.0f,
                  C(pCol));
        PaintText(dl, Role::Small, secondary, ImVec2(left, r.Min.y + 26.0f * s), 14.0f,
                  C(theme::text_dim));
    } else {
        PaintText(dl, Role::Body, primary ? primary : "",
                  ImVec2(left, r.Min.y + (h - 18.0f * s) * 0.5f), 18.0f, C(pCol));
    }
    dl->PopClipRect();
    return clicked;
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
    bool hov = ClaimHover(r, id);
    PaintInfoGlyph(DL(), r.Min, 13.0f, false, HoverT(id, hov, false).hover);
    if (hov && tooltip)
        ShowTooltip(tooltip);
}

void PaintInfinity(ImDrawList* dl, ImVec2 centre, float width, ImU32 col, float thickness) {
    if (!dl || !(width > 0.0f))
        return;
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
    const bool hov = ClaimHover(r, gid);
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
}

bool LastHelpCard(ImRect* out) {
    if (HelpCardFrame() != ImGui::GetFrameCount() || HelpCardRect().GetWidth() <= 0.0f)
        return false;
    if (out)
        *out = HelpCardRect();
    return true;
}

namespace {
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
                    dl->AddRectFilled(a, b, C(theme::Rgb(0x0E0E0E)), r);
                    dl->AddRectFilled(a, ImVec2(b.x, b.y - t), C(theme::Rgb(0x242428)), r);
                    dl->AddRect(a, b, C(theme::Rgb(0x3A3A40)), r, 0, t);
                    dl->AddLine(ImVec2(a.x + r, a.y + t), ImVec2(b.x - r, a.y + t),
                                C(theme::Rgb(0xFFFFFF, 0.06f)), t);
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
}

namespace {
ImTextureID gHelpBackdrop = 0, gHelpEmblem = 0;
HeroPortraitFn gHeroPortraitFn = nullptr;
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
}

void SetHelpCardArt(ImTextureID backdrop, ImTextureID emblem) {
    gHelpBackdrop = backdrop;
    gHelpEmblem = emblem;
}

void SetHeroPortraitProvider(HeroPortraitFn fn) {
    gHeroPortraitFn = fn;
}

ImTextureID HeroPortraitTexture(const char* model_path) noexcept {
    if (!gHeroPortraitFn || !model_path || !*model_path)
        return 0;
    return gHeroPortraitFn(model_path);
}

void ShowHelpCard(const char* title, const HelpSection* sections, int count,
                  const ImRect& anchor) {
    if (!sections || count <= 0)
        return;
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
        DropShadow(dl, box, kRadius, ImVec4(0, 0, 0, 0.50f), 30.0f, 10.0f);
        DropShadow(dl, box, kRadius, ImVec4(0, 0, 0, 0.35f), 8.0f, 2.0f);
        dl->AddRectFilled(box.Min, box.Max, C(theme::Rgb(0x17171A, 0.98f)), rr);
        if (gHelpBackdrop) {
            constexpr float kArtAspect = 1010.0f / 162.0f;
            const float aspect = size.x / ImMax(1.0f, size.y);
            const float u = ImMin(1.0f, aspect / kArtAspect);
            dl->AddImageRounded(gHelpBackdrop, box.Min, box.Max, ImVec2(0.0f, 0.0f),
                                ImVec2(u, 1.0f), C(ImVec4(1, 1, 1, 0.25f)), rr);
        }
        {
            const int first = dl->VtxBuffer.Size;
            dl->AddRectFilled(box.Min, box.Max, IM_COL32_WHITE, rr);
            ShadeVertical(dl, first, box.Min.y, box.Max.y, ImVec4(0.0f, 0.0f, 0.0f, 0.04f),
                          ImVec4(0.0f, 0.0f, 0.0f, 0.28f));
        }
        if (gHelpEmblem) {
            const float e = std::round(ImMin(size.y * 0.72f, size.x * 0.48f));
            const ImVec2 e0(box.Max.x - e, box.Max.y - e);
            dl->AddImageRounded(gHelpEmblem, e0, box.Max, ImVec2(0.339f, 0.0f),
                                ImVec2(0.661f, 1.0f), C(ImVec4(1, 1, 1, 0.32f)), rr,
                                ImDrawFlags_RoundCornersBottomRight);
        }
        const ImVec2 ia(box.Min.x + t * 0.5f, box.Min.y + t * 0.5f);
        const ImVec2 ib(box.Max.x - t * 0.5f, box.Max.y - t * 0.5f);
        dl->AddRect(ia, ib, C(theme::border_default), ImMax(0.0f, rr - t * 0.5f), 0, t);
        float top = kPad;
        if (title) {
            PaintText(dl, Role::Title, title, ImVec2(p.x + kPad * s, p.y + top * s), kTitle,
                      C(theme::text_primary));
            const float pillH = 18.0f;
            const ImVec2 c1(std::round(p.x + size.x - kPad * s),
                            std::round(p.y + (top + (kTitle - pillH) * 0.5f + pillH) * s));
            const ImVec2 c0(std::round(c1.x - captionW * s), std::round(c1.y - pillH * s));
            dl->AddRectFilled(c0, c1, C(theme::Rgb(0xFFFFFF, 0.05f)), pillH * 0.5f * s);
            dl->AddRect(ImVec2(c0.x + t * 0.5f, c0.y + t * 0.5f),
                        ImVec2(c1.x - t * 0.5f, c1.y - t * 0.5f), C(theme::border_default),
                        pillH * 0.5f * s, 0, t);
            PaintText(dl, Role::Small, kCaption, ImVec2(c0.x + 8.0f * s, c0.y + 2.0f * s), 14,
                      C(theme::text_muted));
            top += kTitle + kTitleGap * 0.5f;
            const float hy = std::round(p.y + top * s);
            const float hx0 = p.x + kPad * s, hx1 = p.x + size.x - kPad * s;
            dl->AddRectFilled(ImVec2(hx0, hy), ImVec2(hx1, hy + t), C(theme::border_default));
            top += kTitleGap * 0.5f;
        }
        const ImU32 subFill = C(theme::Rgb(0x0E0E0E, 0.80f));
        const ImU32 subEdge = C(theme::border_default);
        const ImU32 headInk = C(theme::text_hover);
        const ImU32 pipInk = C(theme::text_dim);
        const ImU32 actionInk = C(theme::text_muted);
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
    if (disp.x > 0.0f)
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
        if (pend == para && next) {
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
    while (!lines.empty() && lines.back().b == lines.back().e)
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
    return ImVec2(std::ceil(maxW + 20.0f * s), std::round((h + 12.0f) * s));
}
ImRect& TooltipRect() {
    static ImRect rect(0, 0, 0, 0);
    return rect;
}
int& TooltipFrame() {
    static int frame = -1;
    return frame;
}
struct TooltipRuntime {
    std::uint64_t key = 0;
    int last_req_frame = -10;
    int last_shown_frame = -10;
    double hover_start = 0.0;
    double warm_until = 0.0;
    ImRect latched_anchor{};
    bool has_latched = false;
};
TooltipRuntime& TooltipRt() {
    static TooltipRuntime rt;
    return rt;
}
std::uint64_t TooltipHash(const char* text) noexcept {
    std::uint64_t h = 14695981039346656037ull;
    if (!text)
        return h;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
        h ^= *p;
        h *= 1099511628211ull;
    }
    return h;
}
ImVec2 PlaceAnchoredTooltip(const ImRect& anchor, ImVec2 size, ImVec2 disp, float s) {
    const float margin = 8.0f * s;
    const float gap = 6.0f * s;
    float x = std::round((anchor.Min.x + anchor.Max.x - size.x) * 0.5f);
    float y = std::round(anchor.Min.y - gap - size.y);
    if (y < margin) {
        const float below = std::round(anchor.Max.y + gap);
        if (disp.y <= 0.0f || below + size.y <= disp.y - margin)
            y = below;
    }
    if (disp.x > 0.0f) {
        if (size.x + 2.0f * margin <= disp.x)
            x = ImClamp(x, margin, disp.x - size.x - margin);
        else
            x = ImMax(0.0f, ImMin(x, disp.x - size.x));
    }
    if (disp.y > 0.0f) {
        if (size.y + 2.0f * margin <= disp.y)
            y = ImClamp(y, margin, disp.y - size.y - margin);
        else
            y = ImMax(0.0f, ImMin(y, disp.y - size.y));
    }
    return ImVec2(x, y);
}
void ShowTooltipImpl(const char* text, const ImRect* explicit_anchor, bool immediate) {
    if (!text || !*text)
        return;
    const float s = S();
    std::vector<TooltipLine> lines;
    const float maxW = LayoutTooltip(text, lines);
    if (lines.empty())
        return;
    const ImVec2 size = TooltipBox(maxW, lines);
    const TooltipLook& look = Tooltips();
    const ImGuiIO& io = ImGui::GetIO();
    const int frame = ImGui::GetFrameCount();
    TooltipRuntime& rt = TooltipRt();
    const bool use_delay = !immediate && !look.atOffset && look.hoverDelay > 0.0f;
    float alpha = 1.0f;
    float rise_y = 0.0f;
    if (use_delay) {
        if (ImGui::IsMouseDown(0) || ImGui::IsMouseDown(1) || ImGui::IsMouseDown(2)) {
            rt.has_latched = false;
            rt.last_req_frame = -10;
            return;
        }
        const double now = ImGui::GetTime();
        const std::uint64_t key = TooltipHash(text);
        const bool continued = (rt.last_req_frame == frame - 1 || rt.last_req_frame == frame);
        if (!continued || key != rt.key) {
            const bool warm = now <= rt.warm_until && (frame - rt.last_shown_frame) <= 20;
            rt.key = key;
            rt.hover_start = warm ? (now - double(look.hoverDelay)) : now;
            rt.has_latched = false;
        }
        rt.last_req_frame = frame;
        const double elapsed = now - rt.hover_start;
        if (elapsed < double(look.hoverDelay))
            return;
        rt.last_shown_frame = frame;
        rt.warm_until = now + double(look.warmGrace);
        const float t_in = ImClamp(float((elapsed - double(look.hoverDelay)) / 0.12), 0.0f, 1.0f);
        const float ease = 1.0f - (1.0f - t_in) * (1.0f - t_in);
        alpha = ease;
        rise_y = (1.0f - ease) * 3.0f * s;
    }

    ImVec2 pos;
    if (look.atOffset) {
        pos = PlaceTooltip(io.MousePos, size, io.DisplaySize);
    } else {
        ImRect anchor;
        if (explicit_anchor && explicit_anchor->GetWidth() > 0.0f &&
            explicit_anchor->GetHeight() > 0.0f) {
            anchor = *explicit_anchor;
        } else if (!immediate && use_delay && rt.has_latched) {
            anchor = rt.latched_anchor;
        } else {
            const ImVec2 imin = ImGui::GetItemRectMin();
            const ImVec2 imax = ImGui::GetItemRectMax();
            const float pad = 4.0f * s;
            const bool mouse_on_item =
                !immediate && (imax.x > imin.x) && (imax.y > imin.y) &&
                io.MousePos.x >= imin.x - pad && io.MousePos.x <= imax.x + pad &&
                io.MousePos.y >= imin.y - pad && io.MousePos.y <= imax.y + pad;
            if (mouse_on_item) {
                anchor = ImRect(imin, imax);
            } else {
                const float r = 8.0f * s;
                anchor = ImRect(ImVec2(io.MousePos.x, io.MousePos.y - r),
                                ImVec2(io.MousePos.x, io.MousePos.y + r));
            }
            if (!immediate && use_delay) {
                rt.latched_anchor = anchor;
                rt.has_latched = true;
            }
        }
        pos = PlaceAnchoredTooltip(anchor, size, io.DisplaySize, s);
    }
    const ImVec2 drawn_pos(pos.x, std::round(pos.y + rise_y));
    ImGui::SetNextWindowPos(drawn_pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    const ImGuiWindowFlags tip_flags =
        ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
        ImGuiWindowFlags_NoFocusOnAppearing;
    if (ImGui::Begin("##Tooltip_kara", nullptr, tip_flags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetWindowPos();
        const ImRect box(p, ImVec2(p.x + size.x, p.y + size.y));
        auto mul_alpha = [&](ImVec4 col) {
            col.w *= alpha;
            return col;
        };
        if (look.shadow.w > 0.0f)
            DropShadow(dl, box, 7.0f, mul_alpha(look.shadow), look.shadowBlur, look.shadowY);
        else
            DropShadow(dl, box, 7.0f, ImVec4(0, 0, 0, 0.48f * alpha), 18.0f, 5.0f);
        const float t = ImMax(1.0f, std::round(s));
        const ImVec2 ia(box.Min.x + t * 0.5f, box.Min.y + t * 0.5f);
        const ImVec2 ib(box.Max.x - t * 0.5f, box.Max.y - t * 0.5f);
        const float rr = ImMax(0.0f, 7.0f * s - t * 0.5f);
        dl->AddRectFilled(box.Min, box.Max, C(mul_alpha(theme::bg_field_soft)), 7.0f * s);
        dl->AddRect(ia, ib, C(ImVec4(1.0f, 1.0f, 1.0f, 0.09f * alpha)), rr, 0, t);
        TooltipRect() = box;
        TooltipFrame() = frame;
        float y = 6.0f;
        for (const TooltipLine& line : lines) {
            if (line.b < line.e) {
                if (line.bullet)
                    dl->AddCircleFilled(
                        ImVec2(std::round(p.x + 13.5f * s), std::round(p.y + (y + 8.0f) * s)),
                        ImMax(1.5f, 1.8f * s), C(mul_alpha(theme::text_muted)), 12);
                DrawRange(dl, Role::Body, line.b, line.e,
                          ImVec2(p.x + (10.0f + line.indent) * s, p.y + y * s), 16.0f,
                          C(mul_alpha(line.secondary ? theme::text_muted : theme::text_primary)));
            }
            y += line.height;
        }
        ImGui::Dummy(size);
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(5);
}
}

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
    if (at.y + size.y > disp.y)
        at.y = std::round(mouse.y - 4.0f * s - size.y);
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
    ShowTooltipImpl(text, nullptr, false);
}

void ShowTooltip(const char* text, const ImRect& anchor) {
    ShowTooltipImpl(text, &anchor, false);
}

void ShowTooltipImmediate(const char* text) {
    ShowTooltipImpl(text, nullptr, true);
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
         all) {
        e.ptrs.clear();
        for (const std::string& s : e.items)
            e.ptrs.push_back(s.c_str());
    }
}

std::string FitText(std::string_view text, float maxWidthDesign, Role r, const char* ellipsis) {
    if (text.size() > 512)
        text = text.substr(0, 512);
    const char* begin = text.data();
    const char* end = begin + text.size();
    const char* render_end = ImGui::FindRenderedTextEnd(begin, end);
    ImFont* font = fonts::Get(r);
    if (!font || font->FontSize <= 0.0f) {
        std::string fitted(text);
        return fitted;
    }
    const float adv_scale = fonts::PixelSize(r) / font->FontSize;
    const std::string_view suffix = ellipsis ? std::string_view(ellipsis) : std::string_view();
    float suffix_w = 0.0f;
    if (!suffix.empty()) {
        const char* sp = suffix.data();
        const char* send = sp + suffix.size();
        while (sp < send) {
            unsigned int cp = static_cast<unsigned char>(*sp);
            if (cp < 0x80)
                ++sp;
            else
                sp += ImTextCharFromUtf8(&cp, sp, send);
            if (cp == 0)
                break;
            if (cp == '\r')
                continue;
            suffix_w += font->GetCharAdvance(static_cast<ImWchar>(cp)) * adv_scale;
        }
    }
    const float budget = maxWidthDesign - suffix_w;
    float width = 0.0f;
    std::size_t best_prefix = 0;
    const char* p = begin;
    while (p < render_end) {
        const char* prev = p;
        unsigned int cp = static_cast<unsigned char>(*p);
        if (cp < 0x80)
            ++p;
        else
            p += ImTextCharFromUtf8(&cp, p, render_end);
        if (cp == 0)
            break;
        if (cp == '\r')
            continue;
        width += font->GetCharAdvance(static_cast<ImWchar>(cp)) * adv_scale;
        if (width <= budget)
            best_prefix = static_cast<std::size_t>(p - begin);
        (void)prev;
    }
    if (width <= maxWidthDesign)
        return std::string(text);
    if (best_prefix == 0)
        return {};
    std::string out;
    out.reserve(best_prefix + suffix.size());
    out.append(begin, best_prefix);
    out.append(suffix.data(), suffix.size());
    // Guard against minor float summation differences vs ImFont::CalcTextSizeA.
    while (!out.empty() && TextWidth(out.c_str(), r) > maxWidthDesign) {
        if (best_prefix == 0)
            return {};
        --best_prefix;
        while (best_prefix > 0 && (static_cast<unsigned char>(begin[best_prefix]) & 0xC0) == 0x80)
            --best_prefix;
        if (best_prefix == 0)
            return {};
        out.assign(begin, best_prefix);
        out.append(suffix.data(), suffix.size());
    }
    return out;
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

bool DrawSideResizer(ImDrawList* dl, ImVec2 s_min, ImVec2 s_max, float s, const char* id,
                     bool& dragging, float& grab_y, float& origin_h, float& lane_h,
                     const char* tooltip, float min_btn_h) {
    const auto& io = ImGui::GetIO();
    ImGui::SetCursorScreenPos(s_min);
    ImGui::InvisibleButton(id, ImVec2(s_max.x - s_min.x, std::max(min_btn_h * s, s_max.y - s_min.y)));
    const bool hov = ImGui::IsItemHovered();
    bool started_or_reset = false;
    if (hov || dragging)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    if (hov && ImGui::IsMouseDoubleClicked(0)) {
        lane_h = 32.0f;
        dragging = false;
        started_or_reset = true;
    } else if (hov && ImGui::IsMouseClicked(0)) {
        dragging = true;
        grab_y = io.MousePos.y;
        origin_h = lane_h;
        started_or_reset = true;
    }
    if (dragging) {
        if (ImGui::IsMouseDown(0))
            lane_h = std::clamp(origin_h + (grab_y - io.MousePos.y) / s, 24.0f, 64.0f);
        else
            dragging = false;
    }
    dl->AddRectFilled(ImVec2(s_min.x + 2.0f * s, s_min.y + 2.0f * s),
                      ImVec2(s_max.x - 2.0f * s, s_max.y - 2.0f * s),
                      theme::U32(52, 52, 58, 255), 6.0f * s);
    const float kcx = (s_min.x + s_max.x) * 0.5f;
    const ImU32 kcol = theme::U32(hov || dragging ? theme::text_primary : theme::text_muted);
    for (float ky : {s_min.y + 8.0f * s, s_max.y - 8.0f * s}) {
        dl->AddCircleFilled(ImVec2(kcx, ky), 7.0f * s, theme::U32(theme::bg_field_soft), 18);
        dl->AddCircle(ImVec2(kcx, ky), 7.0f * s, kcol, 18, s);
    }
    if (hov && !dragging && tooltip && *tooltip)
        ShowTooltip(tooltip);
    return started_or_reset;
}

void DrawOverviewThumb(ImDrawList* dl, ImVec2 thumb_min, ImVec2 thumb_max, float play_x_px,
                       float bar_top_px, float bar_bot_px, float play_ext_px, float s,
                       bool outline_hot, int drag_mode, bool bar_hovered, int hover_part,
                       bool show_tip, const ImRect* tip_anchor) {
    dl->AddRect(thumb_min, thumb_max,
                theme::U32(outline_hot ? theme::text_hover : theme::text_muted), 9.0f * s, 0, s);
    const float cy = (bar_top_px + bar_bot_px) * 0.5f;
    for (int hi = 0; hi < 2; ++hi) {
        const float hx = hi == 0 ? (thumb_min.x + 9.0f * s) : (thumb_max.x - 9.0f * s);
        const bool hhot = drag_mode == (hi + 2) || (bar_hovered && hover_part == (hi + 2));
        dl->AddCircleFilled(ImVec2(hx, cy), 9.0f * s, theme::U32(theme::bg_field_soft), 20);
        dl->AddCircle(ImVec2(hx, cy), 9.0f * s,
                      hhot ? theme::U32(theme::text_primary) : theme::U32(148, 148, 148, 255),
                      20, s);
    }
    dl->AddLine(ImVec2(play_x_px, bar_top_px - play_ext_px),
                ImVec2(play_x_px, bar_bot_px + play_ext_px), theme::U32(theme::playhead), 2.0f * s);
    if (show_tip) {
        static constexpr const char* kTip =
            "Drag window to pan \xC2\xB7 Drag round ends to zoom \xC2\xB7 Double-click to fit.";
        if (tip_anchor)
            ShowTooltip(kTip, *tip_anchor);
        else
            ShowTooltip(kTip);
    }
}

void SolvePavaChips(const float* raw_x, const float* width, const float* weight, float* out_x,
                    std::size_t n, float gap) {
    if (n == 0)
        return;
    std::vector<float> off(n, 0.0f);
    for (std::size_t i = 1; i < n; ++i)
        off[i] = off[i - 1] + (width[i - 1] + width[i]) * 0.5f + gap;
    struct Block {
        float s, w;
        std::size_t cnt;
    };
    std::vector<Block> blocks;
    blocks.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const float wt = weight[i];
        Block b{(raw_x[i] - off[i]) * wt, wt, 1};
        while (!blocks.empty() && blocks.back().s / blocks.back().w > b.s / b.w) {
            const Block q = blocks.back();
            blocks.pop_back();
            b = {b.s + q.s, b.w + q.w, b.cnt + q.cnt};
        }
        blocks.push_back(b);
    }
    std::size_t idx = 0;
    for (const auto& b : blocks) {
        const float base = b.s / b.w;
        for (std::size_t k = 0; k < b.cnt; ++k, ++idx)
            out_x[idx] = base + off[idx];
    }
}

bool ToastBanner(const char* id, const char* message, const char* actionLabel, ImVec2 centerTopPx,
                 float fontScale) {
    const float s = S();
    const float padX = 14.0f;
    const float padY = 8.0f;
    const float gap = actionLabel && actionLabel[0] ? 12.0f : 0.0f;
    const float msgW = std::ceil(TextWidth(message, Role::Body));
    const float btnW = actionLabel && actionLabel[0]
                           ? std::max(54.0f, std::ceil(TextWidth(actionLabel, Role::Body) + 20.0f))
                           : 0.0f;
    const float innerH = actionLabel && actionLabel[0] ? 26.0f : 18.0f;
    const float totalW = padX * 2.0f + msgW + gap + btnW;
    const float totalH = padY * 2.0f + innerH;

    const ImVec2 winSize(std::round(totalW * s), std::round(totalH * s));
    const ImVec2 winPos(std::round(centerTopPx.x - winSize.x * 0.5f), std::round(centerTopPx.y));
    ImGui::SetNextWindowPos(winPos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(winSize, ImGuiCond_Always);
    const ImGuiWindowFlags wflags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                    ImGuiWindowFlags_NoSavedSettings |
                                    ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                                    ImGuiWindowFlags_NoScrollWithMouse |
                                    ImGuiWindowFlags_NoFocusOnAppearing;
    bool clicked = false;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    if (ImGui::Begin(id, nullptr, wflags)) {
        ImGui::SetWindowFontScale(fontScale);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImRect card(winPos, ImVec2(winPos.x + winSize.x, winPos.y + winSize.y));
        DropShadow(dl, card, 4.0f, ImVec4(0.0f, 0.0f, 0.0f, 0.40f), 16.0f, 4.0f);
        ImVec4 bg = theme::bg_field_soft;
        bg.w = 0.96f;
        dl->AddRectFilled(card.Min, card.Max, C(bg), 4.0f * s);
        dl->AddRect(card.Min, card.Max, C(theme::border_default), 4.0f * s, 0, std::max(1.0f, s));

        const float textTop = winPos.y + (winSize.y - 18.0f * s) * 0.5f;
        PaintText(dl, Role::Body, message, ImVec2(winPos.x + padX * s, textTop), 18.0f,
                  C(theme::text_primary));

        if (actionLabel && actionLabel[0]) {
            const float bx = winPos.x + (padX + msgW + gap) * s;
            const float by = winPos.y + padY * s;
            const ImRect br(ImVec2(bx, by), ImVec2(bx + btnW * s, by + innerH * s));
            ImGui::SetCursorScreenPos(br.Min);
            ImGui::PushID(id);
            clicked = ImGui::InvisibleButton("##toast-act", br.GetSize());
            const bool hov = ImGui::IsItemHovered();
            const bool held = ImGui::IsItemActive();
            const HoverPress hp = HoverT(ImGui::GetItemID(), hov, held);
            const ImVec4 fill = theme::Mix(theme::Mix(theme::button_default, theme::button_hover,
                                                      hp.hover),
                                           theme::button_pressed, hp.press);
            dl->AddRectFilled(br.Min, br.Max, C(fill), 4.0f * s);
            const float lw = TextWidth(actionLabel, Role::Body);
            const float lx = br.Min.x + (br.GetWidth() - lw * s) * 0.5f;
            const float ly = br.Min.y + (br.GetHeight() - 18.0f * s) * 0.5f;
            PaintText(dl, Role::Body, actionLabel, ImVec2(lx, ly), 18.0f,
                      C(theme::Mix(theme::text_muted, theme::text_primary,
                                   std::max(hp.hover, 0.7f))));
            ImGui::PopID();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    return clicked;
}

void ViewportBadge(ImDrawList* dl, ImVec2 topLeftPx, const char* text) {
    const float s = S();
    const float padX = 8.0f;
    const float padY = 4.0f;
    const float tw = std::ceil(TextWidth(text, Role::Small));
    const float w = (tw + padX * 2.0f) * s;
    const float h = (14.0f + padY * 2.0f) * s;
    const ImRect r(ImVec2(std::round(topLeftPx.x), std::round(topLeftPx.y)),
                   ImVec2(std::round(topLeftPx.x + w), std::round(topLeftPx.y + h)));
    DropShadow(dl, r, 4.0f, ImVec4(0.0f, 0.0f, 0.0f, 0.35f), 10.0f, 2.0f);
    ImVec4 bg = theme::bg_surface;
    bg.w = 0.92f;
    dl->AddRectFilled(r.Min, r.Max, C(bg), 4.0f * s);
    dl->AddRect(r.Min, r.Max, C(theme::border_default), 4.0f * s, 0, std::max(1.0f, s));
    PaintText(dl, Role::Small, text, ImVec2(r.Min.x + padX * s, r.Min.y + padY * s), 14.0f,
              C(theme::text_primary));
}

}

namespace dolly::rail_fonts {
ImFont* Get(Role role) {
    return rail_kit::ActiveFont(unsigned(role));
}
float PixelSize(Role role) {
    const float exact = rail_kit::ExactFontPixelSize(unsigned(role));
    return exact > 0.0f ? exact : (Get(role)->FontSize / rail_kit::AtlasScale());
}
float BaselineOffset(Role role, float line) {
    const float size = role == Role::Title                         ? 18.f
                       : role == Role::Small || role == Role::Chip ? 11.f
                                                                   : 12.f;
    const auto* font = Get(role);
    const bool oracle = role == Role::Title || role == Role::Label;
    const float asc = oracle ? font->Ascent / rail_kit::AtlasScale() / size : .96875f;
    const float desc = oracle ? -font->Descent / rail_kit::AtlasScale() / size : .2412f;
    return (line - (asc + desc) * size) * .5f + asc * size;
}
}
