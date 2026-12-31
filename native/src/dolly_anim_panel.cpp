#include "dolly_cinema.hpp"
#include "dolly_clip_ui.hpp"
#include "dolly_cut_thumbs.hpp"
#include "dolly_lite.hpp"
#include "dolly_optical_dof_wire.hpp"
#include "dolly_overlay_panel.hpp"
#include "dolly_post_fx_runtime.hpp"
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
                               EditorAction::LevelView, EditorAction::ReShade,
                               EditorAction::StartVideo, EditorAction::ClearCameraPath})
        if (plain_c(editor_binding_snapshot(extra)))
            return true;
    return editor_scene_key_matches(kKeyC, 0);
}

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
constexpr float kGutter = 140;
constexpr float kTrackX = 160;
constexpr float kTrackEnd = 1100;
constexpr float kMarkerStripY = 52, kMarkerStripH = 12;
constexpr float kRulerYRest = 54, kRulerH = 20;
constexpr float kClipLane = 28, kKeyLane = 24, kCameraLane = 24, kFxLane = 24, kLaneGap = 2;
constexpr float kCutsLaneExpanded = 42;
constexpr float kCutThumbW = 56, kCutThumbH = 32, kCutCardThumbMin = 110;
constexpr float kEdgeGrab = 6;
constexpr float kDiamond = 5.0f;
constexpr float kTopY = 10, kTopH = 34;
constexpr float kAddMenuX = 20, kAddMenuW = 70;
constexpr float kRecKeyX = 100, kRecKeyW = 66;
constexpr float kTrSegX = 176, kTrSegW = 184;
constexpr float kTimeX = 370, kTimeW = 148;
constexpr float kClipToolsX = 666, kClipToolsW = 156;
constexpr float kBlendX = 834, kBlendFieldDX = 42, kBlendFieldW = 52;
constexpr float kOverSegX = 938, kOverSegW = 124;
constexpr float kInfoX = 1072;
static_assert(kInfoX + 28 == kTrackEnd && 1120 - kTrackEnd == 20,
              "The (i) button's right margin matches the toolbar's 20 px left margin");
static_assert(kAddMenuX + kAddMenuW + 10 == kRecKeyX && kRecKeyX + kRecKeyW + 10 == kTrSegX &&
                  kTrSegX + kTrSegW + 10 == kTimeX,
              "Left toolbar controls keep clean 10 px gaps");
static_assert(kClipToolsX + kClipToolsW + 12 == kBlendX &&
                  kBlendX + kBlendFieldDX + kBlendFieldW + 10 == kOverSegX &&
                  kOverSegX + kOverSegW + 10 == kInfoX,
              "Right toolbar controls keep clean air");
constexpr float kWaveDrawerH = 36, kVoiceDrawerH = 34, kSfxDrawerH = 32, kFaceBarH = 18;
constexpr float kBeatPinH = 3, kDownbeatPinH = 6, kMarkerHit = 5.5f;
constexpr float kMarkerPinHalfW = 4.5f, kMarkerPinBodyH = 6.5f;
constexpr ImU32 kFaceGold = IM_COL32(0xD7, 0xC2, 0x7F, 0xFF);
constexpr float kBarH = 20, kBarGap = 20, kBarMargin = 14;
constexpr float kSidePad = 14.0f;
constexpr float kThumbMin = 28, kThumbGrip = 9;
constexpr double kMinSpan = 0.25;
// The vertical lane scrollbar: a 14 px gutter right of the tracks while the
// lanes overflow, holding a 10 px bar.
constexpr float kVBarGutter = 14, kVBarGap = 4, kVThumbMin = 20;
constexpr float kSideX0 = 1084.0f, kSideW = 16.0f, kSideReserve = 22.0f;

void draw_anim_tr_glyph(ImDrawList* dl, ImVec2 c, float s, int kind, ImU32 col) {
    rail_icons::DrawTransportGlyph(dl, c, s, kind, col, true);
}

void draw_anim_overlay_glyph(ImDrawList* dl, ImVec2 c, float s, int kind, ImU32 col) {
    const float lw = std::max(1.05f, 1.15f * s);
    auto pt = [&](float x, float y) { return ImVec2(c.x + (x - 8.f) * s, c.y + (y - 8.f) * s); };
    if (kind == 0) {
        rail_icons::DrawGlyphOps(dl, c, s, col,
                                 "C -4 4.5 2 C 4 -4.5 2 L -2 4.5 3.75 4.5 "
                                 "A 3.75 2.25 2.25 2.25 1.5708 -1.5708 L 3.75 0 -3.75 0 "
                                 "A -3.75 -2.25 2.25 2.25 1.5708 4.7124 L -3.75 -4.5 2 -4.5",
                                 1.15f);
    } else if (kind == 1) {
        dl->PathClear();
        dl->PathLineTo(pt(4.f, 13.f));
        dl->PathLineTo(pt(4.f, 7.f));
        dl->PathArcTo(pt(8.f, 7.f), 4.f * s, IM_PI, IM_PI * 2.f, 14);
        for (const ImVec2 p : {pt(12.f, 13.f), pt(10.f, 11.75f), pt(8.f, 13.f), pt(6.f, 11.75f)})
            dl->PathLineTo(p);
        dl->PathStroke(col, ImDrawFlags_Closed, lw);
    } else if (kind == 2) {
        dl->PathClear();
        dl->PathLineTo(pt(10.8f, 6.9f));
        dl->PathArcTo(pt(12.3f, 5.4f), 1.55f * s, IM_PI * 0.40f, -IM_PI * 0.65f, 8);
        dl->PathArcTo(pt(10.6f, 3.7f), 1.55f * s, -IM_PI * 0.25f, -IM_PI * 1.15f, 8);
        dl->PathLineTo(pt(9.1f, 5.2f));
        dl->PathLineTo(pt(5.2f, 9.1f));
        dl->PathArcTo(pt(3.7f, 10.6f), 1.55f * s, -IM_PI * 0.60f, -IM_PI * 1.65f, 8);
        dl->PathArcTo(pt(5.4f, 12.3f), 1.55f * s, IM_PI * 0.75f, -IM_PI * 0.15f, 8);
        dl->PathLineTo(pt(6.9f, 10.8f));
        dl->PathStroke(col, ImDrawFlags_Closed, lw);
    } else {
        rail_icons::DrawGlyphOps(
            dl, c, s, col,
            "P -5.5 -2.5 -5.5 -5.5 -2.5 -5.5 ; P 2.5 -5.5 5.5 -5.5 5.5 -2.5 ; "
            "P 5.5 2.5 5.5 5.5 2.5 5.5 ; P -2.5 5.5 -5.5 5.5 -5.5 2.5 ; R -1.5 -1.5 1.5 1.5 0",
            1.15f);
    }
}

void draw_anim_padlock(ImDrawList* dl, ImVec2 c, float s, bool locked, ImU32 col) {
    rail_icons::DrawGlyphOps(dl, c, s, col,
                             locked ? "r -4.5 -0.5 4.5 5.5 1.5 P -2.5 -0.5 -2.5 -2.5 ; A 0 -2.5 2.5 2.5 3.14159 6.28318 L 2.5 -2.5 2.5 -0.5"
                                    : "R -4.5 -0.5 4.5 5.5 1.5 P -2.5 -0.5 -2.5 -2.5 ; A 0 -2.5 2.5 2.5 3.14159 6.28318 L 2.5 -2.5 2.5 -1.7",
                             1.15f);
    if (locked)
        rail_icons::DrawGlyphOps(dl, c, s, rail_theme::U32(28, 28, 32, 255), "L 0 1.75 0 3.4", 1.15f);
}

void draw_anim_row_icon(ImDrawList* dl, ImVec2 c, float s, int kind, ImU32 col) {
    static constexpr const char* kRowOps[8]{
        "p -5.5 -3.1 -2.6 -3.1 -1.4 -5 1.4 -5 2.6 -3.1 5.5 -3.1 5.5 5 -5.5 5 ; C 0 0.8 2.35",
        "R -6 -4 1.5 4 1.5 p 1.5 -1.3 5.5 -3.2 5.5 3.2 1.5 1.3 ;",
        "C 0 -2.8 2.2 A 0 5 4 3.5 -3.14159 0",
        "C 0 0 2.5 L 0 -5.8 0 -4.1 L 0 4.1 0 5.8 L -5.8 0 -4.1 0 L 4.1 0 5.8 0 "
        "L -4.1 -4.1 -2.9 -2.9 L 2.9 2.9 4.1 4.1 L 4.1 -4.1 2.9 -2.9 L -2.9 2.9 -4.1 4.1",
        "p 0 -5.8 5.2 -3 5.2 3 0 5.8 -5.2 3 -5.2 -3 ; L -5.2 -3 0 0 L 5.2 -3 0 0 L 0 0 0 5.8",
        "P -2 4 -2 -4 4.5 -5.2 4.5 2.8 ; C -3.75 4 1.75 C 2.75 2.8 1.75",
        "p -1 -5.5 0.3 -2.3 3.5 -1 0.3 0.3 -1 3.5 -2.3 0.3 -5.5 -1 -2.3 -2.3 ; L 4 2.5 4 5.5 L 2.5 4 5.5 4",
        "C 0 0 5.2 C 0 0 2.1",
    };
    rail_icons::DrawGlyphOps(dl, c, s, col, kRowOps[kind >= 0 && kind < 8 ? kind : 6], 1.1f);
}

void draw_anim_cam_chip_icon(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    rail_icons::DrawMiniCam(dl, c, s, col, 12.f, std::max(1.05f, 1.15f * s));
}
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
    DragMarker,
    DragStripSlip,
    DragStripStretch,
    DragLoopIn,
    DragLoopOut,
    DragLoopMove,
    DragDenseMove,
    DragDofKey,
};
enum LaneKind : int {
    LaneCamera = 0,
    LaneClip,
    LanePose,
    LaneMove,
    LaneFx,
    LaneCuts,
    LaneLayersHeader,
    LaneLayer,
    LaneOpticalDof
};

struct Lane {
    LaneKind kind = LaneCamera;
    std::uint32_t uid = 0;
    float y = 0, h = 0;
    std::string label;
    bool first = false;
    int fx_track = 0;
    std::uint32_t layer_id = 0;
};

constexpr float kLayerHeaderH = 24.0f;
constexpr float kLayerSubLaneH = 28.0f;
constexpr const char* kLayerMaskShort[6] = {"Full", "Upp", "Low", "Arm", "Hd", "Fac"};
const ImVec4 kLayerAccent = t::accent_default;

struct AnimLayersUiState {
    ImGuiContext* ctx = nullptr;
    std::set<std::uint32_t> collapsed_groups;
    bool weight_dragging = false;
    std::uint32_t weight_uid = 0;
    std::uint32_t weight_layer_id = 0;
    float weight_val = 1.0f;
    float weight_orig = 1.0f;
    float weight_x0 = 60.0f;
    float weight_x1 = 118.0f;
    std::uint32_t sel_uid = 0;
    std::uint32_t sel_layer_id = 0;
    std::uint32_t sel_key_id = 0;
    bool key_dragging = false;
    bool key_drag_moved = false;
    std::uint32_t drag_uid = 0;
    std::uint32_t drag_layer_id = 0;
    std::uint32_t drag_key_id = 0;
    double drag_orig_time = 0.0;
    double drag_time = 0.0;
    float drag_press_x = 0.0f;
    std::uint32_t hold_uid = 0;
    std::uint32_t hold_layer_id = 0;
    std::uint32_t hold_key_id = 0;
    double hold_time = 0.0;
    double hold_until = 0.0;
    std::uint32_t hold_seq = 0;
    std::uint32_t menu_uid = 0;
    std::uint32_t menu_layer_id = 0;
    std::uint32_t menu_key_id = 0;
    double menu_time = 0.0;
};

AnimLayersUiState& anim_layers_ui() {
    static AnimLayersUiState st;
    ImGuiContext* cur = ImGui::GetCurrentContext();
    if (st.ctx != cur) {
        st = AnimLayersUiState{};
        st.ctx = cur;
    }
    return st;
}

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

constexpr float kLockX0 = 92, kLockX1 = 134;
constexpr float kGuidesX0 = 0, kGuidesX1 = 0;
constexpr float kRowLockX0 = 139, kRowLockX1 = 156;
constexpr const char* kGuidesOffTip =
    "Viewport guides hidden in Camera preview. Click to show camera path and scene gizmos.";
constexpr const char* kGuidesOnTip =
    "Showing viewport guides in Camera preview. Click to hide for a clean preview.";
constexpr const char* kFreeGuidesOffTip =
    "Viewport guides hidden. Click to show the camera path, gizmos and scene helpers again.";
constexpr const char* kFreeGuidesOnTip =
    "Showing viewport guides: camera path, gizmos and scene helpers. Click to hide them for "
    "a clean view.";
constexpr ImU32 kCameraGold = IM_COL32(0xE8, 0xB4, 0x4A, 0xFF);
constexpr ImU32 kCameraGoldBright = IM_COL32(0xFF, 0xD7, 0x7A, 0xFF);
constexpr const char* kCameraLockOffTip =
    "Camera preview off (free staging). Click or press C to preview the camera path while "
    "scrubbing or playing Anim.";
constexpr const char* kCameraLockOnTip =
    "Camera preview on: scrubbing and Space play follow the camera path. Press C, orbit or "
    "enter Flight to stage freely again.";

constexpr float kCamPillX0 = 20, kCamPillX1 = 134;
const ImVec4 kCutColors[camera_cuts::kMaxCameras]{
    t::Rgb(0x8A8A94), t::Rgb(0x58B5A6), t::Rgb(0xD9A55B), t::Rgb(0xA387D9),
    t::Rgb(0xCF7F95), t::Rgb(0x86B86A), t::Rgb(0x8FA0B3), t::Rgb(0xC7B08A)};
ImVec4 cut_color(std::uint32_t cam_id) {
    return kCutColors[cam_id % camera_cuts::kMaxCameras];
}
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
constexpr float kFxMinWidth = 6;
constexpr float kCutBlendHandleMin = 28;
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

}

void OverlayPanel::sync_stage(const EditorSnapshot& state) noexcept {
    stage_ui_ = state.stage;
    if (state.stage && state.enabled && state.ready && !state.busy && !stage_map_events_paused_ &&
        (state.scene_appearance_flags & 8) != 0 && ImGui::GetCurrentContext()) {
        const double now = ImGui::GetTime();
        if (now >= stage_map_events_retry_ && now >= stage_map_events_pending_until_ &&
            editor_enqueue(EditorAction::SetStageMapEvents, 0))
            stage_map_events_retry_ = now + 1.5;
    }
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
            anim_.replay_sync_busy_until = 0.0;
        }
        cancel_anim_interaction();
        stop_anim_audio_sync();
    }
}

bool OverlayPanel::draw_dock_modes() {
    // Kara Replay Bar v5: when not fullscreen Curves, the attached top #tab strip
    // owns the 3 mode tabs (Replay | Curves | Anim) and populates dock_mode_rects_.
    if (!(curve_view_ && curve_fullscreen_))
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
        rail_design_->send_pose(EditorAction::SceneAnimAudio, 0.0, {double(kAnimAudioPlayback), 0.0, anim_.audio_sync_time});
    }
    anim_.audio_sync_playing = false;
}

