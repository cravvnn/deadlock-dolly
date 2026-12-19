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

// Kara kit.css press: a pressed control gives a little (--press-scale .97, wide .985, small .95,
// checkbox box .9). It goes in over --t-press-in (80 ms) and comes back over --t-press-out (160 ms),
// ease-out; the colour itself is pressed at once (HoverT). 0 = at rest, 1 = fully pressed.
float PressAmount(ImGuiID id, bool held) {
    ImGuiStorage* st = ImGui::GetStateStorage();
    const ImGuiID key = id ^ 0x7e55c0deu;
    float v = st->GetFloat(key, 0.0f);
    const float dt = std::min(std::max(ImGui::GetIO().DeltaTime, 0.0f), 0.05f);
    const float target = held ? 1.0f : 0.0f;
    const float tau = held ? 0.027f : 0.053f; // 95 % at ~80 / ~160 ms
    v += (target - v) * (1.0f - std::exp(-dt / tau));
    if (std::abs(target - v) < 0.002f)
        v = target;
    st->SetFloat(key, v);
    return v;
}

// Scales everything drawn on `dl` inside the scope about `centre` by `k` (the press give, the
// menu / tooltip pop). Hit boxes never move: only the drawn vertices do.
struct VertexScale {
    ImDrawList* dl;
    int v0;
    ImVec2 c;
    float k;
    VertexScale(ImDrawList* d, ImVec2 centre, float scale)
        : dl(d), v0(d->VtxBuffer.Size), c(centre), k(scale) {}
    ~VertexScale() {
        if (std::abs(k - 1.0f) < 0.0005f)
            return;
        for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
            ImVec2& p = dl->VtxBuffer[i].pos;
            p.x = c.x + (p.x - c.x) * k;
            p.y = c.y + (p.y - c.y) * k;
        }
    }
};
float PressScaleFor(float widthDesign) {
    return widthDesign > 200.0f ? 0.985f : widthDesign <= 34.0f ? 0.95f : 0.97f;
}

// Kara kit.css text-overflow: ellipsis. Draws [b, e) in `role`, cut with "..." (the rail fonts carry
// Latin-1 only, so no U+2026) to fit `maxW` screen px. Returns the drawn width in screen px.
float DrawFit(ImDrawList* dl, Role r, const char* b, const char* e, ImVec2 topLeft, float lh,
              ImU32 col, float maxW) {
    ImFont* f = fonts::Get(r);
    const float px = fonts::PixelSize(r) * g.scale;
    const float full = f->CalcTextSizeA(px, FLT_MAX, 0.0f, b, e).x;
    if (full <= maxW + 0.5f || maxW <= 0.0f) {
        DrawRange(dl, r, b, e, topLeft, lh, col);
        return full;
    }
    static const char kDots[] = "...";
    const float dots = f->CalcTextSizeA(px, FLT_MAX, 0.0f, kDots, kDots + 3).x;
    const char* cut = e;
    while (cut > b) {
        --cut;
        while (cut > b && (static_cast<unsigned char>(*cut) & 0xC0) == 0x80)
            --cut; // whole UTF-8 characters
        if (f->CalcTextSizeA(px, FLT_MAX, 0.0f, b, cut).x + dots <= maxW)
            break;
    }
    while (cut > b && cut[-1] == ' ')
        --cut;
    std::string shown(b, cut);
    shown += kDots;
    DrawRange(dl, r, shown.c_str(), shown.c_str() + shown.size(), topLeft, lh, col);
    return f->CalcTextSizeA(px, FLT_MAX, 0.0f, shown.c_str(), shown.c_str() + shown.size()).x;
}

// Kara .dk-menu / .dk-tip enter: opacity 0 -> 1 and scale --pop-scale (.97) -> 1 over `seconds`,
// strong ease-out (cubic-bezier(.16, 1, .3, 1) ~ 1 - (1 - t)^4). `appearing` restarts it.
float PopIn(ImGuiID key, bool appearing, float seconds) {
    ImGuiStorage* st = ImGui::GetStateStorage();
    const float now = float(ImGui::GetTime());
    if (appearing)
        st->SetFloat(key, now);
    const float t0 = st->GetFloat(key, now - seconds);
    float t = seconds > 0.0f ? (now - t0) / seconds : 1.0f;
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    const float u = 1.0f - t;
    return 1.0f - u * u * u * u;
}

} // namespace

// Kara kit.js openMenu place(): under the anchor + `gap` (above it when it does not fit and there is
// room), left edges aligned, 8 px inside the display on every side.
ImVec2 PlaceMenu(const ImRect& a, ImVec2 size, float gap) {
    const ImVec2 disp = ImGui::GetIO().DisplaySize;
    const float m = 8.0f * S();
    float x = a.Min.x, y = a.Max.y + gap;
    if (disp.y > 0.0f && y + size.y > disp.y - m && a.Min.y - gap - size.y >= m)
        y = a.Min.y - gap - size.y;
    if (disp.x > 0.0f && x + size.x > disp.x - m)
        x = disp.x - m - size.x;
    if (disp.y > 0.0f && y + size.y > disp.y - m)
        y = disp.y - m - size.y;
    return ImVec2(std::round(std::max(m, x)), std::round(std::max(m, y)));
}

// A list opening (.dk-menu is-entering): fades in from --pop-scale at the edge that touches the
// field, under the field's middle, over --t-pop-in (140 ms). Applied to the vertices drawn while
// it lives, so the rows' hit boxes never move.
MenuPop::MenuPop(ImDrawList* d, const ImRect& box, const ImRect& field, bool appearing)
    : dl(d), v0(d->VtxBuffer.Size) {
    const float t = PopIn(ImGui::GetID("##kit-pop-in"), appearing, 0.14f);
    k = 0.97f + 0.03f * t;
    a = t;
    const float cx = (field.Min.x + field.Max.x) * 0.5f;
    origin = ImVec2(ImClamp(cx, box.Min.x, box.Max.x),
                    box.Min.y >= field.Max.y - 1.0f ? box.Min.y : box.Max.y);
}
MenuPop::~MenuPop() {
    if (a >= 0.999f)
        return;
    for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        v.pos.x = origin.x + (v.pos.x - origin.x) * k;
        v.pos.y = origin.y + (v.pos.y - origin.y) * k;
        const ImU32 al = (v.col >> IM_COL32_A_SHIFT) & 0xFFu;
        v.col = (v.col & ~IM_COL32_A_MASK) |
                (ImU32(std::lround(float(al) * a)) << IM_COL32_A_SHIFT);
    }
}

