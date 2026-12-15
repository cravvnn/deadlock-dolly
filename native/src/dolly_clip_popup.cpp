// The floating Browse clips popup, opened from the Rig drawer's Clips page.
//
// A compact two-column layout in Kara's dark design system: a left rail of
// scope, favorites, category and status facets with live counts; a main
// column with the search, the virtualized clip list (ImGuiListClipper, a
// one-word status badge on every row) and a bottom deck holding the focused
// clip's details, playback controls and actions. The title bar's 3D Preview
// toggle (off by default) widens the popup by one column for an ImDrawList
// stick-figure preview, and narrows it back so the viewport stays open.
// Hovering or selecting a row previews it live on the
// character in the game (scene_sandbox_runtime::set_clip_preview, no editor
// action) and on the stick figure, both on the popup's own clock; Apply
// (action 173), + Chain (an Anim strip, action 181) and Freeze to pose
// (action 174) are the only commits.
//
// Nothing here reads the disk or decodes: the catalog and the decoded clips
// come from the clip worker (scene_sandbox_runtime::clip_catalog /
// sample_clip_pose), which answers Loading at once while it works.
#include "dolly_clip_ui.hpp"
#include "dolly_overlay_panel.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "imgui_internal.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>

namespace dolly {
namespace k = rail_kit;
namespace f = rail_fields;
namespace t = rail_theme;
namespace sr = scene_sandbox_runtime;
namespace cb = clip_browse;
namespace ss = scene_sandbox;
using Popup = SandboxUiState::ClipPopup;

namespace {

// Design px (Kara 1920 x 1080 frame).
// The compact popup (3D Preview off); the preview column adds kPreviewGrow.
constexpr float kDefaultWidth = 588, kDefaultHeight = 568;
constexpr float kMinWidth = 520, kMinHeight = 480;
constexpr float kPad = 20, kGap = 16, kTitle = 46;
constexpr float kLeftWidth = 172;
constexpr float kPreviewWidth = 252;
constexpr float kPreviewGrow = kPreviewWidth + kGap;
// The bottom deck: its padding, the gap above it and the width below which
// the actions wrap onto two rows.
constexpr float kDeckPad = 12, kDeckGap = 12, kDeckOneRow = 330;
constexpr float kToggleWidth = 98;
constexpr float kRowHeight = 28, kFacetHeight = 24;
constexpr double kHoverDelay = 0.08;
// Facet display order: All, Idle, Move, Combat, Melee, Ability, Hideout / UI,
// Other (clip_browse category facets; kClipCategoryLabels holds Ability
// before Melee).
constexpr int kCategoryOrder[cb::kCategoryFacets] = {0, 1, 2, 3, 5, 4, 6, 7};

// Badge pills: one subtle tint each.
struct BadgeLook {
    ImVec4 text, fill, edge;
};
BadgeLook badge_look(cb::Badge badge) {
    switch (badge) {
    case cb::Badge::Ok:
        return {t::Rgb(0x92d6ab), t::Rgb(0x92d6ab, .10f), t::Rgb(0x92d6ab, .34f)};
    case cb::Badge::Retarget:
        return {t::Rgb(0x9db8ff), t::Rgb(ui::rail::ACCENT, .24f), t::Rgb(ui::rail::ACCENT_HOVER, .62f)};
    case cb::Badge::Additive:
        return {t::Rgb(ui::rail::WARN), t::Rgb(ui::rail::WARN_BG), t::Rgb(ui::rail::WARN, .36f)};
    default:
        return {t::text_muted, t::Rgb(ui::rail::BUTTON, .55f), t::border_default};
    }
}
float badge_width(cb::Badge badge) {
    return std::ceil(k::TextWidth(cb::badge_label(badge), k::Role::Chip)) + 12;
}
// A 16 px pill whose top-left is `at` (screen px). Returns its design width.
float paint_badge(ImDrawList* dl, ImVec2 at, cb::Badge badge) {
    const float s = k::Scale();
    const float w = badge_width(badge);
    const BadgeLook look = badge_look(badge);
    const ImVec2 a(std::round(at.x), std::round(at.y));
    const ImVec2 b(a.x + std::round(w * s), a.y + std::round(16 * s));
    dl->AddRectFilled(a, b, t::U32(look.fill), 4 * s);
    dl->AddRect(ImVec2(a.x + .5f, a.y + .5f), ImVec2(b.x - .5f, b.y - .5f), t::U32(look.edge),
                4 * s, 0, 1.0f);
    k::PaintText(dl, k::Role::Chip, cb::badge_label(badge), ImVec2(a.x + 6 * s, a.y + 1 * s), 14,
                 t::U32(look.text));
    return w;
}
ImVec4 rect4(const ImRect& r) { return ImVec4(r.Min.x, r.Min.y, r.Max.x, r.Max.y); }
ImRect snap(ImRect r) {
    r.Min.x = std::round(r.Min.x);
    r.Min.y = std::round(r.Min.y);
    r.Max.x = std::round(r.Max.x);
    r.Max.y = std::round(r.Max.y);
    return r;
}
// "1,234"
std::string grouped(std::size_t value) {
    std::string digits = std::to_string(value), out;
    for (std::size_t at = 0; at < digits.size(); ++at) {
        if (at && (digits.size() - at) % 3 == 0)
            out.push_back(',');
        out.push_back(digits[at]);
    }
    return out;
}

const sr::ClipRow* find_row(const Popup& popup, std::uint32_t id) {
    if (!popup.catalog || !id)
        return nullptr;
    for (const auto& row : popup.catalog->rows)
        if (row.id == id)
            return &row;
    return nullptr;
}

// The one place the popup hands the runtime a preview, so it never repeats
// one and only ever clears its own.
void show_preview(Popup& popup, std::uint32_t uid, std::uint32_t id, float time, int in_place) {
    if (!uid || !id) {
        if (popup.preview_id)
            sr::clear_clip_preview();
        popup.preview_uid = popup.preview_id = 0;
        popup.preview_time = -1;
        popup.preview_in_place = -1;
        return;
    }
    if (popup.preview_uid == uid && popup.preview_id == id && popup.preview_time == time &&
        popup.preview_in_place == in_place)
        return;
    sr::set_clip_preview(uid, id, time, in_place);
    popup.preview_uid = uid;
    popup.preview_id = id;
    popup.preview_time = time;
    popup.preview_in_place = in_place;
}

void rebuild(Popup& popup, const SandboxUiState::Clips& clips) {
    char key[160];
    std::snprintf(key, sizeof(key), "%d|%d|%d|%s", popup.category, popup.badge,
                  int(popup.favorites), popup.search);
    if (popup.filter_key == key && popup.filter_catalog == popup.catalog.get() &&
        popup.filter_favorites == clips.favorites_revision)
        return;
    popup.filter_key = key;
    popup.filter_catalog = popup.catalog.get();
    popup.filter_favorites = clips.favorites_revision;
    cb::Query query;
    query.search = popup.search;
    query.category = popup.category;
    query.badge = popup.badge;
    query.favorites = popup.favorites;
    static const std::vector<sr::ClipRow> kNone;
    cb::filter(popup.catalog ? popup.catalog->rows : kNone, clips.favorites, query,
               popup.filtered);
    // The selection follows its clip through a new filter.
    popup.cursor = -1;
    if (popup.selected && popup.catalog)
        for (std::size_t at = 0; at < popup.filtered.visible.size(); ++at)
            if (popup.catalog->rows[popup.filtered.visible[at]].id == popup.selected) {
                popup.cursor = int(at);
                break;
            }
}

// A facet row of the left pane (24 px): label or badge pill, count flush right.
bool facet_row(const char* id, const char* label, int count, bool known, bool selected,
               int badge, bool star, ImVec4& rect_out) {
    const float s = k::Scale();
    const ImRect r = snap(k::Place(0, kFacetHeight));
    rect_out = rect4(r);
    ImGui::SetCursorScreenPos(r.Min);
    const bool clicked = ImGui::InvisibleButton(id, r.GetSize());
    const bool hovered = ImGui::IsItemHovered();
    auto* dl = ImGui::GetWindowDrawList();
    if (selected) {
        dl->AddRectFilled(r.Min, r.Max, t::U32(t::button_default), 4 * s);
        dl->AddRectFilled(ImVec2(r.Min.x, r.Min.y + 5 * s),
                          ImVec2(r.Min.x + std::round(2 * s), r.Max.y - 5 * s),
                          t::U32(t::accent_hover), 1 * s);
    } else if (hovered) {
        dl->AddRectFilled(r.Min, r.Max, t::U32(t::Mix(t::bg_surface, t::button_hover, .55f)),
                          4 * s);
    }
    float x = r.Min.x + 10 * s;
    if (star) {
        clip_ui::star(dl, ImVec2(x + 5 * s, (r.Min.y + r.Max.y) * .5f), 5.0f * s,
                      t::U32(selected ? t::camera_marker_selected : t::text_muted), selected,
                      1.0f * s);
        x += 16 * s;
    }
    if (badge >= 0) {
        paint_badge(dl, ImVec2(x, r.Min.y + 4 * s), cb::Badge(badge));
    } else {
        k::PaintText(dl, k::Role::Body, label, ImVec2(x, r.Min.y + 3 * s), 18,
                     t::U32(selected || hovered ? t::text_primary : t::text_muted));
    }
    char text[24];
    if (known)
        std::snprintf(text, sizeof(text), "%s", grouped(std::size_t(std::max(count, 0))).c_str());
    else
        std::snprintf(text, sizeof(text), "-");
    const float w = k::TextWidth(text, k::Role::Small);
    k::PaintText(dl, k::Role::Small, text,
                 ImVec2(std::round(r.Max.x - (10 + w) * s), r.Min.y + 3 * s), 18,
                 t::U32(selected ? t::text_muted : t::text_dim));
    return clicked;
}

// One 28 px list row. Returns 1 for a click, 2 for a click on its star and 3
// for a double-click.
int list_row(const ImRect& rect, const sr::ClipRow& row, bool selected, bool applied,
             bool favorite, bool show_owner, bool& hovered, ImVec4* star_out) {
    const float s = k::Scale();
    ImGui::PushID(int(row.id));
    ImGui::SetCursorScreenPos(rect.Min);
    ImGui::InvisibleButton("##clip-popup-row", rect.GetSize());
    hovered = ImGui::IsItemHovered();
    const ImVec2 star_centre(std::round(rect.Min.x + 14 * s), (rect.Min.y + rect.Max.y) * .5f);
    const ImRect star_rect(ImVec2(star_centre.x - 9 * s, star_centre.y - 9 * s),
                           ImVec2(star_centre.x + 9 * s, star_centre.y + 9 * s));
    if (star_out)
        *star_out = rect4(star_rect);
    const bool star_hover = hovered && ImGui::IsMouseHoveringRect(star_rect.Min, star_rect.Max);
    int clicked = 0;
    if (ImGui::IsItemClicked(0))
        clicked = star_hover ? 2 : 1;
    if (hovered && !star_hover && ImGui::IsMouseDoubleClicked(0))
        clicked = 3;
    ImGui::PopID();
    auto* dl = ImGui::GetWindowDrawList();
    if (selected) {
        dl->AddRectFilled(rect.Min, rect.Max, t::U32(t::button_default), 4 * s);
        dl->AddRect(ImVec2(rect.Min.x + .5f, rect.Min.y + .5f),
                    ImVec2(rect.Max.x - .5f, rect.Max.y - .5f), t::U32(t::accent_default),
                    4 * s, 0, 1.0f);
    } else if (hovered) {
        dl->AddRectFilled(rect.Min, rect.Max, t::U32(t::Mix(t::bg_field, t::button_hover, .55f)),
                          4 * s);
    }
    if (applied)
        dl->AddRectFilled(ImVec2(rect.Min.x + std::round(3 * s), rect.Min.y + 7 * s),
                          ImVec2(rect.Min.x + std::round(5 * s), rect.Max.y - 7 * s),
                          t::U32(t::accent_hover), 1 * s);
    if (favorite || star_hover || hovered)
        clip_ui::star(dl, star_centre, 5.5f * s,
                      t::U32(favorite     ? t::camera_marker_selected
                             : star_hover ? t::text_muted
                                          : t::text_dim),
                      favorite, 1.0f * s);
    // Right: the duration in a fixed column, the badge before it.
    const float width = rect.GetWidth() / s;
    float right = width - 10;
    char duration[24];
    std::snprintf(duration, sizeof(duration), "%.2f s", double(row.duration));
    {
        const float w = k::TextWidth(duration, k::Role::Small);
        k::PaintText(dl, k::Role::Small, duration,
                     ImVec2(std::round(rect.Min.x + (right - w) * s), rect.Min.y + 5 * s), 18,
                     t::U32(t::text_dim));
    }
    right -= 44 + 8;
    const cb::Badge badge = cb::classify(row);
    const float bw = badge_width(badge);
    paint_badge(dl, ImVec2(rect.Min.x + (right - bw) * s, rect.Min.y + 6 * s), badge);
    right -= bw + 8;
    // A decoded clip that loops without a seam (its last frame repeats the
    // first): a quiet gold infinity. Cached metadata only; never decodes.
    if (sr::clip_seamless_state(row.id) == 1) {
        k::PaintInfinity(dl, ImVec2(rect.Min.x + (right - 7) * s, (rect.Min.y + rect.Max.y) * .5f),
                         11 * s, t::U32(t::camera_marker_selected), 1.2f * s);
        const ImRect mark(ImVec2(rect.Min.x + (right - 14) * s, rect.Min.y),
                          ImVec2(rect.Min.x + right * s, rect.Max.y));
        if (hovered && ImGui::IsMouseHoveringRect(mark.Min, mark.Max))
            k::ShowTooltip("Seamless: this clip's last frame matches its first, so it loops "
                           "without a visible seam.");
        right -= 14 + 8;
    }
    // Name, then a subtle owner tag in All heroes & shared.
    const float left = 28;
    const float room = std::max(0.0f, right - left);
    std::string owner;
    if (show_owner && !row.owner.empty())
        owner = row.owner;
    const float owner_width = owner.empty() ? 0 : k::TextWidth(owner.c_str(), k::Role::Small);
    const float name_room = owner.empty() ? room : std::max(room * .6f, room - owner_width - 8);
    const std::string name = clip_ui::fit(row.name, name_room, k::Role::Body);
    const float name_width = k::TextWidth(name.c_str(), k::Role::Body);
    k::PaintText(dl, k::Role::Body, name.c_str(),
                 ImVec2(rect.Min.x + left * s, rect.Min.y + 5 * s), 18,
                 t::U32(selected || hovered ? t::text_primary : t::text_muted));
    if (!owner.empty()) {
        const std::string fitted =
            clip_ui::fit(owner, std::max(0.0f, room - name_width - 8), k::Role::Small);
        if (!fitted.empty())
            k::PaintText(dl, k::Role::Small, fitted.c_str(),
                         ImVec2(std::round(rect.Min.x + (left + name_width + 8) * s),
                                rect.Min.y + 6 * s),
                         18, t::U32(t::text_dim));
    }
    return clicked;
}

// The stick-figure canvas: a dark viewport with a perspective ground grid, a
// soft contact shadow and the skeleton drawn far to near (left blue, right
// gold, centre white).
void draw_stage(ImDrawList* dl, const ImRect& canvas, Popup& popup, bool fresh) {
    const float s = k::Scale();
    dl->AddRectFilledMultiColor(canvas.Min, canvas.Max, t::U32(t::Rgb(ui::rail::STAGE_TOP)),
                                t::U32(t::Rgb(ui::rail::STAGE_TOP)), t::U32(t::bg_window),
                                t::U32(t::bg_window));
    if (popup.pose.positions.empty() || popup.stick.empty() || !(popup.radius > 0))
        return;
    const auto& stick = popup.stick;
    const auto& pos = popup.pose.positions;
    const std::size_t root = std::size_t(stick.bones[std::size_t(std::max(stick.root, 0))]) * 3;
    if (root + 3 > pos.size())
        return;
    const float target[3] = {pos[root], pos[root + 1], popup.height * 0.5f};
    const auto camera = cb::make_camera(popup.orbit, target, popup.radius, canvas.Min.x,
                                        canvas.Min.y, canvas.Max.x, canvas.Max.y, 0.84f);
    if (!camera.valid)
        return;
    dl->PushClipRect(canvas.Min, canvas.Max, true);
    // Ground grid on z = 0 around the character, in world steps so it slides
    // under root motion; lines fade with distance.
    {
        float step = 16.0f;
        while (step * 4.0f < popup.radius)
            step *= 2.0f;
        const int cells = 6;
        const float cx = std::round(target[0] / step) * step;
        const float cy = std::round(target[1] / step) * step;
        const float extent = step * float(cells);
        const int pieces = 8;
        for (int axis = 0; axis < 2; ++axis)
            for (int line = -cells; line <= cells; ++line) {
                for (int piece = 0; piece < pieces; ++piece) {
                    const float u0 = -extent + 2.0f * extent * float(piece) / float(pieces);
                    const float u1 = -extent + 2.0f * extent * float(piece + 1) / float(pieces);
                    float a[3], b[3];
                    const float v = float(line) * step;
                    if (axis == 0) {
                        a[0] = cx + u0, a[1] = cy + v, b[0] = cx + u1, b[1] = cy + v;
                    } else {
                        a[0] = cx + v, a[1] = cy + u0, b[0] = cx + v, b[1] = cy + u1;
                    }
                    a[2] = b[2] = 0.0f;
                    float ax, ay, ad, bx, by, bd;
                    if (!cb::project(camera, a, ax, ay, ad) || !cb::project(camera, b, bx, by, bd))
                        continue;
                    const float mx = (a[0] + b[0]) * .5f - target[0];
                    const float my = (a[1] + b[1]) * .5f - target[1];
                    const float fade =
                        std::clamp(1.0f - std::sqrt(mx * mx + my * my) / extent, 0.0f, 1.0f);
                    if (fade <= 0.02f)
                        continue;
                    ImVec4 col = t::Rgb(0x3a4252, .55f * fade);
                    if (line == 0)
                        col = t::Rgb(0x4a5568, .8f * fade);
                    dl->AddLine(ImVec2(ax, ay), ImVec2(bx, by), t::U32(col), 1.0f);
                }
            }
    }
    // Contact shadow under the pelvis.
    {
        std::array<ImVec2, 28> ring{};
        int count = 0;
        for (int layer = 0; layer < 2; ++layer) {
            count = 0;
            const float r = popup.radius * (layer ? 0.22f : 0.34f);
            for (int i = 0; i < int(ring.size()); ++i) {
                const float angle = 6.2831853f * float(i) / float(ring.size());
                const float p[3] = {pos[root] + std::cos(angle) * r,
                                    pos[root + 1] + std::sin(angle) * r, 0.0f};
                float x, y, depth;
                if (cb::project(camera, p, x, y, depth))
                    ring[std::size_t(count++)] = ImVec2(x, y);
            }
            if (count >= 3)
                dl->AddConvexPolyFilled(ring.data(), count,
                                        t::U32(ImVec4(0, 0, 0, layer ? .34f : .22f)));
        }
    }
    // The skeleton, far to near; far bones a little darker so crossing limbs read.
    cb::project_rig(camera, stick, pos, popup.projected);
    const auto& p = popup.projected;
    if (!p.count) {
        dl->PopClipRect();
        return;
    }
    const float span = std::max(p.max_depth - p.min_depth, 1e-3f);
    const float alpha = fresh ? 1.0f : 0.45f;
    const auto colour = [&](std::size_t kept) {
        const rig::Side side = stick.side[kept];
        ImVec4 c = side == rig::Side::Left    ? t::Rgb(0x6aa2ff)
                   : side == rig::Side::Right ? t::Rgb(ui::rail::CAMERA_MARKER_SELECTED)
                                              : t::Rgb(0xf4f6fa);
        const float fade = 0.62f + 0.38f * (1.0f - (p.depth[kept] - p.min_depth) / span);
        return ImVec4(c.x * fade, c.y * fade, c.z * fade, alpha);
    };
    const float thickness = std::clamp(3.0f * s, 1.5f, 6.0f);
    for (int index : p.order) {
        const std::size_t kept = std::size_t(index);
        const int parent = stick.parent[kept];
        if (!p.visible[kept] || parent < 0 || !p.visible[std::size_t(parent)])
            continue;
        dl->AddLine(ImVec2(p.x[std::size_t(parent)], p.y[std::size_t(parent)]),
                    ImVec2(p.x[kept], p.y[kept]), t::U32(colour(kept)), thickness);
    }
    for (int index : p.order) {
        const std::size_t kept = std::size_t(index);
        if (!p.visible[kept])
            continue;
        const ImVec2 at(p.x[kept], p.y[kept]);
        dl->AddCircleFilled(at, 3.4f * s, t::U32(colour(kept)), 12);
        dl->AddCircleFilled(at, 1.4f * s, t::U32(ImVec4(0.03f, 0.03f, 0.04f, alpha)), 8);
    }
    // Head ring, offset along the neck so it reads as a skull.
    if (stick.head >= 0 && p.visible[std::size_t(stick.head)]) {
        const std::size_t head = std::size_t(stick.head);
        const int neck = stick.parent[head];
        float dx = 0, dy = -1;
        if (neck >= 0 && p.visible[std::size_t(neck)]) {
            dx = p.x[head] - p.x[std::size_t(neck)];
            dy = p.y[head] - p.y[std::size_t(neck)];
            const float length = std::sqrt(dx * dx + dy * dy);
            if (length > 1e-3f)
                dx /= length, dy /= length;
            else
                dx = 0, dy = -1;
        }
        const float pixels =
            std::clamp(popup.radius * 0.11f / std::max(p.depth[head], 1.0f) * camera.focal,
                       5.0f * s, 22.0f * s);
        dl->AddCircle(ImVec2(p.x[head] + dx * pixels * .8f, p.y[head] + dy * pixels * .8f),
                      pixels, t::U32(colour(head)), 24, std::max(1.5f, 2.0f * s));
    }
    dl->PopClipRect();
}

}  // namespace

void clip_popup_pause_preview(RailDesignState& d) noexcept {
    try {
        auto& popup = d.sandbox.clip_popup;
        show_preview(popup, 0, 0, -1, -1);
        popup.scrubbing = false;
        popup.hover_id = 0;
    } catch (...) {
    }
}

void clip_popup_close(RailDesignState& d) noexcept {
    try {
        auto& popup = d.sandbox.clip_popup;
        show_preview(popup, 0, 0, -1, -1);
        popup.open = false;
        popup.embedded = false;
        popup.from_dock = false;
        popup.gesture = 0;
        popup.scrubbing = false;
        popup.hover_id = 0;
        popup.focus = 0;
        popup.focus_source = 0;
        popup.pose_state = -1;
        popup.freeze_sent = false;
        popup.rect = ImVec4();
    } catch (...) {
    }
}

bool OverlayPanel::clip_popup_open() const noexcept {
    return rail_design_ && rail_design_->sandbox.clip_popup.open;
}

bool OverlayPanel::studio_swap_open() const noexcept {
    return rail_design_ && rail_design_->sandbox.swap_uid != 0;
}

void OverlayPanel::escape_rail_drawers() noexcept {
    // Escape first cancels a Curves key, handle, scrub or transport bar drag;
    // the drawers stay open for that press.
    if (timeline_ruler_scrubbing_ || timeline_bar_drag_ != 0) {
        if (timeline_ruler_scrubbing_) {
            if (lite_campath_timeline_)
                lite_shot_time_ = timeline_ruler_scrub_origin_;
            else
                lite_replay_cursor_ = std::int64_t(std::nearbyint(timeline_ruler_scrub_origin_));
            timeline_ruler_scrubbing_ = false;
        }
        if (timeline_bar_drag_ != 0) {
            timeline_view_start_ = timeline_bar_cancel_start_;
            timeline_view_end_ = timeline_bar_cancel_end_;
            timeline_bar_drag_ = 0;
        }
        return;
    }
    if (curve_anim_drag_.active || curve_bezier_drag_.active ||
        curve_camera_ease_drag_.active || curve_scrubbing_ || curve_anim_scrubbing_ ||
        curve_editing()) {
        curve_anim_drag_ = {};
        curve_bezier_drag_ = {};
        curve_camera_ease_drag_ = {};
        if (curve_scrubbing_)
            lite_shot_time_ = curve_scrub_origin_;
        if (curve_scrubbing_ || curve_anim_scrubbing_) {
            curve_scrubbing_ = curve_anim_scrubbing_ = false;
            sr::clear_anim_scrub();
        }
        if (curve_editing()) {
            position_graph_draft_ = position_graph_original_;
            cancel_position_graph();
        }
        return;
    }
    // Escape also restores an expanded Curves workspace before closing drawers.
    if (curve_view_ && curve_fullscreen_) {
        curve_fullscreen_ = false;
        return;
    }
    // Escape also stops the Anim dock's own playback and any scrub.
    stop_anim_transport();
    // Studio overlays dismiss in priority order before Clip Browser & Classic drawers:
    // Settings -> FX filter -> Collab -> Quick Search -> Clip Browser -> Swap model pick -> upward drawer -> Classic.
    const int esc_frame = ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : -1;
    if (studio_settings_open_) {
        studio_settings_open_ = false;
        escape_handled_frame_ = esc_frame;
        return;
    }
    if (studio_fx_filter_open_) {
        studio_fx_filter_open_ = false;
        escape_handled_frame_ = esc_frame;
        return;
    }
    if (studio_collab_open_) {
        // The inline Collab settings page steps back to the list first.
        if (studio_collab_view_ == 1)
            set_studio_collab_view(0);
        else
            studio_collab_open_ = false;
        escape_handled_frame_ = esc_frame;
        return;
    }
    if (studio_palette_open_) {
        studio_palette_open_ = false;
        escape_handled_frame_ = esc_frame;
        return;
    }
    if (rail_design_) {
        auto& fx = rail_design_->sandbox.fx_browser;
        if (fx.open) {
            fx.open = false;
            fx.rect = ImVec4();
            anim_.fx_add_override = false;
            anim_.fx_add_time = -1.0;
            escape_handled_frame_ = esc_frame;
            return;
        }
        auto& popup = rail_design_->sandbox.clip_popup;
        // The popup closes first; its own Escape a moment ago already did.
        if (popup.open) {
            clip_popup_close(*rail_design_);
            escape_handled_frame_ = esc_frame;
            return;
        }
        if (popup.escape_at >= 0 && ImGui::GetCurrentContext() &&
            ImGui::GetTime() - popup.escape_at < 0.35) {
            popup.escape_at = -1;
            escape_handled_frame_ = esc_frame;
            return;
        }
    }
    if (rail_design_ && rail_design_->sandbox.swap_uid != 0) {
        rail_design_->sandbox.swap_index = ~0u;
        rail_design_->sandbox.swap_uid = 0;
        escape_handled_frame_ = esc_frame;
        return;
    }
    if (studio_drawer_tab_ >= 0) {
        studio_drawer_tab_ = -1;
        escape_handled_frame_ = esc_frame;
        return;
    }
    close_rail_drawers();
}

void OverlayPanel::draw_clip_popup(const EditorSnapshot& s) {
    clip_popup_rect_ = ImVec4();
    if (!rail_design_)
        return;
    // In Unified Studio, Browse clips embeds cleanly in-place inside the Right
    // Rig card (draw_studio_clip_browser) rather than opening a floating window.
    if (studio_layout_active(s))
        return;
    auto& d = *rail_design_;
    auto& sandbox = d.sandbox;
    auto& popup = sandbox.clip_popup;
    auto& clips = sandbox.clips;
    if (!popup.open)
        return;
    // The character it browses must still be the drawer's live selection.
    const auto scene_ptr = editor_scene_sandbox_snapshot();
    unsigned index = ~0u;
    if (scene_ptr) {
        const unsigned count =
            std::min<unsigned>(scene_ptr->count, unsigned(ss::kMaxItems));
        for (unsigned at = 0; at < count; ++at)
            if (scene_ptr->items[at].uid == popup.uid && scene_ptr->items[at].rig())
                index = at;
    }
    const bool host = rail_rig_drawer_open() || (popup.from_dock && anim_view_);
    if (!host || rail_picker_mode_ || !s.ready || index == ~0u || sandbox.selected != index) {
        clip_popup_close(d);
        return;
    }
    if (!anim_view_)
        popup.from_dock = false;
    const ss::Item& item = scene_ptr->items[index];
    // While the Anim dock is open (including when opened from its + Add Clip
    // button), building the timeline is the point, so + Add to timeline is
    // primary and double-click / Enter chain the clip onto it; Apply (one
    // looping clip) stays a secondary button. From the Rig drawer alone, Apply
    // leads.
    const bool timeline_first = anim_view_;
    const std::uint32_t uid = popup.uid;
    auto& io = ImGui::GetIO();
    const float sc = k::Scale();
    const double now = ImGui::GetTime();
    const int frame = ImGui::GetFrameCount();
    const bool first = popup.frame < frame - 1 || !popup.placed;
    popup.frame = frame;

    // Geometry: placed beside the character on first draw, then the user's;
    // always inside the display.
    const float display_w = io.DisplaySize.x, display_h = io.DisplaySize.y;
    // The layout this frame: a 3D Preview click lands on the next frame.
    const bool preview = popup.preview_open;
    const float grow = preview ? kPreviewGrow : 0.0f;
    if (!popup.placed || popup.placed_scale != sc) {
        popup.w = std::round(std::min((kDefaultWidth + grow) * sc, display_w - 32 * sc));
        popup.preview_shift = 0;
        popup.h = std::round(std::min(kDefaultHeight * sc, display_h - 32 * sc));
        // Opposite the character when it is on screen: its pelvis projected
        // through the live camera.
        bool character_right = false;
        if (const auto info = sr::rig_info(uid)) {
            const std::size_t bones = info->world_origins.size() / 3;
            if (bones) {
                rig::RingCamera camera;
                for (int axis = 0; axis < 6; ++axis)
                    camera.pose[axis] = s.pose[std::size_t(axis)];
                camera.horizontal_fov = s.horizontal_fov;
                camera.width = display_w;
                camera.height = display_h;
                const std::size_t at = std::min<std::size_t>(1, bones - 1) * 3;
                const double world[3] = {info->world_origins[at], info->world_origins[at + 1],
                                         info->world_origins[at + 2]};
                float x = 0, y = 0;
                if (rig::ring_project(camera, world, x, y))
                    character_right = x > display_w * .5f;
            }
        }
        const ImVec4 drawer = rail_drawer_rect(7);
        const float left_x = std::max(drawer.z, 0.f) + 18 * sc;
        popup.x = character_right ? left_x : display_w - popup.w - 28 * sc;
        popup.y = 84 * sc;
        popup.placed = true;
        popup.placed_scale = sc;
    }
    const float min_w = std::min((kMinWidth + grow) * sc, display_w), min_h = std::min(kMinHeight * sc, display_h);
    popup.w = std::round(std::clamp(popup.w, min_w, std::max(min_w, display_w)));
    popup.h = std::round(std::clamp(popup.h, min_h, std::max(min_h, display_h)));
    popup.x = std::round(std::clamp(popup.x, 0.f, std::max(0.f, display_w - popup.w)));
    popup.y = std::round(std::clamp(popup.y, 0.f, std::max(0.f, display_h - popup.h)));

    // Data: catalog, favorites, filter.
    {
        const auto scene = editor_scene_sandbox_snapshot();
        const std::string dir = scene ? std::string(scene->cache_dir.data()) : std::string();
        clip_ui::favorites_sync(clips, dir);
        const std::string& vpk = sandbox.catalog_cache.catalog().vpk_path;
        auto catalog = sr::clip_catalog(item.model, popup.shared, vpk.c_str());
        if (catalog && (catalog->ready || catalog->failed || !popup.catalog ||
                        popup.catalog->model != catalog->model))
            popup.catalog = catalog;
        if (popup.catalog && popup.catalog->ready && popup.catalog->shared) {
            popup.all_model = popup.catalog->model;
            popup.all_count = popup.catalog->rows.size();
        }
        if (clips.catalog && clips.catalog->ready && clips.catalog->shared &&
            clips.catalog->model == item.model) {
            popup.all_model = clips.catalog->model;
            popup.all_count = clips.catalog->rows.size();
        }
    }
    rebuild(popup, clips);
    const bool ready = popup.catalog && popup.catalog->ready;
    const bool building = !popup.catalog || (!popup.catalog->ready && !popup.catalog->failed) ||
                          popup.catalog->shared != popup.shared;
    // The committed clip (with the drawer's optimistic apply).
    const auto rig_poses = editor_scene_rig_snapshot();
    const rig::Pose* pose = rig_poses ? rig_poses->find(uid) : nullptr;
    std::uint32_t applied = pose ? pose->clip.id : 0u;
    if (clips.pending_uid == uid && clips.pending_id != ~0u && now < clips.pending_until)
        applied = clips.pending_id;
    const bool freezing = clips.freeze.waiting || clips.freeze.streaming;

    // ----- Window -----
    const ImRect win(ImVec2(popup.x, popup.y), ImVec2(popup.x + popup.w, popup.y + popup.h));
    popup.rect = rect4(win);
    clip_popup_rect_ = popup.rect;
    if (first)
        ImGui::SetNextWindowFocus();
    ImGui::SetNextWindowPos(win.Min);
    ImGui::SetNextWindowSize(win.GetSize());
    ImGui::Begin("##clip-popup", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar);
    ImGui::SetWindowFontScale(sc / rail_font_dpi_);
    auto* dl = ImGui::GetWindowDrawList();
    const bool window_hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                                                       ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    const bool window_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    {
        k::DropShadow(dl, win, 12, ImVec4(0, 0, 0, .55f), 28, 10);
        dl->AddRectFilled(win.Min, win.Max, t::U32(t::border_default), 12 * sc);
        dl->AddRectFilled(ImVec2(win.Min.x + 1, win.Min.y + 1), ImVec2(win.Max.x - 1, win.Max.y - 1),
                          t::U32(t::bg_surface), 11 * sc);
    }

    // ----- Title bar: drag to move, X closes -----
    const ImRect title(win.Min, ImVec2(win.Max.x, std::round(win.Min.y + kTitle * sc)));
    popup.title_rect = rect4(title);
    const ImRect close(ImVec2(std::round(title.Max.x - 44 * sc), std::round(title.Min.y + 9 * sc)),
                       ImVec2(std::round(title.Max.x - 16 * sc), std::round(title.Min.y + 37 * sc)));
    popup.close_rect = rect4(close);
    bool close_now = false;
    {
        // Kara's (i) left of the close button: the popup's keys and gestures;
        // the 3D Preview toggle left of it.
        const float info_size = k::kInfoButtonSize * sc;
        const ImVec2 info_at(std::round(close.Min.x - 8 * sc - info_size),
                             std::round((close.Min.y + close.Max.y - info_size) * .5f));
        const ImRect toggle(ImVec2(std::round(info_at.x - (8 + kToggleWidth) * sc), close.Min.y),
                            ImVec2(std::round(info_at.x - 8 * sc), close.Max.y));
        popup.preview_rect = rect4(toggle);
        ImGui::SetCursorScreenPos(title.Min);
        ImGui::InvisibleButton("##clip-popup-title", ImVec2(toggle.Min.x - title.Min.x - 4 * sc,
                                                            title.GetHeight()));
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0, 0.0f)) {
            popup.gesture = 1;
            popup.preview_shift = 0;
            popup.x = std::round(popup.x + io.MouseDelta.x);
            popup.y = std::round(popup.y + io.MouseDelta.y);
        } else if (popup.gesture == 1 && !ImGui::IsItemActive()) {
            popup.gesture = 0;
        }
        ImGui::SetCursorScreenPos(close.Min);
        close_now = ImGui::InvisibleButton("##clip-popup-close", close.GetSize());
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
        // 3D Preview: Dolly Blue while on, a quiet field while off. It widens
        // the popup by the preview column (kept on screen) and narrows it
        // back by the same amount.
        {
            ImGui::SetCursorScreenPos(toggle.Min);
            const bool pressed = ImGui::InvisibleButton("##clip-popup-preview", toggle.GetSize());
            const bool hot = ImGui::IsItemHovered();
            ImVec4 fill = hot ? t::button_hover : t::bg_field, edge = t::border_default,
                   ink = hot ? t::text_primary : t::text_muted;
            if (preview) {
                fill = t::Mix(t::bg_field, t::accent_default, hot ? .34f : .24f);
                edge = t::accent_default;
                ink = t::text_primary;
            }
            dl->AddRectFilled(toggle.Min, toggle.Max, t::U32(fill), 4 * sc);
            dl->AddRect(ImVec2(toggle.Min.x + .5f, toggle.Min.y + .5f),
                        ImVec2(toggle.Max.x - .5f, toggle.Max.y - .5f), t::U32(edge), 4 * sc, 0,
                        sc);
            const ImVec2 dot(std::round(toggle.Min.x + 13 * sc), (toggle.Min.y + toggle.Max.y) * .5f);
            if (preview)
                dl->AddCircleFilled(dot, 3.0f * sc, t::U32(t::accent_hover), 12);
            else
                dl->AddCircle(dot, 3.0f * sc, t::U32(t::text_dim), 12, 1.2f * sc);
            k::PaintText(dl, k::Role::Body, "3D Preview",
                         ImVec2(std::round(toggle.Min.x + 23 * sc), toggle.Min.y + 5 * sc), 18,
                         t::U32(ink));
            if (hot)
                k::ShowTooltip(preview ? "3D Preview on: the stick figure plays the focused clip. "
                                         "Click to hide it and keep the viewport open."
                                       : "Show a 3D stick-figure preview of the focused clip "
                                         "beside the list.");
            if (pressed) {
                popup.preview_open = !preview;
                if (popup.preview_open) {
                    const float wide =
                        std::min(display_w, std::round(popup.w + kPreviewGrow * sc));
                    const float x = std::round(
                        std::clamp(popup.x, 0.f, std::max(0.f, display_w - wide)));
                    popup.preview_shift = popup.x - x;
                    popup.x = x;
                    popup.w = wide;
                } else {
                    popup.w = std::round(popup.w - kPreviewGrow * sc);
                    popup.x = std::round(popup.x + popup.preview_shift);
                    popup.preview_shift = 0;
                }
                popup.gesture = 0;
            }
        }
        ImGui::SetCursorScreenPos(info_at);
        ImGui::InvisibleButton("##clip-popup-info", ImVec2(info_size, info_size));
        const bool info_hover = ImGui::IsItemHovered();
        k::PaintInfoButton(dl, info_at, info_hover);
        if (info_hover)
            k::ShowTooltip(timeline_first
                               ? "Up/Down browse, Enter or double-click adds the clip to the Anim "
                                 "timeline, Esc closes. 3D Preview shows the stick figure: drag "
                                 "to orbit, wheel zooms."
                               : "Up/Down browse, Enter or double-click applies, Esc closes. 3D "
                                 "Preview shows the stick figure: drag to orbit, wheel zooms.");
        // "Browse clips · Abrams".
        const float ty = title.Min.y + 14 * sc;
        k::PaintText(dl, k::Role::Title, "Browse clips", ImVec2(title.Min.x + kPad * sc, ty), 18,
                     t::U32(t::text_primary));
        float x = title.Min.x + (kPad + k::TextWidth("Browse clips", k::Role::Title) + 10) * sc;
        std::string who = std::string("\xC2\xB7  ") + (item.name[0] ? item.name : "Character");
        who = clip_ui::fit(who, std::max(0.0f, (toggle.Min.x - x) / sc - 12), k::Role::Body);
        k::PaintText(dl, k::Role::Body, who.c_str(), ImVec2(std::round(x), ty), 18,
                     t::U32(t::text_muted));
        dl->AddRectFilled(ImVec2(win.Min.x + 1, title.Max.y), ImVec2(win.Max.x - 1, title.Max.y + 1),
                          t::U32(t::border_soft));
    }

    // Columns: the facet rail, the main column (list and deck) and, with 3D
    // Preview on, the stick-figure column.
    const float body_top = std::round(title.Max.y + 16 * sc);
    const float body_bottom = std::round(win.Max.y - 18 * sc);
    const float left_x = std::round(win.Min.x + kPad * sc);
    const float preview_x = std::round(win.Max.x - (kPad + kPreviewWidth) * sc);
    const float main_right =
        preview ? std::round(preview_x - kGap * sc) : std::round(win.Max.x - kPad * sc);
    const float mid_x = std::round(left_x + (kLeftWidth + kGap) * sc);
    const float mid_w = std::max(200.f, (main_right - mid_x) / sc);
    const float body_h = (body_bottom - body_top) / sc;
    // The deck under the list: header, details, Time, playback, Speed and
    // the actions (one row, or two in a narrow popup).
    const float deck_inner = mid_w - 2 * kDeckPad;
    const bool actions_one_row = deck_inner >= kDeckOneRow;
    const float deck_h = 2 * kDeckPad + 18 + 4 + 18 + 10 + 18 + 10 + 30 + 8 + 18 + 12 + 30 +
                         (actions_one_row ? 0.0f : 8 + 30);
    // Column separators.
    dl->AddRectFilled(ImVec2(mid_x - std::round(kGap * .5f * sc), body_top),
                      ImVec2(mid_x - std::round(kGap * .5f * sc) + 1, body_bottom),
                      t::U32(t::border_soft));
    if (preview)
        dl->AddRectFilled(ImVec2(preview_x - std::round(kGap * .5f * sc), body_top),
                          ImVec2(preview_x - std::round(kGap * .5f * sc) + 1, body_bottom),
                          t::U32(t::border_soft));

    // ----- Left pane: scope, favorites, category tree, status -----
    {
        ImGui::SetCursorScreenPos(ImVec2(left_x, body_top));
        ImGui::BeginChild("##clip-popup-left", ImVec2(std::round((kLeftWidth + 10) * sc), body_bottom - body_top),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        k::BeginRegion(ImGui::GetCursorScreenPos(), kLeftWidth);
        k::SectionTitle("Scope");
        k::VGap(6);
        const std::size_t own = popup.catalog ? popup.catalog->own_count : 0;
        const bool own_known = popup.catalog && (popup.catalog->ready || own);
        if (facet_row("##clip-popup-scope-hero", "This hero", int(own), own_known, !popup.shared,
                      -1, false, popup.scope_rect[0])) {
            popup.shared = false;
        }
        const bool all_known = popup.all_model == item.model && popup.all_count;
        if (facet_row("##clip-popup-scope-all", "All heroes & shared", int(popup.all_count),
                      all_known, popup.shared, -1, false, popup.scope_rect[1])) {
            popup.shared = true;
        }
        k::ItemTooltip("Every other hero's clips and the shared animations, retargeted onto this "
                       "character by bone name.");
        k::VGap(4);
        if (facet_row("##clip-popup-favorites", "Favorites", popup.filtered.favorites, true,
                      popup.favorites, -1, true, popup.favorites_rect))
            popup.favorites = !popup.favorites;
        k::VGap(12);
        k::SectionTitle("Category");
        k::VGap(6);
        for (int at = 0; at < cb::kCategoryFacets; ++at) {
            const int facet = kCategoryOrder[at];
            const char* label =
                facet == 0 ? "All" : sr::kClipCategoryLabels[std::size_t(facet - 1)];
            char id[48];
            std::snprintf(id, sizeof(id), "##clip-popup-category-%d", facet);
            if (facet_row(id, label, popup.filtered.category_counts[facet], ready,
                          popup.category == facet, -1, false, popup.category_rect[facet]))
                popup.category = facet;
        }
        k::VGap(12);
        k::SectionTitle("Status");
        k::VGap(6);
        for (int facet = 0; facet < cb::kBadgeFacets; ++facet) {
            char id[48];
            std::snprintf(id, sizeof(id), "##clip-popup-badge-%d", facet);
            if (facet_row(id, "All", popup.filtered.badge_counts[facet], ready,
                          popup.badge == facet, facet - 1, false, popup.badge_rect[facet]))
                popup.badge = facet;
        }
        const float used = k::EndRegion();
        ImGui::SetCursorPosY(used * sc);
        ImGui::Dummy(ImVec2(1, 1));
        ImGui::EndChild();
    }

    // ----- Middle pane: search, count and the virtualized list -----
    std::uint32_t hovered_id = 0;
    int clicked_index = -1;
    bool apply_index = false;
    bool search_active = false;
    bool list_hovered = false;
    {
        k::BeginRegion(ImVec2(mid_x, body_top), mid_w);
        k::BeginRow(30, 10);
        constexpr float count_width = 84;
        // The clear x sits inside the field, under the text input's own hit
        // box: take its click before the field (which then starts empty).
        const auto clear_box = [sc](const ImVec4& f) {
            return ImRect(ImVec2(f.z - 28 * sc, f.y + 5 * sc), ImVec2(f.z - 8 * sc, f.w - 5 * sc));
        };
        if (popup.search[0] && popup.search_rect.z > popup.search_rect.x && window_hovered &&
            ImGui::IsMouseClicked(0) &&
            clear_box(popup.search_rect).Contains(io.MousePos)) {
            popup.search[0] = 0;
            if (ImGui::GetActiveID())
                ImGui::ClearActiveID();
        }
        k::InputField("##clip-popup-search", popup.search, int(sizeof(popup.search)),
                      k::Avail() - count_width - 10);
        search_active = ImGui::IsItemActive();
        const ImRect field = snap(ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()));
        popup.search_rect = rect4(field);
        if (!popup.search[0] && !search_active) {
            char hint[64];
            if (ready)
                std::snprintf(hint, sizeof(hint), "Search %s clips",
                              grouped(popup.catalog->rows.size()).c_str());
            else
                std::snprintf(hint, sizeof(hint), "Search clips");
            k::PaintText(dl, k::Role::BodyMedium, hint,
                         ImVec2(field.Min.x + 13 * sc, field.Min.y + 6 * sc), 18,
                         t::U32(t::text_dim));
        }
        if (popup.search[0]) {
            // Clear (x) inside the field's right edge.
            const ImRect clear = clear_box(popup.search_rect);
            const bool hot = window_hovered && clear.Contains(io.MousePos);
            if (hot)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            const ImVec2 c((clear.Min.x + clear.Max.x) * .5f, (clear.Min.y + clear.Max.y) * .5f);
            if (hot)
                dl->AddCircleFilled(c, 9 * sc, t::U32(t::button_hover), 16);
            const float arm = 3.5f * sc;
            const ImU32 ink = t::U32(hot ? t::text_primary : t::text_muted);
            dl->AddLine(ImVec2(c.x - arm, c.y - arm), ImVec2(c.x + arm, c.y + arm), ink, 1.4f * sc);
            dl->AddLine(ImVec2(c.x - arm, c.y + arm), ImVec2(c.x + arm, c.y - arm), ink, 1.4f * sc);
        }
        {
            char text[48];
            if (ready || popup.catalog)
                std::snprintf(text, sizeof(text), "%s clip%s",
                              grouped(popup.filtered.visible.size()).c_str(),
                              popup.filtered.visible.size() == 1 ? "" : "s");
            else
                std::snprintf(text, sizeof(text), "-");
            k::Text(text, t::text_muted, k::Role::Small, 18, count_width, k::Align::Right);
        }
        k::EndRow();
        k::VGap(10);
        const float list_h = std::max(60.f, body_h - k::CursorY() - kDeckGap - deck_h);
        const ImRect box = snap(k::Place(0, list_h));
        k::EndRegion();
        popup.list_rect = rect4(box);
        dl->AddRectFilled(box.Min, box.Max, t::U32(t::bg_field), 6 * sc);
        list_hovered = ImGui::IsMouseHoveringRect(box.Min, box.Max) && window_hovered;
        const int count = int(popup.filtered.visible.size());
        popup.first_row_rect = popup.first_star_rect = ImVec4();
        if (!count) {
            const char* text = !popup.catalog || (!popup.catalog->ready && !popup.catalog->failed)
                                   ? "Reading this character's clips..."
                               : popup.catalog->failed ? "Clips are unavailable for this model."
                               : popup.favorites       ? "No favorite clips here yet. Click a star."
                                                       : "No clips match these filters.";
            const float w = k::TextWidth(text, k::Role::Small);
            k::PaintText(dl, k::Role::Small, text,
                         ImVec2(std::round(box.Min.x + (box.GetWidth() / sc - w) * .5f * sc),
                                box.Min.y + 18 * sc),
                         18, t::U32(t::text_dim));
        } else {
            ImGui::SetCursorScreenPos(ImVec2(box.Min.x + 4 * sc, box.Min.y + 4 * sc));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 8 * sc);
            ImGui::BeginChild("##clip-popup-list",
                              ImVec2(box.GetWidth() - 6 * sc, box.GetHeight() - 8 * sc),
                              ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
            const float row_h = std::round(kRowHeight * sc);
            if (popup.scroll_to_cursor && popup.cursor >= 0) {
                const float top = popup.cursor * row_h;
                const float scroll = ImGui::GetScrollY();
                const float view = ImGui::GetWindowHeight();
                if (top < scroll)
                    ImGui::SetScrollY(top);
                else if (top + row_h > scroll + view)
                    ImGui::SetScrollY(top + row_h - view);
                popup.scroll_to_cursor = false;
            }
            const float usable = ImGui::GetContentRegionAvail().x - 4 * sc;
            ImGuiListClipper clipper;
            clipper.Begin(count, row_h);
            bool first_row = true;
            while (clipper.Step()) {
                for (int at = clipper.DisplayStart; at < clipper.DisplayEnd; ++at) {
                    const auto& row = popup.catalog->rows[popup.filtered.visible[std::size_t(at)]];
                    const ImVec2 min = ImGui::GetCursorScreenPos();
                    const ImRect rect(ImVec2(std::round(min.x), std::round(min.y)),
                                      ImVec2(std::round(min.x + usable), std::round(min.y + row_h)));
                    bool hovered = false;
                    ImVec4 star{};
                    const int click = list_row(rect, row, at == popup.cursor, row.id == applied,
                                               clips.favorites.count(row.id) != 0, popup.shared,
                                               hovered, &star);
                    ImGui::SetCursorScreenPos(ImVec2(min.x, min.y + row_h));
                    if (first_row) {
                        popup.first_row_rect = rect4(rect);
                        popup.first_star_rect = star;
                        first_row = false;
                    }
                    if (hovered && list_hovered)
                        hovered_id = row.id;
                    if (click == 2)
                        clip_ui::toggle_favorite(clips, row.id);
                    else if (click == 1)
                        clicked_index = at;
                    else if (click == 3)
                        clicked_index = at, apply_index = true;
                }
            }
            clipper.End();
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
        }
    }

    // ----- Keyboard and selection -----
    const bool keys = window_focused || window_hovered;
    if (keys && popup.catalog && !popup.filtered.visible.empty()) {
        const int count = int(popup.filtered.visible.size());
        int step = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
            step = 1;
        else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
            step = -1;
        if (step) {
            int start = popup.cursor;
            if (start < 0 && hovered_id)
                for (int at = 0; at < count; ++at)
                    if (popup.catalog->rows[popup.filtered.visible[std::size_t(at)]].id == hovered_id)
                        start = at;
            popup.cursor = start < 0 ? (step > 0 ? 0 : count - 1)
                                     : std::clamp(start + step, 0, count - 1);
            popup.selected = popup.catalog->rows[popup.filtered.visible[std::size_t(popup.cursor)]].id;
            popup.scroll_to_cursor = true;
            popup.hover_id = 0;
            hovered_id = 0;
        }
        if (popup.cursor >= 0 && !search_active &&
            (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
             ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
            clicked_index = popup.cursor;
            apply_index = true;
        }
    }
    if (clicked_index >= 0 && clicked_index < int(popup.filtered.visible.size())) {
        popup.cursor = clicked_index;
        popup.selected = popup.catalog->rows[popup.filtered.visible[std::size_t(clicked_index)]].id;
        // A click shows its row at once (no hover delay).
        popup.hover_since = now - kHoverDelay;
    }

    // ----- Focus: hovered row, else the selection, else the committed clip -----
    if (popup.freeze_sent && !freezing) {
        popup.freeze_sent = false;
        popup.selected = 0;
        popup.cursor = -1;
    }
    {
        if (hovered_id != popup.hover_id) {
            popup.hover_id = hovered_id;
            popup.hover_since = now;
        }
        std::uint32_t want = popup.focus;
        int source = popup.focus_source;
        if (hovered_id) {
            if (now - popup.hover_since >= kHoverDelay || popup.selected == hovered_id) {
                want = hovered_id;
                source = 1;
            }
        } else if (popup.selected && popup.selected != applied) {
            want = popup.selected;
            source = 2;
        } else if (applied) {
            want = applied;
            source = 3;
        } else {
            want = 0;
            source = 0;
        }
        if (want != popup.focus) {
            popup.focus = want;
            popup.clock = 0;
            popup.scrubbing = false;
            popup.tie_motion_user_override = false;
            popup.tie_motion_auto_id = 0;
            if (source != 1 && want) {
                const auto timeline = editor_scene_anim_snapshot();
                anim::ClipLayer layers[2];
                const std::size_t count =
                    timeline ? anim::clip_layers(*timeline, uid, anim_panel_time(), layers) : 0u;
                if (count) {
                    const std::size_t dom = count == 2 && layers[1].weight >= 0.5f ? 1 : 0;
                    if (!layers[dom].hold && layers[dom].strip &&
                        layers[dom].strip->clip_id == want) {
                        popup.loop = layers[dom].strip->loop;
                        popup.in_place = layers[dom].strip->in_place;
                        popup.tie_motion_user_override = true;
                    }
                }
            }
        }
        popup.focus_source = source;
        // Auto-default "Tie motion" ON for locomotion clips (runs, walks, dashes,
        // slides) and OFF for idles/emotes once the clip's metadata lands.
        if (popup.focus && !popup.tie_motion_user_override &&
            popup.tie_motion_auto_id != popup.focus) {
            const sr::ClipMotionInfo mi = sr::clip_motion_info(popup.focus);
            if (mi.state >= 0) {
                popup.in_place = !mi.default_tie;
                popup.tie_motion_auto_id = popup.focus;
            }
        }
    }
    const sr::ClipRow* focus_row = find_row(popup, popup.focus);
    float duration = focus_row ? focus_row->duration : 0.0f;
    if (popup.pose_id == popup.focus && popup.pose_state == int(sr::ClipPoseState::Ready) &&
        popup.pose.duration > 0)
        duration = popup.pose.duration;

    // ----- Clock and the live previews -----
    {
        sr::ClipStatus status{};
        // The committed clip on its own clock: follow it.
        if (popup.focus_source == 3 && sr::clip_status(uid, status) && status.clip_id == applied &&
            !status.preview)
            popup.clock = status.time;
        else if (popup.playing && !popup.scrubbing && !freezing && popup.focus)
            popup.clock += double(std::clamp(io.DeltaTime, 0.0f, 0.1f)) * double(popup.speed);
        if (duration > 0) {
            if (!popup.loop)
                popup.clock = std::clamp(popup.clock, 0.0, double(duration));
            else if (popup.in_place && popup.clock >= double(duration))
                popup.clock = std::fmod(popup.clock, double(duration));
            else if (popup.clock > double(rig::kClipMaxTime) * .5)
                popup.clock = std::fmod(popup.clock, double(duration));
        }
        popup.clock = std::clamp(popup.clock, 0.0, double(rig::kClipMaxTime));
        // In game: the popup's clip on its clock, except the committed clip
        // left to play by itself.
        if (popup.focus && popup.focus_source != 3)
            show_preview(popup, uid, popup.focus, float(popup.clock), popup.in_place ? 1 : 0);
        else if (!freezing)
            show_preview(popup, 0, 0, -1, -1);
        // Stick figure: the silhouette of this character, then the frame.
        const auto info = sr::rig_info(uid);
        if (info && (popup.stick_uid != uid || popup.stick.skeleton_size != info->parents.size())) {
            popup.stick = cb::build_stick_rig(info->parents, info->classes);
            popup.stick_uid = uid;
            // Frame on the character's live pose: stable while clips change.
            const auto bounds = cb::stick_bounds(popup.stick, info->world_origins);
            popup.radius = bounds.valid ? std::max(bounds.radius(), 12.0f) : 0.0f;
            popup.height = bounds.valid ? bounds.max[2] - bounds.min[2] : 0.0f;
        }
        if (popup.focus && info) {
            const auto started = std::chrono::steady_clock::now();
            const auto state = sr::sample_clip_pose(uid, popup.focus, popup.clock, popup.loop,
                                                    popup.in_place, popup.pose);
            popup.sample_ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - started)
                                  .count();
            if (state == sr::ClipPoseState::Ready) {
                popup.pose_id = popup.focus;
                popup.pose_state = int(state);
                if (!(popup.radius > 0)) {
                    const auto bounds = cb::stick_bounds(popup.stick, popup.pose.positions);
                    popup.radius = bounds.valid ? std::max(bounds.radius(), 12.0f) : 0.0f;
                    popup.height = bounds.valid ? bounds.max[2] : 0.0f;
                }
            } else if (popup.pose_id != popup.focus || state == sr::ClipPoseState::Failed) {
                popup.pose_state = int(state);
            }
        } else if (!popup.focus) {
            // Nothing to show: no stale figure under the empty-state hint.
            popup.pose_state = -1;
            popup.pose_id = 0;
            popup.pose.positions.clear();
            popup.projected = cb::Projected{};
        }
    }

    // ----- 3D Preview column: the stick-figure stage alone -----
    const bool fresh =
        popup.pose_id == popup.focus && popup.pose_state == int(sr::ClipPoseState::Ready);
    popup.canvas_rect = ImVec4();
    if (preview) {
        const ImRect canvas = snap(ImRect(ImVec2(preview_x, body_top),
                                          ImVec2(preview_x + kPreviewWidth * sc, body_bottom)));
        popup.canvas_rect = rect4(canvas);
        draw_stage(dl, canvas, popup, fresh || popup.pose_state == int(sr::ClipPoseState::Loading));
        dl->AddRect(ImVec2(canvas.Min.x + .5f, canvas.Min.y + .5f),
                    ImVec2(canvas.Max.x - .5f, canvas.Max.y - .5f), t::U32(t::border_default),
                    0.0f, 0, 1.0f);
        // Orbit: drag, wheel zoom, double-click reset.
        ImGui::SetCursorScreenPos(canvas.Min);
        ImGui::InvisibleButton("##clip-popup-canvas", canvas.GetSize());
        const bool canvas_hover = ImGui::IsItemHovered();
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0, 0.0f)) {
            popup.gesture = 3;
            cb::orbit_drag(popup.orbit, io.MouseDelta.x, io.MouseDelta.y, sc);
        } else if (popup.gesture == 3 && !ImGui::IsItemActive()) {
            popup.gesture = 0;
        }
        if (canvas_hover && ImGui::IsMouseDoubleClicked(0))
            cb::orbit_reset(popup.orbit);
        if (canvas_hover && io.MouseWheel != 0.0f) {
            cb::orbit_wheel(popup.orbit, io.MouseWheel);
            io.MouseWheel = 0.0f;
        }
        // Captions live inside the stage: its state, or the orbit hint.
        {
            const char* state = nullptr;
            if (!sr::rig_info(uid))
                state = "This character is not live yet.";
            else if (!popup.focus)
                state = "Hover or select a clip to preview it.";
            else if (popup.pose_state == int(sr::ClipPoseState::Failed))
                state = "This clip cannot play on this character.";
            else if (popup.pose_state == int(sr::ClipPoseState::Loading) || !fresh)
                state = "Decoding...";
            if (state) {
                const float w = k::TextWidth(state, k::Role::Small);
                const bool centred =
                    !popup.focus || popup.pose_state == int(sr::ClipPoseState::Failed);
                const ImVec2 at =
                    centred ? ImVec2(std::round(canvas.Min.x +
                                                (canvas.GetWidth() / sc - w) * .5f * sc),
                                     std::round(canvas.Min.y + canvas.GetHeight() * .5f - 9 * sc))
                            : ImVec2(canvas.Min.x + 10 * sc, canvas.Min.y + 8 * sc);
                k::PaintText(dl, k::Role::Small, state, at, 18, t::U32(t::text_muted));
            } else {
                const char* hint = "Drag to orbit \xC2\xB7 Wheel to zoom";
                const float w = k::TextWidth(hint, k::Role::Small);
                k::PaintText(dl, k::Role::Small, hint,
                             ImVec2(std::round(canvas.Min.x + (canvas.GetWidth() / sc - w) * .5f * sc),
                                    std::round(canvas.Max.y - 26 * sc)),
                             18, t::U32(t::text_dim));
            }
        }
    }

    // ----- The deck: details, Time, playback, Speed and the actions -----
    bool apply = apply_index && !timeline_first;
    bool chain = apply_index && timeline_first;
    bool freeze = false;
    {
        const ImRect deck = snap(ImRect(ImVec2(mid_x, body_bottom - deck_h * sc),
                                        ImVec2(mid_x + mid_w * sc, body_bottom)));
        popup.deck_rect = rect4(deck);
        dl->AddRectFilled(deck.Min, deck.Max, t::U32(t::bg_field), 6 * sc);
        dl->AddRect(ImVec2(deck.Min.x + .5f, deck.Min.y + .5f),
                    ImVec2(deck.Max.x - .5f, deck.Max.y - .5f), t::U32(t::border_default), 6 * sc,
                    0, 1.0f);
        k::BeginRegion(ImVec2(std::round(deck.Min.x + kDeckPad * sc),
                              std::round(deck.Min.y + kDeckPad * sc)),
                       deck_inner);
        // Header: the clip's name and its status badge.
        {
            const cb::Badge badge = focus_row ? cb::classify(*focus_row) : cb::Badge::Ok;
            const float bw = focus_row ? badge_width(badge) : 0.0f;
            k::BeginRow(18, 8);
            const char* name = focus_row ? focus_row->name.c_str() : "No clip";
            const std::string fitted =
                clip_ui::fit(name, k::Avail() - (bw ? bw + 8 : 0), k::Role::BodyMedium);
            k::Text(fitted.c_str(), focus_row ? t::text_primary : t::text_dim,
                    k::Role::BodyMedium, 18, k::HUG);
            if (focus_row) {
                k::ItemTooltip(focus_row->path.c_str());
                k::Spring(bw);
                const ImRect r = k::Place(bw, 16);
                paint_badge(dl, r.Min, badge);
            }
            k::EndRow();
        }
        k::VGap(4);
        // Details: owner, frames, duration and the bone match.
        {
            char line[192];
            if (focus_row) {
                const std::uint32_t frames =
                    fresh && popup.pose.frames ? popup.pose.frames : focus_row->frames;
                char bones[64];
                if (fresh && popup.pose.bones)
                    std::snprintf(bones, sizeof(bones), "%u / %u bones%s", popup.pose.matched,
                                  popup.pose.bones, popup.pose.retargeted ? " (retargeted)" : "");
                else
                    std::snprintf(bones, sizeof(bones), "Bones -");
                std::snprintf(line, sizeof(line),
                              "%s  \xC2\xB7  %u frame%s  \xC2\xB7  %.2f s  \xC2\xB7  %s",
                              focus_row->owner.empty() ? (item.name[0] ? item.name : "Own")
                                                       : focus_row->owner.c_str(),
                              frames, frames == 1 ? "" : "s", double(duration), bones);
            } else {
                std::snprintf(line, sizeof(line), "%s",
                              building ? "Indexing this character's clips..."
                                       : "Hover or select a clip to preview it.");
            }
            k::BeginRow(18, 8);
            const std::string fitted_line = clip_ui::fit(line, k::Avail(), k::Role::Small);
            k::Text(fitted_line.c_str(), t::text_muted, k::Role::Small, 18, k::HUG);
            if (focus_row)
                k::ItemTooltip(focus_row->path.c_str());
            k::EndRow();
        }
        k::VGap(10);
        const bool active = popup.focus != 0;
        // Time: the Kara slider line (drag the track or the readout, double-
        // click the readout to type a time).
        {
            const float shown_max = std::max(duration, 0.01f);
            float shown = duration > 0 ? float(std::fmod(popup.clock, double(shown_max))) : 0.0f;
            if (!popup.loop)
                shown = std::min(float(popup.clock), shown_max);
            f::SliderOpts opts;
            const std::uint32_t frames = focus_row ? focus_row->frames : 0u;
            opts.snapStep = frames > 1 && duration > 0 ? duration / float(frames - 1) : 0.0f;
            opts.disabled = !active || duration <= 0 || popup.focus_source == 3;
            const f::Edit e = f::SliderLine("Time##clip-popup-time", &shown, 0.0f, shown_max,
                                            "%.2f s", 40, 0, opts);
            if ((e.active || e.changed) && !opts.disabled) {
                popup.scrubbing = e.active;
                popup.clock = double(std::clamp(shown, 0.0f, duration));
            } else if (popup.scrubbing && !e.active) {
                popup.scrubbing = false;
            }
        }
        k::VGap(10);
        // Play / Pause, Loop, Tie motion.
        {
            k::BeginRow(30, 10);
            const bool play = !popup.playing;
            if (k::Button(play ? "Play##clip-popup-play" : "Pause##clip-popup-play", 64,
                          k::Btn::Secondary, !active || popup.focus_source == 3))
                popup.playing = !popup.playing;
            const bool loop_changed = k::Checkbox("Loop##clip-popup-loop", &popup.loop, !active);
            k::HGap(4);
            bool tie_motion = !popup.in_place;
            const bool in_place_changed =
                k::Checkbox("Tie motion###clip-popup-in-place", &tie_motion, !active);
            if (in_place_changed) {
                popup.in_place = !tie_motion;
                popup.tie_motion_user_override = true;
            }
            const sr::ClipMotionInfo mi = active ? sr::clip_motion_info(popup.focus)
                                                 : sr::ClipMotionInfo{};
            if (mi.state >= 1) {
                char tip[192];
                const char* src = mi.state == 1 ? "native root motion"
                                  : mi.state == 2 ? "foot-plant stride"
                                                  : "velocity profile";
                std::snprintf(tip, sizeof(tip),
                              "Moves the character across the ground with this clip (%s, %.0f u/s). "
                              "Uncheck to keep the character in place.",
                              src, double(mi.speed));
                k::ItemTooltip(tip);
            } else {
                k::ItemTooltip("Moves the character across the ground with the clip's locomotion. "
                               "Auto-checked on runs, walks, dashes and slides; unchecked on idles.");
            }
            if (active && !popup.in_place && mi.state >= 1) {
                char tag[64];
                const char* src = mi.state == 1 ? "Native"
                                  : mi.state == 2 ? "Foot-plant"
                                                  : "Velocity";
                std::snprintf(tag, sizeof(tag), "%s \xC2\xB7 %.0f u/s", src, double(mi.speed));
                const float tw = k::TextWidth(tag, k::Role::Small);
                if (k::Avail() >= tw + 6.0f) {
                    k::Spring(tw);
                    k::Text(tag, t::text_muted, k::Role::Small, 30, tw);
                }
            } else if (active && !popup.in_place && mi.state == 0) {
                const char* tag = "Stationary";
                const float tw = k::TextWidth(tag, k::Role::Small);
                if (k::Avail() >= tw + 6.0f) {
                    k::Spring(tw);
                    k::Text(tag, t::text_dim, k::Role::Small, 30, tw);
                }
            }
            k::EndRow();
            // The clip already on the character answers at once: its Anim
            // strip currently under the playhead (not on a hover preview or in
            // a gap), else its committed clip.
            if ((loop_changed || in_place_changed) && active && !d.measuring &&
                popup.focus_source != 1) {
                const auto timeline = editor_scene_anim_snapshot();
                anim::ClipLayer layers[2];
                const std::size_t count =
                    timeline ? anim::clip_layers(*timeline, uid, anim_panel_time(), layers) : 0u;
                int at = -1;
                if (count) {
                    const std::size_t dom = count == 2 && layers[1].weight >= 0.5f ? 1 : 0;
                    if (!layers[dom].hold && layers[dom].index < timeline->strips.size() &&
                        timeline->strips[layers[dom].index].clip_id == popup.focus)
                        at = int(layers[dom].index);
                }
                if (at >= 0) {
                    const anim::Strip& strip = timeline->strips[std::size_t(at)];
                    clip_ui::edit_strip(d, strip, at, loop_changed ? popup.loop : strip.loop,
                                        in_place_changed ? popup.in_place : strip.in_place,
                                        strip.speed);
                } else if (popup.focus_source == 3 && applied && applied == popup.focus) {
                    const bool paused = pose && pose->clip.id == applied && pose->clip.paused;
                    clip_ui::send(d, index, applied, float(popup.clock), popup.speed, popup.loop,
                                  popup.in_place, paused, false);
                }
            }
        }
        k::VGap(8);
        {
            f::SliderOpts opts = f::Resets(1.0f, f::Map::Log);
            opts.disabled = !active;
            f::SliderLine("Speed##clip-popup-speed", &popup.speed, rig::kClipSpeedMin,
                          rig::kClipSpeedMax, "%.2fx", 40, 0, opts);
            popup.speed = std::clamp(popup.speed, rig::kClipSpeedMin, rig::kClipSpeedMax);
        }
        k::VGap(12);
        // The actions: + Add to timeline / Apply first by context, then Freeze
        // to pose and Close; one row, or two in a narrow popup.
        {
            const std::uint32_t target = popup.selected ? popup.selected : popup.focus;
            const auto apply_button = [&](float w) {
                if (k::Button("Apply##clip-popup-apply", w,
                              timeline_first ? k::Btn::Secondary : k::Btn::Primary, !target))
                    apply = true;
                k::ItemTooltip("Plays this clip on the character with these Loop, Tie motion and "
                               "Speed settings, as one undo step.");
            };
            const auto chain_button = [&](float w) {
                if (k::Button(timeline_first ? "+ Add to timeline###clip-popup-chain"
                                             : "+ Chain###clip-popup-chain",
                              w, timeline_first ? k::Btn::Primary : k::Btn::Secondary, !target))
                    chain = true;
                popup.chain_rect = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                          ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
                k::ItemTooltip(clip_ui::chain_tooltip(d, uid).c_str());
            };
            const auto freeze_button = [&](float w) {
                if (k::Button(freezing ? "Freezing...##clip-popup-freezing"
                              : actions_one_row ? "Freeze###clip-popup-freeze"
                                                : "Freeze to pose###clip-popup-freeze",
                              w, k::Btn::Secondary, !popup.focus || freezing))
                    freeze = true;
                k::ItemTooltip("Freeze to pose: bakes the frame on screen into bone overrides "
                               "(at most 64) on the Idle or Bind base, as one undo step.");
            };
            const auto close_button = [&](float w) {
                if (k::Button("Close##clip-popup-close-button", w, k::Btn::Secondary))
                    close_now = true;
            };
            constexpr float close_w = 58;
            const float freeze_w = freezing ? 72.0f : 64.0f;
            const float second_w = timeline_first ? 62.0f : 74.0f;
            k::BeginRow(30, 6);
            if (actions_one_row) {
                const float first_w = k::Avail() - second_w - freeze_w - close_w - 18;
                if (timeline_first) {
                    chain_button(first_w);
                    apply_button(second_w);
                } else {
                    apply_button(first_w);
                    chain_button(second_w);
                }
                freeze_button(freeze_w);
                close_button(close_w);
                k::EndRow();
            } else {
                const float half = (k::Avail() - 6) / 2;
                if (timeline_first) {
                    chain_button(half);
                    apply_button(half);
                } else {
                    apply_button(half);
                    chain_button(half);
                }
                k::EndRow();
                k::VGap(8);
                k::BeginRow(30, 6);
                freeze_button(k::Avail() - close_w - 6);
                close_button(close_w);
                k::EndRow();
            }
        }
        k::EndRegion();
    }

    // ----- Resize grip -----
    {
        const ImRect grip(ImVec2(win.Max.x - 18 * sc, win.Max.y - 18 * sc), win.Max);
        popup.resize_rect = rect4(grip);
        ImGui::SetCursorScreenPos(grip.Min);
        ImGui::InvisibleButton("##clip-popup-resize", grip.GetSize());
        const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0, 0.0f)) {
            popup.gesture = 2;
            popup.preview_shift = 0;
            popup.w = std::round(popup.w + io.MouseDelta.x);
            popup.h = std::round(popup.h + io.MouseDelta.y);
        } else if (popup.gesture == 2 && !ImGui::IsItemActive()) {
            popup.gesture = 0;
        }
        if (hot)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
        const ImU32 ink = t::U32(hot ? t::text_muted : t::text_dim);
        for (int line = 1; line <= 3; ++line) {
            const float o = float(line) * 4 * sc;
            dl->AddLine(ImVec2(win.Max.x - 6 * sc - o, win.Max.y - 6 * sc),
                        ImVec2(win.Max.x - 6 * sc, win.Max.y - 6 * sc - o), ink, 1.0f);
        }
    }
    // Escape closes the popup (its search field keeps Escape for itself).
    if ((window_focused || window_hovered) && !search_active &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        close_now = true;
        popup.escape_at = now;
    }
    ImGui::End();

    // ----- Commits -----
    const std::uint32_t target = popup.selected ? popup.selected : popup.focus;
    if (apply && target) {
        const std::uint32_t id = apply_index && popup.cursor >= 0
                                     ? popup.catalog->rows[popup.filtered.visible[std::size_t(
                                                               popup.cursor)]].id
                                     : target;
        if (clip_ui::send(d, index, id, 0.0f, popup.speed, popup.loop, popup.in_place, false,
                          false)) {
            clip_ui::note_applied(clips, uid, id, now);
            popup.selected = id;
            popup.playing = true;
        }
    }
    // + Chain keeps the popup open, so a run of clicks builds the chain live.
    if (chain && target) {
        const std::uint32_t id = popup.cursor >= 0 &&
                                         popup.cursor < int(popup.filtered.visible.size())
                                     ? popup.catalog->rows[popup.filtered.visible[std::size_t(
                                                               popup.cursor)]].id
                                     : target;
        if (clip_ui::chain(d, index, uid, id, popup.speed, popup.loop, popup.in_place))
            popup.selected = id;
    }
    if (freeze && popup.focus && !freezing) {
        // Hold the frame on screen (the runtime solves the shown pose), then
        // stream it like the drawer's Freeze to pose.
        popup.playing = false;
        show_preview(popup, uid, popup.focus, float(popup.clock), popup.in_place ? 1 : 0);
        clips.freeze = SandboxUiState::Clips::Freeze{};
        clips.freeze.uid = uid;
        clips.freeze.index = index;
        clips.freeze.waiting = true;
        clips.freeze.deadline = now + 3.0;
        sr::request_clip_freeze(uid);
        popup.freeze_sent = true;
    }
    if (close_now)
        clip_popup_close(d);
}