void OverlayPanel::stop_anim_transport() noexcept {
    anim_.replay_sync_playing = anim_.replay_sync_saw_running = false;
    anim_.replay_sync_busy_until = 0.0;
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
    const auto layers_snap = editor_anim_layers_snapshot();
    auto& layers_ui = anim_layers_ui();
    auto char_layers = [&](std::uint32_t uid) -> std::vector<const anim_layers::Layer*> {
        std::vector<const anim_layers::Layer*> out;
        if (!layers_snap || !uid)
            return out;
        for (const auto& ly : layers_snap->layers)
            if (ly.uid == uid)
                out.push_back(&ly);
        std::sort(out.begin(), out.end(),
                  [](const anim_layers::Layer* a, const anim_layers::Layer* b) {
                      return a->order != b->order ? a->order < b->order : a->layer_id < b->layer_id;
                  });
        return out;
    };
    auto char_has_solo = [&](std::uint32_t uid) -> bool {
        if (!layers_snap || !uid)
            return false;
        for (const auto& ly : layers_snap->layers)
            if (ly.uid == uid && ly.solo)
                return true;
        return false;
    };
    auto send_layer_op = [&](std::uint32_t uid, std::uint32_t op, std::uint32_t layer_id,
                             double p2 = 0.0, double p3 = 0.0, double p4 = 0.0, double p5 = 0.0,
                             double p6 = 0.0) {
        CameraPose p{double(op), double(layer_id), p2, p3, p4, p5, p6};
        return d.send(EditorAction::SceneAnimLayer, double(uid), &p);
    };
    const auto scene = editor_scene_sandbox_snapshot();
    const auto clock = sr::anim_clock();
    bool has_layer_keys = false;
    if (layers_snap) {
        for (const auto& ly : layers_snap->layers) {
            if (!ly.pose_keys.empty() || !ly.weight_keys.empty()) {
                has_layer_keys = true;
                break;
            }
        }
    }
    const auto dense_snap = editor_dense_anim_snapshot();
    const bool has_dense_streams = dense_snap && !dense_snap->streams.empty();
    const bool has_tracks = (timeline && timeline->active()) || has_layer_keys || has_dense_streams;
    const bool transport = timeline != nullptr;
    const auto fx_base = editor_stage_fx_snapshot();
    const auto fx_ext = editor_stage_fx_ext_snapshot();
    std::shared_ptr<const stage_fx::Config> fx;
    if (fx_base) {
        if (!fx_ext || fx_ext->count == 0u) {
            fx = fx_base;
        } else {
            static std::shared_ptr<const stage_fx::Config> s_last_base;
            static std::shared_ptr<const stage_fx::ExtConfig> s_last_ext;
            static std::shared_ptr<const stage_fx::Config> s_merged;
            if (fx_base != s_last_base || fx_ext != s_last_ext || !s_merged) {
                auto combined = std::make_shared<stage_fx::Config>(*fx_base);
                stage_fx::merge_ext(*combined, *fx_ext);
                s_last_base = fx_base;
                s_last_ext = fx_ext;
                s_merged = std::move(combined);
            }
            fx = s_merged;
        }
    }
    const std::uint32_t fx_count =
        fx ? std::min<std::uint32_t>(fx->count, std::uint32_t(stage_fx::kMaxCuesTotal)) : 0u;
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
        anim_.wave_open = true;
    anim_.bus_clips_seen = total_bus_clips;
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
    const float kLanesYBase = kRulerY + kRulerH + 4.0f;
    const float kLanesY = kLanesYBase + drawer_h;
    auto add_audio_marks = [&](std::vector<double>& marks, double limit) {
        if (!audio_snap)
            return;
        for (unsigned i = 0; i < beat_count; ++i)
            if (double(audio->beats[i]) >= 0.0 && double(audio->beats[i]) <= limit)
                marks.push_back(double(audio->beats[i]));
        for (unsigned i = 0; i < marker_count; ++i) {
            if (anim_.drag == DragMarker && int(i) == anim_.marker_drag_index)
                continue;
            if (double(audio->markers[i].time_s) >= 0.0 && double(audio->markers[i].time_s) <= limit)
                marks.push_back(double(audio->markers[i].time_s));
        }
    };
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
    const bool locked_anim = editor_recording_locks_cameras(editor_recording_status().state);
    const bool editable = state.ready && !state.busy && (state.paused || replay_scrub_settling) &&
                          !state.playing && !state.attach_preview && !state.blender_exporting &&
                          !collab_tl_.mirroring && !locked_anim;
    const auto collab_role = editor_collab_snapshot();
    const bool blend_editable = editable && !(collab_role && collab_role->view_only());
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
            if (d.send_pose(EditorAction::SceneAnimAudio, 0.0, {double(kAnimAudioPlayback), want ? 1.0 : 0.0, t, loop_a, loop_b})) {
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
    ::optical_dof::Settings odof_cfg{};
    post_fx_runtime::panel_optical_dof(odof_cfg);
    ::optical_dof::KeyframeTrack odof_keys{};
    post_fx_runtime::panel_optical_dof_keyframes(odof_keys);
    if (anim_.hold_kind) {
        const bool camera_hold = anim_.hold_kind == 4;
        const bool dof_hold = anim_.hold_kind == 15;
        const bool published =
            camera_hold ? !graph || graph->project_revision() != anim_.hold_sequence
            : dof_hold  ? post_fx_runtime::settings_generation() != anim_.hold_sequence
                        : !timeline || timeline->sequence != anim_.hold_sequence;
        const std::size_t limit = camera_hold ? camera_count
                                  : dof_hold  ? std::size_t(odof_keys.count)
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
        anim_.hold_sequence =
            kind == 4    ? (graph ? graph->project_revision() : 0u)
            : kind == 15 ? post_fx_runtime::settings_generation()
                         : (timeline ? timeline->sequence : 0u);
    };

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
    auto jump_stop_from = [&](bool forward, double from_time) {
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
        auto finish_jump = [&](double target) {
            if (clock.playing)
                sr::set_anim_playing(false);
            send_playhead(std::clamp(target, 0.0, double(duration)));
        };
        if (forward) {
            for (double t : stops) {
                if (t > from_time + kEps) {
                    finish_jump(t);
                    return;
                }
            }
        } else {
            for (auto it = stops.rbegin(); it != stops.rend(); ++it) {
                if (*it < from_time - kEps) {
                    finish_jump(*it);
                    return;
                }
            }
        }
    };
    auto stage_clipboard = [&](const std::vector<AnimDock::AnimSelItem>& items,
                               std::initializer_list<int> kinds) {
        if (items.empty())
            return false;
        CameraPose begin{};
        if (!d.send(EditorAction::SceneAnimClipboard, double(kAnimClipBegin), &begin))
            return false;
        for (int kind : kinds) {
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
    auto send_muzzle_flash = [&](std::uint32_t uid, double time) {
        d.send_pose(EditorAction::SceneAnimFxEdit, 0.0, {stage_fx::kEditMuzzle, double(uid), std::round(std::clamp(time, 0.0, double(stage_fx::kStartMax)) * 10000.0) / 10000.0, double(stage_fx::Anchor::Muzzle), double(stage_fx::kMuzzleBurst)});
    };
    auto camera_request = [&](EditorAction action, int index, double arg = 0.0,
                              double arg2 = 0.0) {
        if (!camera_list_ok || index < 0 || std::size_t(index) >= camera_count)
            return false;
        return d.send_pose(action, double(index), {double(camera_list.revision), arg, arg2, graph->graph_keys()[std::size_t(index)].time, kEditorFullShotCameraTarget});
    };

    // Selection helpers shared by single-click, Shift/Ctrl-click, marquee box
    // and Delete. Multi-selection holds Anim items (1 clip, 2 pose, 3 move, 5 FX);
    // camera keys (4) and DOF keys (15) stay single-select so edits stay atomic.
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
        if (kind == 14)
            return dense_snap && index > 0 && dense_snap->find(std::uint32_t(index)) != nullptr;
        if (kind == 15)
            return std::uint32_t(index) < odof_keys.count;
        return false;
    };
    auto sync_primary_from_multi = [&] {
        if (anim_.multi_sel.empty()) {
            if (anim_.sel_kind != 4 && anim_.sel_kind != 8 && anim_.sel_kind != 15) {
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
            anim_.multi_sel.clear();
            if (anim_.sel_index < 0 || std::size_t(anim_.sel_index) >= cut_count) {
                anim_.sel_kind = 0;
                anim_.sel_index = -1;
            }
            return;
        }
        if (anim_.sel_kind == 15) {
            anim_.multi_sel.clear();
            if (anim_.sel_index < 0 || std::uint32_t(anim_.sel_index) >= odof_keys.count) {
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
        if (kind == 4 || kind == 8 || kind == 15)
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
        layers_ui.sel_uid = 0;
        layers_ui.sel_layer_id = 0;
        layers_ui.sel_key_id = 0;
    };
    auto set_single_sel = [&](int kind, int index, std::uint32_t fx_id = 0) {
        anim_.sel_kind = kind;
        anim_.sel_index = index;
        anim_.sel_fx_id = fx_id;
        anim_.multi_sel.clear();
        layers_ui.sel_uid = 0;
        layers_ui.sel_layer_id = 0;
        layers_ui.sel_key_id = 0;
        if (kind == 1 || kind == 2 || kind == 3 || kind == 5 || kind == 14)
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
    if (layers_ui.sel_key_id != 0) {
        bool found_lk = false;
        if (layers_snap && layers_ui.sel_uid && layers_ui.sel_layer_id) {
            if (const auto* ly = layers_snap->find_layer(layers_ui.sel_uid, layers_ui.sel_layer_id)) {
                for (const auto& pk : ly->pose_keys)
                    if (pk.key_id == layers_ui.sel_key_id) {
                        found_lk = true;
                        break;
                    }
            }
        }
        if (!found_lk) {
            layers_ui.sel_uid = 0;
            layers_ui.sel_layer_id = 0;
            layers_ui.sel_key_id = 0;
        }
    }
    if (layers_ui.hold_key_id != 0 &&
        (!layers_snap || layers_snap->sequence != layers_ui.hold_seq ||
         ImGui::GetTime() > layers_ui.hold_until)) {
        layers_ui.hold_key_id = 0;
    }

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
    if (show_anim_add) {
        k::At(kAddMenuX, kTopY);
        const ImRect ar = k::Place(kAddMenuW, kTopH);
        d.bar_part_rects[kPartAnimAdd] = ImVec4(ar.Min.x, ar.Min.y, ar.Max.x, ar.Max.y);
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
        const ImVec4 afill = !editable ? ImVec4(t::bg_field.x, t::bg_field.y, t::bg_field.z, .5f)
                             : (aopen || aheld) ? t::Rgb(0x29292D)
                             : ahov             ? t::bg_field_soft
                                                : t::bg_field;
        const ImVec4 aedge = aopen ? t::Rgb(0x5D5D5D) : t::border_default;
        dl->AddRectFilled(ar.Min, ar.Max, t::U32(afill), 4.0f * s);
        dl->AddRect(ImVec2(ar.Min.x + .5f * s, ar.Min.y + .5f * s),
                    ImVec2(ar.Max.x - .5f * s, ar.Max.y - .5f * s), t::U32(aedge), 3.5f * s, 0, s);
        const ImU32 aink = t::U32(!editable ? t::text_dim : t::text_primary);
        k::PaintText(dl, k::Role::BodyMedium, "Add",
                     ImVec2(ar.Min.x + 12.0f * s, ar.Min.y + 8.0f * s), 18, aink);
        const float cx = ar.Max.x - 15.0f * s;
        const float cy = (ar.Min.y + ar.Max.y) * 0.5f;
        const ImVec2 ch[3]{ImVec2(cx, cy - 2.0f * s), ImVec2(cx + 3.5f * s, cy + 2.0f * s),
                           ImVec2(cx + 7.0f * s, cy - 2.0f * s)};
        dl->AddPolyline(ch, 3, t::U32(t::text_muted), ImDrawFlags_None, 1.3f * s);
        if (ahov && !aopen)
            k::ShowTooltip("Add a camera cut, pose key, move key, clip, stage effect, or audio.");
        bool open_audio_from_add = false;
        const bool add_open_above = ar.Max.y + 260.0f * s > io.DisplaySize.y - 8.0f * s;
        ImGui::SetNextWindowPos(
            ImVec2(ar.Min.x, add_open_above ? ar.Min.y - 4.0f * s : ar.Max.y + 4.0f * s),
            ImGuiCond_Appearing, ImVec2(0.0f, add_open_above ? 1.0f : 0.0f));
        if (rail_kit::BeginPopupMenu("##anim-add-menu")) {
            if (ImGui::MenuItem("Cut to next camera", nullptr, false, editable)) {
                const double t0 = std::clamp(now, 0.0, double(anim::kDurationMax));
                d.send_pose(EditorAction::SceneAnimCut, 0.0, {camera_cuts::kCutAdd, t0, std::min(double(anim::kDurationMax) - t0, 1.5), double(cameras.active == 0u ? 1u : 0u)});
            }
            if (ImGui::MenuItem("Pose key", "I", false, editable && chosen_character)) {
                d.send_pose(EditorAction::SceneAnimPoseKey, double(selected), {0, std::clamp(now, 0.0, double(anim::kDurationMax))});
            }
            if (ImGui::MenuItem("Move key", nullptr, false, editable && chosen)) {
                CameraPose p{};
                p[0] = 0;
                p[1] = std::clamp(now, 0.0, double(anim::kDurationMax));
                p[3] = double(int(d.anim_default_move_easing == 0 ? anim::Easing::Linear
                                                                  : anim::Easing::Smooth) +
                              1);
                d.send(EditorAction::SceneAnimMoveKey, double(selected), &p);
            }
            if (ImGui::MenuItem("Animation clip", nullptr, false, editable && chosen_character)) {
                const auto poses = editor_scene_rig_snapshot();
                const rig::Pose* pose = poses ? poses->find(chosen->uid) : nullptr;
                if (pose && pose->clip.active()) {
                    const float speed = pose->clip.speed;
                    const float length =
                        std::max(anim::kStripMinLength,
                                 clip_seconds(scene.get(), chosen->uid, pose->clip.id) / speed);
                    d.send_pose(EditorAction::SceneAnimClip, double(selected), {0, double(pose->clip.id), std::clamp(now, 0.0, double(anim::kDurationMax)), std::min(double(anim::kDurationMax), double(length)), speed, (pose->clip.loop ? anim::kStripLoop : 0u) | (pose->clip.in_place ? anim::kStripInPlace : 0u)});
                } else {
                    auto& popup = d.sandbox.clip_popup;
                    clip_popup_close(d);
                    popup.open = true;
                    popup.from_dock = true;
                    popup.uid = chosen->uid;
                    popup.frame = ImGui::GetFrameCount();
                }
            }
            if (ImGui::MenuItem("Stage effect", nullptr, false, editable)) {
                anim_.fx_add_override = false;
                anim_.fx_add_time = -1.0;
                open_fx_browser();
            }
            if (ImGui::MenuItem("Voice / SFX audio...", nullptr, false, editable)) {
                d.sandbox.page = 1;
                d.sandbox.source = 3;
                open_rail_tab(kRailTabLibrary, true);
            }
            if (ImGui::MenuItem("Audio & markers...", "Shift+M", false, editable && transport)) {
                open_audio_from_add = true;
                ImGui::CloseCurrentPopup();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Audio marker", "M", false, editable && transport)) {
                d.send_pose(EditorAction::SceneAnimAudio, 0.0, {double(kAnimAudioAddMarker), std::round(std::clamp(now, 0.0, kAnimAudioTimeLimit) * 10000.0) / 10000.0});
            }
            if (stage_ui_ && scene_count > 1) {
                if (ImGui::MenuItem("Focus selected object", nullptr, anim_focus_selected_))
                    anim_focus_selected_ = !anim_focus_selected_;
            }
            const bool is_lin = d.anim_default_move_easing == 0;
            if (ImGui::MenuItem(is_lin ? "New Move keys: Linear" : "New Move keys: Smooth",
                                nullptr, false, true)) {
                d.anim_default_move_easing = is_lin ? 1 : 0;
            }
            if (!stage_ui_) {
                if (ImGui::MenuItem("Sync with game replay", nullptr, anim_.replay_sync)) {
                    anim_.replay_sync = !anim_.replay_sync;
                    anim_.last_replay_scrub_tick = -1;
                }
            }
            rail_kit::EndPopupMenu();
        }
        if (open_audio_from_add)
            ImGui::OpenPopup("##anim-audio-menu");
    }

    if (show_anim_rec) {
        const ImVec2 seg0 = screen(kRecKeyX, kTopY);
        const ImVec2 seg1 = screen(kRecKeyX + kRecKeyW, kTopY + kTopH);
        d.bar_part_rects[kPartAnimRec] = ImVec4(seg0.x, seg0.y, seg1.x, seg1.y);
        dl->AddRectFilled(seg0, seg1, t::U32(t::bg_field), 6.f * s);
        dl->AddRect(seg0, seg1, t::U32(t::border_chip), 6.f * s, 0, s);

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
            dl->AddRectFilled(r0, r1, rail_theme::U32(255, 72, 77, 41), 4.f * s);
        else if (rhov && timeline)
            dl->AddRectFilled(r0, r1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
        const ImVec2 rc((r0.x + r1.x) * 0.5f, (r0.y + r1.y) * 0.5f);
        const ImU32 rcol = autokey_on ? rail_theme::U32(255, 72, 77, 255)
                                      : t::U32(rhov ? t::text_primary : t::text_muted);
        dl->AddCircle(rc, 6.0f * s, rcol, 18, 1.25f * s);
        dl->AddCircleFilled(rc, (autokey_on ? 3.8f : 2.9f) * s, rcol, 14);
        if (rhov)
            k::ShowTooltip(autokey_on
                               ? "Auto-Key on: every edit in Scene and Rig adds a key at the playhead."
                               : "Auto-Key: every edit adds a key at the playhead.");
        if (rclk && timeline) {
            if (d.send_pose(EditorAction::SceneAnimTimeline, 0, {3, autokey_on ? 0 : 1})) {
                anim_.autokey_pending = autokey_on ? 0 : 1;
                anim_.autokey_until = ImGui::GetTime() + 1.0;
            }
        }

        const anim_layers::Layer* active_chosen_layer =
            (layers_snap && chosen) ? layers_snap->active_layer(chosen->uid) : nullptr;
        bool key_here = false;
        if (active_chosen_layer) {
            for (const auto& pk : active_chosen_layer->pose_keys)
                if (std::abs(pk.time - now) < 0.05) {
                    key_here = true;
                    break;
                }
        }
        if (!key_here && timeline && chosen) {
            if (!active_chosen_layer) {
                for (const auto& pk : timeline->poses)
                    if (pk.uid == chosen->uid && std::abs(double(pk.time) - now) < 0.05) {
                        key_here = true;
                        break;
                    }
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
            dl->AddRectFilled(k0, k1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
        const ImVec2 kc((k0.x + k1.x) * 0.5f, (k0.y + k1.y) * 0.5f);
        const float kr = (key_here ? 5.6f : 5.0f) * s;
        const ImVec2 kpts[4]{ImVec2(kc.x, kc.y - kr), ImVec2(kc.x + kr, kc.y),
                             ImVec2(kc.x, kc.y + kr), ImVec2(kc.x - kr, kc.y)};
        const ImU32 kcol = !can_key  ? t::U32(t::text_dim)
                           : key_here ? t::U32(t::key_gold)
                           : khov     ? t::U32(t::text_primary)
                                      : t::U32(t::text_muted);
        dl->AddConvexPolyFilled(kpts, 4, kcol);
        if (khov) {
            if (chosen_character && active_chosen_layer) {
                char ktip[112];
                std::snprintf(ktip, sizeof(ktip),
                              "Add a Pose key on %s \xC2\xB7 I (Shift+click for Move key)",
                              active_chosen_layer->name.empty()
                                  ? "Layer"
                                  : active_chosen_layer->name.c_str());
                k::ShowTooltip(ktip);
            } else {
                k::ShowTooltip(chosen_character
                                   ? "Add a Pose key here \xC2\xB7 I (Shift+click for Move key)"
                                   : chosen ? "Add a Move key here \xC2\xB7 I"
                                            : "Select a character or prop in Scene first.");
            }
        }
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

    {
        if (anim_.replay_sync_playing) {
            if (!state.paused)
                anim_.replay_sync_saw_running = true;
            // PlayPause and loop-wrap SeekReplayTick briefly mark state.busy while
            // Python runs the worker; do not abort synced playback during that handoff.
            const bool sync_busy_grace =
                !anim_.replay_sync_saw_running || ImGui::GetTime() < anim_.replay_sync_busy_until;
            const bool external_pause = anim_.replay_sync_saw_running && state.paused && !state.busy;
            const bool start_timed_out =
                !anim_.replay_sync_saw_running && !state.busy &&
                ImGui::GetTime() >= anim_.replay_sync_busy_until;
            const bool abort_sync =
                stage_ui_ || !anim_.replay_sync || !have_replay_info || !state.ready ||
                (state.busy && !sync_busy_grace) || state.playing || state.attach_preview ||
                collab_tl_.mirroring || locked_anim;
            const bool hit_end =
                !loop && anim_.replay_sync_saw_running && clock.time >= play_end - 1e-3 &&
                anim_.replay_sync_prev_time < play_end - 1e-3;
            if (external_pause || abort_sync || hit_end || start_timed_out) {
                sr::set_anim_playing(false);
                anim_.replay_sync_playing = anim_.replay_sync_saw_running = false;
                anim_.replay_sync_busy_until = 0.0;
                if (!external_pause && !state.paused && !stage_ui_ && state.ready && !state.busy &&
                    !state.playing)
                    d.send(EditorAction::PlayPause);
                send_playhead(clock.time, -1.0, false);
            } else if (loop && anim_.replay_sync_saw_running &&
                       clock.time < anim_.replay_sync_prev_time - 0.05) {
                sync_replay_at(eff_loop_in, false);
                anim_.replay_sync_busy_until = ImGui::GetTime() + 2.5;
            }
            anim_.replay_sync_prev_time = clock.time;
        }
        const bool playing = clock.playing || anim_.replay_sync_playing;
        const bool can_stop_cinematic = !stage_ui_ && state.playing && !locked_anim;
        const bool can_pause_replay_alone =
            !stage_ui_ && state.ready && !state.busy && !state.paused && !state.playing &&
            !state.attach_preview && !state.blender_exporting && !collab_tl_.mirroring &&
            !locked_anim && !playing;
        auto toggle_anim_play = [&] {
            if (playing) {
                sr::set_anim_playing(false);
                if (anim_.replay_sync_playing) {
                    anim_.replay_sync_playing = anim_.replay_sync_saw_running = false;
                    anim_.replay_sync_busy_until = 0.0;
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
                anim_.replay_sync_busy_until = ImGui::GetTime() + 2.5;
            }
            sr::set_anim_playing(true);
        };
        const bool play_btn_live =
            (transport && editable) || can_pause_replay_alone || can_stop_cinematic;
        auto trigger_anim_transport = [&] {
            if (can_stop_cinematic) {
                cinematic_preparing_ = false;
                d.send(EditorAction::Stop);
            } else if (can_pause_replay_alone) {
                d.send(EditorAction::PlayPause);
            } else if (transport && editable) {
                toggle_anim_play();
            }
        };
        auto jump_stop = [&](bool forward) { jump_stop_from(forward, now); };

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
            const bool btn_live = (bi == 2) ? play_btn_live : tr_live;
            if (loop_on && btn_live)
                dl->AddRectFilled(b0, b1, t::U32(t::button_default), 4.f * s);
            else if (hov && btn_live)
                dl->AddRectFilled(b0, b1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
            const ImVec2 c((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f);
            const ImU32 ic = t::U32(!btn_live ? t::text_dim
                                    : bi == 2 ? t::text_primary
                                    : loop_on ? t::text_primary
                                    : hov     ? t::text_primary
                                              : t::text_muted);
            const int glyph = (bi == 2) ? ((playing || can_pause_replay_alone || can_stop_cinematic) ? 3 : 2)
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
            if (clicked && btn_live) {
                if (bi == 0)
                    jump_stop(false);
                else if (bi == 1)
                    send_playhead(std::max(0.0, now - 0.05));
                else if (bi == 2)
                    trigger_anim_transport();
                else if (bi == 3)
                    send_playhead(std::min(double(duration), now + 0.05));
                else if (bi == 4)
                    jump_stop(true);
                else if (bi == 5) {
                    d.send_pose(EditorAction::SceneAnimTimeline, 0, {2, loop ? 0 : 1});
                }
            }
        }
        {
            const bool anim_space_ok =
                play_btn_live && !anim_.time_editing && anim_.drag == DragNone && !anim_.bar_drag &&
                !anim_.vbar_drag && !anim_.pan_active;
            if (poll_overlay_space(state, ImGui::GetID("##anim-space"), anim_space_ok))
                trigger_anim_transport();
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
                            d.send_pose(EditorAction::SceneAnimTimeline, 0, {0, rounded});
                        }
                    }
                }
                if (end != anim_.time_draft && std::isfinite(typed))
                    send_playhead(typed, playhead_limit);
            }
            anim_.rects[3] = ImVec4(box.Min.x, box.Min.y, box.Max.x, box.Max.y);
            d.bar_part_rects[kPartReadout] = anim_.rects[3];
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
            d.bar_part_rects[kPartReadout] = anim_.rects[3];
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
                dl->AddRectFilled(b0, b1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
            const ImU32 ic = t::U32(on || hov ? t::text_primary : t::text_muted);
            const ImVec2 c((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f);
            const float st = std::max(1.05f, 1.15f * s);
            if (ti == 4) {
                rail_icons::DrawStageToolIcon(dl, c, s, 5, ic, 18.f, st);
            } else {
                static constexpr const char* kClipToolOps[4]{
                    "p -2.5 -5.5 -2.5 4.5 0.5 1.5 4.5 1.5 ;",
                    "R -5.5 -2.5 -2 2.5 0 R 2 -2.5 5.5 2.5 0 L 0 -5.5 0 5.5",
                    "R -5.5 -4.5 5.5 4.5 1 L -3 0 3 0 P -1 -2 -3 0 -1 2 ; P 1 -2 3 0 1 2 ;",
                    "A 0 2.5 5.5 180 360 L 0 2.5 2.75 -1.25 L -3.75 -1.25 -3 -0.6 L 0 -3 0 -2 L 3.75 -1.25 3 -0.6",
                };
                rail_icons::DrawGlyphOps(dl, c, s, ic, kClipToolOps[ti], st / s);
            }
            if (hov)
                k::ShowTooltip(kToolTips[ti]);
        }
        d.bar_part_rects[kPartAnimTools] = ImVec4(tr0.x, tr0.y, tr1.x, tr1.y);
    }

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
        const bool sel_dof_valid = anim_.sel_kind == 15 && anim_.sel_index >= 0 &&
                                   std::uint32_t(anim_.sel_index) < odof_keys.count;
        const anim_layers::Layer* sel_layer_ptr =
            (layers_ui.sel_key_id != 0 && layers_snap && layers_ui.sel_uid && layers_ui.sel_layer_id)
                ? layers_snap->find_layer(layers_ui.sel_uid, layers_ui.sel_layer_id)
                : nullptr;
        const bool sel_layer_key_valid = sel_layer_ptr != nullptr && !sel_layer_ptr->locked;
        const bool has_multi_delete = !anim_.multi_sel.empty();
        const bool can_delete =
            editable && (has_multi_delete || sel_layer_key_valid ||
                         (anim_.sel_kind != 0 && anim_.sel_index >= 0 &&
                          (anim_.sel_kind != 4 || sel_camera_valid) &&
                          (anim_.sel_kind != 5 || sel_fx_valid) &&
                          (anim_.sel_kind != 8 || sel_cut_valid) &&
                          (anim_.sel_kind != 15 || sel_dof_valid)));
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
            if (sel_layer_key_valid) {
                any_sent = send_layer_op(layers_ui.sel_uid, kAnimLayerOpDeletePoseKey,
                                         layers_ui.sel_layer_id, double(layers_ui.sel_key_id));
            } else if (anim_.sel_kind == 4) {
                any_sent = camera_request(EditorAction::DeleteCamera, anim_.sel_index);
            } else if (anim_.sel_kind == 8) {
                CameraPose p{};
                p[0] = camera_cuts::kCutDelete;
                any_sent = d.send(EditorAction::SceneAnimCut, double(anim_.sel_index), &p);
            } else if (anim_.sel_kind == 15 && anim_.sel_index >= 0 &&
                       std::uint32_t(anim_.sel_index) < odof_keys.count) {
                const double kt = double(odof_keys.keys[anim_.sel_index].time_s);
                any_sent = d.send_pose(EditorAction::SetWave2PostFx, 13.0, {13.0, kt});
            } else {
                std::vector<int> del_clips, del_poses, del_moves, del_fx, del_dense;
                for (const auto& it : anim_.multi_sel) {
                    if (it.kind == 1)
                        del_clips.push_back(it.index);
                    else if (it.kind == 2)
                        del_poses.push_back(it.index);
                    else if (it.kind == 3)
                        del_moves.push_back(it.index);
                    else if (it.kind == 5)
                        del_fx.push_back(it.index);
                    else if (it.kind == 14 && it.index > 0)
                        del_dense.push_back(it.index);
                }
                if (del_dense.empty() && anim_.sel_kind == 14 && anim_.sel_index > 0)
                    del_dense.push_back(anim_.sel_index);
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
                send_desc(del_dense, EditorAction::SceneAnimTimeline, 4.0);
            }
            if (any_sent) {
                clear_sel();
                ImGui::ClearActiveID();
            }
        }
    }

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
                return stage_clipboard(items, {1, 2, 3, 5, 8});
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
                d.send_pose(EditorAction::SceneAnimClipboard, double(kAnimClipPaste), {playhead});
            } else if (pressed_mod(ImGuiKey_V, true, false, true) && chosen && chosen->uid != 0) {
                d.send_pose(EditorAction::SceneAnimClipboard, double(kAnimClipPasteToTarget), {playhead, double(chosen->uid)});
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
                    d.send_pose(EditorAction::SceneAnimClipboard, double(kAnimClipBatchEasing), {double(want)});
                }
            } else if (const bool step_prev = pressed(ImGuiKey_Comma, false, false);
                       step_prev || pressed(ImGuiKey_Period, false, false)) {
                jump_stop_from(!step_prev, playhead);
            } else if (pressed(ImGuiKey_LeftBracket, false, false)) {
                align(false, false);
            } else if (pressed(ImGuiKey_RightBracket, false, false)) {
                align(true, false);
            } else if (pressed(ImGuiKey_LeftBracket, false, true)) {
                align(false, true);
            } else if (pressed(ImGuiKey_RightBracket, false, true)) {
                align(true, true);
            } else if (pressed(ImGuiKey_M, false, false)) {
                d.send_pose(EditorAction::SceneAnimAudio, 0.0, {double(kAnimAudioAddMarker), std::round(std::clamp(now, 0.0, kAnimAudioTimeLimit) * 10000.0) / 10000.0});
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

    if (show_anim_blend) {
        k::PaintText(dl, k::Role::Body, "Blend", screen(kBlendX, kTopY + 9.f), 16,
                     t::U32(t::text_muted));
        k::At(kBlendX + kBlendFieldDX, kTopY);
        double blend = d.sandbox.chain_blend;
        const auto e = f::DragField("##anim-blend", &blend, 0.01, anim::kChainBlendDefault,
                                    kBlendFieldW, false, 0.05, true);
        if (e.changed || e.released || float(blend) != d.sandbox.chain_blend)
            d.sandbox.chain_blend = float(
                std::clamp(std::round(blend * 100.0) / 100.0, 0.0, double(anim::kChainBlendMax)));
        k::ItemTooltip("How long a new clip blends into the one before it (0 to 1 s). "
                       "Drag to change, double-click to type.");
        anim_.rects[11] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                 ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
        d.bar_part_rects[kPartAnimBlend] =
            ImVec4(screen(kBlendX, kTopY).x, screen(kBlendX, kTopY).y, anim_.rects[11].z,
                   anim_.rects[11].w);
    }

    if (show_anim_overlays) {
        const ImVec2 o0 = screen(kOverSegX, kTopY);
        const ImVec2 o1 = screen(kOverSegX + kOverSegW, kTopY + kTopH);
        d.bar_part_rects[kPartAnimOverlays] = ImVec4(o0.x, o0.y, o1.x, o1.y);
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
                dl->AddRectFilled(b0, b1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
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

    anim_.audio_button_rect = ImVec4();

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
        rail_icons::DrawGlyphOps(dl, ic, s, icol, "C 0 0 6.2 c 0 -2.3 0.9 w 1.35 L 0 -0.2 0 3.2", 1.25f);
        if (ihov && !d.shortcuts_open)
            k::ShowTooltip("Shortcuts and visual timeline anatomy");
    }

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
    const bool show_anim_cams = rail_part_visible(d.bar_hidden_mask, kPartCams);
    const float bar_lane_h = std::clamp(d.bar_lane_h, 24.f, 64.f);
    const float dyn_cam_h = show_anim_cams ? std::round(bar_lane_h) : 0.f;
    const float dyn_row_h = std::round(std::max(34.f, bar_lane_h * 1.125f));
    const float dyn_key_h = std::round(std::max(28.f, bar_lane_h * 0.94f));
    const float dyn_fx_h = dyn_row_h;
    const float dyn_gap = 0.0f;
    std::vector<Lane> lanes;
    float y = kLanesY;
    lanes.push_back({LaneCamera, 0, y, dyn_cam_h, "Camera", true, 0});
    y += dyn_cam_h + dyn_gap;
    if (odof_keys.count > 0) {
        lanes.push_back({LaneOpticalDof, 0, y, dyn_key_h, "Optical DOF", true, 0});
        y += dyn_key_h + dyn_gap;
    }
    const bool cuts_lane = cameras.multicam();
    anim_.cuts_lane_shown = cuts_lane;
    const float cuts_lane_h = anim_.cuts_expanded ? std::max(kCutsLaneExpanded, dyn_cam_h) : dyn_cam_h;
    if (cuts_lane) {
        lanes.push_back({LaneCuts, 0, y, cuts_lane_h, "Cuts", true, 0});
        y += cuts_lane_h + dyn_gap;
    }
    bool any_layers_expanded = false;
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
            const auto c_layers = char_layers(item.uid);
            lanes.push_back({LanePose, item.uid, y, dyn_key_h,
                             c_layers.empty() ? "Keys" : "Base", false, 0});
            y += dyn_key_h + dyn_gap;
            if (!c_layers.empty()) {
                lanes.push_back({LaneLayersHeader, item.uid, y, kLayerHeaderH, "Layers", false, 0});
                y += kLayerHeaderH + dyn_gap;
                if (layers_ui.collapsed_groups.count(item.uid) == 0) {
                    any_layers_expanded = true;
                    for (const anim_layers::Layer* ly : c_layers) {
                        lanes.push_back({LaneLayer, item.uid, y, kLayerSubLaneH,
                                         ly->name.empty() ? "Layer" : ly->name, false, 0,
                                         ly->layer_id});
                        y += kLayerSubLaneH + dyn_gap;
                    }
                }
            }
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
    const int world_fx = fx_track_count(0, 1);
    for (int tr = 0; tr < world_fx; ++tr) {
        lanes.push_back(
            {LaneFx, 0, y, dyn_fx_h, fx_track_label(tr, true), tr == 0, tr});
        y += dyn_fx_h + dyn_gap;
    }
    anim_.fx_lanes_drawn = 0;
    for (const Lane& lane : lanes)
        anim_.fx_lanes_drawn += lane.kind == LaneFx ? 1 : 0;
    const bool show_preview = rail_part_visible(d.bar_hidden_mask, kPartPreview);
    const float bar_bottom = height - kBarMargin;
    const float bar_top = show_preview ? (bar_bottom - kBarH) : bar_bottom;
    const float lanes_bottom = show_preview ? (bar_top - kBarGap) : bar_bottom;
    const float content = y - kLanesY;
    anim_.auto_content_h = std::clamp(
        kLanesY + content + (show_preview ? (kBarGap + kBarH) : 0.0f) + kBarMargin, 220.0f,
        any_layers_expanded ? 380.0f : (odof_keys.count > 0 ? 336.0f : 300.0f));
    const float visible = lanes_bottom - kLanesY;
    const float scroll_max = std::max(0.0f, content - visible);
    anim_.scroll = std::clamp(anim_.scroll, 0.0f, scroll_max);
    // Reserve right-edge #side lane-height slider (kPartSide) + optional overflow scrollbar.
    const bool show_side = rail_part_visible(d.bar_hidden_mask, kPartSide);
    const float side_edge = show_side ? (kTrackEnd - kSideReserve) : kTrackEnd;
    const bool vbar_shown = scroll_max > 0.0f;
    const float track_end = vbar_shown ? side_edge - kVBarGutter : side_edge;
    if (!vbar_shown)
        anim_.vbar_drag = false;

    if (!anim_.fitted || anim_.fitted_duration != duration) {
        anim_.view_start = 0.0;
        anim_.view_end = duration;
        anim_.fitted = true;
        anim_.fitted_duration = duration;
        anim_.bar_drag = 0;
        anim_.pan_button = -1;
        anim_.pan_active = false;
        anim_scroll_follow_.reset();
    }
    const float track_w = track_end - kTrackX;
    const float inner_w = std::max(40.0f, track_w - 2.0f * kSidePad);
    const float eff_duration = d.anim_len_dragging ? d.anim_len_live : duration;
    const double full = std::max(1e-3, double(duration));
    const double min_span = std::min(kMinSpan, full);
    double span = full, px_time = full / inner_w;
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
    if (!anim_.pan_active && anim_.bar_drag == 0 && anim_.drag == 0) {
        double vt0 = anim_.view_start, vt1 = anim_.view_end;
        if (anim_scroll_follow_.update(clock.playing || anim_.replay_sync_playing, now, full, vt0,
                                       vt1))
            set_view(vt0, vt1);
    }
    auto x_of = [&](double time) {
        return kTrackX + kSidePad + float((time - anim_.view_start) / span) * inner_w;
    };
    auto time_of = [&](float screen_x) {
        const float design = (screen_x - o.x) / s;
        return anim_.view_start + double(design - (kTrackX + kSidePad)) / inner_w * span;
    };
    auto lane_top = [&](const Lane& lane) { return lane.y - anim_.scroll; };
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

    const ImVec2 mouse = io.MousePos;
    const float mouse_y = (mouse.y - o.y) / s;
    const float mouse_x = (mouse.x - o.x) / s;
    const bool in_ruler = mouse_y >= kRulerY && mouse_y < kRulerY + kRulerH + 2;
    const bool in_marker_strip = marker_count > 0 && mouse_y >= kMarkerStripY &&
                                 mouse_y < kRulerY && mouse_x >= kTrackX && mouse_x <= track_end;
    const float drawer_band_top = kRulerY + kRulerH + 2.0f;
    const bool in_drawer = drawer_h > 0.0f && mouse_y >= drawer_band_top &&
                           mouse_y < kLanesY && mouse_x >= kTrackX;
    const bool in_drawer_gutter =
        drawer_h > 0.0f && mouse_y >= drawer_band_top && mouse_y < kLanesY && mouse_x < kTrackX;
    bool drawer_clip_hit = false;
    if (drawer_h > 0.0f && bus && mouse_x >= kTrackX && mouse_x <= track_end) {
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
        if (ln.kind == LaneLayer && layers_snap) {
            if (const auto* ly = layers_snap->find_layer(ln.uid, ln.layer_id))
                return ly->locked;
            return false;
        }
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
            if (kind == 15 && ln.kind == LaneOpticalDof)
                return lane_is_locked(ln);
        }
        return false;
    };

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
            anim_.pan_hit_kind = anim_.pan_hit_index = -1;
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

    const Lane* lane_hit = nullptr;
    if (mouse_y >= kLanesY && mouse_y < lanes_bottom)
        for (const Lane& lane : lanes)
            if (mouse_y >= lane_top(lane) && mouse_y < lane_top(lane) + lane.h)
                lane_hit = &lane;

    int hit_kind = 0, hit_index = -1;
    int hit_edge = 0;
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
    const float lock_top = lane_top(lanes.front());
    const float lock_bottom = lane_top(lanes.front()) + lanes.front().h;
    const bool lock_visible = lock_bottom > kLanesY && lock_top < lanes_bottom;
    const bool lock_live =
        camera_count > 0 && transport && editable && state.owner == EditorOwner::Panel;
    if (!lock_live && editor_anim_camera_lock())
        editor_set_anim_camera_lock(false);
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
    const bool lock_hovered = false;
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
            if (poses && hit_kind == 0 && dense_snap) {
                if (const auto* ds = dense_snap->find(lane_hit->uid)) {
                    const float x0 = x_of(double(ds->start_s));
                    const float x1 = x_of(double(ds->start_s) + std::max(0.25, double(ds->duration_s)));
                    if (mouse_x >= x0 - 2.0f && mouse_x <= x1 + 2.0f) {
                        hit_kind = 14;
                        hit_index = int(ds->uid);
                    }
                }
            }
        } else if (lane_hit->kind == LaneClip) {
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
    std::uint32_t hit_layer_uid = 0;
    std::uint32_t hit_layer_id = 0;
    std::uint32_t hit_layer_key_id = 0;
    double hit_layer_time = 0.0;
    if (layers_snap && lane_hit && lane_hit->kind == LaneLayer && lane_hit->uid &&
        lane_hit->layer_id != 0 && mouse_x >= kTrackX - kDiamond && mouse_x <= track_end) {
        if (const auto* ly = layers_snap->find_layer(lane_hit->uid, lane_hit->layer_id)) {
            float best = kDiamond + 3.0f;
            for (const auto& pk : ly->pose_keys) {
                const double kt = (layers_ui.hold_key_id == pk.key_id &&
                                   layers_ui.hold_layer_id == ly->layer_id &&
                                   layers_ui.hold_uid == ly->uid)
                                      ? layers_ui.hold_time
                                      : pk.time;
                const float distance = std::abs(x_of(kt) - mouse_x);
                if (distance <= best) {
                    best = distance;
                    hit_kind = 13;
                    hit_index = int(pk.key_id);
                    hit_layer_uid = ly->uid;
                    hit_layer_id = ly->layer_id;
                    hit_layer_key_id = pk.key_id;
                    hit_layer_time = kt;
                }
            }
        }
    }
    if (odof_keys.count > 0 && lane_hit && lane_hit->kind == LaneOpticalDof &&
        mouse_x >= kTrackX - kDiamond && mouse_x <= track_end) {
        float best = kDiamond + 3.0f;
        for (std::uint32_t i = 0; i < odof_keys.count; ++i) {
            const double kt = held_time(15, int(i), double(odof_keys.keys[i].time_s));
            const float distance = std::abs(x_of(kt) - mouse_x);
            if (distance <= best) {
                best = distance;
                hit_kind = 15;
                hit_index = int(i);
            }
        }
    }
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
            if (timing && blend_editable && x1 - x0 >= kCutBlendHandleMin && mouse_x - x0 > grab) {
                const float xb = timing->blends[i].effective > 0
                                     ? std::min(x1, x_of(double(cut.start) + double(timing->blends[i].blend)))
                                     : x0;
                const float hx = std::clamp(xb, x0 + 10.0f, x1 - 10.0f);
                const float hy = lane_top(*lane_hit) + 6.0f;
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
    const bool cam_pill_hovered = hovered && lock_visible && mouse_x >= kCamPillX0 &&
                                  mouse_x <= kCamPillX1 &&
                                  mouse_y >= std::max(lock_top, kLanesY) &&
                                  mouse_y <= std::min(lock_bottom, lanes_bottom);
    const bool trails_hovered = false;
    const bool ghosts_hovered = false;
    const bool bones_hovered = false;
    const Lane* lock_btn_lane =
        (hovered && !in_ruler && lane_hit && lane_hit->kind != LaneLayersHeader &&
         mouse_x >= kRowLockX0 && mouse_x <= kRowLockX1 && anim_.drag == DragNone &&
         anim_.pan_button < 0)
            ? lane_hit
            : nullptr;
    if (lock_btn_lane)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const bool fx_pill_hovered = false;
    const Lane* cuts_lane_ptr = nullptr;
    for (const Lane& lane : lanes)
        if (lane.kind == LaneCuts)
            cuts_lane_ptr = &lane;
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
    const std::uint32_t collapse_hover_uid =
        (hovered && !in_ruler && !lock_btn_lane && lane_hit && lane_hit->first &&
         lane_hit->uid != 0 && mouse_x >= 18.0f && mouse_x < kRowLockX0 - 2.0f &&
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
        else if ((hit_kind == 13 && !layers_ui.key_dragging) || hit_kind == 15)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    if (anim_.pan_button >= 0 && anim_.pan_hit_kind < 0) {
        anim_.pan_hit_kind = hit_kind;
        anim_.pan_hit_index = hit_index;
        if (hit_kind == 4 && graph && hit_index >= 0 &&
            std::size_t(hit_index) < graph->graph_keys().size())
            anim_.pan_hit_time = graph->graph_keys()[std::size_t(hit_index)].time;
        if (hit_kind == 15 && hit_index >= 0 && std::uint32_t(hit_index) < odof_keys.count)
            anim_.pan_hit_time = double(odof_keys.keys[hit_index].time_s);
        if (hit_kind == 0 && lane_hit && lane_hit->kind == LaneOpticalDof && mouse_x >= kTrackX) {
            anim_.pan_hit_kind = 16;
            anim_.pan_hit_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
        }
        if (hit_kind == 0 && lane_hit && lane_hit->kind == LaneCamera && mouse_x >= kTrackX) {
            anim_.pan_hit_kind = 5;
            anim_.pan_hit_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
        }
        if (hit_kind == 0 && lane_hit && lane_hit->kind == LaneCuts && mouse_x >= kTrackX) {
            anim_.pan_hit_kind = 9;
            anim_.pan_hit_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
        }
        if (hit_kind == 1)
            anim_.pan_hit_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
        if (hit_kind == 0 && lane_hit && lane_hit->kind == LaneClip && lane_hit->uid &&
            mouse_x >= kTrackX) {
            anim_.pan_hit_kind = 10;
            anim_.pan_hit_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
            anim_.fx_lane_menu_uid = lane_hit->uid;
            anim_.fx_lane_menu_track = 0;
        }
        if (hit_kind == 0 && lane_hit && lane_hit->kind == LaneFx && mouse_x >= kTrackX) {
            anim_.pan_hit_kind = 7;
            anim_.pan_hit_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
            anim_.fx_lane_menu_uid = lane_hit->uid;
            anim_.fx_lane_menu_track = lane_hit->fx_track;
        }
        if (hit_kind == 0 && in_ruler && mouse_x >= kTrackX && mouse_x <= track_end) {
            anim_.pan_hit_kind = 12;
            anim_.pan_hit_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
        }
        if (hit_kind == 0 && lane_hit && lane_hit->first && lane_hit->uid && mouse_x < kTrackX) {
            anim_.pan_hit_kind = 11;
            anim_.obj_menu_uid = lane_hit->uid;
        }
        if (hit_kind == 13 && hit_layer_uid && hit_layer_id && hit_layer_key_id) {
            anim_.pan_hit_kind = 13;
            layers_ui.menu_uid = hit_layer_uid;
            layers_ui.menu_layer_id = hit_layer_id;
            layers_ui.menu_key_id = hit_layer_key_id;
            layers_ui.menu_time = hit_layer_time;
            clear_sel();
            layers_ui.sel_uid = hit_layer_uid;
            layers_ui.sel_layer_id = hit_layer_id;
            layers_ui.sel_key_id = hit_layer_key_id;
        } else if (hit_kind == 0 && lane_hit && lane_hit->kind == LaneLayer && lane_hit->uid &&
                   lane_hit->layer_id != 0) {
            anim_.pan_hit_kind = 13;
            layers_ui.menu_uid = lane_hit->uid;
            layers_ui.menu_layer_id = lane_hit->layer_id;
            layers_ui.menu_key_id = 0;
            layers_ui.menu_time =
                mouse_x >= kTrackX ? std::clamp(time_of(mouse.x), 0.0, double(duration)) : now;
        }
    }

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
            } else if ((it.kind == 2 || it.kind == 3) && timeline && it.index >= 0) {
                const bool is_pose = it.kind == 2;
                const std::size_t n = is_pose ? timeline->poses.size() : timeline->moves.size();
                if (std::size_t(it.index) < n) {
                    const float t = is_pose ? timeline->poses[std::size_t(it.index)].time
                                            : timeline->moves[std::size_t(it.index)].time;
                    it.origin_start = t;
                    it.origin_length = 0.0f;
                    min_d = std::max(min_d, -double(t));
                    max_d = std::min(max_d, double(anim::kDurationMax) - double(t));
                }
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
    const float end_x_early = x_of(double(eff_duration));
    const float end_ex0_early = std::clamp(end_x_early, kTrackX, track_end - 10.f);
    const bool on_end_handle =
        gestures && in_ruler && end_x_early >= kTrackX - 10.f && end_x_early <= track_end + 4.f &&
        mouse_x >= end_ex0_early - 2.f && mouse_x <= end_ex0_early + 14.f;
    const bool loop_handles_on = transport && loop && double(duration) > loop_min_span;
    const float loop_in_design = loop_handles_on ? x_of(eff_loop_in) : 0.0f;
    const float loop_out_design = loop_handles_on ? x_of(eff_loop_out) : 0.0f;
    int loop_hover = 0;
    if (!on_end_handle && !d.anim_len_dragging && loop_handles_on && hovered && in_ruler &&
        mouse_x >= kTrackX - 6.0f && mouse_x <= track_end + 6.0f && anim_.drag == DragNone &&
        anim_.pan_button < 0 && marker_hit < 0) {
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
    if (marker_hit >= 0 || anim_.drag == DragMarker)
        loop_hover = 0;
    anim_.loop_hover = loop_hover;
    const bool marker_cursor = anim_.drag == DragMarker || marker_hit >= 0;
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
            if (lock_btn_lane->kind == LaneLayer && lock_btn_lane->uid &&
                lock_btn_lane->layer_id != 0) {
                send_layer_op(lock_btn_lane->uid, kAnimLayerOpToggleLock, lock_btn_lane->layer_id);
            } else {
                const std::uint32_t lkey = lane_lock_key(*lock_btn_lane);
                if (auto it = d.anim_row_locked.find(lkey);
                    it != d.anim_row_locked.end() && it->second)
                    d.anim_row_locked.erase(it);
                else
                    d.anim_row_locked[lkey] = true;
            }
        } else if (lane_hit && lane_hit->kind == LanePose && lane_hit->uid &&
                   mouse_x >= 20.0f && mouse_x < kRowLockX0 - 2.0f) {
            const bool has_ly = layers_snap && layers_snap->has_layers(lane_hit->uid);
            if (!has_ly && mouse_x >= 84.0f && mouse_x <= 135.0f) {
                send_layer_op(lane_hit->uid, kAnimLayerOpAdd, 0,
                              double(anim_layers::LayerMode::Additive),
                              double(anim_layers::LayerMask::Full));
            } else if (has_ly) {
                send_layer_op(lane_hit->uid, kAnimLayerOpSelect, 0);
            }
        } else if (lane_hit && lane_hit->kind == LaneLayersHeader && lane_hit->uid &&
                   mouse_x >= 20.0f && mouse_x < kTrackX) {
            if (mouse_x >= 96.0f && mouse_x <= 150.0f) {
                if (char_layers(lane_hit->uid).size() < anim_layers::kMaxLayersPerChar)
                    send_layer_op(lane_hit->uid, kAnimLayerOpAdd, 0,
                                  double(anim_layers::LayerMode::Additive),
                                  double(anim_layers::LayerMask::Full));
            } else {
                if (layers_ui.collapsed_groups.count(lane_hit->uid))
                    layers_ui.collapsed_groups.erase(lane_hit->uid);
                else
                    layers_ui.collapsed_groups.insert(lane_hit->uid);
            }
        } else if (lane_hit && lane_hit->kind == LaneLayer && lane_hit->uid &&
                   lane_hit->layer_id != 0 && mouse_x >= 20.0f && mouse_x < kRowLockX0 - 2.0f) {
            const anim_layers::Layer* ly =
                layers_snap ? layers_snap->find_layer(lane_hit->uid, lane_hit->layer_id) : nullptr;
            if (ly) {
                if (mouse_x >= 100.0f && mouse_x <= 134.0f && !ly->muted) {
                    layers_ui.weight_dragging = true;
                    layers_ui.weight_uid = ly->uid;
                    layers_ui.weight_layer_id = ly->layer_id;
                    layers_ui.weight_orig = ly->weight;
                    layers_ui.weight_x0 = 100.0f;
                    layers_ui.weight_x1 = 134.0f;
                    layers_ui.weight_val =
                        std::clamp((mouse_x - 100.0f) / 34.0f, 0.0f, 1.0f);
                } else {
                    send_layer_op(ly->uid, kAnimLayerOpSelect, ly->layer_id);
                }
            }
        } else if (marker_hit >= 0 && transport) {
            anim_.drag = DragMarker;
            anim_.marker_drag_index = marker_hit;
            anim_.marker_origin = double(audio->markers[marker_hit].time_s);
            anim_.marker_draft = anim_.marker_origin;
        } else if (cam_pill_hovered) {
            ImGui::OpenPopup("##anim-cam-menu");
        } else if (trails_hovered) {
            anim_.motion_trails = !anim_.motion_trails;
        } else if (ghosts_hovered) {
            anim_.onion_ghosts = !anim_.onion_ghosts;
        } else if (bones_hovered) {
            set_sandbox_rig_show_bone(!sandbox_rig_show_bone());
        } else if (cut_pill_hovered) {
            if (plus_cut.ok) {
                CameraPose p{};
                for (int i = 0; i < 7; ++i)
                    p[std::size_t(i)] = plus_cut.pose[i];
                d.send(EditorAction::SceneAnimCut, double(plus_cut.value), &p);
            }
        } else if (hit_kind == 8 && !hit_row_locked && d.anim_clip_tool == 1) {
            const auto& cut = cameras.cuts[std::size_t(hit_index)];
            const double split_t = std::clamp(std::round(time_of(mouse.x) * 100.0) / 100.0,
                                              double(cut.start) + 0.1, cut.end() - 0.1);
            if (split_t > double(cut.start) + 0.05 && split_t < cut.end() - 0.05) {
                d.send_pose(EditorAction::SceneAnimCut, double(hit_index), {camera_cuts::kCutSplit, split_t, double((cut.cam_id + 1u) % std::max<std::uint32_t>(2u, std::uint32_t(cameras.camera_count())))});
            }
        } else if (hit_kind == 8 && !hit_row_locked && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            const auto& cut = cameras.cuts[std::size_t(hit_index)];
            set_single_sel(8, hit_index);
            if (cut.cam_id != cameras.active && cameras.has(cut.cam_id)) {
                d.send_pose(EditorAction::SceneAnimCamera, double(cut.cam_id), {camera_cuts::kCameraSelect});
            }
        } else if (hit_kind == 8 && !hit_row_locked) {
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
                    d.send_pose(EditorAction::SceneAnimClip, double(hit_index), {1, st.start, first_len, st.trim_in, st.speed, packed});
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
                            d.send_pose(EditorAction::SceneAnimClip, double(new_idx), {1, split_t, second_len, second_trim, st.speed, packed});
                        }
                        set_single_sel(1, new_idx);
                    }
                }
            } else if (d.anim_clip_tool == 2 || d.anim_clip_tool == 3) {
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
        } else if (hit_kind == 13 && hit_layer_key_id != 0 && editable) {
            clear_sel();
            layers_ui.sel_uid = hit_layer_uid;
            layers_ui.sel_layer_id = hit_layer_id;
            layers_ui.sel_key_id = hit_layer_key_id;
            const anim_layers::Layer* ly =
                layers_snap ? layers_snap->find_layer(hit_layer_uid, hit_layer_id) : nullptr;
            if (ly && !ly->active)
                send_layer_op(hit_layer_uid, kAnimLayerOpSelect, hit_layer_id);
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                send_playhead(hit_layer_time);
            } else if (!hit_row_locked) {
                layers_ui.key_dragging = true;
                layers_ui.key_drag_moved = false;
                layers_ui.drag_uid = hit_layer_uid;
                layers_ui.drag_layer_id = hit_layer_id;
                layers_ui.drag_key_id = hit_layer_key_id;
                layers_ui.drag_orig_time = hit_layer_time;
                layers_ui.drag_time = hit_layer_time;
                layers_ui.drag_press_x = mouse_x;
            }
        } else if (hit_kind == 15 && hit_index >= 0 && std::uint32_t(hit_index) < odof_keys.count &&
                   editable && !hit_row_locked) {
            set_single_sel(15, hit_index);
            anim_.drag = DragDofKey;
            anim_.drag_index = hit_index;
            anim_.origin_time = double(odof_keys.keys[hit_index].time_s);
            anim_.draft_time = anim_.origin_time;
        } else if (hit_kind == 14 && dense_snap && editable && !hit_row_locked) {
            if (const auto* ds = dense_snap->find(std::uint32_t(hit_index))) {
                const bool already = is_selected(14, hit_index);
                if (multi_mod) {
                    if (already)
                        remove_from_sel(14, hit_index);
                    else
                        add_to_sel(14, hit_index);
                } else {
                    set_single_sel(14, hit_index);
                    anim_.drag = DragDenseMove;
                    anim_.drag_index = hit_index;
                    anim_.origin_time = double(ds->start_s);
                    anim_.draft_time = double(ds->start_s);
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
        } else if (on_end_handle) {
            d.anim_len_dragging = true;
            d.anim_len_grab_x = io.MousePos.x;
            d.anim_len_origin = duration;
            d.anim_len_live = duration;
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
                   !d.anim_len_dragging &&
                   (in_ruler || (in_drawer && !drawer_clip_hit) || in_marker_strip)) {
            if (anim_.replay_sync_playing) {
                sr::set_anim_playing(false);
                anim_.replay_sync_playing = anim_.replay_sync_saw_running = false;
                anim_.replay_sync_busy_until = 0.0;
                if (!state.paused)
                    d.send(EditorAction::PlayPause);
            }
            anim_.drag = DragScrub;
            anim_.scrub_time = scrub_at(mouse.x);
            sr::set_anim_scrub(anim_.scrub_time);
            sync_replay_at(anim_.scrub_time, true);
        } else if (transport && !collab_tl_.mirroring && lane_hit && hit_kind == 0 &&
                   mouse_x >= kTrackX) {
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
        auto snap_val = [&](const double* anchors, int cnt, double base, double min_d, double max_d,
                            int skip_kind, int skip_idx) -> double {
            const double d_shift = snap_delta_to_landmarks(anchors, cnt, delta, min_d, max_d,
                                                           skip_kind, skip_idx, false);
            return anim_.drag_snap_active ? base + d_shift : snap(base + d_shift);
        };

        switch (anim_.drag) {
        case DragScrub:
            anim_.scrub_time = scrub_at(mouse.x);
            now = anim_.scrub_time;
            sr::set_anim_scrub(anim_.scrub_time);
            if (!held) {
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
                const double anchors[2]{double(draft.start), double(draft.end())};
                const double start = snap_val(anchors, 2, double(draft.start), -double(draft.start),
                                              double(anim::kDurationMax) - double(draft.end()), 1,
                                              anim_.drag_index);
                draft.start = float(std::clamp(start, 0.0,
                                               double(anim::kDurationMax) - draft.length));
            } else if (anim_.drag == DragStripLeft) {
                const double end = double(draft.end());
                const double min_start =
                    std::max(0.0, double(draft.start) - double(draft.trim_in) / draft.speed);
                const double hi_start = std::max(
                    min_start,
                    std::min(end - double(anim::kStripMinLength),
                             double(draft.start) + (double(anim::kTrimMax) - draft.trim_in) / draft.speed));
                const double anchor = double(draft.start);
                const double start = std::clamp(
                    snap_val(&anchor, 1, anchor, min_start - anchor, hi_start - anchor, 1,
                             anim_.drag_index),
                    min_start, hi_start);
                draft.trim_in = float(std::clamp(
                    double(draft.trim_in) + (start - draft.start) * draft.speed, 0.0,
                    double(anim::kTrimMax)));
                draft.start = float(start);
                draft.length = std::max(anim::kStripMinLength, float(end - start));
            } else {
                const double anchor = double(draft.end());
                const double raw_len = snap_val(&anchor, 1, double(draft.length),
                                                double(anim::kStripMinLength) - double(draft.length),
                                                double(anim::kDurationMax) - anchor, 1,
                                                anim_.drag_index);
                draft.length = float(std::clamp(raw_len, double(anim::kStripMinLength),
                                                double(anim::kDurationMax) - draft.start));
            }
            anim_.draft_strip = draft;
            if (!held) {
                if (anim_.moved && anim_.drag_index >= 0) {
                    d.send_pose(EditorAction::SceneAnimClip, double(anim_.drag_index), {1, draft.start, draft.length, draft.trim_in, draft.speed, anim::pack_strip_flags(draft.loop, draft.in_place, draft.mask, draft.additive, draft.weight)});
                }
                anim_.drag = DragNone;
                anim_.drag_snap_active = false;
            }
            break;
        }
        case DragDofKey: {
            const double anchor = double(anim_.origin_time);
            const double max_t = std::max(double(duration), double(anim::kDurationMax));
            const double raw =
                snap_val(&anchor, 1, anchor, -anchor, max_t - anchor, 15, anim_.drag_index);
            anim_.draft_time = float(std::clamp(raw, 0.0, max_t));
            if (anim_.moved) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                char dtip[48];
                std::snprintf(dtip, sizeof(dtip), "Optical DOF \xC2\xB7 %.2f s", anim_.draft_time);
                k::ShowTooltipImmediate(dtip);
            }
            if (!held) {
                if (anim_.moved && std::abs(double(anim_.draft_time) - anim_.origin_time) > 1e-4) {
                    if (d.send_pose(EditorAction::SetWave2PostFx, 16.0,
                                    {16.0, anim_.origin_time, double(anim_.draft_time)}))
                        start_hold(15, anim_.drag_index, double(anim_.draft_time));
                } else {
                    send_playhead(anim_.origin_time);
                }
                anim_.drag = DragNone;
                anim_.drag_snap_active = false;
            }
            break;
        }
        case DragDenseMove: {
            const double raw_start =
                std::clamp(anim_.origin_time + delta, 0.0, double(anim::kDurationMax));
            anim_.draft_time = io.KeyAlt ? raw_start : (std::round(raw_start * 100.0) / 100.0);
            if (anim_.moved) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                char dtip[48];
                std::snprintf(dtip, sizeof(dtip), "Live take \xC2\xB7 %.2f s", anim_.draft_time);
                k::ShowTooltipImmediate(dtip);
            }
            if (!held) {
                if (anim_.moved && anim_.drag_index > 0 &&
                    std::abs(anim_.draft_time - anim_.origin_time) > 1e-4) {
                    d.send_pose(EditorAction::SceneAnimTimeline, double(anim_.drag_index),
                                {5.0, anim_.draft_time});
                }
                anim_.drag = DragNone;
                anim_.drag_snap_active = false;
            }
            break;
        }
        case DragCameraKey: {
            const double anchor = anim_.camera_origin;
            anim_.camera_draft = std::clamp(
                snap_val(&anchor, 1, anchor, -anchor, 1.0e6 - anchor, 4, anim_.drag_index), 0.0,
                1.0e6);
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
            anim_.fx_drop_new_track = false;
            if (anim_.drag == DragFxMove) {
                const double anchors[2]{double(anim_.fx_origin_start),
                                        double(anim_.fx_origin_start) + double(anim_.fx_origin_length)};
                const double raw = snap_val(anchors, 2, anchors[0], -anchors[0],
                                            double(stage_fx::kStartMax) - anchors[0], 5,
                                            anim_.drag_index);
                anim_.fx_draft_start = float(std::clamp(raw, 0.0, double(stage_fx::kStartMax)));
                anim_.fx_draft_length = anim_.fx_origin_length;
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
                const double start = std::clamp(
                    snap_val(&anchor, 1, anchor, min_start - anchor, max_start - anchor, 5,
                             anim_.drag_index),
                    min_start, max_start);
                anim_.fx_draft_start = float(start);
                anim_.fx_draft_length = float(
                    std::clamp(end - start, double(stage_fx::kDurationMin),
                               double(stage_fx::kDurationMax)));
            } else {
                const double anchor = double(anim_.fx_origin_start) + double(anim_.fx_origin_length);
                const double raw_len = snap_val(
                    &anchor, 1, double(anim_.fx_origin_length),
                    double(stage_fx::kDurationMin) - double(anim_.fx_origin_length),
                    double(stage_fx::kDurationMax) - double(anim_.fx_origin_length), 5,
                    anim_.drag_index);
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
                        d.send_pose(EditorAction::SceneAnimFxEdit, double(anim_.drag_index), {stage_fx::kEditMove, anim_.fx_draft_start, anim_.fx_draft_length});
                    }
                    if (anim_.drag == DragFxMove && anim_.fx_draft_track != anim_.fx_origin_track) {
                        const auto& cue = fx->cues[std::size_t(anim_.drag_index)];
                        d.send_pose(EditorAction::SceneAnimFxEdit, double(anim_.drag_index), {stage_fx::kEditRetarget, double(cue.uid), double(std::uint32_t(cue.anchor)), std::clamp(double(cue.scale), double(stage_fx::kScaleMin), double(stage_fx::kScaleMax)), std::clamp(double(cue.cp1_radius), 0.0, double(stage_fx::kCp1Max)), double(anim_.fx_draft_track)});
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
                        d.send_pose(EditorAction::SceneAnimCut, double(anim_.drag_index), {camera_cuts::kCutBlend, rounded, double(blend.blend > 0 ? blend.ease : 1u)});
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
            const double low = double(anim_.cut_low), high = double(anim_.cut_high);
            const double start0 = double(anim_.cut_origin_start);
            const double length0 = double(anim_.cut_origin_length);
            const double end0 = start0 + length0;
            const double min_len = camera_cuts::kCutMin;
            if (anim_.drag == DragCutMove) {
                const double min_d = low - start0, max_d = std::max(min_d, high - end0);
                const double anchors[2]{start0, end0};
                const double raw = snap_val(anchors, 2, start0, min_d, max_d, 8, anim_.drag_index);
                anim_.cut_draft_start = float(std::clamp(raw, low, std::max(low, high - length0)));
                anim_.cut_draft_length = anim_.cut_origin_length;
            } else if (anim_.drag == DragCutLeft) {
                const double max_start = std::max(low, end0 - min_len);
                const double start = std::clamp(
                    snap_val(&start0, 1, start0, low - start0, max_start - start0, 8,
                             anim_.drag_index),
                    low, max_start);
                anim_.cut_draft_start = float(start);
                anim_.cut_draft_length = float(std::max(min_len, end0 - start));
            } else {
                const double max_end = std::max(start0 + min_len, high);
                const double raw = snap_val(&end0, 1, end0, start0 + min_len - end0,
                                            max_end - end0, 8, anim_.drag_index);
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
                        d.send_pose(EditorAction::SceneAnimCut, double(anim_.drag_index), {camera_cuts::kCutEdit, anim_.cut_draft_start, std::max(camera_cuts::kCutMin, double(anim_.cut_draft_length))});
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
            const double raw = snap_val(&anchor, 1, anchor, -anchor,
                                        double(anim::kDurationMax) - anchor, skip_kind,
                                        anim_.drag_index);
            anim_.draft_time = float(std::clamp(raw, 0.0, double(anim::kDurationMax)));
            if (!held) {
                const EditorAction action = anim_.drag == DragPoseKey
                                                ? EditorAction::SceneAnimPoseKey
                                                : EditorAction::SceneAnimMoveKey;
                if (anim_.moved) {
                    if (d.send_pose(action, double(anim_.drag_index), {1, anim_.draft_time}))
                        start_hold(anim_.drag == DragPoseKey ? 2 : 3, anim_.drag_index,
                                   double(anim_.draft_time));
                } else {
                    send_playhead(anim_.origin_time);
                }
                anim_.drag = DragNone;
                anim_.drag_snap_active = false;
            }
            break;
        }
        case DragGroupMove: {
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
                            d.send_pose(EditorAction::SceneAnimClip, double(it.index), {1, ns, st.length, st.trim_in, st.speed, anim::pack_strip_flags(st.loop, st.in_place, st.mask, st.additive, st.weight)});
                        } else if (it.kind == 2 && timeline && it.index >= 0 &&
                                   std::size_t(it.index) < timeline->poses.size()) {
                            d.send_pose(EditorAction::SceneAnimPoseKey, double(it.index), {1, std::clamp(double(it.origin_start) + dt, 0.0, double(anim::kDurationMax))});
                        } else if (it.kind == 3 && timeline && it.index >= 0 &&
                                   std::size_t(it.index) < timeline->moves.size()) {
                            d.send_pose(EditorAction::SceneAnimMoveKey, double(it.index), {1, std::clamp(double(it.origin_start) + dt, 0.0, double(anim::kDurationMax))});
                        } else if (it.kind == 5 && fx && it.index >= 0 &&
                                   std::uint32_t(it.index) < fx_count &&
                                   fx->cues[std::size_t(it.index)].id == it.fx_id) {
                            d.send_pose(EditorAction::SceneAnimFxEdit, double(it.index), {stage_fx::kEditMove, std::clamp(double(it.origin_start) + dt, 0.0, double(stage_fx::kStartMax)), it.origin_length});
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
                    } else if ((lane.kind == LanePose || lane.kind == LaneMove) && timeline) {
                        const float cy = (ly0 + ly1) * .5f;
                        const auto hit_keys = [&](const auto& keys, int kind) {
                            for (std::size_t i = 0; i < keys.size(); ++i) {
                                if (keys[i].uid != lane.uid)
                                    continue;
                                const float kx = x_of(keys[i].time);
                                if (hit_box(kx - kDiamond, cy - kDiamond, kx + kDiamond,
                                            cy + kDiamond))
                                    add_to_sel(kind, int(i));
                            }
                        };
                        if (lane.kind == LanePose) {
                            hit_keys(timeline->poses, 2);
                            if (dense_snap) {
                                if (const auto* ds = dense_snap->find(lane.uid)) {
                                    const float dx0 = x_of(double(ds->start_s));
                                    const float dx1 = x_of(double(ds->start_s) +
                                                           std::max(0.25, double(ds->duration_s)));
                                    if (hit_box(dx0, ly0 + 2, dx1, ly1 - 2))
                                        add_to_sel(14, int(ds->uid));
                                }
                            }
                        } else
                            hit_keys(timeline->moves, 3);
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
        case DragLoopIn:
        case DragLoopOut: {
            const bool is_in = anim_.drag == DragLoopIn;
            const double lo =
                is_in ? 0.0 : std::min(double(duration), anim_.loop_origin_in + loop_min_span);
            const double hi =
                is_in ? std::max(0.0, anim_.loop_origin_out - loop_min_span) : double(duration);
            const double anchor = is_in ? anim_.loop_origin_in : anim_.loop_origin_out;
            const double val =
                std::clamp(snap_val(&anchor, 1, anchor, lo - anchor, hi - anchor, 0, -1), lo, hi);
            anim_.loop_in = is_in ? val : anim_.loop_origin_in;
            anim_.loop_out = is_in ? anim_.loop_origin_out : val;
            eff_loop_in = anim_.loop_in;
            eff_loop_out = anim_.loop_out;
            sr::set_anim_loop_range(loop, eff_loop_in, eff_loop_out);
            if (!held)
                anim_.drag = DragNone;
            break;
        }
        case DragMarker: {
            const double limit = std::min(double(duration), kAnimAudioTimeLimit);
            const double anchor = std::clamp(anim_.marker_origin, 0.0, limit);
            const double raw = snap_val(&anchor, 1, anchor, -anchor, limit - anchor, 0, -1);
            anim_.marker_draft = anim_.moved ? std::clamp(raw, 0.0, limit) : anim_.marker_origin;
            if (!anim_.moved)
                anim_.drag_snap_active = false;
            if (!held) {
                const int index = anim_.marker_drag_index;
                if (!anim_.moved) {
                    send_playhead(anim_.marker_origin);
                } else if (index >= 0 && unsigned(index) < marker_count &&
                           std::abs(anim_.marker_draft - anim_.marker_origin) > 1e-6) {
                    const double rounded =
                        std::round(std::clamp(anim_.marker_draft, 0.0, kAnimAudioTimeLimit) *
                                   10000.0) /
                        10000.0;
                    if (d.send_pose(EditorAction::SceneAnimAudio, 0.0,
                                    {double(kAnimAudioMoveMarker), double(index), rounded})) {
                        anim_.marker_pending_index = index;
                        anim_.marker_pending_time = rounded;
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
            const double anchors[2]{anim_.loop_origin_in, anim_.loop_origin_out};
            const double new_in = std::clamp(
                snap_val(anchors, 2, anim_.loop_origin_in, -anim_.loop_origin_in,
                         double(duration) - anim_.loop_origin_out, 0, -1),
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
    if (layers_ui.weight_dragging) {
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            layers_ui.weight_dragging = false;
        } else {
            float w = std::clamp((mouse_x - layers_ui.weight_x0) /
                                     std::max(1.0f, layers_ui.weight_x1 - layers_ui.weight_x0),
                                 0.0f, 1.0f);
            if (io.KeyShift)
                w = std::round(w * 20.0f) / 20.0f;
            layers_ui.weight_val = w;
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            char wtip[48];
            std::snprintf(wtip, sizeof(wtip), "Layer weight: %.0f%%", double(w * 100.0f));
            k::ShowTooltip(wtip);
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const float final_w = std::round(layers_ui.weight_val * 100.0f) / 100.0f;
                layers_ui.weight_dragging = false;
                if (editable)
                    send_layer_op(layers_ui.weight_uid, kAnimLayerOpSetWeight,
                                  layers_ui.weight_layer_id, double(final_w));
            }
        }
    }
    if (layers_ui.key_dragging) {
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            layers_ui.key_dragging = false;
            layers_ui.key_drag_moved = false;
        } else {
            const float dx = mouse_x - layers_ui.drag_press_x;
            layers_ui.key_drag_moved |= std::abs(dx) >= 3.0f;
            double nt = std::clamp(layers_ui.drag_orig_time + double(dx) * px_time, 0.0,
                                   double(anim::kDurationMax));
            if (io.KeyShift) {
                double best_px = 8.0, best_t = nt;
                auto check_mark = [&](double mt) {
                    const double gap = std::abs(x_of(mt) - x_of(nt));
                    if (gap < best_px) {
                        best_px = gap;
                        best_t = mt;
                    }
                };
                check_mark(0.0);
                check_mark(double(duration));
                check_mark(now);
                if (layers_snap) {
                    if (const auto* ly = layers_snap->find_layer(layers_ui.drag_uid,
                                                                 layers_ui.drag_layer_id)) {
                        for (const auto& pk : ly->pose_keys)
                            if (pk.key_id != layers_ui.drag_key_id)
                                check_mark(pk.time);
                    }
                }
                nt = best_t;
            } else if (!io.KeyAlt) {
                nt = std::round(nt * 100.0) / 100.0;
            }
            layers_ui.drag_time = nt;
            if (layers_ui.key_drag_moved) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                char ktip[64];
                std::snprintf(ktip, sizeof(ktip), "Layer pose key \xC2\xB7 %.2f s", nt);
                k::ShowTooltipImmediate(ktip);
            }
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const bool moved = layers_ui.key_drag_moved &&
                                   std::abs(layers_ui.drag_time - layers_ui.drag_orig_time) > 1e-4;
                const double final_t = std::round(layers_ui.drag_time * 10000.0) / 10000.0;
                const std::uint32_t d_uid = layers_ui.drag_uid;
                const std::uint32_t d_lid = layers_ui.drag_layer_id;
                const std::uint32_t d_kid = layers_ui.drag_key_id;
                layers_ui.key_dragging = false;
                layers_ui.key_drag_moved = false;
                if (editable && moved) {
                    if (send_layer_op(d_uid, kAnimLayerOpRetimePoseKey, d_lid, double(d_kid),
                                      final_t)) {
                        layers_ui.hold_uid = d_uid;
                        layers_ui.hold_layer_id = d_lid;
                        layers_ui.hold_key_id = d_kid;
                        layers_ui.hold_time = final_t;
                        layers_ui.hold_until = ImGui::GetTime() + 0.5;
                        layers_ui.hold_seq = layers_snap ? layers_snap->sequence : 0u;
                    }
                }
            }
        }
    }
    if (anim_.pan_button >= 0 && !ImGui::IsMouseDown(anim_.pan_button)) {
        const int kind = anim_.pan_hit_kind;
        const bool allowed = kind == 4   ? camera_editable
                             : kind == 5 ? editable && state.owner == EditorOwner::Panel
                             : kind == 7 || kind == 8 || kind == 9 || kind == 10 || kind == 11 ||
                                     kind == 12 || kind == 13 || kind == 14 || kind == 15 ||
                                     kind == 16
                                 ? editable
                                 : gestures;
        if (anim_.pan_button == 1 && !anim_.pan_active && allowed && kind == 13 &&
            layers_ui.menu_uid != 0 && layers_ui.menu_layer_id != 0) {
            ImGui::OpenPopup("##anim-layer-menu");
        } else if (anim_.pan_button == 1 && !anim_.pan_active && allowed && kind == 6 && fx &&
            anim_.pan_hit_index >= 0 && std::uint32_t(anim_.pan_hit_index) < fx_count) {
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
            if (kind != 5 && kind != 7 && kind != 9 && kind != 10 && kind != 11 && kind != 12 &&
                kind != 16) {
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
    auto kara_menu_hover = [&](bool enabled, bool active, ImVec4& col) -> bool {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float row_h = ImGui::GetTextLineHeight();
        const float row_w = std::max(ImGui::GetContentRegionAvail().x, 40.0f * s);
        const bool hov = enabled && ImGui::IsWindowHovered() &&
                         ImGui::IsMouseHoveringRect(
                             ImVec2(p0.x - 4.0f * s, p0.y - 2.0f * s),
                             ImVec2(p0.x + row_w + 4.0f * s, p0.y + row_h + 2.0f * s));
        col = !enabled ? t::text_dim : (hov || active) ? t::text_primary : t::text_muted;
        return hov;
    };
    auto kara_menu_item = [&](const char* label, bool selected = false, bool enabled = true) {
        ImVec4 col;
        const bool hov = kara_menu_hover(enabled, selected, col);
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        const bool clicked = ImGui::MenuItem(label, nullptr, selected, enabled);
        ImGui::PopStyleColor();
        if (hov)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        return clicked;
    };
    auto kara_menu_check = [&](const char* label, const char* shortcut, bool checked,
                               bool enabled = true) {
        ImVec4 col;
        const bool hov = kara_menu_hover(enabled, checked, col);
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, t::text_dim);
        const bool clicked = ImGui::MenuItem(label, shortcut, checked, enabled);
        ImGui::PopStyleColor(2);
        if (hov)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        return clicked;
    };
    auto kara_menu_toggle = [&](const char* label, bool* p_selected, bool enabled = true) {
        ImVec4 col;
        const bool hov = kara_menu_hover(enabled, p_selected && *p_selected, col);
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        const bool clicked = ImGui::MenuItem(label, nullptr, p_selected, enabled);
        ImGui::PopStyleColor();
        if (hov)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        return clicked;
    };
    auto kara_begin_menu = [&](const char* label, bool enabled = true) {
        ImVec4 col;
        const bool hov = kara_menu_hover(enabled, false, col);
        ImGui::PushStyleColor(ImGuiCol_Text, col);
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
    if (rail_kit::BeginPopupMenu("##anim-menu")) {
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
        const bool dense_menu = editable && anim_.menu_kind == 14 && dense_snap &&
                                anim_.menu_index > 0 &&
                                dense_snap->find(std::uint32_t(anim_.menu_index)) != nullptr;
        const bool dof_key_menu = editable && anim_.menu_kind == 15 && anim_.menu_index >= 0 &&
                                  std::uint32_t(anim_.menu_index) < odof_keys.count;
        const bool dof_lane_menu = editable && anim_.menu_kind == 16;
        const double menu_at = std::clamp(anim_.menu_time, 0.0, double(duration));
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
            if (!target_uid || !scene || (source != 1 && source != 2 && source != 3))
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
            if (kara_menu_item("Replace with current view") &&
                camera_request(EditorAction::SelectCamera, index, 0.0, 1.0))
                d.send(EditorAction::Replace);
            if (kara_menu_item("Replace & move here") &&
                camera_request(EditorAction::SelectCamera, index, 0.0, 1.0))
                d.send(EditorAction::ReplaceTime);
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
                        d.send_pose(EditorAction::SceneAnimCut, double(index), {camera_cuts::kCutSwitch, double(id)});
                    }
                }
                ImGui::EndMenu();
            }
            if (kara_begin_menu("Blend", timing != nullptr && blend_editable)) {
                auto send_blend = [&](double seconds, std::uint32_t ease) {
                    d.send_pose(EditorAction::SceneAnimCut, double(index), {camera_cuts::kCutBlend, std::round(seconds * 10000.0) / 10000.0, double(ease)});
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
                d.send_pose(EditorAction::SceneAnimCut, double(index), {camera_cuts::kCutSplit, std::round(now * 10000.0) / 10000.0});
            }
            ImGui::Separator();
            if (kara_menu_item("Delete cut")) {
                d.send_pose(EditorAction::SceneAnimCut, double(index), {camera_cuts::kCutDelete});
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
                        d.send_pose(EditorAction::SceneAnimCut, double(id), {camera_cuts::kCutAdd, std::round(anim_.menu_time * 10000.0) / 10000.0, std::round(length * 10000.0) / 10000.0});
                    }
                }
                ImGui::EndMenu();
            }
        } else if (camera_lane_menu) {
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
            if (kara_menu_item(label, false, fx_count < stage_fx::kMaxCuesTotal))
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
            if (kara_menu_item(muzzle, false, fx_count < stage_fx::kMaxCuesTotal)) {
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
                if (kara_menu_item(muzzle, false, fx_count < stage_fx::kMaxCuesTotal))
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
            auto stage_keys = [&]() { return stage_clipboard(batch_keys, {2, 3}); };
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
                        d.send_pose(key_action, double(anim_.menu_index), {2, double(easing)});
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
                            d.send_pose(act, double(idx), {3});
                        }
                    };
                    send_desc_keys(del_poses, EditorAction::SceneAnimPoseKey);
                    send_desc_keys(del_moves, EditorAction::SceneAnimMoveKey);
                } else {
                    d.send_pose(key_action, double(anim_.menu_index), {3});
                }
                clear_sel();
            }
        } else if (dof_key_menu) {
            const auto& kf = odof_keys.keys[anim_.menu_index];
            char hdr[64];
            std::snprintf(hdr, sizeof(hdr), "Optical DOF \xC2\xB7 %.2f s", double(kf.time_s));
            popup_header(hdr);
            char meta[64];
            std::snprintf(meta, sizeof(meta), "Focus %.0f in \xC2\xB7 f/%.1f \xC2\xB7 %.0f mm",
                          double(kf.focus_distance), double(kf.aperture_fstop),
                          double(kf.focal_length_mm));
            popup_section(meta);
            ImGui::Separator();
            static const char* const kDofEaseLabels[5]{"Smooth", "Linear", "Ease in", "Ease out",
                                                       "Hold"};
            for (int ei = 0; ei < 5; ++ei) {
                if (kara_menu_item(kDofEaseLabels[ei], int(kf.easing) == ei))
                    d.send_pose(EditorAction::SetWave2PostFx, 15.0,
                                {15.0, double(kf.time_s), double(ei)});
            }
            ImGui::Separator();
            if (kara_menu_item("Jump to key"))
                send_playhead(double(kf.time_s));
            if (kara_menu_item("Delete")) {
                d.send_pose(EditorAction::SetWave2PostFx, 13.0, {13.0, double(kf.time_s)});
                clear_sel();
            }
            if (kara_menu_item("Clear all DOF keys")) {
                d.send_pose(EditorAction::SetWave2PostFx, 14.0, {14.0});
                clear_sel();
            }
        } else if (dof_lane_menu) {
            char add_lbl[64];
            std::snprintf(add_lbl, sizeof(add_lbl), "Add DOF key here (%.2f s)", menu_at);
            if (kara_menu_item(add_lbl)) {
                const auto ev = ::optical_dof::evaluate_at(odof_cfg, odof_keys, menu_at);
                d.send_pose(EditorAction::SetWave2PostFx, 12.0,
                            {12.0, menu_at, double(ev.focus_distance), double(ev.aperture_fstop),
                             double(ev.focal_length_mm), double(ev.max_coc_px), -1.0});
            }
            if (odof_keys.count > 0) {
                ImGui::Separator();
                if (kara_menu_item("Clear all DOF keys")) {
                    d.send_pose(EditorAction::SetWave2PostFx, 14.0, {14.0});
                    clear_sel();
                }
            }
        } else if (dense_menu) {
            const auto* ds = dense_snap->find(std::uint32_t(anim_.menu_index));
            if (ds) {
                char hdr[64];
                std::snprintf(hdr, sizeof(hdr), "Live take \xC2\xB7 %.2f s", double(ds->duration_s));
                popup_header(hdr);
                char meta[64];
                std::snprintf(meta, sizeof(meta), "%zu bones \xC2\xB7 %.0f fps",
                              ds->bone_hashes.size(), double(ds->fps));
                popup_section(meta);
                ImGui::Separator();
                if (kara_menu_item("Jump to start"))
                    send_playhead(double(ds->start_s));
                if (kara_menu_item("Delete live take")) {
                    d.send_pose(EditorAction::SceneAnimTimeline, double(ds->uid), {4.0});
                    clear_sel();
                }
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
                                           rail_theme::U32(28, 28, 31, 255), 4 * s);
                    if (cur_sw == si)
                        pdl->AddRect(p0, ImVec2(p0.x + sz, p0.y + sz),
                                     rail_theme::U32(255, 255, 255, 255), 4 * s, 0, s);
                    const float pad = 3 * s;
                    pdl->AddRectFilled(ImVec2(p0.x + pad, p0.y + pad),
                                       ImVec2(p0.x + sz - pad, p0.y + sz - pad),
                                       t::U32(kMenuSwatches[si]), 3 * s);
                    if (si == 0)
                        pdl->AddRect(ImVec2(p0.x + pad, p0.y + pad),
                                     ImVec2(p0.x + sz - pad, p0.y + sz - pad),
                                     rail_theme::U32(139, 139, 147, 255), 3 * s, 0, s);
                }
                ImGui::Separator();
            }
            auto edit_full = [&](bool clip_loop, bool in_place, anim::StripMask mask,
                                 bool additive, float weight) {
                d.send_pose(EditorAction::SceneAnimClip, double(anim_.menu_index), {1, strip.start, strip.length, strip.trim_in, strip.speed, anim::pack_strip_flags(clip_loop, in_place, mask, additive, weight)});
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
                    d.send_pose(EditorAction::SceneAnimClip, double(anim_.menu_index), {5});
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
                d.send_pose(EditorAction::SceneAnimClip, double(anim_.menu_index), {1, strip.start, strip.length, strip.trim_in, std::clamp(anim_.menu_speed, rig::kClipSpeedMin, rig::kClipSpeedMax), anim::pack_strip_flags(strip.loop, strip.in_place, strip.mask, strip.additive, strip.weight)});
            }
            if (kara_menu_item("Duplicate after")) {
                d.send_pose(EditorAction::SceneAnimClip, double(anim_.menu_index), {4, d.sandbox.chain_blend});
            }
            ImGui::Separator();
            const bool fx_room = fx_count < stage_fx::kMaxCuesTotal;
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
                d.send_pose(EditorAction::SceneAnimFxEdit, 0.0, {stage_fx::kEditClipFx, double(anim_.menu_index)});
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
                d.send_pose(EditorAction::SceneAnimClip, double(anim_.menu_index), {2});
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
                        const bool has_poses =
                            (timeline && timeline->has_poses(item.uid)) ||
                            (layers_snap && layers_snap->has_layers(item.uid));
                        if (kara_menu_item("Edit Bone curves", false, has_poses))
                            open_curves_for(item.uid, 2);
                        if (kara_menu_item("Edit Face curves", false, has_poses))
                            open_curves_for(item.uid, 3);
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
                d.send_pose(EditorAction::SceneAnimTimeline, 0, {0, rounded_at});
            }
            if (state.duration >= double(anim::kDurationMin) &&
                state.duration <= double(anim::kDurationMax)) {
                const double rounded_shot = std::round(state.duration * 100.0) / 100.0;
                char fit_lbl[64];
                std::snprintf(fit_lbl, sizeof(fit_lbl), "Fit timeline to shot (%.2f s)",
                              rounded_shot);
                if (kara_menu_item(fit_lbl, false, std::abs(rounded_shot - duration) > 0.01)) {
                    d.send_pose(EditorAction::SceneAnimTimeline, 0, {0, rounded_shot});
                }
            }
            if (kara_menu_item("Set Loop In here", false,
                               menu_at <= double(duration) - loop_min_span)) {
                anim_.loop_range_custom = true;
                anim_.loop_in = std::clamp(menu_at, 0.0, std::max(0.0, double(duration) - loop_min_span));
                anim_.loop_out = std::clamp(std::max(eff_loop_out, anim_.loop_in + loop_min_span),
                                            anim_.loop_in + loop_min_span, double(duration));
                if (!loop) {
                    d.send_pose(EditorAction::SceneAnimTimeline, 0, {2, 1});
                }
            }
            if (kara_menu_item("Set Loop Out here", false, menu_at >= loop_min_span)) {
                anim_.loop_range_custom = true;
                anim_.loop_out = std::clamp(menu_at, loop_min_span, double(duration));
                anim_.loop_in = std::clamp(std::min(eff_loop_in, anim_.loop_out - loop_min_span),
                                           0.0, anim_.loop_out - loop_min_span);
                if (!loop) {
                    d.send_pose(EditorAction::SceneAnimTimeline, 0, {2, 1});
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
        rail_kit::EndPopupMenu();
    } else {
        anim_.menu_speed_index = -1;
    }
    if (rail_kit::BeginPopupMenu("##anim-layer-menu")) {
        ImGui::SetWindowFontScale(popup_font_scale);
        const anim_layers::Layer* mly =
            (editable && layers_snap && layers_ui.menu_uid && layers_ui.menu_layer_id)
                ? layers_snap->find_layer(layers_ui.menu_uid, layers_ui.menu_layer_id)
                : nullptr;
        if (!mly) {
            ImGui::CloseCurrentPopup();
        } else {
            const auto sibling_layers = char_layers(mly->uid);
            int order_pos = -1;
            for (std::size_t li = 0; li < sibling_layers.size(); ++li)
                if (sibling_layers[li]->layer_id == mly->layer_id)
                    order_pos = int(li);
            const char* ly_name = mly->name.empty() ? "Layer" : mly->name.c_str();
            const char* mode_lbl =
                mly->mode == anim_layers::LayerMode::Additive ? "Additive" : "Override";
            const char* mask_lbl = anim_layers::kMaskLabels[std::min<std::size_t>(
                std::size_t(mly->mask), std::size_t(anim_layers::LayerMask::Count) - 1)];
            char hdr[96];
            std::snprintf(hdr, sizeof(hdr), "%s \xC2\xB7 %s \xC2\xB7 %s \xC2\xB7 %.0f%%",
                          ly_name, mode_lbl, mask_lbl, double(mly->weight * 100.0f));
            popup_header(hdr);
            ImGui::Separator();
            const anim_layers::LayerPoseKey* mpk = nullptr;
            if (layers_ui.menu_key_id != 0) {
                for (const auto& pk : mly->pose_keys)
                    if (pk.key_id == layers_ui.menu_key_id) {
                        mpk = &pk;
                        break;
                    }
            }
            if (mpk) {
                char seek_lbl[64];
                std::snprintf(seek_lbl, sizeof(seek_lbl), "Seek to key (%.2f s)", mpk->time);
                if (kara_menu_item(seek_lbl))
                    send_playhead(mpk->time);
                if (ImGui::BeginMenu("Key easing")) {
                    static constexpr const char* kEaseNames[3]{"Linear", "Smooth", "Step"};
                    for (int ei = 0; ei < 3; ++ei) {
                        if (kara_menu_item(kEaseNames[ei], int(mpk->easing) == ei, !mly->locked))
                            send_layer_op(mly->uid, kAnimLayerOpSetPoseKeyEasing, mly->layer_id,
                                          double(mpk->key_id), double(ei));
                    }
                    ImGui::EndMenu();
                }
                if (kara_menu_item("Delete Pose Key", false, !mly->locked)) {
                    if (send_layer_op(mly->uid, kAnimLayerOpDeletePoseKey, mly->layer_id,
                                      double(mpk->key_id))) {
                        if (layers_ui.sel_key_id == mpk->key_id &&
                            layers_ui.sel_layer_id == mly->layer_id) {
                            layers_ui.sel_uid = 0;
                            layers_ui.sel_layer_id = 0;
                            layers_ui.sel_key_id = 0;
                        }
                    }
                }
                ImGui::Separator();
            }
            char key_here[64];
            std::snprintf(key_here, sizeof(key_here), "Key Pose here (%.2f s)", layers_ui.menu_time);
            if (kara_menu_item(key_here, false, !mly->locked))
                send_layer_op(mly->uid, kAnimLayerOpKeyPose, mly->layer_id, layers_ui.menu_time);
            if (kara_menu_item("Set Weight Key here", false, !mly->locked))
                send_layer_op(mly->uid, kAnimLayerOpSetWeightKey, mly->layer_id,
                              layers_ui.menu_time, double(mly->weight), 1.0);
            ImGui::Separator();
            if (kara_menu_item("Bake Down"))
                send_layer_op(mly->uid, kAnimLayerOpBakeDown, mly->layer_id);
            if (kara_menu_item("Merge All to Base"))
                send_layer_op(mly->uid, kAnimLayerOpMergeAll, mly->layer_id);
            if (kara_menu_item("Duplicate", false,
                               sibling_layers.size() < anim_layers::kMaxLayersPerChar))
                send_layer_op(mly->uid, kAnimLayerOpDuplicate, mly->layer_id);
            if (kara_menu_item(mly->locked ? "Unlock" : "Lock", mly->locked))
                send_layer_op(mly->uid, kAnimLayerOpToggleLock, mly->layer_id);
            if (kara_menu_item("Move Up", false, order_pos > 0))
                send_layer_op(mly->uid, kAnimLayerOpMoveOrder, mly->layer_id, -1.0);
            if (kara_menu_item("Move Down", false,
                               order_pos >= 0 && order_pos + 1 < int(sibling_layers.size())))
                send_layer_op(mly->uid, kAnimLayerOpMoveOrder, mly->layer_id, 1.0);
            ImGui::Separator();
            if (kara_menu_item("Reset Keys", false, !mly->locked))
                send_layer_op(mly->uid, kAnimLayerOpResetKeys, mly->layer_id);
            if (kara_menu_item("Delete Layer"))
                send_layer_op(mly->uid, kAnimLayerOpDelete, mly->layer_id);
        }
        rail_kit::EndPopupMenu();
    }
    if (rail_kit::BeginPopupMenu("##anim-cam-menu")) {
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
                    d.send_pose(EditorAction::SceneAnimCamera, double(id), {camera_cuts::kCameraSelect});
                }
            }
            ImGui::Separator();
            const bool room = cameras.next_free() < camera_cuts::kMaxCameras;
            if (kara_menu_item("Add Camera", false, room)) {
                d.send_pose(EditorAction::SceneAnimCamera, 0.0, {camera_cuts::kCameraAdd});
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
                    d.send_pose(EditorAction::SceneAnimCamera, double(cameras.active), {camera_cuts::kCameraDelete});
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
                    d.send_pose(EditorAction::SceneAnimCut, double(cameras.active), {camera_cuts::kCutAdd, std::round(now * 10000.0) / 10000.0, std::round(length * 10000.0) / 10000.0});
                }
                bool solo = editor_anim_camera_solo();
                char solo_item[64];
                std::snprintf(solo_item, sizeof(solo_item), "Solo %s (ignore cuts)",
                              cameras.name(cameras.active));
                if (kara_menu_toggle(solo_item, &solo))
                    editor_set_anim_camera_solo(solo);
            }
            ImGui::Separator();
            if (kara_menu_check("Expanded cuts", "Shift+C", anim_.cuts_expanded))
                anim_.cuts_expanded = !anim_.cuts_expanded;
        }
        rail_kit::EndPopupMenu();
    }
    // The M menu: Anim audio & markers. It opens above its toolbar pill,
    // right-aligned to it, like the dock's other popovers.
    anim_.audio_menu_open = false;
    if (anim_.audio_button_rect.z > anim_.audio_button_rect.x)
        ImGui::SetNextWindowPos(
            ImVec2(anim_.audio_button_rect.z, anim_.audio_button_rect.y - 4.0f * s),
            ImGuiCond_Appearing, ImVec2(1.0f, 1.0f));
    if (rail_kit::BeginPopupMenu("##anim-audio-menu")) {
        ImGui::SetWindowFontScale(popup_font_scale);
        anim_.audio_menu_open = true;
        if (!editable || !transport) {
            ImGui::CloseCurrentPopup();
        } else {
            auto send_audio = [&](unsigned op, double arg = 0.0) {
                return d.send_pose(EditorAction::SceneAnimAudio, 0.0, {double(op), arg});
            };
            popup_header("Audio & markers");
            ImGui::Separator();
            if (kara_menu_item(audio_loaded ? "Replace audio..." : "Import audio..."))
                send_audio(kAnimAudioImport);
            if (audio_loaded) {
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
                    anim_.wave_open = true;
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
        rail_kit::EndPopupMenu();
    } else {
        anim_.audio_gain_dragging = false;
    }
    if (rail_kit::BeginPopupMenu("##anim-bus-clip-menu")) {
        ImGui::SetWindowFontScale(popup_font_scale);
        if (!editable || !transport || anim_.bus_menu_clip_id <= 0) {
            ImGui::CloseCurrentPopup();
        } else {
            popup_header(anim_.bus_menu_clip_label[0] ? anim_.bus_menu_clip_label : "Audio clip");
            ImGui::Separator();
            if (kara_menu_item("Delete clip")) {
                d.send_pose(EditorAction::SceneAnimAudio, 0.0, {double(kAnimAudioRemoveClip), double(anim_.bus_menu_clip_id)});
            }
        }
        rail_kit::EndPopupMenu();
    }
    anim_.marker_menu_open = false;
    for (auto& rect : anim_.marker_menu_rects)
        rect = ImVec4();
    if (rail_kit::BeginPopupMenu("##anim-marker-menu")) {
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
                d.send_pose(EditorAction::SceneAnimAudio, 0.0, {double(kAnimAudioRemoveMarker), double(index)});
            }
        }
        rail_kit::EndPopupMenu();
    }
    auto draw_rename_popup = [&](bool& req, bool& focus, const char* pop_id, const char* title,
                                 const char* input_id, const char* save_id, const char* cancel_id,
                                 char* buf, std::size_t buf_cap, bool allow, bool* out_open,
                                 auto&& on_validate, auto&& on_commit) {
        if (req) {
            req = false;
            ImGui::OpenPopup(pop_id);
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * s, 10 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6 * s, 8 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4 * s);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1 * s);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, t::Rgb(0x131418));
        ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, t::bg_field);
        if (out_open)
            *out_open = false;
        if (rail_kit::BeginPopupMenu(pop_id)) {
            ImGui::SetWindowFontScale(popup_font_scale);
            if (!allow) {
                ImGui::CloseCurrentPopup();
            } else {
                if (out_open)
                    *out_open = true;
                k::PaintText(ImGui::GetWindowDrawList(), k::Role::Small, title,
                             ImGui::GetCursorScreenPos(), 14, t::U32(t::text_muted));
                ImGui::Dummy(ImVec2(1, 14 * s));
                if (focus) {
                    ImGui::SetKeyboardFocusHere();
                    focus = false;
                }
                ImGui::SetNextItemWidth(200 * s);
                const bool entered = ImGui::InputText(
                    input_id, buf, buf_cap,
                    ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
                const bool valid = on_validate();
                ImGui::BeginDisabled(!valid);
                const bool save = ImGui::Button(save_id, ImVec2(96 * s, 26 * s));
                ImGui::EndDisabled();
                ImGui::SameLine();
                const bool cancel = ImGui::Button(cancel_id, ImVec2(96 * s, 26 * s)) ||
                                    ImGui::IsKeyPressed(ImGuiKey_Escape);
                if ((save || entered) && valid) {
                    on_commit();
                    ImGui::CloseCurrentPopup();
                } else if (cancel) {
                    ImGui::CloseCurrentPopup();
                }
            }
            rail_kit::EndPopupMenu();
        }
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(4);
    };
    auto encode_trimmed_name = [](const char* raw, double (&words)[camera_cuts::kNameWords]) {
        std::size_t len = std::strlen(raw);
        while (len && *raw == ' ') { ++raw; --len; }
        while (len && raw[len - 1] == ' ') --len;
        char trimmed[camera_cuts::kNameBytes]{};
        std::memcpy(trimmed, raw, std::min(len, camera_cuts::kNameMaxBytes));
        return camera_cuts::encode_name(trimmed, words);
    };
    double cam_words[camera_cuts::kNameWords]{};
    draw_rename_popup(anim_.cam_rename_request, anim_.cam_rename_focus, "##anim-cam-rename",
                      "Rename camera", "##anim-cam-rename-text", "Save##anim-cam-rename-save",
                      "Cancel##anim-cam-rename-cancel", anim_.cam_rename,
                      camera_cuts::kNameMaxBytes + 1, editable && cameras.has(anim_.cam_rename_id),
                      nullptr, [&] { return encode_trimmed_name(anim_.cam_rename, cam_words); },
                      [&] {
                          CameraPose p{};
                          p[0] = camera_cuts::kCameraRename;
                          for (std::size_t w = 0; w < camera_cuts::kNameWords; ++w)
                              p[1 + w] = cam_words[w];
                          d.send(EditorAction::SceneAnimCamera, double(anim_.cam_rename_id), &p);
                      });
    double marker_chunks[kAnimAudioRenameChunks]{};
    draw_rename_popup(anim_.marker_rename_request, anim_.marker_rename_focus,
                      "##anim-marker-rename", "Rename marker", "##anim-marker-rename-text",
                      "Save##anim-marker-rename-save", "Cancel##anim-marker-rename-cancel",
                      anim_.marker_rename, sizeof(anim_.marker_rename),
                      editable && anim_.marker_rename_index >= 0 &&
                          unsigned(anim_.marker_rename_index) < marker_count,
                      &anim_.marker_rename_open,
                      [&] { return anim_marker_label_chunks(anim_.marker_rename, marker_chunks); },
                      [&] {
                          CameraPose p{};
                          p[0] = double(kAnimAudioRenameMarker);
                          p[1] = double(anim_.marker_rename_index);
                          for (unsigned c = 0; c < kAnimAudioRenameChunks; ++c)
                              p[2 + c] = marker_chunks[c];
                          d.send(EditorAction::SceneAnimAudio, 0.0, &p);
                      });
    int obj_rename_idx = -1;
    if (editable && scene)
        for (unsigned i = 0; i < scene_count; ++i)
            if (scene->items[i].uid == anim_.obj_rename_uid)
                obj_rename_idx = int(i);
    double obj_words[camera_cuts::kNameWords]{};
    draw_rename_popup(anim_.obj_rename_request, anim_.obj_rename_focus, "##anim-obj-rename",
                      "Rename object", "##anim-obj-rename-text", "Save##anim-obj-rename-save",
                      "Cancel##anim-obj-rename-cancel", anim_.obj_rename,
                      camera_cuts::kNameMaxBytes + 1, obj_rename_idx >= 0, nullptr,
                      [&] { return encode_trimmed_name(anim_.obj_rename, obj_words); },
                      [&] {
                          CameraPose p{};
                          for (std::size_t w = 0; w < camera_cuts::kNameWords; ++w)
                              p[w] = obj_words[w];
                          d.send(EditorAction::SceneSandboxRename, double(obj_rename_idx), &p);
                      });
    bool fx_menu_preview_live = false;
    if (rail_kit::BeginPopupMenu("##anim-fx-menu")) {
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
                d.send_pose(EditorAction::SceneAnimFxEdit, double(index), {stage_fx::kEditRetarget, double(uid), double(anchor), std::clamp(double(scale), double(stage_fx::kScaleMin), double(stage_fx::kScaleMax)), std::clamp(double(cp1), 0.0, double(stage_fx::kCp1Max)), double(std::clamp(track, 0, int(stage_fx::kTrackMax)))});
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
                        d.send_pose(EditorAction::SceneAnimFxEdit, double(index), {stage_fx::kEditCpTrack, double(sel_cp), stage_fx::kCpTrackSet, double(interp), double(tuid), double(tuid ? tanchor : 0u)});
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
                        d.send_pose(EditorAction::SceneAnimFxEdit, double(index), {stage_fx::kEditCpKey, double(sel_cp), std::round(local_t * 1000.0) / 1000.0, std::round(double(anim_.fx_menu_cp_value[0]) * 1000.0) / 1000.0, std::round(double(anim_.fx_menu_cp_value[1]) * 1000.0) / 1000.0, std::round(double(anim_.fx_menu_cp_value[2]) * 1000.0) / 1000.0, double(cur_interp)});
                    }
                    ImGui::SameLine();
                    ImGui::BeginDisabled(!cur_tr || cur_tr->key_count == 0);
                    if (ImGui::Selectable("Del Key##fx-cp-key-del", false,
                                          ImGuiSelectableFlags_DontClosePopups,
                                          ImVec2(74 * s, 0))) {
                        d.send_pose(EditorAction::SceneAnimFxEdit, double(index), {stage_fx::kEditCpTrack, double(sel_cp), stage_fx::kCpTrackDeleteKey, std::round(local_t * 1000.0) / 1000.0});
                    }
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::BeginDisabled(!cur_tr);
                    if (ImGui::Selectable("Clear##fx-cp-clear", false,
                                          ImGuiSelectableFlags_DontClosePopups,
                                          ImVec2(72 * s, 0))) {
                        d.send_pose(EditorAction::SceneAnimFxEdit, double(index), {stage_fx::kEditCpTrack, double(sel_cp), stage_fx::kCpTrackClear});
                    }
                    ImGui::EndDisabled();
                }
            }
            ImGui::Separator();
            if (kara_menu_item("Delete FX##fx-delete")) {
                d.send_pose(EditorAction::SceneAnimFxEdit, double(index), {stage_fx::kEditDelete});
                clear_sel();
            }
        }
        rail_kit::EndPopupMenu();
    }
    if (!d.sandbox.fx_browser.open && !fx_menu_preview_live && anim_.fx_dock_preview_active) {
        stage_fx_runtime::clear_preview();
        anim_.fx_dock_preview_active = false;
    }
    ImGui::PopStyleColor(12);
    ImGui::PopStyleVar(5);
    if (anim_.sel_kind == 4) {
        if (anim_.sel_index < 0 || anim_.sel_index >= int(camera_count) ||
            std::abs(graph->graph_keys()[std::size_t(anim_.sel_index)].time -
                     anim_.sel_camera_time) > 1e-6)
            clear_sel();
    } else {
        prune_multi_sel();
    }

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

    if ((anim_.pan_button >= 0 || anim_.bar_drag != 0 || anim_.vbar_drag ||
         anim_.drag != DragNone) &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        cancel_anim_interaction();
        set_view(anim_.view_start, anim_.view_end);
        anim_.scroll = std::clamp(anim_.scroll, 0.0f, scroll_max);
        ImGui::ClearActiveID();
    }

    const double step = nice_step(span / track_w);
    dl->AddRectFilled(screen(kTrackX, kRulerY), screen(track_end, kRulerY + kRulerH),
                      rail_theme::U32(23, 23, 23, 255));
    dl->AddLine(screen(20.f, kRulerY + kRulerH), screen(track_end, kRulerY + kRulerH),
                t::U32(t::border_default), s);
    dl->AddLine(screen(kTrackX, kRulerY), screen(kTrackX, lanes_bottom),
                t::U32(t::border_default), s);
    const ImVec2 track_clip_min = screen(kTrackX, kRulerY);
    const ImVec2 track_clip_max = screen(track_end, lanes_bottom);
    dl->PushClipRect(track_clip_min, track_clip_max, true);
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
                    rail_theme::U32(93, 93, 93, 255), s);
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
                        rail_theme::U32(55, 55, 55, 255), s);
        }
    }
    {
        const auto ps = editor_phys_shake_config();
        static constexpr const char* kKnockNames[3]{"Rattle", "Push", "Jolt"};
        for (std::uint32_t ki = 0; ki < ps.knock_count && ki < phys_shake_wire::kMaxKnocks; ++ki) {
            const auto& kn = ps.knocks[ki];
            if (kn.time < anim_.view_start || kn.time > anim_.view_end)
                continue;
            const float kx = x_of(kn.time);
            const ImVec2 kc = screen(kx, kRulerY + kRulerH - 4.0f);
            const float r = 3.2f * s;
            const ImVec2 pts[4]{ImVec2(kc.x, kc.y - r), ImVec2(kc.x + r, kc.y),
                                ImVec2(kc.x, kc.y + r), ImVec2(kc.x - r, kc.y)};
            const ImU32 col = t::U32(t::key_gold);
            dl->AddConvexPolyFilled(pts, 4, col);
            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                std::hypot(io.MousePos.x - kc.x, io.MousePos.y - kc.y) <= 7.0f * s) {
                char ktip[64];
                const unsigned kind_i = std::min<unsigned>(unsigned(kn.kind), 2u);
                std::snprintf(ktip, sizeof(ktip), "Knock \xC2\xB7 %s \xC2\xB7 %.2f s",
                              kKnockNames[kind_i], kn.time);
                k::ShowTooltip(ktip);
            }
        }
    }
    const float end_x_design = x_of(double(eff_duration));
    if (end_x_design < track_end) {
        const float px_end = std::max(kTrackX, end_x_design);
        dl->AddRectFilled(screen(px_end, kRulerY + kRulerH), screen(track_end, lanes_bottom),
                          rail_theme::U32(0, 0, 0, 82));
        dl->AddLine(screen(px_end, kRulerY + kRulerH), screen(px_end, lanes_bottom),
                    rail_theme::U32(93, 93, 93, 255), s);
    }
    if (state.duration > 0.05 && state.duration < double(duration) - 0.05) {
        const float sx = x_of(state.duration);
        if (sx >= kTrackX && sx <= track_end) {
            const float cx = std::round(o.x + sx * s) + .5f;
            dl->AddLine(ImVec2(cx, o.y + (kRulerY + 2) * s),
                        ImVec2(cx, o.y + (kRulerY + kRulerH) * s),
                        rail_theme::U32(232, 200, 121, 185), std::max(1.0f, 1.25f * s));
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
        const ImU32 clip_col = rail_theme::U32(212, 212, 216, 235);
        const ImU32 clip_hair = rail_theme::U32(47, 92, 183, 72);
        if (replay_ws->complete()) {
            const float c0 = std::clamp(x_of(clip_in_s), kTrackX, track_end);
            const float c1 = std::clamp(x_of(clip_out_s), kTrackX, track_end);
            if (c1 > c0) {
                dl->AddRectFilled(screen(c0, kRulerY), screen(c1, kRulerY + kRulerH),
                                  rail_theme::U32(47, 92, 183, 107));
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
                              bar_hot ? rail_theme::U32(47, 92, 183, 132) : rail_theme::U32(47, 92, 183, 107));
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
    if (transport && editable && (d.anim_len_dragging ||
                                  (end_x_design >= kTrackX - 10.f && end_x_design <= track_end + 4.f))) {
        const float ex0 = std::clamp(end_x_design, kTrackX, track_end - 10.f);
        const ImVec2 e0 = screen(ex0, kRulerY);
        const ImVec2 e1 = screen(ex0 + 10.f, kRulerY + kRulerH);
        ImGui::SetCursorScreenPos(e0);
        ImGui::InvisibleButton("##anim-len-end", ImVec2(14.f * s, kRulerH * s));
        const bool ehov = ImGui::IsItemHovered() || on_end_handle;
        if (ehov || d.anim_len_dragging)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (ImGui::IsItemActivated() && anim_.drag == DragNone && !d.anim_len_dragging) {
            d.anim_len_dragging = true;
            d.anim_len_grab_x = io.MousePos.x;
            d.anim_len_origin = duration;
            d.anim_len_live = duration;
        }
        if (d.anim_len_dragging) {
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                d.anim_len_dragging = false;
            } else if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const float dx = (io.MousePos.x - d.anim_len_grab_x) / s;
                const float raw = d.anim_len_origin + float(double(dx) * px_time);
                d.anim_len_live =
                    std::clamp(std::round(raw * 10.f) / 10.f, float(anim::kDurationMin),
                               float(anim::kDurationMax));
                if (double(d.anim_len_live) > anim_.view_end)
                    anim_.view_end = double(d.anim_len_live);
                char ltip[32];
                std::snprintf(ltip, sizeof(ltip), "%.1f s", double(d.anim_len_live));
                k::ShowTooltipImmediate(ltip);
            } else {
                const float commit = d.anim_len_live;
                d.anim_len_dragging = false;
                if (std::abs(commit - d.anim_len_origin) > 0.05f) {
                    d.send_pose(EditorAction::SceneAnimTimeline, 0, {0, double(commit)});
                }
            }
        } else if (ehov) {
            k::ShowTooltip("Drag to change the timeline length");
        }
        dl->AddRectFilled(e0, e1,
                          (ehov || d.anim_len_dragging) ? rail_theme::U32(74, 74, 80, 255)
                                                        : rail_theme::U32(52, 52, 58, 255),
                          3.f * s, ImDrawFlags_RoundCornersRight);
        const ImU32 gcol = (ehov || d.anim_len_dragging) ? rail_theme::U32(255, 255, 255, 255)
                                                         : rail_theme::U32(166, 166, 166, 255);
        dl->AddRectFilled(ImVec2(e0.x + 3.f * s, e0.y + 6.f * s),
                          ImVec2(e0.x + 4.f * s, e0.y + 14.f * s), gcol);
        dl->AddRectFilled(ImVec2(e0.x + 6.f * s, e0.y + 6.f * s),
                          ImVec2(e0.x + 7.f * s, e0.y + 14.f * s), gcol);
    }
    dl->PopClipRect();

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
        const ImU32 pin = rail_theme::U32(110, 110, 118, 220);
        const ImU32 downbeat = rail_theme::U32(166, 166, 174, 240);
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
        struct PinAt {
            float x;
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
            dl->AddPolyline(shield, 5, t::U32(t::Rgb(0x0B0C0F, .85f)), ImDrawFlags_Closed,
                            line_w);
            dl->AddLine(ImVec2(cx - half + line_w, top + line_w),
                        ImVec2(cx + half - line_w, top + line_w),
                        t::U32(t::Rgb(0xFFF6DC, hot ? .85f : .55f)), line_w);
            anim_.marker_rects[i] = ImVec4(cx - half, top, cx + half, tip);
            ++anim_.marker_flags_drawn;
            if (hot)
                anim_.marker_hair_x = cx;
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
            const std::string fitted = k::FitText(text, room, k::Role::Chip, "\xE2\x80\xA6");
            if (fitted.empty())
                continue;
            const ImVec4 ink = hot ? t::Rgb(0xFFF1C9) : t::Mix(t::text_muted, gold, .55f);
            k::PaintText(dl, k::Role::Chip, fitted.c_str(),
                         ImVec2(o.x + label_x * s, strip_top + .5f * s), kMarkerStripH,
                         t::U32(ink));
            ++anim_.marker_labels_drawn;
        }
        dl->PopClipRect();
    }
    if (audio_snap && beat_count) {
        dl->PushClipRect(screen(kTrackX, kLanesY), screen(track_end, lanes_bottom), true);
        const ImU32 hair = rail_theme::U32(255, 255, 255, 15);
        const ImU32 bar_hair = rail_theme::U32(255, 255, 255, 28);
        const double min_gap = 4.0 * px_time;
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

    anim_.wave_bars_drawn = anim_.face_bars_drawn = 0;
    anim_.wave_hi_res = false;
    anim_.wave_rect = anim_.voice_rect = anim_.sfx_rect = anim_.face_rect = ImVec4();
    if (drawer_h > 0.0f) {
        const float band_top = kRulerY + kRulerH + 2;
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
            d.send_pose(EditorAction::SceneAnimAudio, 0.0, {double(op), a1, a2});
        };

        auto draw_speaker = [&](ImVec2 c, ImU32 col, bool is_muted) {
            const float lw = std::max(1.1f, 1.25f * s);
            const ImVec2 body[6]{
                ImVec2(c.x - 5.0f * s, c.y - 2.0f * s), ImVec2(c.x - 2.4f * s, c.y - 2.0f * s),
                ImVec2(c.x + 0.6f * s, c.y - 4.3f * s), ImVec2(c.x + 0.6f * s, c.y + 4.3f * s),
                ImVec2(c.x - 2.4f * s, c.y + 2.0f * s), ImVec2(c.x - 5.0f * s, c.y + 2.0f * s),
            };
            dl->AddPolyline(body, 6, col, ImDrawFlags_Closed, lw);
            if (!is_muted) {
                dl->PathClear();
                dl->PathArcTo(ImVec2(c.x + 1.2f * s, c.y), 2.5f * s, -0.7f, 0.7f, 6);
                dl->PathStroke(col, 0, lw);
                dl->PathClear();
                dl->PathArcTo(ImVec2(c.x + 1.2f * s, c.y), 4.5f * s, -0.75f, 0.75f, 6);
                dl->PathStroke(col, 0, lw);
            } else {
                dl->AddLine(ImVec2(c.x + 2.4f * s, c.y - 2.5f * s),
                            ImVec2(c.x + 6.2f * s, c.y + 2.5f * s), col, lw);
                dl->AddLine(ImVec2(c.x + 6.2f * s, c.y - 2.5f * s),
                            ImVec2(c.x + 2.4f * s, c.y + 2.5f * s), col, lw);
            }
        };

        auto draw_bus_micro = [&](const char* id_sfx, float cy_design, unsigned bus_id,
                                  bool solo_on, bool muted_on) {
            const ImRect solo_r(screen(116, cy_design - 8.0f), screen(132, cy_design + 8.0f));
            const ImRect mute_r(screen(135, cy_design - 9.0f), screen(154, cy_design + 9.0f));
            char sid[32], mid[32];
            std::snprintf(sid, sizeof(sid), "##bus-solo-%s", id_sfx);
            std::snprintf(mid, sizeof(mid), "##bus-mute-%s", id_sfx);
            ImGui::SetCursorScreenPos(solo_r.Min);
            ImGui::InvisibleButton(sid, solo_r.GetSize());
            const bool sh = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(0))
                send_bus_op(kAnimAudioToggleBusSolo, double(bus_id));
            if (sh)
                k::ShowTooltip(solo_on ? "Clear bus solo." : "Solo this audio bus.");
            if (solo_on || sh) {
                dl->AddRectFilled(solo_r.Min, solo_r.Max,
                                  t::U32(solo_on ? t::Rgb(0xD7C27F, .18f) : t::bg_rail_hover),
                                  3.0f * s);
            }
            const ImU32 s_ink = t::U32(solo_on ? ImGui::ColorConvertU32ToFloat4(kFaceGold)
                                               : (sh ? t::text_primary : t::text_dim));
            const float sw = k::TextWidth("S", k::Role::Small) * s;
            k::PaintText(dl, k::Role::Small, "S",
                         ImVec2((solo_r.Min.x + solo_r.Max.x - sw) * .5f,
                                solo_r.Min.y + 1.0f * s),
                         14, s_ink);

            ImGui::SetCursorScreenPos(mute_r.Min);
            ImGui::InvisibleButton(mid, mute_r.GetSize());
            const bool mh = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(0))
                send_bus_op(kAnimAudioToggleBusMute, double(bus_id));
            if (mh)
                k::ShowTooltip(muted_on ? "Unmute this audio bus." : "Mute this audio bus.");
            const ImVec4 coral = t::Rgb(0xD96B66);
            if (muted_on || mh) {
                dl->AddRectFilled(mute_r.Min, mute_r.Max,
                                  t::U32(muted_on ? ImVec4(coral.x, coral.y, coral.z, .16f)
                                                  : t::bg_rail_hover),
                                  3.0f * s);
            }
            draw_speaker(ImVec2((mute_r.Min.x + mute_r.Max.x) * .5f,
                                (mute_r.Min.y + mute_r.Max.y) * .5f),
                         t::U32(muted_on ? coral : (mh ? t::text_primary : t::text_dim)),
                         muted_on);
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

        dl->PushClipRect(screen(17, band_top), screen(track_end, std::min(kLanesY, lanes_bottom)),
                         true);

        if (wave_h > 2.0f) {
            dl->AddRectFilled(screen(kTrackX, band_top), screen(track_end, wave_bottom),
                              t::U32(ImVec4(t::bg_field.x, t::bg_field.y, t::bg_field.z, .55f)),
                              3 * s);
            dl->AddRectFilled(screen(kTrackX, band_top), screen(kTrackX + 2.5f, wave_bottom),
                              t::U32(music_eff_muted ? t::Rgb(0x3D4148) : t::Rgb(0x6E6E76)), 1 * s);
            anim_.wave_rect = ImVec4(o.x + kTrackX * s, o.y + band_top * s, o.x + track_end * s,
                                     o.y + wave_bottom * s);
            if (wave_h >= 16.0f) {
                const float row_cy = (band_top + wave_bottom) * .5f;
                draw_anim_row_icon(dl, screen(28.f, row_cy), s, 5,
                                   t::U32(music_eff_muted ? t::text_dim : t::text_muted));
                k::PaintText(dl, k::Role::Body, "Music", screen(42.f, row_cy - 7.5f), 15,
                             t::U32(music_eff_muted ? t::text_dim : t::Rgb(0xD4D4D8)));
                if (in_drawer_gutter && mouse_y >= band_top && mouse_y <= wave_bottom &&
                    mouse_x >= 20.f && mouse_x < 100.f && ImGui::IsMouseClicked(1))
                    ImGui::OpenPopup("##anim-audio-menu");
                const ImRect duck_r(screen(80, row_cy - 8.0f), screen(116, row_cy + 8.0f));
                ImGui::SetCursorScreenPos(duck_r.Min);
                ImGui::InvisibleButton("##bus-duck-pill", duck_r.GetSize());
                const bool dh = ImGui::IsItemHovered();
                if (ImGui::IsItemClicked(0))
                    send_bus_op(kAnimAudioCycleDuck, 0.0);
                else if (ImGui::IsItemClicked(1))
                    send_bus_op(kAnimAudioCycleDuck, 1.0);
                const bool duck_on = bus && bus->auto_duck();
                dl->AddRectFilled(duck_r.Min, duck_r.Max,
                                  t::U32(duck_on ? t::Rgb(0x29292D) : t::bg_field), 3.0f * s);
                dl->AddRect(duck_r.Min, duck_r.Max,
                            t::U32(duck_on ? t::Rgb(0x5D5D5D) : t::border_default), 3.0f * s, 0,
                            s);
                char dlbl[24];
                std::snprintf(dlbl, sizeof(dlbl), duck_on ? "%.0f dB" : "Duck",
                              double(duck_depth_db));
                const float dw = k::TextWidth(dlbl, k::Role::Small) * s;
                k::PaintText(dl, k::Role::Small, dlbl,
                             ImVec2((duck_r.Min.x + duck_r.Max.x - dw) * .5f,
                                    duck_r.Min.y + 1.0f * s),
                             14, t::U32(duck_on ? t::text_primary : t::text_muted));
                if (dh)
                    k::ShowTooltip("Left-click: toggle Music auto-duck under Voice.\n"
                                   "Right-click: cycle depth (-6 / -12 / -18 / -24 dB).");
                draw_bus_micro("music", row_cy, 0u, music_solo, music_muted_flag);
            }
            const auto wave_hi = audio_loaded ? editor_anim_wave_snapshot() : nullptr;
            const unsigned hi_bins =
                wave_hi ? std::min<unsigned>(wave_hi->bin_count, unsigned(kAnimWaveBins)) : 0u;
            const bool use_hi = hi_bins > 1;
            const unsigned bins =
                use_hi ? hi_bins : audio_loaded ? unsigned(audio->peak_count) : 0u;
            const bool hi_rms = use_hi && wave_hi->has_rms();
            anim_.wave_hi_res = use_hi;
            if (bins && audio->duration_s > 0.0f) {
                const double a0 = double(audio->offset_s);
                const double a1 = a0 + double(audio->duration_s);
                const float mid_y = std::round(o.y + (band_top + wave_bottom) * .5f * s);
                const float half = std::max(1.0f, (wave_bottom - band_top) * .5f - 2.0f) * s;
                const float x_from = std::max(kTrackX + 3.0f, x_of(a0));
                const float x_to = std::min(track_end, x_of(a1));
                auto peak_at = [&](unsigned i) {
                    return float(use_hi ? wave_hi->peaks[i] : audio->peaks[i]) * (1.0f / 255.0f);
                };
                auto rms_at = [&](unsigned i) {
                    return hi_rms ? float(wave_hi->rms[i]) * (1.0f / 255.0f)
                                  : 0.62f * peak_at(i);
                };
                const ImVec4 env_played = t::Rgb(0xA6A6AE);
                const ImVec4 env_ahead = t::Rgb(0x8B8B93);
                const ImVec4 env_muted = t::Rgb(0x474C55);
                const ImVec4 core_played = t::Rgb(0xC8C8D0);
                const ImVec4 core_ahead = t::Rgb(0x9898A0);
                const ImVec4 core_muted = t::Rgb(0x60646E);
                auto with_alpha = [](ImVec4 c, float a) {
                    c.w = a;
                    return c;
                };
                const ImU32 env_lit =
                    t::U32(with_alpha(music_eff_muted ? env_muted : env_played, .62f));
                const ImU32 env_dim =
                    t::U32(with_alpha(music_eff_muted ? env_muted : env_ahead, .48f));
                const ImVec4 core_a = music_eff_muted ? core_muted : core_played;
                const ImVec4 core_b = music_eff_muted ? core_muted : core_ahead;
                const ImU32 core_lit = t::U32(with_alpha(core_a, .78f));
                const ImU32 core_lit_edge = t::U32(with_alpha(core_a, .32f));
                const ImU32 core_dim = t::U32(with_alpha(core_b, .64f));
                const ImU32 core_dim_edge = t::U32(with_alpha(core_b, .26f));
                const ImU32 rim = t::U32(music_eff_muted ? with_alpha(core_muted, .45f)
                                                         : with_alpha(t::Rgb(0xD4D4D8), .75f));
                const ImU32 ghost_col = t::U32(t::Rgb(0x6C6C73, .24f));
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
                                      played ? env_lit : env_dim);
                    if (hr >= .5f) {
                        const ImU32 core = played ? core_lit : core_dim;
                        const ImU32 edge = played ? core_lit_edge : core_dim_edge;
                        dl->AddRectFilledMultiColor(ImVec2(px, mid_y - hr), ImVec2(px + 1.0f, mid_y),
                                                    edge, edge, core, core);
                        dl->AddRectFilledMultiColor(ImVec2(px, mid_y), ImVec2(px + 1.0f, mid_y + hr),
                                                    core, core, edge, edge);
                    }
                    if (played && hp >= 1.5f) {
                        dl->AddRectFilled(ImVec2(px, mid_y - hp), ImVec2(px + 1.0f, mid_y - hp + 1.0f),
                                          rim);
                        dl->AddRectFilled(ImVec2(px, mid_y + hp - 1.0f), ImVec2(px + 1.0f, mid_y + hp),
                                          rim);
                    }
                    ++anim_.wave_bars_drawn;
                }
                dl->AddRectFilled(ImVec2(o.x + (kTrackX + 3.0f) * s, mid_y),
                                  ImVec2(o.x + track_end * s, mid_y + std::max(1.0f, std::round(s))),
                                  t::U32(t::Rgb(0xDCE4F5, .10f)));
            } else if (wave_h >= 16.0f) {
                const char* hint = "Import music or open Library > Audio for stock voicelines & SFX.";
                const float hint_w = k::TextWidth(hint, k::Role::Small);
                k::PaintText(dl, k::Role::Small, hint,
                             screen(kTrackX + std::max(8.0f, (track_end - kTrackX - hint_w) * .5f),
                                    band_top + (wave_bottom - band_top - 14) * .5f),
                             14, t::U32(t::text_dim));
            }
            if (music_eff_muted && wave_h >= 16.0f) {
                const float mw = k::TextWidth("MUTED", k::Role::Small) * s;
                k::PaintText(dl, k::Role::Small, "MUTED",
                             ImVec2(o.x + (track_end - 8.0f) * s - mw,
                                    o.y + ((band_top + wave_bottom) * .5f - 7.0f) * s),
                             14, t::U32(t::Rgb(0xD96B66, .75f)));
            }
        }

        auto draw_bus_lane = [&](const char* bus_name, const char* id_tag, unsigned bus_id,
                                 bool want_voice, float ltop, float lbot, float lh,
                                 bool eff_muted, bool solo_on, bool muted_flag, ImVec4 edge_col,
                                 ImVec4 pill_fill, ImVec4 pill_edge, ImVec4 label_ink,
                                 ImVec4 bar_played, ImVec4 bar_ahead, float bar_max_h,
                                 ImVec4& out_rect) {
            if (lh <= 2.0f || !bus)
                return;
            dl->AddRectFilled(screen(kTrackX, ltop), screen(track_end, lbot),
                              t::U32(eff_muted ? t::Rgb(0x101114)
                                               : ImVec4(t::bg_field.x, t::bg_field.y,
                                                        t::bg_field.z, .55f)),
                              3 * s);
            dl->AddRectFilled(screen(kTrackX, ltop), screen(kTrackX + 2.5f, lbot),
                              t::U32(eff_muted ? t::Rgb(0x3A4046) : edge_col), 1 * s);
            out_rect = ImVec4(o.x + kTrackX * s, o.y + ltop * s, o.x + track_end * s, o.y + lbot * s);
            const float cy = (ltop + lbot) * .5f;
            if (lh >= 16.0f) {
                draw_anim_row_icon(dl, screen(28.f, cy), s, 5,
                                   t::U32(eff_muted ? t::text_dim : t::text_muted));
                k::PaintText(dl, k::Role::Body, bus_name, screen(42.f, cy - 7.5f), 15,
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
                const float x0 = std::max(kTrackX + 3.0f, x_of(c0));
                const float x1 = std::min(track_end, x_of(c1));
                if (!dragging_this && x1 - x0 < 3.0f)
                    continue;
                const ImRect pr(screen(x0, ltop + 1.5f),
                                screen(std::max(x0 + 3.0f, x1), lbot - 1.5f));
                ImGui::PushID(int(c.clip_id) + 30000);
                ImGui::SetCursorScreenPos(pr.Min);
                ImGui::InvisibleButton("##bus-clip", pr.GetSize());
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
                const bool cmuted = eff_muted || c.muted();
                const ImVec4 fcol = cmuted ? t::Rgb(0x1A1B1F) : pill_fill;
                const ImVec4 ecol = dragging_this ? t::Rgb(0xDCE1EA, .75f)
                                                  : (cmuted ? t::Rgb(0x2C2D33) : pill_edge);
                dl->AddRectFilled(pr.Min, pr.Max, t::U32(fcol), 4.0f * s);
                const float hdr_h = std::min(14.0f * s, pr.GetHeight() * .45f);
                const float pw_design = x1 - x0;
                const ImVec2 hdr_max(pr.Max.x, pr.Min.y + hdr_h);
                if (!cmuted) {
                    dl->AddRectFilled(
                        pr.Min, hdr_max,
                        t::U32(ImVec4(edge_col.x, edge_col.y, edge_col.z, .14f)),
                        4.0f * s, ImDrawFlags_RoundCornersTop);
                }
                if (pw_design >= 24.0f && c.label[0]) {
                    const ImU32 ink = t::U32(cmuted ? t::Rgb(0x686B73) : label_ink);
                    dl->PushClipRect(ImVec2(pr.Min.x + 2.0f * s, pr.Min.y),
                                     ImVec2(pr.Max.x - 2.0f * s, hdr_max.y), true);
                    const std::string shown =
                        k::FitText(c.label, std::max(8.0f, pw_design - 10.0f), k::Role::Chip, "...");
                    k::PaintText(dl, k::Role::Chip, shown.c_str(),
                                 ImVec2(pr.Min.x + 5.0f * s, pr.Min.y + 1.0f * s), 12, ink);
                    dl->PopClipRect();
                }
                const float wave_top = hdr_max.y + 1.0f * s;
                const float wave_bot = pr.Max.y - 1.5f * s;
                const float wave_x0 = pr.Min.x + 2.0f * s;
                const float wave_x1 = pr.Max.x - 2.0f * s;
                if (wave_bot > wave_top + 4.0f && wave_x1 > wave_x0 + 3.0f) {
                    const float pmid = (wave_top + wave_bot) * .5f;
                    const float half_h = std::min((wave_bot - wave_top) * .46f, bar_max_h * s);
                    const float span_px = wave_x1 - wave_x0;
                    const ImVec4 col_lit = cmuted ? t::Rgb(0x4A4D55) : bar_played;
                    const ImVec4 col_dim = cmuted ? t::Rgb(0x363840) : bar_ahead;
                    const ImU32 env_lit = t::U32(ImVec4(col_lit.x, col_lit.y, col_lit.z, .44f));
                    const ImU32 env_dim = t::U32(ImVec4(col_dim.x, col_dim.y, col_dim.z, .26f));
                    const ImU32 core_lit = t::U32(ImVec4(col_lit.x, col_lit.y, col_lit.z, .88f));
                    const ImU32 core_dim = t::U32(ImVec4(col_dim.x, col_dim.y, col_dim.z, .55f));
                    const ImU32 rim_lit = t::U32(ImVec4(
                        std::min(1.0f, col_lit.x + .18f), std::min(1.0f, col_lit.y + .18f),
                        std::min(1.0f, col_lit.z + .18f), .90f));
                    const float px_start = std::floor(wave_x0);
                    const float px_end = std::ceil(wave_x1);
                    for (float px = px_start; px < px_end; px += 1.0f) {
                        const float u = std::clamp((px - wave_x0) / span_px, 0.0f, 1.0f);
                        const float pos = u * float(kAnimBusPeaks - 1);
                        const unsigned b0 = unsigned(pos);
                        const unsigned b1 = std::min<unsigned>(unsigned(kAnimBusPeaks - 1), b0 + 1);
                        const float frac = pos - float(b0);
                        const float v0 = c.peaks[b0] ? float(c.peaks[b0]) / 255.0f
                                                     : (0.28f + 0.55f * std::sin(u * 3.14159f));
                        const float v1 = c.peaks[b1] ? float(c.peaks[b1]) / 255.0f
                                                     : (0.28f + 0.55f * std::sin(u * 3.14159f));
                        const float norm = v0 + (v1 - v0) * frac;
                        const float hp = std::max(1.0f, norm * half_h);
                        const float hr = std::max(0.6f, hp * .45f);
                        const bool pl = !cmuted && (time_of(px) <= now);
                        dl->AddRectFilled(ImVec2(px, pmid - hp), ImVec2(px + 1.0f, pmid + hp),
                                          pl ? env_lit : env_dim);
                        dl->AddRectFilled(ImVec2(px, pmid - hr), ImVec2(px + 1.0f, pmid + hr),
                                          pl ? core_lit : core_dim);
                        if (pl && hp >= 1.5f) {
                            dl->AddRectFilled(ImVec2(px, pmid - hp),
                                              ImVec2(px + 1.0f, pmid - hp + 1.0f), rim_lit);
                        }
                    }
                }
                dl->AddRect(pr.Min, pr.Max, t::U32(ecol), 4.0f * s, 0, s);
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
            if (eff_muted && lh >= 16.0f) {
                const float mw = k::TextWidth("MUTED", k::Role::Small) * s;
                k::PaintText(dl, k::Role::Small, "MUTED",
                             ImVec2(o.x + (track_end - 8.0f) * s - mw,
                                    o.y + (cy - 7.0f) * s),
                             14, t::U32(t::Rgb(0xD96B66, .75f)));
            }
        };

        draw_bus_lane("Voice", "voice", 1u, true, voice_top, voice_bottom, voice_h,
                      voice_eff_muted, voice_solo, voice_muted_flag,
                      ImGui::ColorConvertU32ToFloat4(kFaceGold), t::Rgb(0x221D12),
                      t::Rgb(0x655D42), t::Rgb(0xEFE1B2),
                      ImGui::ColorConvertU32ToFloat4(kFaceGold), t::Rgb(0x8D8057), 9.0f,
                      anim_.voice_rect);

        draw_bus_lane("SFX", "sfx", 2u, false, sfx_top, sfx_bottom, sfx_h, sfx_eff_muted,
                      sfx_solo, sfx_muted_flag, t::Rgb(0x5CB8A5), t::Rgb(0x12201F),
                      t::Rgb(0x3C524F), t::Rgb(0xBFECE2), t::Rgb(0x5CB8A5), t::Rgb(0x4F706A),
                      8.5f, anim_.sfx_rect);
        if (anim_.bus_drag_clip_id != 0 && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            anim_.bus_drag_clip_id = 0;
            anim_.bus_drag_moved = false;
        }

        if (face_h > 2.0f && audio) {
            const ImVec4 gold = ImGui::ColorConvertU32ToFloat4(kFaceGold);
            dl->AddRectFilled(screen(kTrackX, face_top), screen(track_end, face_bottom),
                              t::U32(ImVec4(t::bg_field.x, t::bg_field.y, t::bg_field.z, .4f)),
                              3 * s);
            dl->AddRectFilled(screen(kTrackX, face_top), screen(kTrackX + 2.5f, face_bottom),
                              t::U32(ImVec4(gold.x, gold.y, gold.z, .7f)), 1 * s);
            anim_.face_rect = ImVec4(o.x + kTrackX * s, o.y + face_top * s, o.x + track_end * s,
                                     o.y + face_bottom * s);
            if (face_h >= 14.0f)
                k::PaintText(dl, k::Role::Body, "Face",
                             screen(42.f, face_top + (face_bottom - face_top - 15) * .5f), 15,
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
        dl->PopClipRect();
    }

    anim_.rects[22] = anim_.rects[23] = anim_.rects[24] = ImVec4();
    anim_.rects[26] = anim_.rects[30] = ImVec4();
    dl->PushClipRect(screen(17, kLanesY), screen(track_end, lanes_bottom), true);
    if (scene)
        d.sandbox.catalog_cache.update(std::string_view(scene->cache_dir.data()), ImGui::GetTime());
    for (const Lane& lane : lanes) {
        if (lane.h <= 0.f)
            continue;
        const float top = lane_top(lane);
        if (top + lane.h < kLanesY || top > lanes_bottom)
            continue;
        if (lane.kind == LaneCamera)
            d.bar_part_rects[kPartCams] = ImVec4(o.x + 20.f * s, o.y + top * s,
                                                 o.x + track_end * s, o.y + (top + lane.h) * s);
        const bool camera_row =
            lane.kind == LaneCamera || lane.kind == LaneCuts || lane.kind == LaneOpticalDof;
        // Subtle horizontal section dividers centred symmetrically inside the
        // 4 px group gap (and 2 px sub-lane gap) so stacked groups align evenly.
        if (lane.first && !camera_row && top > kLanesY + 2.0f) {
            const float th = std::max(1.0f, std::round(s));
            const float sep_y = std::round(o.y + (top - 2.0f) * s);
            dl->AddRectFilled(ImVec2(o.x + 17 * s, sep_y), ImVec2(o.x + track_end * s, sep_y + th),
                              t::U32(ImVec4(t::border_default.x, t::border_default.y,
                                            t::border_default.z, t::border_default.w * .65f)));
        } else if (!lane.first && lane.uid != 0) {
            const float th = std::max(1.0f, std::round(s));
            const float sep_y = std::round(o.y + (top - 1.0f) * s);
            dl->AddRectFilled(ImVec2(o.x + 28 * s, sep_y),
                              ImVec2(o.x + (kTrackX - 6) * s, sep_y + th),
                              t::U32(ImVec4(t::border_default.x, t::border_default.y,
                                            t::border_default.z, t::border_default.w * .28f)));
        }
        dl->AddLine(screen(20.f, top + lane.h), screen(track_end, top + lane.h),
                    t::U32(t::border_default), s);
        const bool title = lane.first || camera_row;
        if (title && lane.kind == LaneCamera) {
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
            draw_anim_row_icon(dl, screen(28.f, top + lane.h * 0.5f), s, 0, t::U32(ic_col));
            const char* name = cameras.camera_count() <= 1 ? "Camera" : cameras.name(cameras.active);
            const std::string shown =
                k::FitText(name, kCamPillX1 - 44.f, k::Role::Body, "\xE2\x80\xA6");
            k::PaintText(dl, k::Role::Body, shown.c_str(),
                         screen(44.f, top + (lane.h - 16.0f) * .5f), 16, t::U32(ink));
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
                const bool collapsed = anim_.collapsed_uids.count(lane.uid) != 0;
                const bool row_hot = collapse_hover_uid == lane.uid;
                const float cy = top + lane.h * .5f;
                const ImU32 chev_col = t::U32(row_hot ? t::text_primary : t::text_muted);
                const ImVec2 cc = screen(22.0f, cy);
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
                float name_x = 30.0f;
                const scene_sandbox::Item* obj_item = scene ? scene->find(lane.uid) : nullptr;
                const bool is_hero = obj_item && obj_item->rig();
                if (ID3D11ShaderResourceView* thumb =
                        is_hero ? anim_item_thumbnail(d, obj_item) : nullptr) {
                    const float ts = std::min(18.0f, lane.h - 8.0f);
                    const ImVec2 t0 = screen(name_x, cy - ts * .5f);
                    const ImVec2 t1 = screen(name_x + ts, cy + ts * .5f);
                    dl->AddRectFilled(t0, t1, t::U32(t::bg_surface), 3.0f * s);
                    dl->AddImageRounded(reinterpret_cast<ImTextureID>(thumb), t0, t1, ImVec2(0, 0),
                                        ImVec2(1, 1), ImGui::GetColorU32(ImVec4(1, 1, 1, 1)),
                                        3.0f * s);
                    name_x += ts + 6.0f;
                } else {
                    const int icon_k = is_hero                        ? 2
                                       : (obj_item && obj_item->is_light) ? 3
                                                                          : 4;
                    draw_anim_row_icon(dl, screen(name_x + 7.f, cy), s, icon_k,
                                       t::U32(row_hot ? t::text_primary : t::text_muted));
                    name_x += 20.0f;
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
                const std::string shown = k::FitText(lane.label, std::max(18.0f, name_max - name_x),
                                                     k::Role::Body, "\xE2\x80\xA6");
                k::PaintText(dl, k::Role::Body, shown.c_str(),
                             screen(name_x, top + (lane.h - 16) * .5f), 16,
                             t::U32(row_hot ? t::text_primary : t::Rgb(0xD4D4D8)));
            } else if (lane.kind != LaneCamera) {
                const float cy = top + lane.h * .5f;
                const int icon_k = lane.kind == LaneCuts         ? 1
                                   : lane.kind == LaneOpticalDof ? 7
                                                                 : 6;
                draw_anim_row_icon(dl, screen(28.f, cy), s, icon_k, t::U32(t::text_muted));
                k::PaintText(dl, k::Role::Body, lane.label.c_str(),
                             screen(44.f, top + (lane.h - 16) * .5f), 16,
                             t::U32(t::Rgb(0xD4D4D8)));
            }
            if (lane.kind == LaneCuts) {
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
                const ImVec2 lo = screen(kCutPillX0, pill_y + 1),
                             hi = screen(kCutPillX1, pill_y + kCameraLane - 1);
                dl->AddRectFilled(lo, hi, t::U32(fill), 3 * s);
                dl->AddRect(ImVec2(lo.x + .5f * s, lo.y + .5f * s),
                            ImVec2(hi.x - .5f * s, hi.y - .5f * s), t::U32(edge), 2.5f * s, 0, s);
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
        } else if (lane.kind == LaneLayersHeader && lane.uid != 0) {
            const auto c_layers = char_layers(lane.uid);
            const bool ly_collapsed = layers_ui.collapsed_groups.count(lane.uid) != 0;
            const bool hdr_hot = hovered && lane_hit == &lane && mouse_x >= 20.0f && mouse_x < 96.0f;
            const bool plus_hot = hovered && lane_hit == &lane && mouse_x >= 96.0f && mouse_x <= 150.0f;
            const float cy = top + lane.h * 0.5f;
            dl->AddRectFilled(screen(20.0f, top), screen(track_end, top + lane.h),
                              t::U32(t::bg_field_soft));
            const ImVec2 cc = screen(29.0f, cy);
            const float cx = std::round(cc.x) + 0.5f, scy = std::round(cc.y) + 0.5f;
            const float arm = 2.4f * s, tip = 1.3f * s;
            ImVec2 pts[3];
            if (ly_collapsed) {
                pts[0] = ImVec2(cx - tip, scy - arm);
                pts[1] = ImVec2(cx + tip, scy);
                pts[2] = ImVec2(cx - tip, scy + arm);
            } else {
                pts[0] = ImVec2(cx - arm, scy - tip);
                pts[1] = ImVec2(cx, scy + tip);
                pts[2] = ImVec2(cx + arm, scy - tip);
            }
            dl->AddPolyline(pts, 3, t::U32(hdr_hot ? t::text_primary : t::text_muted),
                            ImDrawFlags_None, std::max(1.2f, 1.25f * s));
            char lbl[32];
            std::snprintf(lbl, sizeof(lbl), "Layers (%zu)", c_layers.size());
            k::PaintText(dl, k::Role::Small, lbl, screen(38.0f, top + (lane.h - 13.0f) * 0.5f),
                         13, t::U32(hdr_hot ? t::text_primary : t::text_muted));
            const bool can_add = c_layers.size() < anim_layers::kMaxLayersPerChar;
            const ImVec2 p0 = screen(96.0f, cy - 9.0f), p1 = screen(150.0f, cy + 9.0f);
            dl->AddRectFilled(p0, p1,
                              t::U32(plus_hot && can_add ? t::button_hover : t::bg_field),
                              4.0f * s);
            dl->AddRect(p0, p1,
                        t::U32(plus_hot && can_add ? t::text_muted : t::border_default),
                        4.0f * s, 0, s);
            const float pw = k::TextWidth("+ Layer", k::Role::Small);
            k::PaintText(dl, k::Role::Small, "+ Layer",
                         screen(96.0f + (54.0f - pw) * 0.5f, cy - 6.5f), 13,
                         t::U32(!can_add ? t::text_dim : plus_hot ? t::text_primary : t::text_hover));
            if (plus_hot) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                k::ShowTooltip(can_add ? "Add a new Additive animation layer"
                                       : "Maximum 8 layers per character");
            } else if (hdr_hot) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
        } else if (lane.kind == LaneLayer && lane.uid != 0 && lane.layer_id != 0) {
            const anim_layers::Layer* ly =
                layers_snap ? layers_snap->find_layer(lane.uid, lane.layer_id) : nullptr;
            if (ly) {
                const bool is_add = ly->mode == anim_layers::LayerMode::Additive;
                const bool any_solo = char_has_solo(ly->uid);
                const bool suppressed = ly->muted || (any_solo && !ly->solo);
                const float cy = top + lane.h * 0.5f;
                const bool row_hot = hovered && lane_hit == &lane && mouse_x >= 20.0f &&
                                     mouse_x < kRowLockX0 - 2.0f && anim_.drag == DragNone;
                if (ly->active) {
                    dl->AddRectFilled(screen(20.0f, top + 0.5f),
                                      screen(kTrackX - 1.0f, top + lane.h - 0.5f),
                                      t::U32(t::list_selected));
                    dl->AddRectFilled(screen(20.0f, top + 1.0f),
                                      screen(22.0f, top + lane.h - 1.0f),
                                      t::U32(is_add ? kLayerAccent : t::key_gold));
                } else if (row_hot) {
                    dl->AddRectFilled(screen(20.0f, top + 0.5f),
                                      screen(kTrackX - 1.0f, top + lane.h - 0.5f),
                                      t::U32(t::list_hover));
                }

                // Calm single-line Kara row: quiet status dot, layer name, right-aligned weight/status.
                const ImVec4 dot_col = suppressed ? t::icon_disabled
                                       : ly->active ? (is_add ? kLayerAccent : t::key_gold)
                                                    : t::text_dim;
                dl->AddCircleFilled(screen(30.0f, cy), 2.2f * s, t::U32(dot_col));

                const char* ly_name = ly->name.empty() ? "Layer" : ly->name.c_str();
                const std::string fitted =
                    k::FitText(ly_name, 62.0f, k::Role::Small, "\xE2\x80\xA6");
                k::PaintText(dl, k::Role::Small, fitted.c_str(),
                             screen(38.0f, top + (lane.h - 13.0f) * 0.5f), 13,
                             t::U32(suppressed ? t::text_dim
                                    : ly->active || row_hot ? t::text_primary
                                                            : t::text_hover));

                const bool w_drag = layers_ui.weight_dragging && layers_ui.weight_uid == ly->uid &&
                                    layers_ui.weight_layer_id == ly->layer_id;
                const bool w_hot = row_hot && mouse_x >= 100.0f && mouse_x <= 134.0f && !ly->muted;
                const float shown_w = std::clamp(w_drag ? layers_ui.weight_val : ly->weight, 0.0f, 1.0f);
                char meta[16];
                if (ly->muted)
                    std::snprintf(meta, sizeof(meta), "Muted");
                else if (ly->solo)
                    std::snprintf(meta, sizeof(meta), "Solo");
                else
                    std::snprintf(meta, sizeof(meta), "%.0f%%", double(shown_w * 100.0f));
                const float mw = k::TextWidth(meta, k::Role::Small);
                k::PaintText(dl, k::Role::Small, meta,
                             screen(134.0f - mw, top + (lane.h - 12.0f) * 0.5f), 12,
                             t::U32(ly->muted ? t::text_dim
                                    : ly->solo ? t::key_gold
                                    : (w_hot || w_drag) ? t::text_primary
                                                        : t::text_muted));

                if (w_hot || w_drag) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    if (!w_drag)
                        k::ShowTooltip("Drag to adjust layer weight (full layer settings live in the Rig drawer).");
                } else if (row_hot) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    const std::size_t mi = std::min<std::size_t>(
                        std::size_t(ly->mask), std::size_t(anim_layers::LayerMask::Count) - 1);
                    char tip[160];
                    std::snprintf(tip, sizeof(tip),
                                  "%s (%s \xC2\xB7 %s \xC2\xB7 %.0f%%)\nClick to edit in Rig; right-click for layer actions.",
                                  ly_name, is_add ? "Additive" : "Override",
                                  anim_layers::kMaskLabels[mi], double(shown_w * 100.0f));
                    k::ShowTooltip(tip);
                }
            }
        } else if (!lane.label.empty()) {
            const bool is_pose_row = lane.kind == LanePose && lane.uid != 0;
            const bool has_ly = is_pose_row && layers_snap && layers_snap->has_layers(lane.uid);
            const bool base_active = has_ly && layers_snap->active_layer(lane.uid) == nullptr;
            if (base_active) {
                dl->AddRectFilled(screen(20.0f, top + 0.5f),
                                  screen(kTrackX - 1.0f, top + lane.h - 0.5f),
                                  t::U32(ImVec4(t::key_gold.x, t::key_gold.y, t::key_gold.z, 0.10f)));
                dl->AddRectFilled(screen(20.0f, top + 1.0f),
                                  screen(23.0f, top + lane.h - 1.0f), t::U32(t::key_gold));
            }
            const bool pose_hot = is_pose_row && hovered && lane_hit == &lane &&
                                  mouse_x >= 20.0f && mouse_x < kRowLockX0 - 2.0f;
            k::PaintText(dl, k::Role::Body, lane.label.c_str(),
                         screen(44.0f, top + (lane.h - 16) * .5f), 16,
                         t::U32(base_active || (has_ly && pose_hot) ? t::text_primary : t::text_muted));
            if (is_pose_row && !has_ly) {
                const bool add_hot = pose_hot && mouse_x >= 84.0f && mouse_x <= 135.0f;
                const float cy = top + lane.h * 0.5f;
                if (pose_hot) {
                    const ImVec2 p0 = screen(84.0f, cy - 8.0f), p1 = screen(135.0f, cy + 8.0f);
                    dl->AddRectFilled(p0, p1,
                                      t::U32(add_hot ? t::button_hover : t::bg_field), 3.0f * s);
                    dl->AddRect(p0, p1,
                                t::U32(add_hot ? t::text_muted : t::border_default), 3.0f * s, 0, s);
                    const float tw = k::TextWidth("+ Layer", k::Role::Small);
                    k::PaintText(dl, k::Role::Small, "+ Layer",
                                 screen(84.0f + (51.0f - tw) * 0.5f, cy - 6.5f), 13,
                                 t::U32(add_hot ? t::text_primary : t::text_hover));
                    if (add_hot) {
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        k::ShowTooltip("Add an Animation Layer on this character");
                    }
                } else {
                    const float pw = k::TextWidth("+", k::Role::Small);
                    k::PaintText(dl, k::Role::Small, "+",
                                 screen(128.0f - pw * 0.5f, cy - 6.5f), 13, t::U32(t::text_dim));
                }
            } else if (has_ly && pose_hot) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                k::ShowTooltip("Click to edit Base pose");
            }
        }
        if (lane.kind != LaneLayersHeader) {
            const bool rlocked = lane_is_locked(lane);
            const bool lhov = lock_btn_lane == &lane;
            const bool rhot = lane_hit == &lane;
            const ImVec2 lc = screen((kRowLockX0 + kRowLockX1) * 0.5f, top + lane.h * 0.5f);
            const ImU32 lcol = t::U32(lhov     ? t::text_primary
                                      : rlocked ? t::text_muted
                                      : rhot    ? t::text_muted
                                                : t::Rgb(0x6C6C73));
            draw_anim_padlock(dl, lc, s, rlocked, lcol);
            if (lhov)
                k::ShowTooltip(rlocked ? "Unlock this row" : "Lock this row");
        }
    }
    dl->PopClipRect();

    dl->PushClipRect(screen(kTrackX, kLanesY), screen(track_end, lanes_bottom), true);
    if (show_loop_range) {
        const ImU32 veil_col = ImGui::GetColorU32(ImVec4(0, 0, 0, .14f));
        const ImU32 line_col = rail_theme::U32(93, 93, 93, 180);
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
            const ImVec2 lo = screen(x0, top + 2), hi = screen(x1, top + lane_h - 2);
            const bool edited = cut.cam_id == cameras.active;
            const char* name = cameras.name(cut.cam_id);
            const bool blend_drag = anim_.drag == DragCutBlend && anim_.drag_index == int(i);
            const double blend_authored =
                blend_drag ? double(anim_.cut_blend_draft)
                           : (timing ? double(timing->blends[i].blend) : 0.0);
            const double blend_shown =
                blend_drag ? blend_authored : (timing ? double(timing->blends[i].effective) : 0.0);
            const float xb = blend_shown > 0 ? std::min(x1, x_of(start + blend_shown)) : x0;
            auto paint_wedge = [&] {
                if (blend_shown <= 0 || xb <= x0)
                    return;
                const float bx = screen(xb, top).x;
                dl->PushClipRect(lo, hi, true);
                dl->AddTriangleFilled(ImVec2(lo.x, lo.y), ImVec2(bx, lo.y), ImVec2(lo.x, hi.y),
                                      t::U32(t::Mix(t::bg_field, cut_color(blend_source(i)), .62f)));
                const ImVec4 edge = t::text_primary;
                dl->AddLine(ImVec2(lo.x, hi.y), ImVec2(bx, lo.y),
                            t::U32(ImVec4(edge.x, edge.y, edge.z, .55f)), s);
                dl->PopClipRect();
                ++anim_.cut_blend_wedges_drawn;
            };
            if (expanded_cards) {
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
                                            rail_theme::U32(255, 255, 255, 255), 2.5f * s);
                        ++anim_.cut_thumbs_drawn;
                    } else {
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
                dl->AddRect(ImVec2(lo.x + .5f, lo.y + .5f), ImVec2(hi.x - .5f, hi.y - .5f),
                            t::U32(selected     ? t::text_primary
                                   : active_cut ? t::accent_default
                                   : edited     ? t::Mix(tint, t::text_primary, .35f)
                                                : t::Mix(t::border_default, tint, .45f)),
                            4 * s, 0, selected || active_cut ? 1.5f * s : s);
                if (over || dragging) {
                    const ImU32 grip = t::U32(t::Mix(tint, t::text_primary, .6f));
                    const float gy0 = lo.y + 8 * s, gy1 = hi.y - 8 * s;
                    dl->AddLine(ImVec2(lo.x + 3 * s, gy0), ImVec2(lo.x + 3 * s, gy1), grip, 1.5f * s);
                    dl->AddLine(ImVec2(hi.x - 3 * s, gy0), ImVec2(hi.x - 3 * s, gy1), grip, 1.5f * s);
                }
                ++anim_.cut_cards_drawn;
            } else {
                dl->AddRectFilled(lo, hi,
                                  t::U32(t::Mix(t::bg_field, tint, selected ? .62f
                                                                   : over   ? .5f
                                                                            : .38f)),
                                  3 * s);
                paint_wedge();
                dl->AddRect(ImVec2(lo.x + .5f, lo.y + .5f), ImVec2(hi.x - .5f, hi.y - .5f),
                            t::U32(selected ? t::text_primary
                                   : edited ? t::Mix(tint, t::text_primary, .45f)
                                            : t::Mix(t::border_default, tint, .8f)),
                            3 * s, 0, selected || edited ? 1.5f * s : s);
                if (over || dragging) {
                    const ImU32 grip = t::U32(t::Mix(tint, t::text_primary, .6f));
                    const float gy0 = lo.y + 3 * s, gy1 = hi.y - 3 * s;
                    dl->AddLine(ImVec2(lo.x + 3 * s, gy0), ImVec2(lo.x + 3 * s, gy1), grip, 1.5f * s);
                    dl->AddLine(ImVec2(hi.x - 3 * s, gy0), ImVec2(hi.x - 3 * s, gy1), grip, 1.5f * s);
                }
                const float tx0 = std::max({x0 + 6, xb + 4, kTrackX + 2}), tx1 = x1 - 6;
                if (tx1 - tx0 >= k::TextWidth(name, k::Role::Small)) {
                    dl->PushClipRect(screen(tx0, top), screen(tx1, top + kCameraLane), true);
                    k::PaintText(dl, k::Role::Small, name,
                                 screen(tx0, top + (kCameraLane - 14.0f) * .5f), 14,
                                 t::U32(t::text_primary));
                    dl->PopClipRect();
                }
            }
            if (timing && blend_editable && x1 - x0 >= kCutBlendHandleMin &&
                (over || selected || blend_drag)) {
                const float hx = std::clamp(blend_shown > 0 || blend_drag
                                                ? std::min(x1, x_of(start + blend_authored))
                                                : x0,
                                            x0 + 10.0f, x1 - 10.0f);
                const ImVec2 c = screen(hx, top + 6);
                const float r = 3.5f * s;
                const bool hot = blend_drag || (over && hit_edge == 2);
                const ImVec4 fill = hot                  ? t::accent_hover
                                    : blend_authored > 0 ? t::text_primary
                                                         : t::text_muted;
                const ImVec2 q0(c.x, c.y - r), q1(c.x + r, c.y), q2(c.x, c.y + r),
                    q3(c.x - r, c.y);
                dl->AddQuadFilled(q0, q1, q2, q3, t::U32(fill));
                dl->AddQuad(q0, q1, q2, q3, t::U32(t::bg_window), 1.0f);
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
    if (anim_.cuts_expanded && lock_on && cuts_published && cut_count > anim_.cuts_seen) {
        const int at = cameras.cut_at(now);
        if (at >= 0)
            cut_thumbs::request(cut_thumbs::key_of(cameras.cuts[std::size_t(at)].cam_id,
                                                   double(cameras.cuts[std::size_t(at)].start)));
    }
    anim_.cuts_seen = cut_count;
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
    anim_.camera_diamonds_drawn = 0;
    anim_.rects[20] = ImVec4();
    if (graph) {
        const Lane& camera = lanes.front();
        const float top = lane_top(camera);
        dl->PushClipRect(screen(kTrackX, kLanesY), screen(track_end, lanes_bottom), false);
        const auto& keys = graph->graph_keys();
        const bool pointer_free = hovered && anim_.drag == DragNone &&
                                  !ImGui::IsPopupOpen("##anim-menu");
        int active_cam = -1;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            const bool dragging = anim_.drag == DragCameraKey && anim_.drag_index == int(i);
            const double time =
                dragging ? anim_.camera_draft : held_time(4, int(i), keys[i].time);
            if (!dragging && time <= now + 0.02)
                active_cam = int(i);
        }
        const float up = bar_lane_h - 32.0f;
        const float chip_h = std::clamp(18.0f + up * 0.20f, 16.0f, 24.0f);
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
            const float num_w = k::TextWidth(ch.label, k::Role::Small);
            const float base_w = std::max(chip_h, num_w + 8.0f);
            ch.w = ch.is_now ? (base_w + 18.0f) : base_w;
            ch.placed_x = x;
            chips.push_back(ch);
        }
        if (!chips.empty()) {
            const std::size_t n = chips.size();
            std::vector<float> raw_x(n), widths(n), weights(n), placed(n);
            for (std::size_t i = 0; i < n; ++i) {
                raw_x[i] = chips[i].raw_x;
                widths[i] = chips[i].w;
                weights[i] = chips[i].dragging ? 60.0f : (chips[i].is_now ? 4.0f : 1.0f);
            }
            k::SolvePavaChips(raw_x.data(), widths.data(), weights.data(), placed.data(), n);
            for (std::size_t i = 0; i < n; ++i)
                chips[i].placed_x = placed[i];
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
            if (std::abs(ch.placed_x - ch.raw_x) > 3.0f && ch.raw_x >= kTrackX &&
                ch.raw_x <= track_end) {
                dl->AddLine(screen(ch.raw_x, top + camera.h - 4.0f),
                            screen(ch.raw_x, top + camera.h), rail_theme::U32(138, 138, 146, 200), s);
            }
            const float x0 = ch.placed_x - ch.w * 0.5f;
            const float x1 = ch.placed_x + ch.w * 0.5f;
            const float y0 = cy - chip_h * 0.5f;
            const float y1 = cy + chip_h * 0.5f;
            const ImVec2 lo = screen(x0, y0);
            const ImVec2 hi = screen(x1, y1);
            const float rad = 4.0f * s;
            if (ch.is_now) {
                dl->AddRectFilled(lo, hi, t::U32(t::text_primary), rad);
                if (chosen)
                    dl->AddRect(ImVec2(lo.x - s, lo.y - s), ImVec2(hi.x + s, hi.y + s),
                                t::U32(t::key_gold), rad + s, 0, 1.25f * s);
                const ImU32 dark = rail_theme::U32(23, 23, 26, 255);
                const float icon_x = x0 + 9.5f;
                draw_anim_cam_chip_icon(dl, screen(icon_x, cy), s, dark);
                const float num_w = k::TextWidth(ch.label, k::Role::Small);
                const float num_x = x0 + 18.0f + ((ch.w - 18.0f) - num_w) * 0.5f;
                k::PaintText(dl, k::Role::Small, ch.label,
                             screen(num_x, cy - 7.0f), 14, dark);
            } else {
                const ImU32 bg = t::U32(ch.dragging ? t::button_hover
                                        : hot       ? t::bg_rail_hover
                                                    : t::bg_field_soft);
                const ImU32 bd = t::U32(chosen || ch.dragging ? t::text_primary
                                        : hot                 ? t::text_muted
                                                              : t::border_chip);
                dl->AddRectFilled(lo, hi, bg, rad);
                dl->AddRect(lo, hi, bd, rad, 0, (chosen || ch.dragging) ? 1.25f * s : s);
                const float num_w = k::TextWidth(ch.label, k::Role::Small);
                k::PaintText(dl, k::Role::Small, ch.label,
                             screen(ch.placed_x - num_w * 0.5f, cy - 7.0f), 14,
                             t::U32(chosen || hot || ch.dragging ? t::text_primary
                                                                 : t::pin_kill));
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
                const ImU32 wave_col = rail_theme::U32(245, 166, 76, 130);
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
            const ImU32 shake_fill = rail_theme::U32(245, 158, 66, 240);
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
    struct LaneSpan {
        float x0, x1, solo0, solo1;
        bool inner_l, inner_r;
    };
    auto draw_crossfade_band = [&](float bx0, float bx1, float top, float bottom, float c_inset,
                                   ImU32 fill, ImU32 rim, bool draw_rim, ImU32 ink) {
        dl->AddRectFilled(screen(bx0, top), screen(bx1, bottom), fill);
        if (draw_rim) {
            dl->AddLine(screen(bx0, top), screen(bx1, top), rim, s);
            dl->AddLine(screen(bx0, bottom), screen(bx1, bottom), rim, s);
        }
        constexpr int kSteps = 24;
        ImVec2 out_curve[kSteps + 1], in_curve[kSteps + 1];
        const float span_y = std::max(1.0f, (bottom - c_inset) - (top + c_inset));
        for (int step = 0; step <= kSteps; ++step) {
            const float u = float(step) / kSteps;
            const float w = anim::ease(anim::Easing::Smooth, u);
            const float x = bx0 + (bx1 - bx0) * u;
            out_curve[step] = screen(x, top + c_inset + span_y * w);
            in_curve[step] = screen(x, bottom - c_inset - span_y * w);
        }
        dl->AddPolyline(out_curve, kSteps + 1, ink, ImDrawFlags_None, 1.25f * s);
        dl->AddPolyline(in_curve, kSteps + 1, ink, ImDrawFlags_None, 1.25f * s);
    };
    auto draw_merged_rims = [&](const std::vector<std::size_t>& order,
                                const std::vector<LaneSpan>& spans, float top, float bottom,
                                ImU32 rim) {
        for (std::size_t at = 0; at < order.size();) {
            float rx0 = spans[order[at]].x0, rx1 = spans[order[at]].x1;
            std::size_t next = at + 1;
            while (next < order.size() && spans[order[next]].x0 < rx1) {
                rx1 = std::max(rx1, spans[order[next]].x1);
                ++next;
            }
            dl->AddRect(screen(rx0, top), screen(rx1, bottom), rim, 4 * s, 0, s);
            at = next;
        }
    };
    auto draw_trim_grips = [&](const LaneSpan& sp, float top, float bottom, float pad_y, bool hot,
                               bool dragged, int drag_left, int drag_right, int drag_move,
                               ImU32 hot_ink, ImU32 rest_ink, int* counter) {
        for (int side : {-1, 1}) {
            const bool inner = side < 0 ? sp.inner_l : sp.inner_r;
            const bool edge_hot =
                (hot && hit_edge == side) ||
                (dragged && anim_.drag == (side < 0 ? drag_left : drag_right));
            if ((inner && !edge_hot) || (dragged && anim_.drag == drag_move))
                continue;
            const float gx = side < 0 ? sp.x0 + 2.5f : sp.x1 - 4.5f;
            dl->AddRectFilled(screen(gx, top + pad_y), screen(gx + 2, bottom - pad_y),
                              edge_hot ? hot_ink : rest_ink, 1 * s);
            if (counter)
                ++(*counter);
        }
    };
    anim_.trims_drawn = 0;
    anim_.crossfades_drawn = 0;
    anim_.overlap_rect = ImVec4();
    if (timeline) {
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
        const ImU32 band_fill = rail_theme::U32(58, 58, 65, 255);
        const ImU32 band_rim = rail_theme::U32(93, 93, 93, 255);
        const ImU32 curve_ink = rail_theme::U32(230, 230, 234, 204);
        const ImU32 handle_ink = rail_theme::U32(255, 255, 255, 240);
        for (const Lane& lane : lanes) {
            if (lane.kind != LaneClip)
                continue;
            const float clip_pad_y = std::clamp((lane.h - 22.0f) * 0.5f, 3.0f, 7.0f);
            const float top = lane_top(lane) + clip_pad_y,
                        bottom = lane_top(lane) + lane.h - clip_pad_y;
            if (bottom < kLanesY || top > lanes_bottom)
                continue;
            const auto pairs = strip_overlaps(shown, lane.uid);
            std::vector<LaneSpan> spans(shown.size());
            for (std::size_t i = 0; i < shown.size(); ++i) {
                if (shown[i].uid != lane.uid)
                    continue;
                LaneSpan& span = spans[i];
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
            static constexpr ImVec4 kKaraMC[8]{
                t::Rgb(0x42C572), t::Rgb(0x38B2B8), t::Rgb(0x4C8DF6), t::Rgb(0x9B7BF4),
                t::Rgb(0xEA6A8F), t::Rgb(0xE8705A), t::Rgb(0xF5A64C), t::Rgb(0xD9BF4C)};
            const ImVec4 kMixBase = t::Rgb(0x1A1A1D);
            for (std::size_t i = 0; i < shown.size(); ++i) {
                if (shown[i].uid != lane.uid)
                    continue;
                const LaneSpan& span = spans[i];
                if (span.solo1 - span.solo0 < 0.5f)
                    continue;
                const bool chosen_strip = is_selected(1, int(i));
                const bool hot = pointer_free && hit_kind == 1 && hit_index == int(i);
                const std::uint64_t tkey = (std::uint64_t(shown[i].uid) << 32) | std::uint64_t(i);
                int sw_i = 0;
                if (auto it = d.anim_clip_tint.find(tkey); it != d.anim_clip_tint.end())
                    sw_i = std::clamp(it->second, 0, 8);
                ImVec4 fill = sw_i == 0 ? t::Rgb(0x29292D)
                                        : t::Mix(kMixBase, kKaraMC[sw_i - 1], 0.24f);
                if (chosen_strip)
                    fill = t::Mix(fill, t::text_primary, 0.10f);
                else if (hot)
                    fill = t::Mix(fill, t::text_primary, 0.06f);
                ImDrawFlags corners = ImDrawFlags_RoundCornersNone;
                if (!span.inner_l)
                    corners |= ImDrawFlags_RoundCornersLeft;
                if (!span.inner_r)
                    corners |= ImDrawFlags_RoundCornersRight;
                dl->AddRectFilled(screen(span.solo0, top), screen(span.solo1, bottom),
                                  t::U32(fill), 4 * s, corners);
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
                                        rail_theme::U32(255, 255, 255, 43), s);
                    }
                    dl->PopClipRect();
                }
            }
            for (const auto& overlap : pairs) {
                const float bx0 = x_of(overlap.start), bx1 = x_of(overlap.end);
                if (bx1 - bx0 < 0.5f)
                    continue;
                draw_crossfade_band(bx0, bx1, top, bottom, 2.5f, band_fill, band_rim, true,
                                    curve_ink);
                ++anim_.crossfades_drawn;
                if (anim_.overlap_rect.z <= anim_.overlap_rect.x) {
                    const ImVec2 lo = screen(bx0, top), hi = screen(bx1, bottom);
                    anim_.overlap_rect = ImVec4(lo.x, lo.y, hi.x, hi.y);
                }
                if (pointer_free && lane_hit == &lane && mouse_x >= bx0 && mouse_x <= bx1 &&
                    !(hit_kind == 1 && hit_edge != 0)) {
                    char tip[40];
                    std::snprintf(tip, sizeof(tip), "Crossfade %.2f s",
                                  double(overlap.end - overlap.start));
                    k::ShowTooltip(tip);
                }
            }
            {
                std::vector<std::size_t> order;
                for (std::size_t i = 0; i < shown.size(); ++i)
                    if (shown[i].uid == lane.uid && spans[i].x1 - spans[i].x0 >= 0.5f)
                        order.push_back(i);
                std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
                    return shown[a].start < shown[b].start;
                });
                draw_merged_rims(order, spans, top, bottom, t::U32(t::Rgb(0x46464D, 0.90f)));
                for (std::size_t i = 0; i < shown.size(); ++i) {
                    if (shown[i].uid != lane.uid)
                        continue;
                    const LaneSpan& span = spans[i];
                    if (span.solo1 - span.solo0 < 0.5f)
                        continue;
                    const std::uint64_t tkey =
                        (std::uint64_t(shown[i].uid) << 32) | std::uint64_t(i);
                    int sw_i = 0;
                    if (auto it = d.anim_clip_tint.find(tkey); it != d.anim_clip_tint.end())
                        sw_i = std::clamp(it->second, 0, 8);
                    if (sw_i > 0 && !is_selected(1, int(i))) {
                        const ImVec4 border_c = t::Mix(kMixBase, kKaraMC[sw_i - 1], 0.58f);
                        ImDrawFlags corners = ImDrawFlags_RoundCornersNone;
                        if (!span.inner_l)
                            corners |= ImDrawFlags_RoundCornersLeft;
                        if (!span.inner_r)
                            corners |= ImDrawFlags_RoundCornersRight;
                        dl->AddRect(screen(span.solo0, top), screen(span.solo1, bottom),
                                    t::U32(border_c), 4 * s, corners, s);
                    }
                }
                for (std::size_t i = 0; i < shown.size(); ++i) {
                    if (shown[i].uid != lane.uid || !is_selected(1, int(i)))
                        continue;
                    const LaneSpan& span = spans[i];
                    dl->AddRect(screen(span.x0, top), screen(span.x1, bottom),
                                t::U32(t::text_primary), 4 * s, 0, 1.25f * s);
                }
            }
            for (std::size_t i = 0; i < shown.size(); ++i) {
                if (shown[i].uid != lane.uid)
                    continue;
                const bool chosen_strip = is_selected(1, int(i));
                const bool hot = pointer_free && hit_kind == 1 && hit_index == int(i);
                const bool dragged = strip_drag && anim_.drag_index == int(i);
                if ((!chosen_strip && !hot && !dragged) ||
                    (anim_.drag == DragGroupMove && chosen_strip))
                    continue;
                draw_trim_grips(spans[i], top, bottom, 5.f, hot, dragged, DragStripLeft,
                                DragStripRight, DragStripMove, handle_ink,
                                t::U32(t::Rgb(0xf3f6ff, .55f)), &anim_.trims_drawn);
            }
            for (std::size_t i = 0; i < shown.size(); ++i) {
                if (shown[i].uid != lane.uid)
                    continue;
                const LaneSpan& span = spans[i];
                const float x0 = std::max(span.solo0, kTrackX);
                const float x1 = span.solo1 - 4;
                if (x1 - x0 < 24)
                    continue;
                std::string name = clip_label(scene.get(), shown[i].uid, shown[i].clip_id);
                if (std::abs(double(shown[i].speed) - 1.0) > 0.004) {
                    char spb[20];
                    std::snprintf(spb, sizeof(spb), "  %.2fx", double(shown[i].speed));
                    name += spb;
                }
                const std::uint64_t tkey =
                    (std::uint64_t(shown[i].uid) << 32) | std::uint64_t(i);
                int sw_i = 0;
                if (auto it = d.anim_clip_tint.find(tkey); it != d.anim_clip_tint.end())
                    sw_i = std::clamp(it->second, 0, 8);
                const ImVec4 txt_col = sw_i == 0 ? t::Rgb(0xD4D4D8)
                                                 : t::Mix(t::text_primary, kKaraMC[sw_i - 1], 0.22f);
                const bool seamless =
                    x1 - x0 >= 44 && sr::clip_seamless_state(shown[i].clip_id) == 1;
                dl->PushClipRect(screen(x0, top), screen(seamless ? x1 - 16 : x1, bottom), true);
                k::PaintText(dl, k::Role::Body, name.c_str(),
                             screen(x0 + 9, top + (bottom - top - 15.f) * 0.5f), 15,
                             t::U32(txt_col));
                dl->PopClipRect();
                if (seamless)
                    k::PaintInfinity(dl, screen(x1 - 8, top + 10), 11 * s,
                                     t::U32(t::Rgb(0xe8c879, .85f)), 1.2f * s);
            }
        }
        dl->PushClipRect(screen(kTrackX - kDiamond - 1, kLanesY), screen(track_end + kDiamond + 1, lanes_bottom),
                         false);
        auto diamond = [&](float x, float cy, bool chosen_key, anim::Easing easing) {
            const ImVec2 c = screen(x, cy);
            const float r = kDiamond * s;
            const ImVec2 pts[4]{ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r),
                                ImVec2(c.x - r, c.y)};
            const ImU32 fill = chosen_key ? t::U32(t::text_primary) : accent;
            const ImU32 rim_col = rail_theme::U32(15, 16, 18, 255);
            if (easing == anim::Easing::Step) {
                dl->AddRectFilled(ImVec2(c.x - r * .8f, c.y - r * .8f),
                                  ImVec2(c.x + r * .8f, c.y + r * .8f), fill, s);
                dl->AddRect(ImVec2(c.x - r * .8f, c.y - r * .8f),
                            ImVec2(c.x + r * .8f, c.y + r * .8f), rim_col, s, 0, 1.5f * s);
            } else {
                dl->AddConvexPolyFilled(pts, 4, fill);
                dl->AddPolyline(pts, 4, rim_col, ImDrawFlags_Closed, 1.5f * s);
            }
        };
        auto draw_key_diamonds = [&](const auto& keys, int lane_kind, int sel_kind, int drag_kind) {
            for (std::size_t i = 0; i < keys.size(); ++i) {
                const auto& key = keys[i];
                for (const Lane& lane : lanes)
                    if (lane.kind == lane_kind && lane.uid == key.uid) {
                        const bool chosen_key = is_selected(sel_kind, int(i));
                        const bool dragging = anim_.drag == drag_kind && anim_.drag_index == int(i);
                        const bool group_drag = anim_.drag == DragGroupMove && chosen_key;
                        const double kt = dragging ? double(anim_.draft_time)
                                          : group_drag
                                              ? std::clamp(double(key.time) + anim_.group_delta, 0.0,
                                                           double(anim::kDurationMax))
                                              : held_time(sel_kind, int(i), double(key.time));
                        diamond(x_of(kt), lane_top(lane) + lane.h * .5f, chosen_key, key.easing);
                    }
            }
        };
        if (dense_snap && !dense_snap->streams.empty()) {
            for (const Lane& lane : lanes) {
                if (lane.kind != LanePose || !lane.uid)
                    continue;
                const auto* ds = dense_snap->find(lane.uid);
                if (!ds)
                    continue;
                const float top = lane_top(lane) + 3.0f;
                const float bot = lane_top(lane) + lane.h - 3.0f;
                if (bot < kLanesY || top > lanes_bottom)
                    continue;
                const bool dragging =
                    anim_.drag == DragDenseMove && anim_.drag_index == int(ds->uid);
                const double ds_start = dragging ? anim_.draft_time : double(ds->start_s);
                const double ds_dur = std::max(0.25, double(ds->duration_s));
                const float x0 = std::max(kTrackX, x_of(ds_start));
                const float x1 = std::min(track_end, x_of(ds_start + ds_dur));
                if (x1 - x0 < 2.0f)
                    continue;
                const bool chosen_ds = is_selected(14, int(ds->uid));
                const bool hot_ds =
                    pointer_free && hit_kind == 14 && hit_index == int(ds->uid);
                const ImVec2 lo = screen(x0, top);
                const ImVec2 hi = screen(x1, bot);
                const ImVec4 tint = t::accent_default;
                const ImVec4 fill = t::Mix(t::bg_field, tint,
                                           chosen_ds ? 0.34f : hot_ds ? 0.26f : 0.18f);
                dl->AddRectFilled(lo, hi, t::U32(fill), 4.0f * s);
                const float inset = std::min(4.0f * s, (hi.x - lo.x) * 0.25f);
                dl->AddRectFilled(ImVec2(lo.x + inset, lo.y + 1.0f * s),
                                  ImVec2(hi.x - inset, lo.y + 2.5f * s),
                                  t::U32(ImVec4(tint.x, tint.y, tint.z, 0.92f)));
                dl->AddRect(lo, hi,
                            t::U32(chosen_ds ? t::text_primary
                                             : t::Mix(t::border_default, tint, 0.55f)),
                            4.0f * s, 0, chosen_ds ? 1.5f * s : s);
                if (x1 - x0 >= 48.0f) {
                    char dlbl[48];
                    std::snprintf(dlbl, sizeof(dlbl), "Live take \xC2\xB7 %.1fs",
                                  double(ds->duration_s));
                    dl->PushClipRect(lo, hi, true);
                    k::PaintText(dl, k::Role::Small, dlbl,
                                 screen(x0 + 8.0f, top + (bot - top - 14.0f) * 0.5f), 14,
                                 t::U32(chosen_ds ? t::text_primary : t::Rgb(0xD4D4D8)));
                    dl->PopClipRect();
                }
                if (hot_ds && !dragging) {
                    char dtip[112];
                    std::snprintf(dtip, sizeof(dtip),
                                  "Live take \xC2\xB7 %.2f-%.2f s (%zu bones, %.0f fps)\n"
                                  "Drag to move \xC2\xB7 Delete to remove",
                                  ds_start, ds_start + double(ds->duration_s),
                                  ds->bone_hashes.size(), double(ds->fps));
                    k::ShowTooltip(dtip);
                }
            }
        }
        draw_key_diamonds(timeline->poses, LanePose, 2, DragPoseKey);
        draw_key_diamonds(timeline->moves, LaneMove, 3, DragMoveKey);
        dl->PopClipRect();
    }
    if (odof_keys.count > 0) {
        dl->PushClipRect(screen(kTrackX - kDiamond - 1, kLanesY),
                         screen(track_end + kDiamond + 1, lanes_bottom), false);
        for (const Lane& lane : lanes) {
            if (lane.kind != LaneOpticalDof)
                continue;
            const float top = lane_top(lane);
            const float bot = top + lane.h;
            if (bot < kLanesY || top > lanes_bottom)
                continue;
            const float cy = top + lane.h * 0.5f;
            const ImU32 rim_col = rail_theme::U32(15, 16, 18, 255);
            if (odof_keys.count >= 2) {
                float x_min = 1e9f, x_max = -1e9f;
                for (std::uint32_t i = 0; i < odof_keys.count; ++i) {
                    const bool dragging = anim_.drag == DragDofKey && anim_.drag_index == int(i);
                    const double kt =
                        dragging ? double(anim_.draft_time)
                                 : held_time(15, int(i), double(odof_keys.keys[i].time_s));
                    const float kx = x_of(kt);
                    x_min = std::min(x_min, kx);
                    x_max = std::max(x_max, kx);
                }
                if (x_max > x_min) {
                    const ImVec4 line_col(t::key_gold.x, t::key_gold.y, t::key_gold.z, 0.35f);
                    dl->AddLine(screen(std::max(kTrackX, x_min), cy),
                                screen(std::min(track_end, x_max), cy), t::U32(line_col),
                                1.5f * s);
                }
            }
            static const char* const kDofEaseTip[5]{"Smooth", "Linear", "Ease in", "Ease out",
                                                    "Hold"};
            for (std::uint32_t i = 0; i < odof_keys.count; ++i) {
                const auto& kf = odof_keys.keys[i];
                const bool chosen_key = is_selected(15, int(i));
                const bool dragging = anim_.drag == DragDofKey && anim_.drag_index == int(i);
                const double kt = dragging ? double(anim_.draft_time)
                                           : held_time(15, int(i), double(kf.time_s));
                const float kx = x_of(kt);
                if (kx < kTrackX - kDiamond || kx > track_end + kDiamond)
                    continue;
                const ImVec2 c = screen(kx, cy);
                const float r = (chosen_key || dragging ? kDiamond + 0.8f : kDiamond) * s;
                const ImU32 fill =
                    (chosen_key || dragging) ? t::U32(t::text_primary) : t::U32(t::key_gold);
                if (kf.easing == ::optical_dof::kEaseHold) {
                    dl->AddRectFilled(ImVec2(c.x - r * 0.8f, c.y - r * 0.8f),
                                      ImVec2(c.x + r * 0.8f, c.y + r * 0.8f), fill, s);
                    dl->AddRect(ImVec2(c.x - r * 0.8f, c.y - r * 0.8f),
                                ImVec2(c.x + r * 0.8f, c.y + r * 0.8f), rim_col, s, 0, 1.5f * s);
                } else {
                    const ImVec2 pts[4]{ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y),
                                        ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y)};
                    dl->AddConvexPolyFilled(pts, 4, fill);
                    dl->AddPolyline(pts, 4, rim_col, ImDrawFlags_Closed, 1.5f * s);
                }
                const bool dof_pointer_free =
                    hovered && anim_.drag == DragNone && anim_.pan_button < 0 &&
                    !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
                if (dof_pointer_free && !dragging && hit_kind == 15 && hit_index == int(i)) {
                    const char* ename =
                        kDofEaseTip[kf.easing < ::optical_dof::kEaseCount ? kf.easing : 0];
                    char dtip[160];
                    std::snprintf(
                        dtip, sizeof(dtip),
                        "Optical DOF \xC2\xB7 %.2f s\nFocus %.0f in \xC2\xB7 f/%.1f \xC2\xB7 %.0f mm \xC2\xB7 %.0f px\n%s \xC2\xB7 Drag to move \xC2\xB7 Right-click for easing",
                        kt, double(kf.focus_distance), double(kf.aperture_fstop),
                        double(kf.focal_length_mm), double(kf.max_coc_px), ename);
                    k::ShowTooltip(dtip);
                }
            }
        }
        dl->PopClipRect();
    }
    if (layers_snap && !layers_snap->layers.empty()) {
        dl->PushClipRect(screen(kTrackX, kLanesY), screen(track_end, lanes_bottom), true);
        for (const Lane& lane : lanes) {
            if (lane.kind != LaneLayer || !lane.uid || !lane.layer_id)
                continue;
            const float top = lane_top(lane);
            const float bot = top + lane.h;
            if (bot < kLanesY || top > lanes_bottom)
                continue;
            const anim_layers::Layer* ly = layers_snap->find_layer(lane.uid, lane.layer_id);
            if (!ly)
                continue;
            const bool any_solo = char_has_solo(ly->uid);
            const bool suppressed = ly->muted || (any_solo && !ly->solo);
            const ImVec4 pose_col = suppressed ? t::Rgb(0x6C6C73) : t::key_gold;
            if (ly->active) {
                dl->AddRectFilled(screen(kTrackX, top + 0.5f), screen(track_end, bot - 0.5f),
                                  t::U32(ImVec4(kLayerAccent.x, kLayerAccent.y, kLayerAccent.z, 0.04f)));
            }
            // Calm pose keyframe diamonds only (matching Base & Move; weight curves belong in Curves/Rig).
            const float cy = top + lane.h * 0.5f;
            const ImU32 base_fill = t::U32(pose_col);
            const ImU32 sel_fill = t::U32(t::text_primary);
            const ImU32 rim_col = rail_theme::U32(15, 16, 18, 255);
            for (const auto& pk : ly->pose_keys) {
                const bool chosen_key = layers_ui.sel_key_id == pk.key_id &&
                                        layers_ui.sel_layer_id == ly->layer_id &&
                                        layers_ui.sel_uid == ly->uid;
                const bool dragging = layers_ui.key_dragging &&
                                      layers_ui.drag_key_id == pk.key_id &&
                                      layers_ui.drag_layer_id == ly->layer_id &&
                                      layers_ui.drag_uid == ly->uid;
                const bool held_k = layers_ui.hold_key_id == pk.key_id &&
                                    layers_ui.hold_layer_id == ly->layer_id &&
                                    layers_ui.hold_uid == ly->uid;
                const double kt = dragging ? layers_ui.drag_time
                                  : held_k ? layers_ui.hold_time
                                           : pk.time;
                const float kx = x_of(kt);
                if (kx < kTrackX - kDiamond || kx > track_end + kDiamond)
                    continue;
                const ImVec2 c = screen(kx, cy);
                const float r = (chosen_key || dragging ? kDiamond + 0.8f : kDiamond) * s;
                const ImU32 fill = (chosen_key || dragging) ? sel_fill : base_fill;
                const ImVec2 pts[4]{ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y),
                                    ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y)};
                if (pk.easing == 2u) {
                    dl->AddRectFilled(ImVec2(c.x - r * 0.8f, c.y - r * 0.8f),
                                      ImVec2(c.x + r * 0.8f, c.y + r * 0.8f), fill, s);
                    dl->AddRect(ImVec2(c.x - r * 0.8f, c.y - r * 0.8f),
                                ImVec2(c.x + r * 0.8f, c.y + r * 0.8f), rim_col, s, 0, 1.5f * s);
                } else {
                    dl->AddConvexPolyFilled(pts, 4, fill);
                    dl->AddPolyline(pts, 4, rim_col, ImDrawFlags_Closed, 1.5f * s);
                }
                if (hovered && anim_.drag == DragNone && !layers_ui.key_dragging &&
                    std::hypot(mouse_x - kx, mouse_y - cy) <= kDiamond + 3.0f) {
                    static constexpr const char* kEaseTxt[3]{"Linear", "Smooth", "Step"};
                    char tip[160];
                    std::snprintf(tip, sizeof(tip),
                                  "%s \xC2\xB7 Pose key at %.2f s (%s)\nDrag to retime, right-click for options, Del to remove.",
                                  ly->name.empty() ? "Layer" : ly->name.c_str(), kt,
                                  kEaseTxt[std::min<unsigned>(pk.easing, 2u)]);
                    k::ShowTooltip(tip);
                }
            }
        }
        dl->PopClipRect();
    }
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
            std::vector<LaneSpan> spans(fx_count);
            for (std::uint32_t i = 0; i < fx_count; ++i) {
                if (shown_fx[i].lane_uid != lane.uid || shown_fx[i].track != lane.fx_track)
                    continue;
                LaneSpan& sp = spans[i];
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
            for (std::uint32_t i = 0; i < fx_count; ++i) {
                if (shown_fx[i].lane_uid != lane.uid || shown_fx[i].track != lane.fx_track)
                    continue;
                const LaneSpan& sp = spans[i];
                if (sp.x1 < kTrackX || sp.x0 > track_end)
                    continue;
                const bool chosen_fx = is_selected(5, int(i));
                const bool dragging = (fx_single_drag && anim_.drag_index == int(i)) ||
                                      (anim_.drag == DragGroupMove && chosen_fx);
                const bool hot = pointer_free && hit_kind == 6 && hit_index == int(i);
                if (sp.solo1 - sp.solo0 >= 0.5f) {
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
            for (const auto& ov : pairs) {
                const float bx0 = x_of(ov.start), bx1 = x_of(ov.end);
                if (bx1 - bx0 < 0.5f || bx1 < kTrackX || bx0 > track_end)
                    continue;
                draw_crossfade_band(bx0, bx1, top, bottom, 2.0f, fx_band_fill, 0, false,
                                    fx_curve_ink);
                ++anim_.fx_crossfades_drawn;
                if (pointer_free && lane_hit == &lane && mouse_x >= bx0 && mouse_x <= bx1 &&
                    !(hit_kind == 6 && hit_edge != 0)) {
                    char tip[48];
                    std::snprintf(tip, sizeof(tip), "FX blend %.2f s",
                                  double(ov.end - ov.start));
                    k::ShowTooltip(tip);
                }
            }
            {
                std::vector<std::size_t> order;
                for (std::uint32_t i = 0; i < fx_count; ++i)
                    if (shown_fx[i].lane_uid == lane.uid && shown_fx[i].track == lane.fx_track &&
                        spans[i].x1 - spans[i].x0 >= 0.5f)
                        order.push_back(i);
                std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
                    return shown_fx[a].start < shown_fx[b].start;
                });
                draw_merged_rims(order, spans, top, bottom, t::U32(t::Rgb(0x6A4FB0)));
                for (std::uint32_t i = 0; i < fx_count; ++i) {
                    if (shown_fx[i].lane_uid != lane.uid || shown_fx[i].track != lane.fx_track ||
                        !is_selected(5, int(i)))
                        continue;
                    const LaneSpan& sp = spans[i];
                    dl->AddRect(screen(sp.x0, top), screen(sp.x1, bottom),
                                t::U32(t::text_primary), 4 * s, 0, 1.25f * s);
                }
            }
            for (std::uint32_t i = 0; i < fx_count; ++i) {
                if (shown_fx[i].lane_uid != lane.uid || shown_fx[i].track != lane.fx_track)
                    continue;
                const LaneSpan& sp = spans[i];
                const bool chosen_fx = is_selected(5, int(i));
                const bool hot = pointer_free && hit_kind == 6 && hit_index == int(i);
                const bool dragged = fx_single_drag && anim_.drag_index == int(i);
                if ((!chosen_fx && !hot && !dragged) ||
                    (anim_.drag == DragGroupMove && chosen_fx) || sp.x1 - sp.x0 <= 14)
                    continue;
                draw_trim_grips(sp, top, bottom, 4.f, hot, dragged, DragFxLeft, DragFxRight,
                                DragFxMove, fx_handle_ink, t::U32(t::Rgb(0xf7f2ff, .55f)),
                                nullptr);
            }
            for (std::uint32_t i = 0; i < fx_count; ++i) {
                if (shown_fx[i].lane_uid != lane.uid || shown_fx[i].track != lane.fx_track)
                    continue;
                const LaneSpan& sp = spans[i];
                const float lx0 = std::max(sp.solo0, kTrackX);
                const float lx1 = sp.solo1 - 4;
                if (lx1 - lx0 >= 24) {
                    const std::string name = stage_fx::display_name(fx->cues[i].path);
                    dl->PushClipRect(screen(lx0 + 8, top), screen(lx1, bottom), true);
                    k::PaintText(dl, k::Role::Body, name.c_str(),
                                 screen(lx0 + 9, top + (bottom - top - 15.f) * 0.5f), 15,
                                 t::U32(t::Rgb(0xDCCFFF)));
                    dl->PopClipRect();
                }
            }
        }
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
                              rail_theme::U32(14, 14, 14, 148));
        }
    }
    if (d.anim_clip_tool == 1 && hovered && lane_hit && !lane_is_locked(*lane_hit) &&
        (hit_kind == 1 || hit_kind == 8) && mouse_x >= kTrackX && mouse_x <= track_end) {
        const float bx = std::round(o.x + mouse_x * s) + 0.5f;
        const float ly0 = lane_top(*lane_hit);
        dl->AddLine(ImVec2(bx, o.y + ly0 * s), ImVec2(bx, o.y + (ly0 + lane_hit->h) * s),
                    t::U32(t::playhead), std::max(1.0f, s));
    }
    if (anim_.drag == DragMarquee && anim_.marquee_active) {
        const float rx0 = std::min(anim_.marquee_start.x, anim_.marquee_end.x);
        const float rx1 = std::max(anim_.marquee_start.x, anim_.marquee_end.x);
        const float ry0 = std::min(anim_.marquee_start.y, anim_.marquee_end.y);
        const float ry1 = std::max(anim_.marquee_start.y, anim_.marquee_end.y);
        const ImVec2 lo = screen(rx0, ry0), hi = screen(rx1, ry1);
        dl->AddRectFilled(lo, hi, rail_theme::U32(255, 255, 255, 18), 2 * s);
        dl->AddRect(lo, hi, t::U32(t::text_muted), 2 * s, 0, s);
    }
    dl->PopClipRect();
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
    if (anim_.marker_hair_x >= 0.0f) {
        const float cx = anim_.marker_hair_x + .5f;
        dl->PushClipRect(screen(kTrackX, kRulerY), screen(track_end, lanes_bottom), true);
        dl->AddLine(ImVec2(cx, o.y + kRulerY * s), ImVec2(cx, o.y + lanes_bottom * s),
                    t::U32(ImVec4(0.96f, 0.80f, 0.45f, anim_.drag == DragMarker ? .55f : .38f)),
                    std::max(1.0f, s));
        dl->PopClipRect();
    }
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
                                  rail_theme::U32(255, 255, 255, 36), s);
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
            k::StaticInfoIcon(dl, ImVec2(b0.x + 10.0f * s, b0.y + 9.5f * s),
                              t::U32(t::text_muted));
            k::PaintText(dl, k::Role::Body, hint, ImVec2(b0.x + 31.0f * s, b0.y + 8.0f * s), 16.0f,
                         t::U32(t::text_muted));
        }
    }
    anim_.replay_sync_rect = ImVec4();
    if (!stage_ui_ && show_preview) {
        const ImVec2 s0 = screen(20.f, bar_top), s1 = screen(76.f, bar_bottom);
        ImGui::SetCursorScreenPos(s0);
        if (ImGui::InvisibleButton("##anim-replay-sync", ImVec2(s1.x - s0.x, s1.y - s0.y))) {
            anim_.replay_sync = !anim_.replay_sync;
            if (!anim_.replay_sync) {
                anim_.replay_sync_playing = anim_.replay_sync_saw_running = false;
                anim_.replay_sync_busy_until = 0.0;
            }
        }
        const bool shov = ImGui::IsItemHovered();
        const ImU32 sbg = t::U32(shov ? t::bg_field_soft : t::bg_field);
        const ImU32 sedge = t::U32(shov ? t::border_soft : t::border_default);
        dl->AddRectFilled(s0, s1, sbg, 4.f * s);
        dl->AddRect(ImVec2(s0.x + .5f * s, s0.y + .5f * s),
                    ImVec2(s1.x - .5f * s, s1.y - .5f * s), sedge, 3.5f * s, 0, s);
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
    if (show_preview) {
        float tx0 = 0, tx1 = 0;
        thumb_of(tx0, tx1);
        const float radius = kBarH * .5f * s;
        const ImVec2 trough_min = screen(kTrackX, bar_top), trough_max = screen(track_end, bar_bottom);
        dl->AddRectFilled(trough_min, trough_max, t::U32(t::bg_field), radius);
        dl->AddRect(trough_min, trough_max, t::U32(t::border_default), radius, 0, s);
        const float play_x = px_of_bar(now);
        if (play_x > kTrackX + 2.f)
            dl->AddRectFilled(screen(kTrackX + 1.f, bar_top + 1.f),
                              screen(play_x, bar_bottom - 1.f), rail_theme::U32(166, 166, 166, 16),
                              radius, ImDrawFlags_RoundCornersLeft);
        if (show_loop_range && eff_loop_out > eff_loop_in) {
            dl->AddRectFilled(screen(px_of_bar(eff_loop_in), bar_top + 1.f),
                              screen(px_of_bar(eff_loop_out), bar_bottom - 1.f),
                              rail_theme::U32(47, 92, 183, 64));
        }
        const ImU32 tick_col = rail_theme::U32(212, 212, 216, 180);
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
            draw_bar_tick(double(audio->markers[i].time_s), rail_theme::U32(232, 180, 74, 215));
        const bool hot = anim_.bar_drag != 0 || (bar_hovered && bar_part != 0);
        const ImVec2 thumb_min = screen(tx0, bar_top + 1.f), thumb_max = screen(tx1, bar_bottom - 1.f);
        const ImRect trough_rect(trough_min, trough_max);
        k::DrawOverviewThumb(dl, thumb_min, thumb_max, o.x + play_x * s, trough_min.y, trough_max.y,
                             1.f * s, s, hot, anim_.bar_drag, bar_hovered, bar_part,
                             bar_hovered && !anim_.bar_drag, &trough_rect);
        anim_.rects[14] = ImVec4(trough_min.x, trough_min.y, trough_max.x, trough_max.y);
        d.bar_part_rects[kPartPreview] = anim_.rects[14];
        anim_.rects[15] = ImVec4(thumb_min.x, thumb_min.y, thumb_max.x, thumb_max.y);
    } else {
        anim_.rects[14] = anim_.rects[15] = ImVec4();
    }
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
    if (show_side) {
        const ImVec2 s_min = screen(kSideX0, kRulerY);
        const ImVec2 s_max = screen(kSideX0 + kSideW, lanes_bottom);
        anim_.rects[18] = ImVec4(s_min.x, s_min.y, s_max.x, s_max.y);
        d.bar_part_rects[kPartSide] = anim_.rects[18];
        if (k::DrawSideResizer(dl, s_min, s_max, s, "##anim-side-resizer", d.bar_side_dragging,
                               d.bar_side_grab_y, d.bar_side_origin_h, d.bar_lane_h,
                               "Drag to resize lane height (double-click to reset to 32 px).", 24.f))
            anim_.user_resized = false;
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
    return d.send_pose(EditorAction::SceneAnimClip, double(index), {1, strip.start, strip.length, strip.trim_in, std::clamp(std::round(speed * 100.0f) / 100.0f, rig::kClipSpeedMin, rig::kClipSpeedMax), (loop ? anim::kStripLoop : 0u) | (in_place ? anim::kStripInPlace : 0u)});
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
    double promote = 0.0;
    if (!chain_count(uid)) {
        const auto poses = editor_scene_rig_snapshot();
        const rig::Pose* pose = poses ? poses->find(uid) : nullptr;
        if (pose && pose->clip.active())
            promote = std::clamp(
                double(clip_seconds(scene.get(), uid, pose->clip.id) / pose->clip.speed),
                double(anim::kStripMinLength), double(anim::kDurationMax));
    }
    if (const auto timeline = editor_scene_anim_snapshot()) {
        const double now = anim_panel_time();
        if (std::abs(now - double(timeline->playhead)) > 1e-4) {
            d.send_pose(EditorAction::SceneAnimTimeline, 0, {1, std::clamp(now, 0.0, double(timeline->duration))});
        }
    }
    return d.send_pose(EditorAction::SceneAnimClip, double(selected_index), {3, double(id), length, std::clamp(double(d.sandbox.chain_blend), 0.0, double(anim::kChainBlendMax)), speed, (loop ? anim::kStripLoop : 0u) | (in_place ? anim::kStripInPlace : 0u), promote});
}
}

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
}