namespace {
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

// ---- layout ---------------------------------------------------------------------------------
void VGap(float h) {
    if (!g.cols.empty() && !g.row.active)
        g.cols.back().y += h;
}

void BeginRow(float height, float gap) {
    Column& c = g.cols.back();
    g.row = Row{c.y, height, gap, c.x, c.x + c.w, true};
}

float RowHeight() {
    return g.row.active ? g.row.h : 0.0f;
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

float PaintFit(ImDrawList* dl, Role r, const char* text, ImVec2 topLeft, float lh, ImU32 col,
               float maxW) {
    if (!text)
        return 0.0f;
    return DrawFit(dl, r, text, ImGui::FindRenderedTextEnd(text), topLeft, lh, col, maxW);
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
    // Kara kit.css .dk-divider: --c-divider #161616 (the Divider instances in the final drawers).
    ImRect r = Place(0.0f, 1.0f);
    DL()->AddRectFilled(r.Min, r.Max, C(theme::border_soft));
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
    // Kara #17: use the clean outline (i) everywhere (drawers, Curve/Anim/Replay bars, sub-headers),
    // never a filled grey circle.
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
                                                 p, end, (width - 43.0f) * s);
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
    // Kara library.js .lib-notice: 1 px rim + padding 10, the 13 px (i) in the text colour, 8 px, text.
    StaticInfoIcon(dl, ImVec2(r.Min.x + 11.0f * s, r.Min.y + 9.5f * s), C(textCol));
    for (size_t i = 0; i < lines.size(); ++i)
        DrawRange(dl, Role::Body, lines[i].b, lines[i].e,
                  ImVec2(r.Min.x + 32.0f * s, r.Min.y + (8.0f + 16.0f * i) * s), 16.0f, C(textCol));
}

// ---- widgets --------------------------------------------------------------------------------
// A disabled widget still owns the mouse (like ImGui's disabled items): pressing it never drags the
// drawer behind it (drawers drag by their empty background).
static bool ClaimHover(const ImRect& r, ImGuiID id) {
    return ImGui::ItemHoverable(r, id, GImGui->CurrentItemFlags);
}

bool Button(const char* label, float w, Btn type, bool disabled, Align align,
            const char* inlineShortcut) {
    // Kara kit.css .dk-btn: 34 tall (32 in a 32 row: .dk-btn--32, padding 0 12), padding 0 16, the
    // label and the shortcut 16 apart (justify space-between), shortcut 11 / 13.
    const char* end = ImGui::FindRenderedTextEnd(label);
    float tw = WidthRange(label, end, Role::Body);
    const float scw =
        (inlineShortcut && inlineShortcut[0]) ? TextWidth(inlineShortcut, Role::Small) : 0.0f;
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    const float padDesign = std::abs(bh - 32.0f) < 0.01f ? 12.0f : 16.0f;
    if (w == HUG)
        w = std::ceil(type == Btn::Quiet || type == Btn::Danger
                          ? tw
                          : tw + padDesign * 2.0f + (scw > 0.0f ? scw + 16.0f : 0.0f));
    ImRect r = Place(w, bh);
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
        // .dk-btn--field: the soft field fill, no hover or pressed colour (only the press give).
        fill = theme::bg_field_soft;
        text = disabled ? theme::text_dim : theme::text_primary;
        break;
    }
    ImDrawList* dl = DL();
    const float s = S();
    const float give = disabled ? 0.0f : PressAmount(id, held);
    VertexScale press(dl, r.GetCenter(),
                      1.0f - (1.0f - PressScaleFor(r.GetWidth() / s)) * give);
    if (fill.w > 0.0f) {
        dl->AddRectFilled(r.Min, r.Max, C(fill), 4.0f * s);
    }
    const bool bare = type == Btn::Quiet || type == Btn::Danger;
    const float padX = (bare ? 0.0f : padDesign) * s;
    const float textY = r.Min.y + (r.GetHeight() - 18.0f * s) * 0.5f;
    if (scw > 0.0f) {
        const ImVec4 scCol = disabled                ? theme::text_dim
                             : type == Btn::Primary ? theme::primary_shortcut
                                                    : theme::text_muted;
        PaintText(dl, Role::Small, inlineShortcut,
                  ImVec2(r.Max.x - padX - scw * s, r.Min.y + (r.GetHeight() - 13.0f * s) * 0.5f),
                  13.0f, C(scCol));
        DrawFit(dl, Role::Body, label, end, ImVec2(r.Min.x + padX, textY), 18.0f, C(text),
                r.GetWidth() - padX * 2.0f - (scw + 16.0f) * s);
    } else {
        // Cut with "..." only when the label would reach the edges (fixed widths tuned to Figma may
        // eat into the padding, as before).
        const float room = tw * s <= r.GetWidth() - (bare ? 0.0f : 8.0f * s)
                               ? tw * s + 1.0f
                               : r.GetWidth() - padX * 2.0f;
        const float shown = std::min(tw * s, room);
        float x = r.Min.x + (r.GetWidth() - shown) * 0.5f;
        if (align == Align::Left)
            x = r.Min.x + padX;
        else if (align == Align::Right)
            x = r.Max.x - padX - shown;
        DrawFit(dl, Role::Body, label, end, ImVec2(x, textY), 18.0f, C(text), room);
    }
    return pressed;
}

bool ChevronButton(const char* idStr, Dir dir, bool disabled, bool fieldFill) {
    // .dk-chev 34 x 34 (.dk-chev--32 in a 32 row), 4 x 7 chevron stroke 1, disabled: #17171A fill
    // and the muted #8B8B93 glyph.
    const float side = (g.row.active && std::abs(g.row.h - 32.0f) < 0.01f) ? 32.0f : 34.0f;
    ImRect r = Place(side, side);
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
    const ImVec4 rest_fill = fieldFill ? theme::bg_field_soft : theme::button_default;
    ImVec4 fill = disabled
                      ? theme::bg_field_soft
                      : theme::Mix(theme::Mix(rest_fill, theme::button_hover, hp.hover),
                                   theme::button_pressed, hp.press);
    ImDrawList* dl = DL();
    VertexScale give(dl, r.GetCenter(),
                     1.0f - 0.05f * (disabled ? 0.0f : PressAmount(id, held)));
    dl->AddRectFilled(r.Min, r.Max, C(fill), 4.0f * S());
    ImU32 col = C(disabled ? theme::text_dim : theme::text_primary);
    // 4 x 7 glyph centred in the box.
    const float o = (side - 34.0f) * 0.5f;
    if (dir == Dir::Left)
        Stroke(dl, r.Min, {ImVec2(19 + o, 13.5f + o), ImVec2(15 + o, 17 + o), ImVec2(19 + o, 20.5f + o)},
               1.0f, col);
    else
        Stroke(dl, r.Min, {ImVec2(15 + o, 13.5f + o), ImVec2(19 + o, 17 + o), ImVec2(15 + o, 20.5f + o)},
               1.0f, col);
    return pressed;
}

bool ArrowButton(const char* idStr, Dir dir, bool quiet, bool disabled) {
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
        ImVec4 fill = disabled
                          ? theme::bg_field_soft
                          : theme::Mix(theme::Mix(theme::button_default, theme::button_hover, hp.hover),
                                       theme::button_pressed, hp.press);
        dl->AddRectFilled(r.Min, r.Max, C(fill), 4.0f * S());
    }
    ImU32 col = C(disabled ? theme::icon_disabled
                           : quiet ? theme::Mix(theme::text_muted, theme::text_primary, hp.hover)
                                   : theme::text_primary);
    if (dir == Dir::Left)
        Stroke(dl, ImVec2(r.Min.x + 15.3f * S(), r.Min.y + 14.0f * S()),
               {ImVec2(3, 0), ImVec2(0, 3), ImVec2(3, 6)}, 1.4f, col);
    else
        Stroke(dl, ImVec2(r.Min.x + 15.8f * S(), r.Min.y + 14.0f * S()),
               {ImVec2(0, 0), ImVec2(3, 3), ImVec2(0, 6)}, 1.4f, col);
    return pressed;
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
        // .dk-dd--32 (a 32 row): #17171A, no rim, the value #A6A6A6.
        const bool small = std::abs(bh - 32.0f) < 0.01f;
        if (small)
            dl->AddRectFilled(r.Min, r.Max, C(theme::bg_field_soft), 4.0f * S());
        else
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
        // Kara kit.css .dk-dd: 1 px rim + padding 12 (value 13 in), 500 12 / 18 white, the 8 x 4
        // chevron #A6A6A6 last (W-21 .. W-13), 10 px after the value; a leading 20 px picture 8 px
        // before the value. Disabled: the whole field at 50 %, the value #A6A6A6.
        float textLeft = 13.0f;
        if (leadingIcon) {
            const ImVec2 p0(r.Min.x + 13.0f * s, r.Min.y + (r.GetHeight() - 20.0f * s) * 0.5f);
            const ImVec2 p1(p0.x + 20.0f * s, p0.y + 20.0f * s);
            dl->AddImageRounded(leadingIcon, p0, p1, ImVec2(0, 0), ImVec2(1, 1),
                                C(ImVec4(1, 1, 1, 1)), 4.0f * s);
            textLeft = 41.0f;
        }
        const char* vend = ImGui::FindRenderedTextEnd(value);
        DrawFit(dl, Role::BodyMedium, value, vend,
                ImVec2(r.Min.x + textLeft * s, r.Min.y + (r.GetHeight() - 18.0f * s) * 0.5f), 18.0f,
                C((disabled || small) ? theme::text_muted : theme::text_primary),
                r.GetWidth() - (textLeft + 31.0f) * s);
        Stroke(dl, ImVec2(r.Max.x - 21.0f * s, r.Min.y + std::round((r.GetHeight() / s - 4.0f) * 0.5f) * s),
               {ImVec2(0, 0), ImVec2(4, 4), ImVec2(8, 0)}, 1.4f, C(theme::text_muted));
    }

    // Popup list: DropdownListLook() (default: Figma menu style, bg/surface, 1 px border/default, radius 6, rows 30).
    bool changed = false;
    const ListLook& L = DropdownListLook();
    const int rows = emptyText ? 1 : listCount;
    const float s = S(), pad = L.pad * s, rowH = L.rowH * s;
    const float pitch = rowH + L.rowGap * s; // row to row (rowGap: group D)
    // Kara kit.js dropdown: the list is at least kMenuMinWidth (292) wide, 4 px under the field
    // (above it when there is no room), kept 8 px inside the display.
    const float popW = std::max(r.GetWidth(), kMenuMinWidth * s),
                popH = rowH * rows + (rows > 1 ? L.rowGap * s * (rows - 1) : 0.0f) + pad * 2.0f;
    const ImVec2 pos = PlaceMenu(r, ImVec2(popW, popH), L.gap * s);
    ImGui::SetNextWindowPos(pos);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    if (ImGui::BeginPopup(popupId, ImGuiWindowFlags_NoBackground |
                                       ImGuiWindowFlags_NoScrollWithMouse |
                                       ImGuiWindowFlags_NoScrollbar)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImRect box(p, ImVec2(p.x + popW, p.y + popH));
        MenuPop pop(dl, box, r, ImGui::IsWindowAppearing());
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
            const char* item = listItems[i] ? listItems[i] : "";
            DrawFit(dl, L.role, item, ImGui::FindRenderedTextEnd(item),
                    ImVec2(ir.Min.x + L.textX * s, ir.Min.y + textY), 18.0f,
                    C(ih || sel ? L.textSelected : L.text), ir.GetWidth() - 2.0f * L.textX * s);
        }
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy(ImVec2(popW, popH));
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    return changed;
}

