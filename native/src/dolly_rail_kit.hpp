#pragma once
// Shared widget kit matching the Figma "Overlay · rail" kit and the Dolly Redesign components.
//
// Units: every size/position argument is in Figma design px; the kit multiplies by the UI scale.
// Layout mirrors Figma auto-layout: content flows top-down inside a region (a drawer's content area),
// rows lay children out left-to-right and centre them vertically, gaps are explicit (no implicit spacing).
//
// Width arguments:  > 0 fixed width,  0 fill the rest of the row/column,  < 0 fill minus |w|,  HUG = fit content.
#include "imgui.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include "imgui_internal.h" // ImRect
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
// Per-widget smooth hover/press channel: fast in (kFadeInTau), slow out (kFadeOutTau),
// instant press (1.0 on mouse-down, fades back with kFadeOutTau on release).
HoverPress HoverT(ImGuiID id, bool hovered, bool held);

using fonts::Role;

struct ContextState;
class Context {
public:
    Context();
    ~Context();
    std::unique_ptr<ContextState> state;
};
// One binding per draw call; persistent edit/layout state belongs to OverlayPanel.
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
}; // Field = bg/field fill, white label; Danger = quiet/toolbar danger red (#E0705F)
enum class Dir { Left, Right };
enum class KeycapState { Default, Listening, Empty };

// ---- scale & regions (the shell sets these up; drawers normally don't call them) -------------
void SetScale(float s);
float Scale();
// The SetWindowFontScale that draws `font` at exactly `px` screen pixels in the
// current window. A child window inherits its parents' window font scale
// (ImGui's FontWindowScaleParents), so this divides it out: typed text inside a
// scrolling drawer is the same size and atlas-to-screen ratio as PaintText.
float ExactWindowFontScale(const ImFont* font, float px);
inline float Px(float design) {
    return design * Scale();
}
void BeginRegion(ImVec2 originScreen, float widthDesign); // origin snapped to whole pixels
float EndRegion();                                        // returns the used height (design px)

// ---- layout ---------------------------------------------------------------------------------
void VGap(float h);                                    // vertical gap between stacked items
void BeginRow(float height = 34.0f, float gap = 8.0f); // children centred vertically in `height`
void EndRow();
float RowHeight(); // the open row's height (design px), 0 outside a row
void HGap(float w);               // extra horizontal space inside a row
void Spring(float trailingWidth); // next items end flush right; pass their total width incl. gaps
void BeginColumns(float gap = 30.0f, float leftWidth = 0.0f); // two columns (0 = equal split)
void NextColumn();
void EndColumns();              // continues below the taller column
void BeginInset(float pad);     // inset single column by `pad` on all 4 sides (for sub-cards)
void EndInset(float pad);       // closes inset and advances parent Y past bottom `pad`
float Avail();                  // design px left in the current row / column
void At(float x, float y);      // place only the next item at (x, y) from the region origin
ImRect Place(float w, float h); // reserve an item rect (screen px); used by custom widgets
float CursorY();                // design px from the region top

// ---- text -----------------------------------------------------------------------------------
float TextWidth(const char* text, Role r = Role::Body); // design px, text up to "##"
// Draws text in a Figma text box whose top-left is `boxTopLeft` (screen px) with the given line height.
void PaintText(ImDrawList* dl, Role r, const char* text, ImVec2 boxTopLeft, float lineHeight,
               ImU32 col);
// PaintText cut to `maxW` screen px with "..." (Kara text-overflow: ellipsis; whole UTF-8 characters, the
// part before ## only). Returns the drawn width in screen px.
float PaintFit(ImDrawList* dl, Role r, const char* text, ImVec2 boxTopLeft, float lineHeight, ImU32 col,
               float maxW);
void Text(const char* text, const ImVec4& col = theme::text_primary, Role r = Role::Body,
          float lineHeight = 18.0f, float w = HUG, Align a = Align::Left);
inline void Label(const char* text, float w = HUG) {
    Text(text, theme::text_muted, Role::Body, 18.0f, w);
}

// ---- composites -----------------------------------------------------------------------------
// Title row (18 tall, full width): VALVE Oracle 18 title (Kara .dk-stitle), optional info icon 6 px after it (hover shows
// `info` as a tooltip), optional dim detail text flush right ("5 saved").
void SectionTitle(const char* title, const char* info = nullptr, const char* detail = nullptr);
void Divider(); // 1 px --c-divider (#161616) line, full width (Kara .dk-divider)
// Rail / Footer row [design reference]: Stop / restore + Backspace chip, status slot ... F7 chip + Console (30 tall, full width).
// `status`: dim text 94 wide in the status slot, 8 px after the chip (Look: "ReShade not set"). The Layout
// button is gone (Kara removed it).
void FooterRow(const char* status = nullptr);
// Kara's hint box (library.js .lib-notice, Campaths "Finish recording before editing cameras."): #17171A + 1 px
// #29292D, radius 4, padding 8 / 10, the 13 px (i) and Inter 12 / 16 text that wraps, both in `textCol` (default
// #8B8B93, the prototype's); `w` as for other widgets (0 = full width).
void Notice(const char* text, const ImVec4& textCol = theme::text_dim, float w = 0.0f);
void StaticInfoIcon(ImDrawList* dl, ImVec2 topLeft,
                    ImU32 col); // Dolly / Info icon 13x13, no tooltip