KeyState pose_key_state(std::uint32_t uid, bool cloth_only) noexcept {
    const double time = anim_panel_time();
    if (!uid) {
        KeyState none;
        none.time = time;
        return none;
    }
    if (!cloth_only) {
        const auto layers = editor_anim_layers_snapshot();
        const anim_layers::Layer* active_ly = layers ? layers->active_layer(uid) : nullptr;
        if (active_ly) {
            KeyState state;
            state.time = time;
            state.layer_uid = uid;
            state.layer_id = active_ly->layer_id;
            std::snprintf(state.layer_name, sizeof(state.layer_name), "%s",
                          active_ly->name.empty() ? "Layer" : active_ly->name.c_str());
            double nearest = kKeyNear + 1e-9;
            for (std::size_t i = 0; i < active_ly->pose_keys.size(); ++i) {
                const auto& pk = active_ly->pose_keys[i];
                if (state.mark == KeyMark::None)
                    state.mark = KeyMark::Animated;
                const double gap = std::abs(pk.time - time);
                if (gap <= nearest) {
                    nearest = gap;
                    state.mark = KeyMark::Keyed;
                    state.index = int(i);
                    state.key_time = pk.time;
                    state.layer_key_id = pk.key_id;
                }
            }
            return state;
        }
    }
    const auto timeline = editor_scene_anim_snapshot();
    if (!timeline) {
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
        char tip[112];
        const bool is_ly = !cloth && action == EditorAction::SceneAnimPoseKey && key.layer_id != 0;
        const char* who = is_ly && key.layer_name[0] ? key.layer_name : "Base";
        if (key.mark == KeyMark::Keyed) {
            if (is_ly)
                std::snprintf(tip, sizeof(tip), "%s keyed at %.2f s - click to remove",
                              who, key.key_time);
            else
                std::snprintf(tip, sizeof(tip), "Keyed at %.2f s - click to remove",
                              key.key_time);
        } else if (key.mark == KeyMark::Animated) {
            if (is_ly)
                std::snprintf(tip, sizeof(tip), "%s animated - click to key at %.2f s",
                              who, key.time);
            else
                std::snprintf(tip, sizeof(tip), "Animated - click to key at %.2f s",
                              key.time);
        } else {
            if (is_ly)
                std::snprintf(tip, sizeof(tip), "Click to key on %s at %.2f s",
                              who, key.time);
            else
                std::snprintf(tip, sizeof(tip), "Click to key at %.2f s", key.time);
        }
        k::ShowTooltip(tip);
    }
    if (!pressed)
        return false;
    if (!cloth && action == EditorAction::SceneAnimPoseKey && key.layer_id != 0 && key.layer_uid != 0) {
        CameraPose p{};
        if (key.mark == KeyMark::Keyed && key.layer_key_id != 0) {
            p[0] = double(kAnimLayerOpDeletePoseKey);
            p[1] = double(key.layer_id);
            p[2] = double(key.layer_key_id);
        } else {
            p[0] = double(kAnimLayerOpKeyPose);
            p[1] = double(key.layer_id);
            p[2] = std::clamp(key.time, 0.0, double(anim::kDurationMax));
        }
        return d.send(EditorAction::SceneAnimLayer, double(key.layer_uid), &p);
    }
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
    if (!uid)
        return published;
    const auto layer_stack = editor_anim_layers_snapshot();
    const anim_layers::Layer* active_ly = layer_stack ? layer_stack->active_layer(uid) : nullptr;
    if (active_ly) {
        try {
            const double time = anim_panel_time();
            keyed = rig::Pose{};
            if (published) {
                keyed.preset = published->preset;
                keyed.clip = published->clip;
                keyed.cloth = published->cloth;
                keyed.mesh = published->mesh;
                keyed.look_aim = published->look_aim;
                keyed.attach = published->attach;
            }
            rig::Pose layer_pose;
            if (anim_layers::evaluate_layer_pose(*active_ly, time, layer_pose)) {
                keyed.controls = layer_pose.controls;
                keyed.bones = std::move(layer_pose.bones);
                keyed.details = layer_pose.details;
                keyed.ik = layer_pose.ik;
                keyed.root_pos = layer_pose.root_pos;
                keyed.root_rot = layer_pose.root_rot;
            }
            return &keyed;
        } catch (...) {
            return published;
        }
    }
    const auto timeline = editor_scene_anim_snapshot();
    if (!timeline || !timeline->has_poses(uid))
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
    case EditorAction::SceneSandboxRigFacePins:
    case EditorAction::SceneSandboxRigIkSpace:
    case EditorAction::SceneSandboxRigMirror:
    case EditorAction::SceneSandboxRigPoseLib:
    case EditorAction::Capture:
    case EditorAction::ReplaceTime:
        break;
    default:
        return;
    }
    if ((action == EditorAction::Capture || action == EditorAction::ReplaceTime) &&
        !editor_snapshot().stage)
        return;
    const auto timeline = editor_scene_anim_snapshot();
    if (!timeline)
        return;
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

