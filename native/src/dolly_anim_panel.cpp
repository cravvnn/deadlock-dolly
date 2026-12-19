// The bottom dock's Anim mode: the shared Replay | Campaths | Curves | Anim
// mode pills and the calm Kara animation timeline (clip strips, pose and move
// keys of the placed scene, a scrubbable playhead). Overlapping strips fuse
// into one blend band with a soft X crossfade; + Chain (here, in Browse clips
// and on the Clips page) appends clips after a character's last strip.
#include "dolly_cinema.hpp"
#include "dolly_clip_ui.hpp"
#include "dolly_cut_thumbs.hpp"
#include "dolly_lite.hpp"
#include "dolly_overlay_panel.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rail_icons.h"
#include "dolly_sandbox_catalog.hpp"
#include "dolly_visualization_runtime.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace dolly {
namespace {
namespace k = rail_kit;
namespace f = rail_fields;
namespace t = rail_theme;
namespace sr = scene_sandbox_runtime;
namespace sc = sandbox_catalog;

std::string anim_norm_model(std::string_view model) {
    std::string out;
    out.reserve(model.size());
    for (unsigned char ch : model)
        out.push_back(ch == '\\' ? '/' : char(std::tolower(ch)));
    if (out.size() > 2 && out[out.size() - 2] == '_' && out.back() == 'c')
        out.resize(out.size() - 2);
    return out;
}

ID3D11ShaderResourceView* anim_item_thumbnail(RailDesignState& d, const scene_sandbox::Item* item) {
    if (!item || item->is_light || item->plume() || !item->model[0])
        return nullptr;
    const std::string& cache_dir = d.sandbox.catalog_cache.cache_dir();
    if (cache_dir.empty())
        return nullptr;
    const sc::Catalog& catalog = d.sandbox.catalog_cache.catalog();
    if (!catalog.loaded || catalog.rows.empty())
        return nullptr;
    static std::uint64_t cached_gen = ~0ull;
    static std::size_t cached_count = 0;
    static std::unordered_map<std::string, std::size_t> by_model;
    const std::uint64_t gen = d.sandbox.catalog_cache.generation();
    if (cached_gen != gen || cached_count != catalog.rows.size()) {
        by_model.clear();
        by_model.reserve(catalog.rows.size());
        for (std::size_t i = 0; i < catalog.rows.size(); ++i)
            if (!catalog.rows[i].model.empty())
                by_model.emplace(anim_norm_model(catalog.rows[i].model), i);
        cached_gen = gen;
        cached_count = catalog.rows.size();
    }
    const auto it = by_model.find(anim_norm_model(item->model));
    if (it == by_model.end() || it->second >= catalog.rows.size())
        return nullptr;
    const sc::Row& row = catalog.rows[it->second];
    if (row.thumb.empty())
        return nullptr;
    if (item->rig()) {
        // Prefer the bold 2D Panorama hero portrait on timeline rows while
        // keeping 3D standing thumbnails in the Library character picker.
        const std::size_t slash = row.thumb.rfind('/');
        const std::string portrait =
            slash == std::string::npos
                ? "thumbs/portraits/" + row.thumb
                : row.thumb.substr(0, slash + 1) + "portraits/" + row.thumb.substr(slash + 1);
        if (ID3D11ShaderResourceView* tex = sc::textures::find(cache_dir, portrait))
            return tex;
        if (sc::textures::request_missing(cache_dir, portrait))
            d.send(EditorAction::SceneSandboxRequestThumbnail, row.id);
    }
    ID3D11ShaderResourceView* tex = sc::textures::find(cache_dir, row.thumb);
    if (!tex && sc::textures::request_missing(cache_dir, row.thumb))
        d.send(EditorAction::SceneSandboxRequestThumbnail, row.id);
    return tex;
}

// Plain C flips the Anim Camera Lock unless the user bound plain C to an
// editor action (all 26 wire actions plus the trailing bindable extras) or a
// Scene Builder chord; the user's binding always wins over the built-in key.
bool anim_camera_flip_key_claimed() noexcept {
    static constexpr std::uint16_t kKeyC = 'C';
    auto plain_c = [](EditorBinding binding) {
        return binding.vk == kKeyC && binding.modifiers == 0;
    };
    for (std::size_t index = 0; index < kEditorBindingCount; ++index)
        if (plain_c(editor_binding_snapshot(EditorAction(index))))
            return true;
    for (EditorAction extra : {EditorAction::FramingGrid, EditorAction::ObjectPickerOpen,
                               EditorAction::LevelView, EditorAction::ReShade})
        if (plain_c(editor_binding_snapshot(extra)))
            return true;
    return editor_scene_key_matches(kKeyC, 0);
}

// The Capture shortcut the camera hints name, read from the live binding
// every frame so a rebind shows at once (unbound: the right-click fallback).
void capture_hint(CaptureHint kind, const char* camera, char* out, std::size_t capacity) {
    const EditorBinding binding = editor_binding_snapshot(EditorAction::Capture);
    anim_capture_hint(kind, camera, binding.vk, binding.modifiers, out, capacity);
}

// Kara Replay Bar v5 drops the 4th Campaths tab: 3 tabs (Replay | Curves | Anim).
// Slot 1 is kept as an alias in dock_mode_rects_ for backward compatibility.
constexpr float kModeX[4]{17, 17, 85, 156};
constexpr float kModeW[4]{64, 0, 67, 56};
constexpr const char* kModeNames[4]{"Replay", "Replay", "Curves", "Anim"};

// Anim dock geometry (design px, aligned 1:1 with Kara Replay Bar v5 [data-t=a]).
constexpr float kGutter = 140;      // left lane-label gutter (Kara --g: 140px)
constexpr float kTrackX = 160;      // the ruler and lanes start (20 + 140)
constexpr float kTrackEnd = 1100;   // and end (20 px right margin)
// The slim marker strip right above the ruler: Anim audio markers live here
// as downward pins, clear of the ruler's loop handles, ticks and labels.
// Kara #ruler: 16 px under the 34 px toolbar row, 20 tall with its 1 px
// bottom line; the rows start right under that line (no gap).
constexpr float kMarkerStripY = 56, kMarkerStripH = 12;
constexpr float kRulerYRest = 58, kRulerH = 20;
constexpr float kClipLane = 28, kKeyLane = 24, kCameraLane = 24, kFxLane = 24, kLaneGap = 2;
// Expanded cuts: the Cuts lane grows in place into 42 px camera cards (+18 px).
constexpr float kCutsLaneExpanded = 42;
constexpr float kCutThumbW = 56, kCutThumbH = 32, kCutCardThumbMin = 110;
constexpr float kEdgeGrab = 6;      // clip edge trim band
constexpr float kDiamond = 5.0f;    // diamond half size
// Kara [data-t=a] #top toolbar (y = 10..44, 34 px tall, 20 px margins):
// Left:  [Add v]  [Rec | Key]  [|< < Play > >| Loop]  [Time / Tick]
// Right: [V B Y X H]  Blend [0.15]  [Trails Ghosts Bones Guides]  (i)
constexpr float kTopY = 10, kTopH = 34;
constexpr float kAddMenuX = 20, kAddMenuW = 70;
constexpr float kRecKeyX = 100, kRecKeyW = 66;
constexpr float kTrSegX = 176, kTrSegW = 184;
constexpr float kTimeX = 370, kTimeW = 148;
constexpr float kClipToolsX = 666, kClipToolsW = 154;  // .seg: 1 + 2 + 5 x 28 + 4 x 2 + 2 + 1
constexpr float kBlendX = 834, kBlendFieldDX = 42, kBlendFieldW = 52;
constexpr float kOverSegX = 938, kOverSegW = 124;
constexpr float kInfoX = 1072;
static_assert(kInfoX + 28 == kTrackEnd && 1120 - kTrackEnd == 20,
              "The (i) button's right margin matches the toolbar's 20 px left margin");
static_assert(kAddMenuX + kAddMenuW + 10 == kRecKeyX && kRecKeyX + kRecKeyW + 10 == kTrSegX &&
                  kTrSegX + kTrSegW + 10 == kTimeX,
              "Left toolbar controls keep clean 10 px gaps");
static_assert(kClipToolsX + kClipToolsW + 14 == kBlendX &&
                  kBlendX + kBlendFieldDX + kBlendFieldW + 10 == kOverSegX &&
                  kOverSegX + kOverSegW + 10 == kInfoX,
              "Right toolbar controls keep clean air");
// The Anim audio drawer under the ruler: Music waveform, auto-collapsing
// Voice and SFX bus lanes, and the thinner Face (mocap) bar beneath them.
// Music, Voice and SFX are Kara .trk rows (--row 36); Face is 0.9.1's thin bar.
constexpr float kWaveDrawerH = 36, kVoiceDrawerH = 36, kSfxDrawerH = 36, kFaceBarH = 18;
// Beat pins along the ruler's bottom edge (downbeats taller) and marker flags
// along its top edge.
constexpr float kBeatPinH = 3, kDownbeatPinH = 6, kMarkerHit = 5.5f;
// The marker pin: a 9 px wide shield with a 6.5 px body and a pointed tip.
constexpr float kMarkerPinHalfW = 4.5f, kMarkerPinBodyH = 6.5f;
constexpr ImU32 kFaceGold = IM_COL32(0xD7, 0xC2, 0x7F, 0xFF);
// The zoom / scroll bar under the lanes (design px, Kara 20 px #preview pill, 20 px gap) and view limits.
constexpr float kBarH = 20, kBarGap = 20, kBarMargin = 14;
constexpr float kSidePad = 20.0f;  // inset inside ruler/tracks/preview (Kara sidePad(140) = 20)
constexpr float kThumbMin = 28, kThumbGrip = 9;
constexpr double kMinSpan = 0.25;  // the narrowest window, seconds
// The vertical lane scrollbar: a 14 px gutter right of the tracks while the
// lanes overflow, holding a 10 px bar.
constexpr float kVBarGutter = 14, kVBarGap = 4, kVThumbMin = 20;
// Kara right-edge #side vertical lane-height bar (x = 1084..1100, 6 px gap from tracks).
constexpr float kSideX0 = 1084.0f, kSideW = 16.0f, kSideReserve = 22.0f;

// Kara transport icons (index.html I.prev/back/play/stop/fwd/next/loop):
// 16 px outlines, stroke 1.5, round caps and joins (arcs as cubics).
void draw_anim_tr_glyph(ImDrawList* dl, ImVec2 c, float s, int kind, ImU32 col) {
    static constexpr const char* kPaths[7]{
        "M3.5 3.5 L3.5 12.5 M12.5 3.75 L6 8 L12.5 12.25 L12.5 3.75 Z",
        "M9.5 4.5 L6 8 L9.5 11.5",
        "M5 3.25 L12.75 8 L5 12.75 L5 3.25 Z",
        "M5.5 3.75 L5.5 12.25 M10.5 3.75 L10.5 12.25",
        "M6.5 4.5 L10 8 L6.5 11.5",
        "M12.5 3.5 L12.5 12.5 M3.5 3.75 L10 8 L3.5 12.25 L3.5 3.75 Z",
        "M3.5 7.5 L3.5 6.5 C3.5 5.395 4.395 4.5 5.5 4.5 L12.5 4.5 M10.5 6.5 L12.5 4.5 L10.5 2.5 "
        "M12.5 8.5 L12.5 9.5 C12.5 10.605 11.605 11.5 10.5 11.5 L3.5 11.5 M5.5 9.5 L3.5 11.5 "
        "L5.5 13.5"};
    const int at = std::clamp(kind, 0, 6);
    rail_icons::StrokeSvg(dl, kPaths[at], ImVec2(c.x - 8.0f * s, c.y - 8.0f * s), s,
                          std::max(1.0f, 1.5f * s), col, true);
}

void draw_anim_overlay_glyph(ImDrawList* dl, ImVec2 c, float s, int kind, ImU32 col) {
    const float lw = std::max(1.05f, 1.15f * s);
    auto pt = [&](float x, float y) { return ImVec2(c.x + (x - 8.f) * s, c.y + (y - 8.f) * s); };
    if (kind == 0) { // Trails (Kara svg('trails') 16x16: S-curve between two hollow circles)
        dl->AddCircle(pt(4.f, 12.5f), 2.0f * s, col, 14, lw);
        dl->AddCircle(pt(12.f, 3.5f), 2.0f * s, col, 14, lw);
        dl->PathClear();
        dl->PathLineTo(pt(6.f, 12.5f));
        dl->PathLineTo(pt(11.75f, 12.5f));
        dl->PathArcTo(pt(11.75f, 10.25f), 2.25f * s, IM_PI * 0.5f, -IM_PI * 0.5f, 10);
        dl->PathLineTo(pt(4.25f, 8.f));
        dl->PathArcTo(pt(4.25f, 5.75f), 2.25f * s, IM_PI * 0.5f, IM_PI * 1.5f, 10);
        dl->PathLineTo(pt(10.f, 3.5f));
        dl->PathStroke(col, ImDrawFlags_None, lw);
    } else if (kind == 1) { // Ghosts (Kara svg('ghosts') 16x16: domed ghost + zigzag skirt)
        dl->PathClear();
        dl->PathLineTo(pt(4.f, 13.f));
        dl->PathLineTo(pt(4.f, 7.f));
        dl->PathArcTo(pt(8.f, 7.f), 4.f * s, IM_PI, IM_PI * 2.f, 14);
        dl->PathLineTo(pt(12.f, 13.f));
        dl->PathLineTo(pt(10.f, 11.75f));
        dl->PathLineTo(pt(8.f, 13.f));
        dl->PathLineTo(pt(6.f, 11.75f));
        dl->PathStroke(col, ImDrawFlags_Closed, lw);
    } else if (kind == 2) { // Bones (Kara svg('bones') 16x16: diagonal dog-bone outline)
        dl->PathClear();
        dl->PathLineTo(pt(11.29f, 6.66f));
        dl->PathArcTo(pt(12.96f, 5.0f), 1.67f * s, IM_PI * 0.55f, -IM_PI * 0.5f, 8);
        dl->PathArcTo(pt(10.96f, 3.0f), 1.67f * s, 0.f, -IM_PI * 1.05f, 8);
        dl->PathLineTo(pt(9.29f, 4.66f));
        dl->PathLineTo(pt(4.62f, 9.33f));
        dl->PathArcTo(pt(3.0f, 11.0f), 1.67f * s, -IM_PI * 0.45f, -IM_PI * 1.5f, 8);
        dl->PathArcTo(pt(4.96f, 13.0f), 1.67f * s, IM_PI, -IM_PI * 0.05f, 8);
        dl->PathLineTo(pt(6.62f, 11.33f));
        dl->PathStroke(col, ImDrawFlags_Closed, lw);
    } else { // Guides (Kara svg('guides') 16x16: 4 corner brackets + hollow 3x3 square)
        const ImVec2 tl[3]{pt(2.5f, 5.5f), pt(2.5f, 2.5f), pt(5.5f, 2.5f)};
        const ImVec2 tr[3]{pt(10.5f, 2.5f), pt(13.5f, 2.5f), pt(13.5f, 5.5f)};
        const ImVec2 br[3]{pt(13.5f, 10.5f), pt(13.5f, 13.5f), pt(10.5f, 13.5f)};
        const ImVec2 bl[3]{pt(5.5f, 13.5f), pt(2.5f, 13.5f), pt(2.5f, 10.5f)};
        dl->AddPolyline(tl, 3, col, ImDrawFlags_None, lw);
        dl->AddPolyline(tr, 3, col, ImDrawFlags_None, lw);
        dl->AddPolyline(br, 3, col, ImDrawFlags_None, lw);
        dl->AddPolyline(bl, 3, col, ImDrawFlags_None, lw);
        dl->AddRect(pt(6.5f, 6.5f), pt(9.5f, 9.5f), col, 0.f, 0, lw);
    }
}

// Pixel-grid helpers for crisp 1 px strokes (a CSS 1 px border lands on
// whole pixels; ImGui's AddRect strokes 0.5 px inside the box it is given, so
// a box already inset by 0.5 smears the line over two pixels).
ImVec2 anim_px_snap(ImVec2 v) { return ImVec2(std::round(v.x), std::round(v.y)); }
// A CSS-style border `th` whole pixels thick, inside the pixel-snapped box.
void anim_crisp_rim(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, float rounding,
                    ImDrawFlags corners, float th) {
    a = anim_px_snap(a);
    b = anim_px_snap(b);
    th = std::max(1.0f, std::round(th));
    const float h = th * .5f;
    if (b.x - a.x < th * 2.0f || b.y - a.y < th * 2.0f)
        return;
    dl->PathRect(ImVec2(a.x + h, a.y + h), ImVec2(b.x - h, b.y - h), std::max(0.0f, rounding - h),
                 corners);
    dl->PathStroke(col, ImDrawFlags_Closed, th);
}

// Kara's row lock (.lk, index.html): a 16 px glyph, stroke 1. `c` is the
// glyph's centre; `lift` 1 raises the shackle 2 px (unlocked), 0 seats it
// (locked); `shut` 0..1 fades the body from `body` to the glyph colour and
// brings in the #29292D keyhole. The 16 px box is snapped to whole pixels so
// the 1 px strokes (on half-pixel path coordinates, as in the SVG) stay crisp.
void draw_anim_padlock(ImDrawList* dl, ImVec2 c, float s, float lift, float shut, ImU32 col,
                       ImU32 body) {
    const ImVec2 origin = anim_px_snap(ImVec2(c.x - 8.0f * s, c.y - 8.0f * s));
    auto p = [&](float x, float y) { return ImVec2(origin.x + x * s, origin.y + y * s); };
    const float lw = std::max(1.0f, std::round(s));
    const float dy = -2.0f * lift;
    // Shackle: M5.5 9V5.5A2.5 2.5 0 0 1 10.5 5.5V7.2 (drawn first; the body covers its feet).
    dl->PathClear();
    dl->PathLineTo(p(5.5f, 9.0f + dy));
    dl->PathArcTo(p(8.0f, 5.5f + dy), 2.5f * s, IM_PI, IM_PI * 2.0f, 12);
    dl->PathLineTo(p(10.5f, 7.2f + dy));
    dl->PathStroke(col, ImDrawFlags_None, lw);
    // Body: rect x3.5 y7.5 9 x 6 rx1.5, filled #0F1012 open, the glyph colour shut.
    const ImVec4 bf = ImGui::ColorConvertU32ToFloat4(body);
    const ImVec4 cf = ImGui::ColorConvertU32ToFloat4(col);
    const ImVec4 fill(bf.x + (cf.x - bf.x) * shut, bf.y + (cf.y - bf.y) * shut,
                      bf.z + (cf.z - bf.z) * shut, bf.w + (cf.w - bf.w) * shut);
    // The stroke's outer edge is the SVG rect grown by half the stroke: x3..13, y7..14.
    const ImVec2 ra = p(3.0f, 7.0f), rb = p(13.0f, 14.0f);
    dl->AddRectFilled(ImVec2(ra.x + .5f * lw, ra.y + .5f * lw),
                      ImVec2(rb.x - .5f * lw, rb.y - .5f * lw),
                      ImGui::ColorConvertFloat4ToU32(fill), 1.5f * s);
    anim_crisp_rim(dl, ra, rb, col, 2.0f * s, ImDrawFlags_RoundCornersAll, lw);
    // Keyhole: M8 9.75V11.25, stroke 1.5 #29292D with round caps.
    if (shut > 0.01f) {
        const ImU32 kh = IM_COL32(0x29, 0x29, 0x2D, int(255.0f * std::min(1.0f, shut)));
        dl->AddLine(p(8.0f, 9.75f), p(8.0f, 11.25f), kh, 1.5f * s);
        dl->AddCircleFilled(p(8.0f, 9.75f), 0.75f * s, kh, 8);
        dl->AddCircleFilled(p(8.0f, 11.25f), 0.75f * s, kh, 8);
    }
}

// Kara .pop rows (index.html menu()): 28 px, r4, 8 px in; a 16 px icon slot
// (#8B8B93, #D4D4D8 on hover), the label 8 px after it (#A6A6A6; white on a
// #29292D hover; .tick rows white with a 12 px tick box), keycaps on the
// right (kbd: Inter 11 white on #17171A, 1 px #29292D, r4, 5 px in, 3 px
// apart). Icons: 0 none, 1 video, 2 gold key, 3 outline key, 4 person, 5 spark.
enum class PopIcon { None, Video, Key, KeyOutline, Person, Spark };
bool anim_pop_row(const char* id, const char* label, PopIcon icon, const char* key1,
                  const char* key2, bool enabled, const bool* tick = nullptr) {
    using namespace ImGui;
    const float s = k::Scale();
    ImDrawList* dl = GetWindowDrawList();
    const ImVec2 p0 = GetCursorScreenPos();
    const ImRect r(p0, ImVec2(p0.x + GetContentRegionAvail().x, p0.y + 28.0f * s));
    ItemSize(r);
    const ImGuiID gid = GetID(id);
    if (!ItemAdd(r, gid))
        return false;
    bool hov = false, held = false;
    const bool pressed = enabled && ButtonBehavior(r, gid, &hov, &held);
    hov = hov && enabled;
    if (hov) {
        dl->AddRectFilled(r.Min, r.Max, t::U32(t::button_default), 4.0f * s);
        SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    const float a = enabled ? 1.0f : 0.35f;
    auto col = [&](const ImVec4& c) { return t::U32(ImVec4(c.x, c.y, c.z, c.w * a)); };
    const float cy = (r.Min.y + r.Max.y) * 0.5f;
    const ImVec2 ic(r.Min.x + 16.0f * s, cy);
    const ImU32 icol = col(hov ? t::text_hover : t::text_dim);
    const ImU32 gold = col(t::key_gold);
    if (tick) {
        // .tick s: 12 px, r4, #17171A + #666972 rim; on: #29292D + #5D5D5D, white check.
        const ImVec2 b0 = anim_px_snap(ImVec2(ic.x - 6.0f * s, cy - 6.0f * s)),
                     b1 = anim_px_snap(ImVec2(ic.x + 6.0f * s, cy + 6.0f * s));
        dl->AddRectFilled(b0, b1, col(*tick ? t::button_default : t::bg_field_soft), 4.0f * s);
        anim_crisp_rim(dl, b0, b1, col(*tick ? t::check_on_rim : t::check_rim), 4.0f * s,
                       ImDrawFlags_RoundCornersAll, s);
        if (*tick) {
            const ImVec2 o(ic.x - 3.5f * s, cy - 3.0f * s);
            const ImVec2 pts[3]{ImVec2(o.x + .35f * s, o.y + 2.35f * s),
                                ImVec2(o.x + 2.35f * s, o.y + 4.35f * s),
                                ImVec2(o.x + 6.35f * s, o.y + .35f * s)};
            dl->AddPolyline(pts, 3, col(t::text_primary), ImDrawFlags_None, std::max(1.0f, s));
        }
    } else if (icon == PopIcon::Key || icon == PopIcon::KeyOutline) {
        // .dia (8 px gold square turned 45 deg) / .dia.o (1.5 px gold ring).
        const float rr = 8.0f * 0.70711f * s;
        const ImVec2 q[4]{ImVec2(ic.x, cy - rr), ImVec2(ic.x + rr, cy), ImVec2(ic.x, cy + rr),
                          ImVec2(ic.x - rr, cy)};
        if (icon == PopIcon::Key) {
            dl->AddConvexPolyFilled(q, 4, gold);
        } else {
            const float in = 0.75f * 1.41421f * s;
            const ImVec2 qi[4]{ImVec2(ic.x, cy - rr + in), ImVec2(ic.x + rr - in, cy),
                               ImVec2(ic.x, cy + rr - in), ImVec2(ic.x - rr + in, cy)};
            dl->AddPolyline(qi, 4, gold, ImDrawFlags_Closed, 1.5f * s);
        }
    } else if (icon == PopIcon::Video) {
        // svg('video', 16, 12, .8): the 12 x 12 video glyph scaled into 16 x 12.
        rail_icons::StrokeSvg(dl,
                              "M7.5 5 L9.78 3.86 C10.11 3.69 10.5 3.94 10.5 4.31 L10.5 7.69 "
                              "C10.5 8.06 10.11 8.31 9.78 8.14 L7.5 7 Z "
                              "M1.5 4 C1.5 3.45 1.95 3 2.5 3 L6.5 3 C7.05 3 7.5 3.45 7.5 4 "
                              "L7.5 8 C7.5 8.55 7.05 9 6.5 9 L2.5 9 C1.95 9 1.5 8.55 1.5 8 Z",
                              ImVec2(ic.x - 8.0f * s, cy - 8.0f * s), 16.0f / 12.0f * s,
                              std::max(1.0f, s) * .8f, icol, true);
    } else if (icon == PopIcon::Person) {
        rail_icons::StrokeSvg(dl,
                              "M4 13 C4 10.8 5.8 9.5 8 9.5 C10.2 9.5 12 10.8 12 13 "
                              "M10.2 5.2 C10.2 6.415 9.215 7.4 8 7.4 C6.785 7.4 5.8 6.415 5.8 5.2 "
                              "C5.8 3.985 6.785 3 8 3 C9.215 3 10.2 3.985 10.2 5.2 Z",
                              ImVec2(ic.x - 8.0f * s, cy - 8.0f * s), s, std::max(1.0f, s), icol,
                              true);
    } else if (icon == PopIcon::Spark) {
        rail_icons::StrokeSvg(dl,
                              "M7 2.5 L8.3 5.7 L11.5 7 L8.3 8.3 L7 11.5 L5.7 8.3 L2.5 7 L5.7 5.7 Z "
                              "M12 10.5 L12 13.5 M10.5 12 L13.5 12",
                              ImVec2(ic.x - 8.0f * s, cy - 8.0f * s), s, std::max(1.0f, s), icol,
                              true);
    }
    // Keycaps, right to left.
    float kx = r.Max.x - 8.0f * s;
    for (const char* key : {key2, key1}) {
        if (!key || !*key)
            continue;
        const float tw = k::TextWidth(key, k::Role::Small) * s;
        const float w = std::max(18.0f * s, tw + 12.0f * s);
        const ImVec2 k0 = anim_px_snap(ImVec2(kx - w, cy - 8.5f * s)),
                     k1 = anim_px_snap(ImVec2(kx, cy + 8.5f * s));
        dl->AddRectFilled(k0, k1, col(t::bg_field_soft), 4.0f * s);
        anim_crisp_rim(dl, k0, k1, col(t::border_default), 4.0f * s, ImDrawFlags_RoundCornersAll,
                       s);
        k::PaintText(dl, k::Role::Small, key, ImVec2(k0.x + (w - tw) * .5f, cy - 6.5f * s), 13,
                     col(t::text_primary));
        kx -= w + 3.0f * s;
    }
    const ImVec4 ink = hov || tick ? t::text_primary : t::text_muted;
    k::PaintFit(dl, k::Role::Body, label, ImVec2(r.Min.x + 32.0f * s, cy - 8.0f * s), 16, col(ink),
                kx - (r.Min.x + 32.0f * s) - 4.0f * s);
    if (pressed)
        CloseCurrentPopup();
    return pressed;
}

// Kara @keyframes pop: opacity 0 -> 1 over `seconds` on the strong ease-out
// (1 - (1 - t)^4); `appearing` restarts it.
float anim_pop_in(ImGuiID key, bool appearing, float seconds) {
    ImGuiStorage* st = ImGui::GetStateStorage();
    const float now = float(ImGui::GetTime());
    if (appearing)
        st->SetFloat(key, now);
    const float t0 = st->GetFloat(key, now - seconds);
    const float u = 1.0f - std::clamp(seconds > 0.0f ? (now - t0) / seconds : 1.0f, 0.0f, 1.0f);
    return 1.0f - u * u * u * u;
}

// The design width an anim_pop_row needs: label at 32, 16 px air, the
// keycaps (3 px apart) and 8 px in from the right.
float anim_pop_row_width(const char* label, const char* key1, const char* key2) {
    float w = 32.0f + k::TextWidth(label, k::Role::Body) + 16.0f + 8.0f;
    for (const char* key : {key1, key2})
        if (key && *key)
            w += std::max(18.0f, k::TextWidth(key, k::Role::Small) + 12.0f) + 3.0f;
    return w;
}

// .pop hr: 1 px #29292D with 4 px above and below.
void anim_pop_rule() {
    const float s = k::Scale();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::Dummy(ImVec2(w, 9.0f * s));
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p0.x, p0.y + 4.0f * s),
                                              ImVec2(p0.x + w, p0.y + 4.0f * s + std::max(1.0f, std::round(s))),
                                              t::U32(t::border_default));
}

// Kara 16x16 1 px outline row icons (index.html:660):
// 0 camera, 1 video (cuts), 2 person, 3 lamp (light), 4 cube (prop), 5 note (music/voice/sfx), 6 spark (Stage FX).
void draw_anim_row_icon(ImDrawList* dl, ImVec2 c, float s, int kind, ImU32 col) {
    const float lw = std::max(1.0f, 1.1f * s);
    auto pt = [&](float x, float y) { return ImVec2(c.x + (x - 8.f) * s, c.y + (y - 8.f) * s); };
    if (kind == 0) { // camera
        const ImVec2 body[8]{pt(2.5f, 4.9f), pt(5.4f, 4.9f), pt(6.6f, 3.0f), pt(9.4f, 3.0f),
                             pt(10.6f, 4.9f), pt(13.5f, 4.9f), pt(13.5f, 13.0f), pt(2.5f, 13.0f)};
        dl->AddPolyline(body, 8, col, ImDrawFlags_Closed, lw);
        dl->AddCircle(pt(8.0f, 8.8f), 2.35f * s, col, 16, lw);
    } else if (kind == 1) { // video
        dl->AddRect(pt(2.0f, 4.0f), pt(9.5f, 12.0f), col, 1.5f * s, 0, lw);
        const ImVec2 lens[4]{pt(9.5f, 6.7f), pt(13.5f, 4.8f), pt(13.5f, 11.2f), pt(9.5f, 9.3f)};
        dl->AddPolyline(lens, 4, col, ImDrawFlags_Closed, lw);
    } else if (kind == 2) { // person
        dl->AddCircle(pt(8.0f, 5.2f), 2.2f * s, col, 14, lw);
        ImVec2 sh[9];
        for (int i = 0; i < 9; ++i) {
            const float u = float(i) / 8.f;
            const float a = IM_PI * (1.f - u);
            sh[i] = pt(8.0f + std::cos(a) * 4.0f, 13.0f - std::sin(a) * 3.5f);
        }
        dl->AddPolyline(sh, 9, col, ImDrawFlags_None, lw);
    } else if (kind == 3) { // lamp / light
        dl->AddCircle(pt(8.0f, 8.0f), 2.5f * s, col, 14, lw);
        dl->AddLine(pt(8.0f, 2.2f), pt(8.0f, 3.9f), col, lw);
        dl->AddLine(pt(8.0f, 12.1f), pt(8.0f, 13.8f), col, lw);
        dl->AddLine(pt(2.2f, 8.0f), pt(3.9f, 8.0f), col, lw);
        dl->AddLine(pt(12.1f, 8.0f), pt(13.8f, 8.0f), col, lw);
        dl->AddLine(pt(3.9f, 3.9f), pt(5.1f, 5.1f), col, lw);
        dl->AddLine(pt(10.9f, 10.9f), pt(12.1f, 12.1f), col, lw);
        dl->AddLine(pt(12.1f, 3.9f), pt(10.9f, 5.1f), col, lw);
        dl->AddLine(pt(5.1f, 10.9f), pt(3.9f, 12.1f), col, lw);
    } else if (kind == 4) { // cube / prop
        const ImVec2 hex[6]{pt(8.0f, 2.2f), pt(13.2f, 5.0f), pt(13.2f, 11.0f),
                            pt(8.0f, 13.8f), pt(2.8f, 11.0f), pt(2.8f, 5.0f)};
        dl->AddPolyline(hex, 6, col, ImDrawFlags_Closed, lw);
        dl->AddLine(pt(2.8f, 5.0f), pt(8.0f, 8.0f), col, lw);
        dl->AddLine(pt(13.2f, 5.0f), pt(8.0f, 8.0f), col, lw);
        dl->AddLine(pt(8.0f, 8.0f), pt(8.0f, 13.8f), col, lw);
    } else if (kind == 5) { // note (Music / Voice / SFX)
        const ImVec2 stem[4]{pt(6.0f, 12.0f), pt(6.0f, 4.0f), pt(12.5f, 2.8f), pt(12.5f, 10.8f)};
        dl->AddPolyline(stem, 4, col, ImDrawFlags_None, lw);
        dl->AddCircle(pt(4.25f, 12.0f), 1.75f * s, col, 12, lw);
        dl->AddCircle(pt(10.75f, 10.8f), 1.75f * s, col, 12, lw);
    } else { // spark (Stage FX)
        const ImVec2 star[8]{pt(7.0f, 2.5f), pt(8.3f, 5.7f), pt(11.5f, 7.0f), pt(8.3f, 8.3f),
                             pt(7.0f, 11.5f), pt(5.7f, 8.3f), pt(2.5f, 7.0f), pt(5.7f, 5.7f)};
        dl->AddPolyline(star, 8, col, ImDrawFlags_Closed, lw);
        dl->AddLine(pt(12.0f, 10.5f), pt(12.0f, 13.5f), col, lw);
        dl->AddLine(pt(10.5f, 12.0f), pt(13.5f, 12.0f), col, lw);
    }
}

// Kara svg('video', 12, 12, .8): rounded body 1.5,3..7.5,9 r1 and the lens
// 7.5,5 -> 10.5,4.3 -> 10.5,7.7 -> 7.5,7 (c = centre of the 12 px box).
void draw_anim_cam_chip_icon(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    const float lw = std::max(1.0f, 0.8f * s);
    auto pt = [&](float x, float y) { return ImVec2(c.x + (x - 6.0f) * s, c.y + (y - 6.0f) * s); };
    dl->AddRect(pt(1.5f, 3.0f), pt(7.5f, 9.0f), col, 1.0f * s, 0, lw);
    const ImVec2 lens[6]{pt(7.5f, 5.0f),  pt(9.78f, 3.86f), pt(10.5f, 4.31f),
                         pt(10.5f, 7.69f), pt(9.78f, 8.14f), pt(7.5f, 7.0f)};
    dl->AddPolyline(lens, 6, col, ImDrawFlags_Closed, lw);
}
// The (i) help card: short sections of "gesture  action" rows covering the
// timeline, the viewport (RMB flight, modal transforms), cameras and cuts,
// the Graph Editor and the blocking overlays.
constexpr k::HelpRow kHelpPlayback[]{{"[Space]", "Play / pause"},
                                     {"Drag playhead", "Scrub + sync replay ([Shift] snaps)"},
                                     {"Right-click ruler", "Clip In/Out, length & replay sync"},
                                     {"[Home] / [End]", "Playhead to start / end"},
                                     {"[C]", "Camera preview / free view"},
                                     {"[M] / [Shift]+[M]", "Drop / drag marker, toggle waveform"}};
constexpr k::HelpRow kHelpNavigate[]{{"[Wheel] / [Shift]+[Wheel]", "Scroll lanes / pan time"},
                                     {"[Ctrl] / [Alt]+[Wheel]", "Zoom at cursor"},
                                     {"[RMB] / [MMB] drag", "Pan time & lanes"},
                                     {"Double-click ruler / drag top", "Fit all / resize the dock"}};
constexpr k::HelpRow kHelpViewport[]{{"[RMB] hold + [W][A][S][D]", "Fly the view"},
                                     {"[Q] / [E], [Shift]", "Down / up, fast"},
                                     {"[Wheel] / [Esc] (flying)", "Fly pace / stop"},
                                     {"[G] / [R] / [S]", "Move / rotate / scale"},
                                     {"[R], [R]", "Trackball rotate"},
                                     {"[Ctrl] / [Alt]", "Fine / snap to surface"}};
// The After Effects edit keys (Ctrl+C / V / D, Ctrl+A, [ / ], Alt+[ / ])
// ride the Clips & Keys section; the card keeps two columns of at most three
// sections and fifteen rows each, inside its height budget.
constexpr k::HelpRow kHelpClips[]{{"Drag bar / edges", "Move or trim clip / FX"},
                                  {"Drag diamond", "Retime key ([Shift] snaps)"},
                                  {"Drag empty / [Shift]+Click", "Multi-select"},
                                  {"Right-click", "Easing, strip, FX & muzzle menus"},
                                  {"[Del] / [Backspace]", "Delete selected"},
                                  {"[Ctrl]+[C] / [V] / [D] / [A]", "Copy, paste, duplicate, all"},
                                  {"[[] / []]", "Strip start / end to playhead"},
                                  {"[Alt]+[[] / [Alt]+[]]", "Trim in / out to playhead"}};
constexpr k::HelpRow kHelpCamera[]{{"Cam pill / gold keys", "Edit cameras / jump, retime"},
                                   {"Right-click lane", "Capture, view, replace, delete"},
                                   {"+ Cut / double-click cut", "Cut at playhead / edit camera"},
                                   {"[Shift]+[C]", "Expand / collapse cuts"}};
constexpr k::HelpRow kHelpCurves[]{{"Normalize, [F9], [Shift]+[`]", "Fit, Easy Ease, fullscreen"},
                                   {"Drag Bezier handles", "Shape the ease ([Esc] cancels)"},
                                   {"Trails / Ghosts / Bones", "Move path, ghosts, rig bones"}};
constexpr k::HelpSection kAnimHelp[]{
    {"Playback", kHelpPlayback, int(std::size(kHelpPlayback)), 0},
    {"Navigate", kHelpNavigate, int(std::size(kHelpNavigate)), 0},
    {"Viewport", kHelpViewport, int(std::size(kHelpViewport)), 0},
    {"Clips & Keys", kHelpClips, int(std::size(kHelpClips)), 1},
    {"Cameras & Cuts", kHelpCamera, int(std::size(kHelpCamera)), 1},
    {"Curves & Overlays", kHelpCurves, int(std::size(kHelpCurves)), 1},
};
static_assert(anim::kChainBlendDefault == 0.15f, "SandboxUiState::chain_blend starts at 0.15 s");

enum DragKind : int {
    DragNone = 0,
    DragScrub,
    DragStripMove,
    DragStripLeft,
    DragStripRight,
    DragPoseKey,
    DragMoveKey,
    DragResize,
    DragCameraKey,
    DragFxMove,
    DragFxRight,
    DragFxLeft,
    DragGroupMove,
    DragMarquee,
    DragCutMove,
    DragCutLeft,
    DragCutRight,
    DragCutBlend,
    DragMarker,  // an Anim audio marker pin in the marker strip
    DragStripSlip,
    DragStripStretch,
    DragLoopIn,
    DragLoopOut,
    DragLoopMove,
};
// LaneFx: Stage FX cues, an "FX" sub-lane under the object they ride and the
// bottom "Stage FX" lane (uid 0) for world effects.
// LaneCuts: the camera cut strips under the Camera lane (multi-camera shots).
enum LaneKind : int { LaneCamera = 0, LaneClip, LanePose, LaneMove, LaneFx, LaneCuts };

struct Lane {
    LaneKind kind = LaneCamera;
    std::uint32_t uid = 0;
    float y = 0, h = 0;  // design px from the dock top (before scroll)
    std::string label;
    bool first = false;  // the item's first lane carries its name
    int fx_track = 0;    // explicit FX layer index (0 = FX, 1 = FX 2, ...)
};

std::string clip_label(const SceneSandboxConfig* scene, std::uint32_t uid, std::uint32_t id) {
    if (scene) {
        if (const auto* item = scene->find(uid)) {
            for (bool shared : {false, true}) {
                const auto catalog = sr::clip_catalog(item->model, shared);
                if (!catalog || !catalog->ready)
                    continue;
                for (const auto& row : catalog->rows)
                    if (row.id == id)
                        return row.name;
            }
        }
    }
    char text[32];
    std::snprintf(text, sizeof(text), "Clip %08x", id);
    return text;
}

float clip_seconds(const SceneSandboxConfig* scene, std::uint32_t uid, std::uint32_t id) {
    if (scene)
        if (const auto* item = scene->find(uid))
            for (bool shared : {false, true}) {
                const auto catalog = sr::clip_catalog(item->model, shared);
                if (!catalog || !catalog->ready)
                    continue;
                for (const auto& row : catalog->rows)
                    if (row.id == id && row.duration > 0.0f)
                        return row.duration;
            }
    sr::ClipStatus status{};
    if (sr::clip_status(uid, status) && status.clip_id == id && status.duration > 0.0f)
        return status.duration;
    return 1.0f;
}

// The overlap windows of one character's strips (as drawn, drafts included):
// earlier index, later index and the window in seconds.
std::vector<anim::Overlap> strip_overlaps(const std::vector<anim::Strip>& strips,
                                          std::uint32_t uid) {
    std::vector<anim::Overlap> result;
    for (std::size_t i = 0; i < strips.size(); ++i)
        for (std::size_t j = i + 1; j < strips.size(); ++j) {
            if (strips[i].uid != uid || strips[j].uid != uid)
                continue;
            const bool i_first = strips[i].start <= strips[j].start;
            const std::size_t a = i_first ? i : j, b = i_first ? j : i;
            const float start = strips[b].start;
            const float end = std::min(strips[a].end(), strips[b].end());
            if (end > start)
                result.push_back({a, b, start, end});
        }
    return result;
}

// The overlap windows of one lane's Stage FX cues (as drawn, drafts included):
// earlier index, later index and the window in seconds.
struct FxDrawn {
    std::uint32_t lane_uid = 0;
    int track = 0;
    float start = 0.0f;
    float length = 0.0f;
    float end() const noexcept { return start + length; }
};

std::vector<anim::Overlap> fx_overlaps(const std::vector<FxDrawn>& cues, std::uint32_t uid,
                                       int track) {
    std::vector<anim::Overlap> result;
    for (std::size_t i = 0; i < cues.size(); ++i)
        for (std::size_t j = i + 1; j < cues.size(); ++j) {
            if (cues[i].lane_uid != uid || cues[j].lane_uid != uid ||
                cues[i].track != track || cues[j].track != track)
                continue;
            const bool i_first = cues[i].start <= cues[j].start;
            const std::size_t a = i_first ? i : j, b = i_first ? j : i;
            const float start = cues[b].start;
            const float end = std::min(cues[a].end(), cues[b].end());
            if (end > start + 1e-4f)
                result.push_back({a, b, start, end});
        }
    return result;
}

// A playhead the dock committed that the publication has not echoed yet: the
// left panel's playhead sync must not override it with the old clock.
std::atomic<bool> gDockPlayheadPending{false};
std::atomic<std::uint32_t> gDockPlayheadSequence{0};

// Kara .lab (index.html): the 140 px names column starts at the card's 20 px
// padding; a 16 px icon 2 px in (centre 30), the name 8 px after it (46),
// and the .sm lock button 20 px wide ending 6 px before the lanes (134..154).
// Hero rows keep 0.9.1's fold chevron, out in the card's left padding.
constexpr float kLabIconX = 30, kLabTextX = 46, kChevronX = 12;
// Gutter pills inside [92 .. 130], clear of the lock button.
constexpr float kLockX0 = 92, kLockX1 = 130;
constexpr float kGuidesX0 = 0, kGuidesX1 = 0; // Guides lives in #top Overlays seg
constexpr float kRowLockX0 = 134, kRowLockX1 = 154;
constexpr const char* kGuidesOffTip =
    "Viewport guides hidden in Camera preview. Click to show camera path and scene gizmos.";
constexpr const char* kGuidesOnTip =
    "Showing viewport guides in Camera preview. Click to hide for a clean preview.";
constexpr const char* kFreeGuidesOffTip =
    "Viewport guides hidden. Click to show the camera path, gizmos and scene helpers again.";
constexpr const char* kFreeGuidesOnTip =
    "Showing viewport guides: camera path, gizmos and scene helpers. Click to hide them for "
    "a clean view.";
// Camera keys on the Camera lane: amber / gold diamonds.
constexpr ImU32 kCameraGold = IM_COL32(0xE8, 0xB4, 0x4A, 0xFF);
constexpr ImU32 kCameraGoldBright = IM_COL32(0xFF, 0xD7, 0x7A, 0xFF);
constexpr const char* kCameraLockOffTip =
    "Camera preview off (free staging). Click or press C to preview the camera path while "
    "scrubbing or playing Anim.";
constexpr const char* kCameraLockOnTip =
    "Camera preview on: scrubbing and Space play follow the camera path. Press C, orbit or "
    "enter Flight to stage freely again.";

// Stage FX strips: violet bars with an amber spark; the + FX pill opens
// Browse FX from the Stage FX lane's gutter (where the Camera lane keeps Cam).
// The camera selector pill (the Camera lane's label) and the cut strips'
// calm per-camera colors (Cam A .. Cam H).
constexpr float kCamPillX0 = 20, kCamPillX1 = 134;
const ImVec4 kCutColors[camera_cuts::kMaxCameras]{
    t::Rgb(0x8A8A94), t::Rgb(0x58B5A6), t::Rgb(0xD9A55B), t::Rgb(0xA387D9),
    t::Rgb(0xCF7F95), t::Rgb(0x86B86A), t::Rgb(0x8FA0B3), t::Rgb(0xC7B08A)};
ImVec4 cut_color(std::uint32_t cam_id) {
    return kCutColors[cam_id % camera_cuts::kMaxCameras];
}
// The ruler gutter's overlay pills (Trails, Ghosts, Bones): spanning exact
// [17 .. 162] with 4 px gaps, flush left & right with the Camera row.
constexpr float kTrailsX0 = 17, kTrailsX1 = 62, kGhostsX0 = 66, kGhostsX1 = 113;
constexpr float kBonesX0 = 117, kBonesX1 = 162;
constexpr const char* kBonesOnTip =
    "Bones on: the selected character's bone dots show for posing (the Rig drawer's Show "
    "bones). Click to hide.";
constexpr const char* kBonesOffTip =
    "Bones off. Click to show the selected character's bone dots for posing.";
constexpr const char* kTrailsOnTip =
    "Motion trails on: the selected object's Move track draws as a 3D path (cool when slow, "
    "warm when fast) with a tick at each key. Click to hide.";
constexpr const char* kTrailsOffTip = "Motion trails off. Click to show the selected object's "
                                      "Move path in the viewport.";
constexpr const char* kGhostsOnTip =
    "Onion-skin ghosts on: the selected character's previous (cyan) and next (amber) Pose "
    "keys draw as skeleton ghosts; without Pose keys its Move keys do, and a clip shows "
    "0.25 s either side of the playhead. Click to hide.";
constexpr const char* kGhostsOffTip =
    "Onion-skin ghosts off. Click to see the selected character's previous and next Pose "
    "keys (else Move keys, else its clip 0.25 s either side) as ghosts.";
const ImVec4 kFxViolet = t::Rgb(0x9B6BFF);
const ImVec4 kFxAmber = t::Rgb(0xFFB547);
constexpr float kFxPillX0 = kLockX0, kFxPillX1 = kLockX1;
constexpr float kFxMinWidth = 6;  // the shortest strip drawn (design px)
constexpr float kCutBlendHandleMin = 28;  // narrowest strip with a blend diamond
// + Cut: the Cuts lane gutter pill, where the Camera lane keeps Cam.
constexpr float kCutPillX0 = kLockX0, kCutPillX1 = kLockX1;
constexpr const char* kCutPillSplitTip =
    "+ Cut: split this strip at the playhead and hand the second half to the next camera.";
constexpr const char* kCutPillAddTip =
    "+ Cut: cut to the edited camera at the playhead.";
constexpr const char* kCutPillNoneTip =
    "+ Cut: move the playhead into a gap, or at least 0.05 s inside a strip.";
constexpr const char* kFxPillTip =
    "Browse FX: add a stock particle effect at the playhead, on the selected object or in "
    "front of the camera. Press Space or Play to trigger FX cues; right-click a cue to "
    "preview or edit.";
constexpr const char* kClipFxTip =
    "Add clip FX: stamps this clip's own stock particle events (reload sparks, cast glows) "
    "onto the FX track, timed to the strip's start, trim, speed and loop. Only clips with "
    "authored Valve particle events add cues; use Add FX... to pick any effect. One Undo step.";
constexpr const char* kAddFxHereTip =
    "Add FX: opens Browse FX to place any stock effect on this character's FX track at the "
    "clicked time.";
constexpr const char* kMuzzleFlashTip =
    "+ Muzzle flash: the hero's stock muzzle flash at this time, anchored to the gun's "
    "Muzzle (a 0.25 s burst). One Undo step.";
constexpr const char* kMuzzleAnchorTip =
    "Muzzle: the gun barrel's tip from the model's muzzle attachment (+X along the barrel); "
    "a hero without one uses its weapon bone or right hand.";
constexpr const char* kFxOffsetTip =
    "Offset along the anchor's axes: on a Muzzle +X runs down the barrel; elsewhere +X is "
    "the object's facing, +Y its left and +Z up. Drag to preview; one Undo step per drag.";
constexpr const char* kFxPositionTip =
    "The effect's world point. Drag to preview; one Undo step per drag.";
constexpr const char* kFxAnglesTip =
    "Turns the effect within its anchor (world for a world effect): pitch, yaw, roll in "
    "degrees. Drag to preview; one Undo step per drag.";

double nice_step(double seconds_per_px) {
    static constexpr double steps[]{0.05, 0.1, 0.25, 0.5, 1, 2, 5, 10, 15, 30, 60};
    for (double step : steps)
        if (step / seconds_per_px >= 64.0)
            return step;
    return 120.0;
}

}  // namespace

void OverlayPanel::sync_stage(const EditorSnapshot& state) noexcept {
    stage_ui_ = state.stage;
    // Pause map events: a persisted "off" is re-applied to a Stage session
    // that still publishes its default (paused), at most every 1.5 s. The
    // default needs no action, and a Replay session never sends one.
    if (state.stage && state.enabled && state.ready && !state.busy && !stage_map_events_paused_ &&
        (state.scene_appearance_flags & 8) != 0 && ImGui::GetCurrentContext()) {
        const double now = ImGui::GetTime();
        if (now >= stage_map_events_retry_ && now >= stage_map_events_pending_until_ &&
            editor_enqueue(EditorAction::SetStageMapEvents, 0))
            stage_map_events_retry_ = now + 1.5;
    }
    // Stage opens the bottom dock on Anim (no Replay or Campaths tabs).
    if (stage_ui_ && timeline_mode() < 2)
        set_dock_mode(3);
}

void OverlayPanel::set_dock_mode(unsigned mode) noexcept {
    if (mode > 3)
        return;
    if (stage_ui_ && mode < 2)
        mode = 3;
    const bool was_anim = anim_view_;
    curve_view_ = mode == 2;
    if (!curve_view_)
        curve_fullscreen_ = false;
    anim_view_ = mode == 3;
    if (mode < 2)
        lite_campath_timeline_ = mode == 1;
    // Couple Anim <-> Replay bottom tab switches with Kara's animated
    // Replay (top) <-> Stage (side) rail transition (docs/collab/prototype/index.html:1060).
    // Curves (mode == 2) is shared by Replay (Camera curves) and Stage (Move/Face curves),
    // so switching to Curves keeps whichever rail layout is active.
    if (rail_mode_initialized_ && !stage_ui_ && mode != 2) {
        const int want_rail = anim_view_ ? 1 : 0;
        const bool already_heading =
            rail_design_ && rail_design_->mode_switch.phase != 0 &&
            rail_design_->mode_switch.target_mode == want_rail;
        if (rail_mode_ != want_rail && !already_heading)
            set_rail_mode(want_rail, true);
    }
    lite_replay_dragging_ = false;
    timeline_bar_drag_ = 0;
    timeline_ruler_scrubbing_ = false;
    timeline_panning_ = false;
    timeline_view_id_ = nullptr;
    if (!curve_view_) {
        curve_anim_drag_ = {};
        curve_bezier_drag_ = {};
        curve_anim_panning_ = false;
        if (curve_anim_scrubbing_) {
            curve_anim_scrubbing_ = false;
            sr::clear_anim_scrub();
        }
    }
    cancel_position_graph();
    if (was_anim && !anim_view_) {
        if (anim_.replay_sync_playing) {
            if (rail_design_)
                rail_design_->send(EditorAction::PlayPause);
            sr::set_anim_playing(false);
            anim_.replay_sync_playing = anim_.replay_sync_saw_running = false;
        }
        cancel_anim_interaction();
        stop_anim_audio_sync();
    }
}

bool OverlayPanel::draw_dock_modes() {
    // Kara Replay Bar v5: when not fullscreen Curves, the attached top #tab strip
    // owns the 3 mode tabs (Replay | Curves | Anim) and populates dock_mode_rects_.
    if (rail_drawing_ && !(curve_view_ && curve_fullscreen_))
        return false;
    const unsigned mode = timeline_mode();
    bool changed = false;
    dock_mode_rects_[1] = ImVec4();
    if (stage_ui_) {
        dock_mode_rects_[0] = ImVec4();
        constexpr unsigned kStageOrder[2]{3u, 2u};
        float x = kModeX[0];
        for (unsigned id : kStageOrder) {
            k::At(x, 17);
            if (k::Tab(kModeNames[id], id == mode, kModeW[id]) && id != mode) {
                set_dock_mode(id);
                ImGui::ClearActiveID();
                changed = true;
            }
            const auto low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
            dock_mode_rects_[id] = ImVec4(low.x, low.y, high.x, high.y);
            x += kModeW[id] + 4.0f;
        }
        return changed;
    }
    constexpr unsigned kReplayOrder[3]{0u, 2u, 3u};
    float x = kModeX[0];
    for (unsigned id : kReplayOrder) {
        const bool selected = (id == 0u) ? (mode == 0u || mode == 1u) : (id == mode);
        k::At(x, 17);
        if (k::Tab(kModeNames[id], selected, kModeW[id]) && !selected) {
            set_dock_mode(id);
            ImGui::ClearActiveID();
            changed = true;
        }
        const auto low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        dock_mode_rects_[id] = ImVec4(low.x, low.y, high.x, high.y);
        x += kModeW[id] + 4.0f;
    }
    return changed;
}

void OverlayPanel::cancel_anim_interaction() noexcept {
    // No ImGui here: a device loss or a hidden overlay calls this too.
    if (anim_.drag == DragScrub)
        sr::clear_anim_scrub();
    anim_.last_replay_scrub_tick = -1;
    if (anim_.pan_button >= 0 && anim_.pan_active) {
        const double span = std::max(0.05, anim_.view_end - anim_.view_start);
        anim_.view_start = anim_.pan_view_start;
        anim_.view_end = anim_.pan_view_start + span;
        anim_.scroll = anim_.pan_scroll;
    }
    if (anim_.bar_drag != 0) {
        anim_.view_start = anim_.bar_view_start;
        anim_.view_end = anim_.bar_view_end;
    }
    if (anim_.vbar_drag)
        anim_.scroll = anim_.vbar_scroll;
    if (anim_.drag == DragMarquee)
        anim_.multi_sel = anim_.marquee_base;
    anim_.vbar_drag = false;
    anim_.drag = DragNone;
    anim_.drag_index = -1;
    anim_.marker_drag_index = -1;
    anim_.scrub_snapped = false;
    anim_.drag_snap_active = false;
    anim_.fx_drop_new_track = false;
    anim_.marquee_active = false;
    anim_.group_delta = 0.0;
    anim_.group_toggle_on_click = false;
    anim_.group_shift_added = false;
    anim_.time_editing = false;
    anim_.pan_button = -1;
    anim_.pan_active = false;
    anim_.bar_drag = 0;
}

void OverlayPanel::stop_anim_audio_sync() noexcept {
    if (!anim_.audio_sync_playing)
        return;
    if (rail_design_) {
        CameraPose p{};
        p[0] = double(kAnimAudioPlayback);
        p[1] = 0.0;
        p[2] = anim_.audio_sync_time;
        rail_design_->send(EditorAction::SceneAnimAudio, 0.0, &p);
    }
    anim_.audio_sync_playing = false;
}

void OverlayPanel::stop_anim_transport() noexcept {
    anim_.replay_sync_playing = anim_.replay_sync_saw_running = false;
    cancel_anim_interaction();
    sr::clear_anim_overrides();
    stop_anim_audio_sync();
}

float OverlayPanel::anim_dock_height() const noexcept {
    // Expand or contract the dock dynamically with active lanes and #side lane height
    // unless the user explicitly locked a custom dock height.
    const float auto_h = anim_.auto_content_h > 0.0f ? anim_.auto_content_h : anim_.height;
    const float base = anim_.user_resized ? anim_.height : auto_h;
    return std::clamp(std::max(base, 190.0f + anim_.drawer_h), 190.0f, 560.0f);
}

bool OverlayPanel::anim_replay_scrub_settling() const noexcept {
    return !stage_ui_ && anim_view_ && anim_.replay_sync &&
           (anim_.drag == DragScrub || anim_.replay_sync_playing ||
            ImGui::GetTime() < anim_.replay_scrub_settle_until);
}

void OverlayPanel::draw_anim_workspace(const EditorSnapshot& state) {
    auto& d = *rail_design_;
    auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const ImVec2 o = ImGui::GetWindowPos();
    auto* dl = ImGui::GetWindowDrawList();
    const float height = anim_dock_height();
    const auto timeline = editor_scene_anim_snapshot();
    const auto scene = editor_scene_sandbox_snapshot();
    const auto clock = sr::anim_clock();
    const bool has_tracks = timeline && timeline->active();
    // The transport (ruler scrub, typed playhead, Play / Space, Loop, Cam /
    // Free preview) works on every published timeline, even an empty one or
    // one with camera keys only: its playhead runs over 0 .. duration.
    const bool transport = timeline != nullptr;
    // Stage FX cues: each sits on its object's FX lane; a cue whose object is
    // gone (the editor prunes it with the object) shows on the world lane.
    const auto fx = editor_stage_fx_snapshot();
    const std::uint32_t fx_count =
        fx ? std::min<std::uint32_t>(fx->count, std::uint32_t(stage_fx::kMaxCues)) : 0u;
    auto fx_lane_uid = [&](const stage_fx::Cue& cue) -> std::uint32_t {
        return cue.uid && scene && scene->find(cue.uid) ? cue.uid : 0u;
    };
    // The shot's named cameras and cut strips (DLYCUT01); a shot without the
    // block shows the default Cam A.
    const auto cuts_published = editor_camera_cuts_snapshot();
    static const camera_cuts::Config kDefaultCameras{};
    const camera_cuts::Config& cameras = cuts_published ? *cuts_published : kDefaultCameras;
    const std::size_t cut_count = cameras.cuts.size();
    // Cut blends (DLYTME01): used only while its cut count matches DLYCUT01's
    // (the two blocks are published one after the other).
    const auto shot_timing_published = editor_shot_timing_snapshot();
    const shot_timing::Config* timing =
        shot_timing_published && shot_timing_published->cut_count == cut_count
            ? shot_timing_published.get()
            : nullptr;
    // The camera a blended strip blends out of: the previous strip's when it
    // ends at this strip's start, else Cam A (uncovered time plays Cam A).
    auto blend_source = [&](std::size_t index) -> std::uint32_t {
        if (index > 0 && index < cut_count &&
            std::abs(cameras.cuts[index - 1].end() - double(cameras.cuts[index].start)) < 1e-4)
            return cameras.cuts[index - 1].cam_id;
        return 0u;
    };
    // Anim audio (DLYAUD01) + multi-bus stems (DLYBUS01): Music waveform,
    // auto-collapsing Voice/SFX bus lanes, beats, markers, and Face bar.
    const auto audio = editor_anim_audio_snapshot();
    const auto bus = editor_anim_bus_snapshot();
    const bool audio_loaded = audio && audio->has_audio();
    const bool audio_snap = audio && audio->snap_beats();
    const unsigned beat_count = audio ? unsigned(audio->beat_count) : 0u;
    const unsigned marker_count = audio ? unsigned(audio->marker_count) : 0u;
    const bool face_bar_available = audio && audio->has_face_bar();
    const unsigned voice_clip_count = bus ? bus->voice_count() : 0u;
    const unsigned sfx_clip_count = bus ? bus->sfx_count() : 0u;
    const unsigned total_bus_clips = voice_clip_count + sfx_clip_count;
    if (total_bus_clips > 0 && anim_.bus_clips_seen == 0)
        anim_.wave_open = true;  // auto-open audio drawer on first Voice/SFX clip drop
    anim_.bus_clips_seen = total_bus_clips;
    // Empty Voice and SFX lanes stay collapsed (0 px) until the first clip lands.
    {
        const float step = std::clamp(io.DeltaTime / 0.12f, 0.0f, 1.0f);
        auto approach = [&](float& value, bool on) {
            const float target = on ? 1.0f : 0.0f;
            value = value < target ? std::min(target, value + step)
                                   : std::max(target, value - step);
        };
        approach(anim_.wave_anim, anim_.wave_open);
        approach(anim_.voice_anim, anim_.wave_open && voice_clip_count > 0);
        approach(anim_.sfx_anim, anim_.wave_open && sfx_clip_count > 0);
        approach(anim_.face_anim, anim_.wave_open && anim_.face_bar_open && face_bar_available);
    }
    auto smooth01 = [](float v) { return v * v * (3.0f - 2.0f * v); };
    const float wave_h = std::round(kWaveDrawerH * smooth01(anim_.wave_anim));
    const float voice_h = std::round(kVoiceDrawerH * smooth01(anim_.voice_anim));
    const float sfx_h = std::round(kSfxDrawerH * smooth01(anim_.sfx_anim));
    const float face_h = std::round(kFaceBarH * smooth01(anim_.face_anim));
    const float drawer_h = wave_h + voice_h + sfx_h + face_h;
    anim_.drawer_h = drawer_h;
    const float kRulerY = marker_count ? (kMarkerStripY + kMarkerStripH) : kRulerYRest;
    const float kLanesYBase = kRulerY + kRulerH + 1.0f;
    // Kara #tracks order: the audio rows sit inside the lanes (after the
    // actors, before Stage FX), so the lanes start right under the ruler.
    const float kLanesY = kLanesYBase;
    // Beat and marker times for Shift-snapping while Snap to beats is on.
    auto add_audio_marks = [&](std::vector<double>& marks, double limit) {
        if (!audio_snap)
            return;
        for (unsigned i = 0; i < beat_count; ++i)
            if (double(audio->beats[i]) >= 0.0 && double(audio->beats[i]) <= limit)
                marks.push_back(double(audio->beats[i]));
        for (unsigned i = 0; i < marker_count; ++i) {
            if (anim_.drag == DragMarker && int(i) == anim_.marker_drag_index)
                continue;  // a dragged marker never snaps to itself
            if (double(audio->markers[i].time_s) >= 0.0 && double(audio->markers[i].time_s) <= limit)
                marks.push_back(double(audio->markers[i].time_s));
        }
    };
    // The shot's cameras (the full-shot guide, not the 32-row list page). A
    // freshly added camera without keys publishes the camera playback falls
    // back to as its guide (keeping the cut-assembled preview alive): its
    // Camera lane stays empty instead of showing another camera's diamonds.
    const bool edited_camera_empty =
        cuts_published && cameras.multicam() && cameras.keys[cameras.active] == 0;
    const auto graph = edited_camera_empty ? std::shared_ptr<const VisualizationPath>{}
                                           : visualization_snapshot();
    const std::size_t camera_count = graph ? graph->graph_keys().size() : 0;
    EditorCameraList camera_list{};
    const bool camera_list_ok = camera_count && editor_camera_list(camera_list) &&
                                camera_list.total == camera_count &&
                                camera_list.total == state.camera_count &&
                                graph->project_revision() == camera_list.revision;
    const auto collab_snap = collab_tl_.mirroring ? editor_collab_snapshot() : nullptr;
    const CollabPeer* mirror_peer =
        collab_snap && collab_snap->mirroring_timeline()
            ? collab_snap->find(collab_snap->follow_peer_id)
            : nullptr;
    const float duration =
        mirror_peer && mirror_peer->duration_s > 0.0f
            ? mirror_peer->duration_s
            : (timeline ? timeline->duration : anim::kDurationDefault);
    const bool loop = mirror_peer ? mirror_peer->looping() : (timeline ? timeline->loop : true);
    // Play repeats (Loop on) or stops at the end of the longest animation
    // (including Stage FX cues and Camera Cuts), not the duration's empty tail;
    // the playhead still scrubs the whole duration.
    const double raw_content_end = timeline ? anim::content_end(*timeline) : 0.0;
    const double cuts_end =
        timeline ? std::clamp(camera_cuts::content_end(cameras), 0.0, double(duration)) : 0.0;
    double bus_clips_end = 0.0;
    if (bus) {
        const unsigned n = std::min<unsigned>(bus->clip_count, kAnimBusMaxClips);
        for (unsigned i = 0; i < n; ++i)
            bus_clips_end = std::max(
                bus_clips_end, double(bus->clips[i].start_s) + double(bus->clips[i].duration_s));
        bus_clips_end = std::clamp(bus_clips_end, 0.0, double(duration));
    }
    const bool has_content = raw_content_end > anim::kPlaybackEndMin ||
                             cuts_end > anim::kPlaybackEndMin ||
                             bus_clips_end > anim::kPlaybackEndMin;
    double play_end = timeline ? anim::playback_end(*timeline) : double(duration);
    if (timeline && (cuts_end > anim::kPlaybackEndMin || bus_clips_end > anim::kPlaybackEndMin))
        play_end = std::max({raw_content_end, cuts_end, bus_clips_end});
    const double loop_min_span = std::min(0.05, std::max(0.01, double(duration) * 0.25));
    double eff_loop_in = 0.0;
    // On a fresh empty 15 s timeline, default the loop range to 0..10 s so the
    // right ] loop handle sits cleanly inside the ruler with room to spare.
    double eff_loop_out =
        !has_content && double(duration) > anim::kDefaultLoopEnd
            ? anim::kDefaultLoopEnd
            : play_end;
    if (anim_.loop_range_custom) {
        eff_loop_in = std::clamp(anim_.loop_in, 0.0, std::max(0.0, double(duration) - loop_min_span));
        eff_loop_out = std::clamp(anim_.loop_out, eff_loop_in + loop_min_span, double(duration));
        anim_.loop_in = eff_loop_in;
        anim_.loop_out = eff_loop_out;
    }
    const bool loop_range_override =
        anim_.loop_range_custom || eff_loop_out < play_end - 1e-4;
    sr::set_anim_loop_range(transport && loop && loop_range_override, eff_loop_in, eff_loop_out);
    // Replay metadata and workspace for live replay frame sync + Clip In/Out.
    EditorLiteReplayInfo replay_info{};
    const bool have_replay_info = !stage_ui_ && editor_lite_replay_info(replay_info) &&
                                  (replay_info.flags & kLiteFlagStartTick);
    const auto replay_ws = stage_ui_ ? nullptr : editor_demo_workspace_snapshot();
    const bool replay_fast = replay_ws && replay_ws->available() && replay_ws->seamless();
    const bool replay_scrub_settling =
        !stage_ui_ && anim_.replay_sync &&
        (anim_.replay_sync_playing || ImGui::GetTime() < anim_.replay_scrub_settle_until);
    if (state.paused && anim_.drag != DragScrub && !replay_scrub_settling)
        anim_.last_replay_scrub_tick = -1;
    // Stage Collab: while the Anim clock mirrors the followed peer's timeline
    // the dock only watches (no Play, scrub, key, clip or cue edits of its own).
    const bool editable = state.ready && !state.busy && (state.paused || replay_scrub_settling) &&
                          !state.playing && !state.attach_preview && !state.blender_exporting &&
                          !collab_tl_.mirroring &&
                          !editor_recording_locks_cameras(editor_recording_status().state);
    // A read-only Stage Collab Viewer sees cut blends but gets no blend handle.
    const auto collab_role = editor_collab_snapshot();
    const bool blend_editable = editable && !(collab_role && collab_role->view_only());
    // Camera keys edit the shot itself: the panel must own the paused camera.
    const bool camera_editable =
        editable && camera_list_ok && state.owner == EditorOwner::Panel;
    // Synced audio: the desktop player follows the dock's transport. Tell it
    // whenever Play starts or stops (Space, Play / Pause, the end of a
    // non-looping take, a scrub) or the playhead jumps while playing (a
    // seek); a loop wrap it already plays seamlessly. Never an Undo step.
    {
        const bool want =
            clock.playing && !clock.scrubbing && (audio_loaded || total_bus_clips > 0);
        const double t = std::clamp(clock.time, 0.0, kAnimAudioTimeLimit);
        const double loop_a = loop ? std::clamp(eff_loop_in, 0.0, kAnimAudioTimeLimit) : 0.0;
        const double loop_b = loop ? std::clamp(eff_loop_out, 0.0, kAnimAudioTimeLimit) : 0.0;
        bool resend = want != anim_.audio_sync_playing;
        if (!resend && want) {
            const bool loop_changed =
                std::abs(loop_a - anim_.audio_sync_loop_a) > 1e-3 ||
                std::abs(loop_b - anim_.audio_sync_loop_b) > 1e-3;
            const double previous = anim_.audio_sync_time;
            const bool wrapped = loop && t < previous - 0.05 && previous >= loop_b - 0.3 &&
                                 t <= loop_a + 0.3;
            if (loop_changed ||
                (!wrapped &&
                 (t < previous - 0.05 || t > previous + double(io.DeltaTime) + 0.35)))
                resend = true;
        }
        if (resend) {
            CameraPose p{};
            p[0] = double(kAnimAudioPlayback);
            p[1] = want ? 1.0 : 0.0;
            p[2] = t;
            p[3] = loop_a;
            p[4] = loop_b;
            if (d.send(EditorAction::SceneAnimAudio, 0.0, &p)) {
                anim_.audio_sync_playing = want;
                anim_.audio_sync_loop_a = loop_a;
                anim_.audio_sync_loop_b = loop_b;
            }
        }
        anim_.audio_sync_time = t;
    }
    double now = clock.running ? clock.time : (timeline ? double(timeline->playhead) : 0.0);
    if (anim_.drag == DragScrub)
        now = anim_.scrub_time;
    auto screen = [&](float x, float y) { return ImVec2(o.x + x * s, o.y + y * s); };
    anim_.rects[0] = ImVec4(o.x, o.y, o.x + 1120 * s, o.y + height * s);
    if (collab_tl_.mirroring)
        draw_collab_timeline_banner(anim_.rects[0]);
    // A released key drag stays where it was dropped until the publication
    // agrees (the timeline's sequence or the camera list's revision moves),
    // so the key never steps back while the edit travels to the editor.
    if (anim_.hold_kind) {
        const bool camera_hold = anim_.hold_kind == 4;
        const bool published =
            camera_hold ? !graph || graph->project_revision() != anim_.hold_sequence
                        : !timeline || timeline->sequence != anim_.hold_sequence;
        const std::size_t limit = camera_hold ? camera_count
                                  : !timeline ? 0
                                  : anim_.hold_kind == 2 ? timeline->poses.size()
                                                         : timeline->moves.size();
        if (published || ImGui::GetTime() > anim_.hold_until || anim_.hold_index < 0 ||
            std::size_t(anim_.hold_index) >= limit)
            anim_.hold_kind = 0;
    }
    auto held_time = [&](int kind, int index, double published_time) {
        return anim_.hold_kind == kind && anim_.hold_index == index ? anim_.hold_time
                                                                    : published_time;
    };
    auto start_hold = [&](int kind, int index, double time) {
        anim_.hold_kind = kind;
        anim_.hold_index = index;
        anim_.hold_time = time;
        anim_.hold_until = ImGui::GetTime() + .5;
        anim_.hold_sequence = kind == 4 ? (graph ? graph->project_revision() : 0u)
                                        : (timeline ? timeline->sequence : 0u);
    };

    // Selection: the drawer's placed object (a character for poses and clips).
    const unsigned selected = sandbox_selection();
    const unsigned scene_count =
        scene ? std::min<unsigned>(scene->count, unsigned(scene_sandbox::kMaxItems)) : 0u;
    const scene_sandbox::Item* chosen =
        scene && selected < scene_count ? &scene->items[selected] : nullptr;
    const bool chosen_character = chosen && chosen->rig();

    auto replay_tick_at = [&](double time_s, std::int64_t& out_tick) -> bool {
        if (!have_replay_info)
            return false;
        double snapped = 0.0;
        std::int64_t tick = 0;
        if (!snap_camera_time(std::max(0.0, time_s), replay_info, snapped, tick))
            return false;
        const std::int64_t total =
            (replay_info.flags & kLiteFlagTotalTicks) ? replay_info.total_ticks : -1;
        if (!valid_lite_seek_tick(double(tick), total))
            return false;
        out_tick = tick;
        return true;
    };
    auto sync_replay_at = [&](double time_s, bool live_drag) {
        if (!anim_.replay_sync || !have_replay_info || !state.ready || state.busy ||
            state.playing || state.attach_preview || collab_tl_.mirroring ||
            editor_recording_locks_cameras(editor_recording_status().state))
            return;
        std::int64_t tick = 0;
        if (!replay_tick_at(time_s, tick))
            return;
        const double now_ui = ImGui::GetTime();
        if (live_drag) {
            if (!replay_fast)
                return;
            if (tick == anim_.last_replay_scrub_tick ||
                (anim_.last_replay_scrub_tick >= 0 && now_ui - anim_.last_replay_scrub_sent < 0.033))
                return;
            if (d.send(EditorAction::SeekReplayTick, double(tick))) {
                anim_.last_replay_scrub_tick = tick;
                anim_.last_replay_scrub_sent = now_ui;
                anim_.replay_scrub_settle_until = now_ui + 0.65;
            }
            return;
        }
        if (tick == std::int64_t(state.tick) ||
            (replay_fast && tick == anim_.last_replay_scrub_tick))
            return;
        if (d.send(EditorAction::SeekReplayTick, double(tick))) {
            anim_.last_replay_scrub_tick = tick;
            anim_.last_replay_scrub_sent = now_ui;
            if (replay_fast)
                anim_.replay_scrub_settle_until = now_ui + 0.65;
        }
    };
    auto send_playhead = [&](double time, double limit = -1.0, bool sync_replay = true) {
        CameraPose p{};
        p[0] = 1;
        const double clamped = std::clamp(time, 0.0, limit > 0.0 ? limit : double(duration));
        p[1] = clamped;
        if (d.send(EditorAction::SceneAnimTimeline, 0, &p)) {
            gDockPlayheadSequence.store(timeline ? timeline->sequence : 0u,
                                        std::memory_order_release);
            gDockPlayheadPending.store(true, std::memory_order_release);
        }
        if (sync_replay)
            sync_replay_at(clamped, false);
    };
    // + Muzzle flash: the editor picks the hero's stock flash and stamps a
    // short burst on its Muzzle at `time` (one Undo step).
    auto send_muzzle_flash = [&](std::uint32_t uid, double time) {
        CameraPose p{};
        p[0] = stage_fx::kEditMuzzle;
        p[1] = double(uid);
        p[2] = std::round(std::clamp(time, 0.0, double(stage_fx::kStartMax)) * 10000.0) / 10000.0;
        p[3] = double(stage_fx::Anchor::Muzzle);
        p[4] = double(stage_fx::kMuzzleBurst);
        d.send(EditorAction::SceneAnimFxEdit, 0.0, &p);
    };
    // A camera request addressed by its full-shot index: the list revision in
    // pose[0], the camera's own time in pose[3] and the full-shot marker in
    // pose[4], so neither the 32-row page nor a stale index can misdirect it.
    auto camera_request = [&](EditorAction action, int index, double arg = 0.0,
                              double arg2 = 0.0) {
        if (!camera_list_ok || index < 0 || std::size_t(index) >= camera_count)
            return false;
        CameraPose p{};
        p[0] = double(camera_list.revision);
        p[1] = arg;
        p[2] = arg2;
        p[3] = graph->graph_keys()[std::size_t(index)].time;
        p[4] = kEditorFullShotCameraTarget;
        return d.send(action, double(index), &p);
    };

    // Selection helpers shared by single-click, Shift/Ctrl-click, marquee box
    // and Delete. Multi-selection holds Anim items (1 clip, 2 pose, 3 move, 5 FX);
    // camera keys (4) stay single-select so full-shot revisions stay atomic.
    auto item_valid = [&](int kind, int index, std::uint32_t fx_id) -> bool {
        if (index < 0)
            return false;
        if (kind == 1)
            return timeline && std::size_t(index) < timeline->strips.size();
        if (kind == 2)
            return timeline && std::size_t(index) < timeline->poses.size();
        if (kind == 3)
            return timeline && std::size_t(index) < timeline->moves.size();
        if (kind == 5)
            return fx && std::uint32_t(index) < fx_count &&
                   fx->cues[std::size_t(index)].id == fx_id;
        return false;
    };
    auto sync_primary_from_multi = [&] {
        if (anim_.multi_sel.empty()) {
            if (anim_.sel_kind != 4 && anim_.sel_kind != 8) {
                anim_.sel_kind = 0;
                anim_.sel_index = -1;
                anim_.sel_fx_id = 0;
            }
            return;
        }
        const auto& last = anim_.multi_sel.back();
        anim_.sel_kind = last.kind;
        anim_.sel_index = last.index;
        anim_.sel_fx_id = last.fx_id;
    };
    auto prune_multi_sel = [&] {
        if (anim_.sel_kind == 4) {
            anim_.multi_sel.clear();
            return;
        }
        if (anim_.sel_kind == 8) {
            // A cut strip stays single-select while it exists.
            anim_.multi_sel.clear();
            if (anim_.sel_index < 0 || std::size_t(anim_.sel_index) >= cut_count) {
                anim_.sel_kind = 0;
                anim_.sel_index = -1;
            }
            return;
        }
        anim_.multi_sel.erase(
            std::remove_if(anim_.multi_sel.begin(), anim_.multi_sel.end(),
                           [&](const AnimDock::AnimSelItem& it) {
                               return !item_valid(it.kind, it.index, it.fx_id);
                           }),
            anim_.multi_sel.end());
        if (anim_.multi_sel.empty() && anim_.sel_kind != 0 &&
            item_valid(anim_.sel_kind, anim_.sel_index, anim_.sel_fx_id)) {
            anim_.multi_sel.push_back({anim_.sel_kind, anim_.sel_index, anim_.sel_fx_id, 0.f, 0.f});
        }
        sync_primary_from_multi();
    };
    auto is_selected = [&](int kind, int index) -> bool {
        if (kind == 4 || kind == 8)
            return anim_.sel_kind == kind && anim_.sel_index == index;
        for (const auto& it : anim_.multi_sel)
            if (it.kind == kind && it.index == index)
                return true;
        return anim_.sel_kind == kind && anim_.sel_index == index;
    };
    auto clear_sel = [&] {
        anim_.sel_kind = 0;
        anim_.sel_index = -1;
        anim_.sel_fx_id = 0;
        anim_.multi_sel.clear();
    };
    auto set_single_sel = [&](int kind, int index, std::uint32_t fx_id = 0) {
        anim_.sel_kind = kind;
        anim_.sel_index = index;
        anim_.sel_fx_id = fx_id;
        anim_.multi_sel.clear();
        if (kind == 1 || kind == 2 || kind == 3 || kind == 5)
            anim_.multi_sel.push_back({kind, index, fx_id, 0.f, 0.f});
    };
    auto add_to_sel = [&](int kind, int index, std::uint32_t fx_id = 0) {
        if (anim_.sel_kind == 4 || anim_.sel_kind == 8) {
            anim_.sel_kind = 0;
            anim_.sel_index = -1;
        }
        for (const auto& it : anim_.multi_sel)
            if (it.kind == kind && it.index == index)
                return;
        anim_.multi_sel.push_back({kind, index, fx_id, 0.f, 0.f});
        sync_primary_from_multi();
    };
    auto remove_from_sel = [&](int kind, int index) {
        anim_.multi_sel.erase(
            std::remove_if(anim_.multi_sel.begin(), anim_.multi_sel.end(),
                           [&](const AnimDock::AnimSelItem& it) {
                               return it.kind == kind && it.index == index;
                           }),
            anim_.multi_sel.end());
        sync_primary_from_multi();
    };
    prune_multi_sel();

    // ----- Kara [data-t=a] #top Toolbar (y = 10..44, 34 px tall) ---------------
    const bool show_anim_add = rail_part_visible(d.bar_hidden_mask, kPartAnimAdd);
    const bool show_anim_rec = rail_part_visible(d.bar_hidden_mask, kPartAnimRec);
    const bool show_anim_readout = rail_part_visible(d.bar_hidden_mask, kPartReadout);
    const bool show_anim_tools = rail_part_visible(d.bar_hidden_mask, kPartAnimTools);
    const bool show_anim_blend = rail_part_visible(d.bar_hidden_mask, kPartAnimBlend);
    const bool show_anim_overlays = rail_part_visible(d.bar_hidden_mask, kPartAnimOverlays);
    k::BeginRegion(o, 1120);
    draw_dock_modes();
    anim_.rects[3] = anim_.rects[4] = anim_.rects[5] = anim_.rects[6] = anim_.rects[7] = ImVec4();
    anim_.rects[11] = anim_.rects[13] = ImVec4();
    anim_.rects[28] = anim_.rects[29] = anim_.rects[31] = anim_.rects[21] = ImVec4();
    // 1. [Add v] dropdown (70 x 34 px at x = 20)
    if (show_anim_add) {
        k::At(kAddMenuX, kTopY);
        const ImRect ar = k::Place(kAddMenuW, kTopH);
        const ImGuiID aid = ImGui::GetID("##anim-add-menu-btn");
        bool ahov = false, aheld = false, apressed = false;
        if (editable) {
            if (ImGui::ItemAdd(ar, aid))
                apressed = ImGui::ButtonBehavior(ar, aid, &ahov, &aheld);
        } else {
            ImGui::ItemAdd(ar, 0);
            ahov = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
        }
        const bool aopen = ImGui::IsPopupOpen("##anim-add-menu");
        if (apressed)
            ImGui::OpenPopup("##anim-add-menu");
        // Kara #addb (.box): 70 x 34, #0E0E0E + 1 px #29292D, r4, #17171A on
        // hover; "Add" 500 12 white 12 px in; the 16 px 'down' chevron
        // (M4 6L8 10L12 6) #A6A6A6 8 px from the right.
        const ImVec4 afill = !editable ? ImVec4(t::bg_field.x, t::bg_field.y, t::bg_field.z, .5f)
                             : (ahov || aopen) ? t::bg_field_soft
                                               : t::bg_field;
        dl->AddRectFilled(ar.Min, ar.Max, t::U32(afill), 4.0f * s);
        dl->AddRect(ImVec2(ar.Min.x + .5f * s, ar.Min.y + .5f * s),
                    ImVec2(ar.Max.x - .5f * s, ar.Max.y - .5f * s), t::U32(t::border_default),
                    3.5f * s, 0, s);
        const ImU32 aink = t::U32(!editable ? t::text_dim : t::text_primary);
        k::PaintText(dl, k::Role::BodyMedium, "Add",
                     ImVec2(ar.Min.x + 12.0f * s, ar.Min.y + 9.0f * s), 16, aink);
        rail_icons::StrokeSvg(dl, "M4 6 L8 10 L12 6",
                              ImVec2(ar.Max.x - 24.0f * s, (ar.Min.y + ar.Max.y) * 0.5f - 8.0f * s),
                              s, std::max(1.0f, s),
                              t::U32(!editable ? t::text_dim : t::text_muted), true);
        if (ahov && !aopen)
            k::ShowTooltip("Add a camera cut, pose key, move key, clip, stage effect, or audio.");
        // Kara addMenu: a 196 px .pop seated 4 px above the button (Cut to,
        // Pose key, Move key, Clip, Stage effect), fading in like @keyframes
        // pop (.16 s). 0.9.1's audio, focus, easing and sync rows follow in
        // the same row look.
        const float add_in = anim_pop_in(aid + 1, apressed, reduced_motion_ ? 0.0f : 0.16f);
        ImGui::SetNextWindowPos(ImVec2(ar.Min.x, ar.Min.y - 4.0f * s), ImGuiCond_Always,
                                ImVec2(0.0f, 1.0f));
        // 196 px unless a kept 0.9.1 row needs more room for its name.
        const float add_w = std::max({196.0f, anim_pop_row_width("Audio & markers...", "Shift", "M") + 8.0f,
                                      anim_pop_row_width("New Move keys: Smooth", nullptr, nullptr) + 8.0f,
                                      anim_pop_row_width("Focus selected object", nullptr, nullptr) + 8.0f});
        ImGui::SetNextWindowSize(ImVec2(std::round(add_w) * s, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * add_in);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f * s, 4.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 4.0f * s);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, std::max(1.0f, s));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, t::bg_window);
        ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
        const bool add_open = ImGui::BeginPopup("##anim-add-menu");
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(5);
        if (add_open) {
            const std::uint32_t cut_target = cameras.active == 0u ? 1u : 0u;
            std::string cut_label = "Cut to ";
            if (cameras.has(cut_target)) {
                std::string_view nm = cameras.name(cut_target);
                if (nm.size() > 4 && nm.substr(0, 4) == "Cam ")
                    nm.remove_prefix(4);
                cut_label.append(nm);
            } else {
                cut_label.push_back(char('A' + cut_target));
            }
            if (anim_pop_row("Cut to next camera", cut_label.c_str(), PopIcon::Video, nullptr, nullptr,
                             editable)) {
                CameraPose p{};
                p[0] = camera_cuts::kCutAdd;
                p[1] = std::clamp(now, 0.0, double(anim::kDurationMax));
                p[2] = std::min(double(anim::kDurationMax) - p[1], 1.5);
                p[3] = double(cut_target);
                d.send(EditorAction::SceneAnimCut, 0.0, &p);
            }
            anim_pop_rule();
            if (anim_pop_row("Pose key", "Pose key", PopIcon::Key, "I", nullptr,
                             editable && chosen_character)) {
                CameraPose p{};
                p[0] = 0;
                p[1] = std::clamp(now, 0.0, double(anim::kDurationMax));
                d.send(EditorAction::SceneAnimPoseKey, double(selected), &p);
            }
            if (anim_pop_row("Move key", "Move key", PopIcon::KeyOutline, nullptr, nullptr,
                             editable && chosen)) {
                CameraPose p{};
                p[0] = 0;
                p[1] = std::clamp(now, 0.0, double(anim::kDurationMax));
                p[3] = double(int(d.anim_default_move_easing == 0 ? anim::Easing::Linear
                                                                  : anim::Easing::Smooth) +
                              1);
                d.send(EditorAction::SceneAnimMoveKey, double(selected), &p);
            }
            anim_pop_rule();
            if (anim_pop_row("Animation clip", "Clip", PopIcon::Person, nullptr, nullptr,
                             editable && chosen_character)) {
                const auto poses = editor_scene_rig_snapshot();
                const rig::Pose* pose = poses ? poses->find(chosen->uid) : nullptr;
                if (pose && pose->clip.active()) {
                    const float speed = pose->clip.speed;
                    const float length =
                        std::max(anim::kStripMinLength,
                                 clip_seconds(scene.get(), chosen->uid, pose->clip.id) / speed);
                    CameraPose p{};
                    p[0] = 0;
                    p[1] = double(pose->clip.id);
                    p[2] = std::clamp(now, 0.0, double(anim::kDurationMax));
                    p[3] = std::min(double(anim::kDurationMax), double(length));
                    p[4] = speed;
                    p[5] = (pose->clip.loop ? anim::kStripLoop : 0u) |
                           (pose->clip.in_place ? anim::kStripInPlace : 0u);
                    d.send(EditorAction::SceneAnimClip, double(selected), &p);
                } else {
                    auto& popup = d.sandbox.clip_popup;
                    clip_popup_close(d);
                    popup.open = true;
                    popup.from_dock = true;
                    popup.uid = chosen->uid;
                    popup.frame = ImGui::GetFrameCount();
                }
            }
            if (anim_pop_row("Stage effect", "Stage effect", PopIcon::Spark, nullptr, nullptr,
                             editable)) {
                anim_.fx_add_override = false;
                anim_.fx_add_time = -1.0;
                open_fx_browser();
            }
            // 0.9.1 rows the prototype's Add menu does not have (kept).
            anim_pop_rule();
            if (anim_pop_row("Voice / SFX audio...", "Voice / SFX audio...", PopIcon::None, nullptr,
                             nullptr, editable)) {
                d.sandbox.page = 1;
                d.sandbox.source = 3;
                open_rail_tab(kRailTabLibrary, true);
            }
            bool audio_menu = false;
            if (anim_pop_row("Audio & markers...", "Audio & markers...", PopIcon::None, "Shift", "M",
                             editable && transport))
                audio_menu = true;
            if (anim_pop_row("Audio marker", "Audio marker", PopIcon::None, "M", nullptr,
                             editable && transport)) {
                CameraPose p{};
                p[0] = double(kAnimAudioAddMarker);
                p[1] = std::round(std::clamp(now, 0.0, kAnimAudioTimeLimit) * 10000.0) / 10000.0;
                d.send(EditorAction::SceneAnimAudio, 0.0, &p);
            }
            anim_pop_rule();
            if (stage_ui_ && scene_count > 1) {
                const bool focus_on = anim_focus_selected_;
                if (anim_pop_row("Focus selected object", "Focus selected object", PopIcon::None, nullptr,
                                 nullptr, true, &focus_on))
                    anim_focus_selected_ = !anim_focus_selected_;
            }
            const bool is_lin = d.anim_default_move_easing == 0;
            if (anim_pop_row(is_lin ? "New Move keys: Linear" : "New Move keys: Smooth",
                             is_lin ? "New Move keys: Linear" : "New Move keys: Smooth",
                             PopIcon::None, nullptr, nullptr, true)) {
                d.anim_default_move_easing = is_lin ? 1 : 0;
            }
            if (!stage_ui_) {
                const bool sync_on = anim_.replay_sync;
                if (anim_pop_row("Sync with game replay", "Sync with game replay", PopIcon::None, nullptr,
                                 nullptr, true, &sync_on)) {
                    anim_.replay_sync = !anim_.replay_sync;
                    anim_.last_replay_scrub_tick = -1;
                }
            }
            ImGui::EndPopup();
            if (audio_menu)
                ImGui::OpenPopup("##anim-audio-menu");
        }
    }

    // 2. [Rec | Key] segmented capsule (66 x 34 px at x = 100, Kara index.html:577)
    if (show_anim_rec) {
        const ImVec2 seg0 = screen(kRecKeyX, kTopY);
        const ImVec2 seg1 = screen(kRecKeyX + kRecKeyW, kTopY + kTopH);
        dl->AddRectFilled(seg0, seg1, t::U32(t::bg_field), 6.f * s);
        dl->AddRect(seg0, seg1, t::U32(t::border_chip), 6.f * s, 0, s);

        // Rec (Auto-Key) cell: 28 x 28
        const bool published = timeline && timeline->autokey;
        if (anim_.autokey_pending >= 0 &&
            (ImGui::GetTime() >= anim_.autokey_until ||
             published == (anim_.autokey_pending == 1)))
            anim_.autokey_pending = -1;
        const bool autokey_on = anim_.autokey_pending >= 0 ? anim_.autokey_pending == 1 : published;
        anim_.autokey_shown = autokey_on;
        const ImVec2 r0 = screen(kRecKeyX + 3.f, kTopY + 3.f);
        const ImVec2 r1 = screen(kRecKeyX + 31.f, kTopY + 31.f);
        ImGui::SetCursorScreenPos(r0);
        const bool rclk = ImGui::InvisibleButton("   Auto###anim-autokey",
                                                 ImVec2(28.f * s, 28.f * s));
        const bool rhov = ImGui::IsItemHovered();
        anim_.rects[13] = ImVec4(r0.x, r0.y, r1.x, r1.y);
        if (autokey_on)
            dl->AddRectFilled(r0, r1, IM_COL32(255, 72, 77, 41), 4.f * s);
        else if (rhov && timeline)
            dl->AddRectFilled(r0, r1, IM_COL32(28, 28, 31, 255), 4.f * s);
        const ImVec2 rc((r0.x + r1.x) * 0.5f, (r0.y + r1.y) * 0.5f);
        const ImU32 rcol = autokey_on ? IM_COL32(255, 72, 77, 255)
                                      : t::U32(rhov ? t::text_primary : t::text_muted);
        dl->AddCircle(rc, 6.0f * s, rcol, 18, 1.25f * s);
        dl->AddCircleFilled(rc, (autokey_on ? 3.8f : 2.9f) * s, rcol, 14);
        if (rhov)
            k::ShowTooltip(autokey_on
                               ? "Auto-Key on: every edit in Scene and Rig adds a key at the playhead."
                               : "Auto-Key: every edit adds a key at the playhead.");
        if (rclk && timeline) {
            CameraPose p{};
            p[0] = 3;
            p[1] = autokey_on ? 0 : 1;
            if (d.send(EditorAction::SceneAnimTimeline, 0, &p)) {
                anim_.autokey_pending = autokey_on ? 0 : 1;
                anim_.autokey_until = ImGui::GetTime() + 1.0;
            }
        }

        // Key (Add/toggle key at playhead · I) cell: 28 x 28
        bool key_here = false;
        if (timeline && chosen) {
            for (const auto& pk : timeline->poses)
                if (pk.uid == chosen->uid && std::abs(double(pk.time) - now) < 0.05) {
                    key_here = true;
                    break;
                }
            if (!key_here)
                for (const auto& mk : timeline->moves)
                    if (mk.uid == chosen->uid && std::abs(double(mk.time) - now) < 0.05) {
                        key_here = true;
                        break;
                    }
        }
        const bool can_key = editable && chosen != nullptr;
        const ImVec2 k0 = screen(kRecKeyX + 35.f, kTopY + 3.f);
        const ImVec2 k1 = screen(kRecKeyX + 63.f, kTopY + 31.f);
        ImGui::SetCursorScreenPos(k0);
        const bool kclk = ImGui::InvisibleButton("+ Key Pose###anim-key-pose",
                                                 ImVec2(28.f * s, 28.f * s));
        const bool khov = ImGui::IsItemHovered();
        anim_.rects[4] = ImVec4(k0.x, k0.y, k1.x, k1.y);
        if (khov && can_key)
            dl->AddRectFilled(k0, k1, IM_COL32(28, 28, 31, 255), 4.f * s);
        const ImVec2 kc((k0.x + k1.x) * 0.5f, (k0.y + k1.y) * 0.5f);
        const float kr = (key_here ? 5.6f : 5.0f) * s;
        const ImVec2 kpts[4]{ImVec2(kc.x, kc.y - kr), ImVec2(kc.x + kr, kc.y),
                             ImVec2(kc.x, kc.y + kr), ImVec2(kc.x - kr, kc.y)};
        const ImU32 kcol = !can_key  ? t::U32(t::text_dim)
                           : key_here ? t::U32(t::key_gold)
                           : khov     ? t::U32(t::text_primary)
                                      : t::U32(t::text_muted);
        dl->AddConvexPolyFilled(kpts, 4, kcol);
        if (khov)
            k::ShowTooltip(chosen_character
                               ? "Add a Pose key here \xC2\xB7 I (Shift+click for Move key)"
                               : chosen ? "Add a Move key here \xC2\xB7 I"
                                        : "Select a character or prop in Scene first.");
        const bool key_i_press =
            can_key && !io.WantTextInput && !anim_.time_editing && !ImGui::IsAnyItemActive() &&
            !io.KeyCtrl && !io.KeyAlt && !sandbox_interaction_active() &&
            state.owner != EditorOwner::Flight &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
            (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) ||
             ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) &&
            ImGui::IsKeyPressed(ImGuiKey_I, false);
        if ((kclk || key_i_press) && can_key) {
            CameraPose p{};
            p[0] = 0;
            p[1] = std::clamp(now, 0.0, double(anim::kDurationMax));
            if (chosen_character && !io.KeyShift) {
                d.send(EditorAction::SceneAnimPoseKey, double(selected), &p);
            } else {
                p[3] = double(int(d.anim_default_move_easing == 0 ? anim::Easing::Linear
                                                                  : anim::Easing::Smooth) +
                              1);
                d.send(EditorAction::SceneAnimMoveKey, double(selected), &p);
            }
        }
    }

    // 3. 6-button Transport Segmented Capsule [|< < Play > >| Loop] (184 x 34 px at x = 176)
    {
        if (anim_.replay_sync_playing) {
            if (!state.paused)
                anim_.replay_sync_saw_running = true;
            const bool external_pause = anim_.replay_sync_saw_running && state.paused;
            const bool abort_sync =
                stage_ui_ || !anim_.replay_sync || !have_replay_info || !state.ready ||
                state.busy || state.playing || state.attach_preview || collab_tl_.mirroring ||
                editor_recording_locks_cameras(editor_recording_status().state);
            const bool hit_end =
                !loop && anim_.replay_sync_saw_running && clock.time >= play_end - 1e-3 &&
                anim_.replay_sync_prev_time < play_end - 1e-3;
            if (external_pause || abort_sync || hit_end) {
                sr::set_anim_playing(false);
                anim_.replay_sync_playing = anim_.replay_sync_saw_running = false;
                if (!external_pause && !state.paused && !stage_ui_ && state.ready && !state.busy &&
                    !state.playing)
                    d.send(EditorAction::PlayPause);
                send_playhead(clock.time, -1.0, false);
            } else if (loop && anim_.replay_sync_saw_running &&
                       clock.time < anim_.replay_sync_prev_time - 0.05) {
                sync_replay_at(eff_loop_in, false);
            }
            anim_.replay_sync_prev_time = clock.time;
        }
        const bool playing = clock.playing || anim_.replay_sync_playing;
        auto toggle_anim_play = [&] {
            if (playing) {
                sr::set_anim_playing(false);
                if (anim_.replay_sync_playing) {
                    anim_.replay_sync_playing = anim_.replay_sync_saw_running = false;
                    d.send(EditorAction::PlayPause);
                    send_playhead(clock.time, -1.0, false);
                } else {
                    send_playhead(clock.time);
                }
                return;
            }
            double start_t = now;
            if (loop && anim_.loop_range_custom) {
                if (now < eff_loop_in - 1e-3 || now >= eff_loop_out - 1e-3) {
                    start_t = eff_loop_in;
                    send_playhead(eff_loop_in, -1.0, false);
                }
            } else if (now >= play_end - 1e-3) {
                start_t = 0.0;
                send_playhead(0.0, -1.0, false);
            }
            if (!stage_ui_ && anim_.replay_sync && have_replay_info) {
                sync_replay_at(start_t, false);
                if (state.paused)
                    d.send(EditorAction::PlayPause);
                anim_.replay_sync_playing = true;
                anim_.replay_sync_saw_running = !state.paused;
                anim_.replay_sync_prev_time = start_t;
            }
            sr::set_anim_playing(true);
        };
        auto jump_stop = [&](bool forward) {
            std::vector<double> stops{0.0, double(duration)};
            if (timeline) {
                for (const auto& st : timeline->strips) {
                    stops.push_back(double(st.start));
                    stops.push_back(double(st.start + st.length));
                }
                for (const auto& k : timeline->poses)
                    stops.push_back(double(k.time));
                for (const auto& k : timeline->moves)
                    stops.push_back(double(k.time));
            }
            for (std::uint32_t i = 0; i < fx_count; ++i)
                stops.push_back(double(fx->cues[i].start));
            for (const auto& c : cameras.cuts)
                stops.push_back(double(c.start));
            if (graph)
                for (const auto& ck : graph->graph_keys())
                    stops.push_back(ck.time);
            std::sort(stops.begin(), stops.end());
            constexpr double kEps = 1e-3;
            if (forward) {
                for (double t : stops) {
                    if (t > now + kEps) {
                        if (clock.playing)
                            sr::set_anim_playing(false);
                        send_playhead(std::clamp(t, 0.0, double(duration)));
                        return;
                    }
                }
            } else {
                for (auto it = stops.rbegin(); it != stops.rend(); ++it) {
                    if (*it < now - kEps) {
                        if (clock.playing)
                            sr::set_anim_playing(false);
                        send_playhead(std::clamp(*it, 0.0, double(duration)));
                        return;
                    }
                }
            }
        };

        const ImVec2 t0 = screen(kTrSegX, kTopY);
        const ImVec2 t1 = screen(kTrSegX + kTrSegW, kTopY + kTopH);
        dl->AddRectFilled(t0, t1, t::U32(t::bg_field), 6.f * s);
        dl->AddRect(t0, t1, t::U32(t::border_chip), 6.f * s, 0, s);
        static const char* const kIds[6]{
            "##anim-prev", "##anim-back", "Play###anim-play",
            "##anim-fwd",  "##anim-next", "Loop###anim-loop"};
        static const char* const kTips[6]{
            "Previous key or clip edge \xC2\xB7 Comma",
            "Step back 0.05 s",
            "Play or pause \xC2\xB7 Space",
            "Step forward 0.05 s",
            "Next key or clip edge \xC2\xB7 Period",
            "Loop timeline range"};
        const bool tr_live = transport && editable;
        anim_.loop_shown = transport && loop;
        for (int bi = 0; bi < 6; ++bi) {
            const float bx = kTrSegX + 3.f + float(bi) * 30.f;
            const ImVec2 b0 = screen(bx, kTopY + 3.f);
            const ImVec2 b1 = screen(bx + 28.f, kTopY + 31.f);
            ImGui::SetCursorScreenPos(b0);
            const bool clicked = ImGui::InvisibleButton(kIds[bi], ImVec2(28.f * s, 28.f * s));
            const bool hov = ImGui::IsItemHovered();
            if (bi == 2)
                anim_.rects[1] = ImVec4(b0.x, b0.y, b1.x, b1.y);
            if (bi == 5)
                anim_.rects[2] = ImVec4(b0.x, b0.y, b1.x, b1.y);
            const bool is_loop = bi == 5;
            const bool loop_on = is_loop && transport && loop;
            if (loop_on && tr_live)
                dl->AddRectFilled(b0, b1, t::U32(t::button_default), 4.f * s);
            else if (hov && tr_live)
                dl->AddRectFilled(b0, b1, IM_COL32(28, 28, 31, 255), 4.f * s);
            const ImVec2 c((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f);
            const ImU32 ic = t::U32(!tr_live  ? t::text_dim
                                    : bi == 2 ? t::text_primary
                                    : loop_on ? t::text_primary
                                    : hov     ? t::text_primary
                                              : t::text_muted);
            const int glyph = (bi == 2) ? (playing ? 3 : 2)
                            : (bi < 2)  ? bi
                                        : bi + 1;
            draw_anim_tr_glyph(dl, c, s, glyph, ic);
            if (hov) {
                if (is_loop) {
                    char tip[192];
                    if (loop)
                        std::snprintf(tip, sizeof(tip),
                                      "Loop on: Play repeats %.2f s to %.2f s. Drag [ ] on the "
                                      "ruler to adjust, double-click to reset.",
                                      eff_loop_in, eff_loop_out);
                    else
                        std::snprintf(tip, sizeof(tip),
                                      "Loop off: Play stops at %.2f s. Click to loop from 0.00 s.",
                                      play_end);
                    k::ShowTooltip(tip);
                } else {
                    k::ShowTooltip(kTips[bi]);
                }
            }
            if (clicked && tr_live) {
                if (bi == 0)
                    jump_stop(false);
                else if (bi == 1)
                    send_playhead(std::max(0.0, now - 0.05));
                else if (bi == 2)
                    toggle_anim_play();
                else if (bi == 3)
                    send_playhead(std::min(double(duration), now + 0.05));
                else if (bi == 4)
                    jump_stop(true);
                else if (bi == 5) {
                    CameraPose p{};
                    p[0] = 2;
                    p[1] = loop ? 0 : 1;
                    d.send(EditorAction::SceneAnimTimeline, 0, &p);
                }
            }
        }
        // Space plays and pauses while the Anim dock is open.
        {
            const ImGuiID space_owner = ImGui::GetID("##anim-space");
            const bool space_ready =
                editable && transport && !io.WantTextInput && !anim_.time_editing &&
                !io.KeyCtrl && !io.KeyAlt && anim_.drag == DragNone && !anim_.bar_drag &&
                !anim_.vbar_drag && !anim_.pan_active && !sandbox_interaction_active() &&
                state.owner != EditorOwner::Flight &&
                !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
                !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
            if (space_ready) {
                if (ImGui::IsKeyPressed(ImGuiKey_Space, ImGuiInputFlags_None, space_owner))
                    toggle_anim_play();
                ImGui::SetKeyOwner(ImGuiKey_Space, space_owner);
            }
        }
        if (audio) {
            if (!anim_.audio_remote_seen) {
                anim_.audio_remote_seen = true;
                anim_.audio_remote_seq = audio->remote_play_seq;
            } else if (audio->remote_play_seq != anim_.audio_remote_seq) {
                anim_.audio_remote_seq = audio->remote_play_seq;
                if (editable && transport && audio->remote_play_want() != playing)
                    toggle_anim_play();
            }
        }
    }

    // 4. Two-line clickable Time + Tick readout (136 x 34 px at x = 370, matching Replay #top)
    if (show_anim_readout) {
        k::At(kTimeX, kTopY);
        if (anim_.time_editing) {
            const ImRect box = k::Place(kTimeW, kTopH);
            dl->AddRectFilled(box.Min, box.Max, t::U32(t::bg_field), 4.0f * s);
            dl->AddRect(ImVec2(box.Min.x + .5f * s, box.Min.y + .5f * s),
                        ImVec2(box.Max.x - .5f * s, box.Max.y - .5f * s),
                        t::U32(t::accent_default), 3.5f * s, 0, s);
            ImFont* f = rail_medium_ ? rail_medium_ : ImGui::GetFont();
            const float prev_scale = ImGui::GetCurrentWindow()->FontWindowScale;
            const float px_size = 12.0f * s;
            ImGui::SetWindowFontScale(f && f->FontSize > 0.0f ? (px_size / f->FontSize) : 1.0f);
            ImGui::PushFont(f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f * s, 9.0f * s));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f * s);
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_Text, t::text_primary);
            ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, t::accent_default);
            if (!anim_.time_focus) {
                ImGui::SetKeyboardFocusHere();
                anim_.time_focus = true;
            }
            ImGui::SetCursorScreenPos(box.Min);
            ImGui::SetNextItemWidth(box.GetWidth() - 4.0f * s);
            ImGui::InputText("##anim-time-input", anim_.time_draft, sizeof(anim_.time_draft),
                             ImGuiInputTextFlags_AutoSelectAll);
            const bool active_now = ImGui::IsItemActive();
            const bool done = ImGui::IsItemDeactivated() || ImGui::IsKeyPressed(ImGuiKey_Enter) ||
                              ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);
            ImGui::PopStyleColor(5);
            ImGui::PopStyleVar(2);
            ImGui::PopFont();
            ImGui::SetWindowFontScale(prev_scale);
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                anim_.time_editing = false;
            } else if (done && anim_.time_focus && !active_now) {
                anim_.time_editing = false;
                char* end = nullptr;
                const double typed = std::strtod(anim_.time_draft, &end);
                double playhead_limit = double(duration);
                const char* slash = std::strchr(anim_.time_draft, '/');
                if (slash) {
                    const double sp = std::strtod(slash + 1, nullptr);
                    if (std::isfinite(sp) && sp >= anim::kDurationMin && sp <= anim::kDurationMax) {
                        const double rounded = std::round(sp * 100.0) / 100.0;
                        playhead_limit = rounded;
                        if (std::abs(sp - duration) > 1e-4) {
                            CameraPose p{};
                            p[0] = 0;
                            p[1] = rounded;
                            d.send(EditorAction::SceneAnimTimeline, 0, &p);
                        }
                    }
                }
                if (end != anim_.time_draft && std::isfinite(typed))
                    send_playhead(typed, playhead_limit);
            }
            anim_.rects[3] = ImVec4(box.Min.x, box.Min.y, box.Max.x, box.Max.y);
        } else {
            const ImVec2 r0 = screen(kTimeX, kTopY);
            const ImVec2 r1 = screen(kTimeX + kTimeW, kTopY + kTopH);
            ImGui::SetCursorScreenPos(r0);
            if (ImGui::InvisibleButton("###anim-time", ImVec2(kTimeW * s, kTopH * s)) && editable) {
                std::snprintf(anim_.time_draft, sizeof(anim_.time_draft), "%.2f / %.2f", now,
                              double(duration));
                anim_.time_editing = true;
                anim_.time_focus = false;
            }
            const bool rhov = ImGui::IsItemHovered();
            anim_.rects[3] = ImVec4(r0.x, r0.y, r1.x, r1.y);
            char cur_txt[20], dur_txt[24], tick_txt[36];
            std::snprintf(cur_txt, sizeof(cur_txt), "%.2f", now);
            std::snprintf(dur_txt, sizeof(dur_txt), " / %.2f s", double(duration));
            const long long tk_val = std::llround(now * 64.0);
            std::snprintf(tick_txt, sizeof(tick_txt), "Tick  %lld", tk_val);
            const float cw = k::TextWidth(cur_txt, k::Role::BodyMedium);
            k::PaintText(dl, k::Role::BodyMedium, cur_txt, screen(kTimeX + 4.f, kTopY + 1.f), 15.f,
                         t::U32(editable ? t::text_primary : t::text_dim));
            k::PaintText(dl, k::Role::Body, dur_txt, screen(kTimeX + 4.f + cw, kTopY + 1.f), 15.f,
                         t::U32(t::text_dim));
            k::PaintText(dl, k::Role::Small, tick_txt, screen(kTimeX + 4.f, kTopY + 18.f), 13.f,
                         t::U32(rhov ? t::text_primary : t::text_muted));
            if (!stage_ui_ && anim_.replay_sync) {
                const float tw = k::TextWidth(tick_txt, k::Role::Small);
                dl->AddCircleFilled(screen(kTimeX + 12.f + tw, kTopY + 24.5f), 2.5f * s,
                                    t::U32(t::key_gold), 10);
            }
            if (editable && rhov) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
                k::ShowTooltip("Click to type a time; \"t / d\" also sets the duration.");
            }
        }
    }

    // 5. Right-side Kara Clip Tools seg (Select V | Split B | Slip Y | Stretch X | Hand H)
    if (show_anim_tools) {
        const ImVec2 tr0 = screen(kClipToolsX, kTopY);
        const ImVec2 tr1 = screen(kClipToolsX + kClipToolsW, kTopY + kTopH);
        dl->AddRectFilled(tr0, tr1, t::U32(t::bg_field), 6.0f * s);
        dl->AddRect(tr0, tr1, t::U32(t::border_chip), 6.0f * s, 0, s);
        static constexpr const char* kToolTips[5]{
            "Select: move, trim, blend \xC2\xB7 V", "Split a clip \xC2\xB7 B",
            "Slip: shift animation inside a clip \xC2\xB7 Y",
            "Stretch: drag a clip to change its speed \xC2\xB7 X", "Hand: drag the time \xC2\xB7 H"};
        static constexpr ImGuiKey kToolKeys[5]{ImGuiKey_V, ImGuiKey_B, ImGuiKey_Y,
                                               ImGuiKey_X, ImGuiKey_H};
        const bool tool_keys_ok =
            editable && transport && !io.WantTextInput && !anim_.time_editing &&
            !ImGui::IsAnyItemActive() && !io.KeyCtrl && !io.KeyAlt && !io.KeyShift &&
            !sandbox_interaction_active() && state.owner != EditorOwner::Flight &&
            !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
            (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                                    ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
             ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows));
        for (int ti = 0; ti < 5; ++ti)
            if (tool_keys_ok && ImGui::IsKeyPressed(kToolKeys[ti], false))
                d.anim_clip_tool = ti;
        const float target_gx = float(std::clamp(d.anim_clip_tool, 0, 4)) * 30.f;
        if (!anim_.tool_glide_init || reduced_motion_) {
            anim_.tool_glide_x = target_gx;
            anim_.tool_glide_init = true;
        } else {
            const float alpha = 1.f - std::exp(-22.f * std::clamp(io.DeltaTime, 0.f, 0.05f));
            anim_.tool_glide_x += (target_gx - anim_.tool_glide_x) * alpha;
            if (std::abs(target_gx - anim_.tool_glide_x) < 0.05f)
                anim_.tool_glide_x = target_gx;
        }
        // Gliding neutral #29292D active thumb
        dl->AddRectFilled(screen(kClipToolsX + 3.f + anim_.tool_glide_x, kTopY + 3.f),
                          screen(kClipToolsX + 31.f + anim_.tool_glide_x, kTopY + 31.f),
                          t::U32(t::button_default), 4.f * s);
        for (int ti = 0; ti < 5; ++ti) {
            const float cx0 = kClipToolsX + 3.f + float(ti) * 30.f;
            const ImVec2 b0 = screen(cx0, kTopY + 3.f);
            const ImVec2 b1 = screen(cx0 + 28.f, kTopY + 31.f);
            ImGui::SetCursorScreenPos(b0);
            char tid[28];
            std::snprintf(tid, sizeof(tid), "##anim-clip-tool-%d", ti);
            if (ImGui::InvisibleButton(tid, ImVec2(28.f * s, 28.f * s)))
                d.anim_clip_tool = ti;
            const bool hov = ImGui::IsItemHovered();
            const bool on = d.anim_clip_tool == ti;
            if (!on && hov)
                dl->AddRectFilled(b0, b1, IM_COL32(28, 28, 31, 255), 4.f * s);
            const ImU32 ic = t::U32(on || hov ? t::text_primary : t::text_muted);
            const ImVec2 c((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f);
            // Kara TOOLS icons (tsel, tcut, tslip, trate, hand3): 16 px, stroke 1,
            // round caps and joins; arcs written as quarter Beziers.
            static constexpr const char* kToolIcons[5]{
                "M5.5 2.5 L5.5 12.5 L8.5 9.5 L12.5 9.5 Z",
                "M2.5 5.5 L6 5.5 L6 10.5 L2.5 10.5 Z M10 5.5 L13.5 5.5 L13.5 10.5 L10 10.5 Z "
                "M8 2.5 L8 13.5",
                "M2.5 3.5 L13.5 3.5 L13.5 12.5 L2.5 12.5 Z M5 8 L11 8 M7 6 L5 8 L7 10 "
                "M9 6 L11 8 L9 10",
                "M2.5 10.5 C2.5 7.462 4.962 5 8 5 C11.038 5 13.5 7.462 13.5 10.5 "
                "M8 10.5 L10.75 6.75 M4.25 6.75 L5 7.4 M8 5 L8 6 M11.75 6.75 L11 7.4",
                // hand3: M5.5 8.5V4.5A1 1 0 0 1 7.5 4.5V6.5 M7.5 4.5V3.5A1 1 0 0 1 9.5 3.5V6.5
                // M9.5 4.5A1 1 0 0 1 11.5 4.5V6.5 M11.5 6.5A1 1 0 0 1 13.5 6.5V9.5 C13.5 12 12
                // 13.5 9.5 13.5C7.3 13.5 6.2 12.8 5 11.2L2.8 8.4A1 1 0 0 1 4.3 7.1L5.5 8.5:
                // four strokes, so no finger retraces another (no miter spikes).
                "M5.5 8.5 L5.5 4.5 C5.5 3.948 5.948 3.5 6.5 3.5 C7.052 3.5 7.5 3.948 7.5 4.5 "
                "L7.5 6.5 "
                "M7.5 4.5 L7.5 3.5 C7.5 2.948 7.948 2.5 8.5 2.5 C9.052 2.5 9.5 2.948 9.5 3.5 "
                "L9.5 6.5 "
                "M9.5 4.5 C9.5 3.948 9.948 3.5 10.5 3.5 C11.052 3.5 11.5 3.948 11.5 4.5 "
                "L11.5 6.5 "
                "M11.5 6.5 C11.5 5.948 11.948 5.5 12.5 5.5 C13.052 5.5 13.5 5.948 13.5 6.5 "
                "L13.5 9.5 C13.5 12 12 13.5 9.5 13.5 C7.3 13.5 6.2 12.8 5 11.2 L2.8 8.4 "
                "C2.44 7.986 2.485 7.361 2.899 7.001 C3.313 6.642 3.94 6.686 4.3 7.1 L5.5 8.5"};
            rail_icons::StrokeSvg(dl, kToolIcons[ti], ImVec2(c.x - 8.0f * s, c.y - 8.0f * s), s,
                                  std::max(1.0f, s), ic, true);
            if (hov)
                k::ShowTooltip(kToolTips[ti]);
        }
    }

    // Delete / Backspace keyboard handler (keeps full Delete behavior without cluttering #top).
    {
        const bool sel_camera_valid =
            anim_.sel_kind == 4 && camera_editable && anim_.sel_index >= 0 &&
            std::size_t(anim_.sel_index) < camera_count &&
            std::abs(graph->graph_keys()[std::size_t(anim_.sel_index)].time -
                     anim_.sel_camera_time) <= 1e-6;
        const bool sel_fx_valid =
            anim_.sel_kind == 5 && fx && anim_.sel_index >= 0 &&
            std::uint32_t(anim_.sel_index) < fx_count &&
            fx->cues[std::size_t(anim_.sel_index)].id == anim_.sel_fx_id;
        const bool sel_cut_valid = anim_.sel_kind == 8 && anim_.sel_index >= 0 &&
                                   std::size_t(anim_.sel_index) < cut_count;
        const bool has_multi_delete = !anim_.multi_sel.empty();
        const bool can_delete =
            editable && (has_multi_delete ||
                         (anim_.sel_kind != 0 && anim_.sel_index >= 0 &&
                          (anim_.sel_kind != 4 || sel_camera_valid) &&
                          (anim_.sel_kind != 5 || sel_fx_valid) &&
                          (anim_.sel_kind != 8 || sel_cut_valid)));
        bool key_delete = false;
        const ImGuiID delete_owner = ImGui::GetID("##anim-delete-key");
        const bool typing = io.WantTextInput || anim_.time_editing || ImGui::IsAnyItemActive();
        const bool key_ready = can_delete && !typing && !sandbox_interaction_active() &&
                               !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
                               !io.KeyCtrl && !io.KeyAlt && !io.KeyShift;
        if (key_ready) {
            const bool del =
                ImGui::IsKeyPressed(ImGuiKey_Delete, ImGuiInputFlags_None, delete_owner);
            const bool back =
                ImGui::IsKeyPressed(ImGuiKey_Backspace, ImGuiInputFlags_None, delete_owner);
            key_delete = del || back;
            if (del)
                ImGui::SetKeyOwner(ImGuiKey_Delete, delete_owner, ImGuiInputFlags_LockUntilRelease);
            if (back)
                ImGui::SetKeyOwner(ImGuiKey_Backspace, delete_owner,
                                   ImGuiInputFlags_LockUntilRelease);
        }
        if (!typing && (can_delete || ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))) {
            ImGui::SetKeyOwner(ImGuiKey_Delete, delete_owner);
            ImGui::SetKeyOwner(ImGuiKey_Backspace, delete_owner);
        }
        if (key_delete) {
            bool any_sent = false;
            if (anim_.sel_kind == 4) {
                any_sent = camera_request(EditorAction::DeleteCamera, anim_.sel_index);
            } else if (anim_.sel_kind == 8) {
                CameraPose p{};
                p[0] = camera_cuts::kCutDelete;
                any_sent = d.send(EditorAction::SceneAnimCut, double(anim_.sel_index), &p);
            } else {
                std::vector<int> del_clips, del_poses, del_moves, del_fx;
                for (const auto& it : anim_.multi_sel) {
                    if (it.kind == 1)
                        del_clips.push_back(it.index);
                    else if (it.kind == 2)
                        del_poses.push_back(it.index);
                    else if (it.kind == 3)
                        del_moves.push_back(it.index);
                    else if (it.kind == 5)
                        del_fx.push_back(it.index);
                }
                auto send_desc = [&](std::vector<int>& indices, EditorAction action, double op) {
                    std::sort(indices.begin(), indices.end(), std::greater<int>());
                    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
                    for (int idx : indices) {
                        CameraPose p{};
                        p[0] = op;
                        any_sent |= d.send(action, double(idx), &p);
                    }
                };
                send_desc(del_clips, EditorAction::SceneAnimClip, 2.0);
                send_desc(del_poses, EditorAction::SceneAnimPoseKey, 3.0);
                send_desc(del_moves, EditorAction::SceneAnimMoveKey, 3.0);
                send_desc(del_fx, EditorAction::SceneAnimFxEdit, double(stage_fx::kEditDelete));
            }
            if (any_sent) {
                clear_sel();
                ImGui::ClearActiveID();
            }
        }
    }

    // After Effects / NLE keyboard shortcuts (Ctrl+C/V/D/A, F9, ,/., [/], M, Shift+M/C, Home/End)
    {
        const bool dock_hot =
            ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                                   ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
            ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) ||
            (anim_.sel_kind != 0 && anim_.sel_index >= 0);
        const bool keys_ready =
            dock_hot && editable && transport && !io.WantTextInput && !anim_.time_editing &&
            !ImGui::IsAnyItemActive() && anim_.drag == DragNone && !anim_.bar_drag &&
            !anim_.vbar_drag && !anim_.pan_active && !sandbox_interaction_active() &&
            !sandbox_gizmo_modal() && state.owner != EditorOwner::Flight &&
            !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
        anim_.shortcuts_live = keys_ready;
        if (keys_ready) {
            const ImGuiID keys_owner = ImGui::GetID("##anim-ae-keys");
            auto pressed_mod = [&](ImGuiKey key, bool ctrl, bool alt, bool shift) {
                if (io.KeyCtrl != ctrl || io.KeyAlt != alt || io.KeyShift != shift)
                    return false;
                if (!ImGui::IsKeyPressed(key, ImGuiInputFlags_None, keys_owner))
                    return false;
                ImGui::SetKeyOwner(key, keys_owner, ImGuiInputFlags_LockUntilRelease);
                return true;
            };
            auto pressed = [&](ImGuiKey key, bool ctrl, bool alt) {
                return pressed_mod(key, ctrl, alt, false);
            };
            auto selection = [&] {
                std::vector<AnimDock::AnimSelItem> items;
                if (anim_.sel_kind == 8) {
                    if (anim_.sel_index >= 0 && std::size_t(anim_.sel_index) < cut_count)
                        items.push_back({8, anim_.sel_index, 0, 0.f, 0.f});
                    return items;
                }
                for (const auto& it : anim_.multi_sel)
                    if (item_valid(it.kind, it.index, it.fx_id))
                        items.push_back(it);
                if (items.empty() && anim_.sel_kind != 0 && anim_.sel_kind != 4 &&
                    item_valid(anim_.sel_kind, anim_.sel_index, anim_.sel_fx_id))
                    items.push_back({anim_.sel_kind, anim_.sel_index, anim_.sel_fx_id, 0.f, 0.f});
                return items;
            };
            auto stage = [&](const std::vector<AnimDock::AnimSelItem>& items) {
                if (items.empty())
                    return false;
                CameraPose begin{};
                if (!d.send(EditorAction::SceneAnimClipboard, double(kAnimClipBegin), &begin))
                    return false;
                for (int kind : {1, 2, 3, 5, 8}) {
                    std::vector<int> indices;
                    for (const auto& it : items)
                        if (it.kind == kind && it.index >= 0)
                            indices.push_back(it.index);
                    std::sort(indices.begin(), indices.end());
                    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
                    std::size_t at = 0;
                    while (at < indices.size()) {
                        const std::uint32_t base =
                            std::uint32_t(indices[at]) / kAnimClipChunk * kAnimClipChunk;
                        std::uint64_t masks[5]{};
                        while (at < indices.size() &&
                               std::uint32_t(indices[at]) < base + kAnimClipChunk) {
                            const std::uint32_t local = std::uint32_t(indices[at]) - base;
                            masks[local / kAnimClipMaskBits] |=
                                std::uint64_t(1) << (local % kAnimClipMaskBits);
                            ++at;
                        }
                        CameraPose p{};
                        p[0] = double(kind);
                        p[1] = double(base);
                        for (int j = 0; j < 5; ++j)
                            p[2 + j] = double(masks[j]);
                        if (!d.send(EditorAction::SceneAnimClipboard, double(kAnimClipStage), &p))
                            return false;
                    }
                }
                return true;
            };
            const double playhead = std::clamp(now, 0.0, double(anim::kDurationMax));
            auto jump = [&](double time) {
                if (clock.playing)
                    sr::set_anim_playing(false);
                send_playhead(time);
            };
            auto align = [&](bool end_edge, bool trim) {
                const int kind = anim_.sel_kind, index = anim_.sel_index;
                double start = 0, length = 0, min_length = anim::kStripMinLength;
                if (kind == 1 && timeline && index >= 0 &&
                    std::size_t(index) < timeline->strips.size()) {
                    start = timeline->strips[std::size_t(index)].start;
                    length = timeline->strips[std::size_t(index)].length;
                } else if (kind == 5 && item_valid(5, index, anim_.sel_fx_id)) {
                    start = fx->cues[std::size_t(index)].start;
                    length = fx->cues[std::size_t(index)].duration;
                    min_length = stage_fx::kDurationMin;
                } else if (kind == 8 && index >= 0 && std::size_t(index) < cut_count) {
                    start = cameras.cuts[std::size_t(index)].start;
                    length = cameras.cuts[std::size_t(index)].duration;
                    min_length = camera_cuts::kCutMin;
                } else {
                    return;
                }
                const double end = start + length;
                double new_start = start, new_length = length, trim_shift = 0;
                if (!trim) {
                    new_start = end_edge ? playhead - length : playhead;
                    if (new_start < 0)
                        return;
                    if (kind == 1)
                        new_start = std::min(new_start, double(anim::kDurationMax) - length);
                    if (new_start < 0)
                        return;
                } else if (!end_edge) {
                    if (kind == 1) {
                        const anim::Strip& st = timeline->strips[std::size_t(index)];
                        const double spd = std::max(1e-6, double(st.speed));
                        const double lo = std::max(0.0, start - double(st.trim_in) / spd);
                        const double hi = std::min(
                            end - min_length,
                            start + (double(anim::kTrimMax) - double(st.trim_in)) / spd);
                        if (lo > hi)
                            return;
                        new_start = std::clamp(playhead, lo, hi);
                        new_length = end - new_start;
                        trim_shift = new_start - start;
                    } else {
                        if (playhead > end - min_length)
                            return;
                        new_start = playhead;
                        new_length = end - playhead;
                    }
                } else {
                    if (playhead < start + min_length)
                        return;
                    new_length = playhead - start;
                    if (kind == 1)
                        new_length = std::min(new_length, double(anim::kDurationMax) - start);
                    if (new_length < min_length)
                        return;
                }
                new_start = std::round(new_start * 10000.0) / 10000.0;
                new_length = std::round(new_length * 10000.0) / 10000.0;
                if (new_start == start && new_length == length)
                    return;
                CameraPose p{};
                if (kind == 1) {
                    const anim::Strip& st = timeline->strips[std::size_t(index)];
                    p[0] = 1;
                    p[1] = new_start;
                    p[2] = new_length;
                    p[3] = std::clamp(double(st.trim_in) + trim_shift * double(st.speed), 0.0,
                                      double(anim::kTrimMax));
                    p[4] = st.speed;
                    p[5] = anim::pack_strip_flags(st.loop, st.in_place, st.mask, st.additive,
                                                  st.weight);
                    d.send(EditorAction::SceneAnimClip, double(index), &p);
                } else if (kind == 5) {
                    p[0] = stage_fx::kEditMove;
                    p[1] = std::min(new_start, double(stage_fx::kStartMax));
                    p[2] = new_length;
                    d.send(EditorAction::SceneAnimFxEdit, double(index), &p);
                } else {
                    p[0] = camera_cuts::kCutEdit;
                    p[1] = new_start;
                    p[2] = new_length;
                    d.send(EditorAction::SceneAnimCut, double(index), &p);
                }
            };
            if (pressed(ImGuiKey_A, true, false)) {
                clear_sel();
                if (timeline) {
                    for (std::size_t i = 0; i < timeline->strips.size(); ++i)
                        anim_.multi_sel.push_back({1, int(i), 0, 0.f, 0.f});
                    for (std::size_t i = 0; i < timeline->poses.size(); ++i)
                        anim_.multi_sel.push_back({2, int(i), 0, 0.f, 0.f});
                    for (std::size_t i = 0; i < timeline->moves.size(); ++i)
                        anim_.multi_sel.push_back({3, int(i), 0, 0.f, 0.f});
                }
                for (std::uint32_t i = 0; i < fx_count; ++i)
                    anim_.multi_sel.push_back({5, int(i), fx->cues[i].id, 0.f, 0.f});
                sync_primary_from_multi();
            } else if (pressed(ImGuiKey_C, true, false)) {
                const auto items = selection();
                CameraPose none{};
                if (stage(items))
                    d.send(EditorAction::SceneAnimClipboard, double(kAnimClipCopy), &none);
            } else if (pressed(ImGuiKey_V, true, false)) {
                CameraPose p{};
                p[0] = playhead;
                d.send(EditorAction::SceneAnimClipboard, double(kAnimClipPaste), &p);
            } else if (pressed_mod(ImGuiKey_V, true, false, true) && chosen && chosen->uid != 0) {
                CameraPose p{};
                p[0] = playhead;
                p[1] = double(chosen->uid);
                d.send(EditorAction::SceneAnimClipboard, double(kAnimClipPasteToTarget), &p);
            } else if (pressed(ImGuiKey_D, true, false)) {
                const auto items = selection();
                CameraPose p{};
                p[0] = playhead;
                p[1] = std::clamp(double(d.sandbox.chain_blend), 0.0, double(anim::kChainBlendMax));
                if (stage(items))
                    d.send(EditorAction::SceneAnimClipboard, double(kAnimClipDuplicate), &p);
            } else if (pressed_mod(ImGuiKey_F9, false, false, false) ||
                       pressed_mod(ImGuiKey_F9, false, false, true) ||
                       pressed_mod(ImGuiKey_F9, true, false, true)) {
                const anim::Easing want =
                    io.KeyCtrl ? anim::Easing::Step
                               : (io.KeyShift ? anim::Easing::Linear : anim::Easing::Smooth);
                std::vector<AnimDock::AnimSelItem> keys_only;
                for (const auto& it : selection())
                    if (it.kind == 2 || it.kind == 3)
                        keys_only.push_back(it);
                if (stage(keys_only)) {
                    CameraPose p{};
                    p[0] = double(want);
                    d.send(EditorAction::SceneAnimClipboard, double(kAnimClipBatchEasing), &p);
                }
            } else if (const bool step_prev = pressed(ImGuiKey_Comma, false, false);
                       step_prev || pressed(ImGuiKey_Period, false, false)) {
                const bool forward = !step_prev;
                std::vector<double> stops{0.0, double(duration)};
                if (timeline) {
                    for (const auto& st : timeline->strips) {
                        stops.push_back(double(st.start));
                        stops.push_back(double(st.start + st.length));
                    }
                    for (const auto& k : timeline->poses)
                        stops.push_back(double(k.time));
                    for (const auto& k : timeline->moves)
                        stops.push_back(double(k.time));
                }
                for (std::uint32_t i = 0; i < fx_count; ++i)
                    stops.push_back(double(fx->cues[i].start));
                for (const auto& c : cameras.cuts)
                    stops.push_back(double(c.start));
                if (graph)
                    for (const auto& ck : graph->graph_keys())
                        stops.push_back(ck.time);
                std::sort(stops.begin(), stops.end());
                constexpr double kStepEps = 1e-3;
                if (forward) {
                    for (double t : stops) {
                        if (t > playhead + kStepEps) {
                            jump(std::clamp(t, 0.0, double(duration)));
                            break;
                        }
                    }
                } else {
                    for (auto it = stops.rbegin(); it != stops.rend(); ++it) {
                        if (*it < playhead - kStepEps) {
                            jump(std::clamp(*it, 0.0, double(duration)));
                            break;
                        }
                    }
                }
            } else if (pressed(ImGuiKey_LeftBracket, false, false)) {
                align(false, false);
            } else if (pressed(ImGuiKey_RightBracket, false, false)) {
                align(true, false);
            } else if (pressed(ImGuiKey_LeftBracket, false, true)) {
                align(false, true);
            } else if (pressed(ImGuiKey_RightBracket, false, true)) {
                align(true, true);
            } else if (pressed(ImGuiKey_M, false, false)) {
                CameraPose p{};
                p[0] = double(kAnimAudioAddMarker);
                p[1] = std::round(std::clamp(now, 0.0, kAnimAudioTimeLimit) * 10000.0) / 10000.0;
                d.send(EditorAction::SceneAnimAudio, 0.0, &p);
            } else if (pressed_mod(ImGuiKey_M, false, false, true)) {
                anim_.wave_open = !anim_.wave_open;
            } else if (pressed_mod(ImGuiKey_C, false, false, true)) {
                anim_.cuts_expanded = !anim_.cuts_expanded;
            } else if (pressed(ImGuiKey_Home, false, false)) {
                jump(0.0);
            } else if (pressed(ImGuiKey_End, false, false)) {
                jump(double(duration));
            }
        }
    }

    // 6. Blend label + 52 x 34 scrubbable input box (x = 788..882)
    if (show_anim_blend) {
        k::PaintText(dl, k::Role::Body, "Blend", screen(kBlendX, kTopY + 9.f), 16,
                     t::U32(t::text_muted));
        k::At(kBlendX + kBlendFieldDX, kTopY);
        double blend = d.sandbox.chain_blend;
        // Kara #bl: a 52 x 34 box, 500 12 white value centred.
        const auto e = f::DragField("##anim-blend", &blend, 0.01, anim::kChainBlendDefault,
                                    kBlendFieldW, false, 0.05, true, nullptr, kTopH);
        if (e.changed || e.released || float(blend) != d.sandbox.chain_blend)
            d.sandbox.chain_blend = float(
                std::clamp(std::round(blend * 100.0) / 100.0, 0.0, double(anim::kChainBlendMax)));
        k::ItemTooltip("How long a new clip blends into the one before it (0 to 1 s). "
                       "Drag to change, double-click to type.");
        anim_.rects[11] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                 ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
    }

    // 7. Kara 4-button Overlays segmented capsule (Trails | Ghosts | Bones | Guides, 124 x 34 px)
    if (show_anim_overlays) {
        const ImVec2 o0 = screen(kOverSegX, kTopY);
        const ImVec2 o1 = screen(kOverSegX + kOverSegW, kTopY + kTopH);
        dl->AddRectFilled(o0, o1, t::U32(t::bg_field), 6.f * s);
        dl->AddRect(o0, o1, t::U32(t::border_chip), 6.f * s, 0, s);
        const bool lock_now = editor_anim_camera_lock();
        const bool bones_on = sandbox_rig_show_bone();
        const bool guides_on = lock_now ? anim_.camera_preview_guides : anim_.free_guides;
        anim_.guides_shown = guides_on;
        const bool states[4]{anim_.motion_trails, anim_.onion_ghosts, bones_on, guides_on};
        const char* const ids[4]{"##anim-ov-trails", "##anim-ov-ghosts", "##anim-ov-bones",
                                 "##anim-ov-guides"};
        const char* const tips[4]{
            anim_.motion_trails ? kTrailsOnTip : kTrailsOffTip,
            anim_.onion_ghosts ? kGhostsOnTip : kGhostsOffTip,
            bones_on ? kBonesOnTip : kBonesOffTip,
            lock_now ? (guides_on ? kGuidesOnTip : kGuidesOffTip)
                     : (guides_on ? kFreeGuidesOnTip : kFreeGuidesOffTip)};
        const int ridx[4]{28, 29, 31, 21};
        for (int oi = 0; oi < 4; ++oi) {
            const float bx = kOverSegX + 3.f + float(oi) * 30.f;
            const ImVec2 b0 = screen(bx, kTopY + 3.f);
            const ImVec2 b1 = screen(bx + 28.f, kTopY + 31.f);
            ImGui::SetCursorScreenPos(b0);
            const bool clk = ImGui::InvisibleButton(ids[oi], ImVec2(28.f * s, 28.f * s));
            const bool hov = ImGui::IsItemHovered();
            anim_.rects[ridx[oi]] = ImVec4(b0.x, b0.y, b1.x, b1.y);
            if (states[oi])
                dl->AddRectFilled(b0, b1, t::U32(t::button_default), 4.f * s);
            else if (hov)
                dl->AddRectFilled(b0, b1, IM_COL32(28, 28, 31, 255), 4.f * s);
            const ImU32 ic = t::U32(states[oi] || hov ? t::text_primary : t::text_muted);
            draw_anim_overlay_glyph(dl, ImVec2((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f), s, oi,
                                    ic);
            if (hov)
                k::ShowTooltip(tips[oi]);
            if (clk) {
                if (oi == 0)
                    anim_.motion_trails = !anim_.motion_trails;
                else if (oi == 1)
                    anim_.onion_ghosts = !anim_.onion_ghosts;
                else if (oi == 2)
                    set_sandbox_rig_show_bone(!bones_on);
                else {
                    if (lock_now)
                        anim_.camera_preview_guides = !anim_.camera_preview_guides;
                    else
                        anim_.free_guides = !anim_.free_guides;
                }
            }
        }
    }

    // Audio menu button removed from #top (Kara #7); kept accessible from Add v and Music RMB.
    anim_.audio_button_rect = ImVec4();

    // 8. (i) Shortcuts & anatomy outline button (28 x 28 at x = 1072, matching Replay #info)
    {
        const ImVec2 b0 = screen(kInfoX, kTopY + 3.f);
        const ImVec2 b1 = screen(kInfoX + 28.f, kTopY + 31.f);
        ImGui::SetCursorScreenPos(b0);
        if (ImGui::InvisibleButton("##anim-info", ImVec2(28.f * s, 28.f * s))) {
            d.shortcuts_open = !d.shortcuts_open;
            if (d.shortcuts_open)
                d.customise_open = false;
        }
        const bool ihov = ImGui::IsItemHovered();
        const bool iact = d.shortcuts_open;
        anim_.rects[8] = ImVec4(b0.x, b0.y, b1.x, b1.y);
        const ImVec2 ic((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f);
        const ImU32 icol = t::U32(iact || ihov ? t::text_primary : t::text_dim);
        dl->AddCircle(ic, 6.2f * s, icol, 20, 1.25f * s);
        dl->AddCircleFilled(ImVec2(ic.x, ic.y - 2.3f * s), 0.9f * s, icol, 10);
        dl->AddLine(ImVec2(ic.x, ic.y - 0.2f * s), ImVec2(ic.x, ic.y + 3.2f * s), icol, 1.35f * s);
        if (ihov && !d.shortcuts_open)
            k::ShowHelpCard("Anim timeline", kAnimHelp, int(std::size(kAnimHelp)), ImRect(b0, b1));
    }

    // ----- Lanes ---------------------------------------------------------------
    auto extra_fx_count = [&](std::uint32_t uid) -> int {
        for (const auto& kv : anim_.extra_fx_tracks)
            if (kv.first == uid)
                return kv.second;
        return 0;
    };
    auto request_fx_tracks = [&](std::uint32_t uid, int want) {
        want = std::clamp(want, 0, int(stage_fx::kTrackMax) + 1);
        for (auto& kv : anim_.extra_fx_tracks)
            if (kv.first == uid) {
                kv.second = std::max(kv.second, want);
                return;
            }
        anim_.extra_fx_tracks.push_back({uid, want});
    };
    auto fx_track_count = [&](std::uint32_t uid, int min_tracks) -> int {
        int count = std::max(min_tracks, extra_fx_count(uid));
        for (std::uint32_t i = 0; i < fx_count; ++i)
            if (fx_lane_uid(fx->cues[i]) == uid)
                count = std::max(count, int(fx->cues[i].track) + 1);
        return std::min(count, int(stage_fx::kTrackMax) + 1);
    };
    auto fx_track_label = [&](int track, bool world) -> std::string {
        if (world) {
            if (track == 0)
                return "Stage FX";
            char buf[24];
            std::snprintf(buf, sizeof(buf), "Stage FX %d", track + 1);
            return buf;
        }
        if (track == 0)
            return "FX";
        char buf[16];
        std::snprintf(buf, sizeof(buf), "FX %d", track + 1);
        return buf;
    };
    // Kara [data-t=a]: every Anim row (camera, clips, Keys, Stage FX) is one
    // --row = max(34, lane * 1.125) high (36 at the default 32 px lane).
    const float bar_lane_h = std::clamp(d.bar_lane_h, 24.f, 64.f);
    const float dyn_row_h = std::round(std::max(34.f, bar_lane_h * 1.125f));
    const float dyn_cam_h = dyn_row_h;
    const float dyn_key_h = dyn_row_h;
    const float dyn_fx_h = dyn_row_h;
    const float dyn_gap = 0.0f;
    std::vector<Lane> lanes;
    float y = kLanesY;
    lanes.push_back({LaneCamera, 0, y, dyn_cam_h, "Camera", true, 0});
    // More than Cam A (or a cut strip): the Cuts lane right under the Camera
    // lane. A single-camera shot keeps the dock exactly as before.
    const bool cuts_lane = cameras.multicam();
    anim_.cuts_lane_shown = cuts_lane;
    // Expanded cuts grow the Cuts lane in place (18 -> 42 px); collapsed it is
    // the thin strip exactly as before.
    const float cuts_lane_h = anim_.cuts_expanded ? std::max(kCutsLaneExpanded, dyn_cam_h) : dyn_cam_h;
    if (cuts_lane) {
        y += dyn_cam_h + dyn_gap;
        lanes.push_back({LaneCuts, 0, y, cuts_lane_h, "Cuts", true, 0});
    }
    y += (cuts_lane ? cuts_lane_h : dyn_cam_h) + dyn_gap;
    for (unsigned i = 0; i < scene_count; ++i) {
        const auto& item = scene->items[i];
        if (!item.uid || !item.rig())
            continue;
        if (anim_focus_selected_ && chosen && item.uid != chosen->uid)
            continue;
        const bool collapsed = anim_.collapsed_uids.count(item.uid) != 0;
        const char* name = item.name[0] ? item.name : "Character";
        lanes.push_back({LaneClip, item.uid, y, dyn_row_h, name, true, 0});
        y += dyn_row_h + dyn_gap;
        if (!collapsed) {
            lanes.push_back({LanePose, item.uid, y, dyn_key_h, "Keys", false, 0});
            y += dyn_key_h + dyn_gap;
            if (timeline && timeline->has_moves(item.uid)) {
                lanes.push_back({LaneMove, item.uid, y, dyn_key_h, "Move", false, 0});
                y += dyn_key_h + dyn_gap;
            }
            const int nfx = fx_track_count(item.uid, 0);
            for (int tr = 0; tr < nfx; ++tr) {
                lanes.push_back(
                    {LaneFx, item.uid, y, dyn_fx_h, fx_track_label(tr, false), false, tr});
                y += dyn_fx_h + dyn_gap;
            }
        }
    }
    for (unsigned i = 0; i < scene_count; ++i) {
        const auto& item = scene->items[i];
        const bool moves = timeline && timeline->has_moves(item.uid);
        const int nfx = item.uid && !item.rig() ? fx_track_count(item.uid, 0) : 0;
        if (!item.uid || item.rig() || (!moves && !nfx))
            continue;
        if (anim_focus_selected_ && chosen && item.uid != chosen->uid)
            continue;
        const bool collapsed = anim_.collapsed_uids.count(item.uid) != 0;
        const char* name = item.name[0] ? item.name : (item.is_light ? "Light" : "Prop");
        if (moves) {
            lanes.push_back({LaneMove, item.uid, y, dyn_row_h, name, true, 0});
            y += dyn_row_h + dyn_gap;
        }
        for (int tr = 0; tr < nfx; ++tr) {
            const bool first_row = tr == 0 && !moves;
            if (!first_row && collapsed)
                continue;
            lanes.push_back({LaneFx, item.uid, y, dyn_fx_h,
                             first_row ? std::string(name) : fx_track_label(tr, false), first_row,
                             tr});
            y += dyn_fx_h + dyn_gap;
        }
    }
    // Kara #tracks: the audio rows (Music, Voice, SFX, then 0.9.1's Face bar)
    // follow the actors and come before Stage FX. They are not lanes (no lane
    // index, lock or selection changes): the audio block below paints them
    // at audio_y, scrolling with the lanes.
    const float audio_y = y;
    y += drawer_h;
    // The Stage FX lane(s), always last: world effects.
    const int world_fx = fx_track_count(0, 1);
    for (int tr = 0; tr < world_fx; ++tr) {
        lanes.push_back(
            {LaneFx, 0, y, dyn_fx_h, fx_track_label(tr, true), tr == 0, tr});
        y += dyn_fx_h + dyn_gap;
    }
    anim_.fx_lanes_drawn = 0;
    for (const Lane& lane : lanes)
        anim_.fx_lanes_drawn += lane.kind == LaneFx ? 1 : 0;
    // The zoom / scroll bar sits under the lanes with Kara's 20 px margin, above the dock's bottom edge.
    const bool show_preview = rail_part_visible(d.bar_hidden_mask, kPartPreview);
    const float bar_bottom = height - kBarMargin;
    const float bar_top = show_preview ? (bar_bottom - kBarH) : bar_bottom;
    const float lanes_bottom = show_preview ? (bar_top - kBarGap) : bar_bottom;
    const float content = y - kLanesY;
    anim_.auto_content_h = std::clamp(
        kLanesY + content + (show_preview ? (kBarGap + kBarH) : 0.0f) + kBarMargin, 220.0f,
        520.0f);
    const float visible = lanes_bottom - kLanesY;
    const float scroll_max = std::max(0.0f, content - visible);
    anim_.scroll = std::clamp(anim_.scroll, 0.0f, scroll_max);
    // Kara: cameras are never hidden. Opening the audio rows never scrolls
    // the lanes, so Camera / Cuts stay the first visible row; the user
    // scrolls down to reach audio rows that sit below the fold.
    // Reserve right-edge #side lane-height slider (kPartSide) + optional overflow scrollbar.
    const bool show_side = rail_part_visible(d.bar_hidden_mask, kPartSide);
    const float side_edge = show_side ? (kTrackEnd - kSideReserve) : kTrackEnd;
    const bool vbar_shown = scroll_max > 0.0f;
    const float track_end = vbar_shown ? side_edge - kVBarGutter : side_edge;
    if (!vbar_shown)
        anim_.vbar_drag = false;

    // ----- View: zoomable seconds inside [0, duration] with Kara 14 px side pad --
    if (!anim_.fitted || anim_.fitted_duration != duration) {
        anim_.view_start = 0.0;
        anim_.view_end = duration;
        anim_.fitted = true;
        anim_.fitted_duration = duration;
        anim_.bar_drag = 0;
        anim_.pan_button = -1;
        anim_.pan_active = false;
    }
    const float track_w = track_end - kTrackX;
    const float inner_w = std::max(40.0f, track_w - 2.0f * kSidePad);
    const float eff_duration = d.anim_len_dragging ? d.anim_len_live : duration;
    const double full = std::max(1e-3, double(duration));
    const double min_span = std::min(kMinSpan, full);
    double span = full, px_time = full / inner_w;  // seconds per design px
    // Every change of the window goes through here: at least kMinSpan wide,
    // at most the whole timeline, never past 0 or the end.
    auto set_view = [&](double start, double end) {
        const double width = std::clamp(end - start, min_span, full);
        start = std::clamp(start, 0.0, full - width);
        anim_.view_start = start;
        anim_.view_end = start + width;
        span = width;
        px_time = span / inner_w;
    };
    auto fit_all = [&] { set_view(0.0, full); };
    set_view(anim_.view_start, anim_.view_end);
    auto x_of = [&](double time) {
        return kTrackX + kSidePad + float((time - anim_.view_start) / span) * inner_w;
    };
    auto time_of = [&](float screen_x) {
        const float design = (screen_x - o.x) / s;
        return anim_.view_start + double(design - (kTrackX + kSidePad)) / inner_w * span;
    };
    auto lane_top = [&](const Lane& lane) { return lane.y - anim_.scroll; };
    // The playhead under the pointer; with Shift it snaps to the nearest clip
    // edge, key, camera key, 0, the playback end or the duration within
    // kSnapRadiusPx design px.
    auto scrub_at = [&](float screen_x) {
        const double raw = std::clamp(time_of(screen_x), 0.0, double(duration));
        anim_.scrub_snapped = false;
        if (!io.KeyShift || (!timeline && !fx_count))
            return raw;
        std::vector<double> marks = timeline ? anim::snap_landmarks(*timeline)
                                             : std::vector<double>{0.0, double(duration)};
        if (fx)
            for (std::uint32_t i = 0; i < fx_count; ++i) {
                const double start = double(fx->cues[i].start);
                const double end = fx->cues[i].end();
                if (start >= 0.0 && start <= double(duration))
                    marks.push_back(start);
                if (end >= 0.0 && end <= double(duration))
                    marks.push_back(end);
            }
        if (graph)
            for (const auto& key : graph->graph_keys())
                if (key.time >= 0.0 && key.time <= double(duration))
                    marks.push_back(key.time);
        for (const auto& cut : cameras.cuts)
            for (double edge : {double(cut.start), cut.end()})
                if (edge >= 0.0 && edge <= double(duration))
                    marks.push_back(edge);
        add_audio_marks(marks, double(duration));
        double snapped = raw;
        if (anim::snap_time(marks, raw, 1.0 / px_time, anim::kSnapRadiusPx, double(duration),
                            snapped))
            anim_.scrub_snapped = true;
        return snapped;
    };
    auto px_of_bar = [&](double t) {
        return kTrackX + kSidePad + float(std::clamp(t / full, 0.0, 1.0)) * inner_w;
    };
    auto thumb_of = [&](float& x0, float& x1) {
        x0 = std::clamp(px_of_bar(anim_.view_start) - kSidePad, kTrackX, track_end);
        x1 = std::clamp(px_of_bar(anim_.view_end) + kSidePad, kTrackX, track_end);
        if (x1 - x0 < kThumbMin) {
            const float mid = std::clamp((x0 + x1) * .5f, kTrackX + kThumbMin * .5f,
                                         track_end - kThumbMin * .5f);
            x0 = mid - kThumbMin * .5f;
            x1 = mid + kThumbMin * .5f;
        }
    };
    anim_.rects[9] = ImVec4(o.x + kTrackX * s, o.y + kRulerY * s, o.x + track_end * s,
                            o.y + (kRulerY + kRulerH) * s);
    anim_.rects[10] = ImVec4(o.x + 17 * s, o.y + kLanesY * s, o.x + track_end * s,
                             o.y + lanes_bottom * s);

    // ----- Vertical lane scrollbar input (before painting and before the lane
    // hit test, so every lane and the thumb render from one scroll) ---------------
    const float vbar_x0 = track_end + kVBarGap, vbar_x1 = side_edge;
    float vthumb_h = 0, vthumb_y = kLanesY;
    auto vthumb_place = [&] {
        vthumb_h = std::clamp(visible * visible / std::max(content, 1.0f), kVThumbMin, visible);
        const float travel = std::max(0.0f, visible - vthumb_h);
        vthumb_y = kLanesY + (scroll_max > 0.0f ? anim_.scroll / scroll_max : 0.0f) * travel;
    };
    bool vbar_hovered = false;
    if (vbar_shown) {
        vthumb_place();
        const float travel = std::max(1.0f, visible - vthumb_h);
        ImGui::SetCursorScreenPos(screen(vbar_x0, kLanesY));
        ImGui::InvisibleButton("##anim-vscroll", ImVec2((vbar_x1 - vbar_x0) * s, visible * s));
        vbar_hovered = ImGui::IsItemHovered();
        const float pointer_y = (io.MousePos.y - o.y) / s;
        if (ImGui::IsItemActivated() && anim_.drag == DragNone && anim_.pan_button < 0 &&
            anim_.bar_drag == 0) {
            anim_.vbar_scroll = anim_.scroll;
            if (pointer_y >= vthumb_y && pointer_y <= vthumb_y + vthumb_h) {
                anim_.vbar_grab = pointer_y - vthumb_y;
            } else {
                // Trough: centre the thumb on the click, then keep dragging.
                anim_.vbar_grab = vthumb_h * .5f;
                anim_.scroll = std::clamp((pointer_y - anim_.vbar_grab - kLanesY) / travel *
                                              scroll_max,
                                          0.0f, scroll_max);
            }
            anim_.vbar_drag = true;
        }
        if (anim_.vbar_drag && ImGui::IsItemActive()) {
            anim_.scroll = std::clamp((pointer_y - anim_.vbar_grab - kLanesY) / travel * scroll_max,
                                      0.0f, scroll_max);
        } else if (!ImGui::IsItemActive()) {
            anim_.vbar_drag = false;
        }
        if (anim_.vbar_drag)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    }

    // ----- Hit testing and gestures (resolved before painting so the ruler,
    // lanes, tracks, playhead and zoom bar share one consistent view) -----------
    const ImVec2 mouse = io.MousePos;
    const float mouse_y = (mouse.y - o.y) / s;
    const float mouse_x = (mouse.x - o.x) / s;
    const bool in_ruler = mouse_y >= kRulerY && mouse_y < kRulerY + kRulerH + 1;
    // The slim marker strip above the ruler (track columns only, only when
    // markers exist) scrubs and zooms like the ruler wherever no pin sits.
    const bool in_marker_strip = marker_count > 0 && mouse_y >= kMarkerStripY &&
                                 mouse_y < kRulerY && mouse_x >= kTrackX && mouse_x <= track_end;
    // The open audio rows (waveform + Face bar) scrub like the ruler outside
    // interactive Voice/SFX clip pills and gutter Solo/Mute/Duck controls.
    // They scroll with the lanes, so only their part inside the lanes' room counts.
    const float drawer_band_top = audio_y - anim_.scroll;
    const float drawer_vis_top = std::max(drawer_band_top, kLanesY);
    const float drawer_vis_bot = std::min(drawer_band_top + drawer_h, lanes_bottom);
    const bool in_drawer_rows =
        drawer_h > 0.0f && mouse_y >= drawer_vis_top && mouse_y < drawer_vis_bot;
    const bool in_drawer = in_drawer_rows && mouse_x >= kTrackX;
    const bool in_drawer_gutter = in_drawer_rows && mouse_x < kTrackX;
    bool drawer_clip_hit = false;
    if (in_drawer_rows && bus && mouse_x >= kTrackX && mouse_x <= track_end) {
        const float v_top = drawer_band_top + wave_h;
        const float v_bot = v_top + std::max(0.0f, voice_h - 2.0f);
        const float s_top = v_top + voice_h;
        const float s_bot = s_top + std::max(0.0f, sfx_h - 2.0f);
        const bool in_v = voice_h > 2.0f && mouse_y >= v_top && mouse_y <= v_bot;
        const bool in_s = sfx_h > 2.0f && mouse_y >= s_top && mouse_y <= s_bot;
        if (in_v || in_s) {
            for (unsigned ci = 0; ci < bus->clip_count && ci < kAnimBusMaxClips; ++ci) {
                const auto& c = bus->clips[ci];
                if (in_v ? !c.is_voice() : !c.is_sfx())
                    continue;
                const bool dragging_this = anim_.bus_drag_clip_id == int(c.clip_id);
                const double c0 = dragging_this ? anim_.bus_drag_start : double(c.start_s);
                const double c1 = c0 + std::max(0.15, double(c.duration_s));
                if (c1 < anim_.view_start || c0 > anim_.view_end)
                    continue;
                const float x0 = std::max(kTrackX + 3.0f, x_of(c0));
                const float x1 = std::min(track_end, x_of(c1));
                if (x1 - x0 >= 3.0f && mouse_x >= x0 && mouse_x <= x1) {
                    drawer_clip_hit = true;
                    break;
                }
            }
        }
    }
    const bool over_drawer_widget = in_drawer_gutter || drawer_clip_hit || anim_.bus_drag_clip_id != 0;
    const float hit_top = marker_count ? kMarkerStripY : kRulerY;
    ImGui::SetCursorScreenPos(screen(17, hit_top));
    if (over_drawer_widget)
        ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##anim-tracks",
                           ImVec2((track_end - 17) * s, (lanes_bottom - hit_top) * s),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                               ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = !over_drawer_widget && ImGui::IsItemHovered();
    // The marker pin under the pointer (-1 none): its shield in the marker
    // strip, down to the seam with the ruler. A left drag retimes it, a click
    // jumps the playhead there, a right click opens its menu. Markers never
    // show a hover tooltip, and they always win over the ruler's loop bar.
    int marker_hit = -1;
    if (hovered && marker_count && mouse_x >= kTrackX - kMarkerHit &&
        mouse_x <= track_end + kMarkerHit && mouse_y >= kMarkerStripY - 1.0f &&
        mouse_y <= kRulerY + 1.5f && anim_.drag == DragNone) {
        float best = kMarkerHit + 1e-3f;
        for (unsigned i = 0; i < marker_count; ++i) {
            const double time = double(audio->markers[i].time_s);
            if (time < anim_.view_start - 1e-6 || time > anim_.view_end + 1e-6)
                continue;
            const float dx = std::abs(mouse_x - x_of(time));
            if (dx < best) {
                best = dx;
                marker_hit = int(i);
            }
        }
    }
    if (anim_.drag == DragMarker &&
        (anim_.marker_drag_index < 0 || unsigned(anim_.marker_drag_index) >= marker_count)) {
        // The marker vanished mid-drag (cleared or undone on the desktop).
        anim_.drag = DragNone;
        anim_.marker_drag_index = -1;
    }
    if (marker_hit >= 0 && editable && anim_.drag == DragNone && anim_.pan_button < 0 &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        anim_.marker_menu_index = marker_hit;
        anim_.marker_menu_time = double(audio->markers[marker_hit].time_s);
        ImGui::OpenPopup("##anim-marker-menu");
    }
    if (anim_.drag == DragMarker)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    else if (marker_hit >= 0)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    // The wheel, as in an NLE sequencer: over the ruler or the bottom zoom
    // bar, or with Ctrl / Alt anywhere, it zooms around the time under the
    // pointer. Over overflowing lanes (or the vertical scrollbar) it scrolls
    // them; over lanes that fit it zooms, except over the lane names.
    // Shift+Wheel always pans time (over the vertical scrollbar it scrolls
    // the lanes); a horizontal wheel pans. Suppressed mid-pan / mid-bar drag so the drag
    // anchor never jumps.
    const bool over_bar = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                          mouse_x >= kTrackX && mouse_x <= track_end && mouse_y >= bar_top &&
                          mouse_y <= bar_bottom;
    if ((hovered || over_bar || vbar_hovered) && anim_.pan_button < 0 && anim_.bar_drag == 0 &&
        !anim_.vbar_drag && (io.MouseWheel != 0.0f || io.MouseWheelH != 0.0f)) {
        const ImGuiID wheel_owner = ImGui::GetID("##anim-wheel");
        ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, wheel_owner);
        ImGui::SetKeyOwner(ImGuiKey_MouseWheelX, wheel_owner);
        const bool alt_down = ImGui::GetKeyData(ImGuiMod_Alt)->Down;
        if (alt_down)
            ImGui::SetKeyOwner(ImGuiMod_Alt, wheel_owner, ImGuiInputFlags_LockUntilRelease);
        auto zoom = [&] {
            const double pivot = std::clamp(time_of(mouse.x), anim_.view_start, anim_.view_end);
            const double factor = std::pow(0.85, double(io.MouseWheel));
            const double new_span = std::clamp(span * factor, min_span, full);
            const double ratio = (pivot - anim_.view_start) / span;
            const double start = pivot - ratio * new_span;
            set_view(start, start + new_span);
        };
        auto scroll_lanes = [&] {
            anim_.scroll =
                std::clamp(anim_.scroll - io.MouseWheel * 30.0f, 0.0f, scroll_max);
        };
        if (io.MouseWheel != 0.0f) {
            const bool ruler = hovered && (in_ruler || in_marker_strip);
            if (io.KeyCtrl || alt_down) {
                zoom();
            } else if (io.KeyShift && !vbar_hovered) {
                const double shift = -double(io.MouseWheel) * span * 0.1;
                set_view(anim_.view_start + shift, anim_.view_end + shift);
            } else if (ruler || over_bar) {
                zoom();
            } else if (vbar_hovered || (scroll_max > 0.0f)) {
                scroll_lanes();
            } else if (mouse_x >= kTrackX) {
                zoom();
            }
        }
        if (io.MouseWheelH != 0.0f) {
            const double shift = -double(io.MouseWheelH) * span * 0.1;
            set_view(anim_.view_start + shift, anim_.view_end + shift);
        }
    }

    // Per-row lock key & helper (Kara .lk row locks, stored in map<uint32_t, bool>).
    auto lane_lock_key = [](const Lane& ln) -> std::uint32_t {
        return ((std::uint32_t(ln.kind) & 0xFu) << 28) |
               ((std::uint32_t(ln.fx_track) & 0xFu) << 24) | (ln.uid & 0x00FFFFFFu);
    };
    auto lane_is_locked = [&](const Lane& ln) -> bool {
        auto it = d.anim_row_locked.find(lane_lock_key(ln));
        return it != d.anim_row_locked.end() && it->second;
    };
    auto item_row_locked = [&](int kind, std::uint32_t uid, int fx_tr = 0) -> bool {
        for (const Lane& ln : lanes) {
            if (kind == 1 && ln.kind == LaneClip && ln.uid == uid)
                return lane_is_locked(ln);
            if (kind == 2 && ln.kind == LanePose && ln.uid == uid)
                return lane_is_locked(ln);
            if (kind == 3 && ln.kind == LaneMove && ln.uid == uid)
                return lane_is_locked(ln);
            if (kind == 4 && ln.kind == LaneCamera)
                return lane_is_locked(ln);
            if (kind == 6 && ln.kind == LaneFx && ln.uid == uid && ln.fx_track == fx_tr)
                return lane_is_locked(ln);
            if (kind == 8 && ln.kind == LaneCuts)
                return lane_is_locked(ln);
        }
        return false;
    };

    // Right, middle, or Hand-tool (H) left drag pans the window through [0, duration]
    // and scrolls overflowing lanes, both at once.
    const bool hand_tool = d.anim_clip_tool == 4;
    if (hovered && anim_.drag == DragNone && anim_.pan_button < 0 && anim_.bar_drag == 0 &&
        !anim_.vbar_drag && marker_hit < 0 && !drawer_clip_hit && !in_drawer_gutter &&
        anim_.bus_drag_clip_id == 0) {
        const bool middle = ImGui::IsMouseClicked(ImGuiMouseButton_Middle);
        const bool hand_lmb =
            hand_tool && mouse_x >= kTrackX && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        if (middle || ImGui::IsMouseClicked(ImGuiMouseButton_Right) || hand_lmb) {
            anim_.pan_button = hand_lmb ? 0 : (middle ? 2 : 1);
            anim_.pan_active = hand_lmb;
            anim_.pan_press = mouse;
            anim_.pan_view_start = anim_.view_start;
            anim_.pan_scroll = anim_.scroll;
            anim_.pan_hit_kind = anim_.pan_hit_index = -1;  // resolved below
        }
    }
    if (hovered && hand_tool && mouse_x >= kTrackX && anim_.drag == DragNone && anim_.pan_button < 0)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (anim_.pan_button >= 0) {
        const float dx = (mouse.x - anim_.pan_press.x) / s;
        const float dy = (mouse.y - anim_.pan_press.y) / s;
        if (!anim_.pan_active && (std::abs(dx) >= 4.0f || std::abs(dy) >= 4.0f))
            anim_.pan_active = true;
        if (anim_.pan_active) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            const double start = anim_.pan_view_start - double(dx) * px_time;
            set_view(start, start + span);
            anim_.scroll = std::clamp(anim_.pan_scroll - dy, 0.0f, scroll_max);
        }
    }

    // Resolve the lane under the pointer after wheel / pan scroll so hit
    // testing agrees vertically with the same frame's painted lanes.
    const Lane* lane_hit = nullptr;
    if (mouse_y >= kLanesY && mouse_y < lanes_bottom)
        for (const Lane& lane : lanes)
            if (mouse_y >= lane_top(lane) && mouse_y < lane_top(lane) + lane.h)
                lane_hit = &lane;

    // What lies under the pointer: a key diamond, a clip edge or body.
    int hit_kind = 0, hit_index = -1;  // 1 strip, 2 pose key, 3 move key, 4 camera key
    int hit_edge = 0;                  // -1 left, 1 right (strips), 2 cut blend
    if (graph && lane_hit && lane_hit->kind == LaneCamera && mouse_x >= kTrackX - 10.0f &&
        mouse_x <= track_end) {
        float best = 12.0f;
        const auto& keys = graph->graph_keys();
        for (std::size_t i = 0; i < keys.size(); ++i) {
            const float distance = std::abs(x_of(keys[i].time) - mouse_x);
            if (distance <= best) {
                best = distance;
                hit_kind = 4;
                hit_index = int(i);
            }
        }
    }
    // Camera row bounds in the label gutter (borderless Kara [camera icon + Cam A]).
    const float lock_top = lane_top(lanes.front());
    const float lock_bottom = lane_top(lanes.front()) + lanes.front().h;
    const bool lock_visible = lock_bottom > kLanesY && lock_top < lanes_bottom;
    const bool lock_live =
        camera_count > 0 && transport && editable && state.owner == EditorOwner::Panel;
    if (!lock_live && editor_anim_camera_lock())
        editor_set_anim_camera_lock(false);
    // C flips Cam / Free under the same guards as Space: never while typing,
    // with a modifier held, mid-gesture or modal transform, over a popup, in
    // Flight, or when a user binding already claims plain C.
    {
        const ImGuiID flip_owner = ImGui::GetID("##anim-camera-flip");
        const bool flip_ready =
            lock_live && !io.WantTextInput && !anim_.time_editing && !io.KeyCtrl &&
            !io.KeyAlt && !io.KeyShift && !ImGui::IsAnyItemActive() &&
            anim_.drag == DragNone && !anim_.bar_drag && !anim_.vbar_drag && !anim_.pan_active &&
            !sandbox_interaction_active() && !sandbox_gizmo_modal() &&
            !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
            !anim_camera_flip_key_claimed();
        if (flip_ready &&
            ImGui::IsKeyPressed(ImGuiKey_C, ImGuiInputFlags_None, flip_owner)) {
            editor_set_anim_camera_lock(!editor_anim_camera_lock());
            ImGui::SetKeyOwner(ImGuiKey_C, flip_owner, ImGuiInputFlags_LockUntilRelease);
        }
    }
    const bool lock_on = editor_anim_camera_lock();
    // Free/Cam preview toggle lives on hotkey C and inside Cam A menu (Kara #11).
    const bool lock_hovered = false;
    // The Guides pill now lives in #top Overlays segmented capsule.
    const bool guides_pill = false;
    const bool guides_hovered = false;
    if (timeline && lane_hit && mouse_x >= kTrackX - kDiamond && mouse_x <= track_end) {
        if (lane_hit->kind == LanePose || lane_hit->kind == LaneMove) {
            const bool poses = lane_hit->kind == LanePose;
            const std::size_t count = poses ? timeline->poses.size() : timeline->moves.size();
            float best = kDiamond + 2;
            for (std::size_t i = 0; i < count; ++i) {
                const std::uint32_t uid = poses ? timeline->poses[i].uid : timeline->moves[i].uid;
                if (uid != lane_hit->uid)
                    continue;
                const float time = poses ? timeline->poses[i].time : timeline->moves[i].time;
                const float distance = std::abs(x_of(time) - mouse_x);
                if (distance <= best) {
                    best = distance;
                    hit_kind = poses ? 2 : 3;
                    hit_index = int(i);
                }
            }
        } else if (lane_hit->kind == LaneClip) {
            // An edge beats a body (so both edges inside a crossfade stay
            // grabbable); among bodies the later start wins.
            float best_start = -1.0f;
            for (std::size_t i = 0; i < timeline->strips.size(); ++i) {
                const auto& strip = timeline->strips[i];
                if (strip.uid != lane_hit->uid)
                    continue;
                const float x0 = x_of(strip.start), x1 = x_of(strip.end());
                if (mouse_x < x0 - 2 || mouse_x > x1 + 2)
                    continue;
                const int edge =
                    mouse_x - x0 <= kEdgeGrab ? -1 : x1 - mouse_x <= kEdgeGrab ? 1 : 0;
                if (hit_kind == 1 && hit_edge != 0 && edge == 0)
                    continue;
                if (hit_kind == 1 && (hit_edge == 0) == (edge == 0) && strip.start < best_start)
                    continue;
                hit_kind = 1;
                hit_index = int(i);
                hit_edge = edge;
                best_start = strip.start;
            }
        }
    }
    // Stage FX strips (hit kind 6): either edge trims, the body moves; an edge
    // beats a body so both edges inside an FX crossfade stay grabbable.
    if (fx_count && lane_hit && lane_hit->kind == LaneFx && mouse_x >= kTrackX &&
        mouse_x <= track_end) {
        float best_start = -1.0f;
        for (std::uint32_t i = 0; i < fx_count; ++i) {
            const auto& cue = fx->cues[i];
            if (fx_lane_uid(cue) != lane_hit->uid || int(cue.track) != lane_hit->fx_track)
                continue;
            const float x0 = x_of(cue.start);
            const float x1 = std::max(x0 + kFxMinWidth, x_of(cue.end()));
            if (mouse_x < x0 - 2 || mouse_x > x1 + 2)
                continue;
            const float grab = std::min(kEdgeGrab, (x1 - x0) * .35f);
            const int edge =
                mouse_x - x0 <= grab ? -1 : x1 - mouse_x <= grab ? 1 : 0;
            if (hit_kind == 6 && hit_edge != 0 && edge == 0)
                continue;
            if (hit_kind == 6 && (hit_edge == 0) == (edge == 0) && cue.start < best_start)
                continue;
            hit_kind = 6;
            hit_index = int(i);
            hit_edge = edge;
            best_start = cue.start;
        }
    }
    // Camera cut strips (hit kind 8): either edge trims, the body moves.
    if (cut_count && lane_hit && lane_hit->kind == LaneCuts && mouse_x >= kTrackX &&
        mouse_x <= track_end) {
        for (std::size_t i = 0; i < cut_count; ++i) {
            const auto& cut = cameras.cuts[i];
            const float x0 = x_of(cut.start);
            const float x1 = std::max(x0 + kFxMinWidth, x_of(cut.end()));
            if (mouse_x < x0 - 2 || mouse_x > x1 + 2)
                continue;
            const float grab = std::min(kEdgeGrab, (x1 - x0) * .35f);
            int edge = mouse_x - x0 <= grab ? -1 : x1 - mouse_x <= grab ? 1 : 0;
            // The blend diamond (edge 2): a 12 x 12 zone around its centre,
            // winning over the left trim only past the grab width.
            if (timing && blend_editable && x1 - x0 >= kCutBlendHandleMin && mouse_x - x0 > grab) {
                const float xb = timing->blends[i].effective > 0
                                     ? std::min(x1, x_of(double(cut.start) + double(timing->blends[i].blend)))
                                     : x0;
                const float hx = std::clamp(xb, x0 + 10.0f, x1 - 10.0f);
                const float hy = lane_top(*lane_hit) + (anim_.cuts_expanded ? 6.0f : 8.0f);
                if (std::abs(mouse_x - hx) <= 6.0f && std::abs(mouse_y - hy) <= 6.0f)
                    edge = 2;
            }
            if (hit_kind == 8 && hit_edge != 0 && edge == 0)
                continue;
            hit_kind = 8;
            hit_index = int(i);
            hit_edge = edge;
        }
    }
    // The camera selector pill (the Camera lane's label).
    const bool cam_pill_hovered = hovered && lock_visible && mouse_x >= kCamPillX0 &&
                                  mouse_x <= kCamPillX1 &&
                                  mouse_y >= std::max(lock_top, kLanesY) &&
                                  mouse_y <= std::min(lock_bottom, lanes_bottom);
    // Blocking overlay toggles now live in #top Overlays segmented capsule.
    const bool trails_hovered = false;
    const bool ghosts_hovered = false;
    const bool bones_hovered = false;
    // Per-row padlock hit test in the lane gutter (x = kRowLockX0..kRowLockX1).
    const Lane* lock_btn_lane =
        (hovered && !in_ruler && lane_hit && mouse_x >= kRowLockX0 && mouse_x <= kRowLockX1 &&
         anim_.drag == DragNone && anim_.pan_button < 0)
            ? lane_hit
            : nullptr;
    if (lock_btn_lane)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    // Inline "+ FX" gutter pill removed per Kara #18 (add FX via Add v, FX drawer, or RMB).
    const bool fx_pill_hovered = false;
    // The + Cut pill in the Cuts lane's gutter.
    const Lane* cuts_lane_ptr = nullptr;
    for (const Lane& lane : lanes)
        if (lane.kind == LaneCuts)
            cuts_lane_ptr = &lane;
    // The pill keeps the compact lane's 18 px, centred in an expanded lane.
    const float cut_pill_inset =
        cuts_lane_ptr ? std::max(0.0f, (cuts_lane_ptr->h - kCameraLane) * .5f) : 0.0f;
    const float cut_pill_top =
        cuts_lane_ptr ? lane_top(*cuts_lane_ptr) + cut_pill_inset + 1 : 0.0f;
    const float cut_pill_bottom =
        cuts_lane_ptr ? lane_top(*cuts_lane_ptr) + cut_pill_inset + kCameraLane - 1 : 0.0f;
    const bool cut_pill_visible =
        cuts_lane_ptr && cut_pill_bottom > kLanesY && cut_pill_top < lanes_bottom;
    const bool cut_pill_hovered = hovered && cut_pill_visible && mouse_x >= kCutPillX0 &&
                                  mouse_x <= kCutPillX1 &&
                                  mouse_y >= std::max(cut_pill_top, kLanesY) &&
                                  mouse_y <= std::min(cut_pill_bottom, lanes_bottom);
    // Object / character header gutter hit (collapse chevron + thumb + name, excluding padlock).
    const std::uint32_t collapse_hover_uid =
        (hovered && !in_ruler && !lock_btn_lane && lane_hit && lane_hit->first &&
         lane_hit->uid != 0 && mouse_x >= 4.0f && mouse_x < kRowLockX0 - 2.0f &&
         anim_.drag == DragNone && anim_.pan_button < 0)
            ? lane_hit->uid
            : 0u;
    if (collapse_hover_uid)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const camera_cuts::PlusCut plus_cut =
        camera_cuts::plan_plus_cut(cameras, now, double(duration));
    const bool hit_row_locked = lane_hit && lane_is_locked(*lane_hit);
    if (hovered && anim_.drag == DragNone && anim_.pan_button < 0 && !hit_row_locked) {
        if (d.anim_clip_tool == 1 && (hit_kind == 1 || hit_kind == 8))
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        else if ((d.anim_clip_tool == 2 || d.anim_clip_tool == 3) && hit_kind == 1)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        else if ((hit_kind == 1 || hit_kind == 6 || hit_kind == 8) && hit_edge != 0)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
    // What a right click pressed on (its menu opens on a release with no drag).
    if (anim_.pan_button >= 0 && anim_.pan_hit_kind < 0) {
        anim_.pan_hit_kind = hit_kind;
        anim_.pan_hit_index = hit_index;
        if (hit_kind == 4 && graph && hit_index >= 0 &&
            std::size_t(hit_index) < graph->graph_keys().size())
            anim_.pan_hit_time = graph->graph_keys()[std::size_t(hit_index)].time;
        // Empty Camera lane space: a capture there (kind 5) at that time.
        if (hit_kind == 0 && lane_hit && lane_hit->kind == LaneCamera && mouse_x >= kTrackX) {
            anim_.pan_hit_kind = 5;
            anim_.pan_hit_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
        }
        // Empty Cuts lane space: add a cut there (kind 9).
        if (hit_kind == 0 && lane_hit && lane_hit->kind == LaneCuts && mouse_x >= kTrackX) {
            anim_.pan_hit_kind = 9;
            anim_.pan_hit_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
        }
        // A clip strip: its menu adds FX at the clicked time.
        if (hit_kind == 1)
            anim_.pan_hit_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
        // Empty clip lane space of a character: add FX there (kind 10).
        if (hit_kind == 0 && lane_hit && lane_hit->kind == LaneClip && lane_hit->uid &&
            mouse_x >= kTrackX) {
            anim_.pan_hit_kind = 10;
            anim_.pan_hit_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
            anim_.fx_lane_menu_uid = lane_hit->uid;
            anim_.fx_lane_menu_track = 0;
        }
        // Empty FX lane space: add an effect or extra FX track (kind 7).
        if (hit_kind == 0 && lane_hit && lane_hit->kind == LaneFx && mouse_x >= kTrackX) {
            anim_.pan_hit_kind = 7;
            anim_.pan_hit_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
            anim_.fx_lane_menu_uid = lane_hit->uid;
            anim_.fx_lane_menu_track = lane_hit->fx_track;
        }
        // Ruler: Clip In/Out, timeline duration, loop range & Replay sync (kind 12).
        if (hit_kind == 0 && in_ruler && mouse_x >= kTrackX && mouse_x <= track_end) {
            anim_.pan_hit_kind = 12;
            anim_.pan_hit_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
        }
        // Object / character header in the left gutter: Rename / Delete menu (kind 11).
        if (hit_kind == 0 && lane_hit && lane_hit->first && lane_hit->uid && mouse_x < kTrackX) {
            anim_.pan_hit_kind = 11;
            anim_.obj_menu_uid = lane_hit->uid;
        }
    }

    // Helper: start a multi-item group move from the current `anim_.multi_sel`.
    auto start_group_move = [&](int anchor_kind, int anchor_index, bool toggle_on_click,
                                bool shift_added) {
        double min_d = -1e9, max_d = 1e9;
        for (auto& it : anim_.multi_sel) {
            if (it.kind == 1 && timeline && it.index >= 0 &&
                std::size_t(it.index) < timeline->strips.size()) {
                const auto& st = timeline->strips[std::size_t(it.index)];
                it.origin_start = st.start;
                it.origin_length = st.length;
                min_d = std::max(min_d, -double(st.start));
                max_d = std::min(max_d, double(anim::kDurationMax) - double(st.end()));
            } else if (it.kind == 2 && timeline && it.index >= 0 &&
                       std::size_t(it.index) < timeline->poses.size()) {
                const auto& pk = timeline->poses[std::size_t(it.index)];
                it.origin_start = pk.time;
                it.origin_length = 0.0f;
                min_d = std::max(min_d, -double(pk.time));
                max_d = std::min(max_d, double(anim::kDurationMax) - double(pk.time));
            } else if (it.kind == 3 && timeline && it.index >= 0 &&
                       std::size_t(it.index) < timeline->moves.size()) {
                const auto& mk = timeline->moves[std::size_t(it.index)];
                it.origin_start = mk.time;
                it.origin_length = 0.0f;
                min_d = std::max(min_d, -double(mk.time));
                max_d = std::min(max_d, double(anim::kDurationMax) - double(mk.time));
            } else if (it.kind == 5 && fx && it.index >= 0 && std::uint32_t(it.index) < fx_count) {
                const auto& cue = fx->cues[std::size_t(it.index)];
                it.fx_id = cue.id;
                it.origin_start = cue.start;
                it.origin_length = cue.duration;
                min_d = std::max(min_d, -double(cue.start));
                max_d = std::min(max_d, double(stage_fx::kStartMax) - double(cue.start));
            }
        }
        anim_.drag = DragGroupMove;
        anim_.drag_index = anchor_index;
        anim_.group_hit_kind = anchor_kind;
        anim_.group_hit_index = anchor_index;
        anim_.group_toggle_on_click = toggle_on_click;
        anim_.group_shift_added = shift_added;
        anim_.group_delta = 0.0;
        anim_.group_min_delta = std::min(0.0, min_d);
        anim_.group_max_delta = std::max(0.0, max_d);
    };

    const bool gestures = editable && transport;
    // Loop range handles on the ruler: visible & interactive only when Loop is ON.
    const bool loop_handles_on = transport && loop && double(duration) > loop_min_span;
    const float loop_in_design = loop_handles_on ? x_of(eff_loop_in) : 0.0f;
    const float loop_out_design = loop_handles_on ? x_of(eff_loop_out) : 0.0f;
    // Hit test: [ in-handle, ] out-handle (both full ruler height, +-6.5 px),
    // and top 5.5 px range bar between them.
    int loop_hover = 0; // 1 = in [, 2 = out ], 3 = bar move
    if (loop_handles_on && hovered && in_ruler && mouse_x >= kTrackX - 6.0f &&
        mouse_x <= track_end + 6.0f && anim_.drag == DragNone && anim_.pan_button < 0 &&
        marker_hit < 0) {
        const bool in_vis = loop_in_design >= kTrackX - 1.0f && loop_in_design <= track_end + 1.0f;
        const bool out_vis = loop_out_design >= kTrackX - 1.0f && loop_out_design <= track_end + 1.0f;
        const float d_in = in_vis ? std::abs(mouse_x - loop_in_design) : 1e9f;
        const float d_out = out_vis ? std::abs(mouse_x - loop_out_design) : 1e9f;
        if (d_out <= 6.5f && d_out <= d_in)
            loop_hover = 2;
        else if (d_in <= 6.5f)
            loop_hover = 1;
        else if (mouse_y >= kRulerY && mouse_y <= kRulerY + 5.5f &&
                 mouse_x > loop_in_design + 6.5f && mouse_x < loop_out_design - 6.5f)
            loop_hover = 3;
    }
    // A marker pin under the pointer (or being dragged) always wins over the
    // loop handles and bar: never the 4-way loop cursor on a marker.
    if (marker_hit >= 0 || anim_.drag == DragMarker)
        loop_hover = 0;
    anim_.loop_hover = loop_hover;
    const bool marker_cursor = anim_.drag == DragMarker || marker_hit >= 0;  // set above
    if (!marker_cursor && (loop_hover == 1 || loop_hover == 2 || anim_.drag == DragLoopIn ||
                           anim_.drag == DragLoopOut))
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    else if (!marker_cursor && (loop_hover == 3 || anim_.drag == DragLoopMove))
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    if (loop_hover && anim_.drag == DragNone && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        char ltip[160];
        if (loop_hover == 1)
            std::snprintf(ltip, sizeof(ltip),
                          "Loop in: %.2f s (drag to adjust, Shift snaps, double-click resets).",
                          eff_loop_in);
        else if (loop_hover == 2)
            std::snprintf(ltip, sizeof(ltip),
                          "Loop out: %.2f s (drag to adjust, Shift snaps, double-click resets).",
                          eff_loop_out);
        else
            std::snprintf(ltip, sizeof(ltip),
                          "Loop range: %.2f s \xE2\x80\x93 %.2f s (drag to shift, double-click resets).",
                          eff_loop_in, eff_loop_out);
        k::ShowTooltip(ltip);
    }
    // Double-clicking a loop handle or the top loop bar resets the custom loop range;
    // double-clicking anywhere else on the ruler fits the whole timeline.
    const bool loop_reset_click = loop_hover != 0 &&
                                  ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                                  anim_.drag == DragNone && anim_.pan_button < 0;
    if (loop_reset_click) {
        anim_.loop_range_custom = false;
        eff_loop_in = 0.0;
        eff_loop_out = play_end;
        sr::set_anim_loop_range(false, 0.0, 0.0);
    }
    const bool ruler_fit = hovered && (in_ruler || in_marker_strip) && mouse_x >= kTrackX &&
                           marker_hit < 0 && !loop_reset_click &&
                           ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                           anim_.drag == DragNone && anim_.pan_button < 0;
    if (ruler_fit)
        fit_all();
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && anim_.drag == DragNone &&
        anim_.pan_button < 0 && editable && !ruler_fit && !loop_reset_click) {
        anim_.press_x = mouse_x;
        anim_.moved = false;
        anim_.drag_snap_active = false;
        const bool multi_mod = io.KeyShift || io.KeyCtrl;
        if (lock_btn_lane) {
            const std::uint32_t lkey = lane_lock_key(*lock_btn_lane);
            if (auto it = d.anim_row_locked.find(lkey); it != d.anim_row_locked.end() && it->second)
                d.anim_row_locked.erase(it);
            else
                d.anim_row_locked[lkey] = true;
        } else if (marker_hit >= 0 && transport) {
            // A marker pin: drag to retime it, a click jumps the playhead.
            anim_.drag = DragMarker;
            anim_.marker_drag_index = marker_hit;
            anim_.marker_origin = double(audio->markers[marker_hit].time_s);
            anim_.marker_draft = anim_.marker_origin;
        } else if (cam_pill_hovered) {
            // The camera selector: edit / add / delete cameras.
            ImGui::OpenPopup("##anim-cam-menu");
        } else if (trails_hovered) {
            anim_.motion_trails = !anim_.motion_trails;
        } else if (ghosts_hovered) {
            anim_.onion_ghosts = !anim_.onion_ghosts;
        } else if (bones_hovered) {
            // The Rig drawer's Show bones, one click away while posing.
            set_sandbox_rig_show_bone(!sandbox_rig_show_bone());
        } else if (cut_pill_hovered) {
            // + Cut: split the strip under the playhead to the next camera,
            // or cut to the edited camera in a gap (one Undo step either way).
            if (plus_cut.ok) {
                CameraPose p{};
                for (int i = 0; i < 7; ++i)
                    p[std::size_t(i)] = plus_cut.pose[i];
                d.send(EditorAction::SceneAnimCut, double(plus_cut.value), &p);
            }
        } else if (hit_kind == 8 && !hit_row_locked && d.anim_clip_tool == 1) {
            // Split tool (B) on a camera cut strip: split cut at clicked time.
            const auto& cut = cameras.cuts[std::size_t(hit_index)];
            const double split_t = std::clamp(std::round(time_of(mouse.x) * 100.0) / 100.0,
                                              double(cut.start) + 0.1, cut.end() - 0.1);
            if (split_t > double(cut.start) + 0.05 && split_t < cut.end() - 0.05) {
                CameraPose p{};
                p[0] = camera_cuts::kCutSplit;
                p[1] = split_t;
                p[2] = double((cut.cam_id + 1u) %
                              std::max<std::uint32_t>(2u, std::uint32_t(cameras.camera_count())));
                d.send(EditorAction::SceneAnimCut, double(hit_index), &p);
            }
        } else if (hit_kind == 8 && !hit_row_locked && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            // Double-click a cut strip: edit that strip's camera.
            const auto& cut = cameras.cuts[std::size_t(hit_index)];
            set_single_sel(8, hit_index);
            if (cut.cam_id != cameras.active && cameras.has(cut.cam_id)) {
                CameraPose p{};
                p[0] = camera_cuts::kCameraSelect;
                d.send(EditorAction::SceneAnimCamera, double(cut.cam_id), &p);
            }
        } else if (hit_kind == 8 && !hit_row_locked) {
            // A cut strip: edges trim, the body moves, a click selects it and
            // moves the playhead there.
            const auto& cut = cameras.cuts[std::size_t(hit_index)];
            set_single_sel(8, hit_index);
            anim_.drag = hit_edge == 2  ? DragCutBlend
                         : hit_edge < 0 ? DragCutLeft
                         : hit_edge > 0 ? DragCutRight
                                        : DragCutMove;
            anim_.cut_blend_draft =
                timing ? timing->blends[std::size_t(hit_index)].blend : 0.0f;
            anim_.drag_index = hit_index;
            anim_.cut_origin_start = anim_.cut_draft_start = cut.start;
            anim_.cut_origin_length = anim_.cut_draft_length = cut.duration;
            anim_.cut_low = hit_index > 0
                                ? float(cameras.cuts[std::size_t(hit_index) - 1].end())
                                : 0.0f;
            anim_.cut_high = std::size_t(hit_index) + 1 < cut_count
                                 ? cameras.cuts[std::size_t(hit_index) + 1].start
                                 : float(camera_cuts::kTimeLimit);
        } else if (lock_hovered) {
            // The Camera Lock pill: preview the camera path while scrubbing
            // or playing, or stage freely again.
            if (lock_live)
                editor_set_anim_camera_lock(!lock_on);
        } else if (guides_hovered) {
            // Guides: show or hide the camera path guides and the scene's
            // viewport overlays, for Camera Preview or free staging.
            if (lock_on)
                anim_.camera_preview_guides = !anim_.camera_preview_guides;
            else
                anim_.free_guides = !anim_.free_guides;
        } else if (fx_pill_hovered) {
            anim_.fx_add_override = false;
            anim_.fx_add_time = -1.0;
            open_fx_browser();
        } else if (collapse_hover_uid != 0u) {
            if (anim_.collapsed_uids.count(collapse_hover_uid))
                anim_.collapsed_uids.erase(collapse_hover_uid);
            else
                anim_.collapsed_uids.insert(collapse_hover_uid);
        } else if (hit_kind == 6 && gestures && !hit_row_locked) {
            // An FX strip: edges always trim that strip; body participates in
            // multi-selection (Shift/Ctrl+click toggles, dragging a selected
            // item moves the whole group together).
            const auto& cue = fx->cues[std::size_t(hit_index)];
            if (hit_edge != 0) {
                set_single_sel(5, hit_index, cue.id);
                anim_.drag = hit_edge < 0 ? DragFxLeft : DragFxRight;
                anim_.drag_index = hit_index;
                anim_.fx_drag_id = cue.id;
                anim_.fx_origin_start = anim_.fx_draft_start = cue.start;
                anim_.fx_origin_length = anim_.fx_draft_length = cue.duration;
            } else {
                const bool already = is_selected(5, hit_index);
                if (multi_mod) {
                    if (!already)
                        add_to_sel(5, hit_index, cue.id);
                    start_group_move(5, hit_index, already, !already);
                } else if (already && anim_.multi_sel.size() > 1) {
                    start_group_move(5, hit_index, false, false);
                } else {
                    set_single_sel(5, hit_index, cue.id);
                    anim_.drag = DragFxMove;
                    anim_.drag_index = hit_index;
                    anim_.fx_drag_id = cue.id;
                    anim_.fx_origin_start = anim_.fx_draft_start = cue.start;
                    anim_.fx_origin_length = anim_.fx_draft_length = cue.duration;
                    anim_.fx_origin_track = anim_.fx_draft_track = int(cue.track);
                    anim_.fx_drop_new_track = false;
                }
            }
        } else if (hit_kind == 4 && !hit_row_locked) {
            const auto& key = graph->graph_keys()[std::size_t(hit_index)];
            set_single_sel(4, hit_index);
            anim_.sel_camera_time = key.time;
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                // Double-click: view that camera and move the playhead there.
                if (camera_editable)
                    d.send(EditorAction::SelectView, double(hit_index));
                send_playhead(key.time);
            } else {
                anim_.drag = DragCameraKey;
                anim_.drag_index = hit_index;
                anim_.camera_origin = key.time;
                anim_.camera_draft = key.time;
            }
        } else if (hit_kind == 1 && gestures && !hit_row_locked) {
            if (d.anim_clip_tool == 1) {
                // Split tool (B): split clip cleanly at clicked time.
                const anim::Strip& st = timeline->strips[std::size_t(hit_index)];
                const double split_t = std::round(time_of(mouse.x) * 100.0) / 100.0;
                const double min_seg = std::max(0.10, double(anim::kStripMinLength));
                if (split_t - double(st.start) >= min_seg && double(st.end()) - split_t >= min_seg) {
                    const double first_len = split_t - double(st.start);
                    const double second_len = double(st.end()) - split_t;
                    const double second_trim = std::clamp(
                        double(st.trim_in) + first_len * double(st.speed), 0.0,
                        double(anim::kTrimMax));
                    const double packed = anim::pack_strip_flags(
                        st.loop, st.in_place, st.mask, st.additive, st.weight);
                    // 1. Shorten first half.
                    CameraPose p1{};
                    p1[0] = 1;
                    p1[1] = st.start;
                    p1[2] = first_len;
                    p1[3] = st.trim_in;
                    p1[4] = st.speed;
                    p1[5] = packed;
                    d.send(EditorAction::SceneAnimClip, double(hit_index), &p1);
                    // 2. Add second half on the same character.
                    int obj_idx = -1;
                    for (unsigned oi = 0; oi < scene_count; ++oi)
                        if (scene->items[oi].uid == st.uid) {
                            obj_idx = int(oi);
                            break;
                        }
                    if (obj_idx >= 0) {
                        const int new_idx = int(timeline->strips.size());
                        CameraPose p2{};
                        p2[0] = 0;
                        p2[1] = double(st.clip_id);
                        p2[2] = split_t;
                        p2[3] = second_len;
                        p2[4] = st.speed;
                        p2[5] = packed;
                        if (d.send(EditorAction::SceneAnimClip, double(obj_idx), &p2) &&
                            second_trim > 1e-4) {
                            CameraPose p3{};
                            p3[0] = 1;
                            p3[1] = split_t;
                            p3[2] = second_len;
                            p3[3] = second_trim;
                            p3[4] = st.speed;
                            p3[5] = packed;
                            d.send(EditorAction::SceneAnimClip, double(new_idx), &p3);
                        }
                        set_single_sel(1, new_idx);
                    }
                }
            } else if (d.anim_clip_tool == 2 || d.anim_clip_tool == 3) {
                // Slip (Y) or Stretch (X) drag on a clip strip.
                set_single_sel(1, hit_index);
                anim_.drag = (d.anim_clip_tool == 2) ? DragStripSlip : DragStripStretch;
                anim_.drag_index = hit_index;
                anim_.draft_strip = timeline->strips[std::size_t(hit_index)];
                anim_.origin_strip = anim_.draft_strip;
            } else if (hit_edge != 0) {
                set_single_sel(1, hit_index);
                anim_.drag = hit_edge < 0 ? DragStripLeft : DragStripRight;
                anim_.drag_index = hit_index;
                anim_.draft_strip = timeline->strips[std::size_t(hit_index)];
                anim_.origin_strip = anim_.draft_strip;
            } else {
                const bool already = is_selected(1, hit_index);
                if (multi_mod) {
                    if (!already)
                        add_to_sel(1, hit_index);
                    start_group_move(1, hit_index, already, !already);
                } else if (already && anim_.multi_sel.size() > 1) {
                    start_group_move(1, hit_index, false, false);
                } else {
                    set_single_sel(1, hit_index);
                    anim_.drag = DragStripMove;
                    anim_.drag_index = hit_index;
                    anim_.draft_strip = timeline->strips[std::size_t(hit_index)];
                    anim_.origin_strip = anim_.draft_strip;
                }
            }
        } else if ((hit_kind == 2 || hit_kind == 3) && gestures && !hit_row_locked) {
            const bool already = is_selected(hit_kind, hit_index);
            if (multi_mod) {
                if (!already)
                    add_to_sel(hit_kind, hit_index);
                start_group_move(hit_kind, hit_index, already, !already);
            } else if (already && anim_.multi_sel.size() > 1) {
                start_group_move(hit_kind, hit_index, false, false);
            } else {
                set_single_sel(hit_kind, hit_index);
                anim_.drag = hit_kind == 2 ? DragPoseKey : DragMoveKey;
                anim_.drag_index = hit_index;
                anim_.origin_time = hit_kind == 2 ? timeline->poses[std::size_t(hit_index)].time
                                                  : timeline->moves[std::size_t(hit_index)].time;
                anim_.draft_time = anim_.origin_time;
            }
        } else if (loop_hover != 0) {
            anim_.loop_origin_in = eff_loop_in;
            anim_.loop_origin_out = eff_loop_out;
            anim_.loop_in = eff_loop_in;
            anim_.loop_out = eff_loop_out;
            anim_.loop_range_custom = true;
            anim_.drag = loop_hover == 1 ? DragLoopIn
                         : loop_hover == 2 ? DragLoopOut
                                           : DragLoopMove;
        } else if (transport && !collab_tl_.mirroring && anim_.bus_drag_clip_id == 0 &&
                   (in_ruler || (in_drawer && !drawer_clip_hit) || in_marker_strip)) {
            // The ruler (and the open audio drawer under it) scrubs the
            // playhead everywhere outside the loop handles.
            if (anim_.replay_sync_playing) {
                sr::set_anim_playing(false);
                anim_.replay_sync_playing = anim_.replay_sync_saw_running = false;
                if (!state.paused)
                    d.send(EditorAction::PlayPause);
            }
            anim_.drag = DragScrub;
            anim_.scrub_time = scrub_at(mouse.x);
            sr::set_anim_scrub(anim_.scrub_time);
            sync_replay_at(anim_.scrub_time, true);
        } else if (transport && !collab_tl_.mirroring && lane_hit && hit_kind == 0 &&
                   mouse_x >= kTrackX) {
            // Empty lane space: dragging draws an After Effects marquee box to
            // multi-select strips & keys; a plain click clears selection and
            // moves the playhead (Camera lane still scrubs directly).
            if (lane_hit->kind == LaneCamera) {
                clear_sel();
                if (anim_.replay_sync_playing) {
                    sr::set_anim_playing(false);
                    anim_.replay_sync_playing = anim_.replay_sync_saw_running = false;
                    if (!state.paused)
                        d.send(EditorAction::PlayPause);
                }
                anim_.drag = DragScrub;
                anim_.scrub_time = scrub_at(mouse.x);
                sr::set_anim_scrub(anim_.scrub_time);
                sync_replay_at(anim_.scrub_time, true);
            } else {
                anim_.drag = DragMarquee;
                anim_.marquee_active = false;
                anim_.marquee_additive = multi_mod;
                anim_.marquee_base = anim_.multi_sel;
                anim_.marquee_start = ImVec2(mouse_x, mouse_y);
                anim_.marquee_end = ImVec2(mouse_x, mouse_y);
            }
        }
    }
    anim_.drag_snap_active = false;
    if (anim_.drag != DragNone && anim_.drag != DragResize) {
        const bool held = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        const float dx = mouse_x - anim_.press_x;
        anim_.moved |= std::abs(dx) >= 3.0f;
        const double delta = double(dx) * px_time;
        auto snap = [&](double time) {
            return io.KeyAlt ? time : std::round(time * 100.0) / 100.0;
        };
        // After Effects Shift-snap: collect landmarks from every OTHER
        // (unselected / non-dragged) clip edge, FX edge, pose/move/camera key,
        // the playhead, 0 s, playback end and duration.
        auto snap_delta_to_landmarks = [&](const double* anchors, int anchor_count,
                                           double raw_delta, double min_d, double max_d,
                                           int skip_kind, int skip_index,
                                           bool skip_multi) -> double {
            if (!io.KeyShift || anchor_count <= 0)
                return raw_delta;
            std::vector<double> marks;
            marks.reserve(64);
            marks.push_back(0.0);
            marks.push_back(double(duration));
            if (has_tracks && play_end > 0.0 && play_end < double(duration))
                marks.push_back(play_end);
            if (now >= 0.0 && now <= double(duration))
                marks.push_back(now);
            auto excluded = [&](int kind, int index) -> bool {
                if (skip_kind == kind && skip_index == index)
                    return true;
                if (skip_multi && is_selected(kind, index))
                    return true;
                return false;
            };
            if (timeline) {
                for (std::size_t i = 0; i < timeline->strips.size(); ++i) {
                    if (excluded(1, int(i)))
                        continue;
                    marks.push_back(double(timeline->strips[i].start));
                    marks.push_back(double(timeline->strips[i].end()));
                }
                for (std::size_t i = 0; i < timeline->poses.size(); ++i)
                    if (!excluded(2, int(i)))
                        marks.push_back(double(timeline->poses[i].time));
                for (std::size_t i = 0; i < timeline->moves.size(); ++i)
                    if (!excluded(3, int(i)))
                        marks.push_back(double(timeline->moves[i].time));
            }
            if (fx) {
                for (std::uint32_t i = 0; i < fx_count; ++i) {
                    if (excluded(5, int(i)))
                        continue;
                    marks.push_back(double(fx->cues[i].start));
                    marks.push_back(fx->cues[i].end());
                }
            }
            if (graph) {
                const auto& keys = graph->graph_keys();
                for (std::size_t i = 0; i < keys.size(); ++i)
                    if (!excluded(4, int(i)))
                        marks.push_back(keys[i].time);
            }
            for (std::size_t i = 0; i < cut_count; ++i) {
                if (excluded(8, int(i)))
                    continue;
                marks.push_back(double(cameras.cuts[i].start));
                marks.push_back(cameras.cuts[i].end());
            }
            add_audio_marks(marks, double(duration));
            double best_px = anim::kSnapRadiusPx + 1e-6;
            double best_delta = raw_delta;
            double best_mark = 0.0;
            bool hit = false;
            for (int a = 0; a < anchor_count; ++a) {
                const double base = anchors[a];
                const double target = base + raw_delta;
                for (double mark : marks) {
                    const double cand = mark - base;
                    if (cand < min_d - 1e-6 || cand > max_d + 1e-6)
                        continue;
                    const double px = std::abs(mark - target) / std::max(1e-9, px_time);
                    if (px < best_px) {
                        best_px = px;
                        best_delta = std::clamp(cand, min_d, max_d);
                        best_mark = mark;
                        hit = true;
                    }
                }
            }
            if (hit) {
                anim_.drag_snap_active = true;
                anim_.drag_snap_time = best_mark;
            }
            return best_delta;
        };

        switch (anim_.drag) {
        case DragScrub:
            anim_.scrub_time = scrub_at(mouse.x);
            now = anim_.scrub_time;
            sr::set_anim_scrub(anim_.scrub_time);
            if (!held) {
                // The release commits the playhead once (no Undo step).
                sr::clear_anim_scrub();
                send_playhead(anim_.scrub_time);
                anim_.drag = DragNone;
                anim_.scrub_snapped = false;
            } else {
                sync_replay_at(anim_.scrub_time, true);
            }
            break;
        case DragStripMove:
        case DragStripLeft:
        case DragStripRight:
        case DragStripSlip:
        case DragStripStretch: {
            anim::Strip draft = anim_.origin_strip;
            if (anim_.drag == DragStripSlip) {
                const double next_trim = std::clamp(
                    double(draft.trim_in) - delta * double(draft.speed), 0.0,
                    double(anim::kTrimMax));
                draft.trim_in = float(std::round(next_trim * 100.0) / 100.0);
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                char tip[48];
                std::snprintf(tip, sizeof(tip), "Slip %.2f s", double(draft.trim_in));
                k::ShowTooltipImmediate(tip);
            } else if (anim_.drag == DragStripStretch) {
                const double orig_len = std::max(double(anim::kStripMinLength), double(draft.length));
                const double new_len = std::clamp(
                    snap(orig_len + delta), double(anim::kStripMinLength),
                    double(anim::kDurationMax) - double(draft.start));
                const double new_spd = std::clamp(
                    double(draft.speed) * (orig_len / new_len), double(rig::kClipSpeedMin),
                    double(rig::kClipSpeedMax));
                draft.length = float(new_len);
                draft.speed = float(std::round(new_spd * 100.0) / 100.0);
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                char tip[64];
                std::snprintf(tip, sizeof(tip), "Stretch %.2fx (%.2f s)", double(draft.speed),
                              double(draft.length));
                k::ShowTooltipImmediate(tip);
            } else if (anim_.drag == DragStripMove) {
                const double min_d = -double(draft.start);
                const double max_d = double(anim::kDurationMax) - double(draft.end());
                const double anchors[2]{double(draft.start), double(draft.end())};
                const double d_shift =
                    snap_delta_to_landmarks(anchors, 2, delta, min_d, max_d, 1, anim_.drag_index,
                                            false);
                const double start =
                    anim_.drag_snap_active ? draft.start + d_shift : snap(draft.start + d_shift);
                draft.start = float(std::clamp(start, 0.0,
                                               double(anim::kDurationMax) - draft.length));
            } else if (anim_.drag == DragStripLeft) {
                const double end = double(draft.end());
                const double min_start =
                    std::max(0.0, double(draft.start) - double(draft.trim_in) / draft.speed);
                const double max_start = std::min(
                    end - double(anim::kStripMinLength),
                    double(draft.start) + (double(anim::kTrimMax) - draft.trim_in) / draft.speed);
                const double hi_start = std::max(min_start, max_start);
                const double anchor = double(draft.start);
                const double d_shift = snap_delta_to_landmarks(
                    &anchor, 1, delta, min_start - anchor, hi_start - anchor, 1, anim_.drag_index,
                    false);
                const double raw_start =
                    anim_.drag_snap_active ? anchor + d_shift : snap(anchor + d_shift);
                const double start = std::clamp(raw_start, min_start, hi_start);
                const double trim = std::clamp(
                    double(draft.trim_in) + (start - draft.start) * draft.speed, 0.0,
                    double(anim::kTrimMax));
                draft.trim_in = float(trim);
                draft.start = float(start);
                // Float rounding may leave end - start a hair under the
                // floor; the strip never goes below its minimum length.
                draft.length = std::max(anim::kStripMinLength, float(end - start));
            } else {
                const double anchor = double(draft.end());
                const double min_d = double(anim::kStripMinLength) - double(draft.length);
                const double max_d = double(anim::kDurationMax) - anchor;
                const double d_shift = snap_delta_to_landmarks(
                    &anchor, 1, delta, min_d, max_d, 1, anim_.drag_index, false);
                const double raw_len =
                    anim_.drag_snap_active ? double(draft.length) + d_shift
                                           : snap(double(draft.length) + d_shift);
                draft.length = float(std::clamp(raw_len, double(anim::kStripMinLength),
                                                double(anim::kDurationMax) - draft.start));
            }
            anim_.draft_strip = draft;
            if (!held) {
                if (anim_.moved && anim_.drag_index >= 0) {
                    CameraPose p{};
                    p[0] = 1;
                    p[1] = draft.start;
                    p[2] = draft.length;
                    p[3] = draft.trim_in;
                    p[4] = draft.speed;
                    p[5] = anim::pack_strip_flags(draft.loop, draft.in_place, draft.mask,
                                                  draft.additive, draft.weight);
                    d.send(EditorAction::SceneAnimClip, double(anim_.drag_index), &p);
                }
                anim_.drag = DragNone;
                anim_.drag_snap_active = false;
            }
            break;
        }
        case DragCameraKey: {
            // 0.01 s steps (Alt free, Shift snaps to landmarks); release
            // commits one SetCameraTime, a click only jumps the playhead.
            const double anchor = anim_.camera_origin;
            const double d_shift = snap_delta_to_landmarks(
                &anchor, 1, delta, -anchor, 1.0e6 - anchor, 4, anim_.drag_index, false);
            anim_.camera_draft = std::clamp(
                anim_.drag_snap_active ? anchor + d_shift : snap(anchor + d_shift), 0.0, 1.0e6);
            if (!held) {
                const bool same_key =
                    graph && anim_.drag_index >= 0 &&
                    std::size_t(anim_.drag_index) < camera_count &&
                    graph->graph_keys()[std::size_t(anim_.drag_index)].time == anim_.camera_origin;
                if (anim_.moved) {
                    if (camera_editable && same_key &&
                        std::abs(anim_.camera_draft - anim_.camera_origin) > 1e-9 &&
                        camera_request(EditorAction::SetCameraTime, anim_.drag_index,
                                       anim_.camera_draft, state.stage ? 0.0 : 1.0))
                        start_hold(4, anim_.drag_index, anim_.camera_draft);
                } else {
                    send_playhead(anim_.camera_origin);
                }
                anim_.drag = DragNone;
                anim_.drag_snap_active = false;
            }
            break;
        }
        case DragFxMove:
        case DragFxLeft:
        case DragFxRight: {
            // 0.01 s steps (Alt free, Shift snaps to landmarks); vertical drag
            // during DragFxMove switches FX tracks on the same object (dragging
            // below its last FX lane spawns the next FX track).
            anim_.fx_drop_new_track = false;
            if (anim_.drag == DragFxMove) {
                const double min_d = -double(anim_.fx_origin_start);
                const double max_d = double(stage_fx::kStartMax) - double(anim_.fx_origin_start);
                const double anchors[2]{double(anim_.fx_origin_start),
                                        double(anim_.fx_origin_start) + double(anim_.fx_origin_length)};
                const double d_shift = snap_delta_to_landmarks(
                    anchors, 2, delta, min_d, max_d, 5, anim_.drag_index, false);
                const double raw = anim_.drag_snap_active ? anchors[0] + d_shift
                                                          : snap(anchors[0] + d_shift);
                anim_.fx_draft_start = float(std::clamp(raw, 0.0, double(stage_fx::kStartMax)));
                anim_.fx_draft_length = anim_.fx_origin_length;
                // Resolve vertical track target on the dragged cue's owner uid.
                if (fx && anim_.drag_index >= 0 && std::uint32_t(anim_.drag_index) < fx_count) {
                    const std::uint32_t owner_uid = fx_lane_uid(fx->cues[std::size_t(anim_.drag_index)]);
                    int target_track = anim_.fx_origin_track;
                    int last_track = -1;
                    float last_bottom = -1e9f;
                    for (const Lane& ln : lanes) {
                        if (ln.kind != LaneFx || ln.uid != owner_uid)
                            continue;
                        const float top = lane_top(ln), bot = top + ln.h;
                        if (mouse_y >= top - 2.0f && mouse_y <= bot + 2.0f)
                            target_track = ln.fx_track;
                        if (ln.fx_track > last_track) {
                            last_track = ln.fx_track;
                            last_bottom = bot;
                        }
                    }
                    if (last_track >= 0 && last_track < int(stage_fx::kTrackMax) &&
                        mouse_y > last_bottom + 10.0f) {
                        target_track = last_track + 1;
                        anim_.fx_drop_new_track = true;
                    }
                    anim_.fx_draft_track = std::clamp(target_track, 0, int(stage_fx::kTrackMax));
                    if (anim_.fx_draft_track != anim_.fx_origin_track)
                        anim_.moved = true;
                }
            } else if (anim_.drag == DragFxLeft) {
                const double end = double(anim_.fx_origin_start) + double(anim_.fx_origin_length);
                const double min_start = std::max(0.0, end - double(stage_fx::kDurationMax));
                const double max_start = std::max(min_start, end - double(stage_fx::kDurationMin));
                const double anchor = double(anim_.fx_origin_start);
                const double d_shift = snap_delta_to_landmarks(
                    &anchor, 1, delta, min_start - anchor, max_start - anchor, 5, anim_.drag_index,
                    false);
                const double raw =
                    anim_.drag_snap_active ? anchor + d_shift : snap(anchor + d_shift);
                const double start = std::clamp(raw, min_start, max_start);
                anim_.fx_draft_start = float(start);
                anim_.fx_draft_length = float(
                    std::clamp(end - start, double(stage_fx::kDurationMin),
                               double(stage_fx::kDurationMax)));
            } else {
                const double anchor = double(anim_.fx_origin_start) + double(anim_.fx_origin_length);
                const double min_d = double(stage_fx::kDurationMin) - double(anim_.fx_origin_length);
                const double max_d = double(stage_fx::kDurationMax) - double(anim_.fx_origin_length);
                const double d_shift = snap_delta_to_landmarks(
                    &anchor, 1, delta, min_d, max_d, 5, anim_.drag_index, false);
                const double raw_len =
                    anim_.drag_snap_active ? double(anim_.fx_origin_length) + d_shift
                                           : snap(double(anim_.fx_origin_length) + d_shift);
                anim_.fx_draft_start = anim_.fx_origin_start;
                anim_.fx_draft_length = float(std::clamp(raw_len, double(stage_fx::kDurationMin),
                                                         double(stage_fx::kDurationMax)));
            }
            if (!held) {
                const bool same_fx = fx && anim_.drag_index >= 0 &&
                                     std::uint32_t(anim_.drag_index) < fx_count &&
                                     fx->cues[std::size_t(anim_.drag_index)].id == anim_.fx_drag_id;
                if (anim_.moved && same_fx) {
                    if (anim_.fx_draft_start != anim_.fx_origin_start ||
                        anim_.fx_draft_length != anim_.fx_origin_length) {
                        CameraPose p{};
                        p[0] = stage_fx::kEditMove;
                        p[1] = anim_.fx_draft_start;
                        p[2] = anim_.fx_draft_length;
                        d.send(EditorAction::SceneAnimFxEdit, double(anim_.drag_index), &p);
                    }
                    if (anim_.drag == DragFxMove && anim_.fx_draft_track != anim_.fx_origin_track) {
                        const auto& cue = fx->cues[std::size_t(anim_.drag_index)];
                        CameraPose p{};
                        p[0] = stage_fx::kEditRetarget;
                        p[1] = double(cue.uid);
                        p[2] = double(std::uint32_t(cue.anchor));
                        p[3] = std::clamp(double(cue.scale), double(stage_fx::kScaleMin),
                                          double(stage_fx::kScaleMax));
                        p[4] = std::clamp(double(cue.cp1_radius), 0.0, double(stage_fx::kCp1Max));
                        p[5] = double(anim_.fx_draft_track);
                        d.send(EditorAction::SceneAnimFxEdit, double(anim_.drag_index), &p);
                    }
                }
                anim_.drag = DragNone;
                anim_.fx_drag_id = 0;
                anim_.fx_drop_new_track = false;
                anim_.drag_snap_active = false;
            }
            break;
        }
        case DragCutBlend: {
            // The blend diamond: 0.01 s steps (Alt free) inside the strip, at
            // most 5 s; under 0.02 s it snaps to a hard cut. One send on release.
            const double start0 = double(anim_.cut_origin_start);
            const double limit =
                std::min(camera_cuts::kBlendMax, double(anim_.cut_origin_length));
            double draft = std::clamp(snap(time_of(mouse.x)) - start0, 0.0, limit);
            if (draft < 0.02)
                draft = 0.0;
            anim_.cut_blend_draft = float(draft);
            if (anim_.moved)
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (!held) {
                const std::size_t index = std::size_t(std::max(anim_.drag_index, 0));
                const bool same_cut = anim_.drag_index >= 0 && index < cut_count &&
                                      cameras.cuts[index].start == anim_.cut_origin_start;
                if (anim_.moved && same_cut && timing) {
                    const auto& blend = timing->blends[index];
                    const double rounded = std::round(draft * 10000.0) / 10000.0;
                    if (std::abs(rounded - double(blend.blend)) > 1e-5) {
                        CameraPose p{};
                        p[0] = camera_cuts::kCutBlend;
                        p[1] = rounded;
                        p[2] = double(blend.blend > 0 ? blend.ease : 1u);
                        d.send(EditorAction::SceneAnimCut, double(anim_.drag_index), &p);
                    }
                }
                anim_.drag = DragNone;
                anim_.drag_snap_active = false;
            }
            break;
        }
        case DragCutMove:
        case DragCutLeft:
        case DragCutRight: {
            // 0.01 s steps (Alt free, Shift snaps to keys, clips, FX, other
            // cuts and the playhead); a strip never crosses its neighbours.
            const double low = double(anim_.cut_low), high = double(anim_.cut_high);
            const double start0 = double(anim_.cut_origin_start);
            const double length0 = double(anim_.cut_origin_length);
            const double end0 = start0 + length0;
            const double min_len = camera_cuts::kCutMin;
            if (anim_.drag == DragCutMove) {
                const double min_d = low - start0, max_d = std::max(min_d, high - end0);
                const double anchors[2]{start0, end0};
                const double d_shift = snap_delta_to_landmarks(anchors, 2, delta, min_d, max_d,
                                                               8, anim_.drag_index, false);
                const double raw =
                    anim_.drag_snap_active ? start0 + d_shift : snap(start0 + d_shift);
                anim_.cut_draft_start = float(std::clamp(raw, low, std::max(low, high - length0)));
                anim_.cut_draft_length = anim_.cut_origin_length;
            } else if (anim_.drag == DragCutLeft) {
                const double max_start = std::max(low, end0 - min_len);
                const double d_shift = snap_delta_to_landmarks(
                    &start0, 1, delta, low - start0, max_start - start0, 8, anim_.drag_index,
                    false);
                const double raw =
                    anim_.drag_snap_active ? start0 + d_shift : snap(start0 + d_shift);
                const double start = std::clamp(raw, low, max_start);
                anim_.cut_draft_start = float(start);
                anim_.cut_draft_length = float(std::max(min_len, end0 - start));
            } else {
                const double max_end = std::max(start0 + min_len, high);
                const double d_shift = snap_delta_to_landmarks(
                    &end0, 1, delta, start0 + min_len - end0, max_end - end0, 8,
                    anim_.drag_index, false);
                const double raw = anim_.drag_snap_active ? end0 + d_shift : snap(end0 + d_shift);
                anim_.cut_draft_start = anim_.cut_origin_start;
                anim_.cut_draft_length =
                    float(std::clamp(raw, start0 + min_len, max_end) - start0);
            }
            if (!held) {
                const bool same_cut = anim_.drag_index >= 0 &&
                                      std::size_t(anim_.drag_index) < cut_count &&
                                      cameras.cuts[std::size_t(anim_.drag_index)].start ==
                                          anim_.cut_origin_start;
                if (anim_.moved && same_cut) {
                    if (anim_.cut_draft_start != anim_.cut_origin_start ||
                        anim_.cut_draft_length != anim_.cut_origin_length) {
                        CameraPose p{};
                        p[0] = camera_cuts::kCutEdit;
                        p[1] = anim_.cut_draft_start;
                        p[2] = std::max(camera_cuts::kCutMin, double(anim_.cut_draft_length));
                        d.send(EditorAction::SceneAnimCut, double(anim_.drag_index), &p);
                    }
                } else if (!anim_.moved) {
                    send_playhead(std::clamp(time_of(mouse.x), double(anim_.cut_origin_start),
                                             end0));
                    if (anim_.cuts_expanded && lock_on && same_cut) {
                        const auto& cut = cameras.cuts[std::size_t(anim_.drag_index)];
                        cut_thumbs::request(cut_thumbs::key_of(cut.cam_id, double(cut.start)));
                    }
                }
                anim_.drag = DragNone;
                anim_.drag_snap_active = false;
            }
            break;
        }
        case DragPoseKey:
        case DragMoveKey: {
            const int skip_kind = anim_.drag == DragPoseKey ? 2 : 3;
            const double anchor = double(anim_.origin_time);
            const double d_shift = snap_delta_to_landmarks(
                &anchor, 1, delta, -anchor, double(anim::kDurationMax) - anchor, skip_kind,
                anim_.drag_index, false);
            const double raw = anim_.drag_snap_active ? anchor + d_shift : snap(anchor + d_shift);
            anim_.draft_time = float(std::clamp(raw, 0.0, double(anim::kDurationMax)));
            if (!held) {
                const EditorAction action = anim_.drag == DragPoseKey
                                                ? EditorAction::SceneAnimPoseKey
                                                : EditorAction::SceneAnimMoveKey;
                if (anim_.moved) {
                    CameraPose p{};
                    p[0] = 1;
                    p[1] = anim_.draft_time;
                    if (d.send(action, double(anim_.drag_index), &p))
                        start_hold(anim_.drag == DragPoseKey ? 2 : 3, anim_.drag_index,
                                   double(anim_.draft_time));
                } else {
                    // A click selects the key and jumps the playhead to it.
                    send_playhead(anim_.origin_time);
                }
                anim_.drag = DragNone;
                anim_.drag_snap_active = false;
            }
            break;
        }
        case DragGroupMove: {
            // Move every selected strip, FX cue and key together by one shared
            // delta (Shift snaps the group bounds or grabbed item's edges to
            // any unselected landmark across all lanes).
            double anchors[4]{};
            int anchor_count = 0;
            double grp_min = 1e9, grp_max = -1e9;
            for (const auto& it : anim_.multi_sel) {
                grp_min = std::min(grp_min, double(it.origin_start));
                grp_max = std::max(grp_max, double(it.origin_start) + double(it.origin_length));
                if (it.kind == anim_.group_hit_kind && it.index == anim_.group_hit_index) {
                    anchors[anchor_count++] = double(it.origin_start);
                    if (it.origin_length > 0.0f)
                        anchors[anchor_count++] = double(it.origin_start) + double(it.origin_length);
                }
            }
            if (grp_min < 1e8 && anchor_count < 4)
                anchors[anchor_count++] = grp_min;
            if (grp_max > -1e8 && anchor_count < 4 && std::abs(grp_max - grp_min) > 1e-4)
                anchors[anchor_count++] = grp_max;
            const double clamped = std::clamp(delta, anim_.group_min_delta, anim_.group_max_delta);
            const double d_shift = snap_delta_to_landmarks(
                anchors, anchor_count, clamped, anim_.group_min_delta, anim_.group_max_delta, 0,
                -1, true);
            const double final_d =
                anim_.drag_snap_active ? d_shift : (io.KeyAlt ? d_shift : std::round(d_shift * 100.0) / 100.0);
            anim_.group_delta = std::clamp(final_d, anim_.group_min_delta, anim_.group_max_delta);
            if (!held) {
                if (!anim_.moved) {
                    if (anim_.group_toggle_on_click) {
                        remove_from_sel(anim_.group_hit_kind, anim_.group_hit_index);
                    } else if (!anim_.group_shift_added) {
                        std::uint32_t fx_id = 0;
                        if (anim_.group_hit_kind == 5 && fx && anim_.group_hit_index >= 0 &&
                            std::uint32_t(anim_.group_hit_index) < fx_count)
                            fx_id = fx->cues[std::size_t(anim_.group_hit_index)].id;
                        set_single_sel(anim_.group_hit_kind, anim_.group_hit_index, fx_id);
                    }
                } else if (std::abs(anim_.group_delta) > 1e-5) {
                    const double dt = anim_.group_delta;
                    // Order pose & move keys ascending when moving left,
                    // descending when moving right, so sibling keys never
                    // transiently collide in `_no_twins`.
                    std::vector<AnimDock::AnimSelItem> ordered = anim_.multi_sel;
                    std::sort(ordered.begin(), ordered.end(),
                              [&](const AnimDock::AnimSelItem& a, const AnimDock::AnimSelItem& b) {
                                  if (a.kind != b.kind)
                                      return a.kind < b.kind;
                                  return dt < 0.0 ? a.origin_start < b.origin_start
                                                  : a.origin_start > b.origin_start;
                              });
                    for (const auto& it : ordered) {
                        if (it.kind == 1 && timeline && it.index >= 0 &&
                            std::size_t(it.index) < timeline->strips.size()) {
                            const auto& st = timeline->strips[std::size_t(it.index)];
                            const double ns = std::clamp(
                                double(it.origin_start) + dt, 0.0,
                                double(anim::kDurationMax) - double(st.length));
                            CameraPose p{};
                            p[0] = 1;
                            p[1] = ns;
                            p[2] = st.length;
                            p[3] = st.trim_in;
                            p[4] = st.speed;
                            p[5] = anim::pack_strip_flags(st.loop, st.in_place, st.mask,
                                                          st.additive, st.weight);
                            d.send(EditorAction::SceneAnimClip, double(it.index), &p);
                        } else if (it.kind == 2 && timeline && it.index >= 0 &&
                                   std::size_t(it.index) < timeline->poses.size()) {
                            CameraPose p{};
                            p[0] = 1;
                            p[1] = std::clamp(double(it.origin_start) + dt, 0.0,
                                              double(anim::kDurationMax));
                            d.send(EditorAction::SceneAnimPoseKey, double(it.index), &p);
                        } else if (it.kind == 3 && timeline && it.index >= 0 &&
                                   std::size_t(it.index) < timeline->moves.size()) {
                            CameraPose p{};
                            p[0] = 1;
                            p[1] = std::clamp(double(it.origin_start) + dt, 0.0,
                                              double(anim::kDurationMax));
                            d.send(EditorAction::SceneAnimMoveKey, double(it.index), &p);
                        } else if (it.kind == 5 && fx && it.index >= 0 &&
                                   std::uint32_t(it.index) < fx_count &&
                                   fx->cues[std::size_t(it.index)].id == it.fx_id) {
                            CameraPose p{};
                            p[0] = stage_fx::kEditMove;
                            p[1] = std::clamp(double(it.origin_start) + dt, 0.0,
                                              double(stage_fx::kStartMax));
                            p[2] = it.origin_length;
                            d.send(EditorAction::SceneAnimFxEdit, double(it.index), &p);
                        }
                    }
                }
                anim_.drag = DragNone;
                anim_.group_delta = 0.0;
                anim_.group_toggle_on_click = false;
                anim_.group_shift_added = false;
                anim_.drag_snap_active = false;
            }
            break;
        }
        case DragMarquee: {
            anim_.marquee_end = ImVec2(std::clamp(mouse_x, kTrackX, track_end),
                                       std::clamp(mouse_y, kLanesY, lanes_bottom));
            const float mdx = std::abs(anim_.marquee_end.x - anim_.marquee_start.x);
            const float mdy = std::abs(anim_.marquee_end.y - anim_.marquee_start.y);
            if (!anim_.marquee_active && (mdx >= 4.0f || mdy >= 4.0f))
                anim_.marquee_active = true;
            if (anim_.marquee_active) {
                const float rx0 = std::min(anim_.marquee_start.x, anim_.marquee_end.x);
                const float rx1 = std::max(anim_.marquee_start.x, anim_.marquee_end.x);
                const float ry0 = std::min(anim_.marquee_start.y, anim_.marquee_end.y);
                const float ry1 = std::max(anim_.marquee_start.y, anim_.marquee_end.y);
                anim_.multi_sel = anim_.marquee_additive ? anim_.marquee_base
                                                         : std::vector<AnimDock::AnimSelItem>{};
                auto hit_box = [&](float x0, float y0, float x1, float y1) {
                    return x1 >= rx0 && x0 <= rx1 && y1 >= ry0 && y0 <= ry1;
                };
                for (const Lane& lane : lanes) {
                    if (lane_is_locked(lane))
                        continue;
                    const float ly0 = lane_top(lane), ly1 = ly0 + lane.h;
                    if (ly1 < ry0 || ly0 > ry1)
                        continue;
                    if (lane.kind == LaneClip && timeline) {
                        for (std::size_t i = 0; i < timeline->strips.size(); ++i) {
                            const auto& st = timeline->strips[i];
                            if (st.uid != lane.uid)
                                continue;
                            if (hit_box(x_of(st.start), ly0 + 2, x_of(st.end()), ly1 - 2))
                                add_to_sel(1, int(i));
                        }
                    } else if (lane.kind == LanePose && timeline) {
                        const float cy = (ly0 + ly1) * .5f;
                        for (std::size_t i = 0; i < timeline->poses.size(); ++i) {
                            const auto& pk = timeline->poses[i];
                            if (pk.uid != lane.uid)
                                continue;
                            const float kx = x_of(pk.time);
                            if (hit_box(kx - kDiamond, cy - kDiamond, kx + kDiamond, cy + kDiamond))
                                add_to_sel(2, int(i));
                        }
                    } else if (lane.kind == LaneMove && timeline) {
                        const float cy = (ly0 + ly1) * .5f;
                        for (std::size_t i = 0; i < timeline->moves.size(); ++i) {
                            const auto& mk = timeline->moves[i];
                            if (mk.uid != lane.uid)
                                continue;
                            const float kx = x_of(mk.time);
                            if (hit_box(kx - kDiamond, cy - kDiamond, kx + kDiamond, cy + kDiamond))
                                add_to_sel(3, int(i));
                        }
                    } else if (lane.kind == LaneFx && fx_count) {
                        for (std::uint32_t i = 0; i < fx_count; ++i) {
                            const auto& cue = fx->cues[i];
                            if (fx_lane_uid(cue) != lane.uid || int(cue.track) != lane.fx_track)
                                continue;
                            const float fx0 = x_of(cue.start);
                            const float fx1 = std::max(fx0 + kFxMinWidth, x_of(cue.end()));
                            if (hit_box(fx0, ly0 + 1, fx1, ly1 - 1))
                                add_to_sel(5, int(i), cue.id);
                        }
                    }
                }
                sync_primary_from_multi();
            }
            if (!held) {
                if (!anim_.marquee_active) {
                    if (!anim_.marquee_additive)
                        clear_sel();
                    send_playhead(std::clamp(time_of(mouse.x), 0.0, double(duration)));
                }
                anim_.drag = DragNone;
                anim_.marquee_active = false;
            }
            break;
        }
        case DragLoopIn: {
            const double min_in = 0.0;
            const double max_in = std::max(0.0, anim_.loop_origin_out - loop_min_span);
            const double anchor = anim_.loop_origin_in;
            const double d_shift = snap_delta_to_landmarks(&anchor, 1, delta, min_in - anchor,
                                                           max_in - anchor, 0, -1, false);
            const double raw = anim_.drag_snap_active ? anchor + d_shift : snap(anchor + d_shift);
            anim_.loop_in = std::clamp(raw, min_in, max_in);
            anim_.loop_out = anim_.loop_origin_out;
            eff_loop_in = anim_.loop_in;
            eff_loop_out = anim_.loop_out;
            sr::set_anim_loop_range(loop, eff_loop_in, eff_loop_out);
            if (!held)
                anim_.drag = DragNone;
            break;
        }
        case DragLoopOut: {
            const double min_out = std::min(double(duration), anim_.loop_origin_in + loop_min_span);
            const double max_out = double(duration);
            const double anchor = anim_.loop_origin_out;
            const double d_shift = snap_delta_to_landmarks(&anchor, 1, delta, min_out - anchor,
                                                           max_out - anchor, 0, -1, false);
            const double raw = anim_.drag_snap_active ? anchor + d_shift : snap(anchor + d_shift);
            anim_.loop_in = anim_.loop_origin_in;
            anim_.loop_out = std::clamp(raw, min_out, max_out);
            eff_loop_in = anim_.loop_in;
            eff_loop_out = anim_.loop_out;
            sr::set_anim_loop_range(loop, eff_loop_in, eff_loop_out);
            if (!held)
                anim_.drag = DragNone;
            break;
        }
        case DragMarker: {
            // Retime a marker pin: 0.01 s steps (Alt free, Shift snaps to
            // keys, clips, cuts, beats and the playhead), inside 0 .. duration.
            // A click without a drag jumps the playhead to the marker instead.
            const double limit = std::min(double(duration), kAnimAudioTimeLimit);
            const double anchor = std::clamp(anim_.marker_origin, 0.0, limit);
            const double d_shift = snap_delta_to_landmarks(&anchor, 1, delta, -anchor,
                                                           limit - anchor, 0, -1, false);
            const double raw = anim_.drag_snap_active ? anchor + d_shift : snap(anchor + d_shift);
            anim_.marker_draft = anim_.moved ? std::clamp(raw, 0.0, limit) : anim_.marker_origin;
            if (!anim_.moved)
                anim_.drag_snap_active = false;
            if (!held) {
                const int index = anim_.marker_drag_index;
                if (!anim_.moved) {
                    send_playhead(anim_.marker_origin);
                } else if (index >= 0 && unsigned(index) < marker_count &&
                           std::abs(anim_.marker_draft - anim_.marker_origin) > 1e-6) {
                    CameraPose p{};
                    p[0] = double(kAnimAudioMoveMarker);
                    p[1] = double(index);
                    p[2] = std::round(std::clamp(anim_.marker_draft, 0.0, kAnimAudioTimeLimit) *
                                      10000.0) /
                           10000.0;
                    if (d.send(EditorAction::SceneAnimAudio, 0.0, &p)) {
                        // Hold the dropped time until the desktop republishes
                        // the markers (at most a second), so the pin never
                        // snaps back for a frame.
                        anim_.marker_pending_index = index;
                        anim_.marker_pending_time = p[2];
                        anim_.marker_pending_seq = audio->sequence;
                        anim_.marker_pending_until = ImGui::GetTime() + 1.0;
                    }
                }
                anim_.drag = DragNone;
                anim_.marker_drag_index = -1;
                anim_.drag_snap_active = false;
            }
            break;
        }
        case DragLoopMove: {
            const double span = std::max(loop_min_span, anim_.loop_origin_out - anim_.loop_origin_in);
            const double min_d = -anim_.loop_origin_in;
            const double max_d = double(duration) - anim_.loop_origin_out;
            const double anchors[2]{anim_.loop_origin_in, anim_.loop_origin_out};
            const double d_shift =
                snap_delta_to_landmarks(anchors, 2, delta, min_d, max_d, 0, -1, false);
            const double new_in = std::clamp(
                anim_.drag_snap_active ? anim_.loop_origin_in + d_shift
                                       : snap(anim_.loop_origin_in + d_shift),
                0.0, std::max(0.0, double(duration) - span));
            anim_.loop_in = new_in;
            anim_.loop_out = std::min(double(duration), new_in + span);
            eff_loop_in = anim_.loop_in;
            eff_loop_out = anim_.loop_out;
            sr::set_anim_loop_range(loop, eff_loop_in, eff_loop_out);
            if (!held)
                anim_.drag = DragNone;
            break;
        }
        default:
            break;
        }
    }
    // Right click (released without a drag): easing for a key, loop / in
    // place for a strip.
    if (anim_.pan_button >= 0 && !ImGui::IsMouseDown(anim_.pan_button)) {
        const int kind = anim_.pan_hit_kind;
        const bool allowed = kind == 4   ? camera_editable
                             : kind == 5 ? editable && state.owner == EditorOwner::Panel
                             : kind == 7 || kind == 8 || kind == 9 || kind == 10 || kind == 11 ||
                                     kind == 12
                                 ? editable
                                 : gestures;
        if (anim_.pan_button == 1 && !anim_.pan_active && allowed && kind == 6 && fx &&
            anim_.pan_hit_index >= 0 && std::uint32_t(anim_.pan_hit_index) < fx_count) {
            // An FX strip: attach / detach, anchor, scale, CP1 and delete.
            const auto& cue = fx->cues[std::size_t(anim_.pan_hit_index)];
            set_single_sel(5, anim_.pan_hit_index, cue.id);
            anim_.fx_menu_index = anim_.pan_hit_index;
            anim_.fx_menu_id = cue.id;
            anim_.fx_menu_sequence = fx->sequence;
            anim_.fx_menu_scale = cue.scale;
            anim_.fx_menu_cp1 = cue.cp1_radius;
            for (int axis = 0; axis < 3; ++axis) {
                anim_.fx_menu_offset[axis] = cue.position[axis];
                anim_.fx_menu_angles[axis] = cue.angles[axis];
            }
            anim_.fx_menu_placing = false;
            ImGui::OpenPopup("##anim-fx-menu");
        } else if (anim_.pan_button == 1 && !anim_.pan_active && allowed && kind > 0 &&
                   kind != 6) {
            if (kind != 5 && kind != 7 && kind != 9 && kind != 10 && kind != 11 && kind != 12) {
                set_single_sel(kind, anim_.pan_hit_index);
                if (kind == 4)
                    anim_.sel_camera_time = anim_.pan_hit_time;
            }
            anim_.menu_kind = kind;
            anim_.menu_index = anim_.pan_hit_index;
            anim_.menu_time = anim_.pan_hit_time;
            ImGui::OpenPopup("##anim-menu");
        }
        anim_.pan_button = -1;
        anim_.pan_active = false;
    }
    auto popup_header = [](const char* text) {
        ImGui::PushFont(k::fonts::Get(k::Role::BodyMedium));
        ImGui::TextColored(t::text_primary, "%s", text);
        ImGui::PopFont();
    };
    auto popup_section = [](const char* text) {
        ImGui::PushFont(k::fonts::Get(k::Role::Chip));
        ImGui::TextColored(t::text_muted, "%s", text);
        ImGui::PopFont();
    };
    auto kara_menu_item = [&](const char* label, bool selected = false, bool enabled = true) {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float row_h = ImGui::GetTextLineHeight();
        const float row_w = std::max(ImGui::GetContentRegionAvail().x, 40.0f * s);
        const bool hov = enabled && ImGui::IsWindowHovered() &&
                         ImGui::IsMouseHoveringRect(
                             ImVec2(p0.x - 4.0f * s, p0.y - 2.0f * s),
                             ImVec2(p0.x + row_w + 4.0f * s, p0.y + row_h + 2.0f * s));
        const ImVec4 col = !enabled  ? t::text_dim
                           : hov     ? t::text_primary
                           : selected ? t::text_primary
                                      : t::text_muted;
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        const bool clicked = ImGui::MenuItem(label, nullptr, selected, enabled);
        ImGui::PopStyleColor();
        if (hov)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        return clicked;
    };
    // A checkmark row with an optional right-aligned shortcut ("Shift+M").
    auto kara_menu_check = [&](const char* label, const char* shortcut, bool checked,
                               bool enabled = true) {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float row_h = ImGui::GetTextLineHeight();
        const float row_w = std::max(ImGui::GetContentRegionAvail().x, 40.0f * s);
        const bool hov = enabled && ImGui::IsWindowHovered() &&
                         ImGui::IsMouseHoveringRect(
                             ImVec2(p0.x - 4.0f * s, p0.y - 2.0f * s),
                             ImVec2(p0.x + row_w + 4.0f * s, p0.y + row_h + 2.0f * s));
        const ImVec4 col = !enabled ? t::text_dim
                           : hov    ? t::text_primary
                           : checked ? t::text_primary
                                     : t::text_muted;
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, enabled ? t::text_dim : t::text_dim);
        const bool clicked = ImGui::MenuItem(label, shortcut, checked, enabled);
        ImGui::PopStyleColor(2);
        if (hov)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        return clicked;
    };
    auto kara_menu_toggle = [&](const char* label, bool* p_selected, bool enabled = true) {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float row_h = ImGui::GetTextLineHeight();
        const float row_w = std::max(ImGui::GetContentRegionAvail().x, 40.0f * s);
        const bool hov = enabled && ImGui::IsWindowHovered() &&
                         ImGui::IsMouseHoveringRect(
                             ImVec2(p0.x - 4.0f * s, p0.y - 2.0f * s),
                             ImVec2(p0.x + row_w + 4.0f * s, p0.y + row_h + 2.0f * s));
        const ImVec4 col = !enabled                      ? t::text_dim
                           : hov                         ? t::text_primary
                           : (p_selected && *p_selected) ? t::text_primary
                                                         : t::text_muted;
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        const bool clicked = ImGui::MenuItem(label, nullptr, p_selected, enabled);
        ImGui::PopStyleColor();
        if (hov)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        return clicked;
    };
    auto kara_begin_menu = [&](const char* label, bool enabled = true) {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float row_h = ImGui::GetTextLineHeight();
        const float row_w = std::max(ImGui::GetContentRegionAvail().x, 40.0f * s);
        const bool hov = enabled && ImGui::IsWindowHovered() &&
                         ImGui::IsMouseHoveringRect(
                             ImVec2(p0.x - 4.0f * s, p0.y - 2.0f * s),
                             ImVec2(p0.x + row_w + 4.0f * s, p0.y + row_h + 2.0f * s));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              !enabled ? t::text_dim : hov ? t::text_primary : t::text_muted);
        const bool open = ImGui::BeginMenu(label, enabled);
        ImGui::PopStyleColor();
        if (hov)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (open)
            ImGui::SetWindowFontScale(
                k::ExactWindowFontScale(k::fonts::Get(k::Role::Body), 12.0f * s));
        return open;
    };
    const float popup_font_scale =
        k::ExactWindowFontScale(k::fonts::Get(k::Role::Body), 12.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * s, 8 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10 * s, 6 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 6 * s);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4 * s);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, std::max(1.0f, s));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, t::bg_field_soft);
    ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
    ImGui::PushStyleColor(ImGuiCol_Text, t::text_primary);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, t::text_muted);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, t::button_default);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, t::button_hover);
    ImGui::PushStyleColor(ImGuiCol_Separator, t::border_soft);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, t::bg_field);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, t::button_hover);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, t::button_pressed);
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, t::Rgb(0x8B8B93));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, t::text_primary);
    if (ImGui::BeginPopup("##anim-menu")) {
        ImGui::SetWindowFontScale(popup_font_scale);
        if (!editable)
            ImGui::CloseCurrentPopup();
        const bool strip_menu = editable && anim_.menu_kind == 1 && timeline &&
                                anim_.menu_index >= 0 &&
                                anim_.menu_index < int(timeline->strips.size());
        const bool key_menu =
            editable && (anim_.menu_kind == 2 || anim_.menu_kind == 3) && timeline &&
            anim_.menu_index >= 0 &&
            anim_.menu_index < int(anim_.menu_kind == 2 ? timeline->poses.size()
                                                         : timeline->moves.size());
        const EditorAction key_action = anim_.menu_kind == 2 ? EditorAction::SceneAnimPoseKey
                                                             : EditorAction::SceneAnimMoveKey;
        const bool camera_key_menu =
            camera_editable && anim_.menu_kind == 4 && anim_.menu_index >= 0 &&
            std::size_t(anim_.menu_index) < camera_count &&
            std::abs(graph->graph_keys()[std::size_t(anim_.menu_index)].time - anim_.menu_time) <=
                1e-6;
        const bool camera_lane_menu = editable && anim_.menu_kind == 5;
        const bool cut_menu = editable && anim_.menu_kind == 8 && anim_.menu_index >= 0 &&
                              std::size_t(anim_.menu_index) < cut_count;
        const bool cut_lane_menu = editable && anim_.menu_kind == 9;
        const bool fx_lane_menu = editable && anim_.menu_kind == 7;
        const bool clip_lane_menu = editable && anim_.menu_kind == 10 && anim_.fx_lane_menu_uid;
        const bool obj_header_menu = editable && anim_.menu_kind == 11 && anim_.obj_menu_uid != 0;
        const bool ruler_menu = editable && anim_.menu_kind == 12;
        const double menu_at = std::clamp(anim_.menu_time, 0.0, double(duration));
        // Add FX on a character's own FX track at `time`: the track lane shows
        // at once, then Browse FX places the pick there.
        auto add_fx_for = [&](std::uint32_t uid, double time) {
            request_fx_tracks(uid, std::max(1, fx_track_count(uid, 0)));
            send_playhead(time);
            anim_.fx_add_override = true;
            anim_.fx_add_uid = uid;
            anim_.fx_add_track = 0;
            anim_.fx_add_time = time;
            open_fx_browser();
        };
        auto open_curves_for = [&](std::uint32_t target_uid, int source) {
            if (!target_uid || !scene || (source != 1 && source != 2))
                return;
            int found_idx = -1;
            for (unsigned i = 0; i < scene_count; ++i) {
                if (scene->items[i].uid == target_uid) {
                    found_idx = int(i);
                    break;
                }
            }
            if (found_idx < 0)
                return;
            if (unsigned(found_idx) != sandbox_selection())
                d.send(EditorAction::SceneSandboxSelect, double(found_idx));
            curve_target_uid_ = target_uid;
            curve_target_source_ = source;
            curve_target_until_ = ImGui::GetTime() + 0.6;
            set_dock_mode(2);
            if (unsigned(found_idx) == sandbox_selection())
                curve_source_ = source;
        };
        if (camera_key_menu) {
            const int index = anim_.menu_index;
            const double key_time = graph->graph_keys()[std::size_t(index)].time;
            char title[48];
            std::snprintf(title, sizeof(title), "Camera %02d \xC2\xB7 %.2f s", index + 1, key_time);
            popup_header(title);
            ImGui::Separator();
            if (kara_menu_item("View camera")) {
                d.send(EditorAction::SelectView, double(index));
                send_playhead(key_time);
            }
            // Select exactly this camera (ordered before the Replace in the
            // event ring; pose[2] == 1 ties the following Replace to it so a
            // stale selection aborts the Replace), then replace it with the
            // live view.
            if (kara_menu_item("Replace with current view") &&
                camera_request(EditorAction::SelectCamera, index, 0.0, 1.0))
                d.send(EditorAction::Replace);
            ImGui::Separator();
            if (kara_menu_item("Delete camera") &&
                camera_request(EditorAction::DeleteCamera, index)) {
                anim_.sel_kind = 0;
                anim_.sel_index = -1;
            }
        } else if (cut_menu) {
            const int index = anim_.menu_index;
            const auto& cut = cameras.cuts[std::size_t(index)];
            const shot_timing::Blend cut_blend =
                timing ? timing->blends[std::size_t(index)] : shot_timing::Blend{};
            char title[96];
            if (cut_blend.blend > 0)
                std::snprintf(title, sizeof(title), "%s \xC2\xB7 %.2f - %.2f s \xC2\xB7 blend %.2f s",
                              cameras.name(cut.cam_id), double(cut.start), cut.end(),
                              double(cut_blend.blend));
            else
                std::snprintf(title, sizeof(title), "%s \xC2\xB7 %.2f - %.2f s",
                              cameras.name(cut.cam_id), double(cut.start), cut.end());
            popup_header(title);
            ImGui::Separator();
            if (kara_begin_menu("Switch camera")) {
                for (std::uint32_t id = 0; id < camera_cuts::kMaxCameras; ++id) {
                    if (!cameras.has(id))
                        continue;
                    if (kara_menu_item(cameras.name(id), cut.cam_id == id) &&
                        cut.cam_id != id) {
                        CameraPose p{};
                        p[0] = camera_cuts::kCutSwitch;
                        p[1] = double(id);
                        d.send(EditorAction::SceneAnimCut, double(index), &p);
                    }
                }
                ImGui::EndMenu();
            }
            // The cut's incoming blend: a duration preset (a preset longer than
            // the strip is disabled) and its ease (disabled on a hard cut).
            if (kara_begin_menu("Blend", timing != nullptr && blend_editable)) {
                auto send_blend = [&](double seconds, std::uint32_t ease) {
                    CameraPose p{};
                    p[0] = camera_cuts::kCutBlend;
                    p[1] = std::round(seconds * 10000.0) / 10000.0;
                    p[2] = double(ease);
                    d.send(EditorAction::SceneAnimCut, double(index), &p);
                };
                const double current = double(cut_blend.blend);
                const std::uint32_t ease = current > 0 ? cut_blend.ease : 1u;
                if (kara_menu_item("Hard cut", current <= 0.005) && current > 0)
                    send_blend(0.0, cut_blend.ease);
                static constexpr struct {
                    const char* label;
                    double seconds;
                } kPresets[] = {{"0.25 s", .25}, {"0.5 s", .5}, {"1.0 s", 1.0}, {"2.0 s", 2.0}};
                for (const auto& preset : kPresets) {
                    const bool on = std::abs(current - preset.seconds) < 0.005;
                    if (kara_menu_item(preset.label, on,
                                       preset.seconds <= double(cut.duration) + 1e-6) &&
                        !on)
                        send_blend(preset.seconds, ease);
                }
                ImGui::Separator();
                static constexpr const char* kEaseNames[camera_cuts::kBlendEases] = {
                    "Linear", "Smooth", "Ease in", "Ease out"};
                for (std::uint32_t id = 0; id < camera_cuts::kBlendEases; ++id) {
                    bool on = current > 0 && cut_blend.ease == id;
                    if (kara_menu_toggle(kEaseNames[id], &on, current > 0) &&
                        cut_blend.ease != id)
                        send_blend(current, id);
                }
                ImGui::EndMenu();
            }
            const bool can_split = now >= double(cut.start) + camera_cuts::kCutMin &&
                                   now <= cut.end() - camera_cuts::kCutMin &&
                                   cut_count < camera_cuts::kMaxCuts;
            if (kara_menu_item("Split cut at playhead", false, can_split)) {
                CameraPose p{};
                p[0] = camera_cuts::kCutSplit;
                p[1] = std::round(now * 10000.0) / 10000.0;
                d.send(EditorAction::SceneAnimCut, double(index), &p);
            }
            ImGui::Separator();
            if (kara_menu_item("Delete cut")) {
                CameraPose p{};
                p[0] = camera_cuts::kCutDelete;
                d.send(EditorAction::SceneAnimCut, double(index), &p);
                clear_sel();
            }
        } else if (cut_lane_menu) {
            double low = 0.0, high = 0.0;
            cameras.free_span(anim_.menu_time, low, high);
            const double length =
                std::min({high - anim_.menu_time, 3.0,
                          std::max(double(duration) - anim_.menu_time, 0.5)});
            char label[64];
            std::snprintf(label, sizeof(label), "+ Cut here (%.2f s)", anim_.menu_time);
            const bool room = length >= camera_cuts::kCutMin && cut_count < camera_cuts::kMaxCuts;
            if (kara_begin_menu(label, room)) {
                for (std::uint32_t id = 0; id < camera_cuts::kMaxCameras; ++id) {
                    if (!cameras.has(id))
                        continue;
                    if (kara_menu_item(cameras.name(id), id == cameras.active)) {
                        CameraPose p{};
                        p[0] = camera_cuts::kCutAdd;
                        p[1] = std::round(anim_.menu_time * 10000.0) / 10000.0;
                        p[2] = std::round(length * 10000.0) / 10000.0;
                        d.send(EditorAction::SceneAnimCut, double(id), &p);
                    }
                }
                ImGui::EndMenu();
            }
        } else if (camera_lane_menu) {
            // Stage + Anim captures at the clicked time; elsewhere a capture
            // keeps its own timing (replay moment or the next segment).
            const bool at_time = state.stage && has_tracks;
            char label[64];
            if (at_time)
                std::snprintf(label, sizeof(label), "Capture camera here (%.2f s)", anim_.menu_time);
            else
                std::snprintf(label, sizeof(label), "Capture camera");
            if (kara_menu_item(label)) {
                if (at_time)
                    send_playhead(anim_.menu_time);
                d.send(EditorAction::Capture);
            }
        } else if (clip_lane_menu) {
            const std::uint32_t uid = anim_.fx_lane_menu_uid;
            char label[64];
            std::snprintf(label, sizeof(label), "Add FX here (%.2f s)...", menu_at);
            if (kara_menu_item(label, false, fx_count < stage_fx::kMaxCues))
                add_fx_for(uid, menu_at);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                k::ShowTooltip(kAddFxHereTip);
            const int cur_tracks = fx_track_count(uid, 0);
            if (cur_tracks <= int(stage_fx::kTrackMax)) {
                char add_tr[48];
                std::snprintf(add_tr, sizeof(add_tr), "Add FX track (FX %d)", cur_tracks + 1);
                if (kara_menu_item(add_tr))
                    request_fx_tracks(uid, cur_tracks + 1);
            }
            char muzzle[64];
            std::snprintf(muzzle, sizeof(muzzle), "+ Muzzle flash (%.2f s)", menu_at);
            if (kara_menu_item(muzzle, false, fx_count < stage_fx::kMaxCues)) {
                request_fx_tracks(uid, std::max(1, fx_track_count(uid, 0)));
                send_muzzle_flash(uid, menu_at);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                k::ShowTooltip(kMuzzleFlashTip);
        } else if (fx_lane_menu) {
            char label[64];
            std::snprintf(label, sizeof(label), "Add FX here (%.2f s)", anim_.menu_time);
            if (kara_menu_item(label)) {
                send_playhead(anim_.menu_time);
                anim_.fx_add_override = true;
                anim_.fx_add_uid = anim_.fx_lane_menu_uid;
                anim_.fx_add_track = anim_.fx_lane_menu_track;
                anim_.fx_add_time = anim_.menu_time;
                open_fx_browser();
            }
            const auto* lane_owner =
                anim_.fx_lane_menu_uid && scene ? scene->find(anim_.fx_lane_menu_uid) : nullptr;
            if (lane_owner && lane_owner->rig()) {
                char muzzle[64];
                std::snprintf(muzzle, sizeof(muzzle), "+ Muzzle flash (%.2f s)", anim_.menu_time);
                if (kara_menu_item(muzzle, false, fx_count < stage_fx::kMaxCues))
                    send_muzzle_flash(lane_owner->uid, anim_.menu_time);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    k::ShowTooltip(kMuzzleFlashTip);
            }
            const int cur_tracks =
                fx_track_count(anim_.fx_lane_menu_uid, anim_.fx_lane_menu_uid ? 1 : 1);
            if (cur_tracks <= int(stage_fx::kTrackMax)) {
                char add_tr[48];
                std::snprintf(add_tr, sizeof(add_tr), "Add FX track (FX %d)", cur_tracks + 1);
                if (kara_menu_item(add_tr))
                    request_fx_tracks(anim_.fx_lane_menu_uid, cur_tracks + 1);
            }
        } else if (key_menu) {
            std::vector<AnimDock::AnimSelItem> batch_keys;
            bool menu_in_multi = false;
            for (const auto& it : anim_.multi_sel) {
                if ((it.kind == 2 || it.kind == 3) && item_valid(it.kind, it.index, it.fx_id)) {
                    batch_keys.push_back(it);
                    if (it.kind == anim_.menu_kind && it.index == anim_.menu_index)
                        menu_in_multi = true;
                }
            }
            if (!menu_in_multi || batch_keys.size() < 2) {
                batch_keys.clear();
                batch_keys.push_back({anim_.menu_kind, anim_.menu_index, 0, 0.f, 0.f});
            }
            const bool multi_keys = batch_keys.size() > 1;
            auto stage_keys = [&]() {
                CameraPose begin{};
                if (!d.send(EditorAction::SceneAnimClipboard, double(kAnimClipBegin), &begin))
                    return false;
                for (int kind : {2, 3}) {
                    std::vector<int> indices;
                    for (const auto& it : batch_keys)
                        if (it.kind == kind && it.index >= 0)
                            indices.push_back(it.index);
                    std::sort(indices.begin(), indices.end());
                    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
                    std::size_t at = 0;
                    while (at < indices.size()) {
                        const std::uint32_t base =
                            std::uint32_t(indices[at]) / kAnimClipChunk * kAnimClipChunk;
                        std::uint64_t masks[5]{};
                        while (at < indices.size() &&
                               std::uint32_t(indices[at]) < base + kAnimClipChunk) {
                            const std::uint32_t local = std::uint32_t(indices[at]) - base;
                            masks[local / kAnimClipMaskBits] |=
                                std::uint64_t(1) << (local % kAnimClipMaskBits);
                            ++at;
                        }
                        CameraPose p{};
                        p[0] = double(kind);
                        p[1] = double(base);
                        for (int j = 0; j < 5; ++j)
                            p[2 + j] = double(masks[j]);
                        if (!d.send(EditorAction::SceneAnimClipboard, double(kAnimClipStage), &p))
                            return false;
                    }
                }
                return true;
            };
            if (multi_keys) {
                char hdr[48];
                std::snprintf(hdr, sizeof(hdr), "%zu keys selected", batch_keys.size());
                popup_header(hdr);
                ImGui::Separator();
            }
            const anim::Easing current =
                anim_.menu_kind == 2 ? timeline->poses[std::size_t(anim_.menu_index)].easing
                                     : timeline->moves[std::size_t(anim_.menu_index)].easing;
            static constexpr anim::Easing order[]{anim::Easing::Smooth, anim::Easing::Linear,
                                                  anim::Easing::Step};
            for (anim::Easing easing : order) {
                const bool checked = !multi_keys && current == easing;
                if (kara_menu_item(anim::kEasingLabels[std::size_t(easing)], checked)) {
                    if (multi_keys) {
                        if (stage_keys()) {
                            CameraPose p{};
                            p[0] = double(easing);
                            d.send(EditorAction::SceneAnimClipboard, double(kAnimClipBatchEasing),
                                   &p);
                        }
                    } else {
                        CameraPose p{};
                        p[0] = 2;
                        p[1] = double(easing);
                        d.send(key_action, double(anim_.menu_index), &p);
                    }
                }
            }
            if (!multi_keys) {
                const std::uint32_t key_uid =
                    anim_.menu_kind == 2 ? timeline->poses[std::size_t(anim_.menu_index)].uid
                                         : timeline->moves[std::size_t(anim_.menu_index)].uid;
                const char* curve_lbl =
                    anim_.menu_kind == 2 ? "Edit Face curves" : "Edit Move curves";
                ImGui::Separator();
                if (kara_menu_item(curve_lbl))
                    open_curves_for(key_uid, anim_.menu_kind == 2 ? 2 : 1);
            }
            if (multi_keys) {
                double t_min = 1e9, t_max = -1e9;
                bool can_space_even = false;
                for (const auto& it : batch_keys) {
                    const double kt =
                        it.kind == 2 ? double(timeline->poses[std::size_t(it.index)].time)
                                     : double(timeline->moves[std::size_t(it.index)].time);
                    t_min = std::min(t_min, kt);
                    t_max = std::max(t_max, kt);
                    const std::uint32_t uid =
                        it.kind == 2 ? timeline->poses[std::size_t(it.index)].uid
                                     : timeline->moves[std::size_t(it.index)].uid;
                    int same_track = 0;
                    for (const auto& other : batch_keys) {
                        if (other.kind != it.kind)
                            continue;
                        const std::uint32_t ouid =
                            other.kind == 2 ? timeline->poses[std::size_t(other.index)].uid
                                            : timeline->moves[std::size_t(other.index)].uid;
                        if (ouid == uid)
                            ++same_track;
                    }
                    if (same_track >= 3)
                        can_space_even = true;
                }
                if (t_max - t_min > 1e-3 && kara_begin_menu("Timing")) {
                    if (kara_menu_item("Reverse timing")) {
                        if (stage_keys()) {
                            CameraPose none{};
                            d.send(EditorAction::SceneAnimClipboard, double(kAnimClipReverse),
                                   &none);
                        }
                    }
                    if (kara_menu_item("Space evenly", false, can_space_even)) {
                        if (stage_keys()) {
                            CameraPose none{};
                            d.send(EditorAction::SceneAnimClipboard, double(kAnimClipSpaceEven),
                                   &none);
                        }
                    }
                    ImGui::Separator();
                    static constexpr struct {
                        const char* label;
                        double factor;
                    } kScales[] = {
                        {"Scale 0.5x (faster)", 0.5},
                        {"Scale 0.75x", 0.75},
                        {"Scale 1.5x", 1.5},
                        {"Scale 2.0x (slower)", 2.0},
                    };
                    for (const auto& sc : kScales) {
                        if (kara_menu_item(sc.label)) {
                            if (stage_keys()) {
                                CameraPose p{};
                                p[0] = sc.factor;
                                d.send(EditorAction::SceneAnimClipboard, double(kAnimClipScale),
                                       &p);
                            }
                        }
                    }
                    ImGui::EndMenu();
                }
            }
            ImGui::Separator();
            char del_label[40];
            if (multi_keys)
                std::snprintf(del_label, sizeof(del_label), "Delete %zu keys", batch_keys.size());
            else
                std::snprintf(del_label, sizeof(del_label), "Delete");
            if (kara_menu_item(del_label)) {
                if (multi_keys) {
                    std::vector<int> del_poses, del_moves;
                    for (const auto& it : batch_keys) {
                        if (it.kind == 2)
                            del_poses.push_back(it.index);
                        else if (it.kind == 3)
                            del_moves.push_back(it.index);
                    }
                    auto send_desc_keys = [&](std::vector<int>& idxs, EditorAction act) {
                        std::sort(idxs.begin(), idxs.end(), std::greater<int>());
                        idxs.erase(std::unique(idxs.begin(), idxs.end()), idxs.end());
                        for (int idx : idxs) {
                            CameraPose p{};
                            p[0] = 3;
                            d.send(act, double(idx), &p);
                        }
                    };
                    send_desc_keys(del_poses, EditorAction::SceneAnimPoseKey);
                    send_desc_keys(del_moves, EditorAction::SceneAnimMoveKey);
                } else {
                    CameraPose p{};
                    p[0] = 3;
                    d.send(key_action, double(anim_.menu_index), &p);
                }
                clear_sel();
            }
        } else if (strip_menu) {
            const auto& strip = timeline->strips[std::size_t(anim_.menu_index)];
            // Kara Replay Bar v5: 9-swatch clip colour picker (No colour + 8 MC colours).
            {
                static const ImVec4 kMenuSwatches[9]{
                    t::Rgb(0x29292D), t::Rgb(0x42C572), t::Rgb(0x38B2B8),
                    t::Rgb(0x4C8DF6), t::Rgb(0x9B7BF4), t::Rgb(0xEA6A8F),
                    t::Rgb(0xE8705A), t::Rgb(0xF5A64C), t::Rgb(0xD9BF4C),
                };
                const std::uint64_t tkey =
                    (std::uint64_t(strip.uid) << 32) | std::uint64_t(anim_.menu_index);
                int cur_sw = 0;
                if (auto it = d.anim_clip_tint.find(tkey); it != d.anim_clip_tint.end())
                    cur_sw = std::clamp(it->second, 0, 8);
                auto* pdl = ImGui::GetWindowDrawList();
                ImGui::Dummy(ImVec2(0, 2 * s));
                for (int si = 0; si < 9; ++si) {
                    if (si > 0)
                        ImGui::SameLine(0, 3 * s);
                    char sid[24];
                    std::snprintf(sid, sizeof(sid), "##clip-tint-%d", si);
                    const ImVec2 p0 = ImGui::GetCursorScreenPos();
                    const float sz = 20 * s;
                    if (ImGui::InvisibleButton(sid, ImVec2(sz, sz))) {
                        if (si == 0)
                            d.anim_clip_tint.erase(tkey);
                        else
                            d.anim_clip_tint[tkey] = si;
                    }
                    const bool hov = ImGui::IsItemHovered();
                    if (hov)
                        pdl->AddRectFilled(p0, ImVec2(p0.x + sz, p0.y + sz),
                                           IM_COL32(28, 28, 31, 255), 4 * s);
                    if (cur_sw == si)
                        pdl->AddRect(p0, ImVec2(p0.x + sz, p0.y + sz),
                                     IM_COL32(255, 255, 255, 255), 4 * s, 0, s);
                    const float pad = 3 * s;
                    pdl->AddRectFilled(ImVec2(p0.x + pad, p0.y + pad),
                                       ImVec2(p0.x + sz - pad, p0.y + sz - pad),
                                       t::U32(kMenuSwatches[si]), 3 * s);
                    if (si == 0)
                        pdl->AddRect(ImVec2(p0.x + pad, p0.y + pad),
                                     ImVec2(p0.x + sz - pad, p0.y + sz - pad),
                                     IM_COL32(139, 139, 147, 255), 3 * s, 0, s);
                }
                ImGui::Separator();
            }
            auto edit_full = [&](bool clip_loop, bool in_place, anim::StripMask mask,
                                 bool additive, float weight) {
                CameraPose p{};
                p[0] = 1;
                p[1] = strip.start;
                p[2] = strip.length;
                p[3] = strip.trim_in;
                p[4] = strip.speed;
                p[5] = anim::pack_strip_flags(clip_loop, in_place, mask, additive, weight);
                d.send(EditorAction::SceneAnimClip, double(anim_.menu_index), &p);
            };
            auto edit = [&](bool clip_loop, bool in_place) {
                edit_full(clip_loop, in_place, strip.mask, strip.additive, strip.weight);
            };
            if (kara_menu_item("Tie motion", !strip.in_place))
                edit(strip.loop, !strip.in_place);
            const sr::ClipMotionInfo mi = sr::clip_motion_info(strip.clip_id);
            {
                const bool can_bake_root = !strip.in_place && mi.state != 0;
                if (kara_menu_item("Bake movement to Move keys", false, can_bake_root)) {
                    CameraPose p{};
                    p[0] = 5;
                    d.send(EditorAction::SceneAnimClip, double(anim_.menu_index), &p);
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    k::ShowTooltip(
                        can_bake_root
                            ? "Converts this clip's root motion into editable Move keyframes and "
                              "switches the clip to In place so you can shape the path in Curves "
                              "-> Move. One Undo step."
                            : strip.in_place
                                ? "Turn off In place on a moving clip to bake its root motion "
                                  "into editable Move keyframes."
                                : "This clip has no root motion to bake.");
            }
            if (!strip.in_place && mi.state == 0) {
                // Out of place, but the clip never travels: say so calmly.
                ImGui::PushStyleColor(ImGuiCol_Text, t::text_dim);
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 220 * s);
                ImGui::TextUnformatted(clip_ui::kNoRootMotionNote);
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
            } else if (!strip.in_place && mi.state >= 1) {
                char note[96];
                const char* src = mi.state == 1 ? "Native root motion"
                                  : mi.state == 2 ? "Foot-plant stride"
                                                  : "Slide / dash velocity";
                std::snprintf(note, sizeof(note), "%s · %.0f u/s", src, double(mi.speed));
                ImGui::PushStyleColor(ImGuiCol_Text, t::text_muted);
                ImGui::TextUnformatted(note);
                ImGui::PopStyleColor();
            }
            if (kara_menu_item("Toggle Loop", strip.loop))
                edit(!strip.loop, strip.in_place);
            if (kara_begin_menu("Bone Mask")) {
                for (unsigned m = 0; m < unsigned(anim::StripMask::Count); ++m) {
                    const auto mv = anim::StripMask(m);
                    if (kara_menu_item(anim::kStripMaskLabels[m], strip.mask == mv))
                        edit_full(strip.loop, strip.in_place, mv, strip.additive, strip.weight);
                }
                ImGui::EndMenu();
            }
            if (kara_menu_item("Additive Layer", strip.additive))
                edit_full(strip.loop, strip.in_place, strip.mask, !strip.additive, strip.weight);
            if (kara_begin_menu("Blend Weight")) {
                for (float w : {1.0f, 0.75f, 0.5f, 0.25f}) {
                    char wl[16];
                    std::snprintf(wl, sizeof(wl), "%.0f%%", double(w * 100.0f));
                    if (kara_menu_item(wl, std::abs(strip.weight - w) < 0.03f))
                        edit_full(strip.loop, strip.in_place, strip.mask, strip.additive, w);
                }
                ImGui::EndMenu();
            }
            if (sr::clip_seamless_state(strip.clip_id) == 1) {
                // Read-only: the clip itself loops without a seam.
                const ImVec2 at = ImGui::GetCursorScreenPos();
                ImGui::Dummy(ImVec2(150 * s, 18 * s));
                auto* menu_dl = ImGui::GetWindowDrawList();
                k::PaintInfinity(menu_dl, ImVec2(at.x + 8 * s, at.y + 9 * s), 11 * s,
                                 t::U32(t::camera_marker_selected), 1.2f * s);
                k::PaintText(menu_dl, k::Role::Small, "Seamless",
                             ImVec2(at.x + 20 * s, at.y + 2 * s), 14,
                             t::U32(t::camera_marker_selected));
                if (ImGui::IsItemHovered())
                    k::ShowTooltip("This clip's last frame matches its first, so it loops "
                                   "without a visible seam.");
            }
            // Speed 0.25..2x: the draft follows the drag, one edit on release.
            if (anim_.menu_speed_index != anim_.menu_index) {
                anim_.menu_speed_index = anim_.menu_index;
                anim_.menu_speed = strip.speed;
            }
            ImGui::SetNextItemWidth(130 * s);
            float speed = anim_.menu_speed;
            if (ImGui::SliderFloat("##anim-strip-speed", &speed, rig::kClipSpeedMin,
                                   rig::kClipSpeedMax, "Speed %.2fx", ImGuiSliderFlags_AlwaysClamp))
                anim_.menu_speed = std::round(speed * 100.0f) / 100.0f;
            const bool speed_done = ImGui::IsItemDeactivatedAfterEdit();
            if (ImGui::IsItemHovered())
                k::ShowTooltip("Playback speed of this strip (0.25x to 2x). Double-click to type.");
            ImGui::SameLine();
            const bool speed_reset =
                ImGui::SmallButton("1.0x##anim-strip-speed-reset") && strip.speed != 1.0f;
            if (speed_reset)
                anim_.menu_speed = 1.0f;
            if ((speed_done || speed_reset) && anim_.menu_speed != strip.speed) {
                CameraPose p{};
                p[0] = 1;
                p[1] = strip.start;
                p[2] = strip.length;
                p[3] = strip.trim_in;
                p[4] = std::clamp(anim_.menu_speed, rig::kClipSpeedMin, rig::kClipSpeedMax);
                p[5] = anim::pack_strip_flags(strip.loop, strip.in_place, strip.mask,
                                              strip.additive, strip.weight);
                d.send(EditorAction::SceneAnimClip, double(anim_.menu_index), &p);
            }
            if (kara_menu_item("Duplicate after")) {
                // A copy chained after the character's last strip.
                CameraPose p{};
                p[0] = 4;
                p[1] = d.sandbox.chain_blend;
                d.send(EditorAction::SceneAnimClip, double(anim_.menu_index), &p);
            }
            ImGui::Separator();
            // Stage FX from the clip: its stock particle events (timed to this
            // strip's start, trim, speed and loop) or a muzzle flash.
            const bool fx_room = fx_count < stage_fx::kMaxCues;
            char add_here[64];
            std::snprintf(add_here, sizeof(add_here), "Add FX here (%.2f s)...", menu_at);
            if (kara_menu_item(add_here, false, fx_room))
                add_fx_for(strip.uid, menu_at);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                k::ShowTooltip(kAddFxHereTip);
            {
                const int cur_tracks = fx_track_count(strip.uid, 0);
                if (cur_tracks <= int(stage_fx::kTrackMax)) {
                    char add_tr[48];
                    std::snprintf(add_tr, sizeof(add_tr), "Add FX track (FX %d)", cur_tracks + 1);
                    if (kara_menu_item(add_tr))
                        request_fx_tracks(strip.uid, cur_tracks + 1);
                }
            }
            if (kara_menu_item("Add clip FX", false, fx_room)) {
                request_fx_tracks(strip.uid, std::max(1, fx_track_count(strip.uid, 0)));
                CameraPose p{};
                p[0] = stage_fx::kEditClipFx;
                p[1] = double(anim_.menu_index);
                d.send(EditorAction::SceneAnimFxEdit, 0.0, &p);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                k::ShowTooltip(kClipFxTip);
            char muzzle[64];
            std::snprintf(muzzle, sizeof(muzzle), "+ Muzzle flash (%.2f s)", menu_at);
            if (kara_menu_item(muzzle, false, fx_room)) {
                request_fx_tracks(strip.uid, std::max(1, fx_track_count(strip.uid, 0)));
                send_muzzle_flash(strip.uid, menu_at);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                k::ShowTooltip(kMuzzleFlashTip);
            ImGui::Separator();
            if (kara_menu_item("Delete")) {
                CameraPose p{};
                p[0] = 2;
                d.send(EditorAction::SceneAnimClip, double(anim_.menu_index), &p);
                clear_sel();
            }
        } else if (obj_header_menu && scene) {
            int found_idx = -1;
            for (unsigned i = 0; i < scene_count; ++i) {
                if (scene->items[i].uid == anim_.obj_menu_uid) {
                    found_idx = int(i);
                    break;
                }
            }
            if (found_idx < 0) {
                ImGui::CloseCurrentPopup();
            } else {
                const auto& item = scene->items[found_idx];
                const char* label = item.name[0] ? item.name : "Object";
                popup_header(label);
                ImGui::Separator();
                if (kara_menu_item("Rename...")) {
                    anim_.obj_rename_uid = item.uid;
                    std::snprintf(anim_.obj_rename, sizeof(anim_.obj_rename), "%s", label);
                    anim_.obj_rename_request = true;
                    anim_.obj_rename_focus = true;
                }
                {
                    const bool has_moves = timeline && timeline->has_moves(item.uid);
                    if (kara_menu_item("Edit Move curves", false, has_moves))
                        open_curves_for(item.uid, 1);
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        k::ShowTooltip(
                            has_moves
                                ? "Open this object's position, rotation and scale curves in the "
                                  "Curves dock."
                                : "Add Move keys (or bake a root-motion clip) first to edit Move "
                                  "curves.");
                    if (item.rig()) {
                        const bool has_poses = timeline && timeline->has_poses(item.uid);
                        if (kara_menu_item("Edit Face curves", false, has_poses))
                            open_curves_for(item.uid, 2);
                        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                            k::ShowTooltip(
                                has_poses
                                    ? "Open this character's face slider curves in the Curves dock."
                                    : "Add Pose keys on this character first to edit Face curves.");
                    }
                }
                ImGui::Separator();
                if (kara_menu_item("Delete object")) {
                    d.send(EditorAction::SceneSandboxDelete, double(found_idx));
                    clear_sel();
                }
            }
        } else if (ruler_menu) {
            std::int64_t menu_tick = 0;
            const bool have_menu_tick = replay_tick_at(menu_at, menu_tick);
            char hdr[96];
            if (have_menu_tick)
                std::snprintf(hdr, sizeof(hdr), "Timeline \xC2\xB7 %.2f s \xC2\xB7 Tick %lld", menu_at,
                              static_cast<long long>(menu_tick));
            else
                std::snprintf(hdr, sizeof(hdr), "Timeline \xC2\xB7 %.2f s", menu_at);
            popup_header(hdr);
            ImGui::Separator();
            if (have_menu_tick && replay_ws && replay_ws->available() && !replay_ws->read_only()) {
                popup_section("Clip range (Replay In / Out)");
                if (kara_menu_item("Set Clip Start (In) here"))
                    d.send(EditorAction::SetLoopIn, double(menu_tick));
                if (kara_menu_item("Set Clip End (Out) here"))
                    d.send(EditorAction::SetLoopOut, double(menu_tick));
                const bool range_complete = replay_ws->complete();
                const bool range_export = replay_ws->range_on();
                if (kara_menu_check("Export Clip In/Out range", nullptr, range_export,
                                    range_complete))
                    d.send(EditorAction::SetExportLoopRange, range_export ? 0.0 : 1.0);
                if (kara_menu_item("Clear Clip In / Out", false,
                                   replay_ws->has_in() || replay_ws->has_out()))
                    d.send(EditorAction::ClearLoopRegion, 0.0);
                ImGui::Separator();
            }
            popup_section("Timeline length & loop");
            const double rounded_at = std::round(menu_at * 100.0) / 100.0;
            char end_lbl[64];
            std::snprintf(end_lbl, sizeof(end_lbl), "Set timeline end here (%.2f s)", rounded_at);
            if (kara_menu_item(end_lbl, false,
                               rounded_at >= double(anim::kDurationMin) &&
                                   rounded_at <= double(anim::kDurationMax))) {
                CameraPose p{};
                p[0] = 0;
                p[1] = rounded_at;
                d.send(EditorAction::SceneAnimTimeline, 0, &p);
            }
            if (state.duration >= double(anim::kDurationMin) &&
                state.duration <= double(anim::kDurationMax)) {
                const double rounded_shot = std::round(state.duration * 100.0) / 100.0;
                char fit_lbl[64];
                std::snprintf(fit_lbl, sizeof(fit_lbl), "Fit timeline to shot (%.2f s)",
                              rounded_shot);
                if (kara_menu_item(fit_lbl, false, std::abs(rounded_shot - duration) > 0.01)) {
                    CameraPose p{};
                    p[0] = 0;
                    p[1] = rounded_shot;
                    d.send(EditorAction::SceneAnimTimeline, 0, &p);
                }
            }
            if (kara_menu_item("Set Loop In here", false,
                               menu_at <= double(duration) - loop_min_span)) {
                anim_.loop_range_custom = true;
                anim_.loop_in = std::clamp(menu_at, 0.0, std::max(0.0, double(duration) - loop_min_span));
                anim_.loop_out = std::clamp(std::max(eff_loop_out, anim_.loop_in + loop_min_span),
                                            anim_.loop_in + loop_min_span, double(duration));
                if (!loop) {
                    CameraPose p{};
                    p[0] = 2;
                    p[1] = 1;
                    d.send(EditorAction::SceneAnimTimeline, 0, &p);
                }
            }
            if (kara_menu_item("Set Loop Out here", false, menu_at >= loop_min_span)) {
                anim_.loop_range_custom = true;
                anim_.loop_out = std::clamp(menu_at, loop_min_span, double(duration));
                anim_.loop_in = std::clamp(std::min(eff_loop_in, anim_.loop_out - loop_min_span),
                                           0.0, anim_.loop_out - loop_min_span);
                if (!loop) {
                    CameraPose p{};
                    p[0] = 2;
                    p[1] = 1;
                    d.send(EditorAction::SceneAnimTimeline, 0, &p);
                }
            }
            if (anim_.loop_range_custom && kara_menu_item("Reset Loop range")) {
                anim_.loop_range_custom = false;
                sr::set_anim_loop_range(false, 0.0, 0.0);
            }
            if (have_replay_info) {
                ImGui::Separator();
                kara_menu_toggle("Sync Replay on scrub", &anim_.replay_sync);
            }
        } else {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else {
        anim_.menu_speed_index = -1;
    }
    if (ImGui::BeginPopup("##anim-cam-menu")) {
        ImGui::SetWindowFontScale(popup_font_scale);
        if (!editable) {
            ImGui::CloseCurrentPopup();
        } else {
            popup_header("Edit camera");
            ImGui::Separator();
            if (kara_menu_check("Look through camera (C)", "C", editor_anim_camera_lock(),
                                camera_count > 0 && transport && editable &&
                                    state.owner == EditorOwner::Panel))
                editor_set_anim_camera_lock(!editor_anim_camera_lock());
            ImGui::Separator();
            for (std::uint32_t id = 0; id < camera_cuts::kMaxCameras; ++id) {
                if (!cameras.has(id))
                    continue;
                char item[64];
                std::snprintf(item, sizeof(item), "%s  (%u key%s)##cam%u", cameras.name(id),
                              cameras.keys[id], cameras.keys[id] == 1 ? "" : "s", id);
                if (kara_menu_item(item, id == cameras.active) && id != cameras.active) {
                    CameraPose p{};
                    p[0] = camera_cuts::kCameraSelect;
                    d.send(EditorAction::SceneAnimCamera, double(id), &p);
                }
            }
            ImGui::Separator();
            const bool room = cameras.next_free() < camera_cuts::kMaxCameras;
            if (kara_menu_item("Add Camera", false, room)) {
                CameraPose p{};
                p[0] = camera_cuts::kCameraAdd;
                d.send(EditorAction::SceneAnimCamera, 0.0, &p);
            }
            {
                char item[48];
                std::snprintf(item, sizeof(item), "Rename %s...",
                              cameras.name(cameras.active));
                if (kara_menu_item(item)) {
                    anim_.cam_rename_id = cameras.active;
                    std::snprintf(anim_.cam_rename, sizeof(anim_.cam_rename), "%s",
                                  cameras.name(cameras.active));
                    anim_.cam_rename_request = true;
                    anim_.cam_rename_focus = true;
                }
            }
            if (cameras.active != 0) {
                char item[48];
                std::snprintf(item, sizeof(item), "Delete %s", cameras.name(cameras.active));
                if (kara_menu_item(item)) {
                    CameraPose p{};
                    p[0] = camera_cuts::kCameraDelete;
                    d.send(EditorAction::SceneAnimCamera, double(cameras.active), &p);
                    clear_sel();
                }
            }
            if (cameras.multicam()) {
                ImGui::Separator();
                double low = 0.0, high = 0.0;
                cameras.free_span(now, low, high);
                const double length = std::min({high - now, 3.0,
                                                std::max(double(duration) - now, 0.5)});
                bool inside_cut = false;
                for (std::uint32_t i = 0; i < cut_count; ++i) {
                    const auto& cut = cameras.cuts[i];
                    if (double(cut.start) <= now + 1e-6 && now < cut.end() - 1e-6) {
                        inside_cut = true;
                        break;
                    }
                }
                const bool can_cut = !inside_cut && length >= camera_cuts::kCutMin &&
                                     cut_count < camera_cuts::kMaxCuts;
                char item[64];
                std::snprintf(item, sizeof(item), "Cut here -> %s",
                              cameras.name(cameras.active));
                if (kara_menu_item(item, false, can_cut)) {
                    CameraPose p{};
                    p[0] = camera_cuts::kCutAdd;
                    p[1] = std::round(now * 10000.0) / 10000.0;
                    p[2] = std::round(length * 10000.0) / 10000.0;
                    d.send(EditorAction::SceneAnimCut, double(cameras.active), &p);
                }
                bool solo = editor_anim_camera_solo();
                char solo_item[64];
                std::snprintf(solo_item, sizeof(solo_item), "Solo %s (ignore cuts)",
                              cameras.name(cameras.active));
                if (kara_menu_toggle(solo_item, &solo))
                    editor_set_anim_camera_solo(solo);
            }
            // Expanded cuts: the Cuts lane as 42 px camera cards (Shift+C).
            ImGui::Separator();
            if (kara_menu_check("Expanded cuts", "Shift+C", anim_.cuts_expanded))
                anim_.cuts_expanded = !anim_.cuts_expanded;
        }
        ImGui::EndPopup();
    }
    // The M menu: Anim audio & markers. It opens above its toolbar pill,
    // right-aligned to it, like the dock's other popovers.
    anim_.audio_menu_open = false;
    if (anim_.audio_button_rect.z > anim_.audio_button_rect.x)
        ImGui::SetNextWindowPos(
            ImVec2(anim_.audio_button_rect.z, anim_.audio_button_rect.y - 4.0f * s),
            ImGuiCond_Appearing, ImVec2(1.0f, 1.0f));
    if (ImGui::BeginPopup("##anim-audio-menu")) {
        ImGui::SetWindowFontScale(popup_font_scale);
        anim_.audio_menu_open = true;
        if (!editable || !transport) {
            ImGui::CloseCurrentPopup();
        } else {
            auto send_audio = [&](unsigned op, double arg = 0.0) {
                CameraPose p{};
                p[0] = double(op);
                p[1] = arg;
                return d.send(EditorAction::SceneAnimAudio, 0.0, &p);
            };
            popup_header("Audio & markers");
            ImGui::Separator();
            if (kara_menu_item(audio_loaded ? "Replace audio..." : "Import audio..."))
                send_audio(kAnimAudioImport);
            if (audio_loaded) {
                // What is loaded, dim and compact: "take.wav · 120 BPM · 15.0 s".
                char meta[160];
                if (audio->bpm > 0.0f)
                    std::snprintf(meta, sizeof(meta), "%s \xC2\xB7 %.0f BPM \xC2\xB7 %.1f s",
                                  audio->name, double(audio->bpm), double(audio->duration_s));
                else
                    std::snprintf(meta, sizeof(meta), "%s \xC2\xB7 %.1f s", audio->name,
                                  double(audio->duration_s));
                ImGui::PushFont(k::fonts::Get(k::Role::Small));
                ImGui::TextColored(t::text_dim, "%s", meta);
                ImGui::PopFont();
            }
            if (kara_menu_check("Show waveform", "Shift+M", anim_.wave_open))
                anim_.wave_open = !anim_.wave_open;
            if (kara_menu_check("Show face bar", nullptr,
                                anim_.face_bar_open && face_bar_available, face_bar_available)) {
                anim_.face_bar_open = !anim_.face_bar_open;
                if (anim_.face_bar_open)
                    anim_.wave_open = true;  // the Face bar rides under the waveform
            }
            {
                const bool duck_on = bus && bus->auto_duck();
                const float duck_db = bus ? bus->duck_amount_db : -12.0f;
                char duck_lbl[48];
                std::snprintf(duck_lbl, sizeof(duck_lbl), "Auto-duck music  (%.0f dB)",
                              double(duck_db));
                if (kara_menu_check(duck_lbl, nullptr, duck_on, true))
                    send_audio(kAnimAudioCycleDuck, 0.0);
                if (duck_on && kara_menu_item("Cycle duck depth (-6 / -12 / -18 / -24 dB)"))
                    send_audio(kAnimAudioCycleDuck, 1.0);
                if (kara_menu_check("Export stems (Voice / SFX / Music)", nullptr,
                                    bus && bus->export_stems(), true))
                    send_audio(kAnimAudioToggleStems);
            }
            if (kara_menu_item("Browse voice & sound...")) {
                d.sandbox.page = 1;
                d.sandbox.source = 3;
                studio_library_open_ = true;
                if (!studio_layout_active(state))
                    open_rail_tab(kRailTabLibrary, true);
            }
            ImGui::Separator();
            {
                char snap_item[48];
                if (audio_loaded && audio->bpm > 0.0f)
                    std::snprintf(snap_item, sizeof(snap_item), "Snap to beats  (%.0f BPM)",
                                  double(audio->bpm));
                else
                    std::snprintf(snap_item, sizeof(snap_item), "Snap to beats");
                if (kara_menu_check(snap_item, nullptr, audio_snap, audio_loaded || marker_count))
                    send_audio(kAnimAudioToggleSnap);
            }
            if (kara_menu_check("Add marker", "M", false, marker_count < kAnimAudioMarkers))
                send_audio(kAnimAudioAddMarker,
                           std::round(std::clamp(now, 0.0, kAnimAudioTimeLimit) * 10000.0) /
                               10000.0);
            if (kara_menu_item("Auto-detect beats", false, audio_loaded))
                send_audio(kAnimAudioDetectBeats);
            ImGui::Separator();
            {
                // Gain (-36 .. +12 dB) and Mute on one compact row; the
                // slider sends once on release (one Undo step).
                if (!anim_.audio_gain_dragging)
                    anim_.audio_gain_draft = audio_loaded ? audio->gain_db : 0.0f;
                popup_section("Gain");
                ImGui::SameLine();
                ImGui::BeginDisabled(!audio_loaded);
                ImGui::SetNextItemWidth(118.0f * s);
                ImGui::SliderFloat("##anim-audio-gain", &anim_.audio_gain_draft, -36.0f, 12.0f,
                                   "%+.1f dB");
                anim_.audio_gain_dragging = ImGui::IsItemActive();
                if (ImGui::IsItemDeactivatedAfterEdit())
                    send_audio(kAnimAudioSetGain,
                               std::round(double(anim_.audio_gain_draft) * 10.0) / 10.0);
                ImGui::SameLine();
                bool muted = audio_loaded && audio->muted();
                if (ImGui::Checkbox("Mute##anim-audio-mute", &muted))
                    send_audio(kAnimAudioToggleMute);
                ImGui::EndDisabled();
            }
            if (kara_menu_check("Include in MP4 export", nullptr,
                                (audio_loaded || total_bus_clips > 0) && audio &&
                                    audio->include_in_export(),
                                audio_loaded || total_bus_clips > 0))
                send_audio(kAnimAudioToggleExport);
            ImGui::Separator();
            if (kara_menu_item("Clear audio", false,
                               audio_loaded || total_bus_clips > 0 || marker_count != 0))
                send_audio(kAnimAudioClear);
        }
        ImGui::EndPopup();
    } else {
        anim_.audio_gain_dragging = false;
    }
    // Right-click menu for Voice/SFX bus clip pills (Delete clip).
    if (ImGui::BeginPopup("##anim-bus-clip-menu")) {
        ImGui::SetWindowFontScale(popup_font_scale);
        if (!editable || !transport || anim_.bus_menu_clip_id <= 0) {
            ImGui::CloseCurrentPopup();
        } else {
            popup_header(anim_.bus_menu_clip_label[0] ? anim_.bus_menu_clip_label : "Audio clip");
            ImGui::Separator();
            if (kara_menu_item("Delete clip")) {
                CameraPose p{};
                p[0] = double(kAnimAudioRemoveClip);
                p[1] = double(anim_.bus_menu_clip_id);
                d.send(EditorAction::SceneAnimAudio, 0.0, &p);
            }
        }
        ImGui::EndPopup();
    }
    // A marker pin's right-click menu: its label and time, then Jump, Rename
    // and Delete. It opens at the pointer like the dock's other menus.
    anim_.marker_menu_open = false;
    for (auto& rect : anim_.marker_menu_rects)
        rect = ImVec4();
    if (ImGui::BeginPopup("##anim-marker-menu")) {
        ImGui::SetWindowFontScale(popup_font_scale);
        const int index = anim_.marker_menu_index;
        if (!editable || !transport || index < 0 || unsigned(index) >= marker_count) {
            ImGui::CloseCurrentPopup();
        } else {
            anim_.marker_menu_open = true;
            const auto& marker = audio->markers[index];
            char header[64];
            std::snprintf(header, sizeof(header), "%s \xC2\xB7 %.2f s",
                          marker.label[0] ? marker.label : "Marker", double(marker.time_s));
            popup_header(header);
            ImGui::Separator();
            auto item_rect = [&](int item) {
                anim_.marker_menu_rects[item] =
                    ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                           ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
            };
            const bool jump = kara_menu_item("Jump playhead here");
            item_rect(0);
            if (jump)
                send_playhead(double(marker.time_s));
            const bool rename = kara_menu_item("Rename marker...");
            item_rect(1);
            if (rename) {
                anim_.marker_rename_index = index;
                std::snprintf(anim_.marker_rename, sizeof(anim_.marker_rename), "%s",
                              marker.label);
                anim_.marker_rename_request = true;
                anim_.marker_rename_focus = true;
            }
            ImGui::Separator();
            const bool remove = kara_menu_item("Delete marker");
            item_rect(2);
            if (remove) {
                CameraPose p{};
                p[0] = double(kAnimAudioRemoveMarker);
                p[1] = double(index);
                d.send(EditorAction::SceneAnimAudio, 0.0, &p);
            }
        }
        ImGui::EndPopup();
    }
    // Rename a camera: Kara's compact popup, the name prefilled and focused
    // (23 UTF-8 bytes at most). Enter or Save commits one SceneAnimCamera
    // kCameraRename; Esc or Cancel leaves it. While the field has focus the
    // editor's flight hotkeys stand down (io.WantTextInput).
    if (anim_.cam_rename_request) {
        anim_.cam_rename_request = false;
        ImGui::OpenPopup("##anim-cam-rename");
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * s, 10 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6 * s, 8 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4 * s);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1 * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, t::Rgb(0x131418));
    ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, t::bg_field);
    if (ImGui::BeginPopup("##anim-cam-rename")) {
        ImGui::SetWindowFontScale(popup_font_scale);
        if (!editable || !cameras.has(anim_.cam_rename_id)) {
            ImGui::CloseCurrentPopup();
        } else {
            k::PaintText(ImGui::GetWindowDrawList(), k::Role::Small, "Rename camera",
                         ImGui::GetCursorScreenPos(), 14, t::U32(t::text_muted));
            ImGui::Dummy(ImVec2(1, 14 * s));
            if (anim_.cam_rename_focus) {
                ImGui::SetKeyboardFocusHere();
                anim_.cam_rename_focus = false;
            }
            ImGui::SetNextItemWidth(200 * s);
            const bool entered = ImGui::InputText(
                "##anim-cam-rename-text", anim_.cam_rename, camera_cuts::kNameMaxBytes + 1,
                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            double words[camera_cuts::kNameWords]{};
            std::size_t length = std::strlen(anim_.cam_rename);
            const char* text = anim_.cam_rename;
            while (length && *text == ' ') {
                ++text;
                --length;
            }
            while (length && text[length - 1] == ' ')
                --length;
            char trimmed[camera_cuts::kNameBytes]{};
            std::memcpy(trimmed, text, std::min(length, camera_cuts::kNameMaxBytes));
            const bool valid = camera_cuts::encode_name(trimmed, words);
            ImGui::BeginDisabled(!valid);
            const bool save = ImGui::Button("Save##anim-cam-rename-save", ImVec2(96 * s, 26 * s));
            ImGui::EndDisabled();
            ImGui::SameLine();
            const bool cancel =
                ImGui::Button("Cancel##anim-cam-rename-cancel", ImVec2(96 * s, 26 * s)) ||
                ImGui::IsKeyPressed(ImGuiKey_Escape);
            if ((save || entered) && valid) {
                CameraPose p{};
                p[0] = camera_cuts::kCameraRename;
                for (std::size_t w = 0; w < camera_cuts::kNameWords; ++w)
                    p[1 + w] = words[w];
                d.send(EditorAction::SceneAnimCamera, double(anim_.cam_rename_id), &p);
                ImGui::CloseCurrentPopup();
            } else if (cancel) {
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(4);
    // Rename a marker: the same compact popup, its label prefilled (23 UTF-8
    // bytes at most). Enter or Save sends one SceneAnimAudio RenameMarker with
    // the label packed as four exact 48-bit chunks; Esc or Cancel leaves it.
    if (anim_.marker_rename_request) {
        anim_.marker_rename_request = false;
        ImGui::OpenPopup("##anim-marker-rename");
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * s, 10 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6 * s, 8 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4 * s);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1 * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, t::Rgb(0x131418));
    ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, t::bg_field);
    anim_.marker_rename_open = false;
    if (ImGui::BeginPopup("##anim-marker-rename")) {
        ImGui::SetWindowFontScale(popup_font_scale);
        const int index = anim_.marker_rename_index;
        if (!editable || index < 0 || unsigned(index) >= marker_count) {
            ImGui::CloseCurrentPopup();
        } else {
            anim_.marker_rename_open = true;
            k::PaintText(ImGui::GetWindowDrawList(), k::Role::Small, "Rename marker",
                         ImGui::GetCursorScreenPos(), 14, t::U32(t::text_muted));
            ImGui::Dummy(ImVec2(1, 14 * s));
            if (anim_.marker_rename_focus) {
                ImGui::SetKeyboardFocusHere();
                anim_.marker_rename_focus = false;
            }
            ImGui::SetNextItemWidth(200 * s);
            const bool entered = ImGui::InputText(
                "##anim-marker-rename-text", anim_.marker_rename, sizeof(anim_.marker_rename),
                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            double chunks[kAnimAudioRenameChunks]{};
            const bool valid = anim_marker_label_chunks(anim_.marker_rename, chunks);
            ImGui::BeginDisabled(!valid);
            const bool save =
                ImGui::Button("Save##anim-marker-rename-save", ImVec2(96 * s, 26 * s));
            ImGui::EndDisabled();
            ImGui::SameLine();
            const bool cancel =
                ImGui::Button("Cancel##anim-marker-rename-cancel", ImVec2(96 * s, 26 * s)) ||
                ImGui::IsKeyPressed(ImGuiKey_Escape);
            if ((save || entered) && valid) {
                CameraPose p{};
                p[0] = double(kAnimAudioRenameMarker);
                p[1] = double(index);
                for (unsigned c = 0; c < kAnimAudioRenameChunks; ++c)
                    p[2 + c] = chunks[c];
                d.send(EditorAction::SceneAnimAudio, 0.0, &p);
                ImGui::CloseCurrentPopup();
            } else if (cancel) {
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(4);
    // Rename a placed object from the Anim gutter right-click menu.
    if (anim_.obj_rename_request) {
        anim_.obj_rename_request = false;
        ImGui::OpenPopup("##anim-obj-rename");
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * s, 10 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6 * s, 8 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4 * s);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1 * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, t::Rgb(0x131418));
    ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, t::bg_field);
    if (ImGui::BeginPopup("##anim-obj-rename")) {
        ImGui::SetWindowFontScale(popup_font_scale);
        int found_idx = -1;
        if (editable && scene) {
            for (unsigned i = 0; i < scene_count; ++i)
                if (scene->items[i].uid == anim_.obj_rename_uid)
                    found_idx = int(i);
        }
        if (found_idx < 0) {
            ImGui::CloseCurrentPopup();
        } else {
            k::PaintText(ImGui::GetWindowDrawList(), k::Role::Small, "Rename object",
                         ImGui::GetCursorScreenPos(), 14, t::U32(t::text_muted));
            ImGui::Dummy(ImVec2(1, 14 * s));
            if (anim_.obj_rename_focus) {
                ImGui::SetKeyboardFocusHere();
                anim_.obj_rename_focus = false;
            }
            ImGui::SetNextItemWidth(200 * s);
            const bool entered = ImGui::InputText(
                "##anim-obj-rename-text", anim_.obj_rename, camera_cuts::kNameMaxBytes + 1,
                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            double words[camera_cuts::kNameWords]{};
            std::size_t length = std::strlen(anim_.obj_rename);
            const char* text = anim_.obj_rename;
            while (length && *text == ' ') {
                ++text;
                --length;
            }
            while (length && text[length - 1] == ' ')
                --length;
            char trimmed[camera_cuts::kNameBytes]{};
            std::memcpy(trimmed, text, std::min(length, camera_cuts::kNameMaxBytes));
            const bool valid = camera_cuts::encode_name(trimmed, words);
            ImGui::BeginDisabled(!valid);
            const bool save = ImGui::Button("Save##anim-obj-rename-save", ImVec2(96 * s, 26 * s));
            ImGui::EndDisabled();
            ImGui::SameLine();
            const bool cancel =
                ImGui::Button("Cancel##anim-obj-rename-cancel", ImVec2(96 * s, 26 * s)) ||
                ImGui::IsKeyPressed(ImGuiKey_Escape);
            if ((save || entered) && valid) {
                CameraPose p{};
                for (std::size_t w = 0; w < camera_cuts::kNameWords; ++w)
                    p[w] = words[w];
                d.send(EditorAction::SceneSandboxRename, double(found_idx), &p);
                ImGui::CloseCurrentPopup();
            } else if (cancel) {
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(4);
    bool fx_menu_preview_live = false;
    if (ImGui::BeginPopup("##anim-fx-menu")) {
        ImGui::SetWindowFontScale(popup_font_scale);
        const int index = anim_.fx_menu_index;
        const stage_fx::Cue* cue =
            editable && fx && index >= 0 && std::uint32_t(index) < fx_count &&
                    fx->cues[std::size_t(index)].id == anim_.fx_menu_id
                ? &fx->cues[std::size_t(index)]
                : nullptr;
        if (!cue) {
            ImGui::CloseCurrentPopup();
        } else {
            const std::string name = stage_fx::display_name(cue->path);
            const auto* target = cue->uid && scene ? scene->find(cue->uid) : nullptr;
            // Live viewport preview while paused so the user sees the particle
            // immediately while placing/adjusting Offset, Angles, or Anchor.
            if (!d.sandbox.fx_browser.open && !clock.playing && !clock.scrubbing && !clock.shot &&
                !clock.replay && !collab_tl_.mirroring) {
                float p_org[3]{anim_.fx_menu_offset[0], anim_.fx_menu_offset[1],
                               anim_.fx_menu_offset[2]};
                float p_ang[3]{anim_.fx_menu_angles[0], anim_.fx_menu_angles[1],
                               anim_.fx_menu_angles[2]};
                if (cue->uid && target) {
                    float base_pos[3]{target->position[0], target->position[1], target->position[2]};
                    float base_ang[3]{target->angles[0], target->angles[1], target->angles[2]};
                    float base_scale = target->scale;
                    anim::MoveSample mv{};
                    if (timeline && anim::evaluate_move(*timeline, target->uid, now, mv)) {
                        for (int a = 0; a < 3; ++a) {
                            base_pos[a] = mv.position[a];
                            base_ang[a] = mv.angles[a];
                        }
                        base_scale = mv.scale;
                    }
                    if (cue->anchor != stage_fx::Anchor::Origin && target->rig()) {
                        const float h = cue->anchor == stage_fx::Anchor::Head    ? 72.0f
                                        : cue->anchor == stage_fx::Anchor::Chest ? 58.0f
                                        : cue->anchor == stage_fx::Anchor::Pelvis
                                            ? 40.0f
                                            : 50.0f;
                        base_pos[2] += h * base_scale;
                    }
                    float rot[4]{};
                    stage_fx::angles_rotation(base_ang, rot);
                    stage_fx::Cue draft = *cue;
                    for (int a = 0; a < 3; ++a) {
                        draft.position[a] = anim_.fx_menu_offset[a];
                        draft.angles[a] = anim_.fx_menu_angles[a];
                    }
                    stage_fx::place_on_frame(base_pos, rot, draft, p_org, p_ang);
                }
                stage_fx_runtime::set_preview(cue->path, p_org, p_ang);
                anim_.fx_dock_preview_active = true;
                fx_menu_preview_live = true;
            }
            auto retarget = [&](std::uint32_t uid, std::uint32_t anchor, float scale, float cp1,
                                int track) {
                CameraPose p{};
                p[0] = stage_fx::kEditRetarget;
                p[1] = double(uid);
                p[2] = double(anchor);
                p[3] = std::clamp(double(scale), double(stage_fx::kScaleMin),
                                  double(stage_fx::kScaleMax));
                p[4] = std::clamp(double(cp1), 0.0, double(stage_fx::kCp1Max));
                p[5] = double(std::clamp(track, 0, int(stage_fx::kTrackMax)));
                d.send(EditorAction::SceneAnimFxEdit, double(index), &p);
            };
            const ImGuiID active_id = ImGui::GetActiveID();
            const bool placing = anim_.fx_menu_placing;
            if (fx->sequence != anim_.fx_menu_sequence &&
                active_id != ImGui::GetID("Size##fx-size") && !placing) {
                anim_.fx_menu_scale = cue->scale;
                anim_.fx_menu_cp1 = cue->cp1_radius;
                anim_.fx_menu_track = int(cue->track);
                for (int axis = 0; axis < 3; ++axis) {
                    anim_.fx_menu_offset[axis] = cue->position[axis];
                    anim_.fx_menu_angles[axis] = cue->angles[axis];
                }
                anim_.fx_menu_sequence = fx->sequence;
            }
            const std::uint32_t anchor = std::uint32_t(cue->anchor);
            const int cur_track = int(cue->track);
            char title[128];
            std::snprintf(title, sizeof(title), "%s \xC2\xB7 %.2f s", name.c_str(),
                          double(cue->start));
            popup_header(title);
            ImGui::Separator();
            {
                char play_lbl[48];
                std::snprintf(play_lbl, sizeof(play_lbl), "Play from cue (%.2f s)##fx-play",
                              double(cue->start));
                if (kara_menu_item(play_lbl)) {
                    if (anim_.fx_dock_preview_active) {
                        stage_fx_runtime::clear_preview();
                        anim_.fx_dock_preview_active = false;
                    }
                    send_playhead(double(cue->start));
                    sr::set_anim_playing(true);
                }
                if (ImGui::IsItemHovered())
                    k::ShowTooltip("Seeks the playhead to this cue's start and plays the Anim "
                                   "timeline so all Size and Control Point curves run live.");
            }
            if (const auto flt = editor_fx_filter_snapshot();
                flt && flt->stage() && flt->hide_all()) {
                ImGui::PushStyleColor(ImGuiCol_Text, t::key_gold);
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 230 * s);
                ImGui::TextUnformatted("Stage FX are currently hidden by FX Filter (Hide all).");
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
            }
            if (chosen && chosen->uid != cue->uid) {
                std::string target_name =
                    chosen->name[0] ? std::string(chosen->name) : std::string("the selection");
                for (std::size_t pos = 0; (pos = target_name.find("##", pos)) != std::string::npos;)
                    target_name.replace(pos, 2, "# #");
                char label[96];
                std::snprintf(label, sizeof(label), "Attach to %s##fx-attach", target_name.c_str());
                if (kara_menu_item(label))
                    retarget(chosen->uid, 0, anim_.fx_menu_scale, anim_.fx_menu_cp1, 0);
            }
            if (cue->uid && kara_menu_item("Detach to World##fx-detach"))
                retarget(0, 0, anim_.fx_menu_scale, anim_.fx_menu_cp1, 0);
            // FX Layer / Track switcher (each track blends overlapping cues with ><).
            {
                const std::uint32_t owner_uid = fx_lane_uid(*cue);
                const int n_tracks = std::max(cur_track + 1, fx_track_count(owner_uid, 1));
                popup_section("FX Track");
                for (int tr = 0; tr < n_tracks; ++tr) {
                    if (tr % 4)
                        ImGui::SameLine();
                    char tlabel[32];
                    std::snprintf(tlabel, sizeof(tlabel), "FX %d##fx-tr-%d", tr + 1, tr);
                    if (ImGui::Selectable(tlabel, cur_track == tr,
                                          ImGuiSelectableFlags_DontClosePopups,
                                          ImVec2(44 * s, 0)) &&
                        cur_track != tr)
                        retarget(cue->uid, anchor, anim_.fx_menu_scale, anim_.fx_menu_cp1, tr);
                }
                if (n_tracks <= int(stage_fx::kTrackMax)) {
                    if (n_tracks % 4)
                        ImGui::SameLine();
                    if (ImGui::Selectable("+ New##fx-tr-new", false,
                                          ImGuiSelectableFlags_DontClosePopups,
                                          ImVec2(48 * s, 0))) {
                        request_fx_tracks(owner_uid, n_tracks + 1);
                        retarget(cue->uid, anchor, anim_.fx_menu_scale, anim_.fx_menu_cp1, n_tracks);
                    }
                }
            }
            if (target && target->rig()) {
                popup_section("Anchor");
                // Muzzle always (it falls back to a weapon bone or the hand);
                // Muzzle L / R only on a model that authors them.
                const auto info = sr::rig_info(target->uid);
                const std::uint32_t authored = info ? info->muzzle_authored : 0u;
                int shown = 0;
                for (std::uint32_t a = 0; a < stage_fx::kAnchorCount; ++a) {
                    const bool side = a == std::uint32_t(stage_fx::Anchor::MuzzleL) ||
                                      a == std::uint32_t(stage_fx::Anchor::MuzzleR);
                    const std::uint32_t slot = a - std::uint32_t(stage_fx::Anchor::Muzzle);
                    if (side && anchor != a && !(authored & (1u << slot)))
                        continue;
                    if (shown++ % 3)
                        ImGui::SameLine();
                    char label[40];
                    std::snprintf(label, sizeof(label), "%s##fx-anchor-%u",
                                  stage_fx::kAnchorLabels[a], a);
                    if (ImGui::Selectable(label, anchor == a,
                                          ImGuiSelectableFlags_DontClosePopups,
                                          ImVec2(64 * s, 0)) &&
                        anchor != a)
                        retarget(cue->uid, a, anim_.fx_menu_scale, anim_.fx_menu_cp1, cur_track);
                    if (a == std::uint32_t(stage_fx::Anchor::Muzzle) && ImGui::IsItemHovered())
                        k::ShowTooltip(kMuzzleAnchorTip);
                }
            }
            // Offset and Angles in the anchor's own axes (a world effect:
            // its world point). A drag previews live and is one Undo step.
            {
                popup_section(cue->uid ? "Offset (anchor axes)" : "Position");
                const float limit = cue->uid ? stage_fx::kOffsetLimit : stage_fx::kPositionLimit;
                auto place = [&](const float values[3], std::uint32_t which, bool merge) {
                    CameraPose p{};
                    p[0] = stage_fx::kEditPlace;
                    for (int axis = 0; axis < 3; ++axis)
                        p[std::size_t(1 + axis)] =
                            std::round(double(values[axis]) * 1000.0) / 1000.0;
                    p[4] = double(which);
                    p[6] = merge ? 1.0 : 0.0;
                    d.send(EditorAction::SceneAnimFxEdit, double(index), &p);
                };
                bool now_placing = false;
                ImGui::SetNextItemWidth(236 * s);
                if (ImGui::DragFloat3("##fx-offset", anim_.fx_menu_offset, 0.5f, -limit, limit,
                                      "%.1f", ImGuiSliderFlags_AlwaysClamp))
                    place(anim_.fx_menu_offset, stage_fx::kPlaceOffset, true);
                if (ImGui::IsItemActive())
                    now_placing = true;
                if (ImGui::IsItemHovered())
                    k::ShowTooltip(cue->uid ? kFxOffsetTip : kFxPositionTip);
                popup_section("Angles (pitch, yaw, roll)");
                ImGui::SetNextItemWidth(236 * s);
                if (ImGui::DragFloat3("##fx-angles", anim_.fx_menu_angles, 0.5f,
                                      -stage_fx::kAngleLimit, stage_fx::kAngleLimit,
                                      "%.1f\xC2\xB0", ImGuiSliderFlags_AlwaysClamp))
                    place(anim_.fx_menu_angles, stage_fx::kPlaceAngles, true);
                if (ImGui::IsItemActive())
                    now_placing = true;
                if (ImGui::IsItemHovered())
                    k::ShowTooltip(kFxAnglesTip);
                anim_.fx_menu_placing = now_placing;
                bool placed_any = false;
                for (int axis = 0; axis < 3; ++axis)
                    placed_any = placed_any || cue->angles[axis] != 0.0f ||
                                 (cue->uid && cue->position[axis] != 0.0f);
                ImGui::BeginDisabled(!placed_any);
                if (ImGui::Selectable(cue->uid ? "Reset offset & angles##fx-place-reset"
                                               : "Reset angles##fx-place-reset",
                                      false, ImGuiSelectableFlags_DontClosePopups)) {
                    const float zero[3]{};
                    place(zero, stage_fx::kPlaceReset, false);
                }
                ImGui::EndDisabled();
            }
            ImGui::Separator();
            // One Size slider over the effect's authored size. Only effects
            // that read a numeric size control point can be resized; the
            // spec comes from the clip worker's cache (never blocks).
            stage_fx::SizeSpec spec;
            const stage_fx::SpecState spec_state = stage_fx_runtime::size_spec(cue->path, spec);
            const bool resizable = spec_state == stage_fx::SpecState::Ready && spec.resizable;
            float pct = anim_.fx_menu_scale * 100.0f;
            ImGui::BeginDisabled(!resizable);
            ImGui::SetNextItemWidth(170 * s);
            const bool size_edited =
                ImGui::SliderFloat("Size##fx-size", &pct, stage_fx::kSizeMin * 100.0f,
                                   stage_fx::kSizeMax * 100.0f, "%.0f%%",
                                   ImGuiSliderFlags_AlwaysClamp);
            ImGui::EndDisabled();
            if (size_edited && resizable) {
                anim_.fx_menu_scale = std::clamp(pct / 100.0f, stage_fx::kSizeMin,
                                                 stage_fx::kSizeMax);
                anim_.fx_menu_cp1 = 0.0f;
            }
            if (resizable && ImGui::IsItemDeactivatedAfterEdit())
                retarget(cue->uid, anchor, anim_.fx_menu_scale, 0.0f, cur_track);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                k::ShowTooltip(resizable ? "Scales this effect's authored size (100% = default)."
                               : spec_state == stage_fx::SpecState::Loading
                                   ? "Checking effect size support..."
                                   : "This effect has a fixed size in Deadlock.");
            // Multi-CP animation inspector (DLYFX002, CP0-CP3): collapsed by
            // default so the FX menu stays compact and never clips.
            {
                const auto fx_cp = editor_stage_fx_cp_snapshot();
                int active_cps = 0;
                if (fx_cp) {
                    for (std::uint32_t cp = 0; cp < stage_fx::kCpCount; ++cp)
                        if (fx_cp->find_track(cue->id, cp))
                            ++active_cps;
                }
                char cp_hdr[64];
                if (active_cps > 0)
                    std::snprintf(cp_hdr, sizeof(cp_hdr),
                                  "Control Points (%d active)##fx-cp-toggle", active_cps);
                else
                    std::snprintf(cp_hdr, sizeof(cp_hdr), "Control Points (CP0-CP3)##fx-cp-toggle");
                ImGui::Separator();
                if (ImGui::Selectable(cp_hdr, anim_.fx_menu_cp_open,
                                      ImGuiSelectableFlags_DontClosePopups, ImVec2(236 * s, 0)))
                    anim_.fx_menu_cp_open = !anim_.fx_menu_cp_open;
                if (anim_.fx_menu_cp_open) {
                    for (int cp = 0; cp < int(stage_fx::kCpCount); ++cp) {
                        if (cp > 0)
                            ImGui::SameLine();
                        const stage_fx::CpTrack* tr =
                            fx_cp ? fx_cp->find_track(cue->id, std::uint32_t(cp)) : nullptr;
                        char pill[32];
                        if (tr && tr->key_count > 0)
                            std::snprintf(pill, sizeof(pill), "CP%d (%u)##fx-cp-%d", cp,
                                          tr->key_count, cp);
                        else if (tr && tr->target_uid)
                            std::snprintf(pill, sizeof(pill), "CP%d*##fx-cp-%d", cp, cp);
                        else
                            std::snprintf(pill, sizeof(pill), "CP%d##fx-cp-%d", cp, cp);
                        if (ImGui::Selectable(pill, anim_.fx_menu_cp_index == cp,
                                              ImGuiSelectableFlags_DontClosePopups,
                                              ImVec2(55 * s, 0)))
                            anim_.fx_menu_cp_index = cp;
                    }
                    const int sel_cp = std::clamp(anim_.fx_menu_cp_index, 0,
                                                  int(stage_fx::kCpCount) - 1);
                    const stage_fx::CpTrack* cur_tr =
                        fx_cp ? fx_cp->find_track(cue->id, std::uint32_t(sel_cp)) : nullptr;
                    const double local_t =
                        std::clamp(now - double(cue->start), 0.0, double(stage_fx::kCpTimeMax));
                    if (anim_.fx_menu_cp_sync_cue != cue->id ||
                        anim_.fx_menu_cp_sync_idx != sel_cp) {
                        float eval[3]{0.0f, 0.0f, 0.0f};
                        if (cur_tr && fx_cp &&
                            stage_fx::evaluate_cp_track(*cur_tr, *fx_cp, local_t, eval)) {
                            for (int a = 0; a < 3; ++a)
                                anim_.fx_menu_cp_value[a] = eval[a];
                        } else {
                            for (int a = 0; a < 3; ++a)
                                anim_.fx_menu_cp_value[a] = 0.0f;
                        }
                        anim_.fx_menu_cp_sync_cue = cue->id;
                        anim_.fx_menu_cp_sync_idx = sel_cp;
                    }
                    const std::uint32_t cur_interp =
                        cur_tr ? std::uint32_t(cur_tr->interp) : 0u;
                    const std::uint32_t cur_tuid = cur_tr ? cur_tr->target_uid : 0u;
                    const std::uint32_t cur_tanchor =
                        cur_tr ? std::uint32_t(cur_tr->target_anchor) : 0u;
                    auto send_cp_track = [&](std::uint32_t interp, std::uint32_t tuid,
                                             std::uint32_t tanchor) {
                        CameraPose p{};
                        p[0] = stage_fx::kEditCpTrack;
                        p[1] = double(sel_cp);
                        p[2] = stage_fx::kCpTrackSet;
                        p[3] = double(interp);
                        p[4] = double(tuid);
                        p[5] = double(tuid ? tanchor : 0u);
                        d.send(EditorAction::SceneAnimFxEdit, double(index), &p);
                    };
                    popup_section("Curve");
                    for (std::uint32_t m = 0; m < stage_fx::kCpInterpCount; ++m) {
                        if (m > 0)
                            ImGui::SameLine();
                        char mlabel[32];
                        std::snprintf(mlabel, sizeof(mlabel), "%s##fx-cp-interp-%u",
                                      stage_fx::kCpInterpLabels[m], m);
                        if (ImGui::Selectable(mlabel, cur_interp == m,
                                              ImGuiSelectableFlags_DontClosePopups,
                                              ImVec2(72 * s, 0)) &&
                            cur_interp != m)
                            send_cp_track(m, cur_tuid, cur_tanchor);
                    }
                    if (chosen && chosen->uid != cur_tuid) {
                        std::string tname = chosen->name[0] ? std::string(chosen->name)
                                                            : std::string("selection");
                        for (std::size_t pos = 0;
                             (pos = tname.find("##", pos)) != std::string::npos;)
                            tname.replace(pos, 2, "# #");
                        char blabel[96];
                        std::snprintf(blabel, sizeof(blabel), "Bind CP%d to %s##fx-cp-bind",
                                      sel_cp, tname.c_str());
                        if (ImGui::Selectable(blabel, false, ImGuiSelectableFlags_DontClosePopups,
                                              ImVec2(236 * s, 0)))
                            send_cp_track(cur_interp, chosen->uid, 0u);
                    }
                    if (cur_tuid) {
                        if (ImGui::Selectable("Unbind target (World)##fx-cp-unbind", false,
                                              ImGuiSelectableFlags_DontClosePopups,
                                              ImVec2(236 * s, 0)))
                            send_cp_track(cur_interp, 0u, 0u);
                    }
                    char vhdr[64];
                    std::snprintf(vhdr, sizeof(vhdr), "CP%d value @ %.2f s", sel_cp, local_t);
                    popup_section(vhdr);
                    ImGui::SetNextItemWidth(236 * s);
                    ImGui::DragFloat3("##fx-cp-val", anim_.fx_menu_cp_value, 1.0f,
                                      -stage_fx::kCpValueLimit, stage_fx::kCpValueLimit, "%.1f",
                                      ImGuiSliderFlags_AlwaysClamp);
                    if (ImGui::Selectable("+ Set Key##fx-cp-key-add", false,
                                          ImGuiSelectableFlags_DontClosePopups,
                                          ImVec2(74 * s, 0))) {
                        CameraPose p{};
                        p[0] = stage_fx::kEditCpKey;
                        p[1] = double(sel_cp);
                        p[2] = std::round(local_t * 1000.0) / 1000.0;
                        p[3] = std::round(double(anim_.fx_menu_cp_value[0]) * 1000.0) / 1000.0;
                        p[4] = std::round(double(anim_.fx_menu_cp_value[1]) * 1000.0) / 1000.0;
                        p[5] = std::round(double(anim_.fx_menu_cp_value[2]) * 1000.0) / 1000.0;
                        p[6] = double(cur_interp);
                        d.send(EditorAction::SceneAnimFxEdit, double(index), &p);
                    }
                    ImGui::SameLine();
                    ImGui::BeginDisabled(!cur_tr || cur_tr->key_count == 0);
                    if (ImGui::Selectable("Del Key##fx-cp-key-del", false,
                                          ImGuiSelectableFlags_DontClosePopups,
                                          ImVec2(74 * s, 0))) {
                        CameraPose p{};
                        p[0] = stage_fx::kEditCpTrack;
                        p[1] = double(sel_cp);
                        p[2] = stage_fx::kCpTrackDeleteKey;
                        p[3] = std::round(local_t * 1000.0) / 1000.0;
                        d.send(EditorAction::SceneAnimFxEdit, double(index), &p);
                    }
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::BeginDisabled(!cur_tr);
                    if (ImGui::Selectable("Clear##fx-cp-clear", false,
                                          ImGuiSelectableFlags_DontClosePopups,
                                          ImVec2(72 * s, 0))) {
                        CameraPose p{};
                        p[0] = stage_fx::kEditCpTrack;
                        p[1] = double(sel_cp);
                        p[2] = stage_fx::kCpTrackClear;
                        d.send(EditorAction::SceneAnimFxEdit, double(index), &p);
                    }
                    ImGui::EndDisabled();
                }
            }
            ImGui::Separator();
            if (kara_menu_item("Delete FX##fx-delete")) {
                CameraPose p{};
                p[0] = stage_fx::kEditDelete;
                d.send(EditorAction::SceneAnimFxEdit, double(index), &p);
                clear_sel();
            }
        }
        ImGui::EndPopup();
    }
    if (!d.sandbox.fx_browser.open && !fx_menu_preview_live && anim_.fx_dock_preview_active) {
        stage_fx_runtime::clear_preview();
        anim_.fx_dock_preview_active = false;
    }
    ImGui::PopStyleColor(12);
    ImGui::PopStyleVar(5);
    if (anim_.sel_kind == 4) {
        // A camera key the shot no longer holds (or that shifted under this
        // index) goes away.
        if (anim_.sel_index < 0 || anim_.sel_index >= int(camera_count) ||
            std::abs(graph->graph_keys()[std::size_t(anim_.sel_index)].time -
                     anim_.sel_camera_time) > 1e-6)
            clear_sel();
    } else {
        prune_multi_sel();
    }

    // Bottom zoom / scroll bar input (resolved before painting so the ruler,
    // tracks, playhead and thumb render from one consistent view).
    bool bar_hovered = false;
    int bar_part = 0;
    if (show_preview) {
        float tx0 = 0, tx1 = 0;
        thumb_of(tx0, tx1);
        ImGui::SetCursorScreenPos(screen(kTrackX, bar_top));
        ImGui::InvisibleButton("##anim-zoombar", ImVec2(track_w * s, kBarH * s));
        bar_hovered = ImGui::IsItemHovered();
        const bool bar_held = ImGui::IsItemActive();
        bar_part = mouse_x >= tx0 && mouse_x <= tx0 + kThumbGrip   ? 2
                   : mouse_x <= tx1 && mouse_x >= tx1 - kThumbGrip ? 3
                   : mouse_x > tx0 && mouse_x < tx1                ? 1
                                                                   : 0;
        if (ImGui::IsItemActivated()) {
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                fit_all();
                anim_.bar_drag = 0;
            } else {
                if (bar_part == 0) {
                    // Jump: centre the window on the clicked time, then let
                    // the same press keep dragging it.
                    const double centre =
                        double(std::clamp(mouse_x - (kTrackX + kSidePad), 0.0f, inner_w)) /
                        inner_w * full;
                    set_view(centre - span * .5, centre + span * .5);
                }
                anim_.bar_drag = bar_part == 0 ? 1 : bar_part;
                anim_.bar_press_x = mouse_x;
                anim_.bar_view_start = anim_.view_start;
                anim_.bar_view_end = anim_.view_end;
            }
        }
        if (bar_held && anim_.bar_drag) {
            const double dt = double(mouse_x - anim_.bar_press_x) / inner_w * full;
            const double v0 = std::clamp(anim_.bar_view_start, 0.0, full);
            const double v1 = std::clamp(anim_.bar_view_end, 0.0, full);
            if (anim_.bar_drag == 1) {
                set_view(v0 + dt, v1 + dt);
            } else if (anim_.bar_drag == 2) {
                const double hi = std::max(0.0, v1 - min_span);
                set_view(std::clamp(v0 + dt, 0.0, hi), std::max(v1, min_span));
            } else {
                const double lo = std::min(v0 + min_span, full);
                set_view(std::min(v0, full - min_span), std::clamp(v1 + dt, lo, full));
            }
        } else if (!bar_held) {
            anim_.bar_drag = 0;
        }
        if ((bar_hovered && (bar_part == 2 || bar_part == 3)) || anim_.bar_drag == 2 ||
            anim_.bar_drag == 3)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }

    // Escape mid-pan / mid-zoombar / mid-track-drag restores the prior view
    // and cancels the gesture cleanly.
    if ((anim_.pan_button >= 0 || anim_.bar_drag != 0 || anim_.vbar_drag ||
         anim_.drag != DragNone) &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        cancel_anim_interaction();
        set_view(anim_.view_start, anim_.view_end);
        anim_.scroll = std::clamp(anim_.scroll, 0.0f, scroll_max);
        ImGui::ClearActiveID();
    }

    // ----- Paint ruler, lane bodies and tracks from one consistent view --------
    const double step = nice_step(span / track_w);
    // Kara #ruler + #time::before: one #171717 band from the names column
    // (x 20) to the track end, its 1 px #29292D line right under it.
    dl->AddRectFilled(screen(20.f, kRulerY), screen(track_end, kRulerY + kRulerH),
                      IM_COL32(23, 23, 23, 255));
    dl->AddRectFilled(screen(20.f, kRulerY + kRulerH), screen(track_end, kRulerY + kRulerH + 1.0f),
                      t::U32(t::border_default));
    // Vertical gutter separator (Kara --g: 140px border-right: 1px solid #29292d)
    dl->AddLine(screen(kTrackX, kRulerY), screen(kTrackX, lanes_bottom),
                t::U32(t::border_default), s);
    const ImVec2 track_clip_min = screen(kTrackX, kRulerY);
    const ImVec2 track_clip_max = screen(track_end, lanes_bottom);
    dl->PushClipRect(track_clip_min, track_clip_max, true);
    // Precompute In/Out & Clip-edge bracket X positions so ruler tick numbers
    // stay clear of brackets and track edges (Kara #20).
    const bool show_loop_range = loop_handles_on;
    const float draw_in_design = show_loop_range ? x_of(eff_loop_in) : -1e6f;
    const float draw_out_design = show_loop_range ? x_of(eff_loop_out) : -1e6f;
    float clip_in_design = -1e6f, clip_out_design = -1e6f;
    if (have_replay_info && replay_ws && replay_ws->available()) {
        if (replay_ws->has_in()) {
            const double ci =
                double(std::int64_t(replay_ws->in_tick) - replay_info.start_tick) /
                replay_info.tick_rate;
            clip_in_design = x_of(ci);
        }
        if (replay_ws->has_out()) {
            const double co =
                double(std::int64_t(replay_ws->out_tick) - replay_info.start_tick) /
                replay_info.tick_rate;
            clip_out_design = x_of(co);
        }
    }
    float last_ruler_right = kTrackX - 8.0f;
    for (double tick = std::floor(anim_.view_start / step) * step; tick <= anim_.view_end + 1e-9;
         tick += step) {
        const float x = x_of(tick);
        dl->AddLine(screen(x, kRulerY + kRulerH - 6), screen(x, kRulerY + kRulerH),
                    IM_COL32(93, 93, 93, 255), s);
        char label[24];
        std::snprintf(label, sizeof(label), step < 1.0 ? "%.2f s" : "%.0f s", std::max(0.0, tick));
        const float lw = k::TextWidth(label, k::Role::Small);
        // Right-align near track_end (Kara index.html:799).
        float lx = (x > track_end - 36.0f && x - lw - 5.0f >= kTrackX + 4.0f) ? (x - lw - 5.0f)
                                                                               : (x + 5.0f);
        if (tick < 1e-6 && x_of(now) < kTrackX + 12.0f)
            lx = std::max(lx, x_of(now) + 7.0f);
        auto clear_bracket = [&](float bx, bool prefer_left) {
            if (bx < kTrackX - 4.0f || bx > track_end + 4.0f)
                return;
            if (lx < bx + 6.0f && lx + lw > bx - 4.0f) {
                if (prefer_left && bx - lw - 6.0f >= last_ruler_right + 6.0f &&
                    bx - lw - 6.0f >= kTrackX + 4.0f)
                    lx = bx - lw - 6.0f;
                else if (bx + 6.0f + lw <= track_end - 2.0f)
                    lx = bx + 6.0f;
                else if (bx - lw - 6.0f >= kTrackX + 4.0f)
                    lx = bx - lw - 6.0f;
            }
        };
        if (show_loop_range) {
            clear_bracket(draw_in_design, false);
            clear_bracket(draw_out_design, true);
        }
        clear_bracket(clip_in_design, false);
        clear_bracket(clip_out_design, true);
        if (lx >= last_ruler_right + 6.0f && lx + lw <= track_end - 2.0f) {
            k::PaintText(dl, k::Role::Small, label, screen(lx, kRulerY + 3.0f), 13,
                         t::U32(t::text_muted));
            last_ruler_right = lx + lw;
        }
        for (int minor = 1; minor < 5; ++minor) {
            const float mx = x_of(tick + step * minor / 5.0);
            dl->AddLine(screen(mx, kRulerY + kRulerH - 3), screen(mx, kRulerY + kRulerH),
                        IM_COL32(55, 55, 55, 255), s);
        }
    }
    // The timeline's post-end veil (#post) + gold shot-end tick and Replay Clip In/Out range.
    const float end_x_design = x_of(double(eff_duration));
    if (end_x_design < track_end) {
        const float px_end = std::max(kTrackX, end_x_design);
        dl->AddRectFilled(screen(px_end, kRulerY + kRulerH), screen(track_end, lanes_bottom),
                          IM_COL32(0, 0, 0, 82));
        dl->AddLine(screen(px_end, kRulerY + kRulerH), screen(px_end, lanes_bottom),
                    IM_COL32(93, 93, 93, 255), s);
    }
    if (state.duration > 0.05 && state.duration < double(duration) - 0.05) {
        const float sx = x_of(state.duration);
        if (sx >= kTrackX && sx <= track_end) {
            const float cx = std::round(o.x + sx * s) + .5f;
            dl->AddLine(ImVec2(cx, o.y + (kRulerY + 2) * s),
                        ImVec2(cx, o.y + (kRulerY + kRulerH) * s),
                        IM_COL32(232, 200, 121, 185), std::max(1.0f, 1.25f * s));
        }
    }
    if (have_replay_info && replay_ws && replay_ws->available() &&
        (replay_ws->has_in() || replay_ws->has_out())) {
        const double clip_in_s =
            double(std::int64_t(replay_ws->in_tick) - replay_info.start_tick) /
            replay_info.tick_rate;
        const double clip_out_s =
            double(std::int64_t(replay_ws->out_tick) - replay_info.start_tick) /
            replay_info.tick_rate;
        const ImU32 clip_col = IM_COL32(212, 212, 216, 235);
        const ImU32 clip_hair = IM_COL32(47, 92, 183, 72);
        if (replay_ws->complete()) {
            const float c0 = std::clamp(x_of(clip_in_s), kTrackX, track_end);
            const float c1 = std::clamp(x_of(clip_out_s), kTrackX, track_end);
            if (c1 > c0) {
                dl->AddRectFilled(screen(c0, kRulerY), screen(c1, kRulerY + kRulerH),
                                  IM_COL32(47, 92, 183, 107));
            }
        }
        auto draw_clip_edge = [&](double edge_s) {
            const float ex = x_of(edge_s);
            if (ex < kTrackX - 1 || ex > track_end + 1)
                return;
            const float cx = std::round(o.x + ex * s);
            dl->AddLine(ImVec2(cx, o.y + (kRulerY + kRulerH) * s), ImVec2(cx, o.y + lanes_bottom * s),
                        clip_hair, std::max(1.0f, s));
            dl->AddRectFilled(ImVec2(cx - 1.5f * s, o.y + kRulerY * s),
                              ImVec2(cx + 1.5f * s, o.y + (kRulerY + kRulerH) * s), clip_col,
                              1.f * s);
        };
        if (replay_ws->has_in())
            draw_clip_edge(clip_in_s);
        if (replay_ws->has_out())
            draw_clip_edge(clip_out_s);
    }
    // Kara translucent blue In/Out band (#range: rgba(47,92,183,0.42)) + 3 px #D4D4D8 grips (#gi/#go).
    anim_.loop_in_x = 0;
    anim_.loop_end_x = 0;
    if (show_loop_range) {
        const float px_in = std::round(o.x + draw_in_design * s);
        const float px_out = std::round(o.x + draw_out_design * s);
        const float bar_top = o.y + kRulerY * s;
        const float foot = o.y + (kRulerY + kRulerH) * s;
        const float bar_l = std::max(o.x + kTrackX * s, px_in);
        const float bar_r = std::min(o.x + track_end * s, px_out);
        if (bar_r > bar_l) {
            const bool bar_hot = loop_hover == 3 || anim_.drag == DragLoopMove;
            dl->AddRectFilled(ImVec2(bar_l, bar_top), ImVec2(bar_r, foot),
                              bar_hot ? IM_COL32(47, 92, 183, 132) : IM_COL32(47, 92, 183, 107));
        }
        if (draw_in_design >= kTrackX - 2 && draw_in_design <= track_end + 2) {
            const float gx = std::clamp(px_in, o.x + kTrackX * s + 1.5f * s,
                                        o.x + track_end * s - 1.5f * s);
            const bool in_hot = loop_hover == 1 || anim_.drag == DragLoopIn;
            const ImU32 mark = t::U32(in_hot ? t::text_primary : t::pin_kill);
            dl->AddRectFilled(ImVec2(gx - 1.5f * s, bar_top), ImVec2(gx + 1.5f * s, foot), mark,
                              1.f * s);
            anim_.loop_in_x = gx;
        }
        if (draw_out_design >= kTrackX - 2 && draw_out_design <= track_end + 2) {
            const float gx = std::clamp(px_out, o.x + kTrackX * s + 1.5f * s,
                                        o.x + track_end * s - 1.5f * s);
            const bool out_hot = loop_hover == 2 || anim_.drag == DragLoopOut;
            const ImU32 mark = t::U32(out_hot ? t::text_primary : t::pin_kill);
            dl->AddRectFilled(ImVec2(gx - 1.5f * s, bar_top), ImVec2(gx + 1.5f * s, foot), mark,
                              1.f * s);
            anim_.loop_end_x = gx;
        }
    }
    // Kara #end draggable length handle (10 x 20 px at x_of(eff_duration), index.html:132).
    if (transport && editable && end_x_design >= kTrackX - 10.f && end_x_design <= track_end + 2.f) {
        const float ex0 = std::clamp(end_x_design, kTrackX, track_end - 10.f);
        const ImVec2 e0 = screen(ex0, kRulerY);
        const ImVec2 e1 = screen(ex0 + 10.f, kRulerY + kRulerH);
        ImGui::SetCursorScreenPos(e0);
        ImGui::InvisibleButton("##anim-len-end", ImVec2(14.f * s, kRulerH * s));
        const bool ehov = ImGui::IsItemHovered();
        const bool eact = ImGui::IsItemActive();
        if (ehov || d.anim_len_dragging)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (ImGui::IsItemActivated() && anim_.drag == DragNone) {
            d.anim_len_dragging = true;
            d.anim_len_grab_x = io.MousePos.x;
            d.anim_len_origin = duration;
            d.anim_len_live = duration;
        }
        if (d.anim_len_dragging) {
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                d.anim_len_dragging = false;
            } else if (eact && ImGui::IsMouseDown(0)) {
                const float dx = (io.MousePos.x - d.anim_len_grab_x) / s;
                const float raw = d.anim_len_origin + float(double(dx) * px_time);
                d.anim_len_live =
                    std::clamp(std::round(raw * 10.f) / 10.f, float(anim::kDurationMin),
                               float(anim::kDurationMax));
                char ltip[32];
                std::snprintf(ltip, sizeof(ltip), "%.1f s", double(d.anim_len_live));
                k::ShowTooltipImmediate(ltip);
            } else {
                const float commit = d.anim_len_live;
                d.anim_len_dragging = false;
                if (std::abs(commit - d.anim_len_origin) > 0.05f) {
                    CameraPose p{};
                    p[0] = 0;
                    p[1] = double(commit);
                    d.send(EditorAction::SceneAnimTimeline, 0, &p);
                }
            }
        } else if (ehov) {
            k::ShowTooltip("Drag to change the timeline length");
        }
        dl->AddRectFilled(e0, e1,
                          (ehov || d.anim_len_dragging) ? IM_COL32(74, 74, 80, 255)
                                                        : IM_COL32(52, 52, 58, 255),
                          3.f * s, ImDrawFlags_RoundCornersRight);
        const ImU32 gcol = IM_COL32(166, 166, 166, 255);
        dl->AddRectFilled(ImVec2(e0.x + 3.f * s, e0.y + 6.f * s),
                          ImVec2(e0.x + 4.f * s, e0.y + 14.f * s), gcol);
        dl->AddRectFilled(ImVec2(e0.x + 6.f * s, e0.y + 6.f * s),
                          ImVec2(e0.x + 7.f * s, e0.y + 14.f * s), gcol);
    }
    dl->PopClipRect();

    // ----- Anim audio: beat pins along the ruler's bottom edge (taller on
    // every 4th, the bar's downbeat), and the named markers as downward
    // shield pins in the slim marker strip above the ruler, their tips landing
    // on the ruler at the marker's exact time. The strip sits clear of the
    // loop handles, ticks and second labels; markers show no tooltip.
    anim_.beat_pins_drawn = anim_.marker_flags_drawn = anim_.beat_lines_drawn = 0;
    anim_.marker_labels_drawn = 0;
    anim_.marker_hair_x = -1.0f;
    for (auto& rect : anim_.marker_rects)
        rect = ImVec4();
    if (anim_.marker_pending_index >= 0 &&
        (!audio || audio->sequence != anim_.marker_pending_seq ||
         unsigned(anim_.marker_pending_index) >= marker_count ||
         ImGui::GetTime() > anim_.marker_pending_until))
        anim_.marker_pending_index = -1;
    auto marker_time = [&](unsigned i) -> double {
        if (anim_.drag == DragMarker && int(i) == anim_.marker_drag_index)
            return anim_.marker_draft;
        if (int(i) == anim_.marker_pending_index)
            return anim_.marker_pending_time;
        return double(audio->markers[i].time_s);
    };
    if (beat_count) {
        dl->PushClipRect(screen(kTrackX, kRulerY), screen(track_end, kRulerY + kRulerH), true);
        const float foot = o.y + (kRulerY + kRulerH) * s;
        const ImU32 pin = IM_COL32(110, 110, 118, 220);
        const ImU32 downbeat = IM_COL32(166, 166, 174, 240);
        for (unsigned i = 0; i < beat_count; ++i) {
            const double time = double(audio->beats[i]);
            if (time < anim_.view_start - 1e-6 || time > anim_.view_end + 1e-6)
                continue;
            const bool bar = i % 4 == 0;
            const float px = std::round(o.x + x_of(time) * s) + .5f;
            dl->AddLine(ImVec2(px, foot - (bar ? kDownbeatPinH : kBeatPinH) * s), ImVec2(px, foot),
                        bar ? downbeat : pin, std::max(1.0f, s));
            ++anim_.beat_pins_drawn;
        }
        dl->PopClipRect();
    }
    if (marker_count) {
        // The visible pins, left to right (a label never runs into the next pin).
        struct PinAt {
            float x;  // design px
            unsigned index;
        };
        PinAt pins[kAnimMarkerRects];
        int pin_count = 0;
        for (unsigned i = 0; i < marker_count && int(i) < kAnimMarkerRects; ++i) {
            const double time = marker_time(i);
            if (time < anim_.view_start - 1e-6 || time > anim_.view_end + 1e-6)
                continue;
            pins[pin_count++] = {x_of(time), i};
        }
        std::sort(pins, pins + pin_count,
                  [](const PinAt& a, const PinAt& b) { return a.x < b.x; });
        const float strip_top = o.y + kMarkerStripY * s;
        const float strip_bottom = o.y + kRulerY * s;
        // A whisper of a lane behind the pins so the strip reads as its own row.
        dl->AddRectFilled(ImVec2(o.x + kTrackX * s, strip_top + 1.0f * s),
                          ImVec2(o.x + track_end * s, strip_bottom - 1.0f * s),
                          t::U32(ImVec4(t::bg_field.x, t::bg_field.y, t::bg_field.z, .35f)),
                          3 * s);
        dl->PushClipRect(ImVec2(o.x + (kTrackX - kMarkerPinHalfW - 1.0f) * s, strip_top),
                         ImVec2(o.x + (track_end + kMarkerPinHalfW + 1.0f) * s,
                                strip_bottom + 1.0f * s),
                         true);
        const ImVec4 gold = ImGui::ColorConvertU32ToFloat4(kFaceGold);
        const ImVec4 amber = t::Rgb(0xF2C76B);
        const float line_w = std::max(1.0f, std::round(s));
        for (int n = 0; n < pin_count; ++n) {
            const unsigned i = pins[n].index;
            const bool dragging = anim_.drag == DragMarker && int(i) == anim_.marker_drag_index;
            const bool hot = dragging || (anim_.drag == DragNone && marker_hit == int(i));
            const float cx = std::round(o.x + pins[n].x * s);
            const float half = std::round(kMarkerPinHalfW * s);
            const float top = std::round(strip_top + 1.5f * s);
            const float tip = strip_bottom;
            const float shoulder = std::round(top + kMarkerPinBodyH * s);
            ImVec4 fill = t::Mix(gold, amber, .35f);
            if (!editable)
                fill = t::Mix(t::text_dim, gold, .55f);
            if (hot)
                fill = t::Mix(amber, t::Rgb(0xFFF1C9), dragging ? .45f : .3f);
            const ImVec2 shield[5]{ImVec2(cx - half, top), ImVec2(cx + half, top),
                                   ImVec2(cx + half, shoulder), ImVec2(cx, tip),
                                   ImVec2(cx - half, shoulder)};
            dl->AddConvexPolyFilled(shield, 5, t::U32(fill));
            // A crisp dark keyline so the pin pops on the dark header, and a
            // warm 1 px highlight along its top.
            dl->AddPolyline(shield, 5, t::U32(t::Rgb(0x0B0C0F, .85f)), ImDrawFlags_Closed,
                            line_w);
            dl->AddLine(ImVec2(cx - half + line_w, top + line_w),
                        ImVec2(cx + half - line_w, top + line_w),
                        t::U32(t::Rgb(0xFFF6DC, hot ? .85f : .55f)), line_w);
            anim_.marker_rects[i] = ImVec4(cx - half, top, cx + half, tip);
            ++anim_.marker_flags_drawn;
            if (hot)
                anim_.marker_hair_x = cx;
            // The label (or, while dragging, the live time) right of the pin,
            // elided before the next pin and never past the track.
            char text[32];
            if (dragging)
                std::snprintf(text, sizeof(text), "%.2f s", anim_.marker_draft);
            else
                std::snprintf(text, sizeof(text), "%s", audio->markers[i].label);
            if (!text[0])
                continue;
            const float label_x = pins[n].x + kMarkerPinHalfW + 2.0f;
            const float limit_x =
                (n + 1 < pin_count ? pins[n + 1].x - kMarkerPinHalfW - 3.0f : track_end - 2.0f);
            const float room = limit_x - label_x;
            if (room < 10.0f)
                continue;
            if (k::TextWidth(text, k::Role::Chip) > room) {
                // Elide on a UTF-8 boundary with a trailing ellipsis.
                static constexpr char kEllipsis[] = "\xE2\x80\xA6";
                std::size_t keep = std::strlen(text);
                char elided[40];
                bool fits = false;
                while (keep > 0) {
                    --keep;
                    while (keep > 0 && (static_cast<unsigned char>(text[keep]) & 0xC0) == 0x80)
                        --keep;
                    std::snprintf(elided, sizeof(elided), "%.*s%s", int(keep), text, kEllipsis);
                    if (keep >= 1 && k::TextWidth(elided, k::Role::Chip) <= room) {
                        fits = true;
                        break;
                    }
                }
                if (!fits)
                    continue;
                std::snprintf(text, sizeof(text), "%s", elided);
            }
            const ImVec4 ink = hot ? t::Rgb(0xFFF1C9) : t::Mix(t::text_muted, gold, .55f);
            k::PaintText(dl, k::Role::Chip, text,
                         ImVec2(o.x + label_x * s, strip_top + .5f * s), kMarkerStripH,
                         t::U32(ink));
            ++anim_.marker_labels_drawn;
        }
        dl->PopClipRect();
    }
    // Snap to beats on: very faint beat hairlines across the lanes.
    if (audio_snap && beat_count) {
        dl->PushClipRect(screen(kTrackX, kLanesY), screen(track_end, lanes_bottom), true);
        const ImU32 hair = IM_COL32(255, 255, 255, 15);
        const ImU32 bar_hair = IM_COL32(255, 255, 255, 28);
        const double min_gap = 4.0 * px_time;  // never denser than one line per 4 px
        double last = -1e9;
        for (unsigned i = 0; i < beat_count; ++i) {
            const double time = double(audio->beats[i]);
            if (time < anim_.view_start - 1e-6 || time > anim_.view_end + 1e-6)
                continue;
            if (time - last < min_gap && i % 4 != 0)
                continue;
            last = time;
            const float px = std::round(o.x + x_of(time) * s) + .5f;
            dl->AddLine(ImVec2(px, o.y + kLanesY * s), ImVec2(px, o.y + lanes_bottom * s),
                        i % 4 == 0 ? bar_hair : hair, std::max(1.0f, s));
            ++anim_.beat_lines_drawn;
        }
        dl->PopClipRect();
    }

    // ----- The multi-bus audio rows (Shift+M), in the lanes after the actors
    // and before Stage FX (Kara #tracks order), scrolling with them:
    // Music (36 px, the neutral waveform with its duck bite) -> Voice (36 px,
    // auto-collapsed until clips exist) -> SFX (36 px, the same) -> Face (18 px,
    // gold bottom-anchored bars). Gutter: Duck (Music), Solo S and Mute.
    anim_.wave_bars_drawn = anim_.face_bars_drawn = 0;
    anim_.wave_hi_res = false;
    anim_.wave_rect = anim_.voice_rect = anim_.sfx_rect = anim_.face_rect = ImVec4();
    const float audio_vis_top = std::max(audio_y - anim_.scroll, kLanesY);
    const float audio_vis_bot = std::min(audio_y - anim_.scroll + drawer_h, lanes_bottom);
    if (drawer_h > 0.0f && audio_vis_bot > audio_vis_top) {
        const float band_top = audio_y - anim_.scroll;
        const float wave_bottom = band_top + std::max(0.0f, wave_h - 2.0f);
        const float voice_top = band_top + wave_h;
        const float voice_bottom = voice_top + std::max(0.0f, voice_h - 2.0f);
        const float sfx_top = voice_top + voice_h;
        const float sfx_bottom = sfx_top + std::max(0.0f, sfx_h - 2.0f);
        const float face_top = sfx_top + sfx_h;
        const float face_bottom = face_top + std::max(0.0f, face_h - 2.0f);

        const bool music_muted_flag = (bus && bus->music_muted()) || (audio && audio->muted());
        const bool voice_muted_flag = bus && bus->voice_muted();
        const bool sfx_muted_flag = bus && bus->sfx_muted();
        const bool music_solo = bus && bus->music_solo();
        const bool voice_solo = bus && bus->voice_solo();
        const bool sfx_solo = bus && bus->sfx_solo();
        const bool any_solo = music_solo || voice_solo || sfx_solo;
        const bool music_eff_muted = music_muted_flag || (any_solo && !music_solo);
        const bool voice_eff_muted = voice_muted_flag || (any_solo && !voice_solo);
        const bool sfx_eff_muted = sfx_muted_flag || (any_solo && !sfx_solo);
        const bool duck_active =
            bus && bus->auto_duck() && voice_clip_count > 0 && !voice_eff_muted;
        const float duck_depth_db = bus ? bus->duck_amount_db : -12.0f;
        const float duck_scale =
            std::clamp(std::pow(10.0f, duck_depth_db / 20.0f), 0.06f, 0.90f);

        auto send_bus_op = [&](unsigned op, double a1 = 0.0, double a2 = 0.0) {
            if (!editable || !transport)
                return;
            CameraPose p{};
            p[0] = double(op);
            p[1] = a1;
            p[2] = a2;
            d.send(EditorAction::SceneAnimAudio, 0.0, &p);
        };

        // Kara .sm buttons (index.html .lab .sm): 20 x 20, r4, 2 px apart,
        // ending 6 px before the lanes; #8B8B93 glyphs, white on a #1C1C1F
        // hover, white on #29292D when on (.on, the prototype's own on-state).
        // The audio rows have no row lock in 0.9.1, so Solo and Mute take the
        // last two slots (112..132, 134..154). The look is drawn at x0..x0+w;
        // the hit band hx0..hx1 (20 px tall) keeps at least 0.9.1's reach.
        // `text` replaces the glyph (the Duck depth). Returns 1 on a left
        // click, 2 on a right click.
        auto sm_button = [&](const char* id, float x0, float w, float hx0, float hx1,
                             float cy_design, bool on, const char* tip, int glyph,
                             const char* text = nullptr) -> int {
            const ImRect hit(screen(hx0, cy_design - 10.0f), screen(hx1, cy_design + 10.0f));
            ImGui::SetCursorScreenPos(hit.Min);
            ImGui::InvisibleButton(id, hit.GetSize());
            const bool hv = ImGui::IsItemHovered();
            const int clicked = ImGui::IsItemClicked(0) ? 1 : ImGui::IsItemClicked(1) ? 2 : 0;
            const ImRect r(anim_px_snap(screen(x0, cy_design - 10.0f)),
                           anim_px_snap(screen(x0 + w, cy_design + 10.0f)));
            if (on)
                dl->AddRectFilled(r.Min, r.Max, t::U32(t::button_default), 4.0f * s);
            else if (hv)
                dl->AddRectFilled(r.Min, r.Max, t::U32(t::Rgb(0x1C1C1F)), 4.0f * s);
            const ImU32 ink = t::U32(on || hv ? t::text_primary : t::text_dim);
            const ImVec2 c = r.GetCenter();
            const ImVec2 box(c.x - 8.0f * s, c.y - 8.0f * s);
            if (text) {  // .sm text (Inter 500 11, like S)
                const float tw = k::TextWidth(text, k::Role::Chip) * s;
                k::PaintText(dl, k::Role::Chip, text,
                             ImVec2(std::round(c.x - tw * .5f), c.y - 7.0f * s), 14, ink);
            } else if (glyph == 0) {  // S
                const float sw = k::TextWidth("S", k::Role::Chip) * s;
                k::PaintText(dl, k::Role::Chip, "S", ImVec2(c.x - sw * .5f, c.y - 7.0f * s), 14,
                             ink);
            } else if (glyph == 1) {  // vol
                rail_icons::StrokeSvg(dl,
                                      "M3 6.2 L5.2 6.2 L8.5 3.5 L8.5 12.5 L5.2 9.8 L3 9.8 Z "
                                      "M11 6 C12.018 7.138 12.018 8.862 11 10",
                                      box, s, std::max(1.0f, s), ink, true);
            } else {  // duck: a level with a dip under the voice
                rail_icons::StrokeSvg(dl, "M2.5 6.5 L5 6.5 L6.5 10 L9.5 10 L11 6.5 L13.5 6.5",
                                      box, s, std::max(1.0f, s), ink, true);
            }
            if (hv)
                k::ShowTooltip(tip);
            return clicked;
        };
        auto draw_bus_micro = [&](const char* id_sfx, float cy_design, unsigned bus_id,
                                  bool solo_on, bool muted_on) {
            char sid[32], mid[32];
            std::snprintf(sid, sizeof(sid), "##bus-solo-%s", id_sfx);
            std::snprintf(mid, sizeof(mid), "##bus-mute-%s", id_sfx);
            // Hit bands cover 0.9.1's Solo 116..132 and Mute 135..154 (16 / 18 px tall).
            if (sm_button(sid, 112.0f, 20.0f, 112.0f, 133.0f, cy_design, solo_on,
                          solo_on ? "Clear bus solo." : "Solo this audio bus.", 0) == 1)
                send_bus_op(kAnimAudioToggleBusSolo, double(bus_id));
            if (sm_button(mid, 134.0f, 20.0f, 133.0f, 154.0f, cy_design, muted_on,
                          muted_on ? "Unmute this audio bus." : "Mute this audio bus.", 1) == 1)
                send_bus_op(kAnimAudioToggleBusMute, double(bus_id));
        };
        // One 1 px #29292D border under each audio row (Kara .trk).
        auto row_border = [&](float row_bottom) {
            const float th = std::max(1.0f, std::round(s));
            const float line_y = std::round(o.y + row_bottom * s) - th;
            dl->AddRectFilled(ImVec2(o.x + 20.0f * s, line_y), ImVec2(o.x + track_end * s, line_y + th),
                              t::U32(t::border_default));
        };
        // The 0.9.1 "MUTED" cue at the lane's right end, in Kara's danger red.
        auto muted_cue = [&](float cy_design) {
            const float mw = k::TextWidth("MUTED", k::Role::Small) * s;
            k::PaintText(dl, k::Role::Small, "MUTED",
                         ImVec2(o.x + (track_end - 8.0f) * s - mw, o.y + (cy_design - 7.0f) * s),
                         14, t::U32(ImVec4(t::danger.x, t::danger.y, t::danger.z, .75f)));
        };

        auto duck_gain_at_time = [&](double t_sec) -> float {
            if (!duck_active || !bus)
                return 1.0f;
            float min_g = 1.0f;
            for (unsigned ci = 0; ci < bus->clip_count && ci < kAnimBusMaxClips; ++ci) {
                const auto& c = bus->clips[ci];
                if (!c.is_voice() || c.muted() || c.duration_s <= 0.0f)
                    continue;
                const double c0 = double(c.start_s);
                const double c1 = c0 + double(c.duration_s);
                if (t_sec < c0 - 0.14 || t_sec > c1 + 0.28)
                    continue;
                auto sstep = [](double e0, double e1, double x) {
                    const double u = std::clamp((x - e0) / (e1 - e0), 0.0, 1.0);
                    return float(u * u * (3.0 - 2.0 * u));
                };
                const float att = sstep(c0 - 0.12, c0 + 0.04, t_sec);
                const float rel = 1.0f - sstep(c1 - 0.04, c1 + 0.24, t_sec);
                const float active_w = std::min(att, rel);
                const float g = 1.0f - (1.0f - duck_scale) * active_w;
                if (g < min_g)
                    min_g = g;
            }
            return min_g;
        };

        // ImGui's clip (not only the draw list's): the rows' buttons and clip
        // pills cannot be hovered or clicked while scrolled out of the lanes.
        ImGui::PushClipRect(screen(4, audio_vis_top), screen(track_end, audio_vis_bot), true);

        // ---- 1. Music row (Kara .trk: 36 px, note icon + "Music", the
        //      waveform #8B8B93 at 60 % across the row, no trough) ----
        if (wave_h > 2.0f) {
            row_border(band_top + wave_h);
            anim_.wave_rect = ImVec4(o.x + kTrackX * s, o.y + band_top * s, o.x + track_end * s,
                                     o.y + wave_bottom * s);
            if (wave_h >= 16.0f) {
                const float row_cy = (band_top + wave_bottom) * .5f;
                draw_anim_row_icon(dl, screen(kLabIconX, row_cy), s, 5,
                                   t::U32(music_eff_muted ? t::text_dim : t::text_muted));
                k::PaintText(dl, k::Role::Body, "Music", screen(kLabTextX, row_cy - 8.0f), 16,
                             t::U32(music_eff_muted ? t::text_dim : t::Rgb(0xD4D4D8)));
                // 0.9.1's gutter zone x 20..100 opens Audio & markers on a
                // right-click (as in 0.9.1, also over the Duck button's left part).
                if (in_drawer_gutter && mouse_y >= band_top && mouse_y <= wave_bottom &&
                    mouse_x >= 20.f && mouse_x < 100.f && ImGui::IsMouseClicked(1))
                    ImGui::OpenPopup("##anim-audio-menu");
                // 0.9.1's auto-duck toggle as a third .sm button (left-click
                // toggles, right-click cycles the depth). On, it reads its
                // depth ("-12", 0.9.1's "-12 dB" pill; the unit is in the
                // tip): the row has no room for the unit between the name and S.
                // Hit band x 80..112 (0.9.1's pill began at 80; S owns 112 on).
                const bool duck_on = bus && bus->auto_duck();
                char duck_tip[160];
                std::snprintf(duck_tip, sizeof(duck_tip),
                              "Auto-duck Music under Voice: %s (%.0f dB).\n"
                              "Left-click: toggle. Right-click: cycle depth (-6 / -12 / -18 / -24 dB).",
                              duck_on ? "on" : "off", double(duck_depth_db));
                char duck_txt[12];
                std::snprintf(duck_txt, sizeof(duck_txt), "%.0f", double(duck_depth_db));
                const float duck_w =
                    duck_on
                        ? std::max(20.0f, std::ceil(k::TextWidth(duck_txt, k::Role::Chip)) + 8.0f)
                        : 20.0f;
                const int duck_click =
                    sm_button("##bus-duck-pill", 110.0f - duck_w, duck_w, 80.0f, 112.0f, row_cy,
                              duck_on, duck_tip, 2, duck_on ? duck_txt : nullptr);
                if (duck_click == 1)
                    send_bus_op(kAnimAudioCycleDuck, 0.0);
                else if (duck_click == 2)
                    send_bus_op(kAnimAudioCycleDuck, 1.0);
                draw_bus_micro("music", row_cy, 0u, music_solo, music_muted_flag);
            }
            const auto wave_hi = audio_loaded ? editor_anim_wave_snapshot() : nullptr;
            const unsigned hi_bins =
                wave_hi ? std::min<unsigned>(wave_hi->bin_count, unsigned(kAnimWaveBins)) : 0u;
            const bool use_hi = hi_bins > 1;
            const unsigned bins =
                use_hi ? hi_bins : audio_loaded ? unsigned(audio->peak_count) : 0u;
            anim_.wave_hi_res = use_hi;
            if (bins && audio->duration_s > 0.0f) {
                const double a0 = double(audio->offset_s);
                const double a1 = a0 + double(audio->duration_s);
                const float mid_y = std::round(o.y + (band_top + wave_bottom) * .5f * s);
                const float half = std::max(1.0f, (wave_bottom - band_top) * .5f * (13.2f / 14.0f)) * s;
                const float x_from = std::max(kTrackX, x_of(a0));
                const float x_to = std::min(track_end, x_of(a1));
                const bool hi_rms = use_hi && wave_hi->has_rms();
                auto peak_at = [&](unsigned i) {
                    return float(use_hi ? wave_hi->peaks[i] : audio->peaks[i]) * (1.0f / 255.0f);
                };
                auto rms_at = [&](unsigned i) {
                    return hi_rms ? float(wave_hi->rms[i]) * (1.0f / 255.0f) : 0.62f * peak_at(i);
                };
                // Kara #t-wave: one filled envelope, #8B8B93 at 60 %, mirrored
                // about the row's middle and nearly its full height. 0.9.1's
                // reading aids stay, in the same neutral greys: what already
                // played (left of the playhead) is lighter (#A6A6A6) than what
                // is ahead, and a brighter RMS core runs inside the peaks. The
                // duck ghost shows the un-ducked level behind it; muted music
                // fades to 30 %.
                const float env_a = music_eff_muted ? .3f : .6f;
                const ImU32 env_ahead = t::U32(t::Rgb(0x8B8B93, env_a));
                const ImU32 env_played = t::U32(t::Rgb(0xA6A6A6, env_a));
                const ImVec4 core_ahead_c = t::Rgb(0xA6A6A6, music_eff_muted ? .22f : .5f);
                const ImVec4 core_played_c = t::Rgb(0xD4D4D8, music_eff_muted ? .26f : .66f);
                auto edge_of = [](ImVec4 c) {
                    c.w *= .35f;
                    return t::U32(c);
                };
                const ImU32 core_ahead = t::U32(core_ahead_c),
                            core_ahead_edge = edge_of(core_ahead_c);
                const ImU32 core_played = t::U32(core_played_c),
                            core_played_edge = edge_of(core_played_c);
                const ImU32 ghost_col = t::U32(t::Rgb(0x8B8B93, .2f));
                const float px_from = std::floor(o.x + x_from * s);
                const float px_to = std::ceil(o.x + x_to * s);
                const double bins_d = double(bins);
                const double audio_span = std::max(1e-6, a1 - a0);
                for (float px = px_from; px < px_to; px += 1.0f) {
                    const double t0 = time_of(px), t1 = time_of(px + 1.0f);
                    if (t1 <= a0 || t0 >= a1)
                        continue;
                    const double f0 = (t0 - a0) / audio_span * bins_d;
                    const double f1 = (t1 - a0) / audio_span * bins_d;
                    float peak = 0.0f, rms = 0.0f;
                    if (f1 - f0 < 1.0) {
                        const double fc = std::clamp((f0 + f1) * .5 - .5, 0.0, bins_d - 1.0);
                        const unsigned i0 = unsigned(fc);
                        const unsigned i1 = std::min(bins - 1, i0 + 1);
                        const float w = float(fc - double(i0));
                        peak = peak_at(i0) + (peak_at(i1) - peak_at(i0)) * w;
                        rms = rms_at(i0) + (rms_at(i1) - rms_at(i0)) * w;
                    } else {
                        const unsigned i0 =
                            unsigned(std::clamp(std::floor(f0), 0.0, bins_d - 1.0));
                        const unsigned i1 = std::max(
                            i0, unsigned(std::clamp(std::ceil(f1) - 1.0, 0.0, bins_d - 1.0)));
                        float sum = 0.0f;
                        for (unsigned i = i0; i <= i1; ++i) {
                            peak = std::max(peak, peak_at(i));
                            sum += rms_at(i);
                        }
                        rms = sum / float(i1 - i0 + 1);
                    }
                    rms = std::min(rms, peak);
                    const double t_mid = (t0 + t1) * .5;
                    const bool played = t_mid <= now;
                    const float dgain = duck_gain_at_time(t_mid);
                    if (dgain < 0.96f) {
                        const float h_raw = std::max(.5f, half * peak);
                        dl->AddRectFilled(ImVec2(px, mid_y - h_raw),
                                          ImVec2(px + 1.0f, mid_y + h_raw), ghost_col);
                    }
                    const float hp = std::max(.5f, half * peak * dgain);
                    const float hr = half * rms * dgain;
                    dl->AddRectFilled(ImVec2(px, mid_y - hp), ImVec2(px + 1.0f, mid_y + hp),
                                      played ? env_played : env_ahead);
                    if (hr >= .5f) {
                        const ImU32 core = played ? core_played : core_ahead;
                        const ImU32 edge = played ? core_played_edge : core_ahead_edge;
                        dl->AddRectFilledMultiColor(ImVec2(px, mid_y - hr),
                                                    ImVec2(px + 1.0f, mid_y), edge, edge, core,
                                                    core);
                        dl->AddRectFilledMultiColor(ImVec2(px, mid_y),
                                                    ImVec2(px + 1.0f, mid_y + hr), core, core,
                                                    edge, edge);
                    }
                    ++anim_.wave_bars_drawn;
                }
            } else if (wave_h >= 16.0f) {
                // Kara's one hint look (.lib-notice): #17171A, 1 px #29292D,
                // r4, the 13 px (i) 10 px in, Inter 12 #8B8B93 8 px after it;
                // 28 px tall to sit inside the 36 px row.
                const char* hint = "Import music or open Library > Audio for stock voicelines & SFX.";
                const float box_h = 28.0f;
                const float box_w = std::min(track_end - kTrackX - 24.0f,
                                             std::ceil(k::TextWidth(hint, k::Role::Body)) + 45.0f);
                const float bx = kTrackX + 12.0f;
                const float by = (band_top + wave_bottom - box_h) * .5f;
                const ImVec2 b0 = anim_px_snap(screen(bx, by)),
                             b1 = anim_px_snap(screen(bx + box_w, by + box_h));
                dl->AddRectFilled(b0, b1, t::U32(t::bg_field_soft), 4.0f * s);
                anim_crisp_rim(dl, b0, b1, t::U32(t::border_default), 4.0f * s,
                               ImDrawFlags_RoundCornersAll, std::max(1.0f, std::round(s)));
                k::StaticInfoIcon(dl, ImVec2(b0.x + 10.0f * s, b0.y + 7.5f * s), t::U32(t::text_dim));
                k::PaintFit(dl, k::Role::Body, hint, ImVec2(b0.x + 31.0f * s, b0.y + 6.0f * s), 16,
                            t::U32(t::text_dim), (box_w - 41.0f) * s);
            }
            if (music_eff_muted && wave_h >= 16.0f)
                muted_cue((band_top + wave_bottom) * .5f);
        }

        // The Voice and SFX rows (Kara .trk.snd): a plain 36 px row (no
        // trough), its clips the neutral .clip (#29292D, 1 px #45454B, Inter
        // 11 #D4D4D8, 22 px) carrying 0.9.1's waveform.
        auto draw_bus_lane = [&](const char* bus_name, const char* id_tag, unsigned bus_id,
                                 bool want_voice, float ltop, float lbot, float lh,
                                 bool eff_muted, bool solo_on, bool muted_flag,
                                 ImVec4& out_rect) {
            if (lh <= 2.0f || !bus)
                return;
            row_border(lbot + 2.0f);
            out_rect = ImVec4(o.x + kTrackX * s, o.y + ltop * s, o.x + track_end * s, o.y + lbot * s);
            const float cy = (ltop + lbot) * .5f;
            if (lh >= 16.0f) {
                draw_anim_row_icon(dl, screen(kLabIconX, cy), s, 5,
                                   t::U32(eff_muted ? t::text_dim : t::text_muted));
                k::PaintText(dl, k::Role::Body, bus_name, screen(kLabTextX, cy - 8.0f), 16,
                             t::U32(eff_muted ? t::text_dim : t::Rgb(0xD4D4D8)));
                draw_bus_micro(id_tag, cy, bus_id, solo_on, muted_flag);
            }
            for (unsigned ci = 0; ci < bus->clip_count && ci < kAnimBusMaxClips; ++ci) {
                const auto& c = bus->clips[ci];
                if (want_voice ? !c.is_voice() : !c.is_sfx())
                    continue;
                const bool dragging_this = anim_.bus_drag_clip_id == int(c.clip_id);
                auto snap_bus_time = [&](double raw_t) -> double {
                    if (!io.KeyShift)
                        return raw_t;
                    const double span = std::max(0.1, anim_.view_end - anim_.view_start);
                    const double tol = (8.0 / std::max(1.0f, track_end - kTrackX)) * span;
                    double best = raw_t;
                    double best_d = tol;
                    auto try_target = [&](double cand) {
                        if (cand < 0.0 || cand > kAnimAudioTimeLimit)
                            return;
                        const double d = std::abs(cand - raw_t);
                        if (d < best_d) {
                            best_d = d;
                            best = cand;
                        }
                    };
                    try_target(0.0);
                    try_target(now);
                    std::vector<double> marks;
                    add_audio_marks(marks, kAnimAudioTimeLimit);
                    for (double m : marks)
                        try_target(m);
                    const double self_dur = std::max(0.0, double(c.duration_s));
                    for (unsigned oj = 0; oj < bus->clip_count && oj < kAnimBusMaxClips; ++oj) {
                        if (oj == ci)
                            continue;
                        const auto& oc = bus->clips[oj];
                        if (want_voice ? !oc.is_voice() : !oc.is_sfx())
                            continue;
                        const double o0 = double(oc.start_s);
                        const double o1 = o0 + std::max(0.0, double(oc.duration_s));
                        try_target(o0);
                        try_target(o1);
                        if (self_dur > 0.0)
                            try_target(o0 - self_dur);
                    }
                    return best;
                };
                const double c0 = dragging_this ? snap_bus_time(anim_.bus_drag_start)
                                                : double(c.start_s);
                const double c1 = c0 + std::max(0.15, double(c.duration_s));
                if (!dragging_this && (c1 < anim_.view_start || c0 > anim_.view_end))
                    continue;
                const float x0 = std::max(kTrackX, x_of(c0));
                const float x1 = std::min(track_end, x_of(c1));
                if (!dragging_this && x1 - x0 < 3.0f)
                    continue;
                // .clip: max(20, row - 14) tall, centred in the row (7 px in a
                // 36 px row, like the character clips) on whole pixels. The
                // pill keeps 0.9.1's grab height (the row less 1.5 px).
                const float row_h = lbot + 2.0f - ltop;
                const float clip_h = std::max(20.0f, row_h - 14.0f);
                const float clip_y = ltop + std::round((row_h - clip_h) * .5f);
                const ImRect pr(anim_px_snap(screen(x0, clip_y)),
                                anim_px_snap(screen(std::max(x0 + 3.0f, x1), clip_y + clip_h)));
                const ImRect grab(screen(x0, ltop + 1.5f),
                                  screen(std::max(x0 + 3.0f, x1), lbot - 1.5f));
                ImGui::PushID(int(c.clip_id) + 30000);
                ImGui::SetCursorScreenPos(grab.Min);
                ImGui::InvisibleButton("##bus-clip", grab.GetSize());
                const bool hov = ImGui::IsItemHovered();
                if (editable && transport && ImGui::IsItemClicked(0)) {
                    anim_.bus_drag_clip_id = int(c.clip_id);
                    anim_.bus_drag_origin = anim_.bus_drag_start = double(c.start_s);
                    anim_.bus_drag_moved = false;
                }
                if (dragging_this) {
                    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                        ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                        anim_.bus_drag_start = anim_.bus_drag_origin;
                        anim_.bus_drag_clip_id = 0;
                        anim_.bus_drag_moved = false;
                    } else if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                        if (io.MouseDelta.x != 0.0f) {
                            const double dt =
                                (io.MouseDelta.x / std::max(1.0f, (track_end - kTrackX) * s)) *
                                std::max(0.1, anim_.view_end - anim_.view_start);
                            anim_.bus_drag_start =
                                std::clamp(anim_.bus_drag_start + dt, 0.0, kAnimAudioTimeLimit);
                            if (std::abs(anim_.bus_drag_start - anim_.bus_drag_origin) > 1e-4)
                                anim_.bus_drag_moved = true;
                        }
                    } else {
                        if (anim_.bus_drag_moved) {
                            const double final_t = snap_bus_time(anim_.bus_drag_start);
                            send_bus_op(kAnimAudioMoveClip, double(c.clip_id),
                                        std::round(final_t * 100.0) / 100.0);
                        }
                        anim_.bus_drag_clip_id = 0;
                        anim_.bus_drag_moved = false;
                    }
                } else if (editable && transport && hov) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                }
                if (editable && transport && !dragging_this && hov && ImGui::IsMouseClicked(1)) {
                    anim_.bus_menu_clip_id = int(c.clip_id);
                    std::snprintf(anim_.bus_menu_clip_label, sizeof(anim_.bus_menu_clip_label),
                                  "%s", c.label);
                    ImGui::OpenPopup("##anim-bus-clip-menu");
                }
                // Muted clips (0.9.1) fade like a locked row (.42).
                const bool cmuted = eff_muted || c.muted();
                const float ca = cmuted ? .42f : 1.0f;
                auto fade = [&](ImVec4 v) {
                    v.w *= ca;
                    return t::U32(v);
                };
                const ImVec4 ecol = dragging_this ? t::text_primary
                                    : hov         ? t::text_dim
                                                  : t::Rgb(0x45454B);
                const float rim_th = std::max(1.0f, std::round(s));
                dl->AddRectFilled(pr.Min, pr.Max, fade(t::button_default), 4.0f * s);
                // 0.9.1's per-clip waveform (DLYBUS01 peaks over the clip's
                // length; a missing peak keeps 0.9.1's soft placeholder hump),
                // mirrored about the clip's middle inside the rim, in the
                // prototype's neutral greys: lighter where it already played
                // (left of the playhead), a brighter core inside the peaks.
                // Users find speech in a Voice clip by this shape. It starts
                // after the clip's name, so the label stays a plain prototype
                // .clip label (#D4D4D8 on the clip fill).
                const float pw_design = x1 - x0;
                const bool show_label = pw_design >= 22.0f && c.label[0];
                const float label_fit_w = (pw_design - 18.0f) * s;
                // When the name is cut or leaves under 12 px, the shape runs the
                // clip's whole length as a quiet 5 px band along its bottom
                // instead, so short clips keep their shape and the name stays clear.
                const float label_text_w = show_label ? k::TextWidth(c.label, k::Role::Small) * s : 0.0f;
                const float label_end = pr.Min.x + 9.0f * s + label_text_w + 6.0f * s;
                const bool wave_after_label = !show_label || (label_text_w <= label_fit_w &&
                                                              pr.Max.x - rim_th - label_end >= 12.0f * s);
                {
                    const float wx0 = std::max({pr.Min.x + rim_th, o.x + kTrackX * s,
                                                (show_label && wave_after_label) ? std::round(label_end)
                                                                                 : pr.Min.x});
                    const float wx1 = pr.Max.x - rim_th;
                    const float wy1 = pr.Max.y - rim_th - 1.0f;
                    const float wy0 = wave_after_label ? pr.Min.y + rim_th + 1.0f
                                                       : std::max(pr.Min.y + rim_th + 1.0f,
                                                                  wy1 - 5.0f * s);
                    const double dur = std::max(1e-3, double(c.duration_s));
                    if (wx1 > wx0 + 2.0f && wy1 > wy0 + 3.0f) {
                        const float pmid = std::round((wy0 + wy1) * .5f);
                        const float half_h = std::max(1.0f, (wy1 - wy0) * .5f);
                        // Kept quieter than Music's.
                        const ImU32 env_lit = fade(t::Rgb(0xA6A6A6, .36f));
                        const ImU32 env_dim = fade(t::Rgb(0x8B8B93, .3f));
                        const ImU32 core_lit = fade(t::Rgb(0xD4D4D8, .24f));
                        const ImU32 core_dim = fade(t::Rgb(0xA6A6A6, .2f));
                        for (float px = std::floor(wx0); px < std::ceil(wx1); px += 1.0f) {
                            const double tp = time_of(px + .5f);
                            const float u = float(std::clamp((tp - c0) / dur, 0.0, 1.0));
                            if (tp < c0 || tp > c0 + dur)
                                continue;
                            const float pos = u * float(kAnimBusPeaks - 1);
                            const unsigned b0 = unsigned(pos);
                            const unsigned b1 =
                                std::min<unsigned>(unsigned(kAnimBusPeaks - 1), b0 + 1);
                            const float frac = pos - float(b0);
                            const float hump = 0.28f + 0.55f * std::sin(u * 3.14159f);
                            const float v0 = c.peaks[b0] ? float(c.peaks[b0]) / 255.0f : hump;
                            const float v1 = c.peaks[b1] ? float(c.peaks[b1]) / 255.0f : hump;
                            const float norm = v0 + (v1 - v0) * frac;
                            const float hp = std::max(1.0f, norm * half_h);
                            const float hr = std::max(.6f, hp * .45f);
                            const bool pl = !cmuted && tp <= now;
                            dl->AddRectFilled(ImVec2(px, pmid - hp), ImVec2(px + 1.0f, pmid + hp),
                                              pl ? env_lit : env_dim);
                            dl->AddRectFilled(ImVec2(px, pmid - hr), ImVec2(px + 1.0f, pmid + hr),
                                              pl ? core_lit : core_dim);
                        }
                    }
                }
                if (show_label) {
                    dl->PushClipRect(pr.Min, pr.Max, true);
                    const ImVec2 at(pr.Min.x + 9.0f * s, (pr.Min.y + pr.Max.y) * .5f - 7.5f * s);
                    k::PaintFit(dl, k::Role::Small, c.label, at, 15, fade(t::Rgb(0xD4D4D8)),
                                label_fit_w);
                    dl->PopClipRect();
                }
                anim_crisp_rim(dl, pr.Min, pr.Max, fade(ecol), 4.0f * s,
                               ImDrawFlags_RoundCornersAll, rim_th);
                if (dragging_this) {
                    char tpill[24];
                    std::snprintf(tpill, sizeof(tpill), "%.2f s", c0);
                    const float tw = (k::TextWidth(tpill, k::Role::Chip) + 8.0f) * s;
                    const float th = 14.0f * s;
                    const float px0 = std::clamp(pr.Min.x, o.x + kTrackX * s,
                                                 o.x + track_end * s - tw);
                    const ImRect tr(ImVec2(px0, pr.Min.y - th - 2.0f * s),
                                    ImVec2(px0 + tw, pr.Min.y - 2.0f * s));
                    dl->AddRectFilled(tr.Min, tr.Max, t::U32(t::bg_window), 3.5f * s);
                    dl->AddRect(tr.Min, tr.Max, t::U32(t::Rgb(0x5D5D5D)), 3.5f * s, 0, s);
                    k::PaintText(dl, k::Role::Chip, tpill,
                                 ImVec2(tr.Min.x + 4.0f * s, tr.Min.y + 1.0f * s), 12,
                                 t::U32(t::text_primary));
                }
                if (hov && !dragging_this) {
                    char tip[112];
                    std::snprintf(tip, sizeof(tip),
                                  "%s (%.2f s \xC2\xB7 %.2f s)\nDrag to move (Shift snaps) \xC2\xB7 Right-click to delete",
                                  c.label[0] ? c.label : bus_name, c0, double(c.duration_s));
                    k::ShowTooltip(tip);
                }
                ImGui::PopID();
            }
            if (eff_muted && lh >= 16.0f)
                muted_cue(cy);
        };

        // ---- 2. Voice row (36 px, auto-collapsed until clips land) ----
        draw_bus_lane("Voice", "voice", 1u, true, voice_top, voice_bottom, voice_h,
                      voice_eff_muted, voice_solo, voice_muted_flag, anim_.voice_rect);

        // ---- 3. SFX row (36 px, auto-collapsed until clips land) ----
        draw_bus_lane("SFX", "sfx", 2u, false, sfx_top, sfx_bottom, sfx_h, sfx_eff_muted,
                      sfx_solo, sfx_muted_flag, anim_.sfx_rect);
        if (anim_.bus_drag_clip_id != 0 && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            anim_.bus_drag_clip_id = 0;
            anim_.bus_drag_moved = false;
        }

        // ---- 4. Face row (20 px, smooth bottom-anchored gold activity contour) ----
        if (face_h > 2.0f && audio) {
            const ImVec4 gold = ImGui::ColorConvertU32ToFloat4(kFaceGold);
            // 0.9.1's Face bar, as a Kara sub row (.lab.sub "Face", #A6A6A6)
            // with the row border and no trough.
            row_border(face_bottom + 2.0f);
            anim_.face_rect = ImVec4(o.x + kTrackX * s, o.y + face_top * s, o.x + track_end * s,
                                     o.y + face_bottom * s);
            if (face_h >= 14.0f)
                k::PaintText(dl, k::Role::Body, "Face",
                             screen(kLabTextX, face_top + (face_bottom - face_top - 16) * .5f), 16,
                             t::U32(t::text_muted));
            const unsigned bars = unsigned(audio->face_peak_count);
            const double span_total = std::max(1e-3, double(duration));
            const float base = o.y + (face_bottom - 2.0f) * s;
            const float tall = std::max(1.0f, face_bottom - face_top - 4.0f) * s;
            const ImU32 fill_lit = t::U32(ImVec4(gold.x, gold.y, gold.z, .46f));
            const ImU32 fill_dim = t::U32(ImVec4(gold.x, gold.y, gold.z, .22f));
            const ImU32 rim_lit = t::U32(ImVec4(
                std::min(1.0f, gold.x + .14f), std::min(1.0f, gold.y + .14f),
                std::min(1.0f, gold.z + .14f), .90f));
            const ImU32 rim_dim = t::U32(ImVec4(gold.x, gold.y, gold.z, .58f));
            if (bars > 0) {
                const float px_start = std::floor(o.x + (kTrackX + 3.0f) * s);
                const float px_end = std::ceil(o.x + track_end * s);
                for (float px = px_start; px < px_end; px += 1.0f) {
                    const double t_px = time_of(px);
                    if (t_px < 0.0 || t_px > span_total)
                        continue;
                    const double fc = (t_px / span_total) * double(bars - 1);
                    const unsigned i0 = unsigned(std::clamp(std::floor(fc), 0.0, double(bars - 1)));
                    const unsigned i1 = std::min(bars - 1, i0 + 1);
                    const float w = float(fc - double(i0));
                    const float v = (float(audio->face_peaks[i0]) * (1.0f - w) +
                                     float(audio->face_peaks[i1]) * w) *
                                    (1.0f / 255.0f);
                    if (v <= 0.01f)
                        continue;
                    const float h = std::max(1.0f, tall * v);
                    const bool pl = t_px <= now;
                    dl->AddRectFilled(ImVec2(px, base - h), ImVec2(px + 1.0f, base),
                                      pl ? fill_lit : fill_dim);
                    dl->AddRectFilled(ImVec2(px, base - h), ImVec2(px + 1.0f, base - h + 1.0f),
                                      pl ? rim_lit : rim_dim);
                    ++anim_.face_bars_drawn;
                }
            }
        }
        ImGui::PopClipRect();
    } else if (anim_.bus_drag_clip_id != 0 && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        // A Voice / SFX drag whose row scrolled out of view ends on release.
        anim_.bus_drag_clip_id = 0;
        anim_.bus_drag_moved = false;
    }

    // Lane bodies (keep anim_.rects[21] / anim_.guides_shown from #top Overlays).
    anim_.rects[22] = anim_.rects[23] = anim_.rects[24] = ImVec4();
    anim_.rects[26] = anim_.rects[30] = ImVec4();
    dl->PushClipRect(screen(4, kLanesY), screen(track_end, lanes_bottom), true);
    if (scene)
        d.sandbox.catalog_cache.update(std::string_view(scene->cache_dir.data()), ImGui::GetTime());
    for (const Lane& lane : lanes) {
        const float top = lane_top(lane);
        if (top + lane.h < kLanesY || top > lanes_bottom)
            continue;
        const bool camera_row = lane.kind == LaneCamera || lane.kind == LaneCuts;
        // Kara .trk: one 1 px #29292D border at the bottom of every row,
        // across the names column and the lanes (no extra group lines).
        {
            const float th = std::max(1.0f, std::round(s));
            const float line_y = std::round(o.y + (top + lane.h) * s) - th;
            dl->AddRectFilled(ImVec2(o.x + 20.0f * s, line_y), ImVec2(o.x + track_end * s, line_y + th),
                              t::U32(t::border_default));
        }
        const bool title = lane.first || camera_row;
        if (title && lane.kind == LaneCamera) {
            // Kara borderless [camera icon + Cam A] gutter label (index.html:606).
            const bool hot = cam_pill_hovered && editable && anim_.drag == DragNone;
            const bool open = ImGui::IsPopupOpen("##anim-cam-menu");
            const ImVec2 lo = screen(kCamPillX0, top + 1);
            const ImVec2 hi = screen(kCamPillX1, top + lane.h - 1);
            const ImVec4 ink = !editable    ? t::text_dim
                               : hot || open ? t::text_primary
                                             : t::Rgb(0xD4D4D8);
            const ImVec4 ic_col = !editable    ? t::text_dim
                                  : hot || open ? t::text_primary
                                                : t::text_muted;
            draw_anim_row_icon(dl, screen(kLabIconX, top + lane.h * 0.5f), s, 0, t::U32(ic_col));
            // Kara #9: plain "Camera" when there is only one camera; show camera name when > 1.
            const char* name = cameras.camera_count() <= 1 ? "Camera" : cameras.name(cameras.active);
            k::PaintFit(dl, k::Role::Body, name, screen(kLabTextX, top + (lane.h - 16.0f) * .5f), 16,
                        t::U32(ink), (kRowLockX0 - 4.0f - kLabTextX) * s);
            anim_.rects[22] = anim_.rects[26] = ImVec4(lo.x, lo.y, hi.x, hi.y);
            anim_.rects[19] = ImVec4();
            anim_.camera_lock_shown = lock_on && camera_count > 0;
            anim_.camera_menu_open = open;
            if (hot && !open && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
                char pill_tip[160];
                capture_hint(CaptureHint::CameraPill, nullptr, pill_tip, sizeof(pill_tip));
                k::ShowTooltip(pill_tip, ImRect(lo, hi));
            }
        }
        if (title) {
            if (lane.uid != 0) {
                // Collapsible hero/object header (Kara 12-18 #14/#15 keep):
                // fold chevron + hero portrait (or line icon for lights/props) + Inter Body name.
                const bool collapsed = anim_.collapsed_uids.count(lane.uid) != 0;
                const bool row_hot = collapse_hover_uid == lane.uid;
                const float cy = top + lane.h * .5f;
                const ImU32 chev_col = t::U32(row_hot ? t::text_primary : t::text_muted);
                const ImVec2 cc = screen(kChevronX, cy);
                const float cx = std::round(cc.x) + .5f;
                const float scy = std::round(cc.y) + .5f;
                const float arm = 2.6f * s;
                const float tip = 1.4f * s;
                const float th = std::max(1.25f, 1.3f * s);
                ImVec2 pts[3];
                if (collapsed) {
                    pts[0] = ImVec2(cx - tip, scy - arm);
                    pts[1] = ImVec2(cx + tip, scy);
                    pts[2] = ImVec2(cx - tip, scy + arm);
                } else {
                    pts[0] = ImVec2(cx - arm, scy - tip);
                    pts[1] = ImVec2(cx, scy + tip);
                    pts[2] = ImVec2(cx + arm, scy - tip);
                }
                dl->AddPolyline(pts, 3, chev_col, ImDrawFlags_None, th);
                // Portrait (heroes) or line icon in Kara's 16 px .lab icon
                // slot, so every row's name starts at the same x (#18).
                const float name_x = kLabTextX;
                const scene_sandbox::Item* obj_item = scene ? scene->find(lane.uid) : nullptr;
                const bool is_hero = obj_item && obj_item->rig();
                if (ID3D11ShaderResourceView* thumb =
                        is_hero ? anim_item_thumbnail(d, obj_item) : nullptr) {
                    const float ts = std::min(18.0f, lane.h - 8.0f);
                    const ImVec2 t0 = screen(kLabIconX - ts * .5f, cy - ts * .5f);
                    const ImVec2 t1 = screen(kLabIconX + ts * .5f, cy + ts * .5f);
                    dl->AddRectFilled(t0, t1, t::U32(t::bg_surface), 3.0f * s);
                    dl->AddImageRounded(reinterpret_cast<ImTextureID>(thumb), t0, t1, ImVec2(0, 0),
                                        ImVec2(1, 1), ImGui::GetColorU32(ImVec4(1, 1, 1, 1)),
                                        3.0f * s);
                } else {
                    const int icon_k = is_hero                        ? 2
                                       : (obj_item && obj_item->is_light) ? 3
                                                                          : 4;
                    draw_anim_row_icon(dl, screen(kLabIconX, cy), s, icon_k,
                                       t::U32(row_hot ? t::text_primary : t::text_muted));
                }
                bool has_mask = false;
                if (lane.kind == LaneClip && timeline) {
                    for (const anim::Strip& st : timeline->strips)
                        if (st.uid == lane.uid && st.mask != anim::StripMask::Full) {
                            has_mask = true;
                            break;
                        }
                }
                float name_max = kRowLockX0 - 4.0f;
                if (lane.kind == LaneClip && has_mask) {
                    const float chip_w = 34.0f;
                    const float chip_x = kRowLockX0 - 4.0f - chip_w;
                    const ImVec2 c0 = screen(chip_x, cy - 7.0f);
                    const ImVec2 c1 = screen(chip_x + chip_w, cy + 7.0f);
                    dl->AddRectFilled(c0, c1, t::U32(t::button_default), 3.0f * s);
                    dl->AddRect(c0, c1, t::U32(t::Rgb(0x5D5D5D)), 3.0f * s, 0, s);
                    const float mw = k::TextWidth("mask", k::Role::Small);
                    k::PaintText(dl, k::Role::Small, "mask",
                                 screen(chip_x + (chip_w - mw) * .5f, cy - 6.5f), 13,
                                 t::U32(t::text_primary));
                    name_max = chip_x - 4.0f;
                }
                const float avail_w = std::max(18.0f, name_max - name_x);
                k::PaintFit(dl, k::Role::Body, lane.label.c_str(),
                            screen(name_x, top + (lane.h - 16) * .5f), 16,
                            t::U32(row_hot ? t::text_primary : t::Rgb(0xD4D4D8)), avail_w * s);
            } else if (lane.kind != LaneCamera) {
                const float cy = top + lane.h * .5f;
                const int icon_k = lane.kind == LaneCuts ? 1 : 6; // video / spark (Stage FX)
                draw_anim_row_icon(dl, screen(kLabIconX, cy), s, icon_k, t::U32(t::text_muted));
                const float right = lane.kind == LaneCuts ? kCutPillX0 - 4.0f : kRowLockX0 - 4.0f;
                k::PaintFit(dl, k::Role::Body, lane.label.c_str(),
                            screen(kLabTextX, top + (lane.h - 16) * .5f), 16,
                            t::U32(t::Rgb(0xD4D4D8)), (right - kLabTextX) * s);
            }
            if (lane.kind == LaneCuts) {
                // + Cut: an edged pill in the Cuts lane's gutter, tinted with
                // the camera it would cut to.
                const bool live = editable && plus_cut.ok;
                const bool hot = cut_pill_hovered && live && anim_.drag == DragNone;
                const std::uint32_t target =
                    plus_cut.split && plus_cut.pose[2] > 0 ? std::uint32_t(plus_cut.pose[2]) - 1
                                                           : cameras.active;
                const ImVec4 tint = cut_color(target);
                ImVec4 fill = t::Mix(t::bg_field, tint, hot ? .34f : .16f);
                ImVec4 edge = t::Mix(t::border_default, tint, hot ? .9f : .6f);
                ImVec4 ink = hot ? t::text_primary : t::Mix(t::text_muted, t::text_primary, .5f);
                if (!live) {
                    fill.w *= .5f;
                    edge.w *= .5f;
                    ink = t::text_dim;
                }
                const float pill_y = top + std::max(0.0f, (lane.h - kCameraLane) * .5f);
                const ImVec2 lo = anim_px_snap(screen(kCutPillX0, pill_y + 1)),
                             hi = anim_px_snap(screen(kCutPillX1, pill_y + kCameraLane - 1));
                dl->AddRectFilled(lo, hi, t::U32(fill), 3 * s);
                anim_crisp_rim(dl, lo, hi, t::U32(edge), 3.0f * s, ImDrawFlags_RoundCornersAll, s);
                const float text_w = k::TextWidth("+ Cut", k::Role::Small);
                k::PaintText(dl, k::Role::Small, "+ Cut",
                             screen(kCutPillX0 + (kCutPillX1 - kCutPillX0 - text_w) * .5f,
                                    pill_y + (kCameraLane - 14) * .5f),
                             14, t::U32(ink));
                anim_.rects[30] = ImVec4(lo.x, lo.y, hi.x, hi.y);
                if (cut_pill_hovered && anim_.drag == DragNone &&
                    !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
                    k::ShowTooltip(!plus_cut.ok     ? kCutPillNoneTip
                                   : plus_cut.split ? kCutPillSplitTip
                                                    : kCutPillAddTip);
            }
        } else if (!lane.label.empty()) {
            // Kara .lab.sub ("Keys", "Move", "FX 2"): #A6A6A6 at the names' x.
            k::PaintFit(dl, k::Role::Body, lane.label.c_str(),
                        screen(kLabTextX, top + (lane.h - 16) * .5f), 16, t::U32(t::text_muted),
                        (kRowLockX0 - 4.0f - kLabTextX) * s);
        }
        // Kara .sm .lk: a 20 px button 6 px in from the gutter's edge. Open:
        // #6C6C73 glyph (#A6A6A6 on a hovered row, white + #1C1C1F under the
        // pointer). Locked (.on): white glyph, shut body, #29292D button.
        // The shackle drops / lifts and the body fills like Kara's .42 s /
        // .24 s transitions (eased, no overshoot).
        {
            const bool rlocked = lane_is_locked(lane);
            const bool lhov = lock_btn_lane == &lane;
            const bool rhot = lane_hit == &lane;
            const float cy = top + lane.h * 0.5f;
            const ImVec2 b0 = screen(kRowLockX0, cy - 10.0f), b1 = screen(kRowLockX1, cy + 10.0f);
            if (rlocked)
                dl->AddRectFilled(b0, b1, t::U32(t::button_default), 4.0f * s);
            else if (lhov)
                dl->AddRectFilled(b0, b1, t::U32(t::Rgb(0x1C1C1F)), 4.0f * s);
            const ImU32 lcol = t::U32(rlocked || lhov ? t::text_primary
                                      : rhot          ? t::text_muted
                                                      : t::Rgb(0x6C6C73));
            ImGuiStorage* st = ImGui::GetStateStorage();
            const ImGuiID lk_id = ImGui::GetID(int(lane.uid * 131u + unsigned(lane.kind) * 17u +
                                                   unsigned(lane.fx_track) + 0x4C4Bu));
            const float dt = std::clamp(io.DeltaTime, 0.0f, 0.1f);
            float lift = st->GetFloat(lk_id, rlocked ? 0.0f : 1.0f);
            float shut = st->GetFloat(lk_id + 1, rlocked ? 1.0f : 0.0f);
            lift += ((rlocked ? 0.0f : 1.0f) - lift) * (1.0f - std::exp(-dt / 0.09f));
            shut += ((rlocked ? 1.0f : 0.0f) - shut) * (1.0f - std::exp(-dt / 0.055f));
            st->SetFloat(lk_id, lift);
            st->SetFloat(lk_id + 1, shut);
            draw_anim_padlock(dl, ImVec2((b0.x + b1.x) * .5f, (b0.y + b1.y) * .5f), s, lift, shut,
                              lcol, t::U32(t::bg_surface));
            if (lhov)
                k::ShowTooltip(rlocked ? "Unlock this row" : "Lock this row");
        }
    }
    dl->PopClipRect();

    // ----- Paint tracks ---------------------------------------------------------
    dl->PushClipRect(screen(kTrackX, kLanesY), screen(track_end, lanes_bottom), true);
    if (show_loop_range) {
        const ImU32 veil_col = ImGui::GetColorU32(ImVec4(0, 0, 0, .14f));
        const ImU32 line_col = IM_COL32(93, 93, 93, 180);
        // Dim & hairline before loop_in when loop_in > 0.
        if (eff_loop_in > 1e-3) {
            const float px_in = std::round(o.x + draw_in_design * s) + .5f;
            if (draw_in_design >= kTrackX) {
                const float veil_right = std::min(px_in, o.x + track_end * s);
                const float veil_left = std::max(o.x + kTrackX * s, o.x + x_of(0.0) * s);
                if (veil_right > veil_left)
                    dl->AddRectFilled(ImVec2(veil_left, o.y + kLanesY * s),
                                      ImVec2(veil_right, o.y + lanes_bottom * s), veil_col);
            }
            if (draw_in_design >= kTrackX - 1 && draw_in_design <= track_end + 1)
                dl->AddLine(ImVec2(px_in, o.y + kLanesY * s), ImVec2(px_in, o.y + lanes_bottom * s),
                            line_col, s);
        }
        // Dim & hairline after loop_out when loop_out < duration.
        if (eff_loop_out < double(duration) - 1e-3) {
            const float px_out = std::round(o.x + draw_out_design * s) + .5f;
            if (draw_out_design <= track_end) {
                const float veil_left = std::max(px_out, o.x + kTrackX * s);
                const ImVec2 veil_end =
                    screen(std::min(x_of(double(duration)), track_end), lanes_bottom);
                if (veil_end.x > veil_left)
                    dl->AddRectFilled(ImVec2(veil_left, o.y + kLanesY * s), veil_end, veil_col);
            }
            if (draw_out_design >= kTrackX - 1 && draw_out_design <= track_end + 1)
                dl->AddLine(ImVec2(px_out, o.y + kLanesY * s),
                            ImVec2(px_out, o.y + lanes_bottom * s), line_col, s);
        }
    }
    const ImU32 accent = t::U32(t::key_gold);
    // The Cuts lane: one calm, camera-colored strip per cut (a dragged one at
    // its draft span), edge grips only while hovered.
    anim_.cut_strips_drawn = 0;
    anim_.cut_cards_drawn = anim_.cut_thumbs_drawn = 0;
    anim_.rects[27] = ImVec4();
    anim_.cut_blend_wedges_drawn = 0;
    anim_.cut_blend_handle = ImVec4();
    const bool expanded_cards = anim_.cuts_expanded;
    if (cuts_lane) {
        const Lane* cuts_row = nullptr;
        for (const Lane& lane : lanes)
            if (lane.kind == LaneCuts)
                cuts_row = &lane;
        const float top = cuts_row ? lane_top(*cuts_row) : 0.0f;
        const bool pointer_free = hovered && anim_.drag == DragNone &&
                                  !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
        for (std::size_t i = 0; cuts_row && i < cut_count; ++i) {
            const auto& cut = cameras.cuts[i];
            const bool dragging = (anim_.drag == DragCutMove || anim_.drag == DragCutLeft ||
                                   anim_.drag == DragCutRight) &&
                                  anim_.drag_index == int(i);
            const double start = dragging ? double(anim_.cut_draft_start) : double(cut.start);
            const double length =
                dragging ? double(anim_.cut_draft_length) : double(cut.duration);
            const float x0 = x_of(start);
            const float x1 = std::max(x0 + kFxMinWidth, x_of(start + length));
            if (x1 < kTrackX || x0 > track_end)
                continue;
            const bool selected = is_selected(8, int(i));
            const bool over = pointer_free && hit_kind == 8 && hit_index == int(i);
            const ImVec4 tint = cut_color(cut.cam_id);
            const float lane_h = cuts_row->h;
            // Kara .cut sits 4 px inside its row (expanded cards keep 2 px).
            const float cut_inset = expanded_cards ? 2.0f : 4.0f;
            const ImVec2 lo = anim_px_snap(screen(x0, top + cut_inset)),
                         hi = anim_px_snap(screen(x1, top + lane_h - cut_inset));
            const bool edited = cut.cam_id == cameras.active;
            const char* name = cameras.name(cut.cam_id);
            // The incoming blend: a wedge in the outgoing camera's colour over
            // the seconds that play (the draft while its diamond is dragged).
            const bool blend_drag = anim_.drag == DragCutBlend && anim_.drag_index == int(i);
            const double blend_authored =
                blend_drag ? double(anim_.cut_blend_draft)
                           : (timing ? double(timing->blends[i].blend) : 0.0);
            const double blend_shown =
                blend_drag ? blend_authored : (timing ? double(timing->blends[i].effective) : 0.0);
            const float xb = blend_shown > 0 ? std::min(x1, x_of(start + blend_shown)) : x0;
            // Kara .cut .bw: a white 10 % wedge with a 1 px #A6A6A6 diagonal.
            auto paint_wedge = [&] {
                if (blend_shown <= 0 || xb <= x0)
                    return;
                const float bx = screen(xb, top).x;
                dl->PushClipRect(lo, hi, true);
                dl->AddTriangleFilled(ImVec2(lo.x, lo.y), ImVec2(bx, lo.y), ImVec2(lo.x, hi.y),
                                      IM_COL32(255, 255, 255, 26));
                dl->AddLine(ImVec2(lo.x, hi.y), ImVec2(bx, lo.y), t::U32(t::text_muted), s);
                dl->PopClipRect();
                ++anim_.cut_blend_wedges_drawn;
            };
            if (expanded_cards) {
                // A camera card: Kara plate, a clean inset 2 px stripe in the
                // camera's color, a cobalt edge on the active cut, the
                // thumbnail (or framed camera icon), camera name and time range.
                const bool active_cut = now >= start - 1e-6 && now < start + length - 1e-6;
                dl->AddRectFilled(lo, hi,
                                  t::U32(t::Mix(t::bg_field, tint, selected ? .22f
                                                                   : over   ? .16f
                                                                            : .08f)),
                                  4 * s);
                paint_wedge();
                if (blend_shown > 0 && xb - x0 >= 48) {
                    char blend_label[24];
                    std::snprintf(blend_label, sizeof(blend_label), "%.2f s", blend_shown);
                    k::PaintText(dl, k::Role::Small, blend_label,
                                 screen(x0 + 6, top + lane_h - 2 - 16), 14, t::U32(t::text_muted));
                }
                dl->PushClipRect(lo, hi, true);
                const float stripe_inset = std::min(4.0f * s, (hi.x - lo.x) * .25f);
                dl->AddRectFilled(ImVec2(lo.x + stripe_inset, lo.y + 1.0f * s),
                                  ImVec2(hi.x - stripe_inset, lo.y + 2.5f * s),
                                  t::U32(ImVec4(tint.x, tint.y, tint.z, 0.90f)));
                const float card_w = x1 - x0;
                float text_x = x0 + 7;
                if (card_w >= kCutCardThumbMin) {
                    const ImVec2 t0 = screen(x0 + 5, top + 2 + 2 + (lane_h - 8 - kCutThumbH) * .5f);
                    const ImVec2 t1(t0.x + kCutThumbW * s, t0.y + kCutThumbH * s);
                    const ImTextureID thumb =
                        cut_thumbs::lookup(cut_thumbs::key_of(cut.cam_id, double(cut.start)));
                    if (thumb) {
                        dl->AddImageRounded(thumb, t0, t1, ImVec2(0, 0), ImVec2(1, 1),
                                            IM_COL32_WHITE, 2.5f * s);
                        ++anim_.cut_thumbs_drawn;
                    } else {
                        // Not captured yet: a dark framed camera badge.
                        dl->AddRectFilled(t0, t1, t::U32(t::Mix(t::bg_window, t::bg_field, .35f)),
                                          2.5f * s);
                        const ImVec2 c((t0.x + t1.x) * .5f, (t0.y + t1.y) * .5f);
                        const ImU32 glyph = t::U32(t::Mix(t::text_dim, tint, .35f));
                        dl->AddRect(ImVec2(c.x - 7 * s, c.y - 4.5f * s), ImVec2(c.x + 4 * s, c.y + 4.5f * s),
                                    glyph, 1.5f * s, 0, std::max(1.0f, s));
                        dl->AddTriangleFilled(ImVec2(c.x + 4.5f * s, c.y), ImVec2(c.x + 8 * s, c.y - 3.5f * s),
                                              ImVec2(c.x + 8 * s, c.y + 3.5f * s), glyph);
                    }
                    dl->AddRect(ImVec2(t0.x - .5f, t0.y - .5f), ImVec2(t1.x + .5f, t1.y + .5f),
                                t::U32(t::Mix(t::border_default, tint, .35f)), 2.5f * s, 0,
                                std::max(1.0f, s));
                    text_x = x0 + 5 + kCutThumbW + 7;
                }
                text_x = std::max(text_x, xb + 4);
                const float tx_end = x1 - 5;
                if (tx_end - text_x >= 18) {
                    k::PaintText(dl, k::Role::Label, name, screen(text_x, top + 6), 16,
                                 t::U32(t::text_primary));
                    char range[48];
                    std::snprintf(range, sizeof(range), "%.1f - %.1f s", start, start + length);
                    k::PaintText(dl, k::Role::Small, range, screen(text_x, top + 22), 14,
                                 t::U32(t::text_muted));
                }
                dl->PopClipRect();
                anim_crisp_rim(dl, lo, hi,
                               t::U32(selected     ? t::text_primary
                                      : active_cut ? t::accent_default
                                      : edited     ? t::Mix(tint, t::text_primary, .35f)
                                                   : t::Mix(t::border_default, tint, .45f)),
                               4 * s, ImDrawFlags_RoundCornersAll,
                               selected || active_cut ? std::floor(1.5f * s) : s);
                if (over || dragging) {
                    const ImU32 grip = t::U32(t::Mix(tint, t::text_primary, .6f));
                    const float gy0 = lo.y + 8 * s, gy1 = hi.y - 8 * s;
                    dl->AddLine(ImVec2(lo.x + 3 * s, gy0), ImVec2(lo.x + 3 * s, gy1), grip, 1.5f * s);
                    dl->AddLine(ImVec2(hi.x - 3 * s, gy0), ImVec2(hi.x - 3 * s, gy1), grip, 1.5f * s);
                }
                ++anim_.cut_cards_drawn;
            } else {
                // Kara .cut: #141416 plate, 1 px #29292D inset rim (#4A4A50 on
                // the live cut, the playhead's), label 400 11 centred, #8B8B93
                // (#D4D4D8 live). Selected / dragged rims go white, hover
                // #8B8B93 like a .clip.
                const bool live_cut = now >= start - 1e-6 && now < start + length - 1e-6;
                (void)tint;
                (void)edited;
                dl->AddRectFilled(lo, hi, IM_COL32(20, 20, 22, 255), 4 * s);
                paint_wedge();
                anim_crisp_rim(dl, lo, hi,
                               t::U32(selected || dragging ? t::text_primary
                                      : over               ? t::text_dim
                                      : live_cut           ? t::Rgb(0x4A4A50)
                                                           : t::border_default),
                               4 * s, ImDrawFlags_RoundCornersAll, s);
                if (over || dragging) {
                    // Kara .cut s::after: 2 px #8B8B93 grips 4 px in from top
                    // and bottom, on hover only.
                    const ImU32 grip = t::U32(t::text_dim);
                    const float gy0 = lo.y + 4 * s, gy1 = hi.y - 4 * s;
                    dl->AddRectFilled(ImVec2(lo.x + 2 * s, gy0), ImVec2(lo.x + 4 * s, gy1), grip, s);
                    dl->AddRectFilled(ImVec2(hi.x - 4 * s, gy0), ImVec2(hi.x - 2 * s, gy1), grip, s);
                }
                const float tx0 = std::max({x0 + 6, xb + 4, kTrackX + 2}), tx1 = x1 - 6;
                const float name_w = k::TextWidth(name, k::Role::Small);
                if (tx1 - tx0 >= name_w) {
                    const float cy = top + lane_h * 0.5f;
                    k::PaintText(dl, k::Role::Small, name,
                                 screen(std::round((tx0 + tx1 - name_w) * 0.5f), cy - 7.0f), 14,
                                 t::U32(live_cut || selected ? t::pin_kill : t::text_dim));
                }
            }
            // The blend diamond: while the strip is hovered or selected (or
            // its diamond is dragged), never for a Viewer or a narrow strip.
            if (timing && blend_editable && x1 - x0 >= kCutBlendHandleMin &&
                (over || selected || blend_drag)) {
                const float hx = std::clamp(blend_shown > 0 || blend_drag
                                                ? std::min(x1, x_of(start + blend_authored))
                                                : x0,
                                            x0 + 10.0f, x1 - 10.0f);
                // Kara .cut u: a white 6 x 6 diamond, r1, 4 px below the cut's top.
                const ImVec2 c = screen(hx, top + cut_inset + 4.0f);
                const float r = 4.24f * s;
                const bool hot = blend_drag || (over && hit_edge == 2);
                const ImVec4 fill = hot || blend_authored > 0 ? t::text_primary : t::text_muted;
                const ImVec2 q0(c.x, c.y - r), q1(c.x + r, c.y), q2(c.x, c.y + r),
                    q3(c.x - r, c.y);
                dl->AddQuadFilled(q0, q1, q2, q3, t::U32(fill));
                if (anim_.cut_blend_handle.z <= anim_.cut_blend_handle.x)
                    anim_.cut_blend_handle =
                        ImVec4(c.x - 6 * s, c.y - 6 * s, c.x + 6 * s, c.y + 6 * s);
            }
            if (anim_.cut_strips_drawn == 0)
                anim_.rects[27] = ImVec4(lo.x, lo.y, hi.x, hi.y);
            ++anim_.cut_strips_drawn;
            if (blend_drag && anim_.moved) {
                char tip[32];
                if (blend_authored > 0)
                    std::snprintf(tip, sizeof(tip), "Blend %.2f s", blend_authored);
                else
                    std::snprintf(tip, sizeof(tip), "Hard cut");
                k::ShowTooltipImmediate(tip);
            } else if (over && !anim_.moved) {
                char tip[224];
                int used = std::snprintf(tip, sizeof(tip),
                                         "%s: %.2f s to %.2f s. Drag to move, edges trim, "
                                         "double-click to edit, right-click to switch.",
                                         name, double(cut.start), cut.end());
                if (used > 0 && std::size_t(used) < sizeof(tip) && timing) {
                    if (blend_authored > 0)
                        std::snprintf(tip + used, sizeof(tip) - std::size_t(used),
                                      " Blend %.2f s.", blend_authored);
                    else if (blend_editable)
                        std::snprintf(tip + used, sizeof(tip) - std::size_t(used),
                                      " Drag the diamond to blend in.");
                }
                k::ShowTooltip(tip);
            }
        }
    }
    // A cut just added while the cards show in Camera Preview: capture its
    // view once the playhead's camera is on screen.
    if (anim_.cuts_expanded && lock_on && cuts_published && cut_count > anim_.cuts_seen) {
        const int at = cameras.cut_at(now);
        if (at >= 0)
            cut_thumbs::request(cut_thumbs::key_of(cameras.cuts[std::size_t(at)].cam_id,
                                                   double(cameras.cuts[std::size_t(at)].start)));
    }
    anim_.cuts_seen = cut_count;
    // A freshly added camera without keys: a calm hint centred in its empty
    // Camera lane.
    anim_.empty_camera_hint = false;
    if (edited_camera_empty) {
        const Lane& camera = lanes.front();
        const float top = lane_top(camera);
        char hint[128];
        capture_hint(CaptureHint::EmptyLane, cameras.name(cameras.active), hint, sizeof(hint));
        const float text_w = k::TextWidth(hint, k::Role::Small);
        const float lane_w = track_end - kTrackX;
        if (text_w + 12 <= lane_w && top + camera.h > kLanesY && top < lanes_bottom) {
            k::PaintText(dl, k::Role::Small, hint,
                         screen(kTrackX + (lane_w - text_w) * .5f, top + (camera.h - 14) * .5f),
                         14, t::U32(t::text_dim));
            anim_.empty_camera_hint = true;
        }
    }
    // The camera lane: Kara numbered camera chips (1..N, active white [cam N] pill,
    // isotonic crowd push-apart with real-time tick when displaced).
    anim_.camera_diamonds_drawn = 0;
    anim_.rects[20] = ImVec4();
    if (graph) {
        const Lane& camera = lanes.front();
        const float top = lane_top(camera);
        dl->PushClipRect(screen(kTrackX, kLanesY), screen(track_end, lanes_bottom), false);
        const auto& keys = graph->graph_keys();
        const bool pointer_free = hovered && anim_.drag == DragNone &&
                                  !ImGui::IsPopupOpen("##anim-menu");
        // Active camera: latest key at or before current playhead (Kara head() logic).
        int active_cam = -1;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            const bool dragging = anim_.drag == DragCameraKey && anim_.drag_index == int(i);
            const double time =
                dragging ? anim_.camera_draft : held_time(4, int(i), keys[i].time);
            if (!dragging && time <= now + 0.02)
                active_cam = int(i);
        }
        // Kara .cam: 18 + up*.36 tall (.now 20 + up*.36), 18 wide (+18 with
        // the camera icon on the live one).
        const float up = bar_lane_h - 32.0f;
        const float chip_h = std::clamp(18.0f + up * 0.36f, 16.0f, 26.0f);
        const float now_h = std::clamp(20.0f + up * 0.36f, 18.0f, 28.0f);
        struct CamChip {
            std::size_t idx = 0;
            double time = 0.0;
            float raw_x = 0.0f;
            float w = 18.0f;
            float placed_x = 0.0f;
            bool is_now = false;
            bool dragging = false;
            char label[12]{};
        };
        std::vector<CamChip> chips;
        chips.reserve(keys.size());
        for (std::size_t i = 0; i < keys.size(); ++i) {
            const bool dragging = anim_.drag == DragCameraKey && anim_.drag_index == int(i);
            const double time =
                dragging ? anim_.camera_draft : held_time(4, int(i), keys[i].time);
            const float x = x_of(time);
            if (x < kTrackX - 48.0f || x > track_end + 48.0f)
                continue;
            CamChip ch;
            ch.idx = i;
            ch.time = time;
            ch.raw_x = x;
            ch.dragging = dragging;
            ch.is_now = (int(i) == active_cam) && !dragging;
            std::snprintf(ch.label, sizeof(ch.label), "%u", unsigned(i + 1));
            const float num_w = k::TextWidth(ch.label, k::Role::Chip);
            const float base_w = std::max(18.0f + up * 0.2f, num_w + 8.0f);
            ch.w = ch.is_now ? (base_w + 18.0f - up * 0.06f) : base_w;
            ch.placed_x = x;
            chips.push_back(ch);
        }
        // Crowd push-apart (Kara isotonic block merger, index.html:822-825).
        if (!chips.empty()) {
            const std::size_t n = chips.size();
            std::vector<float> off(n, 0.0f);
            for (std::size_t i = 1; i < n; ++i)
                off[i] = off[i - 1] + (chips[i - 1].w + chips[i].w) * 0.5f + 2.0f;
            struct Block {
                float s, w;
                std::size_t n;
            };
            std::vector<Block> bl;
            bl.reserve(n);
            for (std::size_t i = 0; i < n; ++i) {
                const float wt = chips[i].dragging ? 60.0f : (chips[i].is_now ? 4.0f : 1.0f);
                Block b{(chips[i].raw_x - off[i]) * wt, wt, 1};
                while (!bl.empty() && bl.back().s / bl.back().w > b.s / b.w) {
                    const Block q = bl.back();
                    bl.pop_back();
                    b = {b.s + q.s, b.w + q.w, b.n + q.n};
                }
                bl.push_back(b);
            }
            std::size_t ci = 0;
            for (const auto& b : bl) {
                const float anchor = b.s / b.w;
                for (std::size_t k = 0; k < b.n; ++k, ++ci)
                    chips[ci].placed_x = anchor + off[ci];
            }
            // Kara #21: keep keys at 0 s (or the right end) 100% whole, never clipped in half
            // at the lane edge, while preserving a 2 px gap between neighbors.
            for (std::size_t i = 0; i < n; ++i) {
                if (chips[i].raw_x >= kTrackX - 0.5f && chips[i].raw_x <= track_end + 0.5f) {
                    const float lo_x = kTrackX + chips[i].w * 0.5f + 2.0f;
                    const float hi_x = track_end - chips[i].w * 0.5f - 2.0f;
                    if (lo_x <= hi_x)
                        chips[i].placed_x = std::clamp(chips[i].placed_x, lo_x, hi_x);
                }
            }
            for (std::size_t i = 1; i < n; ++i) {
                const float min_next = chips[i - 1].placed_x + (chips[i - 1].w + chips[i].w) * 0.5f + 2.0f;
                if (chips[i].placed_x < min_next)
                    chips[i].placed_x = min_next;
            }
            for (std::size_t i = n; i-- > 1;) {
                const float max_prev = chips[i].placed_x - (chips[i - 1].w + chips[i].w) * 0.5f - 2.0f;
                if (chips[i - 1].placed_x > max_prev)
                    chips[i - 1].placed_x = max_prev;
            }
        }
        const float cy = top + camera.h * 0.5f;
        for (const auto& ch : chips) {
            const bool chosen = anim_.sel_kind == 4 && anim_.sel_index == int(ch.idx);
            const bool hot = pointer_free && hit_kind == 4 && hit_index == int(ch.idx);
            // Displaced chip bottom tick at exact key time
            if (std::abs(ch.placed_x - ch.raw_x) > 3.0f && ch.raw_x >= kTrackX &&
                ch.raw_x <= track_end) {
                dl->AddLine(screen(ch.raw_x, top + camera.h - 4.0f),
                            screen(ch.raw_x, top + camera.h), IM_COL32(138, 138, 146, 200), s);
            }
            const float x0 = ch.placed_x - ch.w * 0.5f;
            const float x1 = ch.placed_x + ch.w * 0.5f;
            const float h = ch.is_now ? now_h : chip_h;
            const float y0 = cy - h * 0.5f;
            const float y1 = cy + h * 0.5f;
            const ImVec2 lo = screen(x0, y0);
            const ImVec2 hi = screen(x1, y1);
            const float rad = 4.0f * s;
            const float num_w = k::TextWidth(ch.label, k::Role::Chip);
            if (ch.is_now) {
                // Kara .cam.now: white, #0F1012 text, [video 12 | 3 | n] centred.
                dl->AddRectFilled(lo, hi, t::U32(t::text_primary), rad);
                if (chosen)
                    dl->AddRect(ImVec2(lo.x - s, lo.y - s), ImVec2(hi.x + s, hi.y + s),
                                t::U32(t::key_gold), rad + s, 0, 1.25f * s);
                const ImU32 dark = t::U32(t::bg_surface);
                const float content_x = x0 + (ch.w - (12.0f + 3.0f + num_w)) * 0.5f;
                draw_anim_cam_chip_icon(dl, screen(content_x + 6.0f, cy), s, dark);
                k::PaintText(dl, k::Role::Chip, ch.label, screen(content_x + 15.0f, cy - 7.0f), 14,
                             dark);
            } else {
                // Kara .cam: #17171A, 1 px #5D5D5D, 500 11 #A6A6A6; hover rim
                // #A6A6A6 + white text; dragged #29292D + white rim.
                const ImU32 bg = t::U32(ch.dragging ? t::button_default : t::bg_field_soft);
                const ImU32 bd = t::U32(chosen || ch.dragging ? t::text_primary
                                        : hot                 ? t::text_muted
                                                              : t::check_on_rim);
                dl->AddRectFilled(lo, hi, bg, rad);
                dl->AddRect(lo, hi, bd, rad, 0, s);
                k::PaintText(dl, k::Role::Chip, ch.label,
                             screen(ch.placed_x - num_w * 0.5f, cy - 7.0f), 14,
                             t::U32(chosen || hot || ch.dragging ? t::text_primary
                                                                 : t::text_muted));
            }
            if (!anim_.camera_diamonds_drawn)
                anim_.rects[20] = ImVec4(lo.x, lo.y, hi.x, hi.y);
            ++anim_.camera_diamonds_drawn;
            if (hot || ch.dragging) {
                char tip[128];
                if (ch.dragging)
                    std::snprintf(tip, sizeof(tip), "Camera %u \xC2\xB7 %.2f s",
                                  unsigned(ch.idx + 1), ch.time);
                else
                    std::snprintf(tip, sizeof(tip),
                                  "Camera %u \xC2\xB7 %.2f s - drag to retime, "
                                  "double-click to view, right-click for options",
                                  unsigned(ch.idx + 1), ch.time);
                k::ShowTooltip(tip);
            }
        }
        // Keyframeable Camera Shake envelope + amber key markers on the Camera lane.
        cinema::Settings cine{};
        if (editor_cinema_config(cine) && cine.shake != cinema::Shake::Off &&
            cine.shake_key_count > 0) {
            const float bot_y = top + camera.h - 2.0f;
            const float max_h = std::max(4.0f, camera.h - 5.0f);
            constexpr int kWaveSteps = 48;
            ImVec2 prev_pt{};
            bool has_prev = false;
            const double t0 = std::max(0.0, anim_.view_start);
            const double t1 = std::min(double(duration), anim_.view_end);
            if (t1 > t0) {
                const ImU32 wave_col = IM_COL32(245, 166, 76, 130);
                for (int step = 0; step <= kWaveSteps; ++step) {
                    const double ts = t0 + (t1 - t0) * (double(step) / double(kWaveSteps));
                    double inten = 0.0, spd = 1.0;
                    cinema::sample_shake_params(cine, ts, inten, spd);
                    const float frac = float(std::clamp(inten / cinema::kIntensityMax, 0.0, 1.0));
                    const ImVec2 pt = screen(x_of(ts), bot_y - frac * max_h);
                    if (has_prev)
                        dl->AddLine(prev_pt, pt, wave_col, 1.25f * s);
                    prev_pt = pt;
                    has_prev = true;
                }
            }
            const ImU32 shake_fill = IM_COL32(245, 158, 66, 240);
            for (std::uint32_t i = 0; i < cine.shake_key_count && i < cinema::kMaxShakeKeys; ++i) {
                const auto& sk = cine.shake_keys[i];
                const float sx = x_of(sk.time);
                if (sx < kTrackX - 6.0f || sx > track_end + 6.0f)
                    continue;
                const float frac = float(std::clamp(sk.intensity / cinema::kIntensityMax, 0.0, 1.0));
                const ImVec2 c = screen(sx, bot_y - frac * max_h);
                const float r = 3.8f * s;
                const ImVec2 pts[4]{ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y),
                                    ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y)};
                dl->AddConvexPolyFilled(pts, 4, shake_fill);
                dl->AddPolyline(pts, 4, t::U32(t::bg_window), ImDrawFlags_Closed, s);
                if (pointer_free && std::hypot(io.MousePos.x - c.x, io.MousePos.y - c.y) <= 7.0f * s) {
                    char tip[96];
                    std::snprintf(tip, sizeof(tip),
                                  "Camera shake key \xC2\xB7 %.2f s \xC2\xB7 %.0f%% (%.2fx)",
                                  sk.time, sk.intensity * 100.0, sk.speed);
                    k::ShowTooltip(tip);
                }
            }
        }
        dl->PopClipRect();
    }
    anim_.trims_drawn = 0;
    anim_.crossfades_drawn = 0;
    anim_.overlap_rect = ImVec4();
    if (timeline) {
        // The strips as drawn: dragged strip(s) show their live draft.
        std::vector<anim::Strip> shown = timeline->strips;
        const bool strip_drag = anim_.drag == DragStripMove || anim_.drag == DragStripLeft ||
                                anim_.drag == DragStripRight || anim_.drag == DragStripSlip ||
                                anim_.drag == DragStripStretch;
        if (strip_drag && anim_.drag_index >= 0 && anim_.drag_index < int(shown.size()))
            shown[std::size_t(anim_.drag_index)] = anim_.draft_strip;
        if (anim_.drag == DragGroupMove) {
            for (const auto& it : anim_.multi_sel)
                if (it.kind == 1 && it.index >= 0 && std::size_t(it.index) < shown.size())
                    shown[std::size_t(it.index)].start = float(std::clamp(
                        double(it.origin_start) + anim_.group_delta, 0.0,
                        double(anim::kDurationMax) - double(shown[std::size_t(it.index)].length)));
        }
        const bool pointer_free = hovered && anim_.drag == DragNone &&
                                  !ImGui::IsPopupOpen("##anim-menu");
        // Kara .mix neutral crossfade (#3A3A41 bg, #5D5D5D rim, #E6E6EA @ 80% curves)
        const ImU32 band_fill = IM_COL32(58, 58, 65, 255);
        const ImU32 band_rim = IM_COL32(93, 93, 93, 255);
        const ImU32 curve_ink = IM_COL32(230, 230, 234, 204);
        const ImU32 handle_ink = IM_COL32(255, 255, 255, 255);
        for (const Lane& lane : lanes) {
            if (lane.kind != LaneClip)
                continue;
            const float clip_pad_y = std::clamp((lane.h - 22.0f) * 0.5f, 3.0f, 7.0f);
            const float top = lane_top(lane) + clip_pad_y,
                        bottom = lane_top(lane) + lane.h - clip_pad_y;
            if (bottom < kLanesY || top > lanes_bottom)
                continue;
            // Clip boxes, bands and rims on whole pixels (crisp 1 px rims).
            auto snap_x = [&](float x) { return std::round(o.x + x * s); };
            const float py0 = std::round(o.y + top * s), py1 = std::round(o.y + bottom * s);
            const float rim_th = std::max(1.0f, std::round(s));
            const auto pairs = strip_overlaps(shown, lane.uid);
            // Each strip's own (non-overlapped) span: the outgoing bar runs up
            // to its overlap, the incoming one starts after it.
            struct Span {
                float x0, x1;          // the strip
                float solo0, solo1;    // its own region
                bool inner_l, inner_r;  // an edge inside a crossfade
            };
            std::vector<Span> spans(shown.size());
            for (std::size_t i = 0; i < shown.size(); ++i) {
                if (shown[i].uid != lane.uid)
                    continue;
                Span& span = spans[i];
                span.x0 = span.solo0 = x_of(shown[i].start);
                span.x1 = span.solo1 = x_of(shown[i].end());
                span.inner_l = span.inner_r = false;
                for (const auto& overlap : pairs) {
                    if (overlap.b == i) {
                        span.solo0 = std::max(span.solo0, x_of(overlap.end));
                        span.inner_l = true;
                    }
                    if (overlap.a == i) {
                        span.solo1 = std::min(span.solo1, x_of(overlap.start));
                        span.inner_r = true;
                    }
                }
            }
            // 1. Bars: Kara neutral #29292D default fill or Kara MC[0..7] color-mix(c 24%, #1a1a1d)
            static constexpr ImVec4 kKaraMC[8]{
                t::Rgb(0x42C572), t::Rgb(0x38B2B8), t::Rgb(0x4C8DF6), t::Rgb(0x9B7BF4),
                t::Rgb(0xEA6A8F), t::Rgb(0xE8705A), t::Rgb(0xF5A64C), t::Rgb(0xD9BF4C)};
            const ImVec4 kMixBase = t::Rgb(0x1A1A1D);
            for (std::size_t i = 0; i < shown.size(); ++i) {
                if (shown[i].uid != lane.uid)
                    continue;
                const Span& span = spans[i];
                if (span.solo1 - span.solo0 < 0.5f)
                    continue;
                const std::uint64_t tkey = (std::uint64_t(shown[i].uid) << 32) | std::uint64_t(i);
                int sw_i = 0;
                if (auto it = d.anim_clip_tint.find(tkey); it != d.anim_clip_tint.end())
                    sw_i = std::clamp(it->second, 0, 8);
                // Kara .clip keeps its fill on hover and when selected; only
                // the rim changes (step 3).
                const ImVec4 fill = sw_i == 0 ? t::Rgb(0x29292D)
                                              : t::Mix(kMixBase, kKaraMC[sw_i - 1], 0.24f);
                ImDrawFlags corners = ImDrawFlags_RoundCornersNone;
                if (!span.inner_l)
                    corners |= ImDrawFlags_RoundCornersLeft;
                if (!span.inner_r)
                    corners |= ImDrawFlags_RoundCornersRight;
                dl->AddRectFilled(ImVec2(snap_x(span.solo0), py0), ImVec2(snap_x(span.solo1), py1),
                                  t::U32(fill), 4 * s, corners);
                // Kara clip cycle ticks along bottom 5 px (shows Slip Y / Stretch X live!)
                const double cyc_sec = 2.0 / std::max(0.1, double(shown[i].speed));
                const float cyc_px = float(cyc_sec / std::max(1e-6, px_time));
                if (cyc_px >= 6.0f) {
                    const double phase =
                        std::fmod(double(shown[i].trim_in) / std::max(0.1, double(shown[i].speed)),
                                  cyc_sec);
                    const double t_first = double(shown[i].start) + (phase > 1e-4 ? (cyc_sec - phase) : cyc_sec);
                    dl->PushClipRect(screen(span.solo0, top), screen(span.solo1, bottom), true);
                    for (double tc = t_first; tc < double(shown[i].end()) - 1e-4; tc += cyc_sec) {
                        const float tx = x_of(tc);
                        if (tx > span.solo0 + 2.f && tx < span.solo1 - 2.f)
                            dl->AddLine(screen(tx, bottom - 5.f), screen(tx, bottom),
                                        IM_COL32(255, 255, 255, 43), s);
                    }
                    dl->PopClipRect();
                }
            }
            // 2. Blend bands: Kara neutral .mix (#3A3A41 + #5D5D5D top/bottom + #E6E6EA X)
            for (const auto& overlap : pairs) {
                const float bx0 = x_of(overlap.start), bx1 = x_of(overlap.end);
                if (bx1 - bx0 < 0.5f)
                    continue;
                // .mix: 1 px #5D5D5D borders top and bottom, inside the box.
                dl->AddRectFilled(ImVec2(snap_x(bx0), py0), ImVec2(snap_x(bx1), py1), band_fill);
                dl->AddRectFilled(ImVec2(snap_x(bx0), py0), ImVec2(snap_x(bx1), py0 + rim_th),
                                  band_rim);
                dl->AddRectFilled(ImVec2(snap_x(bx0), py1 - rim_th), ImVec2(snap_x(bx1), py1),
                                  band_rim);
                // Kara .mix svg: M0 8 C50 8 50 92 100 92 and its mirror, inside
                // the 1 px top/bottom rims.
                {
                    const float y8 = top + 1.0f + (bottom - top - 2.0f) * 0.08f;
                    const float y92 = top + 1.0f + (bottom - top - 2.0f) * 0.92f;
                    const float xm = (bx0 + bx1) * 0.5f;
                    dl->AddBezierCubic(screen(bx0, y8), screen(xm, y8), screen(xm, y92),
                                       screen(bx1, y92), curve_ink, 1.25f * s, 24);
                    dl->AddBezierCubic(screen(bx0, y92), screen(xm, y92), screen(xm, y8),
                                       screen(bx1, y8), curve_ink, 1.25f * s, 24);
                }
                ++anim_.crossfades_drawn;
                if (anim_.overlap_rect.z <= anim_.overlap_rect.x) {
                    const ImVec2 lo = screen(bx0, top), hi = screen(bx1, bottom);
                    anim_.overlap_rect = ImVec4(lo.x, lo.y, hi.x, hi.y);
                }
                // Hovering the band names its length.
                if (pointer_free && lane_hit == &lane && mouse_x >= bx0 && mouse_x <= bx1 &&
                    !(hit_kind == 1 && hit_edge != 0)) {
                    char tip[40];
                    std::snprintf(tip, sizeof(tip), "Crossfade %.2f s",
                                  double(overlap.end - overlap.start));
                    k::ShowTooltip(tip);
                }
            }
            // 3. Rims (Kara .clip): every strip its own 1 px rim around its own
            //    span, square where it joins a crossfade: #45454B at rest,
            //    #8B8B93 under the pointer, white when selected; a coloured
            //    strip uses its colour (58 % at rest, 85 % toward white on hover).
            for (std::size_t i = 0; i < shown.size(); ++i) {
                if (shown[i].uid != lane.uid)
                    continue;
                const Span& span = spans[i];
                if (span.solo1 - span.solo0 < 0.5f)
                    continue;
                const std::uint64_t tkey = (std::uint64_t(shown[i].uid) << 32) | std::uint64_t(i);
                int sw_i = 0;
                if (auto it = d.anim_clip_tint.find(tkey); it != d.anim_clip_tint.end())
                    sw_i = std::clamp(it->second, 0, 8);
                const bool chosen_strip = is_selected(1, int(i));
                const bool hot = pointer_free && hit_kind == 1 && hit_index == int(i);
                ImVec4 border_c = sw_i == 0 ? t::Rgb(0x45454B)
                                            : t::Mix(kMixBase, kKaraMC[sw_i - 1], 0.58f);
                if (chosen_strip)
                    border_c = t::text_primary;
                else if (hot)
                    border_c = sw_i == 0 ? t::text_dim
                                         : t::Mix(t::text_primary, kKaraMC[sw_i - 1], 0.85f);
                ImDrawFlags corners = ImDrawFlags_RoundCornersNone;
                if (!span.inner_l)
                    corners |= ImDrawFlags_RoundCornersLeft;
                if (!span.inner_r)
                    corners |= ImDrawFlags_RoundCornersRight;
                // The rim sits inside the strip on whole pixels, like a CSS border.
                anim_crisp_rim(dl, ImVec2(snap_x(span.solo0), py0),
                               ImVec2(snap_x(span.solo1), py1), t::U32(border_c), 4 * s, corners,
                               rim_th);
            }
            // 4. Trim handles only on a hovered or selected strip; an edge
            //    inside a crossfade only while it is the edge under the
            //    pointer (or being dragged). Kara: only with the Select
            //    tool, and never on a locked row.
            const bool handles_live = d.anim_clip_tool == 0 && !lane_is_locked(lane);
            for (std::size_t i = 0; i < shown.size() && handles_live; ++i) {
                if (shown[i].uid != lane.uid)
                    continue;
                const Span& span = spans[i];
                const bool chosen_strip = is_selected(1, int(i));
                const bool hot = pointer_free && hit_kind == 1 && hit_index == int(i);
                const bool dragged = strip_drag && anim_.drag_index == int(i);
                const bool group_dragged = anim_.drag == DragGroupMove && chosen_strip;
                if (!chosen_strip && !hot && !dragged)
                    continue;
                if (group_dragged)
                    continue;
                for (int side : {-1, 1}) {
                    const bool inner = side < 0 ? span.inner_l : span.inner_r;
                    const bool edge_hot = (hot && hit_edge == side) ||
                                          (dragged && anim_.drag == (side < 0 ? DragStripLeft
                                                                                : DragStripRight));
                    if (inner && !edge_hot)
                        continue;
                    if (dragged && anim_.drag == DragStripMove)
                        continue;
                    // Kara .clip b::after: 2 px white bars 3 px in from the
                    // outer edge, 4 px inside the 1 px border top and bottom;
                    // 50 % on a hovered or selected clip, 100 % on the edge
                    // under the pointer.
                    const float x = side < 0 ? span.x0 + 3.0f : span.x1 - 5.0f;
                    dl->AddRectFilled(screen(x, top + 5), screen(x + 2, bottom - 5),
                                      edge_hot ? handle_ink : IM_COL32(255, 255, 255, 128),
                                      1 * s);
                    ++anim_.trims_drawn;
                }
            }
            // 5. Clip names (Kara .clip: Inter 11, #D4D4D8, 9 px in, cut with
            //    "..."), kept to each strip's own span (never under an X); a
            //    speed other than 1x follows in #8B8B93 6 px after the name.
            for (std::size_t i = 0; i < shown.size(); ++i) {
                if (shown[i].uid != lane.uid)
                    continue;
                const Span& span = spans[i];
                const float x0 = std::max(span.solo0, kTrackX);
                const float x1 = span.solo1;
                if (x1 - x0 < 22)
                    continue;
                const std::string name = clip_label(scene.get(), shown[i].uid, shown[i].clip_id);
                char speed_txt[20] = "";
                if (std::abs(double(shown[i].speed) - 1.0) > 0.004)
                    std::snprintf(speed_txt, sizeof(speed_txt), "%.2fx", double(shown[i].speed));
                const std::uint64_t tkey =
                    (std::uint64_t(shown[i].uid) << 32) | std::uint64_t(i);
                int sw_i = 0;
                if (auto it = d.anim_clip_tint.find(tkey); it != d.anim_clip_tint.end())
                    sw_i = std::clamp(it->second, 0, 8);
                const ImVec4 txt_col = sw_i == 0 ? t::Rgb(0xD4D4D8)
                                                 : t::Mix(t::text_primary, kKaraMC[sw_i - 1], 0.22f);
                const ImVec4 em_col = sw_i == 0 ? t::text_dim
                                                : t::Mix(t::Rgb(0xC8C8CF), kKaraMC[sw_i - 1], 0.45f);
                const bool seamless =
                    x1 - x0 >= 44 && sr::clip_seamless_state(shown[i].clip_id) == 1;
                const float text_x0 = x0 + 9.0f;
                const float text_x1 = (seamless ? x1 - 18.0f : x1 - 9.0f);
                const float text_y = top + (bottom - top - 15.0f) * 0.5f;
                if (text_x1 - text_x0 >= 6.0f) {
                    dl->PushClipRect(screen(x0, top), screen(x1, bottom), true);
                    const float drawn = k::PaintFit(dl, k::Role::Small, name.c_str(),
                                                    screen(text_x0, text_y), 15, t::U32(txt_col),
                                                    (text_x1 - text_x0) * s);
                    if (speed_txt[0]) {
                        const float ex = text_x0 + drawn / s + 6.0f;
                        if (text_x1 - ex >= 12.0f)
                            k::PaintFit(dl, k::Role::Small, speed_txt, screen(ex, text_y), 15,
                                        t::U32(em_col), (text_x1 - ex) * s);
                    }
                    dl->PopClipRect();
                }
                if (seamless)
                    k::PaintInfinity(dl, screen(x1 - 10, (top + bottom) * 0.5f), 11 * s,
                                     t::U32(t::Rgb(0xe8c879, .85f)), 1.2f * s);
            }
        }
        // Diamonds: pose keys and move keys (a key at 0 s shows whole).
        // Kara .trk .dia: an 8 px #E8B44A square turned 45 deg (r 1, no rim),
        // growing with the lane (8 + (lane - 32) * .14); a selected key keeps
        // its gold and gains a 1.5 px white outline (.sel). Step keys stay a
        // square (0.9.1).
        const float dia_side = 8.0f + (bar_lane_h - 32.0f) * 0.14f;
        dl->PushClipRect(screen(kTrackX - dia_side - 3, kLanesY),
                         screen(track_end + dia_side + 3, lanes_bottom), false);
        auto diamond = [&](float x, float cy, bool chosen_key, anim::Easing easing) {
            const ImVec2 c = screen(x, cy);
            const ImU32 ring = t::U32(t::text_primary);
            if (easing == anim::Easing::Step) {
                const float h = dia_side * .5f * s;
                if (chosen_key)
                    dl->AddRectFilled(ImVec2(c.x - h - 1.5f * s, c.y - h - 1.5f * s),
                                      ImVec2(c.x + h + 1.5f * s, c.y + h + 1.5f * s), ring,
                                      2.0f * s);
                dl->AddRectFilled(ImVec2(c.x - h, c.y - h), ImVec2(c.x + h, c.y + h), accent,
                                  1.0f * s);
                return;
            }
            // Half diagonal of the turned square, less what its 1 px corner
            // radius trims off the tips.
            const float r = (dia_side * 0.70711f - 0.41f) * s;
            auto quad = [&](float rr, ImU32 col) {
                const ImVec2 pts[4]{ImVec2(c.x, c.y - rr), ImVec2(c.x + rr, c.y),
                                    ImVec2(c.x, c.y + rr), ImVec2(c.x - rr, c.y)};
                dl->AddConvexPolyFilled(pts, 4, col);
            };
            if (chosen_key)
                quad(r + 1.5f * 1.41421f * s, ring);
            quad(r, accent);
        };
        for (std::size_t i = 0; i < timeline->poses.size(); ++i) {
            const auto& key = timeline->poses[i];
            for (const Lane& lane : lanes)
                if (lane.kind == LanePose && lane.uid == key.uid) {
                    const bool chosen_key = is_selected(2, int(i));
                    const bool dragging = anim_.drag == DragPoseKey && anim_.drag_index == int(i);
                    const bool group_drag = anim_.drag == DragGroupMove && chosen_key;
                    const double kt = dragging ? double(anim_.draft_time)
                                      : group_drag
                                          ? std::clamp(double(key.time) + anim_.group_delta, 0.0,
                                                       double(anim::kDurationMax))
                                          : held_time(2, int(i), double(key.time));
                    diamond(x_of(kt), lane_top(lane) + lane.h * .5f, chosen_key, key.easing);
                }
        }
        for (std::size_t i = 0; i < timeline->moves.size(); ++i) {
            const auto& key = timeline->moves[i];
            for (const Lane& lane : lanes)
                if (lane.kind == LaneMove && lane.uid == key.uid) {
                    const bool chosen_key = is_selected(3, int(i));
                    const bool dragging = anim_.drag == DragMoveKey && anim_.drag_index == int(i);
                    const bool group_drag = anim_.drag == DragGroupMove && chosen_key;
                    const double kt = dragging ? double(anim_.draft_time)
                                      : group_drag
                                          ? std::clamp(double(key.time) + anim_.group_delta, 0.0,
                                                       double(anim::kDurationMax))
                                          : held_time(3, int(i), double(key.time));
                    diamond(x_of(kt), lane_top(lane) + lane.h * .5f, chosen_key, key.easing);
                }
        }
        dl->PopClipRect();
    }
    // Stage FX strips (Option A single-track blending, matching Clip lanes):
    // overlapping FX cues on the same lane fuse into one violet blend band with
    // soft smoothstep >< curves, both edges stay grabbable inside a crossfade,
    // and live particle fade-out handles the tail cleanly.
    anim_.fx_strips_drawn = 0;
    anim_.fx_crossfades_drawn = 0;
    if (fx_count) {
        const bool pointer_free = hovered && anim_.drag == DragNone &&
                                  !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
        const bool fx_single_drag = anim_.drag == DragFxMove || anim_.drag == DragFxLeft ||
                                    anim_.drag == DragFxRight;
        std::vector<FxDrawn> shown_fx(fx_count);
        for (std::uint32_t i = 0; i < fx_count; ++i) {
            const auto& cue = fx->cues[i];
            shown_fx[i].lane_uid = fx_lane_uid(cue);
            shown_fx[i].track = int(cue.track);
            shown_fx[i].start = cue.start;
            shown_fx[i].length = cue.duration;
            if (fx_single_drag && anim_.drag_index == int(i)) {
                shown_fx[i].start = anim_.fx_draft_start;
                shown_fx[i].length = anim_.fx_draft_length;
                if (anim_.drag == DragFxMove)
                    shown_fx[i].track = anim_.fx_draft_track;
            } else if (anim_.drag == DragGroupMove && is_selected(5, int(i))) {
                shown_fx[i].start = float(std::clamp(
                    double(cue.start) + anim_.group_delta, 0.0, double(stage_fx::kStartMax)));
            }
        }
        const ImU32 fx_band_fill = t::U32(ImVec4(kFxViolet.x, kFxViolet.y, kFxViolet.z, .22f));
        const ImU32 fx_curve_ink = t::U32(t::Rgb(0xf1e6ff, .50f));
        const ImU32 fx_handle_ink = t::U32(t::Rgb(0xf7f2ff, .88f));
        for (const Lane& lane : lanes) {
            if (lane.kind != LaneFx)
                continue;
            const float inset = std::clamp((lane.h - 22.0f) * 0.5f, 3.0f, 7.0f);
            const float top = lane_top(lane) + inset, bottom = lane_top(lane) + lane.h - inset;
            if (bottom < kLanesY || top > lanes_bottom)
                continue;
            const auto pairs = fx_overlaps(shown_fx, lane.uid, lane.fx_track);
            struct FxSpan {
                float x0, x1;
                float solo0, solo1;
                bool inner_l, inner_r;
            };
            std::vector<FxSpan> spans(fx_count);
            for (std::uint32_t i = 0; i < fx_count; ++i) {
                if (shown_fx[i].lane_uid != lane.uid || shown_fx[i].track != lane.fx_track)
                    continue;
                FxSpan& sp = spans[i];
                sp.x0 = sp.solo0 = x_of(shown_fx[i].start);
                sp.x1 = sp.solo1 = std::max(sp.x0 + kFxMinWidth, x_of(shown_fx[i].end()));
                sp.inner_l = sp.inner_r = false;
                for (const auto& ov : pairs) {
                    if (ov.b == i) {
                        sp.solo0 = std::max(sp.solo0, x_of(ov.end));
                        sp.inner_l = true;
                    }
                    if (ov.a == i) {
                        sp.solo1 = std::min(sp.solo1, x_of(ov.start));
                        sp.inner_r = true;
                    }
                }
            }
            // 1. Solo violet bars (rounded only on outer ends).
            for (std::uint32_t i = 0; i < fx_count; ++i) {
                if (shown_fx[i].lane_uid != lane.uid || shown_fx[i].track != lane.fx_track)
                    continue;
                const FxSpan& sp = spans[i];
                if (sp.x1 < kTrackX || sp.x0 > track_end)
                    continue;
                const bool chosen_fx = is_selected(5, int(i));
                const bool dragging = (fx_single_drag && anim_.drag_index == int(i)) ||
                                      (anim_.drag == DragGroupMove && chosen_fx);
                const bool hot = pointer_free && hit_kind == 6 && hit_index == int(i);
                if (sp.solo1 - sp.solo0 >= 0.5f) {
                    // Kara Stage FX clip: #34284F fill, #6A4FB0 rim, #DCCFFF text
                    ImVec4 fill = chosen_fx || dragging ? t::Rgb(0x4A3A73)
                                  : hot                 ? t::Rgb(0x3F3060)
                                                        : t::Rgb(0x34284F);
                    ImDrawFlags corners = ImDrawFlags_RoundCornersNone;
                    if (!sp.inner_l)
                        corners |= ImDrawFlags_RoundCornersLeft;
                    if (!sp.inner_r)
                        corners |= ImDrawFlags_RoundCornersRight;
                    dl->AddRectFilled(screen(sp.solo0, top), screen(sp.solo1, bottom),
                                      t::U32(fill), 4 * s, corners);
                }
                const ImVec2 lo = screen(sp.x0, top), hi = screen(sp.x1, bottom);
                if (!anim_.fx_strips_drawn)
                    anim_.rects[24] = ImVec4(lo.x, lo.y, hi.x, hi.y);
                ++anim_.fx_strips_drawn;
                if (hot || dragging) {
                    const auto& cue = fx->cues[i];
                    const std::string name = stage_fx::display_name(cue.path);
                    const char* where =
                        lane.uid ? stage_fx::kAnchorLabels[std::size_t(cue.anchor)] : "World";
                    char tip[220];
                    if (dragging)
                        std::snprintf(tip, sizeof(tip), "%s \xC2\xB7 %.2f s to %.2f s",
                                      name.c_str(), double(shown_fx[i].start),
                                      double(shown_fx[i].end()));
                    else
                        std::snprintf(tip, sizeof(tip),
                                      "%s \xC2\xB7 %.2f s to %.2f s \xC2\xB7 %s - "
                                      "drag to move, drag edges to trim, Shift snaps",
                                      name.c_str(), double(shown_fx[i].start),
                                      double(shown_fx[i].end()), where);
                    k::ShowTooltip(tip);
                }
            }
            // 2. FX blend bands: cohesive violet tint + smoothstep >< curves.
            for (const auto& ov : pairs) {
                const float bx0 = x_of(ov.start), bx1 = x_of(ov.end);
                if (bx1 - bx0 < 0.5f || bx1 < kTrackX || bx0 > track_end)
                    continue;
                dl->AddRectFilled(screen(bx0, top), screen(bx1, bottom), fx_band_fill);
                constexpr int kSteps = 24;
                ImVec2 out_curve[kSteps + 1], in_curve[kSteps + 1];
                const float c_inset = 2.0f;
                const float span_y = std::max(1.0f, (bottom - c_inset) - (top + c_inset));
                for (int step = 0; step <= kSteps; ++step) {
                    const float u = float(step) / kSteps;
                    const float w = anim::ease(anim::Easing::Smooth, u);
                    const float x = bx0 + (bx1 - bx0) * u;
                    out_curve[step] = screen(x, top + c_inset + span_y * w);
                    in_curve[step] = screen(x, bottom - c_inset - span_y * w);
                }
                dl->AddPolyline(out_curve, kSteps + 1, fx_curve_ink, ImDrawFlags_None, 1.25f * s);
                dl->AddPolyline(in_curve, kSteps + 1, fx_curve_ink, ImDrawFlags_None, 1.25f * s);
                ++anim_.fx_crossfades_drawn;
                if (pointer_free && lane_hit == &lane && mouse_x >= bx0 && mouse_x <= bx1 &&
                    !(hit_kind == 6 && hit_edge != 0)) {
                    char tip[48];
                    std::snprintf(tip, sizeof(tip), "FX blend %.2f s",
                                  double(ov.end - ov.start));
                    k::ShowTooltip(tip);
                }
            }
            // 3. Fused outer violet rim + crisp white outline on selected cues.
            {
                std::vector<std::uint32_t> order;
                for (std::uint32_t i = 0; i < fx_count; ++i)
                    if (shown_fx[i].lane_uid == lane.uid && shown_fx[i].track == lane.fx_track &&
                        spans[i].x1 - spans[i].x0 >= 0.5f)
                        order.push_back(i);
                std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) {
                    return shown_fx[a].start < shown_fx[b].start;
                });
                const ImU32 rim = t::U32(t::Rgb(0x6A4FB0));
                for (std::size_t at = 0; at < order.size();) {
                    float rx0 = spans[order[at]].x0, rx1 = spans[order[at]].x1;
                    std::size_t next = at + 1;
                    while (next < order.size() && spans[order[next]].x0 < rx1) {
                        rx1 = std::max(rx1, spans[order[next]].x1);
                        ++next;
                    }
                    const ImVec2 lo = screen(rx0, top), hi = screen(rx1, bottom);
                    dl->AddRect(lo, hi, rim, 4 * s, 0, s);
                    at = next;
                }
                for (std::uint32_t i = 0; i < fx_count; ++i) {
                    if (shown_fx[i].lane_uid != lane.uid || shown_fx[i].track != lane.fx_track ||
                        !is_selected(5, int(i)))
                        continue;
                    const FxSpan& sp = spans[i];
                    const ImVec2 lo = screen(sp.x0, top), hi = screen(sp.x1, bottom);
                    dl->AddRect(lo, hi, t::U32(t::text_primary), 4 * s, 0, 1.25f * s);
                }
            }
            // 4. Trim grips (left & right on hovered/selected/dragged FX cues).
            for (std::uint32_t i = 0; i < fx_count; ++i) {
                if (shown_fx[i].lane_uid != lane.uid || shown_fx[i].track != lane.fx_track)
                    continue;
                const FxSpan& sp = spans[i];
                const bool chosen_fx = is_selected(5, int(i));
                const bool hot = pointer_free && hit_kind == 6 && hit_index == int(i);
                const bool dragged = fx_single_drag && anim_.drag_index == int(i);
                const bool group_dragged = anim_.drag == DragGroupMove && chosen_fx;
                if ((!chosen_fx && !hot && !dragged) || group_dragged)
                    continue;
                if (sp.x1 - sp.x0 <= 14)
                    continue;
                for (int side : {-1, 1}) {
                    const bool inner = side < 0 ? sp.inner_l : sp.inner_r;
                    const bool edge_hot = (hot && hit_edge == side) ||
                                          (dragged && anim_.drag == (side < 0 ? DragFxLeft
                                                                              : DragFxRight));
                    if (inner && !edge_hot)
                        continue;
                    if (dragged && anim_.drag == DragFxMove)
                        continue;
                    const float gx = side < 0 ? sp.x0 + 2.5f : sp.x1 - 4.5f;
                    dl->AddRectFilled(screen(gx, top + 4), screen(gx + 2, bottom - 4),
                                      edge_hot ? fx_handle_ink : t::U32(t::Rgb(0xf7f2ff, .55f)),
                                      1 * s);
                }
            }
            // 5. Effect name inside each cue's solo span (Kara .clip.fx: #DCCFFF,
            //    the .clip text: Inter 11, 9 px in, cut with "...").
            for (std::uint32_t i = 0; i < fx_count; ++i) {
                if (shown_fx[i].lane_uid != lane.uid || shown_fx[i].track != lane.fx_track)
                    continue;
                const FxSpan& sp = spans[i];
                const float lx0 = std::max(sp.solo0, kTrackX);
                const float lx1 = sp.solo1;
                if (lx1 - lx0 >= 24) {
                    const std::string name = stage_fx::display_name(fx->cues[i].path);
                    dl->PushClipRect(screen(lx0, top), screen(lx1, bottom), true);
                    k::PaintFit(dl, k::Role::Small, name.c_str(),
                                screen(lx0 + 9, top + (bottom - top - 15.f) * 0.5f), 15,
                                t::U32(t::Rgb(0xDCCFFF)), (lx1 - lx0 - 18.0f) * s);
                    dl->PopClipRect();
                }
            }
        }
        // Subtle drop-slot ghost when dragging an FX strip below its last FX
        // lane to create a new FX track (FX 2, FX 3, ...).
        if (anim_.drag == DragFxMove && anim_.fx_drop_new_track && anim_.drag_index >= 0 &&
            std::uint32_t(anim_.drag_index) < fx_count) {
            const std::uint32_t owner_uid = fx_lane_uid(fx->cues[std::size_t(anim_.drag_index)]);
            float drop_y = -1.0f;
            float drop_h = kClipLane;
            for (const Lane& ln : lanes)
                if (ln.kind == LaneFx && ln.uid == owner_uid) {
                    drop_y = lane_top(ln) + ln.h + kLaneGap;
                    drop_h = ln.h;
                }
            if (drop_y >= kLanesY && drop_y < lanes_bottom) {
                const float gx0 = x_of(anim_.fx_draft_start);
                const float gx1 =
                    std::max(gx0 + kFxMinWidth, x_of(anim_.fx_draft_start + anim_.fx_draft_length));
                const ImVec2 lo = screen(gx0, drop_y + 1), hi = screen(gx1, drop_y + drop_h - 1);
                ImVec4 ghost = kFxViolet;
                ghost.w = .26f;
                dl->AddRectFilled(lo, hi, t::U32(ghost), 4 * s);
                dl->AddRect(lo, hi, t::U32(t::Rgb(0xDCE1EA, .70f)), 4 * s, 0, s);
                char badge[32];
                std::snprintf(badge, sizeof(badge), "+ FX %d", anim_.fx_draft_track + 1);
                k::PaintText(dl, k::Role::Small, badge,
                             screen(gx0 + 6, drop_y + (drop_h - 14) * .5f), 14,
                             t::U32(t::text_primary));
            }
        }
    }
    // Locked-row 42% opacity veil (.lkd .ln { opacity: .42 }) + Split blade (#blade)
    for (const Lane& ln : lanes) {
        const float ly0 = lane_top(ln);
        if (ly0 + ln.h < kLanesY || ly0 > lanes_bottom)
            continue;
        if (lane_is_locked(ln)) {
            dl->AddRectFilled(screen(kTrackX, ly0), screen(track_end, ly0 + ln.h),
                              IM_COL32(14, 14, 14, 148));
        }
    }
    if (d.anim_clip_tool == 1 && hovered && lane_hit && !lane_is_locked(*lane_hit) &&
        (hit_kind == 1 || hit_kind == 8) && mouse_x >= kTrackX && mouse_x <= track_end) {
        const float bx = std::round(o.x + mouse_x * s) + 0.5f;
        const float ly0 = lane_top(*lane_hit);
        dl->AddLine(ImVec2(bx, o.y + ly0 * s), ImVec2(bx, o.y + (ly0 + lane_hit->h) * s),
                    t::U32(t::playhead), std::max(1.0f, s));
    }
    // Marquee selection box (Kara #marq: rgba(255,255,255,0.07) fill + #A6A6A6 border).
    if (anim_.drag == DragMarquee && anim_.marquee_active) {
        const float rx0 = std::min(anim_.marquee_start.x, anim_.marquee_end.x);
        const float rx1 = std::max(anim_.marquee_start.x, anim_.marquee_end.x);
        const float ry0 = std::min(anim_.marquee_start.y, anim_.marquee_end.y);
        const float ry1 = std::max(anim_.marquee_start.y, anim_.marquee_end.y);
        const ImVec2 lo = screen(rx0, ry0), hi = screen(rx1, ry1);
        dl->AddRectFilled(lo, hi, IM_COL32(255, 255, 255, 18), 2 * s);
        dl->AddRect(lo, hi, t::U32(t::text_muted), 2 * s, 0, s);
    }
    dl->PopClipRect();
    // Neutral silver-white vertical Shift-snap guide line across ruler and lanes.
    if (anim_.drag_snap_active) {
        const float sx = x_of(anim_.drag_snap_time);
        if (sx >= kTrackX - 1 && sx <= track_end + 1) {
            const ImVec2 top = screen(sx, kRulerY), bottom = screen(sx, lanes_bottom);
            const float cx = std::round(top.x) + .5f;
            dl->AddRectFilled(ImVec2(cx - 1.5f * s, top.y), ImVec2(cx + 1.5f * s, bottom.y),
                              t::U32(t::Rgb(0xDCE1EA, .08f)), s);
            dl->AddLine(ImVec2(cx, top.y), ImVec2(cx, bottom.y),
                        t::U32(t::Rgb(0xDCE1EA, .65f)), s);
        }
    }
    // A hovered or dragged marker pin: a soft gold hairline from its tip down
    // through the ruler, the audio drawer and the lanes.
    if (anim_.marker_hair_x >= 0.0f) {
        const float cx = anim_.marker_hair_x + .5f;
        dl->PushClipRect(screen(kTrackX, kRulerY), screen(track_end, lanes_bottom), true);
        dl->AddLine(ImVec2(cx, o.y + kRulerY * s), ImVec2(cx, o.y + lanes_bottom * s),
                    t::U32(ImVec4(0.96f, 0.80f, 0.45f, anim_.drag == DragMarker ? .55f : .38f)),
                    std::max(1.0f, s));
        dl->PopClipRect();
    }
    // Playhead: Kara #FFFFFF 2 px vertical line + 10x8 rounded white cap, clipped to track.
    {
        const float x = x_of(now);
        const bool snapped = anim_.drag == DragScrub && anim_.scrub_snapped;
        anim_.snap_shown = false;
        if (x >= kTrackX - 1 && x <= track_end + 1) {
            dl->PushClipRect(screen(kTrackX, kRulerY), screen(track_end, lanes_bottom), true);
            const ImVec2 top = screen(x, kRulerY), bottom = screen(x, lanes_bottom);
            const float cx = std::round(top.x) + .5f;
            const ImU32 ph = t::U32(t::playhead);
            if (snapped) {
                dl->AddRectFilled(ImVec2(cx - 2.0f * s, top.y), ImVec2(cx + 2.0f * s, bottom.y),
                                  IM_COL32(255, 255, 255, 36), s);
                anim_.snap_shown = true;
            }
            dl->AddLine(ImVec2(cx, top.y), ImVec2(cx, bottom.y), ph, 2.0f * s);
            dl->AddRectFilled(ImVec2(cx - 5.0f * s, top.y),
                              ImVec2(cx + 5.0f * s, top.y + 8.0f * s), ph, 2.0f * s);
            dl->PopClipRect();
        }
        anim_.playhead_x = o.x + x * s;
        if (anim_.drag == DragScrub && have_replay_info) {
            std::int64_t scrub_tick = 0;
            if (replay_tick_at(now, scrub_tick)) {
                char tip[96];
                if (anim_.replay_sync)
                    std::snprintf(tip, sizeof(tip), "%.2f s \xC2\xB7 Tick %lld", now,
                                  static_cast<long long>(scrub_tick));
                else
                    std::snprintf(tip, sizeof(tip), "%.2f s \xC2\xB7 Tick %lld (Sync off)", now,
                                  static_cast<long long>(scrub_tick));
                k::ShowTooltipImmediate(tip);
            }
        }
    }
    // Kara #13 & #15: empty-timeline hint uses the unified boxed (i) notice look and paints
    // AFTER the playhead so the playhead line never cuts across it.
    if (!has_tracks) {
        const char* hint = scene_count
                               ? "Select a character, then + Key Pose, + Key Move or + Add Clip."
                               : "Place a character or a prop in the Scene drawer to animate it.";
        const Lane& last = lanes.back();
        const float box_h = 32.0f;
        const float raw_y = std::max(kLanesY + kCameraLane + 10.0f, lane_top(last) + last.h + 8.0f);
        const float hint_y = std::min(raw_y, lanes_bottom - box_h - 4.0f);
        if (hint_y >= kLanesY + 4.0f && hint_y + box_h <= lanes_bottom) {
            const float box_w =
                std::min(track_w - 24.0f, std::ceil(k::TextWidth(hint, k::Role::Body)) + 45.0f);
            const ImVec2 b0 = screen(kTrackX + 12.0f, hint_y);
            const ImVec2 b1 = screen(kTrackX + 12.0f + box_w, hint_y + box_h);
            dl->AddRectFilled(b0, b1, t::U32(t::bg_field_soft), 4.0f * s);
            dl->AddRect(ImVec2(b0.x + 0.5f * s, b0.y + 0.5f * s),
                        ImVec2(b1.x - 0.5f * s, b1.y - 0.5f * s), t::U32(t::border_default),
                        3.5f * s, 0, s);
            // .lib-notice text and (i): --c-text-muted #8B8B93.
            k::StaticInfoIcon(dl, ImVec2(b0.x + 10.0f * s, b0.y + 9.5f * s),
                              t::U32(t::text_dim));
            k::PaintText(dl, k::Role::Body, hint, ImVec2(b0.x + 31.0f * s, b0.y + 8.0f * s), 16.0f,
                         t::U32(t::text_dim));
        }
    }
    anim_.replay_sync_rect = ImVec4();
    // Compact Replay-only Sync toggle pill beside the 20 px #preview bar (hidden in Stage).
    if (!stage_ui_ && show_preview) {
        const ImVec2 s0 = anim_px_snap(screen(20.f, bar_top)),
                     s1 = anim_px_snap(screen(76.f, bar_bottom));
        ImGui::SetCursorScreenPos(s0);
        if (ImGui::InvisibleButton("##anim-replay-sync", ImVec2(s1.x - s0.x, s1.y - s0.y))) {
            anim_.replay_sync = !anim_.replay_sync;
            if (!anim_.replay_sync)
                anim_.replay_sync_playing = false;
        }
        const bool shov = ImGui::IsItemHovered();
        const ImU32 sbg = t::U32(shov ? t::bg_field_soft : t::bg_field);
        const ImU32 sedge = t::U32(shov ? t::border_soft : t::border_default);
        dl->AddRectFilled(s0, s1, sbg, 4.f * s);
        anim_crisp_rim(dl, s0, s1, sedge, 4.0f * s, ImDrawFlags_RoundCornersAll, s);
        const float cy = (s0.y + s1.y) * 0.5f;
        dl->AddCircleFilled(ImVec2(s0.x + 11.f * s, cy), 3.f * s,
                            t::U32(anim_.replay_sync ? t::key_gold : t::text_dim), 12);
        k::PaintText(dl, k::Role::Small, "Sync", ImVec2(s0.x + 19.f * s, s0.y + 3.f * s), 14.f,
                     t::U32(anim_.replay_sync ? t::text_primary : t::text_muted));
        if (shov)
            k::ShowTooltip(anim_.replay_sync
                               ? "Replay Sync ON: scrubbing or playing Anim drives the game replay."
                               : "Replay Sync OFF: scrub or preview Anim independently of the replay.");
        anim_.replay_sync_rect = ImVec4(s0.x, s0.y, s1.x, s1.y);
    }
    // ----- Kara #preview 20 px Zoom / Scroll Bar (neutral dark chrome + ticks + round handles) -----
    if (show_preview) {
        float tx0 = 0, tx1 = 0;
        thumb_of(tx0, tx1);
        const float radius = kBarH * .5f * s;
        const ImVec2 trough_min = screen(kTrackX, bar_top), trough_max = screen(track_end, bar_bottom);
        dl->AddRectFilled(trough_min, trough_max, t::U32(t::bg_field), radius);
        dl->AddRect(trough_min, trough_max, t::U32(t::border_default), radius, 0, s);
        // Subtle played fill + active In/Out band inside #preview (Kara PX(t) = P + t/full * inner_w)
        const float play_x = px_of_bar(now);
        if (play_x > kTrackX + 2.f)
            dl->AddRectFilled(screen(kTrackX + 1.f, bar_top + 1.f),
                              screen(play_x, bar_bottom - 1.f), IM_COL32(166, 166, 166, 16),
                              radius, ImDrawFlags_RoundCornersLeft);
        if (show_loop_range && eff_loop_out > eff_loop_in) {
            // Kara #preview .io: a neutral rgba(166,166,166,.1) band (blue
            // stays on the ruler's range only).
            dl->AddRectFilled(screen(px_of_bar(eff_loop_in), bar_top + 1.f),
                              screen(px_of_bar(eff_loop_out), bar_bottom - 1.f),
                              IM_COL32(166, 166, 166, 26));
        }
        // Crisp 1 px #D4D4D8 ticks for all Anim items (Kara #preview .bg u)
        const ImU32 tick_col = IM_COL32(212, 212, 216, 180);
        auto draw_bar_tick = [&](double t, ImU32 col) {
            const float kx = px_of_bar(t);
            dl->AddLine(screen(kx, bar_top + 4.f), screen(kx, bar_bottom - 4.f), col, s);
        };
        if (graph) {
            for (const auto& ck : graph->graph_keys())
                draw_bar_tick(ck.time, tick_col);
        }
        if (timeline) {
            for (const auto& st : timeline->strips)
                draw_bar_tick(double(st.start), tick_col);
            for (const auto& pk : timeline->poses)
                draw_bar_tick(double(pk.time), tick_col);
            for (const auto& mk : timeline->moves)
                draw_bar_tick(double(mk.time), tick_col);
        }
        if (fx) {
            for (std::uint32_t i = 0; i < fx_count; ++i)
                draw_bar_tick(double(fx->cues[i].start), tick_col);
        }
        for (unsigned i = 0; i < marker_count; ++i)
            draw_bar_tick(double(audio->markers[i].time_s), IM_COL32(232, 180, 74, 215));
        const bool hot = anim_.bar_drag != 0 || (bar_hovered && bar_part != 0);
        const ImVec2 thumb_min = screen(tx0, bar_top + 1.f), thumb_max = screen(tx1, bar_bottom - 1.f);
        dl->AddRect(thumb_min, thumb_max, t::U32(hot ? t::text_hover : t::text_muted), 9.f * s, 0, s);
        for (int hi = 0; hi < 2; ++hi) {
            const float hx = hi == 0 ? (tx0 + 9.f) : (tx1 - 9.f);
            const bool hhot = anim_.bar_drag == (hi + 2) || (bar_hovered && bar_part == (hi + 2));
            dl->AddCircleFilled(screen(hx, (bar_top + bar_bottom) * 0.5f), 9.f * s,
                                t::U32(t::bg_field_soft), 20);
            dl->AddCircle(screen(hx, (bar_top + bar_bottom) * 0.5f), 9.f * s,
                          hhot ? t::U32(t::text_primary) : IM_COL32(148, 148, 148, 255), 20, s);
        }
        // Contained white #FFFFFF playhead inside #preview (Kara #preview .ph)
        dl->AddLine(screen(play_x, bar_top - 1.f), screen(play_x, bar_bottom + 1.f),
                    t::U32(t::playhead), 2.f * s);
        anim_.rects[14] = ImVec4(trough_min.x, trough_min.y, trough_max.x, trough_max.y);
        anim_.rects[15] = ImVec4(thumb_min.x, thumb_min.y, thumb_max.x, thumb_max.y);
        if (bar_hovered && !anim_.bar_drag)
            k::ShowTooltip("Drag window to pan \xC2\xB7 Drag round ends to zoom \xC2\xB7 Double-click to fit.",
                           ImRect(trough_min, trough_max));
    } else {
        anim_.rects[14] = anim_.rects[15] = ImVec4();
    }
    // ----- Vertical lane scrollbar visuals (neutral Kara chrome) ---
    if (vbar_shown) {
        vthumb_place();
        const float radius = (vbar_x1 - vbar_x0) * .5f * s;
        const ImVec2 trough_min = screen(vbar_x0, kLanesY), trough_max = screen(vbar_x1, lanes_bottom);
        dl->AddRectFilled(trough_min, trough_max, t::U32(t::bg_field), radius);
        dl->AddRect(trough_min, trough_max, t::U32(t::border_default), radius, 0, s);
        const bool hot = anim_.vbar_drag || vbar_hovered;
        const ImVec4 thumb = anim_.vbar_drag ? t::Rgb(0x6E6E76)
                             : hot           ? t::Rgb(0x5A5A62)
                                             : t::Rgb(0x3D3D43);
        const ImVec2 thumb_min = screen(vbar_x0, vthumb_y),
                     thumb_max = screen(vbar_x1, vthumb_y + vthumb_h);
        dl->AddRectFilled(thumb_min, thumb_max, t::U32(thumb), radius);
        dl->AddRect(thumb_min, thumb_max, t::U32(hot ? t::text_muted : t::border_default), radius,
                    0, s);
        anim_.rects[16] = ImVec4(trough_min.x, trough_min.y, trough_max.x, trough_max.y);
        anim_.rects[17] = ImVec4(thumb_min.x, thumb_min.y, thumb_max.x, thumb_max.y);
        if (vbar_hovered && !anim_.vbar_drag)
            k::ShowTooltip("Drag to scroll the lanes; click to jump. Wheel over the lanes "
                           "scrolls them; Shift+Wheel pans the timeline instead.",
                           ImRect(trough_min, trough_max));
    } else {
        anim_.rects[16] = anim_.rects[17] = ImVec4();
    }
    // ----- Kara #side right-edge vertical lane-height slider (x = 1084..1100, 24..64 px) -----
    if (show_side) {
        const ImVec2 s_min = screen(kSideX0, kRulerY);
        const ImVec2 s_max = screen(kSideX0 + kSideW, lanes_bottom);
        anim_.rects[18] = ImVec4(s_min.x, s_min.y, s_max.x, s_max.y);
        ImGui::SetCursorScreenPos(s_min);
        ImGui::InvisibleButton("##anim-side-resizer",
                               ImVec2(kSideW * s, std::max(24.f, lanes_bottom - kRulerY) * s));
        const bool shov = ImGui::IsItemHovered();
        if (shov || d.bar_side_dragging)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        if (shov && ImGui::IsMouseDoubleClicked(0)) {
            d.bar_lane_h = 32.f;
            d.bar_side_dragging = false;
            anim_.user_resized = false;
        } else if (shov && ImGui::IsMouseClicked(0)) {
            d.bar_side_dragging = true;
            d.bar_side_grab_y = io.MousePos.y;
            d.bar_side_origin_h = d.bar_lane_h;
            anim_.user_resized = false;
        }
        if (d.bar_side_dragging) {
            if (ImGui::IsMouseDown(0)) {
                const float dy = (d.bar_side_grab_y - io.MousePos.y) / s;
                d.bar_lane_h = std::clamp(d.bar_side_origin_h + dy, 24.f, 64.f);
            } else {
                d.bar_side_dragging = false;
            }
        }
        dl->AddRectFilled(ImVec2(s_min.x + 2.f * s, s_min.y + 2.f * s),
                          ImVec2(s_max.x - 2.f * s, s_max.y - 2.f * s),
                          IM_COL32(52, 52, 58, 255), 6.f * s);
        const float kcx = (s_min.x + s_max.x) * 0.5f;
        const ImU32 kcol =
            t::U32(shov || d.bar_side_dragging ? t::text_primary : t::text_muted);
        for (float ky : {s_min.y + 8.f * s, s_max.y - 8.f * s}) {
            dl->AddCircleFilled(ImVec2(kcx, ky), 7.f * s, t::U32(t::bg_field_soft), 18);
            dl->AddCircle(ImVec2(kcx, ky), 7.f * s, kcol, 18, s);
        }
        if (shov && !d.bar_side_dragging)
            k::ShowTooltip("Drag to resize lane height (double-click to reset to 32 px).");
    } else {
        anim_.rects[18] = ImVec4();
    }
    k::EndRegion();
}

namespace clip_ui {
std::size_t chain_count(std::uint32_t uid) {
    const auto timeline = editor_scene_anim_snapshot();
    std::size_t count = 0;
    if (timeline)
        for (const auto& strip : timeline->strips)
            count += strip.uid == uid ? 1u : 0u;
    return count;
}

int active_strip(const anim::Timeline& timeline, std::uint32_t uid) {
    if (!uid || !timeline.has_strips(uid))
        return -1;
    const double now = anim_panel_time();
    anim::ClipLayer layers[2];
    const std::size_t count = anim::clip_layers(timeline, uid, now, layers);
    if (count) {
        const std::size_t dominant = count == 2 && layers[1].weight >= 0.5f ? 1 : 0;
        if (layers[dominant].index < timeline.strips.size())
            return int(layers[dominant].index);
    }
    int before = -1, first = -1;
    for (std::size_t i = 0; i < timeline.strips.size(); ++i) {
        const anim::Strip& strip = timeline.strips[i];
        if (strip.uid != uid)
            continue;
        if (first < 0 || strip.start < timeline.strips[std::size_t(first)].start)
            first = int(i);
        if (double(strip.start) <= now &&
            (before < 0 || strip.start >= timeline.strips[std::size_t(before)].start))
            before = int(i);
    }
    return before >= 0 ? before : first;
}

bool edit_strip(RailDesignState& d, const anim::Strip& strip, int index, bool loop,
                bool in_place, float speed) {
    if (index < 0)
        return false;
    CameraPose p{};
    p[0] = 1;
    p[1] = strip.start;
    p[2] = strip.length;
    p[3] = strip.trim_in;
    p[4] = std::clamp(std::round(speed * 100.0f) / 100.0f, rig::kClipSpeedMin, rig::kClipSpeedMax);
    p[5] = (loop ? anim::kStripLoop : 0u) | (in_place ? anim::kStripInPlace : 0u);
    return d.send(EditorAction::SceneAnimClip, double(index), &p);
}

std::string chain_tooltip(const RailDesignState& d, std::uint32_t uid) {
    const std::size_t count = chain_count(uid);
    char text[200];
    std::snprintf(text, sizeof(text),
                  "Adds this clip at the Anim playhead: after the clip under it with a %.2f s "
                  "crossfade, or right at the playhead in a gap. One undo step. %zu clip%s in chain.",
                  double(d.sandbox.chain_blend), count, count == 1 ? "" : "s");
    return text;
}

bool chain(RailDesignState& d, unsigned selected_index, std::uint32_t uid, std::uint32_t id,
           float speed, bool loop, bool in_place) {
    if (!uid || !id)
        return false;
    const auto scene = editor_scene_sandbox_snapshot();
    speed = std::clamp(std::round(speed * 100.0f) / 100.0f, rig::kClipSpeedMin,
                       rig::kClipSpeedMax);
    const float length = std::clamp(clip_seconds(scene.get(), uid, id) / speed,
                                    anim::kStripMinLength, anim::kDurationMax);
    // A character with no strip yet: its playing clip becomes strip 0.
    double promote = 0.0;
    if (!chain_count(uid)) {
        const auto poses = editor_scene_rig_snapshot();
        const rig::Pose* pose = poses ? poses->find(uid) : nullptr;
        if (pose && pose->clip.active())
            promote = std::clamp(
                double(clip_seconds(scene.get(), uid, pose->clip.id) / pose->clip.speed),
                double(anim::kStripMinLength), double(anim::kDurationMax));
    }
    // The editor chains at its playhead: hand it the dock's live time first
    // (the event ring keeps the order), so a playing or just-scrubbed clock
    // never chains at a stale time.
    if (const auto timeline = editor_scene_anim_snapshot()) {
        const double now = anim_panel_time();
        if (std::abs(now - double(timeline->playhead)) > 1e-4) {
            CameraPose clock{};
            clock[0] = 1;
            clock[1] = std::clamp(now, 0.0, double(timeline->duration));
            d.send(EditorAction::SceneAnimTimeline, 0, &clock);
        }
    }
    CameraPose p{};
    p[0] = 3;
    p[1] = double(id);
    p[2] = length;
    p[3] = std::clamp(double(d.sandbox.chain_blend), 0.0, double(anim::kChainBlendMax));
    p[4] = speed;
    p[5] = (loop ? anim::kStripLoop : 0u) | (in_place ? anim::kStripInPlace : 0u);
    p[6] = promote;
    return d.send(EditorAction::SceneAnimClip, double(selected_index), &p);
}
}  // namespace clip_ui

// ----- Anim keys in the left panel ---------------------------------------------

double anim_panel_time() noexcept {
    const auto timeline = editor_scene_anim_snapshot();
    if (!timeline)
        return 0.0;
    const auto clock = sr::anim_clock();
    if (!clock.running)
        return double(timeline->playhead);
    const double time = clock.time;
    return std::isfinite(time) ? std::clamp(time, 0.0, double(timeline->duration)) : 0.0;
}

namespace {
template <class Key>
KeyState key_state(const std::vector<Key>& keys, std::uint32_t uid, double time,
                   bool (*counts)(const Key&)) noexcept {
    KeyState state;
    state.time = time;
    double nearest = kKeyNear + 1e-9;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const Key& key = keys[i];
        if (key.uid != uid || (counts && !counts(key)))
            continue;
        if (state.mark == KeyMark::None)
            state.mark = KeyMark::Animated;
        const double gap = std::abs(double(key.time) - time);
        if (gap <= nearest) {
            nearest = gap;
            state.mark = KeyMark::Keyed;
            state.index = int(i);
            state.key_time = double(key.time);
        }
    }
    return state;
}
bool carries_cloth(const anim::PoseKey& key) { return key.cloth; }
}  // namespace

KeyState pose_key_state(std::uint32_t uid, bool cloth_only) noexcept {
    const auto timeline = editor_scene_anim_snapshot();
    const double time = anim_panel_time();
    if (!timeline || !uid) {
        KeyState none;
        none.time = time;
        return none;
    }
    return key_state<anim::PoseKey>(timeline->poses, uid, time,
                                    cloth_only ? &carries_cloth : nullptr);
}

KeyState move_key_state(std::uint32_t uid) noexcept {
    const auto timeline = editor_scene_anim_snapshot();
    const double time = anim_panel_time();
    if (!timeline || !uid) {
        KeyState none;
        none.time = time;
        return none;
    }
    return key_state<anim::MoveKey>(timeline->moves, uid, time, nullptr);
}

bool key_diamond(RailDesignState& d, const char* id, const KeyState& key, EditorAction action,
                 unsigned selected_index, ImVec4& rect, float height, bool cloth) {
    const float s = k::Scale();
    const ImRect cell = k::Place(14, height);
    ImGui::SetCursorScreenPos(cell.Min);
    const ImGuiID gid = ImGui::GetID(id);
    ImGui::ItemAdd(cell, gid);
    bool hovered = false, held = false;
    const bool disabled = (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0;
    const bool pressed =
        !d.measuring && !disabled && ImGui::ButtonBehavior(cell, gid, &hovered, &held);
    rect = ImVec4(cell.Min.x, cell.Min.y, cell.Max.x, cell.Max.y);
    // A 12 px diamond (13 px under the pointer), centred in its 14 px cell.
    auto* dl = ImGui::GetWindowDrawList();
    const ImVec2 c((cell.Min.x + cell.Max.x) * .5f, (cell.Min.y + cell.Max.y) * .5f);
    const float r = (hovered ? 6.5f : 6.0f) * s;
    const ImVec2 pts[4]{ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r),
                        ImVec2(c.x - r, c.y)};
    constexpr ImVec4 kGold = t::Rgb(0xE8B44A);
    const float alpha = disabled ? .45f : 1.0f;
    auto faded = [&](ImVec4 colour) {
        colour.w *= alpha;
        return t::U32(colour);
    };
    if (key.mark == KeyMark::Keyed) {
        dl->AddConvexPolyFilled(pts, 4, faded(kGold));
    } else if (key.mark == KeyMark::Animated) {
        dl->AddConvexPolyFilled(pts, 4, faded(t::text_muted));
    } else {
        const ImVec2 inner[4]{ImVec2(c.x, c.y - r + s), ImVec2(c.x + r - s, c.y),
                              ImVec2(c.x, c.y + r - s), ImVec2(c.x - r + s, c.y)};
        dl->AddPolyline(inner, 4, faded(hovered ? t::text_muted : t::text_dim),
                        ImDrawFlags_Closed, 1.2f * s);
    }
    if (hovered) {
        char tip[96];
        if (key.mark == KeyMark::Keyed)
            std::snprintf(tip, sizeof(tip), "Keyed at %.2f s - click to remove",
                          key.key_time);
        else if (key.mark == KeyMark::Animated)
            std::snprintf(tip, sizeof(tip), "Animated - click to key at %.2f s",
                          key.time);
        else
            std::snprintf(tip, sizeof(tip), "Click to key at %.2f s", key.time);
        k::ShowTooltip(tip);
    }
    if (!pressed)
        return false;
    CameraPose p{};
    if (key.mark == KeyMark::Keyed && key.index >= 0) {
        p[0] = 3;
        p[2] = cloth && action == EditorAction::SceneAnimPoseKey ? 1.0 : 0.0;
        return d.send(action, double(key.index), &p);
    }
    p[0] = 0;
    p[1] = std::clamp(key.time, 0.0, double(anim::kDurationMax));
    p[2] = cloth && action == EditorAction::SceneAnimPoseKey ? 1.0 : 0.0;
    if (action == EditorAction::SceneAnimMoveKey)
        p[3] = double(int(d.anim_default_move_easing == 0 ? anim::Easing::Linear
                                                          : anim::Easing::Smooth) +
                      1);
    return d.send(action, double(selected_index), &p);
}

const rig::Pose* anim_shown_pose(std::uint32_t uid, const rig::Pose* published,
                                 rig::Pose& keyed) noexcept {
    const auto timeline = editor_scene_anim_snapshot();
    if (!timeline || !uid || !timeline->has_poses(uid))
        return published;
    try {
        const double time = anim_panel_time();
        rig::Pose sampled;
        if (!anim::evaluate_pose(*timeline, uid, time, sampled))
            return published;
        keyed = published ? *published : rig::Pose{};
        keyed.controls = sampled.controls;
        keyed.bones = std::move(sampled.bones);
        keyed.details = sampled.details;
        keyed.ik = sampled.ik;
        keyed.root_pos = sampled.root_pos;
        keyed.root_rot = sampled.root_rot;
        rig::ClothSettings cloth;
        if (anim::evaluate_cloth(*timeline, uid, time, cloth))
            keyed.cloth = cloth;
        return &keyed;
    } catch (...) {
        return published;
    }
}

const scene_sandbox::Item* anim_shown_item(const scene_sandbox::Item* item,
                                           scene_sandbox::Item& shown) noexcept {
    const auto timeline = editor_scene_anim_snapshot();
    anim::MoveSample sample;
    if (!item || !timeline || !item->uid ||
        !anim::evaluate_move(*timeline, item->uid, anim_panel_time(), sample))
        return item;
    shown = *item;
    for (int axis = 0; axis < 3; ++axis) {
        shown.position[axis] = sample.position[axis];
        shown.angles[axis] = sample.angles[axis];
    }
    shown.scale = sample.scale;
    if (sample.visible)
        shown.flags |= scene_sandbox::kRowVisible;
    else
        shown.flags &= ~scene_sandbox::kRowVisible;
    if (shown.is_light && sample.light) {
        shown.intensity = sample.intensity;
        for (int axis = 0; axis < 3; ++axis)
            shown.color[axis] = sample.color[axis];
        shown.radius = sample.radius;
        shown.inner_cone = sample.inner_cone;
        shown.outer_cone = sample.outer_cone;
        shown.softness = scene_sandbox::clamp_softness(sample.softness);
    }
    return &shown;
}

void anim_sync_playhead(EditorAction action) noexcept {
    switch (action) {
    case EditorAction::SceneSandboxTransform:
    case EditorAction::SceneSandboxSetColor:
    case EditorAction::SceneSandboxSetIntensity:
    case EditorAction::SceneSandboxSetRadius:
    case EditorAction::SceneSandboxSetSoftness:
    case EditorAction::SceneSandboxSetCone:
    case EditorAction::SceneSandboxSetFlags:
    case EditorAction::SceneSandboxAimFromCamera:
    case EditorAction::SceneSandboxRigControl:
    case EditorAction::SceneSandboxRigBone:
    case EditorAction::SceneSandboxRigReset:
    case EditorAction::SceneSandboxRigFreeze:
    case EditorAction::SceneSandboxRigCloth:
    case EditorAction::SceneSandboxRigDetail:
    case EditorAction::SceneSandboxRigIk:
    case EditorAction::SceneSandboxRigMirror:
    case EditorAction::SceneSandboxRigPoseLib:
    case EditorAction::Capture:  // Stage + Anim: capture at the playhead
        break;
    default:
        return;
    }
    // Capture syncs only on a Stage: Replay captures keep their own timing.
    if (action == EditorAction::Capture && !editor_snapshot().stage)
        return;
    // An empty timeline's clock runs too (it scrubs and plays), so its
    // playhead syncs like any other.
    const auto timeline = editor_scene_anim_snapshot();
    if (!timeline)
        return;
    // The dock just committed a playhead (a key click, a menu capture time)
    // that this publication does not show yet: it is already the authority.
    if (gDockPlayheadPending.load(std::memory_order_acquire)) {
        if (gDockPlayheadSequence.load(std::memory_order_acquire) == timeline->sequence)
            return;
        gDockPlayheadPending.store(false, std::memory_order_release);
    }
    const auto clock = sr::anim_clock();
    if (clock.scrubbing || !std::isfinite(clock.time))
        return;
    const double time = std::clamp(clock.time, 0.0, double(timeline->duration));
    // One commit per clock position and publication: a slider drag streams
    // many edits before the editor's next publication.
    static std::mutex sent_mutex;
    static double sent_time = -1.0;
    static std::uint32_t sent_sequence = 0;
    if (std::abs(time - double(timeline->playhead)) <= 5e-4)
        return;
    {
        std::lock_guard<std::mutex> lock(sent_mutex);
        if (time == sent_time && timeline->sequence == sent_sequence)
            return;
    }
    CameraPose p{};
    p[0] = 1;
    p[1] = time;
    if (editor_enqueue(EditorAction::SceneAnimTimeline, 0, &p)) {
        std::lock_guard<std::mutex> lock(sent_mutex);
        sent_time = time;
        sent_sequence = timeline->sequence;
    }
}

// ----- Browse FX -----------------------------------------------------------------

namespace {
namespace px = sandbox_catalog::particles;
constexpr float kFxBrowserW = 560, kFxBrowserH = 500;
constexpr float kFxRowH = 38;

ImVec4 fx_category_tint(std::uint8_t category) noexcept {
    switch (category) {
    case 0:  // Abilities
        return kFxViolet;
    case 1:  // Weapons
        return kFxAmber;
    case 2:  // Environment
        return ImVec4(0.26f, 0.77f, 0.66f, 1.0f);
    case 3:  // Items
        return ImVec4(0.91f, 0.78f, 0.47f, 1.0f);
    default:  // NPC
        return ImVec4(0.85f, 0.36f, 0.43f, 1.0f);
    }
}

ImVec4 fx_rect4(const ImRect& r) {
    return ImVec4(r.Min.x, r.Min.y, r.Max.x, r.Max.y);
}

// A five-point star (filled for a favorite, an outline otherwise).
void paint_star(ImDrawList* dl, ImVec2 c, float r, ImU32 col, bool filled, float thickness) {
    ImVec2 points[10];
    for (int i = 0; i < 10; ++i) {
        const float a = -IM_PI * .5f + float(i) * IM_PI / 5.0f;
        const float radius = (i % 2) ? r * .45f : r;
        points[i] = ImVec2(c.x + std::cos(a) * radius, c.y + std::sin(a) * radius);
    }
    if (filled) {
        for (int i = 0; i < 10; i += 2)
            dl->AddTriangleFilled(points[(i + 9) % 10], points[i], points[(i + 1) % 10], col);
        ImVec2 inner[5];
        for (int i = 0; i < 5; ++i)
            inner[i] = points[i * 2 + 1];
        dl->AddConvexPolyFilled(inner, 5, col);
    } else {
        dl->AddPolyline(points, 10, col, ImDrawFlags_Closed, thickness);
    }
}
}  // namespace

void OverlayPanel::open_fx_browser() noexcept {
    if (!rail_design_)
        return;
    auto& browser = rail_design_->sandbox.fx_browser;
    if (!browser.open) {
        browser.open = true;
        browser.opened_frame = -1;
    }
    browser.cache.force_check();
}

bool OverlayPanel::fx_browser_open() const noexcept {
    return rail_design_ && rail_design_->sandbox.fx_browser.open;
}

ImVec4 OverlayPanel::fx_browser_rect(unsigned index) const noexcept {
    if (!rail_design_)
        return ImVec4();
    const auto& browser = rail_design_->sandbox.fx_browser;
    switch (index) {
    case 0:
        return browser.rect;
    case 1:
        return browser.close_rect;
    case 2:
        return browser.search_rect;
    case 3:
        return browser.list_rect;
    case 4:
        return browser.first_row_rect;
    default:
        if (index - 5 < px::kFilterCount)
            return browser.filter_rect[index - 5];
        // After the pills: the first row's favorite star.
        return index == 5 + px::kFilterCount ? browser.first_star_rect : ImVec4();
    }
}

// dolly_rail_drawers.cpp: the kit's segmented box with items as wide as their names (fx.js .fx-tabs).
bool stage_hug_segmented(const char* id, int* current, const char* const* labels, int count,
                         float w, float pad, bool disabled);

void OverlayPanel::draw_stage_fx_browser_column(const EditorSnapshot& state, bool measuring) {
    if (!rail_design_)
        return;
    auto& d = *rail_design_;
    auto& b = d.sandbox.fx_browser;
    auto& io = ImGui::GetIO();
    const float sc = k::Scale();
    // If the FX drawer is open, close the redundant floating ##fx-browser popup so
    // the two never stack on top of each other.
    if (!measuring && b.open)
        b.open = false;

    k::SectionTitle("Stage FX",
                    "Browse stock Deadlock particle effects. Hover a row to preview live in 3D; "
                    "click to place at the playhead (Shift+click to stack).");
    // Styled like the Live FX filter beside it (fx.js) and the Library's search row
    // (library.js): the body 20 under the title, the parts 10 apart.
    k::VGap(20);

    if (b.dir.empty())
        b.dir = px::default_dir();
    if (!measuring)
        b.cache.update(b.dir, ImGui::GetTime());
    const px::ParticleCatalog& catalog = b.cache.catalog();
    b.filter = std::clamp(b.filter, 0, int(px::kFilterCount) - 1);
    if (!measuring && !b.pending_favorites.empty()) {
        const double now_t = ImGui::GetTime();
        b.pending_favorites.erase(
            std::remove_if(b.pending_favorites.begin(), b.pending_favorites.end(),
                           [&](const auto& pending) {
                               if (now_t > pending.until)
                                   return true;
                               return pending.id < catalog.rows.size() &&
                                      catalog.rows[pending.id].id == pending.id &&
                                      catalog.rows[pending.id].favorite == pending.favorite;
                           }),
            b.pending_favorites.end());
        if (!b.pending_favorites.empty() && now_t >= b.pending_poll_at) {
            b.cache.force_check();
            b.pending_poll_at = now_t + 0.1;
        }
    }
    if (b.rows_generation != b.cache.generation() || b.rows_filter != b.filter ||
        b.rows_query != b.query) {
        b.scroll_reset |= b.rows_filter != b.filter || b.rows_query != b.query;
        b.rows = px::filter(catalog, b.query, std::size_t(b.filter));
        b.rows_generation = b.cache.generation();
        b.rows_filter = b.filter;
        b.rows_query = b.query;
    }

    const auto scene = editor_scene_sandbox_snapshot();
    const unsigned selected = sandbox_selection();
    const unsigned scene_count =
        scene ? std::min<unsigned>(scene->count, unsigned(scene_sandbox::kMaxItems)) : 0u;
    const scene_sandbox::Item* chosen =
        (scene && selected < scene_count && scene->items[selected].uid) ? &scene->items[selected]
                                                                        : nullptr;
    const double at_time = std::clamp(anim_panel_time(), 0.0, double(stage_fx::kStartMax));
    const bool editable = state.ready && !state.busy && state.paused && !state.playing &&
                          !state.attach_preview && !state.blender_exporting &&
                          !collab_tl_.mirroring &&
                          !editor_recording_locks_cameras(editor_recording_status().state);

    // Search (34 px, as the Library's search row), then the 0.9.1 category segmented control
    // (All | Favorites | Abilities | Weapons | Environment | Items | NPC) under it, same id and
    // behaviour. Kit look as the Live FX filter's tabs beside it (fx.js .fx-tabs: items hug their
    // names, 8 px a side); the seven names do not fit the 265 px column, so the long ones are
    // shortened with an ellipsis (0.9.1 shrank the cells to fit).
    {
        k::BeginRow(34, 0);
        auto* dl = ImGui::GetWindowDrawList();
        k::InputField("##fx-drawer-search", b.query, int(sizeof(b.query)), k::Avail());
        const ImVec2 lo = ImGui::GetItemRectMin();
        if (!b.query[0] && !ImGui::IsItemActive())
            k::PaintText(dl, k::Role::BodyMedium, "Search effects",
                         ImVec2(lo.x + 13 * sc, lo.y + (ImGui::GetItemRectSize().y - 18 * sc) * .5f),
                         18, t::U32(t::text_dim));
        k::EndRow();
    }
    k::VGap(10);
    bool tab_changed = false;
    {
        int prev_filter = b.filter;
        const char* tabs[px::kFilterCount];
        for (std::size_t i = 0; i < px::kFilterCount; ++i)
            tabs[i] = px::kFilters[i];
        if (stage_hug_segmented("##fx-drawer-cats", &b.filter, tabs, int(px::kFilterCount), 0.0f,
                                8.0f, false))
            tab_changed = (b.filter != prev_filter);
    }
    k::VGap(10);

    // Split summary line (left count, right playhead target / preview hint).
    {
        char left_s[48], right_s[96];
        std::snprintf(left_s, sizeof(left_s), "%zu effects", b.rows.size());
        const bool paused_fallback =
            !state.stage && state.paused && !stage_fx_runtime::paused_preview_available();
        if (paused_fallback)
            std::snprintf(right_s, sizeof(right_s), "Unpause replay to preview 3D");
        else if (chosen && chosen->name[0])
            std::snprintf(right_s, sizeof(right_s), "Adds at %.2f s on %s", at_time, chosen->name);
        else
            std::snprintf(right_s, sizeof(right_s), "Adds at %.2f s ahead of camera", at_time);
        const float rw = std::ceil(k::TextWidth(right_s, k::Role::Small));
        k::BeginRow(18, 6);
        k::Text(left_s, t::text_dim, k::Role::Small, 16, std::max(60.0f, k::Avail() - rw - 6.0f));
        k::Spring(rw);
        k::Text(right_s, t::text_dim, k::Role::Small, 16, rw);
        k::EndRow();
    }
    k::VGap(10);

    // Kara dk-well (#0E0E0E + 1 px #29292D, radius 4); 214 px puts its foot and the note under it
    // level with the Live FX filter's (title 18, 20, 34, 10, 34, 10, 242 there; 34, 10, 34, 10, 18,
    // 10 here).
    constexpr float kWellH = 214.0f;
    const ImRect well = k::Place(0, kWellH);
    auto* wdl = ImGui::GetWindowDrawList();
    wdl->AddRectFilled(well.Min, well.Max, t::U32(t::bg_field), 4.0f * sc);
    wdl->AddRect(well.Min, well.Max, t::U32(t::border_default), 4.0f * sc, 0, std::max(1.0f, sc));
    if (!measuring) {
        const ImVec2 list_at(well.Min.x + sc, well.Min.y + sc);
        const ImVec2 list_sz(std::max(1.0f, well.GetWidth() - 2.0f * sc),
                             std::max(1.0f, well.GetHeight() - 2.0f * sc));
        ImGui::SetCursorScreenPos(list_at);
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 4.0f * sc);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, t::border_default);
        ImGui::BeginChild("##fx-drawer-list", list_sz, ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground);
        if (b.scroll_reset) {
            ImGui::SetScrollY(0.0f);
            b.scroll_reset = false;
        }
        auto* ldl = ImGui::GetWindowDrawList();
        const float row_h = std::round(34.0f * sc);
        const float row_w = list_sz.x - (ImGui::GetScrollMaxY() > 0 ? 6.0f * sc : 0.0f);
        if (!b.cache.loaded() || b.rows.empty()) {
            const char* text = !b.cache.loaded() ? "Reading stock Deadlock effects..."
                                                 : "No effects match.";
            const float pad = 10.0f * sc;
            const ImVec2 b0(list_at.x + pad, list_at.y + pad);
            const ImVec2 b1(list_at.x + list_sz.x - pad, b0.y + 32.0f * sc);
            ldl->AddRectFilled(b0, b1, t::U32(t::bg_field_soft), 4.0f * sc);
            ldl->AddRect(ImVec2(b0.x + 0.5f * sc, b0.y + 0.5f * sc),
                         ImVec2(b1.x - 0.5f * sc, b1.y - 0.5f * sc), t::U32(t::border_default),
                         3.5f * sc, 0, sc);
            k::StaticInfoIcon(ldl, ImVec2(b0.x + 10.0f * sc, b0.y + 9.5f * sc),
                              t::U32(t::text_muted));
            k::PaintText(ldl, k::Role::Body, text,
                         ImVec2(b0.x + 31.0f * sc, b0.y + 8.0f * sc), 16.0f,
                         t::U32(t::text_muted));
        }
        const px::ParticleRow* hovered_row = nullptr;
        ImGuiListClipper clipper;
        clipper.Begin(int(b.rows.size()), row_h);
        while (clipper.Step()) {
            for (int at = clipper.DisplayStart; at < clipper.DisplayEnd; ++at) {
                const std::uint32_t id = b.rows[std::size_t(at)];
                if (id >= catalog.rows.size())
                    continue;
                const px::ParticleRow& row = catalog.rows[id];
                ImGui::PushID(int(id) + 100000);
                const ImVec2 lo = ImGui::GetCursorScreenPos();
                const bool clicked = ImGui::InvisibleButton("##fx-drow", ImVec2(row_w, row_h));
                const bool hot = ImGui::IsItemHovered();
                const ImVec2 hi(lo.x + row_w, lo.y + row_h);
                const ImVec2 star_centre(lo.x + 16.0f * sc, lo.y + row_h * 0.5f);
                const ImRect star_rect(ImVec2(lo.x + 2.0f * sc, lo.y),
                                       ImVec2(lo.x + 30.0f * sc, hi.y));
                const bool star_hot =
                    hot && ImGui::IsMouseHoveringRect(star_rect.Min, star_rect.Max);
                if (hot && !star_hot)
                    hovered_row = &row;
                bool favorite = row.favorite;
                for (const auto& pending : b.pending_favorites)
                    if (pending.id == id)
                        favorite = pending.favorite;
                if (hot)
                    ldl->AddRectFilled(lo, hi, t::U32(t::list_hover));
                if (at + 1 < int(b.rows.size()))
                    ldl->AddLine(ImVec2(lo.x, hi.y - sc), ImVec2(hi.x, hi.y - sc),
                                 t::U32(t::border_default), sc);
                const ImVec4 star_col =
                    favorite ? kFxAmber : (star_hot ? t::text_primary : t::text_dim);
                paint_star(ldl, star_centre, (star_hot ? 6.0f : 5.0f) * sc, t::U32(star_col),
                           favorite, sc);
                const char* cat = px::kCategories[row.category];
                const float cat_w = k::TextWidth(cat, k::Role::Small) * sc;
                const float cat_x = hi.x - 10.0f * sc - cat_w;
                k::PaintText(ldl, k::Role::Small, cat,
                             ImVec2(cat_x, lo.y + (row_h - 14.0f * sc) * 0.5f), 14,
                             t::U32(t::text_dim));
                const float name_x = lo.x + 32.0f * sc;
                ldl->PushClipRect(ImVec2(name_x, lo.y),
                                  ImVec2(std::max(name_x, cat_x - 8.0f * sc), hi.y), true);
                k::PaintText(ldl, k::Role::Body, row.name.c_str(),
                             ImVec2(name_x, lo.y + (row_h - 18.0f * sc) * 0.5f), 18,
                             t::U32(hot ? t::text_primary : t::text_muted));
                ldl->PopClipRect();
                if (star_hot)
                    k::ShowTooltip(favorite ? "Remove from Favorites" : "Add to Favorites");
                else if (hot)
                    k::ShowTooltip(row.path.c_str());
                if (clicked && star_hot) {
                    if (d.send(EditorAction::SceneAnimFxFavorite, double(id))) {
                        const double until = ImGui::GetTime() + 5.0;
                        bool found = false;
                        for (auto& pending : b.pending_favorites)
                            if (pending.id == id) {
                                pending.favorite = !favorite;
                                pending.until = until;
                                found = true;
                            }
                        if (!found)
                            b.pending_favorites.push_back({id, !favorite, until});
                        b.pending_poll_at = ImGui::GetTime() + 0.1;
                        b.cache.force_check();
                    }
                } else if (clicked && editable) {
                    CameraPose p{};
                    p[0] = chosen ? double(chosen->uid) : 0.0;
                    p[1] = chosen && chosen->rig() && stage_fx::is_muzzle_fx(row.path)
                               ? double(stage_fx::Anchor::Muzzle)
                               : 0.0;
                    p[2] = at_time;
                    p[3] = stage_fx::kDurationDefault;
                    if (!chosen) {
                        constexpr double kAhead = 180.0, kRad = 3.14159265358979323846 / 180.0;
                        const double pitch = state.pose[3] * kRad, yaw = state.pose[4] * kRad;
                        const double forward[3]{std::cos(pitch) * std::cos(yaw),
                                                std::cos(pitch) * std::sin(yaw), -std::sin(pitch)};
                        for (int axis = 0; axis < 3; ++axis) {
                            const double v = state.pose[std::size_t(axis)] + forward[axis] * kAhead;
                            p[std::size_t(4 + axis)] =
                                std::isfinite(v)
                                    ? std::clamp(v, -double(stage_fx::kPositionLimit),
                                                 double(stage_fx::kPositionLimit))
                                    : 0.0;
                        }
                    }
                    d.send(EditorAction::SceneAnimFxAdd, double(row.id), &p);
                }
                ImGui::PopID();
            }
        }
        clipper.End();
        // True 3D Source 2 particle hover preview in-world (never a fake 2D cartoon).
        if (hovered_row && !tab_changed) {
            float origin[3]{};
            float angles[3]{};
            if (chosen) {
                origin[0] = chosen->position[0];
                origin[1] = chosen->position[1];
                origin[2] = chosen->position[2] + (chosen->rig() ? 48.0f : 0.0f);
                angles[0] = chosen->angles[0];
                angles[1] = chosen->angles[1];
                angles[2] = chosen->angles[2];
            } else {
                constexpr double kAhead = 180.0, kRad = 3.14159265358979323846 / 180.0;
                const double pitch = state.pose[3] * kRad, yaw = state.pose[4] * kRad;
                const double forward[3]{std::cos(pitch) * std::cos(yaw),
                                        std::cos(pitch) * std::sin(yaw), -std::sin(pitch)};
                for (int axis = 0; axis < 3; ++axis) {
                    const double v = state.pose[std::size_t(axis)] + forward[axis] * kAhead;
                    origin[axis] = std::isfinite(v)
                                       ? float(std::clamp(v, -double(stage_fx::kPositionLimit),
                                                          double(stage_fx::kPositionLimit)))
                                       : 0.0f;
                }
            }
            stage_fx_runtime::set_preview(hovered_row->path.c_str(), origin, angles);
            b.preview_active = true;
        } else if (b.preview_active) {
            stage_fx_runtime::clear_preview();
            b.preview_active = false;
        }
        ImGui::EndChild();
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(2);
    }
    k::VGap(10);
    // 265 px column (fx.js): the playhead and target are in the summary above.
    k::Text("Hover to preview in 3D \xC2\xB7 Click to place.", t::text_dim, k::Role::Small, 16);
}

void OverlayPanel::draw_fx_browser(const EditorSnapshot& state) {
    anim_.rects[25] = ImVec4();
    if (!rail_design_)
        return;
    auto& d = *rail_design_;
    auto& b = d.sandbox.fx_browser;
    b.rect = b.close_rect = b.search_rect = b.list_rect = b.first_row_rect = b.first_star_rect =
        ImVec4();
    for (auto& r : b.filter_rect)
        r = ImVec4();
    if (!b.open) {
        if (b.preview_active && rail_selected_ != kRailTabFx) {
            stage_fx_runtime::clear_preview();
            b.preview_active = false;
        }
        return;
    }
    // Keep the standalone popup from colliding behind the FX drawer.
    if (rail_selected_ == kRailTabFx)
        rail_selected_ = -1;
    // Replay metadata and workspace for live replay frame sync + Clip In/Out.
    EditorLiteReplayInfo replay_info{};
    const bool have_replay_info = !stage_ui_ && editor_lite_replay_info(replay_info) &&
                                  (replay_info.flags & kLiteFlagStartTick);
    const auto replay_ws = stage_ui_ ? nullptr : editor_demo_workspace_snapshot();
    const bool replay_fast = replay_ws && replay_ws->available() && replay_ws->seamless();
    const bool replay_scrub_settling =
        !stage_ui_ && anim_.replay_sync &&
        (anim_.replay_sync_playing || ImGui::GetTime() < anim_.replay_scrub_settle_until);
    if (state.paused && anim_.drag != DragScrub && !replay_scrub_settling)
        anim_.last_replay_scrub_tick = -1;
    // Stage Collab: while the Anim clock mirrors the followed peer's timeline
    // the dock only watches (no Play, scrub, key, clip or cue edits of its own).
    const bool editable = state.ready && !state.busy && (state.paused || replay_scrub_settling) &&
                          !state.playing && !state.attach_preview && !state.blender_exporting &&
                          !collab_tl_.mirroring &&
                          !editor_recording_locks_cameras(editor_recording_status().state);
    if (!editable || rail_picker_mode_) {
        if (b.preview_active) {
            stage_fx_runtime::clear_preview();
            b.preview_active = false;
        }
        b.open = false;
        anim_.fx_add_override = false;
        anim_.fx_add_time = -1.0;
        return;
    }
    auto& io = ImGui::GetIO();
    const float sc = k::Scale();
    const int frame = ImGui::GetFrameCount();
    const bool first = b.opened_frame < 0;
    if (first)
        b.opened_frame = frame;

    // Data: the index beside the model catalog, filtered only on a change.
    if (first || b.dir.empty())
        b.dir = px::default_dir();
    b.cache.update(b.dir, ImGui::GetTime());
    const px::ParticleCatalog& catalog = b.cache.catalog();
    b.filter = std::clamp(b.filter, 0, int(px::kFilterCount) - 1);
    // A clicked star shows at once; each pending entry clears once the reloaded
    // catalog reflects that star (or its 5 s window expires), so rapid clicks
    // on two stars do not flicker the second when the first index rewrite lands.
    if (!b.pending_favorites.empty()) {
        const double now_t = ImGui::GetTime();
        b.pending_favorites.erase(
            std::remove_if(b.pending_favorites.begin(), b.pending_favorites.end(),
                           [&](const auto& pending) {
                               if (now_t > pending.until)
                                   return true;
                               return pending.id < catalog.rows.size() &&
                                      catalog.rows[pending.id].id == pending.id &&
                                      catalog.rows[pending.id].favorite == pending.favorite;
                           }),
            b.pending_favorites.end());
        if (!b.pending_favorites.empty() && now_t >= b.pending_poll_at) {
            b.cache.force_check();
            b.pending_poll_at = now_t + 0.1;
        }
    }
    if (b.rows_generation != b.cache.generation() || b.rows_filter != b.filter ||
        b.rows_query != b.query) {
        // A reload alone (a favorite toggled) keeps the scroll position.
        b.scroll_reset |= b.rows_filter != b.filter || b.rows_query != b.query;
        b.rows = px::filter(catalog, b.query, std::size_t(b.filter));
        b.rows_generation = b.cache.generation();
        b.rows_filter = b.filter;
        b.rows_query = b.query;
    }

    // Where a pick lands: the playhead, on the lane right-clicked (if opened
    // via Add FX here) or the selected object / 180 u ahead of the live camera.
    const auto scene = editor_scene_sandbox_snapshot();
    const auto fx_snap = editor_stage_fx_snapshot();
    const std::uint32_t fx_cur =
        fx_snap ? std::min<std::uint32_t>(fx_snap->count, std::uint32_t(stage_fx::kMaxCues)) : 0u;
    const unsigned selected = sandbox_selection();
    const unsigned scene_count =
        scene ? std::min<unsigned>(scene->count, unsigned(scene_sandbox::kMaxItems)) : 0u;
    const scene_sandbox::Item* chosen = nullptr;
    if (anim_.fx_add_override) {
        if (anim_.fx_add_uid && scene)
            chosen = scene->find(anim_.fx_add_uid);
    } else if (scene && selected < scene_count && scene->items[selected].uid) {
        chosen = &scene->items[selected];
    }
    const double raw_time =
        anim_.fx_add_override && anim_.fx_add_time >= 0.0 ? anim_.fx_add_time : anim_panel_time();
    const double at_time = std::clamp(raw_time, 0.0, double(stage_fx::kStartMax));
    auto add = [&](const px::ParticleRow& row) {
        CameraPose p{};
        p[0] = chosen ? double(chosen->uid) : 0.0;
        // A shooting / muzzle-flash effect on a character rides its muzzle.
        p[1] = chosen && chosen->rig() && stage_fx::is_muzzle_fx(row.path)
                   ? double(stage_fx::Anchor::Muzzle)
                   : 0.0;
        p[2] = at_time;
        p[3] = stage_fx::kDurationDefault;
        if (!chosen) {
            constexpr double kAhead = 180.0, kRad = 3.14159265358979323846 / 180.0;
            const double pitch = state.pose[3] * kRad, yaw = state.pose[4] * kRad;
            const double forward[3]{std::cos(pitch) * std::cos(yaw),
                                    std::cos(pitch) * std::sin(yaw), -std::sin(pitch)};
            for (int axis = 0; axis < 3; ++axis) {
                const double v = state.pose[std::size_t(axis)] + forward[axis] * kAhead;
                p[std::size_t(4 + axis)] =
                    std::isfinite(v) ? std::clamp(v, -double(stage_fx::kPositionLimit),
                                                  double(stage_fx::kPositionLimit))
                                     : 0.0;
            }
        }
        const bool ok = d.send(EditorAction::SceneAnimFxAdd, double(row.id), &p);
        if (ok && anim_.fx_add_override && anim_.fx_add_track > 0 && fx_cur < stage_fx::kMaxCues) {
            CameraPose tp{};
            tp[0] = stage_fx::kEditRetarget;
            tp[1] = p[0];
            tp[2] = p[1];
            tp[3] = 1.0;
            tp[4] = 0.0;
            tp[5] = double(std::clamp(anim_.fx_add_track, 0, int(stage_fx::kTrackMax)));
            d.send(EditorAction::SceneAnimFxEdit, double(fx_cur), &tp);
        }
        return ok;
    };

    // Geometry: centred above the bottom dock on first draw, then the user's.
    const float display_w = io.DisplaySize.x, display_h = io.DisplaySize.y;
    if (!b.placed || b.placed_scale != sc) {
        b.w = std::round(std::min(kFxBrowserW * sc, display_w - 32 * sc));
        b.h = std::round(std::min(kFxBrowserH * sc, display_h - 32 * sc));
        b.x = std::round((display_w - b.w) * .5f);
        b.y = std::round(std::max(60 * sc, (display_h - b.h) * .3f));
        b.placed = true;
        b.placed_scale = sc;
    }
    b.w = std::round(std::min(b.w, std::max(240 * sc, display_w - 32 * sc)));
    b.h = std::round(std::min(b.h, std::max(200 * sc, display_h - 32 * sc)));
    b.x = std::round(std::clamp(b.x, 0.f, std::max(0.f, display_w - b.w)));
    b.y = std::round(std::clamp(b.y, 0.f, std::max(0.f, display_h - b.h)));
    const ImRect win(ImVec2(b.x, b.y), ImVec2(b.x + b.w, b.y + b.h));
    b.rect = fx_rect4(win);
    anim_.rects[25] = b.rect;
    if (first)
        ImGui::SetNextWindowFocus();
    ImGui::SetNextWindowPos(win.Min);
    ImGui::SetNextWindowSize(win.GetSize());
    ImGui::Begin("##fx-browser", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar);
    ImGui::SetWindowFontScale(sc / rail_font_dpi_);
    auto* dl = ImGui::GetWindowDrawList();
    k::DropShadow(dl, win, 12, ImVec4(0, 0, 0, .55f), 28, 10);
    dl->AddRectFilled(win.Min, win.Max, t::U32(t::border_default), 12 * sc);
    dl->AddRectFilled(ImVec2(win.Min.x + 1, win.Min.y + 1), ImVec2(win.Max.x - 1, win.Max.y - 1),
                      t::U32(t::bg_surface), 11 * sc);
    bool close_now = false;

    // Title: drag to move, X closes.
    {
        const ImRect close(ImVec2(std::round(win.Max.x - 44 * sc), std::round(win.Min.y + 9 * sc)),
                           ImVec2(std::round(win.Max.x - 16 * sc), std::round(win.Min.y + 37 * sc)));
        b.close_rect = fx_rect4(close);
        ImGui::SetCursorScreenPos(win.Min);
        ImGui::InvisibleButton("##fx-browser-title",
                               ImVec2(close.Min.x - win.Min.x - 4 * sc, 46 * sc));
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0, 0.0f)) {
            b.x = std::round(b.x + io.MouseDelta.x);
            b.y = std::round(b.y + io.MouseDelta.y);
        }
        ImGui::SetCursorScreenPos(close.Min);
        close_now = ImGui::InvisibleButton("##fx-browser-close", close.GetSize());
        const bool close_hover = ImGui::IsItemHovered();
        if (close_hover)
            dl->AddRectFilled(close.Min, close.Max, t::U32(t::button_hover), 6 * sc);
        const ImVec2 c((close.Min.x + close.Max.x) * .5f, (close.Min.y + close.Max.y) * .5f);
        const float arm = 5.0f * sc;
        const ImU32 ink = t::U32(close_hover ? t::text_primary : t::text_muted);
        dl->AddLine(ImVec2(c.x - arm, c.y - arm), ImVec2(c.x + arm, c.y + arm), ink, 1.5f * sc);
        dl->AddLine(ImVec2(c.x - arm, c.y + arm), ImVec2(c.x + arm, c.y - arm), ink, 1.5f * sc);
        if (close_hover)
            k::ShowTooltip("Close (Esc)");
        // A violet spark, then "Browse FX".
        dl->AddCircleFilled(ImVec2(win.Min.x + 26 * sc, win.Min.y + 24 * sc), 4 * sc,
                            t::U32(kFxViolet), 14);
        dl->AddCircleFilled(ImVec2(win.Min.x + 26 * sc, win.Min.y + 24 * sc), 1.8f * sc,
                            t::U32(kFxAmber), 10);
        k::PaintText(dl, k::Role::Title, "Browse FX", ImVec2(win.Min.x + 38 * sc, win.Min.y + 14 * sc),
                     20, t::U32(t::text_primary));
    }

    // Search, the category pills and where a pick lands.
    bool tab_changed = false;
    const float inner_w = b.w / sc - 40;
    k::BeginRegion(ImVec2(win.Min.x + 20 * sc, win.Min.y + 52 * sc), inner_w);
    {
        if (first)
            ImGui::SetKeyboardFocusHere();
        k::InputField("##fx-browser-search", b.query, int(sizeof(b.query)), inner_w);
        const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
        b.search_rect = ImVec4(lo.x, lo.y, hi.x, hi.y);
        if (!b.query[0] && !ImGui::IsItemActive())
            k::PaintText(dl, k::Role::Body, "Filter effects...",
                         ImVec2(lo.x + 13 * sc, lo.y + 6 * sc), 18, t::U32(t::text_dim));
        k::VGap(10);
        k::BeginRow(30, 6);
        for (std::size_t i = 0; i < px::kFilterCount; ++i) {
            char label[48];
            std::snprintf(label, sizeof(label), "%s##fx-cat-%zu", px::kFilters[i], i);
            if (k::Tab(label, b.filter == int(i))) {
                if (b.filter != int(i))
                    tab_changed = true;
                b.filter = int(i);
            }
            const ImVec2 tlo = ImGui::GetItemRectMin(), thi = ImGui::GetItemRectMax();
            b.filter_rect[i] = ImVec4(tlo.x, tlo.y, thi.x, thi.y);
        }
        k::EndRow();
        char where[200];
        const char* target = chosen ? (chosen->name[0] ? chosen->name : "the selection") : nullptr;
        const bool paused_fallback =
            !state.stage && state.paused && !stage_fx_runtime::paused_preview_available();
        if (paused_fallback)
            std::snprintf(where, sizeof(where),
                          "%zu effects \xC2\xB7 adds at %.2f s \xC2\xB7 unpause replay to preview FX",
                          b.rows.size(), at_time);
        else if (target)
            std::snprintf(where, sizeof(where),
                          "%zu effects \xC2\xB7 adds at %.2f s on %s (Shift+click to stack)",
                          b.rows.size(), at_time, target);
        else
            std::snprintf(where, sizeof(where),
                          "%zu effects \xC2\xB7 adds at %.2f s in front of the camera (Shift+click to stack)",
                          b.rows.size(), at_time);
        k::VGap(10);
        k::Text(where, t::text_muted, k::Role::Small, 16);
    }
    k::EndRegion();

    // The list.
    const ImRect list(ImVec2(win.Min.x + 12 * sc, win.Min.y + 156 * sc),
                      ImVec2(win.Max.x - 12 * sc, win.Max.y - 12 * sc));
    b.list_rect = fx_rect4(list);
    dl->AddRectFilled(list.Min, list.Max, t::U32(t::bg_field_soft), 8 * sc);
    ImGui::SetCursorScreenPos(list.Min);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##fx-browser-list", list.GetSize(), false, ImGuiWindowFlags_None);
    {
        if (b.scroll_reset) {
            ImGui::SetScrollY(0.0f);
            b.scroll_reset = false;
        }
        auto* ldl = ImGui::GetWindowDrawList();
        const float row_h = std::round(kFxRowH * sc);
        const float row_w = list.GetWidth() - (ImGui::GetScrollMaxY() > 0 ? 12 * sc : 0);
        if (!b.cache.loaded() || b.rows.empty()) {
            const char* text =
                !b.cache.loaded()
                    ? "Reading the stock effects (list fills once Deadlock folder is known)..."
                    : "No effects match.";
            const float pad = 12.0f * sc;
            const ImVec2 b0(list.Min.x + pad, list.Min.y + pad);
            const ImVec2 b1(list.Max.x - pad, b0.y + 32.0f * sc);
            ldl->AddRectFilled(b0, b1, t::U32(t::bg_field_soft), 4.0f * sc);
            ldl->AddRect(ImVec2(b0.x + 0.5f * sc, b0.y + 0.5f * sc),
                         ImVec2(b1.x - 0.5f * sc, b1.y - 0.5f * sc), t::U32(t::border_default),
                         3.5f * sc, 0, sc);
            k::StaticInfoIcon(ldl, ImVec2(b0.x + 10.0f * sc, b0.y + 9.5f * sc),
                              t::U32(t::text_muted));
            k::PaintText(ldl, k::Role::Body, text,
                         ImVec2(b0.x + 31.0f * sc, b0.y + 8.0f * sc), 16.0f,
                         t::U32(t::text_muted));
        }
        const px::ParticleRow* hovered_row = nullptr;
        ImGuiListClipper clipper;
        clipper.Begin(int(b.rows.size()), row_h);
        while (clipper.Step()) {
            for (int at = clipper.DisplayStart; at < clipper.DisplayEnd; ++at) {
                const std::uint32_t id = b.rows[std::size_t(at)];
                if (id >= catalog.rows.size())
                    continue;
                const px::ParticleRow& row = catalog.rows[id];
                ImGui::PushID(int(id));
                const ImVec2 lo = ImGui::GetCursorScreenPos();
                const bool clicked = ImGui::InvisibleButton("##fx-row", ImVec2(row_w, row_h));
                const bool hot = ImGui::IsItemHovered();
                const ImVec2 hi(lo.x + row_w, lo.y + row_h);
                // The star's own hit box (the row's first 32 px): a click
                // there toggles the favorite and never adds the effect.
                const ImVec2 star_centre(lo.x + 18 * sc, lo.y + row_h * .5f);
                const ImRect star_rect(ImVec2(lo.x + 4 * sc, lo.y + 1 * sc),
                                       ImVec2(lo.x + 32 * sc, hi.y - 1 * sc));
                const bool star_hot =
                    hot && ImGui::IsMouseHoveringRect(star_rect.Min, star_rect.Max);
                if (hot && !star_hot)
                    hovered_row = &row;
                if (at == 0) {
                    b.first_row_rect = ImVec4(lo.x, lo.y, hi.x, hi.y);
                    b.first_star_rect =
                        ImVec4(star_rect.Min.x, star_rect.Min.y, star_rect.Max.x, star_rect.Max.y);
                }
                bool favorite = row.favorite;
                for (const auto& pending : b.pending_favorites)
                    if (pending.id == id)
                        favorite = pending.favorite;
                if (hot)
                    ldl->AddRectFilled(ImVec2(lo.x + 4 * sc, lo.y + 1 * sc),
                                       ImVec2(hi.x - 4 * sc, hi.y - 1 * sc),
                                       t::U32(t::button_default), 5 * sc);
                const ImVec4 star_color =
                    favorite ? kFxAmber : (star_hot ? t::text_primary : t::text_dim);
                paint_star(ldl, star_centre, (star_hot ? 6.5f : 5.5f) * sc, t::U32(star_color),
                           favorite, sc);
                // The category tag, flush right.
                const char* category = px::kCategories[row.category];
                const float tag_w = (k::TextWidth(category, k::Role::Small) + 14) * sc;
                const ImVec2 tag_lo(std::round(hi.x - 12 * sc - tag_w),
                                    std::round(lo.y + (row_h - 18 * sc) * .5f));
                const ImVec2 tag_hi(std::round(hi.x - 12 * sc),
                                    std::round(tag_lo.y + 18 * sc));
                ldl->AddRectFilled(tag_lo, tag_hi, t::U32(t::Mix(t::bg_field, kFxViolet, .14f)),
                                   4 * sc);
                k::PaintText(ldl, k::Role::Small, category,
                             ImVec2(tag_lo.x + 7 * sc, tag_lo.y + 2 * sc), 14,
                             t::U32(t::text_muted));
                // The name verbatim (no ## parsing), clipped before the tag.
                const float font_px = ImGui::GetFontSize();
                const float name_x = lo.x + 36 * sc;
                ldl->PushClipRect(ImVec2(name_x, lo.y),
                                  ImVec2(std::max(name_x, tag_lo.x - 8 * sc), hi.y), true);
                ldl->AddText(ImVec2(name_x, lo.y + (row_h - font_px) * .5f),
                             t::U32(hot ? t::text_primary : t::Mix(t::text_muted, t::text_primary, .7f)),
                             row.name.c_str(), row.name.c_str() + row.name.size());
                ldl->PopClipRect();
                if (star_hot)
                    k::ShowTooltip(favorite ? "Remove from Favorites" : "Add to Favorites");
                else if (hot)
                    k::ShowTooltip(row.path.c_str());
                if (clicked && star_hot) {
                    if (d.send(EditorAction::SceneAnimFxFavorite, double(id))) {
                        const double until = ImGui::GetTime() + 5.0;
                        bool found = false;
                        for (auto& pending : b.pending_favorites)
                            if (pending.id == id) {
                                pending.favorite = !favorite;
                                pending.until = until;
                                found = true;
                            }
                        if (!found)
                            b.pending_favorites.push_back({id, !favorite, until});
                        b.pending_poll_at = ImGui::GetTime() + 0.1;
                        b.cache.force_check();
                    }
                } else if (clicked && add(row) && !io.KeyShift) {
                    close_now = true;
                }
                ImGui::PopID();
            }
        }
        clipper.End();
        // Isolated 3D hover preview: spawn/update a single reserved preview
        // handle while hovering a row, and destroy it immediately on hover
        // exit, tab switch, or browser close.
        if (hovered_row && !close_now && !tab_changed) {
            float origin[3]{};
            float angles[3]{};
            if (chosen) {
                origin[0] = chosen->position[0];
                origin[1] = chosen->position[1];
                origin[2] = chosen->position[2] + (chosen->rig() ? 48.0f : 0.0f);
                angles[0] = chosen->angles[0];
                angles[1] = chosen->angles[1];
                angles[2] = chosen->angles[2];
            } else {
                constexpr double kAhead = 180.0, kRad = 3.14159265358979323846 / 180.0;
                const double pitch = state.pose[3] * kRad, yaw = state.pose[4] * kRad;
                const double forward[3]{std::cos(pitch) * std::cos(yaw),
                                        std::cos(pitch) * std::sin(yaw), -std::sin(pitch)};
                for (int axis = 0; axis < 3; ++axis) {
                    const double v = state.pose[std::size_t(axis)] + forward[axis] * kAhead;
                    origin[axis] = std::isfinite(v)
                                       ? float(std::clamp(v, -double(stage_fx::kPositionLimit),
                                                          double(stage_fx::kPositionLimit)))
                                       : 0.0f;
                }
            }
            stage_fx_runtime::set_preview(hovered_row->path.c_str(), origin, angles);
            b.preview_active = true;
        } else if (b.preview_active) {
            stage_fx_runtime::clear_preview();
            b.preview_active = false;
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    ImGui::End();
    if (focused && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        close_now = true;
    if (close_now) {
        if (b.preview_active) {
            stage_fx_runtime::clear_preview();
            b.preview_active = false;
        }
        b.open = false;
        anim_.fx_add_override = false;
        anim_.fx_add_time = -1.0;
    }
}

}  // namespace dolly