// ---- widgets (return true when clicked / changed) --------------------------------------------
bool Button(
    const char* label, float w = HUG, Btn type = Btn::Secondary, bool disabled = false,
    Align align = Align::Center, const char* inlineShortcut = nullptr);
bool ChevronButton(const char* id, Dir dir, bool disabled = false,
                   bool fieldFill = false); // Button / Chevron 34x34
bool ArrowButton(const char* id, Dir dir, bool quiet = false,
                 bool disabled = false); // Overlay / Arrow button 34x34
bool Dropdown(const char* id, int* current, const char* const* items, int count, float w = 0,
              bool disabled = false, ImTextureID leadingIcon = (ImTextureID)0);
// Kara joined stepper [ value v | < > ] inside one 34 px #0E0E0E + #29292D box (.dk-joined: divider 62 from the
// right, two 28 px arrows; the picker menu is at least kMenuMinWidth wide, under the box or above it).
// Returns 1 if dropdown changed, -1 if Prev clicked, +2 if Next clicked, 0 otherwise.
int JoinedStepper(const char* id, int* current, const char* const* items, int count, float w = 0,
                  bool disabled = false, ImTextureID leadingIcon = (ImTextureID)0,
                  bool prevDisabled = false, bool nextDisabled = false);
// Joined text stepper [ label | < > ] (e.g. Camera View "2/5", Campaths pager "1-4 of 4").
// Returns -1 if Prev clicked, +1 if Next clicked, 0 otherwise.
int JoinedTextStepper(const char* id, const char* text, float w = 0, bool disabled = false,
                      bool prevDisabled = false, bool nextDisabled = false);
// The same with a quieter second part (Kara .dk-joined__text <b>): "View" + "4/5" draws "View 4/5" with "4/5" in
// 400 #A6A6A6. HUG width = text + space + dimText + 87.
int JoinedTextStepper(const char* id, const char* text, const char* dimText, float w,
                      bool disabled = false, bool prevDisabled = false, bool nextDisabled = false);
// Kara segmented control: 34 px #0E0E0E + 1 px #1B1B1B container, 28 px items 2 apart; the items share the width
// and the selected one is 26 px wider; the #29292D fill and the labels glide on the `thumb` spring. The hit cells
// are equal shares whatever is selected, so they never move under the pointer.
bool Segmented(const char* id, int* current, const char* const* labels, int count, float w = 0,
               bool disabled = false);
// `equalCells`: every item the same width, the selected one too (Kara rig.js .rig-eq: Limb, Hand, Base pose).
bool Segmented(const char* id, int* current, const char* const* labels, int count, float w,
               bool disabled, bool equalCells);
// Kara underlined page tabs (Library: Props/Characters/Lights/Audio, Rig: Pose/Clips/Cloth).
bool UnderlineTabs(const char* id, int* current, const char* const* labels, int count,
                   float gap = 20.0f);
// Kara unified list well (#0E0E0E, 1 px #29292D border, radius 4, 2 px #29292D scrollbar) & rows
// (34/40/48 px tall, 8 px L/R pad, 1 px #29292D bottom hairline, #17171A hover, #1F2027 selected).
bool BeginListWell(const char* id, float w, float h);
void EndListWell();
bool ListRow(const char* id, const char* primary, const char* secondary, const char* trailing,
             bool selected, float rowHeight = 34.0f, ImTextureID leadingIcon = (ImTextureID)0,
             bool* outHovered = nullptr, ImRect* outRect = nullptr);
// Read-only field (Kara .dl-readonly): 34 #0E0E0E + #29292D, 400 12 / 18 #A6A6A6 value ending in "...".
void Field(const char* value, float w = 0, bool disabled = false);
// Kara scene.js cutPath for long model paths: "models/.../file" (the first folder and the file stay); a file
// name over 28 characters keeps its first and last 13. Writes into `out` and returns it (use before Field).
const char* CutPath(const char* path, char* out, size_t outSize);
bool InputField(const char* id, char* buf, int bufSize, float w = 0); // same look, editable
// 12 tall. Disabled, the track, fill and thumb show at `disabledAlpha`, blended against the card and drawn
// opaque (one solid thumb colour, kit.css .5).
bool Slider(const char* id, float* v, float vmin, float vmax, float w = 0, bool disabled = false,
            float disabledAlpha = 0.5f);