namespace {
namespace px = sandbox_catalog::particles;
constexpr float kFxBrowserW = 560, kFxBrowserH = 500;
constexpr float kFxRowH = 38;

ImVec4 fx_category_tint(std::uint8_t category) noexcept {
    switch (category) {
    case 0:
        return kFxViolet;
    case 1:
        return kFxAmber;
    case 2:
        return ImVec4(0.26f, 0.77f, 0.66f, 1.0f);
    case 3:
        return ImVec4(0.91f, 0.78f, 0.47f, 1.0f);
    default:
        return ImVec4(0.85f, 0.36f, 0.43f, 1.0f);
    }
}

ImVec4 fx_rect4(const ImRect& r) {
    return ImVec4(r.Min.x, r.Min.y, r.Max.x, r.Max.y);
}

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
}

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
        return index == 5 + px::kFilterCount ? browser.first_star_rect : ImVec4();
    }
}

namespace {

void fx_camera_ahead(const CameraPose& pose, double out[3]) {
    constexpr double kAhead = 180.0, kRad = 3.14159265358979323846 / 180.0;
    const double pitch = pose[3] * kRad, yaw = pose[4] * kRad;
    const double forward[3]{std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw),
                            -std::sin(pitch)};
    for (int axis = 0; axis < 3; ++axis) {
        const double v = pose[std::size_t(axis)] + forward[axis] * kAhead;
        out[axis] = std::isfinite(v)
                        ? std::clamp(v, -double(stage_fx::kPositionLimit),
                                     double(stage_fx::kPositionLimit))
                        : 0.0;
    }
}