void Field(const char* value, float w, bool disabled) {
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
    ImGui::ItemAdd(r, 0);
    // Kara overlay.css .dl-readonly: the field fill and rim, padding 12, 400 12 / 18 #A6A6A6 that
    // ends in "..." (cut a long path in the middle first: CutPath).
    AlphaScope dim(disabled);
    ImDrawList* dl = DL();
    FieldChrome(dl, r);
    const float s = S();
    const char* v = value ? value : "";
    DrawFit(dl, Role::Body, v, ImGui::FindRenderedTextEnd(v),
            ImVec2(r.Min.x + 13.0f * s, r.Min.y + (r.GetHeight() - 18.0f * s) * 0.5f), 18.0f,
            C(disabled ? theme::text_dim : theme::text_muted), r.GetWidth() - 26.0f * s);
}

const char* CutPath(const char* path, char* out, size_t outSize) {
    // Kara scene.js cutPath: the first folder and the file stay, the middle goes; a file name
    // longer than 28 keeps its first and last 13 characters. "..." (Latin-1 fonts).
    if (!out || !outSize)
        return out;
    out[0] = 0;
    if (!path)
        return out;
    std::vector<std::string> parts;
    for (const char* p = path;;) {
        const char* q = p;
        while (*q && *q != '/' && *q != '\\')
            ++q;
        parts.emplace_back(p, q);
        if (!*q)
            break;
        p = q + 1;
    }
    std::string file = parts.back();
    if (file.size() > 28)
        file = file.substr(0, 13) + "..." + file.substr(file.size() - 13);
    std::string res;
    if (parts.size() > 2)
        res = parts.front() + "/.../" + file;
    else {
        for (size_t i = 0; i + 1 < parts.size(); ++i)
            res += parts[i] + "/";
        res += file;
    }
    std::snprintf(out, outSize, "%s", res.c_str());
    return out;
}

