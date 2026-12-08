// Stage Collab surfaces in Kara's design language (Unified Studio, Stage Mode).
//
//  - The Collab modal: Quick Search's dimmed stage and glass card, with an
//    always-on filter field, a room strip (Host / Join while disconnected; the
//    room code, transport, peer count, workshop state and Leave while
//    connected), a live peer list with inline Jump / Follow / role / Kick
//    controls and the searchable room actions, driven by Up / Down / Enter /
//    Esc exactly like Quick Search.
//  - Viewport presence: each remote peer's camera as a colored frustum
//    (projected like the Anim camera frustum) under a floating name tag, and
//    a pulsing "Edited by <name>" soft-lock ring on any object a remote peer
//    is dragging. Hidden while the shot plays or records.
//  - The local soft lock: a gizmo drag on an object asks the room for its
//    lock (kCollabOpDragLock) and releases it when the drag ends; a Viewer's
//    gizmo never starts (dolly_sandbox_scene_ui.cpp).
// Every label is a rail_kit font role and every glyph is ASCII or the
// middle dot (U+00B7) Kara's fonts carry.
#include "dolly_overlay_panel.hpp"
#include "dolly_collab_wire.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rail_kit.hpp"
#include "dolly_rail_theme.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_studio_kit.hpp"
#include "dolly_video.hpp"
#include "dolly_visualization.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace dolly {
namespace {
namespace k = rail_kit;
namespace t = rail_theme;
namespace ss = scene_sandbox;
namespace sr = scene_sandbox_runtime;

constexpr const char* kDot = "\xC2\xB7"; // U+00B7, in every Kara font

// ---- small Kara controls ---------------------------------------------------------------------
enum class Btn { Primary, Default, Quiet, On };

float button_width(const char* label, bool glyph) {
    return std::ceil(k::TextWidth(label, k::Role::Label)) + (glyph ? 22.0f : 0.0f) + 24.0f;
}

// Kara's button: accent Primary, button/default Default, a bare Quiet one
// that fills under the pointer, and On (selected fill plus an accent edge).
bool kara_button(const char* id, const char* label, ImVec2 at, float w, float h, float s,
                 Btn style, const char* tip = nullptr, const Ico* glyph = nullptr,
                 bool enabled = true) {
    ImGui::BeginDisabled(!enabled);
    const Press p = press(id, at, ImVec2(w, h));
    ImGui::EndDisabled();
    auto* dl = ImGui::GetWindowDrawList();
    const ImVec2 b(at.x + w, at.y + h);
    ImU32 ink = t::U32(t::text_primary);
    if (!enabled) {
        // Disabled: a faded resting Default fill with dim ink and no hover.
        dl->AddRectFilled(at, b, tint(t::button_default, .5f), 4.0f * s);
        ink = t::U32(t::text_dim);
    } else {
        switch (style) {
        case Btn::Primary:
            dl->AddRectFilled(at, b,
                              t::U32(p.held      ? t::accent_pressed
                                     : p.hovered ? t::accent_hover
                                                 : t::accent_default),
                              4.0f * s);
            ink = t::U32(t::text_on_accent);
            break;
        case Btn::Default:
            dl->AddRectFilled(at, b,
                              t::U32(p.held      ? t::button_pressed
                                     : p.hovered ? t::button_hover
                                                 : t::button_default),
                              4.0f * s);
            break;
        case Btn::Quiet:
            if (p.hovered || p.held)
                dl->AddRectFilled(at, b, t::U32(p.held ? t::button_pressed : t::button_hover),
                                  4.0f * s);
            ink = t::U32(p.hovered ? t::text_primary : t::text_muted);
            break;
        case Btn::On:
            dl->AddRectFilled(at, b, t::U32(t::bg_rail_selected), 4.0f * s);
            dl->AddRect(ImVec2(at.x + .5f * s, at.y + .5f * s),
                        ImVec2(b.x - .5f * s, b.y - .5f * s), t::U32(t::accent_default),
                        3.5f * s, 0, s);
            break;
        }
    }
    const float tw = std::ceil(k::TextWidth(label, k::Role::Label)) * s;
    const float gw = glyph ? 22.0f * s : 0.0f;
    float x = at.x + (w - tw - gw) * .5f;
    const float cy = (at.y + b.y) * .5f;
    if (glyph) {
        icon(dl, *glyph, ImVec2(x + 8.0f * s, cy), s, ink, 15.0f);
        x += gw;
    }
    k::PaintText(dl, k::Role::Label, label, ImVec2(x, cy - 9.0f * s), 18, ink);
    if (p.hovered && tip)
        k::ShowTooltip(tip);
    return p.clicked;
}

// Kara's Dolly / Field without the search glyph (the room code input).
bool kara_field(const char* id, char* buf, std::size_t size, const ImRect& r, float s,
                const char* hint, bool* entered, bool* active) {
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(r.Min, r.Max, t::U32(t::bg_field), 4.0f * s);
    const float inset = 10.0f * s;
    ImFont* font = rail_fonts::Get(k::Role::BodyMedium);
    const float px = rail_fonts::PixelSize(k::Role::BodyMedium) * s;
    const float box_top = r.Min.y + (r.GetHeight() - 18.0f * s) * .5f;
    const float line_top =
        std::round(box_top + rail_fonts::BaselineOffset(k::Role::BodyMedium, 18.0f) * s) -
        std::round(font->Ascent * (px / font->FontSize));
    const float previous_scale = ImGui::GetCurrentWindow()->FontWindowScale;
    ImGui::SetWindowFontScale(k::ExactWindowFontScale(font, px));
    ImGui::PushFont(font);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(inset, std::max(0.0f, line_top - r.Min.y)));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f * s);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, t::text_primary);
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, t::accent_default);
    ImGui::SetCursorScreenPos(r.Min);
    ImGui::SetNextItemWidth(r.GetWidth());
    const bool hit = ImGui::InputText(id, buf, size,
                                      ImGuiInputTextFlags_EnterReturnsTrue |
                                          ImGuiInputTextFlags_CharsUppercase |
                                          ImGuiInputTextFlags_CharsNoBlank);
    const bool is_active = ImGui::IsItemActive();
    const bool deactivated = ImGui::IsItemDeactivated();
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
    ImGui::SetWindowFontScale(previous_scale);
    if (is_active)
        dl->AddRect(ImVec2(r.Min.x + .5f * s, r.Min.y + .5f * s),
                    ImVec2(r.Max.x - .5f * s, r.Max.y - .5f * s), tint(t::accent_default, .8f),
                    3.5f * s, 0, s);
    if (!buf[0] && hint)
        k::PaintText(dl, k::Role::BodyMedium,
                     fit_text(hint, (r.GetWidth() - 2.0f * inset) / s, k::Role::BodyMedium).c_str(),
                     ImVec2(r.Min.x + inset, box_top), 18, t::U32(t::text_dim));
    if (entered)
        *entered = hit;
    if (active)
        *active = is_active || deactivated;
    return hit;
}