const px::ParticleCatalog& refresh_fx_browser_catalog(SandboxUiState::FxBrowser& b, bool measuring,
                                                      bool force_dir) {
    if (force_dir || b.dir.empty())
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
    return catalog;
}

void draw_fx_empty_banner(ImDrawList* ldl, ImVec2 min_pt, float max_x, float pad, float sc,
                          const char* text) {
    const ImVec2 b0(min_pt.x + pad, min_pt.y + pad);
    const ImVec2 b1(max_x - pad, b0.y + 32.0f * sc);
    ldl->AddRectFilled(b0, b1, t::U32(t::bg_field_soft), 4.0f * sc);
    ldl->AddRect(ImVec2(b0.x + 0.5f * sc, b0.y + 0.5f * sc),
                 ImVec2(b1.x - 0.5f * sc, b1.y - 0.5f * sc), t::U32(t::border_default), 3.5f * sc,
                 0, sc);
    k::StaticInfoIcon(ldl, ImVec2(b0.x + 10.0f * sc, b0.y + 9.5f * sc), t::U32(t::text_muted));
    k::PaintText(ldl, k::Role::Body, text, ImVec2(b0.x + 31.0f * sc, b0.y + 8.0f * sc), 16.0f,
                 t::U32(t::text_muted));
}