// Label + value row (18 tall) with a slider 15 px below (Kara .dk-slider--stacked): "Movement speed ... 400".
bool SliderRow(const char* label, float* v, float vmin, float vmax, const char* fmt = "%.0f",
               bool disabled = false);
bool Checkbox(const char* label, bool* v, bool disabled = false); // 18 tall
// Disclosure row (18 tall, Kara .dk-disc Weight = Body): 8 px #A6A6A6 chevron + 6 px gap + label (#A6A6A6
// closed, white open). Hugs its label.
bool Disclosure(const char* label, bool* open);
// The same row `w` wide (0 = the rest of the row / column) with `summary` (11 px #8B8B93) at its end
// ("Beam and shadows ...... Soft, 2 casters"); the label ends in "..." before the summary.
bool Disclosure(const char* label, bool* open, const char* summary, float w = 0.0f);
// Section collapsible (Kara overlay.css section title row): Role::Title white (open or collapsed), optional
// 11 px #8B8B93 summary 8 px before the tool, and the trailing 24x24 #29292D tool flush right with a 16 px
// chevron (always there when collapsed; open, it fades in once the pointer stays 120 ms on the row).
bool SectionDisclosure(const char* label, bool* open, float hit_width = HUG, float pad_top = 0.0f,
                       float pad_bottom = 0.0f, const char* summary = nullptr);
bool Tab(const char* label, bool selected, float w = HUG,
         bool disabled = false); // Dolly / Tab 30 tall (disabled: dim label, no press)
// Kara .dk-chip: 34 tall (32 in a 32 row: no fill, #29292D rim), at least 34 wide, 500 11 #A6A6A6 centred.
void ShortcutChip(const char* keys, float w = HUG);
bool Keycap(const char* id, const char* keys, float w = 140.0f,
            KeycapState s = KeycapState::Default);
void InfoIcon(const char* tooltip); // 13x13, tooltip on hover
// Kara's (i) button: a 16 px hit box with the .dk-info glyph (13 px, stroke 1, #8B8B93, white on hover) centred in
// it, a vector "i" (no font glyph); `tooltip` on hover.
// In a row like any widget; returns whether it is hovered.
bool InfoButton(const char* id, const char* tooltip);
// The same button at `topLeft` (screen px) on `dl`, for hand-laid headers; `hovered` brightens it.
void PaintInfoButton(ImDrawList* dl, ImVec2 topLeft, bool hovered);
// A vector infinity sign (a lemniscate, no font glyph) `width` screen px wide around `centre`: the
// read-only "Seamless" loop badge on clips.
void PaintInfinity(ImDrawList* dl, ImVec2 centre, float width, ImU32 col, float thickness);
constexpr float kInfoButtonSize = 16.0f;
void ItemTooltip(const char* text); // call right after any item: Kara info-bubble tooltip on hover
void ShowTooltip(const char* text); // the Kara info bubble, hung under the hovered control (above it near the bottom)
void ShowTooltip(const char* text, const ImRect& anchor); // explicit screen-px anchor rect
void ShowTooltipImmediate(const char* text); // live drag/scrub readout (bypasses hover delay & drag suppression)
// The info bubble's box for `text` (screen px at the current scale): explicit '\n' paragraphs, each word-wrapped, so
// the height always covers every drawn line; `lineCount` receives the line count.
ImVec2 MeasureTooltip(const char* text, int* lineCount = nullptr);
// Where an at-offset info bubble of `size` opens for `mouse`, clamped inside `disp` on all four edges.
ImVec2 PlaceTooltip(ImVec2 mouse, ImVec2 size, ImVec2 disp);
// The info bubble drawn this frame (screen px; rendered-UI regressions), false before any.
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
    int column; // 0 left, 1 right
};
void ShowHelpCard(const char* title, const HelpSection* sections, int count, const ImRect& anchor);
// Kara's (i) button that shows a help card on hover; returns whether it is hovered.
bool InfoButton(const char* id, const char* title, const HelpSection* sections, int count);
// The help card drawn last (screen px; rendered-UI regressions), false before any.
bool LastHelpCard(ImRect* out);
// Kara's help card art: the atmospheric backdrop texture tinted across the card and the Deadlock compass emblem
// watermarked in its bottom-right corner (0 = none; the card falls back to its plain navy fill).
void SetHelpCardArt(ImTextureID backdrop, ImTextureID emblem);
// Hero portrait SRV lookup owned by the DX11 overlay (0 = not yet loaded / unavailable).
using HeroPortraitFn = ImTextureID (*)(const char* model_path) noexcept;
void SetHeroPortraitProvider(HeroPortraitFn fn);
ImTextureID HeroPortraitTexture(const char* model_path) noexcept;