// A two-segment Kara tab control (Relay | Local LAN); returns the clicked one.
int segmented(const char* id, const char* const labels[2], int current, ImVec2 at, float h,
              float s) {
    auto* dl = ImGui::GetWindowDrawList();
    float w[2];
    for (int i = 0; i < 2; ++i)
        w[i] = (std::ceil(k::TextWidth(labels[i], k::Role::Label)) + 26.0f) * s;
    const ImVec2 b(at.x + w[0] + w[1] + 4.0f * s, at.y + h);
    dl->AddRectFilled(at, b, t::U32(t::bg_field), 5.0f * s);
    int clicked = -1;
    float x = at.x + 2.0f * s;
    for (int i = 0; i < 2; ++i) {
        ImGui::PushID(i);
        const ImVec2 p0(x, at.y + 2.0f * s), size(w[i], h - 4.0f * s);
        const Press p = press(id, p0, size);
        ImGui::PopID();
        const ImVec2 p1(p0.x + size.x, p0.y + size.y);
        const bool on = i == current;
        if (on) {
            dl->AddRectFilled(p0, p1, t::U32(t::bg_rail_selected), 4.0f * s);
            dl->AddRectFilled(ImVec2(p0.x + 8.0f * s, p1.y - 2.0f * s),
                              ImVec2(p1.x - 8.0f * s, p1.y), t::U32(t::accent_default), s);
        } else if (p.hovered) {
            dl->AddRectFilled(p0, p1, t::U32(t::button_hover), 4.0f * s);
        }
        const float tw = std::ceil(k::TextWidth(labels[i], k::Role::Label)) * s;
        k::PaintText(dl, k::Role::Label, labels[i],
                     ImVec2(p0.x + (size.x - tw) * .5f, (p0.y + p1.y) * .5f - 9.0f * s), 18,
                     t::U32(on || p.hovered ? t::text_primary : t::text_muted));
        if (p.clicked)
            clicked = i;
        x += w[i];
    }
    return clicked;
}

// Kara's switch with a Small label to its right.
float switch_width(const char* label) {
    return 30.0f + 8.0f + std::ceil(k::TextWidth(label, k::Role::Small));
}
bool kara_switch(const char* id, const char* label, bool on, ImVec2 at, float h, float s,
                 const char* tip) {
    const float w = switch_width(label) * s;
    const Press p = press(id, at, ImVec2(w, h));
    auto* dl = ImGui::GetWindowDrawList();
    const float cy = at.y + h * .5f;
    const ImVec2 t0(at.x, cy - 8.0f * s), t1(at.x + 30.0f * s, cy + 8.0f * s);
    dl->AddRectFilled(t0, t1,
                      on ? t::U32(p.hovered ? t::accent_hover : t::accent_default)
                         : t::U32(p.hovered ? t::button_hover : t::button_default),
                      8.0f * s);
    dl->AddCircleFilled(ImVec2(on ? t1.x - 8.0f * s : t0.x + 8.0f * s, cy), 5.5f * s,
                        t::U32(on ? t::text_on_accent : t::text_muted), 20);
    k::PaintText(dl, k::Role::Small, label, ImVec2(t1.x + 8.0f * s, cy - 8.0f * s), 16,
                 t::U32(on || p.hovered ? t::text_primary : t::text_muted));
    if (p.hovered && tip)
        k::ShowTooltip(tip);
    return p.clicked;
}

// The room state's dot colour.
ImU32 state_ink(const CollabSnapshot* snap) {
    if (!snap)
        return t::U32(t::text_dim);
    switch (snap->state) {
    case kCollabConnected: return t::U32(kCollabLive);
    case kCollabConnecting: return t::U32(kCollabAmber);
    case kCollabError: return t::U32(t::status_error);
    default: return t::U32(t::text_dim);
    }
}

const ss::Item* scene_item(const SceneSandboxConfig* scene, std::uint32_t uid) {
    if (!scene || !uid)
        return nullptr;
    const unsigned count = std::min<unsigned>(scene->count, unsigned(ss::kMaxItems));
    for (unsigned i = 0; i < count; ++i)
        if (scene->items[i].uid == uid)
            return &scene->items[i];
    return nullptr;
}

// The peer's live activity line: the published one, else derived.
std::string peer_activity(const CollabSnapshot& snap, const CollabPeer& peer,
                          const SceneSandboxConfig* scene) {
    if (peer.activity[0])
        return peer.activity;
    if (peer.self())
        return "You";
    if (peer.dragging()) {
        const ss::Item* item = scene_item(scene, peer.dragging_uid);
        return std::string("Dragging ") + (item ? item_display_name(*item) : "an object");
    }
    if (peer.following_me())
        return "Following you";
    if (peer.follow_peer_id) {
        if (const CollabPeer* other = snap.find(peer.follow_peer_id))
            return std::string("Following ") + other->name;
    }
    return "Idle";
}

// A floating Kara pill on the viewport: peer-coloured dot, `title` in
// BodyMedium, then an optional `chip` (role) or Small `sub` line; centred on
// `anchor.x` with its bottom `lift` px above `anchor.y` and a pointer.
ImVec4 viewport_tag(ImDrawList* dl, ImVec2 anchor, float lift, float s, std::uint32_t rgba,
                    const char* title, const char* chip, const char* sub, ImVec2 screen,
                    bool pointer = true) {
    const float h = 28.0f * s;
    float w = 10.0f + 8.0f + 8.0f + std::ceil(k::TextWidth(title, k::Role::BodyMedium)) + 14.0f;
    if (chip && chip[0])
        w += 6.0f + badge_width(chip);
    if (sub && sub[0])
        w += 9.0f + std::ceil(k::TextWidth(sub, k::Role::Small)) + 2.0f;
    w *= s;
    ImVec2 a(std::round(anchor.x - w * .5f), std::round(anchor.y - lift - h));
    a.x = std::clamp(a.x, 6.0f * s, std::max(6.0f * s, screen.x - w - 6.0f * s));
    a.y = std::clamp(a.y, 6.0f * s, std::max(6.0f * s, screen.y - h - 6.0f * s));
    const ImVec2 b(a.x + w, a.y + h);
    k::DropShadow(dl, ImRect(a, b), h * .5f, ImVec4(0, 0, 0, .45f), 14.0f * s, 3.0f * s);
    dl->AddRectFilled(a, b, tint(t::bg_surface, .95f), h * .5f);
    if (pointer && anchor.y - lift > a.y + h * .5f) {
        const float px = std::clamp(anchor.x, a.x + h * .5f, b.x - h * .5f);
        dl->AddTriangleFilled(ImVec2(px - 5.0f * s, b.y - .5f * s),
                              ImVec2(px + 5.0f * s, b.y - .5f * s), ImVec2(px, b.y + 5.0f * s),
                              tint(t::bg_surface, .95f));
    }
    dl->AddRect(ImVec2(a.x + .5f * s, a.y + .5f * s), ImVec2(b.x - .5f * s, b.y - .5f * s),
                peer_ink(rgba, .85f), h * .5f, 0, 1.25f * s);
    const float cy = (a.y + b.y) * .5f;
    float x = a.x + 10.0f * s;
    dl->AddCircleFilled(ImVec2(x + 4.0f * s, cy), 4.0f * s, peer_ink(rgba), 16);
    x += 16.0f * s;
    k::PaintText(dl, k::Role::BodyMedium, title, ImVec2(x, cy - 9.0f * s), 18,
                 t::U32(t::text_primary));
    x += std::ceil(k::TextWidth(title, k::Role::BodyMedium)) * s;
    if (chip && chip[0]) {
        x += 6.0f * s;
        badge(dl, chip, ImVec2(x, cy - 8.0f * s), s, peer_ink(rgba, .28f),
              t::U32(t::text_primary), 16.0f);
        x += badge_width(chip) * s;
    }
    if (sub && sub[0]) {
        x += 9.0f * s;
        k::PaintText(dl, k::Role::Small, sub, ImVec2(x, cy - 8.0f * s), 16,
                     t::U32(t::text_muted));
    }
    return ImVec4(a.x, a.y, b.x, b.y);
}