void toggle_fx_favorite(RailDesignState& d, SandboxUiState::FxBrowser& b, std::uint32_t id,
                        bool favorite) {
    if (!d.send(EditorAction::SceneAnimFxFavorite, double(id)))
        return;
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

bool send_fx_add_cue(RailDesignState& d, const px::ParticleRow& row,
                     const scene_sandbox::Item* chosen, double at_time, const CameraPose& pose,
                     CameraPose* out_pose = nullptr) {
    CameraPose p{};
    p[0] = chosen ? double(chosen->uid) : 0.0;
    p[1] = chosen && chosen->rig() && stage_fx::is_muzzle_fx(row.path)
               ? double(stage_fx::Anchor::Muzzle)
               : 0.0;
    p[2] = at_time;
    p[3] = stage_fx::kDurationDefault;
    if (!chosen) {
        double ahead[3]{};
        fx_camera_ahead(pose, ahead);
        for (int axis = 0; axis < 3; ++axis)
            p[std::size_t(4 + axis)] = ahead[axis];
    }
    if (out_pose)
        *out_pose = p;
    return d.send(EditorAction::SceneAnimFxAdd, double(row.id), &p);
}

void update_fx_hover_preview(SandboxUiState::FxBrowser& b, const px::ParticleRow* hovered_row,
                             const scene_sandbox::Item* chosen, const CameraPose& pose,
                             bool allow) {
    if (hovered_row && allow) {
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
            double ahead[3]{};
            fx_camera_ahead(pose, ahead);
            for (int axis = 0; axis < 3; ++axis)
                origin[axis] = float(ahead[axis]);
        }
        stage_fx_runtime::set_preview(hovered_row->path.c_str(), origin, angles);
        b.preview_active = true;
    } else if (b.preview_active) {
        stage_fx_runtime::clear_preview();
        b.preview_active = false;
    }
}

