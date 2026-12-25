#pragma once
#include "imgui.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include "imgui_internal.h"
#include "dolly_rail_theme.hpp"
#include "dolly_rail_fonts.hpp"

namespace dolly::rail_kit {
namespace theme = dolly::rail_theme;
namespace fonts = dolly::rail_fonts;

// Kara prototype kit.css hover/fade durations: 70 ms in / 150 ms out.
constexpr float kFadeInTau = 0.023f;  // 95% at ~70 ms
constexpr float kFadeOutTau = 0.050f; // 95% at ~150 ms
inline float Fade(float current, float target, float dt) noexcept {
    dt = std::min(std::max(dt, 0.0f), 0.05f);
    const float tau = target > current ? kFadeInTau : kFadeOutTau;
    current += (target - current) * (1.0f - std::exp(-dt / tau));
    return std::abs(target - current) < 0.002f ? target : current;
}
struct HoverPress {
    float hover = 0.0f;
    float press = 0.0f;
};
HoverPress HoverT(ImGuiID id, bool hovered, bool held);

using fonts::Role;

struct ContextState;
class Context {
public:
    Context();
    ~Context();
    std::unique_ptr<ContextState> state;
};
class Scope {
    ContextState* previous_;

public:
    explicit Scope(Context& context);
    ~Scope();
};
void SetFonts(ImFont* body, ImFont* medium, ImFont* small, ImFont* chip, ImFont* title,
              float atlas_scale = 1, ImFont* label = nullptr,
              const float* exact_design_px = nullptr);

constexpr float HUG = -1.0e9f;

enum class Align { Left, Center, Right };
enum class Btn {
    Secondary,
    Primary,
    Quiet,
    Field,
    Danger
};
enum class Dir { Left, Right };
enum class KeycapState { Default, Listening, Empty };

void SetScale(float s);
float Scale();
float ExactWindowFontScale(const ImFont* font, float px);
inline float Px(float design) {
    return design * Scale();
}
void BeginRegion(ImVec2 originScreen, float widthDesign);
float EndRegion();

void VGap(float h);
void BeginRow(float height = 34.0f, float gap = 8.0f);
void EndRow();
void HGap(float w);
void Spring(float trailingWidth);
void BeginColumns(float gap = 30.0f, float leftWidth = 0.0f);
void NextColumn();
void EndColumns();
void BeginInset(float pad);
void EndInset(float pad);
float Avail();
void At(float x, float y);
ImRect Place(float w, float h);
float CursorY();
ImVec2 CursorScreenPos();

float TextWidth(const char* text, Role r = Role::Body);
std::string FitText(std::string_view text, float maxWidthDesign, Role r = Role::Small,
                    const char* ellipsis = nullptr);
void PaintText(ImDrawList* dl, Role r, const char* text, ImVec2 boxTopLeft, float lineHeight,
               ImU32 col);
void Text(const char* text, const ImVec4& col = theme::text_primary, Role r = Role::Body,
          float lineHeight = 18.0f, float w = HUG, Align a = Align::Left);
inline void Label(const char* text, float w = HUG) {
    Text(text, theme::text_muted, Role::Body, 18.0f, w);
}

void SectionTitle(const char* title, const char* info = nullptr, const char* detail = nullptr);
void Divider();
void FooterRow(const char* status = nullptr);
// Kara's notice (Campaths "Finish recording before editing cameras."): bg/field, radius 4, padding 8 / 10,
// 13 px info icon, 8 px, Inter 12 / 16 text that wraps; `w` as for other widgets (0 = full width).
void Notice(const char* text, const ImVec4& textCol = theme::text_primary, float w = 0.0f);
void StaticInfoIcon(ImDrawList* dl, ImVec2 topLeft,
                    ImU32 col);

bool Button(
    const char* label, float w = HUG, Btn type = Btn::Secondary, bool disabled = false,
    Align align = Align::Center, const char* inlineShortcut = nullptr);
bool ChevronButton(const char* id, Dir dir, bool disabled = false,
                   bool fieldFill = false);
bool ArrowButton(const char* id, Dir dir, bool quiet = false,
                 bool disabled = false);
bool Dropdown(const char* id, int* current, const char* const* items, int count, float w = 0,
              bool disabled = false, ImTextureID leadingIcon = (ImTextureID)0);
bool BeginPopupMenu(const char* id, ImGuiWindowFlags flags = 0);
bool BeginPopupContextMenu(const char* id = nullptr,
                           ImGuiPopupFlags popup_flags = ImGuiPopupFlags_MouseButtonRight);
void EndPopupMenu();
int JoinedStepper(const char* id, int* current, const char* const* items, int count, float w = 0,
                  bool disabled = false, ImTextureID leadingIcon = (ImTextureID)0,
                  bool prevDisabled = false, bool nextDisabled = false);
int JoinedTextStepper(const char* id, const char* text, float w = 0, bool disabled = false,
                      bool prevDisabled = false, bool nextDisabled = false);
bool Segmented(const char* id, int* current, const char* const* labels, int count, float w = 0,
               bool disabled = false);
bool UnderlineTabs(const char* id, int* current, const char* const* labels, int count,
                   float gap = 20.0f);
bool BeginListWell(const char* id, float w, float h);
void EndListWell();
bool ListRow(const char* id, const char* primary, const char* secondary, const char* trailing,
             bool selected, float rowHeight = 34.0f, ImTextureID leadingIcon = (ImTextureID)0,
             bool* outHovered = nullptr, ImRect* outRect = nullptr);
void Field(const char* value, float w = 0, bool disabled = false);
bool InputField(const char* id, char* buf, int bufSize, float w = 0);
bool Slider(const char* id, float* v, float vmin, float vmax, float w = 0,
            bool disabled = false);
bool SliderRow(const char* label, float* v, float vmin, float vmax, const char* fmt = "%.0f",
               bool disabled = false);
bool Checkbox(const char* label, bool* v, bool disabled = false);
bool Disclosure(const char* label, bool* open);
bool SectionDisclosure(const char* label, bool* open, float hit_width = HUG, float pad_top = 0.0f,
                       float pad_bottom = 0.0f, const char* summary = nullptr);
bool Tab(const char* label, bool selected, float w = HUG,
         bool disabled = false);
void ShortcutChip(const char* keys, float w = HUG);
bool Keycap(const char* id, const char* keys, float w = 140.0f,
            KeycapState s = KeycapState::Default);
void InfoIcon(const char* tooltip);
bool InfoButton(const char* id, const char* tooltip);
void PaintInfoButton(ImDrawList* dl, ImVec2 topLeft, bool hovered);
void PaintInfinity(ImDrawList* dl, ImVec2 centre, float width, ImU32 col, float thickness);
constexpr float kInfoButtonSize = 16.0f;
void ItemTooltip(const char* text);
void ShowTooltip(const char* text);
void ShowTooltip(const char* text, const ImRect& anchor);
void ShowTooltipImmediate(const char* text);
ImVec2 MeasureTooltip(const char* text, int* lineCount = nullptr);
// Where an at-offset info bubble of `size` opens for `mouse`, clamped inside `disp` on all four edges.
ImVec2 PlaceTooltip(ImVec2 mouse, ImVec2 size, ImVec2 disp);
bool LastTooltip(ImRect* out);

// A structured help card: a Title header with a "Shortcuts & gestures" caption, then sections (each on its own
// translucent sub-card with an accent pip and uppercase Chip header) of "gesture  action" rows (bevelled keycap
// chips, silver Body action column), in up to two columns on Kara's textured navy card (radius 8, layered drop
// shadow, cobalt top hairline). It opens above `anchor` (screen px; below when there is no room), right-aligned to it, and always
// stays inside the display.
struct HelpRow {
    const char* keys;
    const char* action;
};
struct HelpSection {
    const char* title;
    const HelpRow* rows;
    int count;
    int column;
};
void ShowHelpCard(const char* title, const HelpSection* sections, int count, const ImRect& anchor);
bool InfoButton(const char* id, const char* title, const HelpSection* sections, int count);
bool LastHelpCard(ImRect* out);
// Kara's help card art: the atmospheric backdrop texture tinted across the card and the Deadlock compass emblem
// watermarked in its bottom-right corner (0 = none; the card falls back to its plain navy fill).
void SetHelpCardArt(ImTextureID backdrop, ImTextureID emblem);
using HeroPortraitFn = ImTextureID (*)(const char* model_path) noexcept;
void SetHeroPortraitProvider(HeroPortraitFn fn);
ImTextureID HeroPortraitTexture(const char* model_path) noexcept;

void Placeholder(const char* name, float height);

using FooterSlotFn = void (*)(const char* status, float width);
void SetFooterSlot(FooterSlotFn fn);

void RegisterTooltip(const char* label, const char* text);

struct ListLook {
    ImVec4 bg = theme::bg_surface;
    ImVec4 border = theme::border_default;
    float radius = 6.0f, pad = 4.0f, rowH = 30.0f, rowRadius = 4.0f,
          gap = 4.0f;
    float textX = 9.0f;
    ImVec4 rowSelected = theme::button_default, rowHover = theme::button_hover;
    ImVec4 text = theme::text_muted, textSelected = theme::text_primary,
           textEmpty = theme::text_dim;
    Role role = Role::Body;
    // Added for group D (Kara's lists [design reference]): space between rows, and a Figma DROP_SHADOW under the list
    // (alpha 0 = none; blur and y offset in design px). The defaults keep the look above.
    float rowGap = 0.0f;
    ImVec4 shadow = ImVec4(0, 0, 0, 0);
    float shadowBlur = 0.0f, shadowY = 0.0f;
};
ListLook& DropdownListLook();

struct TooltipLook {
    bool atOffset = false; // true: bubble top-left at pointer + offset (design px), kept on screen
    ImVec2 offset = ImVec2(0, 0);
    bool fullWrapWidth =
        false; // wrapped text: bubble = wrap width + padding (Figma's fixed 300 px text box)
    ImVec4 shadow =
        ImVec4(0, 0, 0, 0); // Figma DROP_SHADOW (alpha 0 = none); blur and y offset in design px
    float shadowBlur = 0.0f, shadowY = 0.0f;
    float hoverDelay = 0.0f;
    float warmGrace = 0.25f;
};
TooltipLook& Tooltips();

// Soft drop shadow of a rounded rect `r` (screen px; Figma DROP_SHADOW with spread 0: colour, blur, y offset in
// design px), drawn on `dl` even outside its window. Draw it before the shape it belongs to.
void DropShadow(ImDrawList* dl, const ImRect& r, float radius, const ImVec4& col, float blur,
                float offsetY);

void OverrideItems(const char* id, const char* const* items, int count,
                   const char* closedFormat = nullptr, const char* emptyText = nullptr);

// Shared Kara dock chrome: vertical lane-height resizer, overview zoom/pan thumb, and PAVA chip layout.
bool DrawSideResizer(ImDrawList* dl, ImVec2 s_min, ImVec2 s_max, float s, const char* id,
                     bool& dragging, float& grab_y, float& origin_h, float& lane_h,
                     const char* tooltip, float min_btn_h = 0.0f);
void DrawOverviewThumb(ImDrawList* dl, ImVec2 thumb_min, ImVec2 thumb_max, float play_x_px,
                       float bar_top_px, float bar_bot_px, float play_ext_px, float s,
                       bool outline_hot, int drag_mode, bool bar_hovered, int hover_part,
                       bool show_tip, const ImRect* tip_anchor = nullptr);
void SolvePavaChips(const float* raw_x, const float* width, const float* weight, float* out_x,
                    std::size_t n, float gap = 2.0f);

// Kara `.dk-toast` floating banner (kit.css:352-359) with optional Secondary action button.
// Returns true when the action button is clicked.
bool ToastBanner(const char* id, const char* message, const char* actionLabel, ImVec2 centerTopPx,
                 float fontScale = 1.0f);

// Kara `.dl-mpill` compact viewport badge (overlay.css:391-395) drawn on `dl`.
void ViewportBadge(ImDrawList* dl, ImVec2 topLeftPx, const char* text);

}