ImVec2 to_im(const VisualizationPoint& p) {
    return ImVec2(p.x, p.y);
}

bool lower_contains(const std::string& haystack, const char* needle) {
    return icontains(haystack.c_str(), needle);
}
} // namespace

// ---- test / capture setters ------------------------------------------------------------------
void OverlayPanel::set_studio_collab_query(const char* text) noexcept {
    std::snprintf(studio_collab_query_, sizeof(studio_collab_query_), "%s", text ? text : "");
    studio_collab_cursor_ = 0;
    // An active field keeps its own copy of the text: release it so the new
    // query shows, then hand the focus back.
    if (ImGui::GetCurrentContext()) {
        ImGui::ClearActiveID();
        studio_collab_focus_ = studio_collab_open_;
    }
}
void OverlayPanel::set_studio_collab_code(const char* text) noexcept {
    std::snprintf(studio_collab_code_, sizeof(studio_collab_code_), "%s", text ? text : "");
}

// ---- local soft lock -------------------------------------------------------------------------
// Runs once per frame before the viewport's gestures (after its Esc / modal /
// focus abandons): a gizmo drag (mouse or modal G / R / S), a bone ring, IK
// diamond or bone modal, or a light pilot holds the room's soft lock on the
// object's uid while it lasts. Only an Editor or the Host asks; leaving the
// room drops it. Frames the viewport skips release it through
// cancel_sandbox_interaction().
void OverlayPanel::update_collab_drag_lock(const EditorSnapshot& state) {
    if (!rail_design_)
        return;
    const auto& sandbox = rail_design_->sandbox;
    const auto collab = editor_collab_snapshot();
    const bool connected = collab && collab->connected() && state.stage;
    const bool may_lock = connected && collab->can_edit();
    // The object a live gesture is moving: the gizmo (mouse or modal G / R /
    // S), a bone ring, an IK diamond or a bone modal on a character.
    std::uint32_t moving = 0;
    if (sandbox.gizmo.active)
        moving = sandbox.gizmo.uid;
    else if (sandbox.ring.active)
        moving = sandbox.ring.uid;
    else if (sandbox.ik_drag.active)
        moving = sandbox.ik_drag.uid;
    else if (sandbox.bone_modal.active)
        moving = sandbox.bone_modal.uid;
    else if (sandbox.pilot_light_uid)
        moving = sandbox.pilot_light_uid;
    const std::uint32_t want = may_lock ? moving : 0u;
    if (want == collab_drag_uid_)
        return;
    release_collab_drag_lock();
    if (want) {
        CameraPose p{};
        p[0] = double(kCollabOpDragLock);
        p[1] = 1;
        if (editor_enqueue(EditorAction::CollabCommand, double(want), &p))
            collab_drag_uid_ = want;
    }
}

void OverlayPanel::release_collab_drag_lock() noexcept {
    if (!collab_drag_uid_)
        return;
    const auto collab = editor_collab_snapshot();
    if (collab && collab->connected()) {
        CameraPose p{};
        p[0] = double(kCollabOpDragLock);
        p[1] = 0;
        editor_enqueue(EditorAction::CollabCommand, double(collab_drag_uid_), &p);
    }
    collab_drag_uid_ = 0;
}