template <typename ClickFn>
void draw_fx_browser_rows(RailDesignState& d, SandboxUiState::FxBrowser& b,
                          const px::ParticleCatalog& catalog, float sc, ImVec2 list_min,
                          float list_w, bool drawer_style, bool allow_preview,
                          const scene_sandbox::Item* chosen, const CameraPose& pose,
                          ClickFn&& on_click_row) {
    if (b.scroll_reset) {
        ImGui::SetScrollY(0.0f);
        b.scroll_reset = false;
    }
    auto* ldl = ImGui::GetWindowDrawList();
    const float row_h = std::round((drawer_style ? 34.0f : kFxRowH) * sc);
    const float scroll_pad = (drawer_style ? 6.0f : 12.0f) * sc;
    const float row_w = list_w - (ImGui::GetScrollMaxY() > 0 ? scroll_pad : 0.0f);
    if (!b.cache.loaded() || b.rows.empty())
        draw_fx_empty_banner(
            ldl, list_min, list_min.x + list_w, (drawer_style ? 10.0f : 12.0f) * sc, sc,
            !b.cache.loaded()
                ? (drawer_style
                       ? "Reading stock Deadlock effects..."
                       : "Reading the stock effects (list fills once Deadlock folder is known)...")
                : "No effects match.");
    const px::ParticleRow* hovered_row = nullptr;
    ImGuiListClipper clipper;
    clipper.Begin(int(b.rows.size()), row_h);
    while (clipper.Step()) {
        for (int at = clipper.DisplayStart; at < clipper.DisplayEnd; ++at) {
            const std::uint32_t id = b.rows[std::size_t(at)];
            if (id >= catalog.rows.size())
                continue;
            const px::ParticleRow& row = catalog.rows[id];
            ImGui::PushID(int(id) + (drawer_style ? 100000 : 0));
            const ImVec2 lo = ImGui::GetCursorScreenPos();
            const bool clicked =
                ImGui::InvisibleButton(drawer_style ? "##fx-drow" : "##fx-row", ImVec2(row_w, row_h));
            const bool hot = ImGui::IsItemHovered();
            const ImVec2 hi(lo.x + row_w, lo.y + row_h);
            const ImVec2 star_centre(lo.x + (drawer_style ? 16.0f : 18.0f) * sc,
                                     lo.y + row_h * 0.5f);
            const ImRect star_rect =
                drawer_style
                    ? ImRect(ImVec2(lo.x + 2.0f * sc, lo.y), ImVec2(lo.x + 30.0f * sc, hi.y))
                    : ImRect(ImVec2(lo.x + 4.0f * sc, lo.y + 1.0f * sc),
                             ImVec2(lo.x + 32.0f * sc, hi.y - 1.0f * sc));
            const bool star_hot = hot && ImGui::IsMouseHoveringRect(star_rect.Min, star_rect.Max);
            if (hot && !star_hot)
                hovered_row = &row;
            if (!drawer_style && at == 0) {
                b.first_row_rect = ImVec4(lo.x, lo.y, hi.x, hi.y);
                b.first_star_rect = ImVec4(star_rect.Min.x, star_rect.Min.y, star_rect.Max.x,
                                           star_rect.Max.y);
            }
            bool favorite = row.favorite;
            for (const auto& pending : b.pending_favorites)
                if (pending.id == id)
                    favorite = pending.favorite;
            if (hot) {
                if (drawer_style)
                    ldl->AddRectFilled(lo, hi, t::U32(t::list_hover));
                else
                    ldl->AddRectFilled(ImVec2(lo.x + 4.0f * sc, lo.y + 1.0f * sc),
                                       ImVec2(hi.x - 4.0f * sc, hi.y - 1.0f * sc),
                                       t::U32(t::button_default), 5.0f * sc);
            }
            if (drawer_style && at + 1 < int(b.rows.size()))
                ldl->AddLine(ImVec2(lo.x, hi.y - sc), ImVec2(hi.x, hi.y - sc),
                             t::U32(t::border_default), sc);
            const ImVec4 star_col =
                favorite ? kFxAmber : (star_hot ? t::text_primary : t::text_dim);
            paint_star(ldl, star_centre,
                       ((drawer_style ? 5.0f : 5.5f) + (star_hot ? 1.0f : 0.0f)) * sc,
                       t::U32(star_col), favorite, sc);
            const char* cat = px::kCategories[row.category];
            float cat_left = hi.x;
            if (drawer_style) {
                const float cat_w = k::TextWidth(cat, k::Role::Small) * sc;
                cat_left = hi.x - 10.0f * sc - cat_w;
                k::PaintText(ldl, k::Role::Small, cat,
                             ImVec2(cat_left, lo.y + (row_h - 14.0f * sc) * 0.5f), 14,
                             t::U32(t::text_dim));
            } else {
                const float tag_w = (k::TextWidth(cat, k::Role::Small) + 14.0f) * sc;
                const ImVec2 tag_lo(std::round(hi.x - 12.0f * sc - tag_w),
                                    std::round(lo.y + (row_h - 18.0f * sc) * 0.5f));
                const ImVec2 tag_hi(std::round(hi.x - 12.0f * sc),
                                    std::round(tag_lo.y + 18.0f * sc));
                cat_left = tag_lo.x;
                ldl->AddRectFilled(tag_lo, tag_hi, t::U32(t::Mix(t::bg_field, kFxViolet, .14f)),
                                   4.0f * sc);
                k::PaintText(ldl, k::Role::Small, cat,
                             ImVec2(tag_lo.x + 7.0f * sc, tag_lo.y + 2.0f * sc), 14,
                             t::U32(t::text_muted));
            }
            const float name_x = lo.x + (drawer_style ? 32.0f : 36.0f) * sc;
            ldl->PushClipRect(ImVec2(name_x, lo.y),
                              ImVec2(std::max(name_x, cat_left - 8.0f * sc), hi.y), true);
            if (drawer_style) {
                k::PaintText(ldl, k::Role::Body, row.name.c_str(),
                             ImVec2(name_x, lo.y + (row_h - 18.0f * sc) * 0.5f), 18,
                             t::U32(hot ? t::text_primary : t::text_muted));
            } else {
                const float font_px = ImGui::GetFontSize();
                ldl->AddText(
                    ImVec2(name_x, lo.y + (row_h - font_px) * 0.5f),
                    t::U32(hot ? t::text_primary : t::Mix(t::text_muted, t::text_primary, .7f)),
                    row.name.c_str(), row.name.c_str() + row.name.size());
            }
            ldl->PopClipRect();
            if (star_hot)
                k::ShowTooltip(favorite ? "Remove from Favorites" : "Add to Favorites");
            else if (hot)
                k::ShowTooltip(row.path.c_str());
            if (clicked && star_hot)
                toggle_fx_favorite(d, b, id, favorite);
            else if (clicked)
                on_click_row(row);
            ImGui::PopID();
        }
    }
    clipper.End();
    update_fx_hover_preview(b, hovered_row, chosen, pose, allow_preview);
}

}