bool InputField(const char* idStr, char* buf, int bufSize, float w) {
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
    FieldChrome(DL(), r);
    ImFont* f = fonts::Get(Role::Body);
    const float previous_scale = ImGui::GetCurrentWindow()->FontWindowScale;
    ImGui::SetWindowFontScale(ExactWindowFontScale(f, fonts::PixelSize(Role::Body) * S()));
    // Kara .dl-search: 400 12 / 18 white, padding 12 inside the rim, the accent rim while typing.
    // Put the text on Field's Figma baseline (centring the font box would land it 1 px lower).
    float lineTop =
        std::round(r.Min.y + ((r.GetHeight() / S() - 18.0f) * 0.5f + fonts::BaselineOffset(Role::Body, 18.0f)) * S()) -
        std::round(f->Ascent * (fonts::PixelSize(Role::Body) * S() / f->FontSize));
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

bool Slider(const char* idStr, float* v, float vmin, float vmax, float w, bool disabled,
            float disabledAlpha) {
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
    float t = vmax > vmin ? (*v - vmin) / (vmax - vmin) : 0.0f;
    t = t < 0 ? 0 : (t > 1 ? 1 : t);
    // Figma: 4 px track (radius 2) with accent fill up to a 12 px white thumb kept inside the track.
    // The thumb snaps to whole design px, like the Figma slider fills. Disabled, the track is one layer at
    // `disabledAlpha` (kit.css .dk-slider.is-disabled .dk-slider__track { opacity: .5 }): each part is blended
    // against the card once and drawn opaque, so the thumb is one solid colour, never see-through.
    // Inside a dimmed Greyed scope the same: the dim comes from `disabledAlpha`, the rest of the alpha stays.
    ImGuiContext& gc = *GImGui;
    float dim = 1.0f, base = gc.Style.Alpha;
    if (disabled) {
        dim = disabledAlpha;
    } else if ((gc.CurrentItemFlags & ImGuiItemFlags_Disabled) &&
               gc.Style.Alpha < gc.DisabledAlphaBackup * 0.999f) {
        dim = disabledAlpha;
        base = gc.DisabledAlphaBackup;
    }
    dim = ImClamp(dim, 0.0f, 1.0f);
    const float savedAlpha = gc.Style.Alpha;
    gc.Style.Alpha = base;
    auto col = [&](const ImVec4& c) {
        return C(dim < 1.0f ? theme::Mix(theme::bg_surface, c, dim) : c);
    };
    float thumbX = r.Min.x + std::round(t * (r.GetWidth() / s - 12.0f)) * s;
    ImDrawList* dl = DL();
    ImVec2 a(r.Min.x, r.Min.y + 4.0f * s), b(r.Max.x, r.Min.y + 8.0f * s);
    dl->AddRectFilled(a, b, col(theme::button_default), 2.0f * s);
    if (thumbX + 6.0f * s > a.x)
        dl->AddRectFilled(a, ImVec2(thumbX + 6.0f * s, b.y), col(theme::accent_default), 2.0f * s,
                          ImDrawFlags_RoundCornersLeft);
    dl->AddCircleFilled(ImVec2(thumbX + 6.0f * s, r.Min.y + 6.0f * s), 6.0f * s,
                        col(theme::text_primary), 32);
    gc.Style.Alpha = savedAlpha;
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
    VGap(15.0f); // Kara .dk-slider--stacked: gap 15 between the head and the track
    ImGui::PushID(label);
    bool changed = Slider("##slider", v, vmin, vmax, 0.0f, disabled);
    ImGui::PopID();
    return changed;
}

bool Checkbox(const char* label, bool* v, bool disabled) {
    const char* end = ImGui::FindRenderedTextEnd(label);
    float tw = WidthRange(label, end, Role::Body);
    // Kara kit.css: 12 px box + 8 px gap = 20 px text start.
    ImRect r = Place(std::ceil(20.0f + tw), 18.0f);
    ImGuiID id = ImGui::GetID(label);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool changed = false, hov = false, held = false;
    if (!disabled) {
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
    // Motion (kit.css .dk-check): after a click the box colour changes over --t-check (100 ms), the
    // check mark fades in with it and pops from .5 on the `pop` spring (T .20, z .6: Kara's one
    // visible bounce for small confirmations); unticked it fades out over 80 ms. A value set by
    // the app is simply there. The box gives (.9) while the pointer holds it.
    ImGuiStorage* st = ImGui::GetStateStorage();
    const ImGuiID clickKey = id ^ 0xc4ec3b0du;
    const float now = float(ImGui::GetTime());
    if (changed)
        st->SetFloat(clickKey, now);
    const float since = now - st->GetFloat(clickKey, -10.0f);
    const float tCol = ImClamp(since / 0.10f, 0.0f, 1.0f);
    const float tOut = ImClamp(since / 0.08f, 0.0f, 1.0f);
    const float ease = 1.0f - (1.0f - tCol) * (1.0f - tCol) * (1.0f - tCol);
    const float give = disabled ? 0.0f : PressAmount(id, held);
    VertexScale press(dl, box.GetCenter(), 1.0f - 0.1f * give);
    // Kara design rule: ticked checkbox is NEVER blue (#29292D fill, 1 px #5D5D5D rim, white tick, r=4).
    const ImVec4 onFill = theme::button_default, offFill = theme::bg_field_soft;
    const ImVec4 onRim = theme::check_on_rim,
                 offRim = disabled ? theme::border_default : theme::check_rim;
    const float on = *v ? ease : 1.0f - ease;
    dl->AddRectFilled(box.Min, box.Max, C(theme::Mix(offFill, onFill, on)), 4.0f * s);
    InsideStroke(dl, box, 4.0f, C(theme::Mix(offRim, onRim, on)));
    float tickAlpha = *v ? (since < 0.10f ? ease : 1.0f) : (since < 0.08f ? 1.0f - tOut : 0.0f);
    if (tickAlpha > 0.003f) {
        float k = 1.0f;
        if (*v && since < 0.6f) {
            // Underdamped spring from .5 to 1 (omega 2 pi / .20, zeta .6), analytic in time.
            const float w = 6.2831853f / 0.20f, z = 0.6f, wd = w * std::sqrt(1.0f - z * z);
            const float e = std::exp(-z * w * since);
            k = 1.0f - 0.5f * e * (std::cos(wd * since) + z * w / wd * std::sin(wd * since));
        }
        ImVec4 ink = theme::text_primary;
        ink.w *= tickAlpha;
        VertexScale pop(dl, box.GetCenter(), k);
        Stroke(dl, ImVec2(box.Min.x + 3.0f * s, box.Min.y + 4.0f * s),
               {ImVec2(0, 2), ImVec2(2, 4), ImVec2(6, 0)}, 1.0f, C(ink), false);
    }
    DrawRange(dl, Role::Body, label, end, ImVec2(r.Min.x + 20.0f * s, r.Min.y), 18.0f,
              C(theme::text_primary));
    return changed;
}

namespace {
// Kara kit.css .dk-disc (Weight = Body): an 8 px #A6A6A6 chevron, 6 px, the name (#A6A6A6 closed,
// white open, on the hover clock), and an optional 11 px #8B8B93 summary at the row's end. No hover
// colour: the row answers with the pointer cursor.
bool DisclosureRow(const char* label, bool* open, Role role, float hit_width = HUG,
                   float pad_top = 0.0f, float pad_bottom = 0.0f, const char* summary = nullptr) {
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
    // The label goes white on the hover-in clock when opened, back on the hover-out clock.
    ImGuiStorage* st = ImGui::GetStateStorage();
    const ImGuiID openKey = id ^ 0xd15c0e11u;
    float openT = st->GetFloat(openKey, *open ? 1.0f : 0.0f);
    openT = Fade(openT, *open ? 1.0f : 0.0f, ImGui::GetIO().DeltaTime);
    st->SetFloat(openKey, openT);
    const ImU32 chev = C(theme::text_muted);
    ImVec2 box(r.Min.x, r.Min.y + 5.0f * s); // 8x8 chevron frame centred in the 18 px row
    if (*open)
        Stroke(dl, ImVec2(box.x + 1.5f * s, box.y + 3.0f * s),
               {ImVec2(0, 0), ImVec2(2.5f, 2.5f), ImVec2(5, 0)}, 1.4f, chev);
    else
        Stroke(dl, ImVec2(box.x + 3.0f * s, box.y + 1.5f * s),
               {ImVec2(0, 0), ImVec2(2.5f, 2.5f), ImVec2(0, 5)}, 1.4f, chev);
    float labelRoom = r.GetWidth() - 14.0f * s;
    if (summary && summary[0]) {
        const float sw = TextWidth(summary, Role::Small) * s;
        PaintText(dl, Role::Small, summary, ImVec2(r.Max.x - sw, r.Min.y), 18.0f, C(theme::text_dim));
        labelRoom -= sw + 8.0f * s;
    }
    DrawFit(dl, role, label, end, ImVec2(r.Min.x + 14.0f * s, r.Min.y), 18.0f,
            C(theme::Mix(theme::text_muted, theme::text_primary, openT)),
            hit_width == HUG ? tw * s + 1.0f : labelRoom);
    return toggled;
}
} // namespace

bool Disclosure(const char* label, bool* open) { return DisclosureRow(label, open, Role::Body); }

bool Disclosure(const char* label, bool* open, const char* summary, float w) {
    return DisclosureRow(label, open, Role::Body, w, 0.0f, 0.0f, summary);
}

bool SectionDisclosure(const char* label, bool* open, float hit_width, float pad_top,
                       float pad_bottom, const char* summary) {
    // Kara overlay.css section title row (.dl-trow) and its Collapse tool (.dl-tool): the title in
    // VALVE Oracle 18 white (open or collapsed), an optional 11 / 18 #8B8B93 summary 8 px before the
    // tool, and the 24 x 24 #29292D tool flush right with the 16 px chevron (down open, right
    // collapsed). Collapsed, the tool is always there; open, it fades in over 120 ms once the pointer
    // has stayed 120 ms on the row and leaves over 180 ms. Hover #34343A (70 / 150 ms), pressed
    // #222226 at once, the press give .95.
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
    ImDrawList* dl = DL();
    // Trailing 24x24 tool flush right.
    const float boxSz = 24.0f * s;
    const ImRect cbox(ImVec2(r.Max.x - boxSz, r.Min.y), ImVec2(r.Max.x, r.Min.y + boxSz));
    const bool onBox = hov && ImGui::IsMouseHoveringRect(cbox.Min, cbox.Max);
    const bool boxHeld = held && ImGui::IsMouseHoveringRect(cbox.Min, cbox.Max);
    const HoverPress hp = HoverT(id, onBox, boxHeld);
    float titleRoom = r.GetWidth() - boxSz - 8.0f * s;
    if (summary && summary[0]) {
        const float sw = TextWidth(summary, Role::Small) * s;
        PaintText(dl, Role::Small, summary, ImVec2(cbox.Min.x - 8.0f * s - sw, r.Min.y + 3.0f * s),
                  18.0f, C(theme::text_dim));
        titleRoom -= sw + 8.0f * s;
    }
    DrawFit(dl, Role::Title, label, end, ImVec2(r.Min.x, r.Min.y + 3.0f * s), 18.0f,
            C(theme::text_primary), titleRoom);
    // Reveal clock: the pointer has to stay --t-reveal-delay before the tool fades in.
    ImGuiStorage* st = ImGui::GetStateStorage();
    const ImGuiID sinceKey = id ^ 0x5ec7105eu, alphaKey = id ^ 0x5ec7a1fau;
    const float now = float(ImGui::GetTime());
    if (!hov)
        st->SetFloat(sinceKey, now);
    const bool reveal = !*open || held || (hov && now - st->GetFloat(sinceKey, now) >= 0.12f);
    float boxAlpha = st->GetFloat(alphaKey, reveal ? 1.0f : 0.0f);
    if (!*open) {
        boxAlpha = 1.0f; // a collapsed section always shows its Expand tool, at once
    } else {
        const float dt = std::min(std::max(ImGui::GetIO().DeltaTime, 0.0f), 0.05f);
        const float tau = reveal ? 0.040f : 0.060f; // ~120 ms in, ~180 ms out
        boxAlpha += ((reveal ? 1.0f : 0.0f) - boxAlpha) * (1.0f - std::exp(-dt / tau));
        if (std::abs((reveal ? 1.0f : 0.0f) - boxAlpha) < 0.003f)
            boxAlpha = reveal ? 1.0f : 0.0f;
    }
    st->SetFloat(alphaKey, boxAlpha);
    if (boxAlpha > 0.003f) {
        VertexScale give(dl, cbox.GetCenter(), 1.0f - 0.05f * PressAmount(id, boxHeld));
        ImVec4 bg = theme::Mix(theme::Mix(theme::button_default, theme::button_hover, hp.hover),
                               theme::button_pressed, hp.press);
        bg.w *= boxAlpha;
        dl->AddRectFilled(cbox.Min, cbox.Max, C(bg), 4.0f * s);
        ImVec4 ic = theme::text_primary;
        ic.w *= boxAlpha;
        if (*open) // chevron-down 16: (4,6) (8,10) (12,6), centred in the 24 box
            Stroke(dl, ImVec2(cbox.Min.x + 8.0f * s, cbox.Min.y + 10.0f * s),
                   {ImVec2(0, 0), ImVec2(4, 4), ImVec2(8, 0)}, 1.0f, C(ic));
        else // chevron-right-16: (6,4) (10,8) (6,12)
            Stroke(dl, ImVec2(cbox.Min.x + 10.0f * s, cbox.Min.y + 8.0f * s),
                   {ImVec2(0, 0), ImVec2(4, 4), ImVec2(0, 8)}, 1.0f, C(ic));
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
    // Kara kit.css .dk-chip: 34 tall, at least 34 wide, padding 3 8, #0E0E0E + 1 px #1B1B1B, 500 11 / 14
    // #A6A6A6 centred; in a 32 row .dk-chip--32: no fill, the #29292D rim.
    float tw = TextWidth(keys, Role::Chip);
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    const bool small = std::abs(bh - 32.0f) < 0.01f;
    if (w == HUG)
        w = std::max(small ? 32.0f : 34.0f, std::ceil(tw + 16.0f));
    ImRect r = Place(w, bh);
    ImGui::ItemAdd(r, 0);
    ImDrawList* dl = DL();
    if (!small)
        dl->AddRectFilled(r.Min, r.Max, C(theme::bg_field), 4.0f * S());
    InsideStroke(dl, r, 4.0f, C(small ? theme::border_default : theme::border_chip));
    float x = r.Min.x + (r.GetWidth() - tw * S()) * 0.5f;
    PaintText(dl, Role::Chip, keys, ImVec2(x, r.Min.y + (r.GetHeight() - 14.0f * S()) * 0.5f), 14.0f,
              C(theme::text_muted));
    if (const char* tip = TipFor(keys))
        if (HoverRect(r))
            ShowTooltip(tip);
}

namespace {
// Kara kit.css .dk-joined geometry (the replay bar is the standard for steppers): the field fill and
// 1 px rim, a full-height 1 px #29292D divider 62 px from the right edge, then two 28 x 28 arrows
// side by side, 2 px from the divider and from the rim (prev W-59..W-31, next W-31..W-3).
struct JoinedRects {
    ImRect main, prev, next;
    float divX;
};
JoinedRects JoinedLayout(const ImRect& r) {
    const float s = S();
    JoinedRects j;
    j.divX = std::round(r.Max.x - 62.0f * s);
    const float top = std::round(r.Min.y + (r.GetHeight() - 28.0f * s) * 0.5f);
    j.main = ImRect(r.Min, ImVec2(j.divX, r.Max.y));
    j.prev = ImRect(ImVec2(j.divX + 3.0f * s, top), ImVec2(j.divX + 31.0f * s, top + 28.0f * s));
    j.next = ImRect(ImVec2(j.divX + 31.0f * s, top), ImVec2(j.divX + 59.0f * s, top + 28.0f * s));
    return j;
}
void JoinedChrome(ImDrawList* dl, const ImRect& r, float divX) {
    const float s = S();
    FieldChrome(dl, r);
    dl->AddRectFilled(ImVec2(divX, r.Min.y + 1.0f * s),
                      ImVec2(divX + std::max(1.0f, std::round(s)), r.Max.y - 1.0f * s),
                      C(theme::border_default));
}
// One joined arrow: no fill at rest, #29292D under the pointer (it stays while pressed), the 4 x 7
// chevron stroke 1 #A6A6A6 -> white, #5D5D5D disabled; the press give .95.
void JoinedArrow(ImDrawList* dl, const ImRect& b, ImGuiID id, bool left, bool dis, bool hov,
                 bool held) {
    const float s = S();
    const HoverPress hp = HoverT(id, !dis && hov, !dis && held);
    VertexScale give(dl, b.GetCenter(), 1.0f - 0.05f * (dis ? 0.0f : PressAmount(id, held)));
    if (hp.hover > 0.01f) {
        ImVec4 bg = theme::button_default;
        bg.w *= hp.hover;
        dl->AddRectFilled(b.Min, b.Max, C(bg), 4.0f * s);
    }
    const ImU32 ink = C(dis ? theme::icon_disabled
                            : theme::Mix(theme::text_muted, theme::text_primary, hp.hover));
    if (left)
        Stroke(dl, ImVec2(b.Min.x + 12.0f * s, b.Min.y + 10.5f * s),
               {ImVec2(4, 0), ImVec2(0, 3.5f), ImVec2(4, 7)}, 1.0f, ink);
    else
        Stroke(dl, ImVec2(b.Min.x + 12.0f * s, b.Min.y + 10.5f * s),
               {ImVec2(0, 0), ImVec2(4, 3.5f), ImVec2(0, 7)}, 1.0f, ink);
}
} // namespace

int JoinedStepper(const char* idStr, int* current, const char* const* items, int count, float w,
                  bool disabled, ImTextureID leadingIcon, bool prevDisabled, bool nextDisabled) {
    const float s = S();
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
    ImGuiID baseId = ImGui::GetID(idStr);
    const JoinedRects j = JoinedLayout(r);
    const ImRect& ddRect = j.main;
    const ImRect& prevRect = j.prev;
    const ImRect& nextRect = j.next;

    ImDrawList* dl = DL();
    {
        AlphaScope dim(disabled);
        JoinedChrome(dl, r, j.divX);
    }

    int result = 0;
    char popupId[64];
    snprintf(popupId, sizeof(popupId), "##jsdd%08x", baseId);
    ImGui::PushID(idStr);
    ImGuiID ddId = ImGui::GetID("dd");
    bool ddHov = false, ddHeld = false;
    if (ImGui::ItemAdd(ddRect, ddId)) {
        if (!disabled && SafeButtonBehavior(ddRect, ddId, &ddHov, &ddHeld) &&
            !ImGui::IsPopupOpen(popupId))
            ImGui::OpenPopup(popupId);
        if (disabled)
            ddHov = ClaimHover(ddRect, ddId);
        if (ddHov && !disabled)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    const bool pDis = disabled || prevDisabled || count <= 1;
    const bool nDis = disabled || nextDisabled || count <= 1;
    ImGuiID prevId = ImGui::GetID("prev");
    bool pHov = false, pHeld = false;
    if (ImGui::ItemAdd(prevRect, prevId)) {
        if (!pDis && SafeButtonBehavior(prevRect, prevId, &pHov, &pHeld))
            result = -1;
        if (pHov && !pDis)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    ImGuiID nextId = ImGui::GetID("next");
    bool nHov = false, nHeld = false;
    if (ImGui::ItemAdd(nextRect, nextId)) {
        if (!nDis && SafeButtonBehavior(nextRect, nextId, &nHov, &nHeld))
            result = 2;
        if (nHov && !nDis)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    ImGui::PopID();

    {
        AlphaScope dim(disabled);
        const char* value = (current && *current >= 0 && *current < count) ? items[*current] : "";
        // The picker part is a .dk-dd without its own rim: value 13 in (a leading picture 9 in, the
        // value 8 after it), the 8 x 4 chevron 12 before the divider, the value 10 before the chevron.
        float textLeft = 13.0f;
        if (leadingIcon) {
            const ImVec2 p0(ddRect.Min.x + 9.0f * s,
                            std::round(ddRect.Min.y + (ddRect.GetHeight() - 20.0f * s) * 0.5f));
            const ImVec2 p1(p0.x + 20.0f * s, p0.y + 20.0f * s);
            dl->AddImageRounded(leadingIcon, p0, p1, ImVec2(0, 0), ImVec2(1, 1),
                                C(ImVec4(1, 1, 1, 1)), 4.0f * s);
            textLeft = 37.0f;
        }
        DrawFit(dl, Role::BodyMedium, value, ImGui::FindRenderedTextEnd(value),
                ImVec2(ddRect.Min.x + textLeft * s,
                       ddRect.Min.y + (ddRect.GetHeight() - 18.0f * s) * 0.5f),
                18.0f, C(disabled ? theme::text_muted : theme::text_primary),
                ddRect.GetWidth() - (textLeft + 30.0f) * s);
        Stroke(dl, ImVec2(ddRect.Max.x - 20.0f * s,
                          ddRect.Min.y + std::round((ddRect.GetHeight() / s - 4.0f) * 0.5f) * s),
               {ImVec2(0, 0), ImVec2(4, 4), ImVec2(8, 0)}, 1.4f, C(theme::text_muted));
        JoinedArrow(dl, prevRect, prevId, true, pDis, pHov, pHeld);
        JoinedArrow(dl, nextRect, nextId, false, nDis, nHov, nHeld);
    }

    const ListLook& L = DropdownListLook();
    const float pad = L.pad * s, rowH = L.rowH * s, pitch = rowH + L.rowGap * s;
    const float popW = std::max(r.GetWidth(), kMenuMinWidth * s);
    const float popH = rowH * std::max(1, count) +
                       (count > 1 ? L.rowGap * s * (count - 1) : 0.0f) + pad * 2.0f;
    ImGui::SetNextWindowPos(PlaceMenu(r, ImVec2(popW, popH), L.gap * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    if (ImGui::BeginPopup(popupId, ImGuiWindowFlags_NoBackground |
                                       ImGuiWindowFlags_NoScrollWithMouse |
                                       ImGuiWindowFlags_NoScrollbar)) {
        ImDrawList* pdl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImRect box(p, ImVec2(p.x + popW, p.y + popH));
        MenuPop pop(pdl, box, r, ImGui::IsWindowAppearing());
        // Kara .dk-menu has no shadow; a ListLook shadow is drawn when one is set.
        if (L.shadow.w > 0.0f)
            DropShadow(pdl, box, L.radius, L.shadow, L.shadowBlur, L.shadowY);
        pdl->AddRectFilled(box.Min, box.Max, C(L.bg), L.radius * s);
        if (L.border.w > 0.0f)
            InsideStroke(pdl, box, L.radius, C(L.border));
        for (int i = 0; i < count; ++i) {
            ImRect row(ImVec2(p.x + pad, p.y + pad + i * pitch),
                       ImVec2(p.x + popW - pad, p.y + pad + i * pitch + rowH));
            ImGui::SetCursorScreenPos(row.Min);
            ImGui::PushID(i);
            const bool sel = (current && *current == i);
            if (ImGui::InvisibleButton("##jitem", row.GetSize())) {
                if (current && *current != i) {
                    *current = i;
                    result = 1;
                }
                ImGui::CloseCurrentPopup();
            }
            const bool ihov = ImGui::IsItemHovered();
            if (ihov)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (ihov || sel)
                pdl->AddRectFilled(row.Min, row.Max, C(ihov ? L.rowHover : L.rowSelected),
                                   L.rowRadius * s);
            const char* item = items[i] ? items[i] : "";
            DrawFit(pdl, L.role, item, ImGui::FindRenderedTextEnd(item),
                    ImVec2(row.Min.x + L.textX * s, row.Min.y + (L.rowH - 18.0f) * 0.5f * s), 18.0f,
                    C((sel || ihov) ? L.textSelected : L.text), row.GetWidth() - 2.0f * L.textX * s);
            ImGui::PopID();
        }
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + popH));
        ImGui::Dummy(ImVec2(popW, 0));
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    return result;
}

int JoinedTextStepper(const char* idStr, const char* text, float w, bool disabled,
                      bool prevDisabled, bool nextDisabled) {
    return JoinedTextStepper(idStr, text, nullptr, w, disabled, prevDisabled, nextDisabled);
}

int JoinedTextStepper(const char* idStr, const char* text, const char* dimText, float w,
                      bool disabled, bool prevDisabled, bool nextDisabled) {
    // Kara .dk-joined__text: padding 0 12, 500 12 / 18 white; `dimText` is its <b> part ("View 4/5":
    // "4/5" 400 #A6A6A6, one space after the text).
    const float s = S();
    const bool hasDim = dimText && dimText[0];
    const float spaceW = hasDim ? TextWidth(" ", Role::BodyMedium) : 0.0f;
    const float dimW = hasDim ? TextWidth(dimText, Role::Body) : 0.0f;
    if (w == HUG)
        w = std::ceil(TextWidth(text ? text : "", Role::BodyMedium) + spaceW + dimW + 25.0f + 62.0f);
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
    const JoinedRects j = JoinedLayout(r);
    const ImRect& prevRect = j.prev;
    const ImRect& nextRect = j.next;
    ImDrawList* dl = DL();
    int result = 0;
    const bool pDis = disabled || prevDisabled;
    const bool nDis = disabled || nextDisabled;
    ImGui::PushID(idStr);
    ImGuiID prevId = ImGui::GetID("prev");
    bool pHov = false, pHeld = false;
    if (ImGui::ItemAdd(prevRect, prevId)) {
        if (!pDis && SafeButtonBehavior(prevRect, prevId, &pHov, &pHeld))
            result = -1;
        if (pHov && !pDis)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    ImGuiID nextId = ImGui::GetID("next");
    bool nHov = false, nHeld = false;
    if (ImGui::ItemAdd(nextRect, nextId)) {
        if (!nDis && SafeButtonBehavior(nextRect, nextId, &nHov, &nHeld))
            result = 1;
        if (nHov && !nDis)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    ImGui::PopID();
    AlphaScope dim(disabled);
    JoinedChrome(dl, r, j.divX);
    const float ty = r.Min.y + (r.GetHeight() - 18.0f * s) * 0.5f;
    const char* t = text ? text : "";
    const float room = j.main.GetWidth() - 25.0f * s;
    const float drawn = DrawFit(dl, Role::BodyMedium, t, ImGui::FindRenderedTextEnd(t),
                                ImVec2(r.Min.x + 13.0f * s, ty), 18.0f,
                                C(disabled ? theme::text_muted : theme::text_primary), room);
    if (hasDim) {
        const float x = r.Min.x + 13.0f * s + drawn + spaceW * s;
        const float left = r.Min.x + 13.0f * s + room - x;
        if (left > 4.0f * s)
            DrawFit(dl, Role::Body, dimText, ImGui::FindRenderedTextEnd(dimText), ImVec2(x, ty),
                    18.0f, C(theme::text_muted), left);
    }
    JoinedArrow(dl, prevRect, prevId, true, pDis, pHov, pHeld);
    JoinedArrow(dl, nextRect, nextId, false, nDis, nHov, nHeld);
    return result;
}

namespace {
// Spring of the motion.js kind (T = response in s, z = damping ratio), stepped in small sub-steps
// so 60, 144 and 240 Hz behave the same; dt is clamped to 50 ms like motion.js.
void SpringStep(float& x, float& v, float target, float dt, float T, float z) {
    dt = std::min(std::max(dt, 0.0f), 0.05f);
    const float w = 6.2831853f / T;
    const float k = w * w, c = 2.0f * z * w;
    while (dt > 0.0f) {
        const float h = std::min(dt, 1.0f / 480.0f);
        v += (-k * (x - target) - c * v) * h;
        x += v * h;
        dt -= h;
    }
    if (std::abs(x - target) < 0.25f && std::abs(v) < 2.0f) {
        x = target;
        v = 0.0f;
    }
}
} // namespace

namespace {
bool SegmentedImpl(const char* idStr, int* current, const char* const* labels, int count, float w,
                   bool disabled, bool equalCells) {
    if (!labels || count <= 0)
        return false;
    const float s = S();
    const float bh = (g.row.active && g.row.h > 0.0f) ? std::min(34.0f, g.row.h) : 34.0f;
    ImRect r = Place(w, bh);
    ImDrawList* dl = DL();
    AlphaScope dim(disabled);
    // Kara kit.css .dk-seg: #0E0E0E + 1 px #1B1B1B, radius 6, padding 2 inside the rim, items 2 apart,
    // 28 tall (34 - 2 x 3). Items share the width equally; the selected one is 26 px wider
    // (padding 0 13 on a flex-basis 0 item), #29292D, radius 4.
    dl->AddRectFilled(r.Min, r.Max, C(theme::bg_field), 6.0f * s);
    InsideStroke(dl, r, 6.0f, C(theme::border_chip));
    const float pad = 3.0f * s;
    const float gap = 2.0f * s;
    const int n = std::min(count, 16);
    const float innerW = std::max(1.0f, r.GetWidth() - pad * 2.0f - gap * std::max(0, n - 1));
    const int active = (current && *current >= 0 && *current < n) ? *current : 0;
    auto layout = [&](int sel, float* cx, float* cw) {
        const float extra = (n > 1 && !equalCells) ? 26.0f * s : 0.0f;
        const float share = std::max(0.0f, innerW - extra) / float(n);
        float x = r.Min.x + pad;
        for (int i = 0; i < n; ++i) {
            cw[i] = share + (i == sel ? extra : 0.0f);
            cx[i] = x;
            x += cw[i] + gap;
        }
    };
    float cellX[16]{}, cellW[16]{};
    layout(active, cellX, cellW);
    bool changed = false;
    ImGui::PushID(idStr);
    // The glide (kit.js segmented): the fill and every label ride from where they were to their new
    // places on the `thumb` spring (T .20, z .9). Offsets are kept relative to the rest layout so a
    // drawer that slides never drags them along.
    ImGuiStorage* st = ImGui::GetStateStorage();
    const ImGuiID lastKey = ImGui::GetID("##seg_last");
    const ImGuiID thumbKey = ImGui::GetID("##seg_thumb_x");
    const ImGuiID thumbVKey = ImGui::GetID("##seg_thumb_v");
    const int last = st->GetInt(lastKey, active);
    float thumbOff = st->GetFloat(thumbKey, 0.0f), thumbV = st->GetFloat(thumbVKey, 0.0f);
    float labelOff[16]{}, labelV[16]{};
    for (int i = 0; i < n; ++i) {
        labelOff[i] = st->GetFloat(ImGui::GetID(1000 + i), 0.0f);
        labelV[i] = st->GetFloat(ImGui::GetID(2000 + i), 0.0f);
    }
    if (last != active && last >= 0 && last < n) {
        float oldX[16]{}, oldW[16]{};
        layout(last, oldX, oldW);
        // where the fill and the labels are on screen now -> offsets from their new rest places
        thumbOff = (oldX[last] + thumbOff) - cellX[active];
        for (int i = 0; i < n; ++i)
            labelOff[i] = (oldX[i] + oldW[i] * 0.5f + labelOff[i]) - (cellX[i] + cellW[i] * 0.5f);
    }
    st->SetInt(lastKey, active);
    const float dt = ImGui::GetIO().DeltaTime;
    SpringStep(thumbOff, thumbV, 0.0f, dt, 0.20f, 0.9f);
    for (int i = 0; i < n; ++i)
        SpringStep(labelOff[i], labelV[i], 0.0f, dt, 0.20f, 0.9f);
    st->SetFloat(thumbKey, thumbOff);
    st->SetFloat(thumbVKey, thumbV);
    for (int i = 0; i < n; ++i) {
        st->SetFloat(ImGui::GetID(1000 + i), labelOff[i]);
        st->SetFloat(ImGui::GetID(2000 + i), labelV[i]);
    }
    // walls: the fill never leaves the track
    float tx = cellX[active] + thumbOff;
    tx = ImClamp(tx, cellX[0], cellX[n - 1] + cellW[n - 1] - cellW[active]);
    dl->AddRectFilled(ImVec2(tx, r.Min.y + pad), ImVec2(tx + cellW[active], r.Max.y - pad),
                      C(theme::button_default), 4.0f * s);
    // Hit cells stay equal shares whatever is selected: the selected item's extra 26 px and the label glide are
    // looks only, so a quick second click at the same spot never lands on a neighbour.
    const float eqW = innerW / float(n);
    for (int i = 0; i < n; ++i) {
        const ImRect cell(ImVec2(cellX[i], r.Min.y + pad),
                          ImVec2(cellX[i] + cellW[i], r.Max.y - pad));
        const float hx = r.Min.x + pad + float(i) * (eqW + gap);
        const ImRect hit(ImVec2(hx, r.Min.y + pad), ImVec2(hx + eqW, r.Max.y - pad));
        ImGuiID cid = ImGui::GetID(i);
        bool hov = false, held = false;
        if (ImGui::ItemAdd(hit, cid)) {
            // a segment has no pressed look: the selection is the answer
            if (!disabled && SafeButtonBehavior(hit, cid, &hov, &held)) {
                if (current && *current != i) {
                    *current = i;
                    changed = true;
                }
            }
            if (hov && !disabled)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        const HoverPress hp = HoverT(cid, !disabled && hov, false);
        const bool sel = (i == active);
        const ImVec4 ink = disabled ? (sel ? theme::text_primary : theme::text_muted)
                           : sel    ? theme::text_primary
                                    : theme::Mix(theme::text_muted, theme::text_hover, hp.hover);
        const char* e = ImGui::FindRenderedTextEnd(labels[i]);
        const float tw = WidthRange(labels[i], e, Role::Body) * s;
        const float room = cell.GetWidth() - ((sel && !equalCells) ? 26.0f * s : 4.0f * s);
        const float shown = std::min(tw, room);
        DrawFit(dl, Role::Body, labels[i], e,
                ImVec2(std::floor(cell.Min.x + (cell.GetWidth() - shown) * 0.5f + labelOff[i]),
                       cell.Min.y + (cell.GetHeight() - 18.0f * s) * 0.5f),
                18.0f, C(ink), room);
    }
    ImGui::PopID();
    return changed;
}

} // namespace

bool Segmented(const char* idStr, int* current, const char* const* labels, int count, float w,
               bool disabled) {
    return SegmentedImpl(idStr, current, labels, count, w, disabled, false);
}

bool Segmented(const char* idStr, int* current, const char* const* labels, int count, float w,
               bool disabled, bool equalCells) {
    return SegmentedImpl(idStr, current, labels, count, w, disabled, equalCells);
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
    // Kara kit.js tabs: the 2 px white underline glides to the new tab, x and width on the `thumb`
    // spring (T .20, z .9). Kept as offsets from the selected tab so a sliding drawer never drags it.
    float selX = r.Min.x, selW = 0.0f;
    {
        float cx = r.Min.x;
        for (int i = 0; i < count; ++i) {
            const float tw = std::ceil(TextWidth(labels[i], Role::Body) * s);
            if (i == active) {
                selX = cx;
                selW = tw;
            }
            cx += tw + gap * s;
        }
    }
    ImGuiStorage* st = ImGui::GetStateStorage();
    const ImGuiID kLast = ImGui::GetID("##tabs_last"), kX = ImGui::GetID("##tabs_x"),
                  kXV = ImGui::GetID("##tabs_xv"), kW = ImGui::GetID("##tabs_w"),
                  kWV = ImGui::GetID("##tabs_wv");
    const int last = st->GetInt(kLast, active);
    float offX = st->GetFloat(kX, 0.0f), velX = st->GetFloat(kXV, 0.0f);
    float offW = st->GetFloat(kW, 0.0f), velW = st->GetFloat(kWV, 0.0f);
    if (last != active && last >= 0 && last < count) {
        float cx = r.Min.x, oldX = r.Min.x, oldW = 0.0f;
        for (int i = 0; i < count; ++i) {
            const float tw = std::ceil(TextWidth(labels[i], Role::Body) * s);
            if (i == last) {
                oldX = cx;
                oldW = tw;
            }
            cx += tw + gap * s;
        }
        offX = (oldX + offX) - selX;
        offW = (oldW + offW) - selW;
    }
    st->SetInt(kLast, active);
    SpringStep(offX, velX, 0.0f, ImGui::GetIO().DeltaTime, 0.20f, 0.9f);
    SpringStep(offW, velW, 0.0f, ImGui::GetIO().DeltaTime, 0.20f, 0.9f);
    st->SetFloat(kX, offX);
    st->SetFloat(kXV, velX);
    st->SetFloat(kW, offW);
    st->SetFloat(kWV, velW);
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
        x += tw + gap * s;
    }
    {
        const float ux = selX + offX, uw = std::max(1.0f, selW + offW);
        dl->AddRectFilled(ImVec2(ux, r.Max.y - 2.0f * s), ImVec2(ux + uw, r.Max.y),
                          C(theme::text_primary), 1.0f * s);
    }
    ImGui::PopID();
    return changed;
}

bool BeginListWell(const char* idStr, float w, float h) {
    const float s = S();
    ImRect r = Place(w, h);
    ImDrawList* dl = DL();
    // Kara kit.css .dk-well: #0E0E0E + 1 px #29292D, radius 4, a 2 px #29292D scroll thumb.
    dl->AddRectFilled(r.Min, r.Max, C(theme::bg_field), 4.0f * s);
    InsideStroke(dl, r, 4.0f, C(theme::border_default));
    ImGui::SetCursorScreenPos(ImVec2(r.Min.x + 1.0f * s, r.Min.y + 1.0f * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, theme::border_default);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, theme::button_hover);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, theme::text_muted);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, std::max(2.0f, std::round(2.0f * s)));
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
    // 1 px bottom hairline (#29292D)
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
    // Kara kit.css .dk-info: one (i) everywhere, 13 px, stroke 1, #8B8B93 -> white on hover; centred
    // in the 16 px hit box so layouts that reserve kInfoButtonSize keep their places.
    const float inset = (kInfoButtonSize - 13.0f) * 0.5f * S();
    PaintInfoGlyph(dl, ImVec2(o.x + inset, o.y + inset), 13.0f, false, hovered ? 1.0f : 0.0f);
}

bool InfoButton(const char* id, const char* tooltip) {
    ImRect r = Place(kInfoButtonSize, kInfoButtonSize);
    const ImGuiID gid = ImGui::GetID(id ? id : "##info-button");
    if (!ImGui::ItemAdd(r, gid))
        return false;
    const bool hov = ClaimHover(r, gid); // pressing it never drags the drawer
    const float inset = (kInfoButtonSize - 13.0f) * 0.5f * S();
    PaintInfoGlyph(DL(), ImVec2(r.Min.x + inset, r.Min.y + inset), 13.0f, false,
                   HoverT(gid, hov, false).hover);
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
                    // Kara neutral keycap: dark bottom bevel, #242428 face, #3A3A40 border.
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
HeroPortraitFn gHeroPortraitFn = nullptr;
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
        // Kara neutral charcoal card (#17171A), optional halftone/emblem watermark,
        // subtle neutral rim (#29292D) — zero navy or cobalt tint.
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
    bool instant = false; // warm: the next tooltip is simply there (Kara kit.js showTip)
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
ImVec2 PlaceAnchoredTooltip(const ImRect& anchor, ImVec2 size, ImVec2 disp, float s,
                            bool* outAbove = nullptr) {
    const float margin = 8.0f * s;
    const float gap = 6.0f * s;
    // Kara kit.js showTip: the bubble hangs 6 px under its control, its left edge 16 px left of the
    // control's middle; it goes 6 px above the control when it would pass the bottom margin.
    float x = std::round((anchor.Min.x + anchor.Max.x) * 0.5f - 16.0f * s);
    float y = std::round(anchor.Max.y + gap);
    bool above = false;
    if (disp.y > 0.0f && y + size.y > disp.y - margin) {
        y = std::round(anchor.Min.y - gap - size.y);
        above = true;
    }
    if (outAbove)
        *outAbove = above;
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
    // Kara .dk-tip: #17171A, radius 7, padding 6 / 10, Inter 400 12 / 16 white, no rim and no
    // shadow; hung under the hovered control (above it near the bottom). Motion (kit.js): after the
    // hover delay it fades in over --t-tip-in (120 ms) from scale .97 and 2 px nearer its control;
    // while tooltips are warm (one showing, or one gone less than warmGrace ago) the next one is
    // simply there, no delay and no animation.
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
    float enter = 1.0f; // 0 -> 1 over the fade-in: scale .97 -> 1, 2 px nearer -> in place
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
            rt.instant = warm;
            rt.has_latched = false;
        }
        rt.last_req_frame = frame;
        const double elapsed = now - rt.hover_start;
        if (elapsed < double(look.hoverDelay))
            return;
        rt.last_shown_frame = frame;
        rt.warm_until = now + double(look.warmGrace);
        if (!rt.instant) {
            const float t_in =
                ImClamp(float((elapsed - double(look.hoverDelay)) / 0.12), 0.0f, 1.0f);
            const float ease = 1.0f - (1.0f - t_in) * (1.0f - t_in) * (1.0f - t_in);
            alpha = ease;
            enter = ease;
        }
    }

    ImVec2 pos;
    bool above = false;
    ImRect placedAnchor(io.MousePos, io.MousePos);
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
        pos = PlaceAnchoredTooltip(anchor, size, io.DisplaySize, s, &above);
        placedAnchor = anchor;
    }
    const ImVec2 drawn_pos = pos;
    ImGui::SetNextWindowPos(drawn_pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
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
        // It grows out of its control: the origin is on the edge facing the control, under the
        // control's middle; it starts 2 px nearer the control.
        const float ox = ImClamp((placedAnchor.Min.x + placedAnchor.Max.x) * 0.5f, box.Min.x, box.Max.x);
        const ImVec2 origin(ox, above ? box.Max.y : box.Min.y);
        const float nearer = (1.0f - enter) * 2.0f * s * (above ? 1.0f : -1.0f);
        const int v0 = dl->VtxBuffer.Size;
        if (look.shadow.w > 0.0f) // a look that asks for a Figma shadow still gets it
            DropShadow(dl, box, 7.0f, mul_alpha(look.shadow), look.shadowBlur, look.shadowY);
        dl->AddRectFilled(box.Min, box.Max, C(mul_alpha(theme::bg_field_soft)), 7.0f * s);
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
        if (enter < 0.999f) {
            const float k = 0.97f + 0.03f * enter;
            for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
                ImVec2& q = dl->VtxBuffer[i].pos;
                q.x = origin.x + (q.x - origin.x) * k;
                q.y = origin.y + (q.y - origin.y) * k + nearer;
            }
        }
        ImGui::Dummy(size);
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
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
    const float exact = rail_kit::ExactFontPixelSize(unsigned(role));
    return exact > 0.0f ? exact : (Get(role)->FontSize / rail_kit::AtlasScale());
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