// ---- viewport presence -----------------------------------------------------------------------
void OverlayPanel::draw_collab_presence(const EditorSnapshot& state, int pass) {
    CollabDrawn& drawn = collab_frame_drawn();
    const auto collab = editor_collab_snapshot();
    if (!collab || !collab->connected() || !state.stage || state.playing ||
        state.horizontal_fov <= 1 || camera_preview_clean() ||
        editor_recording_locks_cameras(editor_recording_status().state) ||
        sr::anim_clock().playing)
        return;
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    if (size.x <= 0 || size.y <= 0)
        return;
    const float s = panel_scale;
    const VisualizationView view{state.pose, state.horizontal_fov, double(size.x),
                                 double(size.y), 1};
    const bool geometry = pass == 0;
    auto* dl = geometry ? ImGui::GetBackgroundDrawList() : ImGui::GetWindowDrawList();
    dl->PushClipRect(ImVec2(0, 0), size, true);
    const ImU32 halo = IM_COL32(8, 12, 17, 170);
    const auto scene = editor_scene_sandbox_snapshot();
    const std::uint32_t count = std::min<std::uint32_t>(collab->peer_count, kCollabMaxPeers);

    // 1. Remote cameras: a colored frustum (apex edges, near plane, up
    //    triangle and a faint filled plane) with the peer's name tag above.
    for (std::uint32_t i = 0; i < count; ++i) {
        const CollabPeer& peer = collab->peers[i];
        if (peer.self() || !peer.camera_valid())
            continue;
        CameraPose pose{};
        for (std::size_t c = 0; c < 7; ++c)
            pose[c] = peer.camera[c];
        const double fov = peer.camera[6] > 1 && peer.camera[6] < 179 ? peer.camera[6] : 90.0;
        VisualizationFrustumLens lens{};
        VisualizationFrustumWorld world{};
        if (!visualization_frustum_lens(0.0, 0.0, fov, 16.0 / 9.0, 0.0, lens) ||
            !visualization_frustum_world(pose, lens, 40.0, world))
            continue;
        const ImU32 ink = peer_ink(peer.color_rgba, .95f);
        bool any = false;
        auto edge = [&](const std::array<double, 3>& a, const std::array<double, 3>& b,
                        float width) {
            VisualizationPoint sa{}, sb{};
            if (!project_visualization_line(view, a, b, sa, sb))
                return;
            if (geometry) {
                dl->AddLine(to_im(sa), to_im(sb), halo, (width + 2.0f) * s);
                dl->AddLine(to_im(sa), to_im(sb), ink, width * s);
            }
            any = true;
        };
        // The faint plane first, under its edges.
        VisualizationPoint corner[4]{};
        bool plane = true;
        for (int c = 0; c < 4; ++c)
            plane = plane && project_visualization_point(view, world.corners[c], corner[c]);
        if (plane && geometry)
            dl->AddQuadFilled(to_im(corner[0]), to_im(corner[1]), to_im(corner[2]),
                              to_im(corner[3]), peer_ink(peer.color_rgba, .14f));
        for (int c = 0; c < 4; ++c)
            edge(world.apex, world.corners[c], 1.3f);
        for (int c = 0; c < 4; ++c)
            edge(world.corners[c], world.corners[(c + 1) % 4], 1.9f);
        VisualizationPoint up[3]{};
        const bool up_on = project_visualization_point(view, world.up[0], up[0]) &&
                           project_visualization_point(view, world.up[1], up[1]) &&
                           project_visualization_point(view, world.up[2], up[2]);
        if (up_on) {
            if (geometry) {
                dl->AddTriangleFilled(to_im(up[0]), to_im(up[1]), to_im(up[2]),
                                      peer_ink(peer.color_rgba, .55f));
                dl->AddTriangle(to_im(up[0]), to_im(up[1]), to_im(up[2]), ink, 1.3f * s);
            }
            any = true;
        }
        VisualizationPoint eye{};
        const bool eye_on = project_visualization_point(view, world.apex, eye);
        if (eye_on) {
            if (geometry) {
                dl->AddCircleFilled(to_im(eye), 5.0f * s, halo, 16);
                dl->AddCircleFilled(to_im(eye), 3.5f * s, ink, 16);
            }
            any = true;
        }
        if (!any)
            continue;
        if (geometry) {
            ++drawn.frustums;
            continue;
        }
        // The tag rides above the up triangle (else the eye).
        ImVec2 anchor;
        if (up_on)
            anchor = to_im(up[1]);
        else if (eye_on)
            anchor = to_im(eye);
        else
            continue;
        const char* chip = peer.role == kCollabRoleEditor ? "" : collab_role_label(peer.role);
        std::string sub;
        if (peer.dragging())
            sub = peer_activity(*collab, peer, scene.get());
        else if (peer.following_me())
            sub = "Following you";
        viewport_tag(dl, anchor, 8.0f * s, s, peer.color_rgba, peer.name, chip, sub.c_str(),
                     size);
        ++drawn.tags;
    }

    // 2. Soft locks: a pulsing ring on the object a remote peer drags, with
    //    an "Edited by <name>" pill above it.
    const float pulse = .5f + .5f * std::sin(float(ImGui::GetTime()) * 4.0f);
    std::shared_ptr<const rig::PoseConfig> held_poses;
    bool held_poses_read = false;
    for (std::uint32_t i = 0; i < count; ++i) {
        const CollabPeer& peer = collab->peers[i];
        if (peer.self() || !peer.dragging())
            continue;
        const ss::Item* item = scene_item(scene.get(), peer.dragging_uid);
        if (!item)
            continue;
        std::array<double, 3> world{double(item->position[0]), double(item->position[1]),
                                    double(item->position[2])};
        // A prop held on a bone / socket publishes its offset in that frame:
        // ring it where the viewport draws it (the same held frame and parent
        // chain dolly_sandbox_scene_ui.cpp uses), not at the local offset.
        if (!held_poses_read) {
            held_poses = editor_scene_rig_snapshot();
            held_poses_read = true;
        }
        const unsigned scene_count = std::min<unsigned>(scene->count, unsigned(ss::kMaxItems));
        rig::BoneTransform held{};
        if (sandbox_held_frame(*scene, scene_count, held_poses.get(), item->uid, held)) {
            rig::BoneTransform frame{};
            if (sandbox_object_world_frame(*scene, scene_count, held_poses.get(), item->uid,
                                           frame))
                for (int axis = 0; axis < 3; ++axis)
                    world[std::size_t(axis)] = frame.position[axis];
        }
        VisualizationPoint at{};
        if (!project_visualization_point(view, world, at))
            continue;
        const ImVec2 c = to_im(at);
        const float r = 22.0f * s;
        if (!geometry) {
            char text[64];
            std::snprintf(text, sizeof(text), "Edited by %s", peer.name);
            viewport_tag(dl, c, r + 10.0f * s, s, peer.color_rgba, text, nullptr, nullptr, size);
            ++drawn.lock_badges;
            continue;
        }
        dl->AddCircleFilled(c, r + 10.0f * s * pulse, peer_ink(peer.color_rgba, .10f * (1 - pulse)),
                            48);
        dl->AddCircle(c, r + 7.0f * s * pulse, peer_ink(peer.color_rgba, .45f * (1 - pulse)), 48,
                      2.0f * s);
        dl->AddCircleFilled(c, r, peer_ink(peer.color_rgba, .12f), 48);
        dl->AddCircle(c, r, halo, 48, 4.4f * s);
        dl->AddCircle(c, r, peer_ink(peer.color_rgba), 48, 2.4f * s);
        dl->AddCircleFilled(c, 3.0f * s, peer_ink(peer.color_rgba), 12);
    }
    dl->PopClipRect();
}