void OverlayPanel::draw_stage_fx_browser_column(const EditorSnapshot& state, bool measuring,
                                                bool show_title) {
    if (!rail_design_)
        return;
    auto& d = *rail_design_;
    auto& b = d.sandbox.fx_browser;
    const float sc = k::Scale();
    if (!measuring && b.open)
        b.open = false;

    if (show_title) {
        k::SectionTitle("Stage FX",
                        "Browse stock Deadlock particle effects. Hover a row to preview live in 3D; "
                        "click to place at the playhead (Shift+click to stack).");
        k::VGap(15);
    }

    const px::ParticleCatalog& catalog = refresh_fx_browser_catalog(b, measuring, false);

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

    {
        auto* dl = ImGui::GetWindowDrawList();
        k::InputField("##fx-drawer-search", b.query, int(sizeof(b.query)), 0.0f);
        const ImVec2 lo = ImGui::GetItemRectMin();
        if (!b.query[0] && !ImGui::IsItemActive())
            k::PaintText(dl, k::Role::Body, "Search effects...",
                         ImVec2(lo.x + 12 * sc, lo.y + 8 * sc), 18, t::U32(t::text_dim));
    }
    k::VGap(10);

    bool tab_changed = false;
    {
        auto* cdl = ImGui::GetWindowDrawList();
        const int prev_filter = b.filter;
        k::BeginRow(28, 3);
        for (std::size_t ti = 0; ti < px::kFilterCount; ++ti) {
            const char* lbl = px::kFilters[ti];
            const float cw = std::ceil(k::TextWidth(lbl, k::Role::Small)) + 10.0f;
            const ImRect cr = k::Place(cw, 26.0f);
            char tid[32];
            std::snprintf(tid, sizeof(tid), "##fx-drawer-cat-%zu", ti);
            const ImGuiID gid = ImGui::GetID(tid);
            ImGui::ItemAdd(cr, gid);
            bool chov = false, cheld = false;
            const bool cclk = ImGui::ButtonBehavior(cr, gid, &chov, &cheld);
            const bool active = b.filter == int(ti);
            if (active)
                cdl->AddRectFilled(cr.Min, cr.Max, t::U32(t::button_default), 4.0f * sc);
            else if (chov)
                cdl->AddRectFilled(cr.Min, cr.Max, t::U32(t::bg_field_soft), 4.0f * sc);
            if (chov)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            const float tw = k::TextWidth(lbl, k::Role::Small) * sc;
            k::PaintText(cdl, k::Role::Small, lbl,
                         ImVec2(cr.Min.x + (cr.GetWidth() - tw) * 0.5f, cr.Min.y + 5.5f * sc),
                         15.0f, t::U32(active || chov ? t::text_primary : t::text_muted));
            if (cclk)
                b.filter = int(ti);
        }
        k::EndRow();
        tab_changed = (b.filter != prev_filter);
    }
    k::VGap(10);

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
    k::VGap(6);

    constexpr float kWellH = 218.0f;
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
        draw_fx_browser_rows(d, b, catalog, sc, list_at, list_sz.x, true, !tab_changed, chosen,
                             state.pose, [&](const px::ParticleRow& row) {
                                 if (editable)
                                     send_fx_add_cue(d, row, chosen, at_time, state.pose);
                             });
        ImGui::EndChild();
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(2);
    }
    k::VGap(10);
    k::Text("Hover to preview live in 3D \xC2\xB7 Click to place at playhead.", t::text_dim,
            k::Role::Small, 16);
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
    if (rail_selected_ == kRailTabFx)
        rail_selected_ = -1;
    const bool replay_scrub_settling =
        !stage_ui_ && anim_.replay_sync &&
        (anim_.replay_sync_playing || ImGui::GetTime() < anim_.replay_scrub_settle_until);
    if (state.paused && anim_.drag != DragScrub && !replay_scrub_settling)
        anim_.last_replay_scrub_tick = -1;
    const bool locked_anim = editor_recording_locks_cameras(editor_recording_status().state);
    const bool editable = state.ready && !state.busy && (state.paused || replay_scrub_settling) &&
                          !state.playing && !state.attach_preview && !state.blender_exporting &&
                          !collab_tl_.mirroring && !locked_anim;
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

    const px::ParticleCatalog& catalog = refresh_fx_browser_catalog(b, false, first);

    const auto scene = editor_scene_sandbox_snapshot();
    const auto fx_snap = editor_stage_fx_snapshot();
    const auto fx_ext_snap = editor_stage_fx_ext_snapshot();
    const std::uint32_t fx_cur =
        (fx_snap ? std::min<std::uint32_t>(fx_snap->count, std::uint32_t(stage_fx::kMaxCues)) : 0u) +
        (fx_snap && fx_ext_snap
             ? std::min<std::uint32_t>(fx_ext_snap->count, std::uint32_t(stage_fx::kExtMaxCues))
             : 0u);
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
        const bool ok = send_fx_add_cue(d, row, chosen, at_time, state.pose, &p);
        if (ok && anim_.fx_add_override && anim_.fx_add_track > 0 && fx_cur < stage_fx::kMaxCuesTotal) {
            d.send_pose(EditorAction::SceneAnimFxEdit, double(fx_cur), {stage_fx::kEditRetarget, p[0], p[1], 1.0, 0.0, double(std::clamp(anim_.fx_add_track, 0, int(stage_fx::kTrackMax)))});
        }
        return ok;
    };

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
        dl->AddCircleFilled(ImVec2(win.Min.x + 26 * sc, win.Min.y + 24 * sc), 4 * sc,
                            t::U32(kFxViolet), 14);
        dl->AddCircleFilled(ImVec2(win.Min.x + 26 * sc, win.Min.y + 24 * sc), 1.8f * sc,
                            t::U32(kFxAmber), 10);
        k::PaintText(dl, k::Role::Title, "Browse FX", ImVec2(win.Min.x + 38 * sc, win.Min.y + 14 * sc),
                     20, t::U32(t::text_primary));
    }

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

    const ImRect list(ImVec2(win.Min.x + 12 * sc, win.Min.y + 156 * sc),
                      ImVec2(win.Max.x - 12 * sc, win.Max.y - 12 * sc));
    b.list_rect = fx_rect4(list);
    dl->AddRectFilled(list.Min, list.Max, t::U32(t::bg_field_soft), 8 * sc);
    ImGui::SetCursorScreenPos(list.Min);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##fx-browser-list", list.GetSize(), false, ImGuiWindowFlags_None);
    draw_fx_browser_rows(d, b, catalog, sc, list.Min, list.GetWidth(), false,
                         !close_now && !tab_changed, chosen, state.pose,
                         [&](const px::ParticleRow& row) {
                             if (add(row) && !io.KeyShift)
                                 close_now = true;
                         });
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

}