void OverlayPanel::draw_studio_clip_browser(const EditorSnapshot& s, ImVec2 origin, float width,
                                            float height) {
    if (!rail_design_)
        return;
    auto& d = *rail_design_;
    auto& sandbox = d.sandbox;
    auto& popup = sandbox.clip_popup;
    auto& clips = sandbox.clips;
    if (!popup.open)
        return;
    popup.embedded = true;
    const auto scene_ptr = editor_scene_sandbox_snapshot();
    unsigned index = ~0u;
    if (scene_ptr) {
        const unsigned count =
            std::min<unsigned>(scene_ptr->count, unsigned(ss::kMaxItems));
        for (unsigned at = 0; at < count; ++at)
            if (scene_ptr->items[at].uid == popup.uid && scene_ptr->items[at].rig())
                index = at;
    }
    // Keep the embedded Studio Clip Browser open across transient `!s.ready`
    // dips while commands round-trip; only close if the picker opened, the hero
    // disappeared, or selection moved to another object.
    if (rail_picker_mode_ || (scene_ptr && (index == ~0u || sandbox.selected != index))) {
        clip_popup_close(d);
        return;
    }
    if (!scene_ptr || index == ~0u)
        return;
    if (!anim_view_)
        popup.from_dock = false;
    const ss::Item& item = scene_ptr->items[index];
    const bool timeline_first = anim_view_;
    const std::uint32_t uid = popup.uid;
    auto& io = ImGui::GetIO();
    const float sc = k::Scale();
    const double now = ImGui::GetTime();
    popup.frame = ImGui::GetFrameCount();
    popup.rect = ImVec4(origin.x, origin.y, origin.x + width * sc, origin.y + height * sc);
    auto* dl = ImGui::GetWindowDrawList();
    const bool window_hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                                                       ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    const bool window_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);

    // Sync catalog, favorites and filtered rows.
    {
        const std::string dir = scene_ptr ? std::string(scene_ptr->cache_dir.data()) : std::string();
        clip_ui::favorites_sync(clips, dir);
        const std::string& vpk = sandbox.catalog_cache.catalog().vpk_path;
        auto catalog = sr::clip_catalog(item.model, popup.shared, vpk.c_str());
        if (catalog && (catalog->ready || catalog->failed || !popup.catalog ||
                        popup.catalog->model != catalog->model))
            popup.catalog = catalog;
        if (popup.catalog && popup.catalog->ready && popup.catalog->shared) {
            popup.all_model = popup.catalog->model;
            popup.all_count = popup.catalog->rows.size();
        }
        if (clips.catalog && clips.catalog->ready && clips.catalog->shared &&
            clips.catalog->model == item.model) {
            popup.all_model = clips.catalog->model;
            popup.all_count = clips.catalog->rows.size();
        }
    }
    rebuild(popup, clips);
    const bool ready = popup.catalog && popup.catalog->ready;
    const bool building = !popup.catalog || (!popup.catalog->ready && !popup.catalog->failed) ||
                          popup.catalog->shared != popup.shared;
    const auto rig_poses = editor_scene_rig_snapshot();
    const rig::Pose* pose = rig_poses ? rig_poses->find(uid) : nullptr;
    std::uint32_t applied = pose ? pose->clip.id : 0u;
    if (clips.pending_uid == uid && clips.pending_id != ~0u && now < clips.pending_until)
        applied = clips.pending_id;
    const bool freezing = clips.freeze.waiting || clips.freeze.streaming;

    bool close_now = false;
    bool search_active = false;
    bool list_hovered = false;
    std::uint32_t hovered_id = 0;
    int clicked_index = -1;
    bool apply_index = false;

    const float preview_h = popup.preview_open ? 142.0f : 0.0f;
    const float deck_inner = width - 2.0f * kDeckPad;
    const float deck_h = 2.0f * kDeckPad + 18 + 4 + 18 + 8 + 18 + 8 + 30 + 6 + 18 + 10 + 30 + 6 + 30;
    const float body_bottom = std::round(origin.y + height * sc);

    k::BeginRegion(origin, width);
    // Row 1: Hero | All | Star Favorites | 3D
    k::BeginRow(30, 4);
    if (k::Tab("Hero##studio-clip-hero", !popup.shared, 54))
        popup.shared = false;
    if (k::Tab("All##studio-clip-all", popup.shared, 44))
        popup.shared = true;
    k::ItemTooltip("Every hero's clips and shared animations, retargeted by bone name.");
    {
        char fav_count[24];
        std::snprintf(fav_count, sizeof(fav_count), "%d", popup.filtered.favorites);
        const float count_w = k::TextWidth(fav_count, k::Role::BodyMedium);
        const float fav_w = std::max(54.0f, std::ceil(12.0f + 12.0f + 6.0f + count_w + 12.0f));
        const ImRect fav_box = snap(k::Place(fav_w, 30));
        popup.favorites_rect = rect4(fav_box);
        ImGui::SetCursorScreenPos(fav_box.Min);
        const bool pressed = ImGui::InvisibleButton("##studio-clip-fav", fav_box.GetSize());
        const bool hot = ImGui::IsItemHovered();
        if (hot)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        const ImVec4 fill = popup.favorites ? t::button_default
                            : hot           ? t::button_hover
                                            : ImVec4(0, 0, 0, 0);
        if (fill.w > 0.0f)
            dl->AddRectFilled(fav_box.Min, fav_box.Max, t::U32(fill), 4 * sc);
        if (popup.favorites)
            dl->AddRect(ImVec2(fav_box.Min.x + .5f, fav_box.Min.y + .5f),
                        ImVec2(fav_box.Max.x - .5f, fav_box.Max.y - .5f),
                        t::U32(t::border_default), 4 * sc, 0, sc);
        const float star_r = 5.0f * sc;
        const float group_w = (10.0f + 6.0f + count_w) * sc;
        const float start_x = std::round(fav_box.Min.x + (fav_box.GetWidth() - group_w) * .5f);
        const ImVec2 star_c(start_x + 5.0f * sc, (fav_box.Min.y + fav_box.Max.y) * .5f);
        const ImVec4 star_col = popup.favorites || popup.filtered.favorites > 0
                                    ? t::camera_marker_selected
                                : hot ? t::text_primary
                                      : t::text_muted;
        clip_ui::star(dl, star_c, star_r, t::U32(star_col),
                      popup.favorites || popup.filtered.favorites > 0, 1.0f * sc);
        const ImVec4 ink = popup.favorites || hot ? t::text_primary : t::text_muted;
        k::PaintText(dl, k::Role::BodyMedium, fav_count,
                     ImVec2(std::round(start_x + 16.0f * sc), fav_box.Min.y + 6 * sc), 18,
                     t::U32(ink));
        if (hot)
            k::ShowTooltip("Filter to favorite clips.");
        if (pressed)
            popup.favorites = !popup.favorites;
    }
    k::Spring(44);
    {
        const ImRect toggle = snap(k::Place(44, 30));
        popup.preview_rect = rect4(toggle);
        ImGui::SetCursorScreenPos(toggle.Min);
        const bool pressed = ImGui::InvisibleButton("##studio-clip-preview", toggle.GetSize());
        const bool hot = ImGui::IsItemHovered();
        ImVec4 fill = hot ? t::button_hover : t::bg_field;
        ImVec4 edge = t::border_default;
        ImVec4 ink = hot ? t::text_primary : t::text_muted;
        if (popup.preview_open) {
            fill = t::Mix(t::bg_field, t::accent_default, hot ? .34f : .24f);
            edge = t::accent_default;
            ink = t::text_primary;
        }
        dl->AddRectFilled(toggle.Min, toggle.Max, t::U32(fill), 4 * sc);
        dl->AddRect(ImVec2(toggle.Min.x + .5f, toggle.Min.y + .5f),
                    ImVec2(toggle.Max.x - .5f, toggle.Max.y - .5f), t::U32(edge), 4 * sc, 0, sc);
        const float tw = k::TextWidth("3D", k::Role::BodyMedium);
        k::PaintText(dl, k::Role::BodyMedium, "3D",
                     ImVec2(std::round(toggle.Min.x + (toggle.GetWidth() - tw * sc) * .5f),
                            toggle.Min.y + 6 * sc),
                     18, t::U32(ink));
        if (hot)
            k::ShowTooltip(popup.preview_open
                               ? "Hide the inline 3D stick-figure preview."
                               : "Show an inline 3D stick-figure preview above the deck.");
        if (pressed)
            popup.preview_open = !popup.preview_open;
    }
    k::EndRow();
    k::VGap(8);

    // Row 2: Search + live count
    k::BeginRow(30, 8);
    constexpr float count_width = 68.0f;
    const auto clear_box = [sc](const ImVec4& f) {
        return ImRect(ImVec2(f.z - 28 * sc, f.y + 5 * sc), ImVec2(f.z - 8 * sc, f.w - 5 * sc));
    };
    if (popup.search[0] && popup.search_rect.z > popup.search_rect.x && window_hovered &&
        ImGui::IsMouseClicked(0) && clear_box(popup.search_rect).Contains(io.MousePos)) {
        popup.search[0] = 0;
        if (ImGui::GetActiveID())
            ImGui::ClearActiveID();
    }
    k::InputField("##studio-clip-search", popup.search, int(sizeof(popup.search)),
                  k::Avail() - count_width - 8);
    search_active = ImGui::IsItemActive();
    const ImRect field = snap(ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()));
    popup.search_rect = rect4(field);
    if (!popup.search[0] && !search_active) {
        char hint[64];
        if (ready)
            std::snprintf(hint, sizeof(hint), "Search %s clips",
                          grouped(popup.catalog->rows.size()).c_str());
        else
            std::snprintf(hint, sizeof(hint), "Search clips");
        k::PaintText(dl, k::Role::BodyMedium, hint,
                     ImVec2(field.Min.x + 13 * sc, field.Min.y + 6 * sc), 18, t::U32(t::text_dim));
    }
    if (popup.search[0]) {
        const ImRect clear = clear_box(popup.search_rect);
        const bool hot = window_hovered && clear.Contains(io.MousePos);
        if (hot)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        const ImVec2 c((clear.Min.x + clear.Max.x) * .5f, (clear.Min.y + clear.Max.y) * .5f);
        if (hot)
            dl->AddCircleFilled(c, 9 * sc, t::U32(t::button_hover), 16);
        const float arm = 3.5f * sc;
        const ImU32 ink = t::U32(hot ? t::text_primary : t::text_muted);
        dl->AddLine(ImVec2(c.x - arm, c.y - arm), ImVec2(c.x + arm, c.y + arm), ink, 1.4f * sc);
        dl->AddLine(ImVec2(c.x - arm, c.y + arm), ImVec2(c.x + arm, c.y - arm), ink, 1.4f * sc);
    }
    {
        char text[48];
        if (ready || popup.catalog)
            std::snprintf(text, sizeof(text), "%s",
                          grouped(popup.filtered.visible.size()).c_str());
        else
            std::snprintf(text, sizeof(text), "-");
        k::Text(text, t::text_muted, k::Role::Small, 18, count_width, k::Align::Right);
    }
    k::EndRow();
    k::VGap(6);

    // Row 3: Compact Category + Status dropdowns
    {
        std::array<std::string, cb::kCategoryFacets> cat_storage;
        std::array<const char*, cb::kCategoryFacets> cat_labels{};
        int cat_sel = 0;
        for (int at = 0; at < cb::kCategoryFacets; ++at) {
            const int facet = kCategoryOrder[at];
            const char* name =
                facet == 0 ? "All categories" : sr::kClipCategoryLabels[std::size_t(facet - 1)];
            if (ready) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%s (%d)", name,
                              popup.filtered.category_counts[facet]);
                cat_storage[std::size_t(at)] = buf;
            } else {
                cat_storage[std::size_t(at)] = name;
            }
            cat_labels[std::size_t(at)] = cat_storage[std::size_t(at)].c_str();
            if (popup.category == facet)
                cat_sel = at;
        }
        std::array<std::string, cb::kBadgeFacets> badge_storage;
        std::array<const char*, cb::kBadgeFacets> badge_labels{};
        for (int facet = 0; facet < cb::kBadgeFacets; ++facet) {
            const char* name =
                facet == 0 ? "All status" : cb::badge_label(cb::Badge(facet - 1));
            if (ready) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%s (%d)", name,
                              popup.filtered.badge_counts[facet]);
                badge_storage[std::size_t(facet)] = buf;
            } else {
                badge_storage[std::size_t(facet)] = name;
            }
            badge_labels[std::size_t(facet)] = badge_storage[std::size_t(facet)].c_str();
        }
        k::BeginRow(30, 6);
        const float cat_w = std::floor((width - 6.0f) * 0.58f);
        const float status_w = width - 6.0f - cat_w;
        const int picked_cat = f::Combo("##studio-clip-cat", cat_sel, cat_labels.data(),
                                        cb::kCategoryFacets, cat_labels[std::size_t(cat_sel)],
                                        cat_w);
        if (picked_cat >= 0 && picked_cat < cb::kCategoryFacets)
            popup.category = kCategoryOrder[picked_cat];
        const int picked_badge = f::Combo("##studio-clip-status", popup.badge, badge_labels.data(),
                                          cb::kBadgeFacets,
                                          badge_labels[std::size_t(std::clamp(popup.badge, 0,
                                                                              cb::kBadgeFacets - 1))],
                                          status_w);
        if (picked_badge >= 0 && picked_badge < cb::kBadgeFacets)
            popup.badge = picked_badge;
        k::EndRow();
    }
    k::VGap(8);

    const float top_used = k::CursorY();
    const bool show_inline_preview =
        popup.preview_open && (height - top_used >= preview_h + 8.0f + kDeckGap + deck_h + 56.0f);
    const float reserve_bottom =
        (show_inline_preview ? preview_h + 8.0f : 0.0f) + kDeckGap + deck_h;
    const float list_h = std::max(36.0f, height - top_used - reserve_bottom);
    const ImRect box = snap(k::Place(0, list_h));
    k::EndRegion();

    popup.list_rect = rect4(box);
    dl->AddRectFilled(box.Min, box.Max, t::U32(t::bg_field), 6 * sc);
    list_hovered = ImGui::IsMouseHoveringRect(box.Min, box.Max) && window_hovered;
    const int count = int(popup.filtered.visible.size());
    popup.first_row_rect = popup.first_star_rect = ImVec4();
    if (!count) {
        const char* text = !popup.catalog || (!popup.catalog->ready && !popup.catalog->failed)
                               ? "Reading this character's clips..."
                           : popup.catalog->failed ? "Clips are unavailable for this model."
                           : popup.favorites       ? "No favorite clips here yet. Click a star."
                                                   : "No clips match these filters.";
        const float w = k::TextWidth(text, k::Role::Small);
        k::PaintText(dl, k::Role::Small, text,
                     ImVec2(std::round(box.Min.x + (box.GetWidth() / sc - w) * .5f * sc),
                            box.Min.y + 18 * sc),
                     18, t::U32(t::text_dim));
    } else {
        ImGui::SetCursorScreenPos(ImVec2(box.Min.x + 4 * sc, box.Min.y + 4 * sc));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 8 * sc);
        ImGui::BeginChild("##studio-clip-list",
                          ImVec2(box.GetWidth() - 6 * sc, box.GetHeight() - 8 * sc),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        const float row_h = std::round(kRowHeight * sc);
        if (popup.scroll_to_cursor && popup.cursor >= 0) {
            const float top = popup.cursor * row_h;
            const float scroll = ImGui::GetScrollY();
            const float view = ImGui::GetWindowHeight();
            if (top < scroll)
                ImGui::SetScrollY(top);
            else if (top + row_h > scroll + view)
                ImGui::SetScrollY(top + row_h - view);
            popup.scroll_to_cursor = false;
        }
        const float usable = ImGui::GetContentRegionAvail().x - 4 * sc;
        ImGuiListClipper clipper;
        clipper.Begin(count, row_h);
        bool first_row = true;
        while (clipper.Step()) {
            for (int at = clipper.DisplayStart; at < clipper.DisplayEnd; ++at) {
                const auto& row = popup.catalog->rows[popup.filtered.visible[std::size_t(at)]];
                const ImVec2 min = ImGui::GetCursorScreenPos();
                const ImRect rect(ImVec2(std::round(min.x), std::round(min.y)),
                                  ImVec2(std::round(min.x + usable), std::round(min.y + row_h)));
                bool hovered = false;
                ImVec4 star{};
                const int click = list_row(rect, row, at == popup.cursor, row.id == applied,
                                           clips.favorites.count(row.id) != 0, popup.shared,
                                           hovered, &star);
                ImGui::SetCursorScreenPos(ImVec2(min.x, min.y + row_h));
                if (first_row) {
                    popup.first_row_rect = rect4(rect);
                    popup.first_star_rect = star;
                    first_row = false;
                }
                if (hovered && list_hovered)
                    hovered_id = row.id;
                if (click == 2)
                    clip_ui::toggle_favorite(clips, row.id);
                else if (click == 1)
                    clicked_index = at;
                else if (click == 3)
                    clicked_index = at, apply_index = true;
            }
        }
        clipper.End();
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
    }

    // Keyboard navigation and selection.
    const bool keys = window_focused || window_hovered;
    if (keys && popup.catalog && !popup.filtered.visible.empty()) {
        int step = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
            step = 1;
        else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
            step = -1;
        if (step) {
            int start = popup.cursor;
            if (start < 0 && hovered_id)
                for (int at = 0; at < count; ++at)
                    if (popup.catalog->rows[popup.filtered.visible[std::size_t(at)]].id ==
                        hovered_id)
                        start = at;
            popup.cursor = start < 0 ? (step > 0 ? 0 : count - 1)
                                     : std::clamp(start + step, 0, count - 1);
            popup.selected =
                popup.catalog->rows[popup.filtered.visible[std::size_t(popup.cursor)]].id;
            popup.scroll_to_cursor = true;
            popup.hover_id = 0;
            hovered_id = 0;
        }
        if (popup.cursor >= 0 && !search_active &&
            (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
             ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
            clicked_index = popup.cursor;
            apply_index = true;
        }
    }
    if (clicked_index >= 0 && clicked_index < count) {
        popup.cursor = clicked_index;
        popup.selected = popup.catalog->rows[popup.filtered.visible[std::size_t(clicked_index)]].id;
        popup.hover_since = now - kHoverDelay;
    }

    // Focus: hovered row, else selection, else committed clip.
    if (popup.freeze_sent && !freezing) {
        popup.freeze_sent = false;
        popup.selected = 0;
        popup.cursor = -1;
    }
    {
        if (hovered_id != popup.hover_id) {
            popup.hover_id = hovered_id;
            popup.hover_since = now;
        }
        std::uint32_t want = popup.focus;
        int source = popup.focus_source;
        if (hovered_id) {
            if (now - popup.hover_since >= kHoverDelay || popup.selected == hovered_id) {
                want = hovered_id;
                source = 1;
            }
        } else if (popup.selected && popup.selected != applied) {
            want = popup.selected;
            source = 2;
        } else if (applied) {
            want = applied;
            source = 3;
        } else {
            want = 0;
            source = 0;
        }
        if (want != popup.focus) {
            popup.focus = want;
            popup.clock = 0;
            popup.scrubbing = false;
            popup.tie_motion_user_override = false;
            popup.tie_motion_auto_id = 0;
            if (source != 1 && want) {
                const auto timeline = editor_scene_anim_snapshot();
                anim::ClipLayer layers[2];
                const std::size_t lcount =
                    timeline ? anim::clip_layers(*timeline, uid, anim_panel_time(), layers) : 0u;
                if (lcount) {
                    const std::size_t dom = lcount == 2 && layers[1].weight >= 0.5f ? 1 : 0;
                    if (!layers[dom].hold && layers[dom].strip &&
                        layers[dom].strip->clip_id == want) {
                        popup.loop = layers[dom].strip->loop;
                        popup.in_place = layers[dom].strip->in_place;
                        popup.tie_motion_user_override = true;
                    }
                }
            }
        }
        popup.focus_source = source;
        if (popup.focus && !popup.tie_motion_user_override &&
            popup.tie_motion_auto_id != popup.focus) {
            const sr::ClipMotionInfo mi = sr::clip_motion_info(popup.focus);
            if (mi.state >= 0) {
                popup.in_place = !mi.default_tie;
                popup.tie_motion_auto_id = popup.focus;
            }
        }
    }
    const sr::ClipRow* focus_row = find_row(popup, popup.focus);
    float duration = focus_row ? focus_row->duration : 0.0f;
    if (popup.pose_id == popup.focus && popup.pose_state == int(sr::ClipPoseState::Ready) &&
        popup.pose.duration > 0)
        duration = popup.pose.duration;

    // Clock and live previews.
    {
        sr::ClipStatus status{};
        if (popup.focus_source == 3 && sr::clip_status(uid, status) && status.clip_id == applied &&
            !status.preview)
            popup.clock = status.time;
        else if (popup.playing && !popup.scrubbing && !freezing && popup.focus)
            popup.clock += double(std::clamp(io.DeltaTime, 0.0f, 0.1f)) * double(popup.speed);
        if (duration > 0) {
            if (!popup.loop)
                popup.clock = std::clamp(popup.clock, 0.0, double(duration));
            else if (popup.in_place && popup.clock >= double(duration))
                popup.clock = std::fmod(popup.clock, double(duration));
            else if (popup.clock > double(rig::kClipMaxTime) * .5)
                popup.clock = std::fmod(popup.clock, double(duration));
        }
        popup.clock = std::clamp(popup.clock, 0.0, double(rig::kClipMaxTime));
        if (popup.focus && popup.focus_source != 3)
            show_preview(popup, uid, popup.focus, float(popup.clock), popup.in_place ? 1 : 0);
        else if (!freezing)
            show_preview(popup, 0, 0, -1, -1);

        const auto info = sr::rig_info(uid);
        if (info && (popup.stick_uid != uid || popup.stick.skeleton_size != info->parents.size())) {
            popup.stick = cb::build_stick_rig(info->parents, info->classes);
            popup.stick_uid = uid;
            const auto bounds = cb::stick_bounds(popup.stick, info->world_origins);
            popup.radius = bounds.valid ? std::max(bounds.radius(), 12.0f) : 0.0f;
            popup.height = bounds.valid ? bounds.max[2] - bounds.min[2] : 0.0f;
        }
        if (popup.focus && info) {
            const auto started = std::chrono::steady_clock::now();
            const auto st = sr::sample_clip_pose(uid, popup.focus, popup.clock, popup.loop,
                                                 popup.in_place, popup.pose);
            popup.sample_ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - started)
                                  .count();
            if (st == sr::ClipPoseState::Ready) {
                popup.pose_id = popup.focus;
                popup.pose_state = int(st);
                if (!(popup.radius > 0)) {
                    const auto bounds = cb::stick_bounds(popup.stick, popup.pose.positions);
                    popup.radius = bounds.valid ? std::max(bounds.radius(), 12.0f) : 0.0f;
                    popup.height = bounds.valid ? bounds.max[2] : 0.0f;
                }
            } else if (popup.pose_id != popup.focus || st == sr::ClipPoseState::Failed) {
                popup.pose_state = int(st);
            }
        } else if (!popup.focus) {
            popup.pose_state = -1;
            popup.pose_id = 0;
            popup.pose.positions.clear();
            popup.projected = cb::Projected{};
        }
    }

    // Inline 3D stick-figure preview above the deck when toggled on and room allows.
    const bool fresh =
        popup.pose_id == popup.focus && popup.pose_state == int(sr::ClipPoseState::Ready);
    popup.canvas_rect = ImVec4();
    const float deck_top = std::max(
        box.Max.y + (show_inline_preview ? (preview_h + 8.0f) * sc : 0.0f) + kDeckGap * sc,
        body_bottom - deck_h * sc);
    if (show_inline_preview) {
        const ImRect canvas = snap(ImRect(ImVec2(origin.x, deck_top - (preview_h + 8.0f) * sc),
                                          ImVec2(origin.x + width * sc, deck_top - 8.0f * sc)));
        popup.canvas_rect = rect4(canvas);
        draw_stage(dl, canvas, popup, fresh || popup.pose_state == int(sr::ClipPoseState::Loading));
        dl->AddRect(ImVec2(canvas.Min.x + .5f, canvas.Min.y + .5f),
                    ImVec2(canvas.Max.x - .5f, canvas.Max.y - .5f), t::U32(t::border_default),
                    6.0f * sc, 0, 1.0f);
        ImGui::SetCursorScreenPos(canvas.Min);
        ImGui::InvisibleButton("##studio-clip-canvas", canvas.GetSize());
        const bool canvas_hover = ImGui::IsItemHovered();
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0, 0.0f)) {
            popup.gesture = 3;
            cb::orbit_drag(popup.orbit, io.MouseDelta.x, io.MouseDelta.y, sc);
        } else if (popup.gesture == 3 && !ImGui::IsItemActive()) {
            popup.gesture = 0;
        }
        if (canvas_hover && ImGui::IsMouseDoubleClicked(0))
            cb::orbit_reset(popup.orbit);
        if (canvas_hover && io.MouseWheel != 0.0f) {
            cb::orbit_wheel(popup.orbit, io.MouseWheel);
            io.MouseWheel = 0.0f;
        }
    }

    // Compact bottom deck: clip info, Time, playback, Speed, actions.
    bool apply = apply_index && !timeline_first;
    bool chain = apply_index && timeline_first;
    bool freeze = false;
    {
        const ImRect deck = snap(ImRect(ImVec2(origin.x, deck_top),
                                        ImVec2(origin.x + width * sc, deck_top + deck_h * sc)));
        popup.deck_rect = rect4(deck);
        dl->AddRectFilled(deck.Min, deck.Max, t::U32(t::bg_field), 6 * sc);
        dl->AddRect(ImVec2(deck.Min.x + .5f, deck.Min.y + .5f),
                    ImVec2(deck.Max.x - .5f, deck.Max.y - .5f), t::U32(t::border_default), 6 * sc,
                    0, 1.0f);
        k::BeginRegion(ImVec2(std::round(deck.Min.x + kDeckPad * sc),
                              std::round(deck.Min.y + kDeckPad * sc)),
                       deck_inner);
        {
            const cb::Badge badge = focus_row ? cb::classify(*focus_row) : cb::Badge::Ok;
            const float bw = focus_row ? badge_width(badge) : 0.0f;
            k::BeginRow(18, 8);
            const char* name = focus_row ? focus_row->name.c_str() : "No clip";
            const std::string fitted =
                clip_ui::fit(name, k::Avail() - (bw ? bw + 8 : 0), k::Role::BodyMedium);
            k::Text(fitted.c_str(), focus_row ? t::text_primary : t::text_dim,
                    k::Role::BodyMedium, 18, k::HUG);
            if (focus_row) {
                k::ItemTooltip(focus_row->path.c_str());
                k::Spring(bw);
                const ImRect r = k::Place(bw, 16);
                paint_badge(dl, r.Min, badge);
            }
            k::EndRow();
        }
        k::VGap(4);
        {
            char line[192];
            if (focus_row) {
                const std::uint32_t frames =
                    fresh && popup.pose.frames ? popup.pose.frames : focus_row->frames;
                char bones[64];
                if (fresh && popup.pose.bones)
                    std::snprintf(bones, sizeof(bones), "%u / %u bones%s", popup.pose.matched,
                                  popup.pose.bones, popup.pose.retargeted ? " (retargeted)" : "");
                else
                    std::snprintf(bones, sizeof(bones), "Bones -");
                std::snprintf(line, sizeof(line),
                              "%s  \xC2\xB7  %u frame%s  \xC2\xB7  %.2f s  \xC2\xB7  %s",
                              focus_row->owner.empty() ? (item.name[0] ? item.name : "Own")
                                                       : focus_row->owner.c_str(),
                              frames, frames == 1 ? "" : "s", double(duration), bones);
            } else {
                std::snprintf(line, sizeof(line), "%s",
                              building ? "Indexing this character's clips..."
                                       : "Hover or select a clip to preview it.");
            }
            k::BeginRow(18, 8);
            const std::string fitted_line = clip_ui::fit(line, k::Avail(), k::Role::Small);
            k::Text(fitted_line.c_str(), t::text_muted, k::Role::Small, 18, k::HUG);
            if (focus_row)
                k::ItemTooltip(focus_row->path.c_str());
            k::EndRow();
        }
        k::VGap(8);
        const bool active = popup.focus != 0;
        {
            const float shown_max = std::max(duration, 0.01f);
            float shown = duration > 0 ? float(std::fmod(popup.clock, double(shown_max))) : 0.0f;
            if (!popup.loop)
                shown = std::min(float(popup.clock), shown_max);
            f::SliderOpts opts;
            const std::uint32_t frames = focus_row ? focus_row->frames : 0u;
            opts.snapStep = frames > 1 && duration > 0 ? duration / float(frames - 1) : 0.0f;
            opts.disabled = !active || duration <= 0 || popup.focus_source == 3;
            const f::Edit e = f::SliderLine("Time##studio-clip-time", &shown, 0.0f, shown_max,
                                            "%.2f s", 40, 0, opts);
            if ((e.active || e.changed) && !opts.disabled) {
                popup.scrubbing = e.active;
                popup.clock = double(std::clamp(shown, 0.0f, duration));
            } else if (popup.scrubbing && !e.active) {
                popup.scrubbing = false;
            }
        }
        k::VGap(8);
        {
            k::BeginRow(30, 8);
            const bool play = !popup.playing;
            if (k::Button(play ? "Play##studio-clip-play" : "Pause##studio-clip-play", 60,
                          k::Btn::Secondary, !active || popup.focus_source == 3))
                popup.playing = !popup.playing;
            const bool loop_changed = k::Checkbox("Loop##studio-clip-loop", &popup.loop, !active);
            k::HGap(2);
            bool tie_motion = !popup.in_place;
            const bool in_place_changed =
                k::Checkbox("Tie motion###studio-clip-in-place", &tie_motion, !active);
            if (in_place_changed) {
                popup.in_place = !tie_motion;
                popup.tie_motion_user_override = true;
            }
            const sr::ClipMotionInfo mi = active ? sr::clip_motion_info(popup.focus)
                                                 : sr::ClipMotionInfo{};
            if (mi.state >= 1) {
                char tip[192];
                const char* src = mi.state == 1 ? "native root motion"
                                  : mi.state == 2 ? "foot-plant stride"
                                                  : "velocity profile";
                std::snprintf(tip, sizeof(tip),
                              "Moves the character across the ground with this clip (%s, %.0f u/s). "
                              "Uncheck to stay in place.",
                              src, double(mi.speed));
                k::ItemTooltip(tip);
            } else {
                k::ItemTooltip("Moves the character across the ground with the clip's locomotion. "
                               "Auto-checked on runs, walks, dashes and slides.");
            }
            if (active && !popup.in_place && mi.state >= 1) {
                char tag[64];
                const char* src = mi.state == 1 ? "Native"
                                  : mi.state == 2 ? "Foot-plant"
                                                  : "Velocity";
                std::snprintf(tag, sizeof(tag), "%s \xC2\xB7 %.0f u/s", src, double(mi.speed));
                float tw = k::TextWidth(tag, k::Role::Small);
                if (k::Avail() < tw + 6.0f) {
                    std::snprintf(tag, sizeof(tag), "%.0f u/s", double(mi.speed));
                    tw = k::TextWidth(tag, k::Role::Small);
                }
                if (k::Avail() >= tw + 4.0f) {
                    k::Spring(tw);
                    k::Text(tag, t::text_muted, k::Role::Small, 30, tw);
                }
            }
            k::EndRow();
            if ((loop_changed || in_place_changed) && active && !d.measuring &&
                popup.focus_source != 1) {
                const auto timeline = editor_scene_anim_snapshot();
                anim::ClipLayer layers[2];
                const std::size_t lcount =
                    timeline ? anim::clip_layers(*timeline, uid, anim_panel_time(), layers) : 0u;
                int at = -1;
                if (lcount) {
                    const std::size_t dom = lcount == 2 && layers[1].weight >= 0.5f ? 1 : 0;
                    if (!layers[dom].hold && layers[dom].index < timeline->strips.size() &&
                        timeline->strips[layers[dom].index].clip_id == popup.focus)
                        at = int(layers[dom].index);
                }
                if (at >= 0) {
                    const anim::Strip& strip = timeline->strips[std::size_t(at)];
                    clip_ui::edit_strip(d, strip, at, loop_changed ? popup.loop : strip.loop,
                                        in_place_changed ? popup.in_place : strip.in_place,
                                        strip.speed);
                } else if (popup.focus_source == 3 && applied && applied == popup.focus) {
                    const bool paused = pose && pose->clip.id == applied && pose->clip.paused;
                    clip_ui::send(d, index, applied, float(popup.clock), popup.speed, popup.loop,
                                  popup.in_place, paused, false);
                }
            }
        }
        k::VGap(6);
        {
            f::SliderOpts opts = f::Resets(1.0f, f::Map::Log);
            opts.disabled = !active;
            f::SliderLine("Speed##studio-clip-speed", &popup.speed, rig::kClipSpeedMin,
                          rig::kClipSpeedMax, "%.2fx", 40, 0, opts);
            popup.speed = std::clamp(popup.speed, rig::kClipSpeedMin, rig::kClipSpeedMax);
        }
        k::VGap(10);
        {
            const std::uint32_t target = popup.selected ? popup.selected : popup.focus;
            const float half = (k::Avail() - 6.0f) * 0.5f;
            k::BeginRow(30, 6);
            if (timeline_first) {
                if (k::Button("+ Add to timeline###studio-clip-chain", half, k::Btn::Primary,
                              !target))
                    chain = true;
                popup.chain_rect = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                          ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
                k::ItemTooltip(clip_ui::chain_tooltip(d, uid).c_str());
                if (k::Button("Apply##studio-clip-apply", half, k::Btn::Secondary, !target))
                    apply = true;
            } else {
                if (k::Button("Apply##studio-clip-apply", half, k::Btn::Primary, !target))
                    apply = true;
                if (k::Button("+ Chain###studio-clip-chain", half, k::Btn::Secondary, !target))
                    chain = true;
                popup.chain_rect = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                          ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
                k::ItemTooltip(clip_ui::chain_tooltip(d, uid).c_str());
            }
            k::EndRow();
            k::VGap(6);
            k::BeginRow(30, 6);
            const float back_w = 64.0f;
            if (k::Button(freezing ? "Freezing...##studio-clip-freezing"
                                   : "Freeze to pose###studio-clip-freeze",
                          k::Avail() - back_w - 6.0f, k::Btn::Secondary,
                          !popup.focus || freezing))
                freeze = true;
            if (k::Button("Back##studio-clip-close-button", back_w, k::Btn::Secondary))
                close_now = true;
            k::EndRow();
        }
        k::EndRegion();
    }

    if ((window_focused || window_hovered) && !search_active &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        close_now = true;
        popup.escape_at = now;
    }

    // Commits.
    const std::uint32_t target = popup.selected ? popup.selected : popup.focus;
    if (apply && target) {
        const std::uint32_t id =
            apply_index && popup.cursor >= 0
                ? popup.catalog->rows[popup.filtered.visible[std::size_t(popup.cursor)]].id
                : target;
        if (clip_ui::send(d, index, id, 0.0f, popup.speed, popup.loop, popup.in_place, false,
                          false)) {
            clip_ui::note_applied(clips, uid, id, now);
            popup.selected = id;
            popup.playing = true;
        }
    }
    if (chain && target) {
        const std::uint32_t id =
            popup.cursor >= 0 && popup.cursor < int(popup.filtered.visible.size())
                ? popup.catalog->rows[popup.filtered.visible[std::size_t(popup.cursor)]].id
                : target;
        if (clip_ui::chain(d, index, uid, id, popup.speed, popup.loop, popup.in_place))
            popup.selected = id;
    }
    if (freeze && popup.focus && !freezing) {
        popup.playing = false;
        show_preview(popup, uid, popup.focus, float(popup.clock), popup.in_place ? 1 : 0);
        clips.freeze = SandboxUiState::Clips::Freeze{};
        clips.freeze.uid = uid;
        clips.freeze.index = index;
        clips.freeze.waiting = true;
        clips.freeze.deadline = now + 3.0;
        sr::request_clip_freeze(uid);
        popup.freeze_sent = true;
    }
    if (close_now)
        clip_popup_close(d);
}

}  // namespace dolly