// ---- the Collab modal ------------------------------------------------------------------------
void OverlayPanel::draw_studio_collab(const EditorSnapshot& state) {
    if (!rail_design_)
        return;
    auto& d = *rail_design_;
    auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const float font_scale = s / rail_font_dpi_;
    const float dw = io.DisplaySize.x;
    const float dh = io.DisplaySize.y;
    const auto collab = editor_collab_snapshot();
    const CollabSnapshot* snap = collab.get();
    const bool connected = snap && snap->connected();
    const bool connecting = snap && snap->state == kCollabConnecting;
    const bool host = connected && snap->host();
    const auto scene = editor_scene_sandbox_snapshot();
    const char* query = studio_collab_query_;

    auto send_op = [&](unsigned op, double value = 0, double a1 = 0) {
        CameraPose p{};
        p[0] = double(op);
        p[1] = a1;
        return d.send(EditorAction::CollabCommand, value, &p);
    };
    // pose[1..4] carry the four code chunks; pose[5..6] stay 0.
    auto join = [&](const char* code) {
        static_assert(kCollabCodeChunks == 4, "CollabCommand join packs pose[1..4]");
        double chunks[kCollabCodeChunks]{};
        if (!encode_room_code_chunks(code, chunks))
            return false;
        CameraPose p{};
        p[0] = double(kCollabOpJoin);
        for (std::size_t c = 0; c < kCollabCodeChunks; ++c)
            p[1 + c] = chunks[c];
        return d.send(EditorAction::CollabCommand, double(studio_collab_mode_), &p);
    };

    // The list: section headers, peers and the room's actions, all filtered
    // by the one field.
    struct Row {
        int kind = 0; // 0 section, 1 peer, 2 action
        std::string title, sub, chip;
        Ico glyph = Ico::People;
        int peer = -1;
        unsigned op = 0;
        double value = 0, a1 = 0;
        bool close = false;
        std::string code; // a Join row's room code
    };
    std::vector<Row> rows;
    std::vector<int> selectable;
    unsigned peer_matches = 0;
    if (connected) {
        const std::uint32_t count = std::min<std::uint32_t>(snap->peer_count, kCollabMaxPeers);
        std::vector<Row> peers;
        for (std::uint32_t i = 0; i < count; ++i) {
            const CollabPeer& peer = snap->peers[i];
            const std::string activity = peer_activity(*snap, peer, scene.get());
            if (!icontains(peer.name, query) && !icontains(collab_role_label(peer.role), query) &&
                !lower_contains(activity, query))
                continue;
            Row r;
            r.kind = 1;
            r.title = peer.name[0] ? peer.name : "Guest";
            r.sub = activity;
            r.peer = int(i);
            r.op = kCollabOpJumpPeer;
            r.value = double(peer.peer_id);
            r.close = true;
            peers.push_back(std::move(r));
        }
        peer_matches = unsigned(peers.size());
        if (!peers.empty()) {
            Row head;
            char text[48];
            std::snprintf(text, sizeof(text), "In this room %s %u/%u", kDot, unsigned(count),
                          unsigned(kCollabMaxPeers));
            head.title = text;
            rows.push_back(std::move(head));
            for (auto& r : peers)
                rows.push_back(std::move(r));
        }
    }
    std::vector<Row> actions;
    auto action = [&](Ico glyph, const char* title, const char* sub, unsigned op, double value,
                      double a1, bool close, const char* chip = "") {
        if (!icontains(title, query) && !icontains(sub, query))
            return;
        Row r;
        r.kind = 2;
        r.glyph = glyph;
        r.title = title;
        r.sub = sub;
        r.chip = chip;
        r.op = op;
        r.value = value;
        r.a1 = a1;
        r.close = close;
        actions.push_back(std::move(r));
    };
    if (connected) {
        if (host) {
            action(Ico::Look, "How-to mode: Lock all to Viewer",
                   "Workshop: everyone watches, only you edit the stage", kCollabOpWorkshop, 0, 1,
                   false, "Host");
            action(Ico::People, "Allow all to Edit",
                   "Open the stage: every guest becomes an Editor", kCollabOpWorkshop, 1, 1, false,
                   "Host");
            action(Ico::Focus, "Summon everyone to my view",
                   "Fly every guest's camera to where you are looking", kCollabOpSummonAll, 0, 0,
                   true, "Host");
        } else if (const CollabPeer* lead = snap->host_peer()) {
            const bool following_host = snap->following() && snap->follow_peer_id == lead->peer_id;
            action(Ico::Jump, "Jump to Host", "Fly your camera to the Host's view",
                   kCollabOpJumpPeer, double(lead->peer_id), 0, true);
            action(Ico::Follow, following_host ? "Stop following Host" : "Follow Host",
                   following_host ? "Fly your own camera again"
                                  : "Ride along with the Host's camera",
                   kCollabOpFollowPeer, following_host ? 0.0 : double(lead->peer_id), 0, true);
        }
        action(Ico::Copy, "Copy room code", "Put the room code on the clipboard to share",
               kCollabOpCopyCode, 0, 0, false, snap->room_code);
        if (host)
            action(Ico::Settings, "Desktop Collab settings...",
                   "Relay URL, display name and room passcode", kCollabOpOpenDesktop, 0, 0, true);
        action(Ico::Leave, "Leave room", "Disconnect; the stage stays as it is now",
               kCollabOpLeave, 0, 0, false);
    } else {
        // A room code typed into the filter joins straight from the list.
        std::string typed;
        for (const char* c = query; *c; ++c)
            if (!std::isspace(static_cast<unsigned char>(*c)))
                typed.push_back(char(std::toupper(static_cast<unsigned char>(*c))));
        double probe[kCollabCodeChunks]{};
        if (!connecting && typed.size() >= 6 && encode_room_code_chunks(typed.c_str(), probe)) {
            Row r;
            r.kind = 2;
            r.glyph = Ico::Jump;
            r.title = "Join " + typed;
            r.sub = studio_collab_mode_ == 1 ? "Join this room on the local network"
                                             : "Join this room over the Relay";
            r.op = kCollabOpJoin;
            r.code = typed;
            r.chip = studio_collab_mode_ == 1 ? "LAN" : "Relay";
            actions.push_back(std::move(r));
        }
        action(Ico::People, "Host Stage (Relay)", "Open a room anyone can join with its code",
               kCollabOpHost, 0, 1, false);
        action(Ico::People, "Host Stage (Local LAN)",
               "Open a room for this network only, no Relay needed", kCollabOpHost, 1, 1, false);
        action(Ico::Look, "Host How-to Workshop (Viewers)",
               "Guests join as Viewers; you present the stage", kCollabOpHost,
               double(studio_collab_mode_), 0, false);
        action(Ico::Settings, "Desktop Collab settings...",
               "Relay URL, display name and room passcode", kCollabOpOpenDesktop, 0, 0, true);
    }
    if (!actions.empty()) {
        Row head;
        head.title = connected ? (host ? "Workshop & room" : "Room") : "Start or join";
        rows.push_back(std::move(head));
        for (auto& r : actions)
            rows.push_back(std::move(r));
    }
    for (int i = 0; i < int(rows.size()); ++i)
        if (rows[std::size_t(i)].kind != 0)
            selectable.push_back(i);
    const int count = int(selectable.size());
    studio_collab_cursor_ = count ? std::clamp(studio_collab_cursor_, 0, count - 1) : 0;

    auto run_row = [&](const Row& r) {
        if (r.kind == 1) {
            const CollabPeer& peer = snap->peers[std::size_t(r.peer)];
            if (peer.self() || !peer.camera_valid())
                return; // nothing to fly to (the row's Jump is disabled too)
            send_op(kCollabOpJumpPeer, double(peer.peer_id));
        } else if (r.op == kCollabOpJoin) {
            join(r.code.c_str());
        } else {
            send_op(r.op, r.value, r.a1);
        }
        if (r.close)
            studio_collab_open_ = false;
    };

    // ---- layout (Quick Search's card, design px) ----
    constexpr float kTop = 50.0f, kRow = 44.0f, kSection = 28.0f, kFoot = 34.0f, kListPad = 6.0f;
    const bool warn = snap && ((connected && snap->warning()) ||
                               (snap->state == kCollabError && snap->notice[0]));
    const float strip = connected || connecting ? 58.0f : 96.0f;
    const float warn_h = warn ? 34.0f : 0.0f;
    float list_wanted_dp = 0.0f;
    for (const Row& r : rows)
        list_wanted_dp += r.kind == 0 ? kSection : kRow;
    if (rows.empty())
        list_wanted_dp = 56.0f;
    const float card_w = std::round(std::min(620.0f * s, dw - 32.0f * s));
    const float card_y = std::round(std::min(118.0f * s, dh * .14f));
    const float head_h = kTop + strip + warn_h;
    const float list_room =
        std::max(kRow * s, dh - card_y - (head_h + kFoot + 2 * kListPad + 60.0f) * s);
    const float list_wanted = list_wanted_dp * s;
    const float list_h = std::min({list_wanted, 10.5f * kRow * s, list_room});
    const float card_h = std::round((head_h + 2 * kListPad + kFoot) * s + list_h);
    const ImVec2 ca(std::round((dw - card_w) * .5f), card_y);
    const ImVec2 cb(ca.x + card_w, ca.y + card_h);

    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(dw, dh));
    const bool opening = studio_collab_focus_;
    if (opening)
        ImGui::SetNextWindowFocus();
    ImGui::Begin("##studio-collab", nullptr, flags);
    ImGui::SetWindowFontScale(font_scale);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(dw, dh), tint(t::bg_window, .6f));
    k::DropShadow(dl, ImRect(ca, cb), 10.0f, ImVec4(0, 0, 0, .55f), 44.0f, 16.0f);
    glass(dl, rail_background_, ca, cb, s, 10.0f);
    studio_rects_[5] = ImVec4(ca.x, ca.y, cb.x, cb.y);
    rail_drawer_rects_[2] = ImVec4(0, 0, dw, dh);
    if (ImGui::IsMouseClicked(0) && !ImRect(ca, cb).Contains(io.MousePos) && !opening) {
        studio_collab_open_ = false;
        ImGui::End();
        return;
    }

    // Search bar.
    const float esc_w = keycap_width("Esc") * s;
    const bool was_empty = studio_collab_query_[0] == 0;
    if (search_field("##studio-collab-query", studio_collab_query_,
                     int(sizeof(studio_collab_query_)),
                     ImRect(ImVec2(ca.x + 6.0f * s, ca.y + 10.0f * s),
                            ImVec2(cb.x - 24.0f * s - esc_w, ca.y + 40.0f * s)),
                     s, "Filter peers, room code, or actions...", false,
                     &studio_collab_focus_) ||
        was_empty != (studio_collab_query_[0] == 0)) {
        studio_collab_cursor_ = 0;
        studio_collab_scroll_ = true;
    }
    keycap(dl, "Esc", ImVec2(cb.x - 14.0f * s - esc_w, ca.y + 15.0f * s), s);
    hairline(dl, ca.x + s, cb.x - s, ca.y + kTop * s, s);

    // ---- room strip ----
    const float sx0 = ca.x + 14.0f * s, sx1 = cb.x - 14.0f * s;
    const float sy = ca.y + kTop * s;
    bool code_active = false, code_entered = false;
    if (connected || connecting) {
        const float cy = sy + strip * .5f * s;
        float x = sx0;
        dl->AddCircleFilled(ImVec2(x + 5.0f * s, cy), 5.0f * s, state_ink(snap), 20);
        if (connected)
            dl->AddCircle(ImVec2(x + 5.0f * s, cy), 8.5f * s, tint(kCollabLive, .35f), 24,
                          1.2f * s);
        x += 20.0f * s;
        // Room badge: the code in BodyMedium on the field colour.
        const char* code = snap->room_code[0] ? snap->room_code : "DOLLY-......";
        const float code_w = (std::ceil(k::TextWidth(code, k::Role::BodyMedium)) + 22.0f) * s;
        dl->AddRectFilled(ImVec2(x, cy - 15.0f * s), ImVec2(x + code_w, cy + 15.0f * s),
                          t::U32(t::bg_field), 5.0f * s);
        k::PaintText(dl, k::Role::BodyMedium, code, ImVec2(x + 11.0f * s, cy - 9.0f * s), 18,
                     t::U32(connected ? t::text_primary : t::text_muted));
        x += code_w + 4.0f * s;
        if (connected) {
            if (icon_button("##collab-copy", Ico::Copy, ImVec2(x, cy - 13.0f * s), s,
                            "Copy the room code to share it.", 26.0f, false, 15.0f))
                send_op(kCollabOpCopyCode);
            x += 34.0f * s;
            const char* transport = snap->mode == kCollabModeLan ? "LAN" : "Relay";
            badge(dl, transport, ImVec2(x, cy - 9.0f * s), s, t::U32(t::button_default),
                  t::U32(t::text_muted));
            x += (badge_width(transport) + 6.0f) * s;
            char peers[16];
            std::snprintf(peers, sizeof(peers), "%u/%u", unsigned(snap->peer_count),
                          unsigned(kCollabMaxPeers));
            badge(dl, peers, ImVec2(x, cy - 9.0f * s), s, tint(t::accent_default, .35f),
                  t::U32(t::text_primary));
            x += (badge_width(peers) + 6.0f) * s;
            if (host) {
                const bool locked = snap->default_role == kCollabRoleViewer;
                const char* work = locked ? "Workshop: Viewers" : "Workshop: Open";
                badge(dl, work, ImVec2(x, cy - 9.0f * s), s,
                      locked ? tint(kCollabAmber, .26f) : t::U32(t::button_default),
                      t::U32(locked ? t::text_primary : t::text_muted));
                x += (badge_width(work) + 6.0f) * s;
            } else {
                const char* role = collab_role_label(snap->local_role);
                badge(dl, role, ImVec2(x, cy - 9.0f * s), s,
                      snap->local_role == kCollabRoleViewer ? tint(kCollabAmber, .26f)
                                                            : t::U32(t::button_default),
                      t::U32(t::text_primary));
                x += (badge_width(role) + 6.0f) * s;
            }
        } else {
            k::PaintText(dl, k::Role::Body, "Connecting...", ImVec2(x + 4.0f * s, cy - 9.0f * s),
                         18, t::U32(t::text_muted));
        }
        const Ico leave_glyph = Ico::Leave;
        const char* leave = connected ? "Leave" : "Cancel";
        const float leave_w = button_width(leave, true) * s;
        if (kara_button("##collab-leave", leave, ImVec2(sx1 - leave_w, cy - 14.0f * s), leave_w,
                        28.0f * s, s, Btn::Quiet,
                        connected ? "Leave the room; your stage stays as it is now."
                                  : "Stop connecting.",
                        &leave_glyph))
            send_op(kCollabOpLeave);
    } else {
        // Row 1: transport tabs, the workshop switch and Host Stage.
        const float r1 = sy + 12.0f * s;
        static const char* const kModes[2] = {"Relay", "Local LAN"};
        const int picked = segmented("##collab-mode", kModes, studio_collab_mode_,
                                     ImVec2(sx0, r1), 30.0f * s, s);
        if (picked >= 0)
            studio_collab_mode_ = picked;
        const char* host_label = "Host Stage";
        const Ico host_glyph = Ico::People;
        const float host_w = button_width(host_label, true) * s;
        if (kara_button("##collab-host", host_label, ImVec2(sx1 - host_w, r1), host_w,
                        30.0f * s, s, Btn::Primary,
                        studio_collab_mode_ == 1
                            ? "Open a room on this network; share its code to invite."
                            : "Open a room over the Relay; share its code to invite.",
                        &host_glyph))
            send_op(kCollabOpHost, double(studio_collab_mode_),
                    studio_collab_workshop_ ? 0.0 : 1.0);
        const char* how_to = "How-to mode (Viewers)";
        const float sw = switch_width(how_to) * s;
        if (kara_switch("##collab-workshop", how_to, studio_collab_workshop_,
                        ImVec2(sx1 - host_w - 14.0f * s - sw, r1), 30.0f * s, s,
                        "Guests join as Viewers: they watch while you present."))
            studio_collab_workshop_ = !studio_collab_workshop_;
        // Row 2: the room code, Join and the desktop settings.
        const float r2 = r1 + 40.0f * s;
        const char* settings = "Settings...";
        const float set_w = button_width(settings, false) * s;
        const char* join_label = "Join";
        const float join_w = button_width(join_label, false) * s + 12.0f * s;
        const float field_x1 = sx1 - set_w - 8.0f * s - join_w - 8.0f * s;
        kara_field("##collab-code", studio_collab_code_, sizeof(studio_collab_code_),
                   ImRect(ImVec2(sx0, r2), ImVec2(field_x1, r2 + 30.0f * s)), s,
                   studio_collab_mode_ == 1 ? "Host:port or room code (e.g. 192.168.1.50:47830)"
                                            : "Room code (DOLLY-XXXXXX)",
                   &code_entered, &code_active);
        double probe[kCollabCodeChunks]{};
        const bool code_ok = encode_room_code_chunks(studio_collab_code_, probe);
        if (kara_button("##collab-join", join_label, ImVec2(field_x1 + 8.0f * s, r2), join_w,
                        30.0f * s, s, code_ok ? Btn::Default : Btn::Quiet,
                        code_ok ? "Join this room." : "Type a room code first.") ||
            (code_entered && code_ok))
            join(studio_collab_code_);
        if (kara_button("##collab-settings", settings, ImVec2(sx1 - set_w, r2), set_w, 30.0f * s,
                        s, Btn::Quiet,
                        "Desktop Collab settings: Relay URL, display name and passcode.")) {
            send_op(kCollabOpOpenDesktop);
            studio_collab_open_ = false;
        }
    }
    float list_top = sy + strip * s;
    if (warn) {
        const bool error = snap->state == kCollabError;
        const ImVec2 w0(ca.x + 10.0f * s, list_top), w1(cb.x - 10.0f * s, list_top + 28.0f * s);
        dl->AddRectFilled(w0, w1, tint(error ? t::status_error : kCollabAmber, .16f), 5.0f * s);
        dl->AddRectFilled(ImVec2(w0.x, w0.y + 6.0f * s), ImVec2(w0.x + 3.0f * s, w1.y - 6.0f * s),
                          t::U32(error ? t::status_error : kCollabAmber), 1.5f * s);
        const float room = (w1.x - w0.x - 24.0f * s) / s;
        k::PaintText(dl, k::Role::Small, fit_text(snap->notice, room, k::Role::Small).c_str(),
                     ImVec2(w0.x + 12.0f * s, (w0.y + w1.y) * .5f - 8.0f * s), 16,
                     t::U32(t::text_primary));
        list_top += warn_h * s;
    }
    hairline(dl, ca.x + s, cb.x - s, list_top, s);

    // Keyboard: Up / Down walk the runnable rows, Enter runs (unless the room
    // code field owns it).
    if (count && !code_active) {
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) {
            studio_collab_cursor_ = (studio_collab_cursor_ + 1) % count;
            studio_collab_scroll_ = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) {
            studio_collab_cursor_ = (studio_collab_cursor_ + count - 1) % count;
            studio_collab_scroll_ = true;
        }
    }
    int run = -1;
    if (count && !code_active && !code_entered &&
        (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
         ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
        run = selectable[std::size_t(studio_collab_cursor_)];

    // ---- the list ----
    const ImVec2 list_at(ca.x + kListPad * s, list_top + kListPad * s);
    const bool list_scrolls = list_wanted > list_h + .5f;
    ImGui::SetCursorScreenPos(list_at);
    ImGui::BeginChild("##studio-collab-list", ImVec2(card_w - 2 * kListPad * s, list_h),
                      ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground |
                          (list_scrolls ? 0 : ImGuiWindowFlags_NoScrollbar));
    auto* rdl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float row_w = ImGui::GetContentRegionAvail().x - (list_scrolls ? 4.0f * s : 0.0f);
    const bool pointer_moved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
    if (rows.empty()) {
        k::PaintText(rdl, k::Role::Body, "Nothing matches.",
                     ImVec2(origin.x + 10.0f * s, origin.y + 10.0f * s), 18,
                     t::U32(t::text_muted));
        k::PaintText(rdl, k::Role::Small, "Try a peer's name, a role or an action.",
                     ImVec2(origin.x + 10.0f * s, origin.y + 29.0f * s), 16, t::U32(t::text_dim));
    }
    float y = origin.y;
    int selectable_index = -1;
    unsigned drawn_rows = 0, drawn_peers = 0;
    for (int i = 0; i < int(rows.size()); ++i) {
        const Row& r = rows[std::size_t(i)];
        if (r.kind == 0) {
            const float hy = y + (kSection - 16.0f) * .5f * s + 2.0f * s;
            k::PaintText(rdl, k::Role::Small, r.title.c_str(), ImVec2(origin.x + 10.0f * s, hy),
                         16, t::U32(t::text_dim));
            y += kSection * s;
            continue;
        }
        ++selectable_index;
        ++drawn_rows;
        const int sel = selectable_index;
        const ImVec2 p0(origin.x, y);
        const ImVec2 p1(p0.x + row_w, p0.y + (kRow - 2.0f) * s);
        y += kRow * s;
        // Channel 0 takes the row fill (painted once the row's hover state is
        // known); the inline controls and the text draw on channel 1 above it.
        rdl->ChannelsSplit(2);
        rdl->ChannelsSetCurrent(1);
        // Inline controls first (they sit on top of the row's press area).
        float right = p1.x - 12.0f * s;
        const float cy = (p0.y + p1.y) * .5f;
        bool control_hovered = false;
        ImGui::PushID(i);
        if (r.kind == 1) {
            ++drawn_peers;
            const CollabPeer& peer = snap->peers[std::size_t(r.peer)];
            if (peer.self()) {
                right -= badge_width("You") * s;
                badge(rdl, "You", ImVec2(right, cy - 9.0f * s), s, t::U32(t::button_default),
                      t::U32(t::text_muted));
                right -= 10.0f * s;
            } else {
                auto inline_button = [&](const char* id, const char* label, Btn style,
                                         const char* tip, float extra = 0.0f,
                                         bool enabled = true) {
                    const float w = (std::ceil(k::TextWidth(label, k::Role::Label)) + 20.0f +
                                     extra) * s;
                    right -= w;
                    const ImVec2 at(right, cy - 13.0f * s);
                    const bool clicked = kara_button(id, label, at, w, 26.0f * s, s, style, tip,
                                                     nullptr, enabled);
                    control_hovered |= ImGui::IsItemHovered();
                    right -= 6.0f * s;
                    return clicked;
                };
                if (host) {
                    right -= 26.0f * s;
                    char tip[64];
                    std::snprintf(tip, sizeof(tip), "Remove %s from the room.", peer.name);
                    if (icon_button("##kick", Ico::Close, ImVec2(right, cy - 13.0f * s), s, tip,
                                    26.0f, false, 14.0f))
                        send_op(kCollabOpKickPeer, double(peer.peer_id));
                    control_hovered |= ImGui::IsItemHovered();
                    right -= 6.0f * s;
                    if (peer.role != kCollabRoleHost) {
                        const bool editor = peer.role == kCollabRoleEditor;
                        // The action, not the state (the role chip beside
                        // the name shows the state), as on the desktop.
                        if (inline_button("##role", editor ? "Make Viewer" : "Make Editor",
                                          Btn::Default,
                                          editor ? "Make a Viewer: they can watch, not edit."
                                                 : "Make an Editor: they can change the stage."))
                            send_op(kCollabOpSetRole, double(peer.peer_id), editor ? 0.0 : 1.0);
                    }
                }
                const bool following = snap->following() && snap->follow_peer_id == peer.peer_id;
                if (inline_button("##follow", following ? "Following" : "Follow",
                                  following ? Btn::On : Btn::Default,
                                  following ? "Stop following; fly your own camera again."
                                            : "Ride along with this peer's camera."))
                    send_op(kCollabOpFollowPeer, following ? 0.0 : double(peer.peer_id));
                if (inline_button("##jump", "Jump", Btn::Default,
                                  "Fly your camera to this peer's view.", 0.0f,
                                  peer.camera_valid())) {
                    send_op(kCollabOpJumpPeer, double(peer.peer_id));
                }
            }
        } else if (!r.chip.empty()) {
            right -= badge_width(r.chip.c_str()) * s;
            badge(rdl, r.chip.c_str(), ImVec2(right, cy - 9.0f * s), s,
                  r.chip == "Host" ? tint(t::accent_default, .3f) : t::U32(t::button_default),
                  t::U32(t::text_muted));
            right -= 10.0f * s;
        }
        const Press row = press("##row", p0, ImVec2(std::max(1.0f, right - p0.x), (kRow - 2.0f) * s));
        ImGui::PopID();
        if ((row.hovered || control_hovered) && pointer_moved)
            studio_collab_cursor_ = sel;
        if (row.clicked)
            run = i;
        const bool current = sel == studio_collab_cursor_;
        rdl->ChannelsSetCurrent(0);
        if (current) {
            rdl->AddRectFilled(p0, p1, t::U32(t::bg_rail_selected), 5.0f * s);
            rdl->AddRectFilled(ImVec2(p0.x, p0.y + 9.0f * s),
                               ImVec2(p0.x + 3.0f * s, p1.y - 9.0f * s),
                               t::U32(t::accent_default), 1.5f * s);
            if (studio_collab_scroll_) {
                ImGui::SetCursorScreenPos(p0);
                ImGui::Dummy(ImVec2(1.0f, (kRow - 2.0f) * s));
                ImGui::SetScrollHereY(.5f);
            }
        } else if (row.hovered || control_hovered) {
            rdl->AddRectFilled(p0, p1, t::U32(t::button_default), 5.0f * s);
        }
        rdl->ChannelsSetCurrent(1);
        const ImVec2 box(p0.x + 10.0f * s, cy - 14.0f * s);
        float title_right = right;
        if (r.kind == 1) {
            const CollabPeer& peer = snap->peers[std::size_t(r.peer)];
            const ImVec2 c(box.x + 14.0f * s, cy);
            rdl->AddCircleFilled(c, 14.0f * s, peer_ink(peer.color_rgba, .22f), 32);
            rdl->AddCircle(c, 14.0f * s, peer_ink(peer.color_rgba, .9f), 32, 1.25f * s);
            char initial[2] = {char(std::toupper(static_cast<unsigned char>(
                                   peer.name[0] ? peer.name[0] : '?'))),
                               0};
            if (static_cast<unsigned char>(initial[0]) >= 0x80)
                initial[0] = '*';
            const float iw = k::TextWidth(initial, k::Role::BodyMedium) * s;
            k::PaintText(rdl, k::Role::BodyMedium, initial, ImVec2(c.x - iw * .5f, cy - 9.0f * s),
                         18, peer_ink(peer.color_rgba));
            // Status dot: green while live, amber while dragging.
            const ImVec2 dot(c.x + 10.0f * s, cy + 10.0f * s);
            rdl->AddCircleFilled(dot, 4.5f * s, t::U32(t::bg_surface), 12);
            rdl->AddCircleFilled(dot, 3.2f * s,
                                 t::U32(peer.dragging() ? kCollabAmber : kCollabLive), 12);
        } else {
            rdl->AddRectFilled(box, ImVec2(box.x + 28.0f * s, box.y + 28.0f * s),
                               current ? tint(t::accent_default, .45f) : t::U32(t::bg_field),
                               6.0f * s);
            icon(rdl, r.glyph, ImVec2(box.x + 14.0f * s, cy), s,
                 t::U32(current ? t::text_primary : t::text_muted));
        }
        const float text_x = box.x + 38.0f * s;
        float title_room = std::max(40.0f, (title_right - text_x) / s);
        std::string role_chip;
        if (r.kind == 1) {
            const CollabPeer& peer = snap->peers[std::size_t(r.peer)];
            role_chip = collab_role_label(peer.role);
            title_room = std::max(30.0f, title_room - badge_width(role_chip.c_str()) - 8.0f);
        }
        const std::string title = fit_text(r.title.c_str(), title_room, k::Role::BodyMedium);
        k::PaintText(rdl, k::Role::BodyMedium, title.c_str(), ImVec2(text_x, cy - 17.0f * s), 18,
                     t::U32(current || row.hovered ? t::text_primary : t::text_muted));
        if (!role_chip.empty()) {
            const CollabPeer& peer = snap->peers[std::size_t(r.peer)];
            const float bx =
                text_x + (std::ceil(k::TextWidth(title.c_str(), k::Role::BodyMedium)) + 8.0f) * s;
            badge(rdl, role_chip.c_str(), ImVec2(bx, cy - 16.0f * s), s,
                  peer.role == kCollabRoleHost     ? tint(t::accent_default, .4f)
                  : peer.role == kCollabRoleViewer ? tint(kCollabAmber, .24f)
                                                   : t::U32(t::button_default),
                  t::U32(peer.role == kCollabRoleEditor ? t::text_muted : t::text_primary), 16.0f);
        }
        const float sub_room = std::max(40.0f, (title_right - text_x) / s);
        ImU32 sub_ink = t::U32(t::text_dim);
        if (r.kind == 1) {
            const CollabPeer& peer = snap->peers[std::size_t(r.peer)];
            if (peer.dragging())
                sub_ink = peer_ink(peer.color_rgba);
            else if (peer.following_me())
                sub_ink = t::U32(t::text_muted);
        }
        k::PaintText(rdl, k::Role::Small, fit_text(r.sub.c_str(), sub_room, k::Role::Small).c_str(),
                     ImVec2(text_x, cy + 1.0f * s), 16, sub_ink);
        rdl->ChannelsMerge();
    }
    studio_collab_scroll_ = false;
    if (!rows.empty()) {
        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(ImVec2(1.0f, list_wanted));
    }
    ImGui::EndChild();

    // Footer: the keys that drive the list and the result count.
    const float foot_y = cb.y - kFoot * s;
    hairline(dl, ca.x + s, cb.x - s, foot_y, s);
    {
        float x = ca.x + 14.0f * s;
        const float chip_y = foot_y + 7.0f * s;
        auto hint = [&](const char* keys, const char* text) {
            keycap(dl, keys, ImVec2(x, chip_y), s);
            x += (keycap_width(keys) + 6.0f) * s;
            k::PaintText(dl, k::Role::Small, text, ImVec2(x, chip_y + 2.0f * s), 16,
                         t::U32(t::text_dim));
            x += (std::ceil(k::TextWidth(text, k::Role::Small)) + 14.0f) * s;
        };
        hint("Up", "");
        x -= 16.0f * s;
        hint("Down", "Navigate");
        hint("Enter", "Run");
        hint("Esc", "Close");
        char total[48];
        if (connected)
            std::snprintf(total, sizeof(total), "%u peer%s %s %d result%s", peer_matches,
                          peer_matches == 1 ? "" : "s", kDot, count, count == 1 ? "" : "s");
        else
            std::snprintf(total, sizeof(total), "%d result%s", count, count == 1 ? "" : "s");
        const float total_w = k::TextWidth(total, k::Role::Small) * s;
        k::PaintText(dl, k::Role::Small, total,
                     ImVec2(cb.x - 14.0f * s - total_w, chip_y + 2.0f * s), 16,
                     t::U32(t::text_dim));
    }
    ImGui::End();
    CollabDrawn& drawn = collab_frame_drawn();
    drawn.modal_rows = drawn_rows;
    drawn.peer_rows = drawn_peers;
    if (run >= 0)
        run_row(rows[std::size_t(run)]);
}
} // namespace dolly