// Placeholder card used by the drawer stubs (dim outline + name) of the given content height.
void Placeholder(const char* name, float height);

// ---- hooks for scene files (register once, e.g. from a static initialiser; they apply everywhere) -----
// Footer status slot: when set, FooterRow calls it inside its row right after the Backspace chip (row gap 8)
// instead of drawing `status`. `width` = design px left before the F7 chip. Draw with kit widgets.
using FooterSlotFn = void (*)(const char* status, float width);
void SetFooterSlot(FooterSlotFn fn);

// Hover tooltip (Info bubble) for an existing widget, matched by its label (text before "##"): Button,
// Checkbox, Tab, Disclosure, ShortcutChip, Text, and Dropdown by its id ("##cam-step").
void RegisterTooltip(const char* label, const char* text);

// Look of every open dropdown list. Defaults = the look the preview had (bg/surface, border/default, radius 6,
// 4 px padding, 30 px rows, selected row button/default). Change the fields to restyle all lists.
struct ListLook {
    ImVec4 bg = theme::bg_surface;
    ImVec4 border = theme::border_default; // alpha 0 = no border
    // pad = the 1 px rim + 4 px padding of .dk-menu: rows start 5 px in, the list is 30 n + 10 tall.
    float radius = 6.0f, pad = 5.0f, rowH = 30.0f, rowRadius = 4.0f,
          gap = 4.0f;   // gap: field -> list
    float textX = 9.0f; // label inset inside a row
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
// Kara kit.js dropdown: an open list is at least this wide (design px; it may overhang the drawer).
constexpr float kMenuMinWidth = 292.0f;
// Where a menu of `size` (screen px) opens for the field `field`: `gap` under it, above it when it does not fit,
// 8 px inside the display (Kara kit.js openMenu). Use with SetNextWindowPos for a hand-made list.
ImVec2 PlaceMenu(const ImRect& field, ImVec2 size, float gap);
// The menu pop-in (.dk-menu is-entering, 140 ms from scale .97 and alpha 0 at the edge that touches the field).
// Construct after drawing nothing of the menu yet; everything drawn on `dl` while it lives is scaled and faded.
// Hit boxes never move. `appearing` = ImGui::IsWindowAppearing() of the popup.
struct MenuPop {
    ImDrawList* dl;
    int v0;
    ImVec2 origin;
    float k = 1.0f, a = 1.0f;
    MenuPop(ImDrawList* d, const ImRect& box, const ImRect& field, bool appearing);
    ~MenuPop();
    MenuPop(const MenuPop&) = delete;
    MenuPop& operator=(const MenuPop&) = delete;
};

// Added for group D: placement and shadow of the hover tooltips (ShowTooltip, Kara's Info bubble [design reference]). The
// defaults keep the preview's look (ImGui places the bubble, no shadow, the bubble hugs its longest line).
struct TooltipLook {
    bool atOffset = false; // true: bubble top-left at pointer + offset (design px), kept on screen
    ImVec2 offset = ImVec2(0, 0);
    bool fullWrapWidth =
        false; // wrapped text: bubble = wrap width + padding (Figma's fixed 300 px text box)
    ImVec4 shadow =
        ImVec4(0, 0, 0, 0); // Figma DROP_SHADOW (alpha 0 = none); blur and y offset in design px
    float shadowBlur = 0.0f, shadowY = 0.0f;
    // Kara tooltip pacing (kit.js: 300 ms delay, warm for --t-tip-warm 300 ms after one goes); 0.0 delay in raw
    // unit tests. While warm the next tooltip shows at once, without the fade-in.
    float hoverDelay = 0.0f;
    float warmGrace = 0.30f;
};
TooltipLook& Tooltips();

// Soft drop shadow of a rounded rect `r` (screen px; Figma DROP_SHADOW with spread 0: colour, blur, y offset in
// design px), drawn on `dl` even outside its window. Draw it before the shape it belongs to.
void DropShadow(ImDrawList* dl, const ImRect& r, float radius, const ImVec4& col, float blur,
                float offsetY);

// Replaces a dropdown's items (matched by its id string, e.g. "##follow-hero") with Figma's data. The drawer's
// index keeps working (clamped). `closedFormat` formats the closed field ("Point: %s"). count 0 with
// `emptyText` keeps the closed value and shows one dim, unselectable row ("Waiting for replay players...").
void OverrideItems(const char* id, const char* const* items, int count,
                   const char* closedFormat = nullptr, const char* emptyText = nullptr);

} // namespace kit
