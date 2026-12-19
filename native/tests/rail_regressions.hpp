#include "dolly_rig_expressions.hpp"
#include "dolly_weather_runtime.hpp"
#include "dolly_depth.hpp"
#include "dolly_rig_appearance.hpp"
#include <cstring>
#include <vector>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
// Real rail controls and WARP screenshots; synthetic data, no game access.
#include "../src/dolly_overlay_assets.hpp"
#pragma push_macro("small") // rpcndr.h defines small as char
#undef small
#include "../src/dolly_rail_fields.hpp"
#pragma pop_macro("small")
#include "../src/dolly_rail_icons.h"
#include "dolly_sandbox_catalog.hpp"
#include "../vendor/imgui/backends/imgui_impl_dx11.h"
// anim_dock_regressions.hpp (included after this file).
static void anim_dock_regressions(const char* output);
// The expected timings come from Kara's supplied rail.cpp (EaseAnim and Frame),
// checked against the actual window geometry and emitted text, not a test tween.
static void rail_motion_regressions() {
    auto* previous = ImGui::GetCurrentContext();
    const auto saved = snapshot;
    SetEnvironmentVariableA("DOLLY_UI_LAYOUT_FILE", "none");
    for (const auto size :
         {ImVec2(1280, 720), ImVec2(1920, 1080), ImVec2(2560, 1440), ImVec2(3840, 2160)}) {
        auto* ctx = ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.DisplaySize = size;
        io.DeltaTime = .01f;
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        dolly::OverlayPanel panel;
        panel.set_studio_layout(false);
        panel.style_panel();
        // Reserve non-white atlas UVs for glyphs in the opacity assertions;
        // ImGui can otherwise texture anti-aliased icon strokes from this atlas.
        ImGui::GetStyle().AntiAliasedLinesUseTex = false;
        panel.initialize_layout();
        panel.load_panel_fonts(1.5f);
        io.Fonts->Build();
        snapshot = {};
        snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused = true;
        snapshot.manual_active = snapshot.attach_available = true;
        snapshot.owner = dolly::EditorOwner::Panel;
        snapshot.camera_count = 2;
        snapshot.horizontal_fov = 90;
        snapshot.duration = 3;
        snapshot.speed = 400;
        auto frame = [&] {
            ImGui::NewFrame();
            panel.draw_rail(snapshot);
            ImGui::Render();
        };
        auto frames = [&](int count) {
            while (count--)
                frame();
        };
        auto window = [&](unsigned tab) {
            char name[32];
            std::snprintf(name, sizeof(name), "##rail-tab%u", tab);
            return ImGui::FindWindowByName(name);
        };
        auto choose = [&](unsigned tab) {
            ctx->NavNextActivateId = window(tab)->GetID("##rail-button");
            frame();
        };
        auto text_alpha = [&](ImGuiWindow* w) {
            unsigned maximum = 0;
            for (const auto& v : w->DrawList->VtxBuffer)
                if (v.uv.x != io.Fonts->TexUvWhitePixel.x || v.uv.y != io.Fonts->TexUvWhitePixel.y)
                    maximum = std::max(maximum, (v.col >> IM_COL32_A_SHIFT) & 255u);
            return maximum;
        };
        const float scale = size.y / 1080;
        io.AddMousePosEvent(-100, -100);
        frames(3);
        {
            // Multi-line info bubbles: every explicit '\n' paragraph (each
            // word-wrapped) counts toward the height, so the last line of the
            // four-line Shadows budget tooltip is never clipped, and the
            // bubble stays inside the display at every corner.
            namespace rk = dolly::rail_kit;
            // A kit context of its own: the rail's fonts are its own business,
            // so the bubble is measured with the atlas default at the rail scale.
            rk::Context tip_kit;
            ImFont* const tip_font = io.Fonts->Fonts[0];
            const float ks = dolly::rail_layout_scale(size);
            auto tip_scope = [&](auto&& body) {
                rk::Scope kscope(tip_kit);
                rk::SetFonts(tip_font, tip_font, tip_font, tip_font, tip_font, 1.0f);
                rk::SetScale(ks);
                body();
            };
            const char* budget =
                "Shadow maps the engine renders each frame (budget 32).\n"
                "Spot: 4  \xC2\xB7  Barn: 2  \xC2\xB7  Omni: 18  \xC2\xB7  Directional: 5\n"
                "7 of 9 lights cast shadows.\n"
                "Over budget: turn off Cast shadows on lights that do not need them.";
            int lines = 0, one = 0, wrapped = 0, blank = 0;
            ImVec2 box{}, single{};
            ImGui::NewFrame();
            tip_scope([&] {
                box = rk::MeasureTooltip(budget, &lines);
                single = rk::MeasureTooltip("Shadow maps", &one);
                rk::MeasureTooltip("Line one\nLine two that is long enough to wrap past three "
                                   "hundred design pixels of Inter body text in the bubble",
                                   &wrapped);
                rk::MeasureTooltip("Above\n\nBelow\n", &blank);
            });
            ImGui::Render();
            require(lines >= 4 && one == 1 && box.y > single.y &&
                        std::abs(box.y - std::round((16.0f * float(lines) + 12.0f) * ks)) <= 1.0f &&
                        box.y >= std::round(76.0f * ks) - 1.0f && box.x <= 324.0f * ks + 1.0f,
                    "Tooltip: a four-line tooltip is not measured for all of its lines");
            require(wrapped >= 3 && blank == 3,
                    "Tooltip: explicit paragraphs, wraps and blank lines are miscounted");
            for (const ImVec2 mouse : {ImVec2(1, 1), ImVec2(size.x - 2, size.y - 2),
                                       ImVec2(size.x - 2, 2), ImVec2(2, size.y - 2),
                                       ImVec2(size.x * .5f, size.y * .5f)}) {
                for (const bool offset : {false, true}) {
                    io.AddMousePosEvent(mouse.x, mouse.y);
                    ImGui::NewFrame();
                    ImRect drawn{};
                    bool shown = false;
                    ImVec2 at{};
                    tip_scope([&] {
                        rk::Tooltips().atOffset = offset;
                        rk::Tooltips().offset = ImVec2(14, 18);
                        at = rk::PlaceTooltip(mouse, box, size);
                        rk::ShowTooltip(budget);
                        shown = rk::LastTooltip(&drawn);
                    });
                    ImGui::Render();
                    require(at.x >= 0.0f && at.y >= 0.0f && at.x + box.x <= size.x + .5f &&
                                at.y + box.y <= size.y + .5f,
                            "Tooltip: the placed bubble leaves the display");
                    require(shown && std::abs(drawn.GetHeight() - box.y) <= 1.0f &&
                                drawn.Min.x >= -.5f && drawn.Min.y >= -.5f &&
                                drawn.Max.x <= size.x + .5f && drawn.Max.y <= size.y + .5f,
                            "Tooltip: the drawn four-line bubble is clipped or off screen");
                }
            }
            // Kara hover delay suppresses single-frame flashes when sweeping across the bottom
            // Anim timeline, while ShowTooltipImmediate still renders live drag readouts.
            io.AddMousePosEvent(size.x * .5f, size.y - 24.f);
            ImGui::NewFrame();
            bool delayed_shown = true, imm_shown = false;
            ImRect imm_rect{};
            tip_scope([&] {
                rk::Tooltips().atOffset = false;
                rk::Tooltips().hoverDelay = 0.35f;
                rk::ShowTooltip("Delayed Anim hover");
                delayed_shown = rk::LastTooltip(nullptr);
                rk::ShowTooltipImmediate("1.25 s \xC2\xB7 Tick 4200");
                imm_shown = rk::LastTooltip(&imm_rect);
                rk::Tooltips().hoverDelay = 0.0f;
            });
            ImGui::Render();
            require(!delayed_shown, "Tooltip: hoverDelay failed to suppress frame-1 flash");
            require(imm_shown && imm_rect.Max.y <= size.y - 24.f,
                    "Tooltip: bottom-edge tooltip did not open cleanly above the cursor");
            io.AddMousePosEvent(-100, -100);
            frames(3);
        }
        io.AddMousePosEvent(80 * scale, 20 * scale);
        frame(); // hover is resolved after drawing
        float prev_hover_h = window(0)->Size.y;
        // Kara motion.js hover peek uses a tactile spring (65 -> 90 px, zeta=0.9, kick=0.5),
        // while drawer open/close remains strictly critically damped (zero overshoot).
        for (int step = 0; step < 18; ++step) {
            frame();
            const float h = window(0)->Size.y;
            require(h >= 64.f * scale && h <= 95.f * scale + 1.5f,
                    "Rail hover spring left valid peek range");
            prev_hover_h = h;
        }
        require(window(0)->Size.y > 75.f * scale,
                "Rail hover did not peek smoothly on its spring");
        io.AddMousePosEvent(-100, -100);
        frames(60);
        choose(0);
        // Kara rail.js topOpen(): room first (the slot takes the drawer's width at once,
        // the pills beside it glide), then the drawer slides down from the top edge with
        // its card held still. The window grows in height; its width is the pill's, then
        // the drawer's.
        float prev_open_w = 65.f * scale, prev_open_h = 0.f;
        for (int step = 0; step < 55; ++step) {
            frame();
            const float w = window(0)->Size.x, h = window(0)->Size.y;
            require(w >= prev_open_w - 1.f && w <= 400.f * scale + 1.5f,
                    "Rail opening spring overshot or oscillated");
            if (w > 300.f * scale) {
                require(h >= prev_open_h - 1.f, "Rail opening slide overshot or oscillated");
                prev_open_h = h;
            }
            if (step == 3)
                require(text_alpha(window(0)) == 0,
                        "Drawer text appears before the drawer clears half its opening progress");
            prev_open_w = w;
        }
        require(std::abs(window(0)->Size.x - 400.f * scale) < 2.f && text_alpha(window(0)) == 255,
                "Rail opening spring did not settle cleanly at 400 px with opaque text");
        const float open_h0 = window(0)->Size.y;
        panel.close_rail_drawers();
        // Closing plays it back: the drawer slides up first (its width stays the slot's).
        float prev_close_h = window(0)->Size.y;
        for (int step = 0; step < 10; ++step) {
            frame();
            const float h = window(0)->Size.y;
            require(h <= prev_close_h + 1.f && h >= 65.f * scale - 1.f,
                    "Closing drawer overshot or moved backward");
            prev_close_h = h;
        }
        require(window(0)->Size.y < open_h0 * 0.6f && window(0)->Size.y >= 64.f * scale,
                "Closing drawer did not progress smoothly on its spring");
        // Reversing a closing drawer resumes smoothly from where it is, with no jump/overshoot.
        const float before_rev = window(0)->Size.y;
        choose(0);
        frame();
        require(window(0)->Size.y >= before_rev - 2.f && window(0)->Size.y < open_h0,
                "Reversing a closing drawer jumped instead of continuing smoothly");
        frames(50);
        choose(1);
        frames(14);
        // The drawer it replaces goes up first; the new one waits for its room.
        require(window(0)->Size.y < open_h0 * 0.5f && window(1)->Size.x < 70.f * scale,
                "Switching tabs does not animate both drawers smoothly");
        frames(16);
        require(window(1)->Size.x > 395.f * scale && window(1)->Size.y > 70.f * scale,
                "Switching tabs does not animate both drawers smoothly");
        frames(50);
        {
            // A room handed over that nobody takes is given back in bounded time (rail.js
            // topOpen hands it to the drawer that replaces it): Bone replaces Follow, then
            // moves to the right rail before it takes the room. Follow's slot must not keep
            // its drawer's width for good.
            choose(2);
            frames(2); // the switch has been seen; Bone still waits inWait for the room
            ImGui::LoadIniSettingsFromMemory(
                "[DollyUI][RailLayout]\nReplayLeft=0,1,3,5\nReplayRight=2,12,14,4\n");
            // Follow's slot: from its left edge to the next pill's (Look's) left edge.
            const auto follow_slot = [&] { return window(3)->Pos.x - window(1)->Pos.x; };
            frames(20);
            require(follow_slot() > 300.f * scale,
                    "The handover test did not hold Follow's room while Bone waited");
            frames(80); // 1 s in all: inWait 120 ms, the 250 ms bound and the slots' glide
            require(follow_slot() < 80.f * scale,
                    "A room handed over to a drawer that left that side was never given back");
            require(window(2)->Size.x > 395.f * scale,
                    "The drawer that moved to the right rail did not open there");
            panel.close_rail_drawers();
            frames(60);
            ImGui::LoadIniSettingsFromMemory(
                "[DollyUI][RailLayout]\nReplayLeft=0,1,2,3,5\nReplayRight=12,14,4\n");
            frames(60);
        }
        require(observed_actions.empty(),
                "Motion or hidden measurement dispatched an editor action");
        // Export (tab 4) is right-anchored on Replay's top-right rail: its right edge never wobbles.
        for (unsigned direction = 0; direction < 2; ++direction) {
            choose(4);
            for (unsigned tick = 0; tick < 20; ++tick) {
                frame();
                const float edge = std::round((size.x - 1920 * scale) * .5f + 1861 * scale);
                require(std::abs(window(4)->Pos.x + window(4)->Size.x - edge) < 1.1f,
                        "Right-anchored Export edge wobbles during the animation");
            }
            frames(30);
        }
        // Use the real saved preference, not a test-only animation switch.
        ImGui::LoadIniSettingsFromMemory("[DollyUI][Preferences]\nReducedMotion=1\n");
        choose(0);
        frame();
        require(std::abs(window(0)->Size.x - 400 * scale) < 1.1f &&
                    std::abs(window(1)->Size.x - 65 * scale) < 1.1f && text_alpha(window(0)) == 255,
                "Reduce motion does not snap drawer geometry and text together");
        // A short viewport exercises real scrolling on a tall drawer (Look) without the parked tripod feature.
        choose(3);
        io.DisplaySize = ImVec2(480, 150);
        frames(4);
        ImGuiWindow* child = nullptr;
        for (auto* w : ctx->Windows)
            if (w->Active && std::strstr(w->Name, "##drawer-scroll"))
                child = w;
        require(child && child->ScrollbarY, "Short viewport did not exercise drawer scrolling");
        for (unsigned position = 0; position < 2; ++position) {
            if (position) {
                ImGui::SetScrollY(child, child->ScrollMax.y);
                frames(2);
            }
            require(child->DC.CursorMaxPos.x <= child->InnerClipRect.Max.x,
                    "Scrollbar clips fixed-width controls");
            unsigned glyphs = 0;
            for (const auto& cmd : child->DrawList->CmdBuffer) {
                if (std::abs(cmd.ClipRect.z - child->InnerClipRect.Max.x) > .1f)
                    continue;
                for (unsigned i = cmd.IdxOffset; i < cmd.IdxOffset + cmd.ElemCount; ++i) {
                    const auto& v =
                        child->DrawList->VtxBuffer[cmd.VtxOffset + child->DrawList->IdxBuffer[i]];
                    if (v.uv.x == io.Fonts->TexUvWhitePixel.x &&
                        v.uv.y == io.Fonts->TexUvWhitePixel.y)
                        continue;
                    ++glyphs;
                    require(v.pos.x <= cmd.ClipRect.z, "Scrollbar cuts a rendered letter");
                }
            }
            require(glyphs > 20, "Scroll regression did not inspect rendered glyphs");
        }
        io.DisplaySize = size;
        ImGui::LoadIniSettingsFromMemory("[DollyUI][Preferences]\nReducedMotion=0\n");
        float sample_at_200ms = -1.f;
        for (const int rate : {30, 60, 144}) {
            io.DeltaTime = 1.f / rate;
            panel.close_rail_drawers();
            frames(rate);
            choose(0);
            // 200 ms is an exact integer number of frames at 30 Hz (6) and 60 Hz (12)
            // and within 1.4 ms at 144 Hz (29), isolating analytical spring drift from
            // 30 Hz frame-count rounding.
            const int count = int(std::round(.20 * rate));
            frames(count);
            const float w = window(0)->Size.x / scale;
            if (sample_at_200ms < 0.f)
                sample_at_200ms = w;
            else
                require(std::abs(w - sample_at_200ms) < 8.f,
                        "Rail spring trajectory drifts materially with frame rate");
        }
        ImGui::DestroyContext(ctx);
        std::printf(
            "Rail motion %.0fx%.0f: reference hover/open/close/fade/reverse/switch, reduced motion and scrolled glyphs passed.\n",
            size.x, size.y);
    }
    ImGui::SetCurrentContext(previous);
    snapshot = saved;
}
// Opens the f::Combo `combo` in `host` and clicks the row `index` through the
// same SafeButtonBehavior the user's click takes.
template <class Frame>
static void pick_combo_row(ImGuiContext* ctx, ImGuiWindow* host, const char* combo, int index,
                           Frame&& frame) {
    require(host != nullptr, "Combo pick: the drawer window is missing");
    ctx->NavNextActivateId = host->GetID(combo);
    frame();
    frame();
    require(!ctx->OpenPopupStack.empty() && ctx->OpenPopupStack.back().Window,
            (std::string("Combo pick: the dropdown did not open: ") + combo).c_str());
    ImGuiWindow* list = ctx->OpenPopupStack.back().Window;
    // A tall list scrolls inside ##combo-scroll; the rows live there then.
    for (auto* window : ctx->Windows)
        if (window->Active && window->ParentWindow == list &&
            std::strstr(window->Name, "##combo-scroll"))
            list = window;
    const ImGuiID row = ImHashData(&index, sizeof(index), list->IDStack.back());
    ctx->NavNextActivateId = ImHashStr("##item", 0, row);
    frame();
    frame();
}

// The Asset Browser category dropdown.
template<class Frame>
static void pick_sandbox_filter(ImGuiContext* ctx, ImGuiWindow* host, int index, Frame&& frame) {
    pick_combo_row(ctx, host, "##sandbox-filter", index, frame);
}

static void sandbox_regressions() {
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_actions = observed_actions;
    auto saved_stub = std::make_unique<dolly::SceneSandboxConfig>(dolly::scene_sandbox_stub);
    observed_actions.clear();
    SetEnvironmentVariableA("DOLLY_UI_LAYOUT_FILE", "none");
    std::error_code error;
    const auto directory = std::filesystem::temp_directory_path(error) /
                           ("DollySandboxRail-" + std::to_string(GetTickCount64()));
    require(!error, "Sandbox rail fixture directory unavailable");
    std::filesystem::remove_all(directory, error);
    require(std::filesystem::create_directories(directory, error) && !error,
            "Sandbox rail fixture directory could not be created");
    {
        std::string text = "DLYVMIDX\t1\t10\t20\t4\tC:/game/citadel/pak01_dir.vpk\n";
        const char* categories[]{"Street", "Props", "Architecture", "Vehicles"};
        const char* names[]{"Citi Crate 01", "Gold Crate", "Arch Bench", "Car 01"};
        const char* models[]{"models/props_street/citi_crate_01.vmdl_c",
                             "models/props_gameplay/gold_crate.vmdl_c",
                             "models/architecture/arch_gov/chair_bank_01.vmdl_c",
                             "models/props_vehicles/car_01.vmdl_c"};
        constexpr char hex[] = "0123456789abcdef";
        for (unsigned index = 0; index < 4; ++index) {
            std::string thumb = "thumbs/";
            for (int digit = 0; digit < 16; ++digit)
                thumb.push_back(hex[(index + digit) % 16]);
            thumb += ".png";
            text += std::to_string(index) + "\t" + categories[index] + "\t" +
                    (index == 0 ? "1" : "0") + "\t" + names[index] + "\t" + models[index] + "\t" +
                    thumb + "\n";
        }
        std::ofstream file(directory / "vpk_models.idx", std::ios::binary | std::ios::trunc);
        require(bool(file), "Sandbox rail index could not be opened");
        file.write(text.data(), std::streamsize(text.size()));
        require(bool(file), "Sandbox rail index could not be written");
    }
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    io.DeltaTime = 1.f / 60;
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    dolly::OverlayPanel panel;
    panel.style_panel();
    panel.load_panel_fonts(1.5f);
    panel.set_rail_mode(1, false);
    io.Fonts->Build();
    snapshot = {};
    snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused = true;
    snapshot.manual_active = true;
    snapshot.owner = dolly::EditorOwner::Panel;
    snapshot.camera_count = 2;
    snapshot.horizontal_fov = 90;
    snapshot.duration = 3;
    snapshot.speed = 400;
    snapshot.pose[2] = 200;
    snapshot.pose[3] = 30; // look down at the ground plane
    snapshot.pose[6] = 1;  // published framing factor; guides reject 0
    auto& stub = dolly::scene_sandbox_stub;
    std::memset(&stub, 0, sizeof(stub));
    stub.sequence = 2;
    stub.flags = 0;
    stub.count = 6;
    stub.selected = 0;
    std::snprintf(stub.cache_dir.data(), stub.cache_dir.size(), "%s",
                  directory.u8string().c_str());
    for (unsigned index = 0; index < 6; ++index) {
        auto& placed = stub.items[index];
        placed.uid = index + 1;
        placed.flags = dolly::scene_sandbox::kRowVisible | dolly::scene_sandbox::kRowShadows;
        if (index == 0) {
            placed.library_index = dolly::scene_sandbox::kStockPropIndex;
            placed.position[0] = 300;
            placed.position[1] = -150;
            placed.position[2] = -20;
            placed.angles[1] = 90;
            placed.scale = 1;
            std::snprintf(placed.name, sizeof(placed.name), "Citi Crate 01");
            std::snprintf(placed.model, sizeof(placed.model),
                          "models/props_street/citi_crate_01.vmdl");
            std::snprintf(placed.wire_model, sizeof(placed.wire_model),
                          "models/props_street/citi_crate_01.vmdl_c");
        } else {
            placed.flags |= dolly::scene_sandbox::kRowLight;
            placed.library_index = dolly::scene_sandbox::kFirstLightIndex + index - 1;
            placed.light_type = index - 1;
            placed.is_light = true;
            placed.position[0] = 120.0f * float(index);
            placed.position[1] = -60.0f * float(index);
            placed.position[2] = 40.0f * float(index);
            placed.color[0] = 1;
            placed.color[1] = .85f;
            placed.color[2] = .65f;
            placed.intensity = 3;
            placed.radius = 640;
            placed.inner_cone = 22;
            placed.outer_cone = 42;
            std::snprintf(placed.name, sizeof(placed.name), "Lamp %u", index);
        }
    }
    // Each frame starts with the game's Present: the weather runtime services a
    // pending drag-start depth snapshot before the overlay UI draws. This
    // session has no device and no scene depth, so a snapshot gives up after
    // four Presents and placement falls back to the map ground.
    auto frame = [&] {
        if (dolly::weather_runtime::wants_scene_depth())
            dolly::weather_runtime::surface_snapshot_present(nullptr, nullptr, nullptr);
        ImGui::NewFrame();
        panel.draw_sandbox_scene(snapshot);
        panel.draw_rail(snapshot);
        ImGui::Render();
    };
    auto settle = [&] {
        for (int count = 0; count < 60; ++count)
            frame();
    };
    // The drag-start depth snapshot's window: the preview waits for it.
    auto snapshot_window = [&] {
        for (int count = 0; count < 5; ++count)
            frame();
    };
    auto find = [&](const char* part) -> ImGuiWindow* {
        for (auto* window : ctx->Windows)
            if (window->Active && std::strstr(window->Name, part))
                return window;
        return nullptr;
    };
    auto action_seen = [&](dolly::EditorAction action) {
        for (const auto& event : observed_actions)
            if (event.action == action)
                return true;
        return false;
    };
    // The stacked Model 4 Scene icon: 20x44, horizontal rule, no protrusion.
    {
        ImGui::NewFrame();
        auto* draw = ImGui::GetBackgroundDrawList();
        const int before = draw->VtxBuffer.Size;
        for (const float scale : {.75f, 1.0f, 1.5f})
            dolly::rail_icons::DrawRail(draw, dolly::rail_icons::Rail::Scene,
                                        ImVec2(200 * scale, 200 * scale), scale,
                                        IM_COL32(255, 255, 255, 255));
        require(draw->VtxBuffer.Size - before > 120, "Scene icon drew no geometry");
        ImGui::Render();
    }
    {
        ImGui::NewFrame();
        auto* draw = ImGui::GetBackgroundDrawList();
        dolly::rail_icons::DrawRail(draw, dolly::rail_icons::Rail::Scene, ImVec2(200, 200),
                                    1.0f, IM_COL32(255, 255, 255, 255));
        bool divider = false, dim_rule = false, inside = true;
        for (int vertex = 0; vertex < draw->VtxBuffer.Size; ++vertex) {
            const ImDrawVert& entry = draw->VtxBuffer[vertex];
            const float dx = std::abs(entry.pos.x - 200.0f);
            const float dy = std::abs(entry.pos.y - 200.0f);
            if (dx > 10.5f || dy > 22.5f)
                inside = false;
            if (dy <= 1.0f && dx <= 8.5f)
                divider = true;
            if (dy <= 1.0f && dx <= 8.5f && ((entry.col >> IM_COL32_A_SHIFT) & 0xFF) < 160)
                dim_rule = true;
        }
        require(divider && dim_rule, "Scene icon lost its faded horizontal divider");
        require(inside, "Scene icon protrudes from its 20x44 frame");
        ImGui::Render();
    }
    settle();
    require(panel.rail_enabled() && !panel.rail_drawers_open(), "Sandbox rail did not start closed");
    // Kara Stage layout: dedicated 65x65 left-edge pills (Scene=6, Library=10, Weather=11),
    // flush at x = 0 and peeking out to 90 px on hover.
    {
        const ImVec4 pill = panel.rail_drawer_rect(11);
        const ImVec4 handle = panel.rail_tab_rect(11);
        require(pill.x == 0 && handle.x == 0, "Left Weather pill is not flush at x = 0");
        require(std::abs((pill.w - pill.y) - 65) <= 1.5f, "Left Weather pill is not 65 px tall");
        require(std::abs((pill.z - pill.x) - 65) <= 1.5f, "Left Weather pill is not 65 px wide");
        require(std::abs((handle.z - handle.x) - (pill.z - pill.x)) <= .01f,
                "Closed Weather handle is not the whole pill");
        // Hover peeks the closed pill out to 90 px.
        io.AddMousePosEvent(32, (pill.y + pill.w) * 0.5f);
        for (int count = 0; count < 24; ++count)
            frame();
        const ImVec4 peek = panel.rail_drawer_rect(11);
        require(peek.z - peek.x > 87, "Left Weather pill did not peek to 90 px on hover");
        io.AddMousePosEvent(-100, -100);
        settle();
    }
    auto open_stage_tab = [&](unsigned tab) -> ImGuiWindow* {
        if (panel.rail_drawers_open()) {
            panel.close_rail_drawers();
            settle();
        }
        char name[32];
        std::snprintf(name, sizeof(name), "##rail-tab%u", tab);
        auto* win = find(name);
        require(win != nullptr, "Stage rail pill missing");
        ctx->NavNextActivateId = win->GetID("##rail-button");
        frame();
        settle();
        return find(name);
    };
    // Kit controls live in the drawer's scroll child when the page is tall.
    auto drawer = [&]() -> ImGuiWindow* {
        if (auto* child = find("##drawer-scroll"))
            return child;
        for (const char* name : {"##rail-tab6", "##rail-tab10", "##rail-tab11", "##rail-tab7"})
            if (auto* w = find(name); w && w->Size.x > 120.f)
                return w;
        return find("##rail-tab6");
    };
    // Open the left-edge Weather drawer (tab 11): 400 body + 64 handle = 464 wide.
    open_stage_tab(11);
    require(panel.rail_drawers_open() && panel.sandbox_page() == 0,
            "Weather drawer did not open on the Weather page");
    {
        const ImVec4 open = panel.rail_drawer_rect(11);
        require(open.x == 0, "Weather drawer is not anchored at x = 0");
        require(open.z - open.x >= 462.5f && open.z - open.x <= 494.f,
                "Weather drawer is not Kara's 400 px body + 64 px handle width");
        require(open.y >= 11.5f, "Weather drawer escaped the top margin");
        require(open.w <= 950.f, "Weather drawer overlaps the bottom transport bar");
        const ImVec4 handle = panel.rail_tab_rect(11);
        require(std::abs((handle.z - handle.x) - 64) <= 1.5f,
                "Open Weather handle is not the 64 px strip");
        require(handle.x >= 398.5f,
                "The handle strip does not start right after the 400 px body");
    }
    // Library (tab 10): one switch, one action pair, stays after a drop.
    observed_actions.clear();
    open_stage_tab(10);
    stub.flags |= dolly::scene_sandbox::kHeaderActive;
    settle();
    bool active_on = false, prewarm = false;
    for (const auto& event : observed_actions) {
        active_on |= event.action == dolly::EditorAction::SceneSandboxActive && event.value == 1;
        prewarm |= event.action == dolly::EditorAction::SceneSandboxPrewarm && event.value == 0;
    }
    require(active_on, "Library did not emit SceneSandboxActive 1");
    require(prewarm, "Library did not prewarm once");
    require(panel.sandbox_page() == 1, "Library did not select its page");
    require(find("##sandbox-grid") != nullptr, "The asset browser grid did not draw");
    // The category dropdown applies the picked row and narrows the grid
    // (it used to read the returned index as a flag and drop the pick).
    {
        namespace sc = dolly::sandbox_catalog;
        require(panel.sandbox_filter() == unsigned(sc::Filter::All) &&
                    panel.sandbox_visible_count() == 4,
                "Asset browser: the fixture grid does not list all four models");
        pick_sandbox_filter(ctx, drawer(), int(sc::Filter::Vehicles), frame);
        require(panel.sandbox_filter() == unsigned(sc::Filter::Vehicles),
                "Asset browser: picking Vehicles did not change the category");
        require(panel.sandbox_visible_count() == 1,
                "Asset browser: the Vehicles category did not filter the grid");
        require(ctx->OpenPopupStack.empty(), "Asset browser: the dropdown stayed open");
        pick_sandbox_filter(ctx, drawer(), int(sc::Filter::Props), frame);
        require(panel.sandbox_filter() == unsigned(sc::Filter::Props) &&
                    panel.sandbox_visible_count() == 1,
                "Asset browser: picking Props did not filter the grid");
        auto pick_lib_tab = [&](int idx) {
            const ImGuiID tabs_id = drawer()->GetID("##sandbox-source-tabs");
            ctx->NavNextActivateId = ImHashData(&idx, sizeof(idx), tabs_id);
            frame();
            frame();
        };
        // Lights ignore categories: the dropdown is hidden/disabled there and keeps
        // the remembered Props category for when the user switches back.
        pick_lib_tab(2);
        ctx->NavNextActivateId = drawer()->GetID("##sandbox-filter");
        frame();
        frame();
        require(ctx->OpenPopupStack.empty(),
                "Asset browser: the category dropdown opened on the Lights tab");
        require(panel.sandbox_filter() == unsigned(sc::Filter::Props),
                "Asset browser: the Lights tab lost the Props category");
        pick_lib_tab(0);
        pick_sandbox_filter(ctx, drawer(), int(sc::Filter::All), frame);
        require(panel.sandbox_filter() == unsigned(sc::Filter::All) &&
                    panel.sandbox_visible_count() == 4,
                "Asset browser: picking All did not restore the full grid");
        settle();
    }
    // Collapsed by default; the placement controls only exist once opened.
    require(!panel.sandbox_disclosure(0), "Placement options is not collapsed by default");
    ctx->NavNextActivateId = drawer()->GetID("Placement options");
    frame();
    require(panel.sandbox_disclosure(0), "Placement options did not open");
    ctx->NavNextActivateId = drawer()->GetID("Snap grid (16 units)##sandbox-snap");
    frame();
    require(!panel.sandbox_disclosure(1) && !panel.sandbox_disclosure(2),
            "Inspector disclosures must stay collapsed");
    ctx->NavNextActivateId = drawer()->GetID("Placement options");
    frame();
    require(!panel.sandbox_disclosure(0), "Placement options did not close");
    // Drag the first prop tile into the world: one place action, Library stays.
    const float scale = 1.0f;
    auto* grid = find("##sandbox-grid");
    require(grid != nullptr, "The asset browser grid disappeared");
    io.AddMousePosEvent(grid->Pos.x + 12 * scale, grid->Pos.y + 12 * scale);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    // The chrome fades smoothly to 14 % while the tile owns the pointer.
    for (int count = 0; count < 12; ++count)
        frame();
    require(panel.sandbox_drag_active(), "The tile drag did not start");
    require(panel.rail_chrome_alpha() < .2f,
            "UI chrome did not fade during a tile drag");
    // A frame that skips the scene overlay must be able to release the gesture:
    // no drag left behind and the chrome fades back. Pressing again then drops
    // the tile normally.
    panel.cancel_sandbox_interaction();
    frame();
    require(!panel.sandbox_drag_active(),
            "cancel_sandbox_interaction left the tile drag active");
    io.AddMouseButtonEvent(0, false);
    io.AddMousePosEvent(1600, 820);
    // Leave the tile long enough to miss ImGui's double-click window.
    for (int count = 0; count < 20; ++count)
        frame();
    io.AddMousePosEvent(grid->Pos.x + 12 * scale, grid->Pos.y + 12 * scale);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMousePosEvent(1600, 820);
    frame();
    // GMod-style live preview: the real model follows the drop point in the
    // world while the tile is held, and R turns it before the drop. It waits
    // for the drag-start depth snapshot first, so it is never in it.
    namespace ssr = dolly::scene_sandbox_runtime;
    require(!ssr::drag_preview_active && dolly::weather_runtime::surface_snapshot_pending(),
            "The live preview showed before the drag-start depth snapshot");
    snapshot_window();
    require(!dolly::weather_runtime::surface_snapshot_pending(),
            "A session with no scene depth kept the depth snapshot pending");
    require(ssr::drag_preview_active && !ssr::drag_preview_holding,
            "The held tile shows no live 3D preview over the world");
    require(ssr::drag_preview_model == "models/props_street/citi_crate_01.vmdl_c" &&
                !ssr::drag_preview_character,
            "The live preview is not the dragged prop");
    require(std::abs(ssr::drag_preview_position[2]) < .001f &&
                ssr::drag_preview_angles[1] == 0.0f,
            "The live preview is not on the ground drop point");
    {
        const float before[2]{ssr::drag_preview_position[0], ssr::drag_preview_position[1]};
        const auto sets = ssr::drag_preview_sets;
        io.AddMousePosEvent(1500, 800);
        frame();
        require(ssr::drag_preview_sets > sets &&
                    (ssr::drag_preview_position[0] != before[0] ||
                     ssr::drag_preview_position[1] != before[1]),
                "The live preview does not follow the pointer");
        io.AddKeyEvent(ImGuiKey_R, true);
        frame();
        io.AddKeyEvent(ImGuiKey_R, false);
        frame();
        require(std::abs(panel.sandbox_drag_yaw() - 15.0f) < 1e-4f &&
                    std::abs(ssr::drag_preview_angles[1] - 15.0f) < 1e-4f,
                "R did not turn the held preview 15 degrees");
        io.AddMousePosEvent(1600, 820);
        frame();
    }
    const auto preview_holds = ssr::drag_preview_holds;
    const auto preview_clears = ssr::drag_preview_clears;
    observed_actions.clear();
    io.AddMouseButtonEvent(0, false);
    frame();
    require(ssr::drag_preview_holds == preview_holds + 1 && ssr::drag_preview_holding &&
                ssr::drag_preview_clears == preview_clears,
            "The drop did not hand the live preview off to the placed row");
    require(panel.rail_drawers_open(), "Dropping a tile closed the Scene drawer");
    require(!panel.sandbox_drag_active(), "The tile drag did not finish");
    require(panel.sandbox_page() == 1, "Dropping a tile switched away from Library");
    bool placed = false;
    for (const auto& event : observed_actions)
        if (event.action == dolly::EditorAction::SceneSandboxPlaceProp && event.value == 0) {
            placed = true;
            require(std::isfinite(event.pose[0]) && std::isfinite(event.pose[1]) &&
                        std::isfinite(event.pose[2]) && std::abs(event.pose[2]) < .001,
                    "Ground drop did not resolve on the ground plane");
            require(std::abs(event.pose[4] - 15.0) < 1e-4,
                    "The drop did not carry the held yaw in pose[4]");
        }
    require(placed, "Dropping a tile did not place it");
    // A cancel mid-drag, and a release back over the drawer, remove the
    // preview at once and place nothing.
    {
        const auto placed_actions = observed_actions;
        auto drag_into_world = [&] {
            io.AddMousePosEvent(1600, 820);
            for (int count = 0; count < 20; ++count)
                frame();
            io.AddMousePosEvent(grid->Pos.x + 12 * scale, grid->Pos.y + 12 * scale);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMousePosEvent(1600, 820);
            frame();
            snapshot_window();
            require(ssr::drag_preview_active && panel.sandbox_drag_active() &&
                        panel.sandbox_drag_yaw() == 0.0f,
                    "A new tile drag did not start its own unturned preview");
        };
        drag_into_world();
        auto clears = ssr::drag_preview_clears;
        panel.cancel_sandbox_interaction();
        require(!ssr::drag_preview_active && ssr::drag_preview_clears > clears,
                "A cancel left the live preview in the world");
        io.AddMouseButtonEvent(0, false);
        frame();
        drag_into_world();
        clears = ssr::drag_preview_clears;
        io.AddMousePosEvent(grid->Pos.x + 40 * scale, grid->Pos.y + 40 * scale);
        frame();
        require(!ssr::drag_preview_active && ssr::drag_preview_clears > clears,
                "Leaving the world kept the live preview");
        observed_actions.clear();
        io.AddMouseButtonEvent(0, false);
        frame();
        bool dropped = false;
        for (const auto& event : observed_actions)
            dropped |= event.action == dolly::EditorAction::SceneSandboxPlaceProp;
        require(!dropped && !ssr::drag_preview_active && !panel.sandbox_drag_active(),
                "A release over the drawer placed the tile or kept its preview");
        // Every UI panel but the Library lets the held tile through: over the
        // top rail and the bottom dock band the preview, the surface hit and
        // the reticle / "Drop: ..." pill (foreground, above the panel) stay
        // live, and a release there places the tile in the world behind.
        {
            const ImVec4 library = panel.sandbox_library_rect();
            require(library.z > library.x && library.w > library.y &&
                        grid->Pos.x >= library.x && grid->Pos.x <= library.z,
                    "The Library panel rect was not published for the tile drag");
            drag_into_world();
            const float display_h = io.DisplaySize.y;
            const ImVec2 over_rail(1600.0f, 30.0f);
            const ImVec2 over_dock(1600.0f, display_h - 20.0f);
            require(over_rail.x < library.x || over_rail.x > library.z,
                    "The non-Library test point fell inside the Library");
            const auto sets = ssr::drag_preview_sets;
            io.AddMousePosEvent(over_rail.x, over_rail.y);
            frame();
            frame();
            require(panel.sandbox_drag_active() && ssr::drag_preview_active &&
                        ssr::drag_preview_sets > sets,
                    "The held tile lost its live preview over the top rail");
            require(panel.sandbox_drop_pill_frame() == ImGui::GetFrameCount() &&
                        panel.sandbox_drop_pill_foreground(),
                    "The drop reticle / pill was not drawn above the top rail");
            io.AddMousePosEvent(over_dock.x, over_dock.y);
            frame();
            frame();
            require(panel.sandbox_drag_active() && ssr::drag_preview_active &&
                        panel.sandbox_drop_pill_frame() == ImGui::GetFrameCount() &&
                        panel.sandbox_drop_pill_foreground(),
                    "The held tile lost its preview or reticle over the bottom dock band");
            observed_actions.clear();
            io.AddMouseButtonEvent(0, false);
            frame();
            bool through = false;
            for (const auto& event : observed_actions)
                if (event.action == dolly::EditorAction::SceneSandboxPlaceProp)
                    through = std::isfinite(event.pose[0]) && std::isfinite(event.pose[1]) &&
                              std::abs(event.pose[2]) < .001;
            require(through && !panel.sandbox_drag_active(),
                    "A release over a non-Library panel did not place the tile behind it");
            // And back over the Library it still cancels with no reticle.
            drag_into_world();
            io.AddMousePosEvent(grid->Pos.x + 40 * scale, grid->Pos.y + 40 * scale);
            frame();
            const int pill_frame = panel.sandbox_drop_pill_frame();
            frame();
            require(!ssr::drag_preview_active && panel.sandbox_drop_pill_frame() == pill_frame,
                    "The Library still showed the live preview or the drop reticle");
            observed_actions.clear();
            io.AddMouseButtonEvent(0, false);
            frame();
            bool cancelled = true;
            for (const auto& event : observed_actions)
                cancelled &= event.action != dolly::EditorAction::SceneSandboxPlaceProp;
            require(cancelled && !panel.sandbox_drag_active(),
                    "A release over the Library placed the tile");
        }
        // Escape drops the drag and its preview like a cancel.
        drag_into_world();
        clears = ssr::drag_preview_clears;
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Escape, false);
        frame();
        require(!ssr::drag_preview_active && ssr::drag_preview_clears > clears &&
                    !panel.sandbox_drag_active(),
                "Escape left the tile drag or its live preview");
        io.AddMouseButtonEvent(0, false);
        frame();
        if (!panel.rail_drawers_open() || panel.sandbox_page() != 1) {
            // Escape may close the drawer: reopen Library for what follows.
            open_stage_tab(10);
        }
        require(panel.rail_drawers_open() && panel.sandbox_page() == 1,
                "The Library did not return after Escape");
        grid = find("##sandbox-grid");
        require(grid != nullptr, "The asset browser grid did not return");
        observed_actions = placed_actions;  // the ground drop, for the wheel checks
    }
    require(panel.sandbox_drop_source() == 1,
            "Surface placement did not fall back to map ground without live depth");
    // Wheel during a tile drag: the first notch lifts the drop off the ground
    // into Distance at the ground hit's own depth, then pushes it one step.
    // The overlay consumes the wheel so nothing drawn after it can scroll.
    {
        const auto depth_of = [&](const dolly::CameraPose& pose) {
            const double dx = pose[0] - snapshot.pose[0];
            const double dy = pose[1] - snapshot.pose[1];
            const double dz = pose[2] - snapshot.pose[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        };
        double ground_depth = -1;
        for (const auto& event : observed_actions)
            if (event.action == dolly::EditorAction::SceneSandboxPlaceProp && event.value == 0)
                ground_depth = depth_of(event.pose);
        require(ground_depth > 48, "The ground drop depth was not measurable");
        const auto tile_drag_to = [&](float x, float y) {
            io.AddMousePosEvent(1600, 820);
            for (int count = 0; count < 20; ++count)
                frame();
            io.AddMousePosEvent(grid->Pos.x + 12 * scale, grid->Pos.y + 12 * scale);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMousePosEvent(x, y);
            frame();
            require(panel.sandbox_drag_active(), "The wheel tile drag did not start");
        };
        tile_drag_to(1600, 820);
        require(panel.sandbox_drop_source() == 1, "The wheel tile drag did not start on ground");
        io.AddMouseWheelEvent(0, 1);
        ImGui::NewFrame();
        panel.draw_sandbox_scene(snapshot);
        require(io.MouseWheel == 0.0f, "The tile drag leaked its wheel to the drawers");
        panel.draw_rail(snapshot);
        ImGui::Render();
        require(panel.sandbox_drop_source() == 2, "The wheel did not switch the drop to Distance");
        observed_actions.clear();
        io.AddMouseButtonEvent(0, false);
        frame();
        double pushed_depth = -1;
        for (const auto& event : observed_actions)
            if (event.action == dolly::EditorAction::SceneSandboxPlaceProp && event.value == 0)
                pushed_depth = depth_of(event.pose);
        const double step = std::clamp(ground_depth * .10, 16.0, 200.0);
        require(std::abs(pushed_depth - (ground_depth + step)) < .05,
                "The wheel did not push the drop one notch past the ground depth");
        // The Distance override belongs to that drag only.
        tile_drag_to(1600, 820);
        require(panel.sandbox_drop_source() == 1,
                "The Distance override leaked into the next tile drag");
        io.AddMouseButtonEvent(0, false);
        frame();
        // Over a non-Library panel (the bottom dock band) the held tile still
        // sees through, so the wheel sets its depth there too, and the panel
        // under it never scrolls.
        {
            const float dock_y = io.DisplaySize.y - 20.0f;
            tile_drag_to(1600, dock_y);
            frame();
            require(panel.sandbox_drag_active() && panel.sandbox_drop_source() == 1,
                    "The held tile did not resolve on ground over the dock band");
            io.AddMouseWheelEvent(0, 1);
            ImGui::NewFrame();
            panel.draw_sandbox_scene(snapshot);
            require(io.MouseWheel == 0.0f,
                    "The tile drag let the wheel scroll the panel under it");
            panel.draw_rail(snapshot);
            ImGui::Render();
            require(panel.sandbox_drop_source() == 2,
                    "The wheel over a non-Library panel did not set the placement depth");
            io.AddMouseWheelEvent(0, 0);
            observed_actions.clear();
            io.AddMouseButtonEvent(0, false);
            frame();
            bool placed_deep = false;
            for (const auto& event : observed_actions)
                placed_deep |= event.action == dolly::EditorAction::SceneSandboxPlaceProp;
            require(placed_deep && !panel.sandbox_drag_active(),
                    "The wheel-pushed tile over the dock band did not place");
        }
        // A right click cancels the held tile cleanly: no preview, no drop,
        // and no flight starts from it.
        {
            tile_drag_to(1600, 820);
            snapshot_window();
            frame();
            require(ssr::drag_preview_active && !ssr::drag_preview_holding,
                    "The right-click tile drag did not show its own live preview");
            const auto rmb_clears = ssr::drag_preview_clears;
            observed_actions.clear();
            io.AddMouseButtonEvent(1, true);
            frame();
            require(panel.sandbox_drag_active() == false,
                    "A right click did not cancel the held tile");
            require(!ssr::drag_preview_active && ssr::drag_preview_clears > rmb_clears,
                    "A right click left the held tile's live preview in the world");
            io.AddMouseButtonEvent(0, false);
            frame();
            io.AddMouseButtonEvent(1, false);
            frame();
            bool rmb_dropped = false;
            for (const auto& event : observed_actions)
                rmb_dropped |= event.action == dolly::EditorAction::SceneSandboxPlaceProp;
            require(!rmb_dropped && !panel.sandbox_drag_active(),
                    "A tile cancelled by a right click was still placed");
        }
        // A held light tile stages its cone / radius helper live at the drop
        // point and never asks the runtime for a model preview.
        {
            const int lights_idx = 2;
            ctx->NavNextActivateId =
                ImHashData(&lights_idx, sizeof(lights_idx), drawer()->GetID("##sandbox-source-tabs"));
        }
        frame();
        settle();
        const auto light_sets = dolly::scene_sandbox_runtime::drag_preview_sets;
        tile_drag_to(1600, 820);
        frame();
        require(panel.sandbox_drag_light_frame() == ImGui::GetFrameCount() - 1 ||
                    panel.sandbox_drag_light_frame() == ImGui::GetFrameCount(),
                "A held light tile does not stage its helper at the drop point");
        require(dolly::scene_sandbox_runtime::drag_preview_sets == light_sets,
                "A held light tile asked for a model preview");
        observed_actions.clear();
        io.AddMouseButtonEvent(0, false);
        frame();
        bool lit = false;
        for (const auto& event : observed_actions)
            lit |= event.action == dolly::EditorAction::SceneSandboxPlaceLight;
        require(lit, "Dropping a light tile did not place it");
        {
            const int props_idx = 0;
            ctx->NavNextActivateId =
                ImHashData(&props_idx, sizeof(props_idx), drawer()->GetID("##sandbox-source-tabs"));
        }
        frame();
        settle();

        // Surface placement reads the one depth snapshot taken at drag start,
        // before the preview exists: the drop lands on the surface the snapshot
        // saw (a roof 40 u up here), with no per-frame live depth probe, so the
        // preview can never occlude itself and flash between roof and floor.
        namespace wr = dolly::weather_runtime;
        constexpr double kPi = 3.14159265358979323846;
        constexpr std::uint32_t kSnapW = 480, kSnapH = 270;
        constexpr float kRoof = 40.0f;
        const auto roof_snapshot = [&](bool sky_top) {
            dolly::depth::Projection projection{};
            projection.inverse_z = {0.0, -4.0, 1.0, 0.0};  // reversed: 4 / z units
            projection.viewport_min = 0;
            projection.viewport_max = 1;
            const double pitch = snapshot.pose[3] * kPi / 180, yaw = snapshot.pose[4] * kPi / 180;
            projection.forward = {std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw),
                                  -std::sin(pitch)};
            projection.up = {std::sin(pitch) * std::cos(yaw), std::sin(pitch) * std::sin(yaw),
                             std::cos(pitch)};
            projection.position = {snapshot.pose[0], snapshot.pose[1], snapshot.pose[2]};
            const double tan_x = std::tan(snapshot.horizontal_fov * kPi / 360);
            const double tan_y = tan_x * io.DisplaySize.y / io.DisplaySize.x;
            projection.projection_matrix[0] = 1 / tan_x;
            projection.projection_matrix[5] = 1 / tan_y;
            projection.view_valid = true;
            const auto& f = projection.forward;
            const auto& u = projection.up;
            const std::array<double, 3> r{f[1] * u[2] - f[2] * u[1], f[2] * u[0] - f[0] * u[2],
                                          f[0] * u[1] - f[1] * u[0]};
            std::vector<float> depth(std::size_t(kSnapW) * kSnapH,
                                     std::numeric_limits<float>::quiet_NaN());
            for (std::uint32_t py = 0; py < kSnapH; ++py) {
                if (sky_top && py < kSnapH / 4)
                    continue;
                for (std::uint32_t px = 0; px < kSnapW; ++px) {
                    const double fx = std::min(1.0, (px + .5) / double(kSnapW - 1));
                    const double fy = std::min(1.0, (py + .5) / double(kSnapH - 1));
                    const double nx = fx * 2 - 1, ny = 1 - fy * 2;
                    const double ray_z = f[2] + r[2] * nx * tan_x + u[2] * ny * tan_y;
                    if (ray_z > -1e-6)
                        continue;
                    const double linear = (kRoof - snapshot.pose[2]) / ray_z;
                    if (linear > 4)
                        depth[std::size_t(py) * kSnapW + px] = float(4 / linear);
                }
            }
            wr::snapshot_detail::install_surface_snapshot(snapshot.pose.data(), kSnapW, kSnapH,
                                                          std::move(depth), projection);
        };
        const auto start_drag = [&] {
            io.AddMousePosEvent(1600, 820);
            for (int count = 0; count < 20; ++count)
                frame();
            io.AddMousePosEvent(grid->Pos.x + 12 * scale, grid->Pos.y + 12 * scale);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            frame();
            require(panel.sandbox_drag_active() && wr::surface_snapshot_pending() &&
                        wr::wants_scene_depth(),
                    "Snapshot: the tile drag did not ask for its depth snapshot over the drawer");
        };
        // A Ready snapshot: the surface, the preview on it, and the drop.
        start_drag();
        roof_snapshot(true);
        require(!wr::surface_snapshot_pending() && !wr::wants_scene_depth(),
                "Snapshot: a Ready snapshot still asks for scene depth");
        io.AddMousePosEvent(1600, 820);
        frame();
        require(panel.sandbox_drop_source() == 0, "Snapshot: the drop did not use the surface");
        require(ssr::drag_preview_active && std::abs(ssr::drag_preview_position[2] - kRoof) < 2.0f,
                "Snapshot: the live preview is not on the snapshot's surface");
        require(!wr::wants_surface_probe(),
                "Snapshot: the tile drag still asks for the per-frame live depth probe");
        for (int step = 0; step < 6; ++step) {
            io.AddMousePosEvent(1500.0f + 20.0f * float(step), 780.0f + 8.0f * float(step));
            frame();
            require(panel.sandbox_drop_source() == 0 && ssr::drag_preview_active &&
                        std::abs(ssr::drag_preview_position[2] - kRoof) < 2.0f,
                    "Snapshot: the preview left the surface while the pointer moved");
        }
        // Sky in the snapshot: the map ground answers instead.
        io.AddMousePosEvent(1600, 240);
        frame();
        require(panel.sandbox_drop_source() == 1, "Snapshot: a sky texel did not fall back to ground");
        io.AddMousePosEvent(1600, 820);
        frame();
        observed_actions.clear();
        io.AddMouseButtonEvent(0, false);
        frame();
        bool roof_drop = false;
        for (const auto& event : observed_actions)
            if (event.action == dolly::EditorAction::SceneSandboxPlaceProp)
                roof_drop = std::abs(event.pose[2] - kRoof) < 2.0;
        require(roof_drop, "Snapshot: the drop did not land on the snapshot's surface");
        require(!wr::snapshot_detail::surface_snapshot_resident() &&
                    !wr::surface_snapshot_pending(),
                "Snapshot: the drop kept the depth snapshot in memory");
        // A view change mid-drag re-captures with the preview hidden; Escape
        // frees it.
        start_drag();
        roof_snapshot(false);
        io.AddMousePosEvent(1600, 820);
        frame();
        require(ssr::drag_preview_active, "Snapshot: the preview did not show on the surface");
        snapshot.pose[4] += 5;
        frame();
        require(wr::surface_snapshot_pending() && !ssr::drag_preview_active,
                "Snapshot: a new view did not re-capture with the preview hidden");
        snapshot.pose[4] -= 5;
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Escape, false);
        frame();
        require(!panel.sandbox_drag_active() && !wr::surface_snapshot_pending() &&
                    !wr::snapshot_detail::surface_snapshot_resident(),
                "Snapshot: Escape left the depth snapshot behind");
        io.AddMouseButtonEvent(0, false);
        frame();
        if (!panel.rail_drawers_open() || panel.sandbox_page() != 1) {
            open_stage_tab(10);
        }
        require(panel.rail_drawers_open() && panel.sandbox_page() == 1,
                "Snapshot: the Library did not return after Escape");
    }
    settle();
    require(panel.rail_chrome_alpha() > .9f, "UI chrome did not recover after the drop");
    // Scene page (tab 6): outliner, inspector, tools, two-click Clear.
    observed_actions.clear();
    open_stage_tab(6);
    require(panel.sandbox_page() == 2, "Scene did not select its page");
    auto* objects = find("##sandbox-objects");
    require(objects != nullptr, "The outliner did not draw");
    // Eye toggle (160) without losing the selection.
    io.AddMousePosEvent(objects->Pos.x + 18 * scale, objects->Pos.y + 15 * scale);
    frame();
    observed_actions.clear();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    bool visibility = false;
    for (const auto& event : observed_actions)
        if (event.action == dolly::EditorAction::SceneSandboxSetFlags && event.value == 0) {
            visibility = true;
            require((unsigned(event.pose[0]) & dolly::scene_sandbox::kRowVisible) == 0,
                    "The eye toggle did not hide the row");
            require((unsigned(event.pose[0]) & dolly::scene_sandbox::kRowShadows) != 0,
                    "The eye toggle lost the row's shadow flag");
        }
    require(visibility, "The outliner eye did not emit action 160");
    // Kara Scene objects header: '+' sits beside '...' inside the drawer, and
    // '...' opens the Save scene / Clear all... popup menu.
    {
        const ImVec4 add_btn = panel.sandbox_header_rect(0);
        const ImVec4 more_btn = panel.sandbox_header_rect(1);
        const ImVec4 body = panel.rail_drawer_rect(6);
        require(add_btn.z > add_btn.x && more_btn.z > more_btn.x,
                "Scene objects header buttons missing");
        require(add_btn.z + 3 * scale <= more_btn.x, "Scene '+' collides with '...'");
        require(add_btn.x >= body.x && more_btn.z <= body.z &&
                    std::abs(add_btn.y - more_btn.y) < 1.f,
                "Scene '+' / '...' leave the drawer or their row");
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("...##sandbox-more-menu");
        frame();
        frame();
        require(!ctx->OpenPopupStack.empty() && ctx->OpenPopupStack.back().Window,
                "Scene '...' menu popup did not open");
        ImGuiWindow* more_pop = ctx->OpenPopupStack.back().Window;
        ctx->NavNextActivateId = more_pop->GetID("Save scene");
        frame();
        require(action_seen(dolly::EditorAction::SaveShot),
                "The Scene drawer Save did not emit SaveShot");
        require(!action_seen(dolly::EditorAction::SceneSandboxClearAll),
                "The Scene drawer Save also cleared the scene");
        // Clear all... through the '...' menu.
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("...##sandbox-more-menu");
        frame();
        frame();
        require(!ctx->OpenPopupStack.empty() && ctx->OpenPopupStack.back().Window,
                "Scene '...' menu popup did not reopen for Clear all");
        more_pop = ctx->OpenPopupStack.back().Window;
        ctx->NavNextActivateId = more_pop->GetID("Clear all...");
        frame();
        require(action_seen(dolly::EditorAction::SceneSandboxClearAll),
                "Clear all... did not emit action 165");
    }
    // Selected outliner row inline actions (Duplicate, Focus) and Prop inspector (Aim from camera).
    stub.selected = 0;
    settle();
    objects = find("##sandbox-objects");
    require(objects != nullptr, "The outliner disappeared before inline action checks");
    const int row0_idx = 0;
    const ImGuiID row0_id = ImHashData(&row0_idx, sizeof(row0_idx), objects->IDStack.back());
    observed_actions.clear();
    ctx->NavNextActivateId = ImHashStr("##row-dup", 0, row0_id);
    frame();
    require(action_seen(dolly::EditorAction::SceneSandboxDuplicate),
            "Duplicate did not emit action 164");
    observed_actions.clear();
    ctx->NavNextActivateId = ImHashStr("##row-foc", 0, row0_id);
    frame();
    require(action_seen(dolly::EditorAction::SceneSandboxFocusCamera),
            "Focus did not emit action 167");
    observed_actions.clear();
    ctx->NavNextActivateId = drawer()->GetID("Aim from camera##sandbox-aim");
    frame();
    bool aimed = false;
    for (const auto& event : observed_actions)
        if (event.action == dolly::EditorAction::SceneSandboxAimFromCamera) {
            aimed = true;
            require(event.value == 0, "Aim from camera lost the selected index");
            for (int axis = 0; axis < 7; ++axis)
                require(std::abs(event.pose[axis] - snapshot.pose[axis]) < 1e-12,
                        "Aim from camera lost the live camera pose");
        }
    require(aimed, "Aim from camera did not emit action 168");
    // The prop tile favorite star: a click toggles 166 and never starts a drag.
    open_stage_tab(10);
    const ImVec4 star = panel.sandbox_favorite_rect();
    require(star.z > star.x && star.w > star.y, "The prop tile favorite star did not draw");
    io.AddMousePosEvent((star.x + star.z) * .5f, (star.y + star.w) * .5f);
    frame();
    observed_actions.clear();
    io.AddMouseButtonEvent(0, true);
    frame();
    bool favorite = false;
    for (const auto& event : observed_actions)
        if (event.action == dolly::EditorAction::SceneSandboxToggleFavorite) {
            favorite = true;
            require(event.value == 0, "Favorite star sent the wrong catalog id");
        }
    io.AddMouseButtonEvent(0, false);
    frame();
    require(favorite, "The favorite star did not emit action 166");
    require(!panel.sandbox_drag_active(), "Clicking the favorite star started a tile drag");
    require(panel.rail_drawers_open(), "Clicking the favorite star closed the Scene drawer");
    // Light inspector: HSV popup and temperature presets.
    open_stage_tab(6);
    stub.selected = 1; // Spot light
    settle();
    require(!panel.sandbox_disclosure(1) && !panel.sandbox_disclosure(2),
            "Inspector disclosures are not collapsed by default");
    ctx->NavNextActivateId = drawer()->GetID("Beam and shadows");
    frame();
    require(panel.sandbox_disclosure(1), "Beam and shadows did not open");
    frame();
    {
        // The shadow-map budget: in the Scene list header (lights placed)
        // and at the top of Beam and shadows, inside the drawer.
        const ImVec4 header_budget = panel.sandbox_shadow_rect(0),
                     beam_budget = panel.sandbox_shadow_rect(1);
        const ImRect inner = drawer()->InnerRect;
        require(header_budget.z > header_budget.x && beam_budget.z > beam_budget.x &&
                    header_budget.x >= inner.Min.x - .5f && header_budget.z <= inner.Max.x + .5f &&
                    beam_budget.z <= inner.Max.x + .5f && beam_budget.y > header_budget.w,
                "Shadows: the budget readout is missing from the Scene header or Beam and shadows");
    }
    ctx->NavNextActivateId = drawer()->GetID("Transform and layers");
    frame();
    require(panel.sandbox_disclosure(2), "Transform & layers did not open");
    settle();
    {
        // Key diamonds: Transform & layers, Beam & shadows, Visible and the
        // light's Softness each carry a 14 px diamond inside the drawer, clear
        // of one another. Scroll the drawer so the Transform diamond (below
        // the Softness row) is in view before it is clicked.
        ImRect inner = drawer()->InnerRect;
        if (panel.sandbox_key_rect(0).w > inner.Max.y - 4.0f) {
            ImGui::SetScrollY(drawer(), drawer()->Scroll.y + panel.sandbox_key_rect(0).w -
                                            inner.Max.y + 24.0f);
            frame();
            settle();
            inner = drawer()->InnerRect;
        }
        require(panel.sandbox_key_rect(0).w <= inner.Max.y &&
                    panel.sandbox_key_rect(3).y >= inner.Min.y,
                "Scene inspector: the key diamonds do not fit the scrolled drawer");
        ImVec4 keys[4];
        for (unsigned at = 0; at < 4; ++at) {
            keys[at] = panel.sandbox_key_rect(at);
            require(keys[at].z > keys[at].x && keys[at].w > keys[at].y,
                    "Scene inspector: a key diamond did not draw");
            require(keys[at].x >= inner.Min.x - .5f && keys[at].z <= inner.Max.x + .5f,
                    "Scene inspector: a key diamond leaves the drawer");
            require(std::abs((keys[at].z - keys[at].x) - 14.0f * dolly::rail_layout_scale(
                                                                    io.DisplaySize)) <= 1.0f,
                    "Scene inspector: a key diamond is not 14 px wide");
        }
        for (unsigned a = 0; a < 4; ++a)
            for (unsigned b = a + 1; b < 4; ++b)
                require(!(std::min(keys[a].z, keys[b].z) > std::max(keys[a].x, keys[b].x) &&
                          std::min(keys[a].w, keys[b].w) > std::max(keys[a].y, keys[b].y)),
                        "Scene inspector: two key diamonds overlap");
        // No keys: a click keys the light at the clock (0 s, no timeline).
        observed_actions.clear();
        io.AddMousePosEvent((keys[0].x + keys[0].z) * .5f, (keys[0].y + keys[0].w) * .5f);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneAnimMoveKey &&
                    observed_actions[0].value == 1 && observed_actions[0].pose[0] == 0 &&
                    observed_actions[0].pose[1] == 0.0,
                "Scene inspector: the Transform diamond did not key the light");
        // A key at the clock: gold, and a click removes it (op 3, its index).
        auto keyed = std::make_shared<dolly::anim::Timeline>();
        keyed->sequence = 4;
        keyed->duration = 10.0f;
        dolly::anim::MoveKey other;
        other.uid = 999;
        dolly::anim::MoveKey here;
        here.uid = stub.items[1].uid;
        here.time = 2.5f;
        here.position[0] = 321.0f;
        here.light = true;
        here.radius = 900.0f;
        here.inner_cone = 10.0f;
        here.outer_cone = 30.0f;
        here.visible = false;
        keyed->moves = {other, here};
        const auto saved_anim = dolly::anim_timeline_stub;
        const auto saved_clock = dolly::scene_sandbox_runtime::anim_clock_stub;
        dolly::anim_timeline_stub = keyed;
        dolly::scene_sandbox_runtime::anim_clock_stub.active = true;
        dolly::scene_sandbox_runtime::anim_clock_stub.running = true;
        dolly::scene_sandbox_runtime::anim_clock_stub.time = 2.51;
        const auto state = dolly::move_key_state(stub.items[1].uid);
        require(state.mark == dolly::KeyMark::Keyed && state.index == 1 &&
                    std::abs(state.time - 2.51) < 1e-9,
                "Scene inspector: a key within 0.02 s is not gold");
        dolly::scene_sandbox_runtime::anim_clock_stub.time = 4.0;
        require(dolly::move_key_state(stub.items[1].uid).mark == dolly::KeyMark::Animated,
                "Scene inspector: a key elsewhere is not blue");
        require(dolly::move_key_state(77).mark == dolly::KeyMark::None,
                "Scene inspector: an unkeyed object is not muted");
        // The inspector shows the evaluated move (held after the only key).
        dolly::scene_sandbox::Item held;
        const auto* shown = dolly::anim_shown_item(&stub.items[1], held);
        require(shown == &held && held.position[0] == 321.0f && held.radius == 900.0f &&
                    held.outer_cone == 30.0f && !held.visible(),
                "Scene inspector: the evaluated move is not what it shows");
        dolly::scene_sandbox_runtime::anim_clock_stub.time = 2.5;
        settle();
        observed_actions.clear();
        io.AddMousePosEvent((keys[0].x + keys[0].z) * .5f, (keys[0].y + keys[0].w) * .5f);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        bool removed = false;
        for (const auto& event : observed_actions)
            removed |= event.action == dolly::EditorAction::SceneAnimMoveKey &&
                       event.value == 1 && event.pose[0] == 3;
        require(removed, "Scene inspector: a gold diamond click did not remove its key");
        dolly::anim_timeline_stub = saved_anim;
        dolly::scene_sandbox_runtime::anim_clock_stub = saved_clock;
        io.AddMousePosEvent(-100, -100);
        settle();
    }
    // Both disclosures close again so the capture sees the calm default.
    ctx->NavNextActivateId = drawer()->GetID("Beam & shadows");
    frame();
    ctx->NavNextActivateId = drawer()->GetID("Transform & layers");
    frame();
    observed_actions.clear();
    ctx->NavNextActivateId = drawer()->GetID("##sandbox-color-swatch");
    frame();
    frame();
    require(panel.sandbox_color_popup(), "The HSV colour popup did not open");
    ImGuiWindow* popup = nullptr;
    for (auto* window : ctx->Windows)
        if (window->Active && (window->Flags & ImGuiWindowFlags_Popup) &&
            std::strstr(window->Name, "##Popup_"))
            popup = window;
    require(popup != nullptr, "The HSV colour popup window is missing");
    ctx->NavNextActivateId = popup->GetID("2800K##sandbox-temperature0");
    frame();
    bool colour = false;
    char colour_detail[160] = "no SetColor";
    // The presets sit on the Planckian locus (warm 2800 K: full red, low blue).
    double warm_rgb[3];
    dolly::scene_sandbox::kelvin_to_rgb(2800.0, warm_rgb);
    for (const auto& event : observed_actions)
        if (event.action == dolly::EditorAction::SceneSandboxSetColor && event.value == 1) {
            const bool match = std::abs(event.pose[0] - warm_rgb[0]) < .01 &&
                               std::abs(event.pose[1] - warm_rgb[1]) < .01 &&
                               std::abs(event.pose[2] - warm_rgb[2]) < .01;
            colour |= match;
            if (!match)
                std::snprintf(colour_detail, sizeof(colour_detail), "got %.4f %.4f %.4f",
                              event.pose[0], event.pose[1], event.pose[2]);
        }
    require(colour, colour_detail);
    // Every temperature preset owns its id and emits its own colour: with a
    // shared id, presses 1-3 would all land on 2800K.
    {
        struct PresetCase {
            const char* id;
            double kelvin;
            double r, g, b;
        };
        PresetCase presets[] = {{"2800K##sandbox-temperature0", 2800.0},
                                {"3400K##sandbox-temperature1", 3400.0},
                                {"5600K##sandbox-temperature2", 5600.0},
                                {"7500K##sandbox-temperature3", 7500.0}};
        for (auto& preset : presets) {
            double rgb[3];
            dolly::scene_sandbox::kelvin_to_rgb(preset.kelvin, rgb);
            preset.r = rgb[0];
            preset.g = rgb[1];
            preset.b = rgb[2];
        }
        require(presets[0].b < presets[3].b && presets[0].r > presets[3].r,
                "Temperature presets are not ordered warm to cool");
        double emitted[4][3]{};
        for (int index = 0; index < 4; ++index) {
            observed_actions.clear();
            ctx->NavNextActivateId = popup->GetID(presets[index].id);
            frame();
            bool matched = false;
            for (const auto& event : observed_actions)
                if (event.action == dolly::EditorAction::SceneSandboxSetColor &&
                    event.value == 1) {
                    matched |= std::abs(event.pose[0] - presets[index].r) < .01 &&
                               std::abs(event.pose[1] - presets[index].g) < .01 &&
                               std::abs(event.pose[2] - presets[index].b) < .01;
                    for (int channel = 0; channel < 3; ++channel)
                        emitted[index][channel] = event.pose[channel];
                }
            char message[128];
            std::snprintf(message, sizeof(message), "Preset %s did not emit its colour",
                          presets[index].id);
            require(matched, message);
            require(panel.sandbox_color_popup(), "A temperature preset closed the colour popup");
        }
        for (int a = 0; a < 4; ++a)
            for (int b = a + 1; b < 4; ++b) {
                const double distance = std::abs(emitted[a][0] - emitted[b][0]) +
                                        std::abs(emitted[a][1] - emitted[b][1]) +
                                        std::abs(emitted[a][2] - emitted[b][2]);
                char message[96];
                std::snprintf(message, sizeof(message),
                              "Temperature presets %d and %d emitted the same colour", a, b);
                require(distance > .01, message);
            }
    }
    // A click outside closes the popup without closing the drawer.
    io.AddMousePosEvent(20, 20);
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    settle();
    require(!panel.sandbox_color_popup(), "The colour popup did not close");
    // Temp (Stage 43): a kelvin slider under the Colour row. Right-click resets
    // to 5600 K and a track drag commits one SetColor on release, both on the
    // Planckian locus (zero new wire actions: Undo and Anim keys come free).
    {
        namespace rf = dolly::rail_fields;
        rf::ReadoutRects temp{};
        require(rf::FindReadout("Temp###sandbox-kelvin", &temp), "The Temp slider did not draw");
        dolly::rail_fields::ReadoutRects colour_row{};
        require(rf::FindReadout("Intensity###sandbox-intensity", &colour_row) &&
                    temp.track.Max.y < colour_row.track.Min.y,
                "The Temp slider is not above Intensity");
        auto set_colour = [&]() -> const ObservedAction* {
            for (const auto& event : observed_actions)
                if (event.action == dolly::EditorAction::SceneSandboxSetColor && event.value == 1)
                    return &event;
            return nullptr;
        };
        observed_actions.clear();
        const ImVec2 track = temp.track.GetCenter();
        io.AddMousePosEvent(track.x, track.y);
        frame();
        io.AddMouseButtonEvent(1, true);
        frame();
        io.AddMouseButtonEvent(1, false);
        frame();
        double day[3];
        dolly::scene_sandbox::kelvin_to_rgb(5600.0, day);
        const auto* reset = set_colour();
        require(reset && std::abs(reset->pose[0] - day[0]) < 1e-6 &&
                    std::abs(reset->pose[1] - day[1]) < 1e-6 &&
                    std::abs(reset->pose[2] - day[2]) < 1e-6,
                "Temp right-click did not commit 5600 K daylight");
        // Drag the track to its warm end: nothing is sent until the release.
        observed_actions.clear();
        io.AddMouseButtonEvent(0, true);
        frame();
        for (int step = 1; step <= 8; ++step) {
            io.AddMousePosEvent(track.x - 40.0f * float(step), track.y);
            frame();
        }
        require(set_colour() == nullptr, "Temp streamed SetColor during the drag");
        io.AddMouseButtonEvent(0, false);
        frame();
        const auto* warm = set_colour();
        require(warm && warm->pose[0] > .99 && warm->pose[2] < .2,
                "Temp drag to the warm end did not commit a warm colour");
        const double committed[3] = {warm->pose[0], warm->pose[1], warm->pose[2]};
        require(dolly::scene_sandbox::rgb_to_kelvin(committed) < 2400.0,
                "Temp drag did not land near 2000 K");
        io.AddMousePosEvent(-100, -100);
        settle();
    }
    // Viewport gizmo: the drag streams a live override and commits once.
    dolly::VisualizationView view{};
    view.pose = snapshot.pose;
    view.horizontal_fov = 90;
    view.width = 1920;
    view.height = 1080;
    view.near_plane = 1;
    dolly::VisualizationPoint marker{};
    require(dolly::project_visualization_point(view, std::array<double, 3>{300, -150, -20}, marker),
            "The selected object did not project");
    require(marker.x > 1000, "The selected object is not in the free scene area");
    stub.selected = 0;
    frame();
    settle();
    io.AddMousePosEvent(marker.x, marker.y);
    frame();
    observed_actions.clear();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMousePosEvent(marker.x + 40, marker.y + 20);
    frame();
    require(dolly::scene_sandbox_runtime::drag_override_uid == 1,
            "The live gizmo drag did not reach the runtime");
    require(dolly::scene_sandbox_runtime::drag_override_sets >= 1,
            "The live gizmo drag streamed no override");
    require(panel.rail_chrome_alpha() < .9f, "UI chrome did not fade during a gizmo drag");
    io.AddMouseButtonEvent(0, false);
    frame();
    require(!panel.sandbox_interaction_active(), "The gizmo drag did not finish");
    require(panel.rail_drawers_open(), "A viewport gizmo drag closed the Scene drawer");
    bool transformed = false;
    for (const auto& event : observed_actions)
        if (event.action == dolly::EditorAction::SceneSandboxTransform && event.value == 0) {
            transformed = true;
            require(std::isfinite(event.pose[0]) && std::isfinite(event.pose[1]) &&
                        std::isfinite(event.pose[2]),
                    "The gizmo committed a non-finite transform");
        }
    require(transformed, "The viewport gizmo did not commit a transform");
    // The commit holds its override until the publication lands. The marker is
    // already drawn at the override pose, so clicking it must start a gesture on
    // the same object; a stale (published) marker would be 40 px away and miss.
    require(panel.sandbox_override_active(), "The gizmo commit did not hold its override");
    dolly::VisualizationPoint held_marker{};
    require(dolly::project_visualization_point(
                view,
                std::array<double, 3>{
                    double(dolly::scene_sandbox_runtime::drag_override_position[0]),
                    double(dolly::scene_sandbox_runtime::drag_override_position[1]),
                    double(dolly::scene_sandbox_runtime::drag_override_position[2])},
                held_marker),
            "The held gizmo pose did not project");
    const float held_dx = held_marker.x - marker.x, held_dy = held_marker.y - marker.y;
    require(std::sqrt(held_dx * held_dx + held_dy * held_dy) > 30.f,
            "The gizmo override pose barely moved from the published one");
    io.AddMousePosEvent(held_marker.x, held_marker.y);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    require(panel.sandbox_interaction_active(),
            "The held override marker was not pickable during the handoff");
    io.AddMouseButtonEvent(0, false);
    frame();
    // A newer publication supersedes the held pose immediately.
    stub.sequence += 2;
    frame();
    require(!panel.sandbox_override_active() && !panel.sandbox_interaction_active(),
            "A newer publication did not end the override hold");
    require(dolly::scene_sandbox_runtime::drag_override_uid == 0,
            "A newer publication left the engine override behind");
    // The override is held briefly, then cleared once the pose is published.
    settle();
    require(dolly::scene_sandbox_runtime::drag_override_uid == 0,
            "The gizmo override was not cleared");
    require(dolly::scene_sandbox_runtime::drag_override_clears > 0,
            "The gizmo override never called clear_drag_override");
    for (int count = 0; count < 30; ++count)
        frame();
    require(panel.rail_chrome_alpha() > .9f, "UI chrome did not recover after the gizmo");
    // Escape cancels a drag with no transform.
    io.AddMousePosEvent(marker.x, marker.y);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMousePosEvent(marker.x + 30, marker.y);
    frame();
    observed_actions.clear();
    io.AddKeyEvent(ImGuiKey_Escape, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Escape, false);
    io.AddMouseButtonEvent(0, false);
    frame();
    require(!panel.sandbox_interaction_active(), "Escape left the gizmo drag active");
    require(!action_seen(dolly::EditorAction::SceneSandboxTransform),
            "Escape still committed a transform");
    // Wheel push / pull while holding the object: up pushes it away along the
    // camera ray, down pulls it back, and the cursor keeps tracking at the new
    // depth with no jump. The wheel never reaches the widgets drawn after.
    {
        const auto override_depth = [&] {
            const double dx = double(dolly::scene_sandbox_runtime::drag_override_position[0]) -
                              snapshot.pose[0];
            const double dy = double(dolly::scene_sandbox_runtime::drag_override_position[1]) -
                              snapshot.pose[1];
            const double dz = double(dolly::scene_sandbox_runtime::drag_override_position[2]) -
                              snapshot.pose[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        };
        const auto wheel_frame = [&](float notches) {
            io.AddMouseWheelEvent(0, notches);
            ImGui::NewFrame();
            panel.draw_sandbox_scene(snapshot);
            require(io.MouseWheel == 0.0f, "The held gizmo leaked its wheel to the drawers");
            panel.draw_rail(snapshot);
            ImGui::Render();
        };
        io.AddMousePosEvent(marker.x, marker.y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMousePosEvent(marker.x + 1, marker.y);
        frame();
        require(panel.sandbox_interaction_active(), "The push / pull gesture did not start");
        const double held_depth = override_depth();
        wheel_frame(1);
        const double pushed = override_depth();
        // Snap grid is on: the 10 % step rounds to the 16 u grid.
        const double step = std::max(16.0, std::round(std::clamp(held_depth * .10, 16.0, 200.0) /
                                                      16.0) * 16.0);
        require(pushed > held_depth + step - 24.0, "Wheel up did not push the object away");
        dolly::VisualizationPoint pushed_marker{};
        require(dolly::project_visualization_point(
                    view,
                    std::array<double, 3>{
                        double(dolly::scene_sandbox_runtime::drag_override_position[0]),
                        double(dolly::scene_sandbox_runtime::drag_override_position[1]),
                        double(dolly::scene_sandbox_runtime::drag_override_position[2])},
                    pushed_marker),
                "The pushed object did not project");
        require(std::abs(pushed_marker.x - (marker.x + 1)) < 24.f &&
                    std::abs(pushed_marker.y - marker.y) < 24.f,
                "Pushing moved the object off the cursor");
        // Moving the cursor afterwards tracks from the new depth: no snap back.
        io.AddMousePosEvent(marker.x + 2, marker.y);
        frame();
        require(std::abs(override_depth() - pushed) < 24.0,
                "Moving after a push snapped the object back to its old depth");
        wheel_frame(-3);
        require(override_depth() < pushed - 16.0, "Wheel down did not pull the object closer");
        require(override_depth() >= 32.0 - 1e-3, "Pull crossed the 32 u near limit");
        observed_actions.clear();
        io.AddMouseButtonEvent(0, false);
        frame();
        bool pushed_commit = false;
        for (const auto& event : observed_actions)
            if (event.action == dolly::EditorAction::SceneSandboxTransform && event.value == 0)
                pushed_commit = std::isfinite(event.pose[0]) && std::isfinite(event.pose[1]) &&
                                std::isfinite(event.pose[2]);
        require(pushed_commit, "The push / pull gesture did not commit once on release");
        stub.sequence += 2;
        settle();
        for (int count = 0; count < 30; ++count)
            frame();
    }
    // A frame that skips the scene overlay (playback, pickers, renderer
    // pressure) releases the gesture from outside the panel.
    io.AddMousePosEvent(marker.x, marker.y);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMousePosEvent(marker.x + 30, marker.y + 6);
    frame();
    require(panel.sandbox_interaction_active() && panel.sandbox_override_active(),
            "The cancel check did not start a gesture");
    panel.cancel_sandbox_interaction();
    frame();
    require(!panel.sandbox_interaction_active() && !panel.sandbox_override_active(),
            "cancel_sandbox_interaction left the gizmo gesture active");
    require(dolly::scene_sandbox_runtime::drag_override_uid == 0,
            "cancel_sandbox_interaction left the engine override behind");
    io.AddMouseButtonEvent(0, false);
    for (int count = 0; count < 30; ++count)
        frame();
    require(panel.rail_chrome_alpha() > .9f,
            "Cancelling the gizmo did not let the chrome fade recover");
    // World click-to-select while the Scene drawer is CLOSED: the named object
    // is unselected, so the pick selects rather than grabbing its gizmo. This
    // also covers the Weather page (page 0), where the viewport is the only
    // selection surface.
    open_stage_tab(11);
    stub.flags &= ~dolly::scene_sandbox::kHeaderActive;
    settle();
    require(panel.sandbox_page() == 0, "Weather did not select its page");
    panel.close_rail_drawers();
    settle();
    require(!panel.rail_drawers_open(), "The rail did not close");
    // A shut drawer still tracks the engine's selection.
    stub.selected = 4;
    frame();
    require(panel.sandbox_selection() == 4,
            "A closed Scene drawer stopped tracking the published selection");
    stub.selected = 2;
    frame();
    settle();
    dolly::VisualizationPoint lamp_marker{};
    require(dolly::project_visualization_point(
                view, std::array<double, 3>{360, -180, 120}, lamp_marker),
            "The unselected object did not project");
    io.AddMousePosEvent(lamp_marker.x, lamp_marker.y);
    frame();
    observed_actions.clear();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    bool world_select = false;
    for (const auto& event : observed_actions)
        if (event.action == dolly::EditorAction::SceneSandboxSelect && event.value == 3)
            world_select = true;
    require(world_select, "A closed Scene drawer blocked world click-to-select");
    require(panel.sandbox_selection() == 3,
            "The world pick did not update the closed drawer's selection");
    require(!panel.rail_drawers_open(), "A world pick opened a drawer");
    // Viewport hotkeys: Ctrl+D duplicate, Delete, F focus.
    observed_actions.clear();
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddKeyEvent(ImGuiKey_D, true);
    frame();
    io.AddKeyEvent(ImGuiKey_D, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    frame();
    require(action_seen(dolly::EditorAction::SceneSandboxDuplicate),
            "Ctrl+D did not duplicate with a closed Scene drawer");
    observed_actions.clear();
    io.AddKeyEvent(ImGuiKey_F, true);
    frame();
    io.AddKeyEvent(ImGuiKey_F, false);
    frame();
    require(action_seen(dolly::EditorAction::SceneSandboxFocusCamera),
            "F did not focus the camera on the selected object");
    // Delete publishes a new list: the held gizmo pose must go with it.
    io.AddMousePosEvent(lamp_marker.x, lamp_marker.y);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMousePosEvent(lamp_marker.x + 24, lamp_marker.y + 12);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    require(panel.sandbox_override_active(), "The Delete check has no held override");
    observed_actions.clear();
    io.AddKeyEvent(ImGuiKey_Delete, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Delete, false);
    frame();
    require(action_seen(dolly::EditorAction::SceneSandboxDelete),
            "Delete did not remove the selected object");
    require(!panel.sandbox_override_active() &&
                dolly::scene_sandbox_runtime::drag_override_uid == 0,
            "Delete left the held gizmo pose behind");
    // Undo restores a whole shot, so it releases the held pose as well.
    stub.selected = 0;
    stub.sequence += 2; // the deletion's publication lands first
    settle();
    io.AddMousePosEvent(marker.x, marker.y);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMousePosEvent(marker.x + 24, marker.y + 10);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    require(panel.sandbox_override_active(), "The Undo check has no held override");
    snapshot.camera_count = 0;
    observed_actions.clear();
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddKeyEvent(ImGuiKey_Z, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Z, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    frame();
    bool undo = false;
    for (const auto& event : observed_actions)
        if (event.action == dolly::EditorAction::UndoShot) {
            undo = true;
            require(event.pose[0] == double(camera_revision_stub),
                    "Undo lost the reviewed camera revision");
        }
    require(undo, "Ctrl+Z did not fire with zero cameras");
    require(!panel.sandbox_override_active() &&
                dolly::scene_sandbox_runtime::drag_override_uid == 0,
            "Undo left the held gizmo pose behind");
    snapshot.camera_count = 2;
    settle();
    // Blender-style modal transforms: G / R / S start a transform of the
    // selected object with no button held, X / Y / Z lock an axis, a left
    // click or Enter commits one SceneSandboxTransform, a right click or
    // Escape restores the start and sends nothing.
    {
        auto key = [&](ImGuiKey which) {
            io.AddKeyEvent(which, true);
            frame();
            io.AddKeyEvent(which, false);
            frame();
        };
        auto count_of = [&](dolly::EditorAction action) {
            int count = 0;
            for (const auto& event : observed_actions)
                count += event.action == action;
            return count;
        };
        stub.selected = 0;
        stub.sequence += 2;
        settle();
        require(panel.sandbox_selection() == 0, "The modal check lost the crate selection");
        const ImVec2 at(marker.x + 60, marker.y + 30);
        io.AddMousePosEvent(at.x, at.y);
        frame();
        require(panel.sandbox_transform_keys_live() &&
                    (panel.sandbox_transform_keys_mask() &
                     ((1u << unsigned(dolly::SceneKey::AxisX)) |
                      (1u << unsigned(dolly::SceneKey::AxisY)) |
                      (1u << unsigned(dolly::SceneKey::AxisZ)))) == 0,
                "Idle Scene viewport claimed axis keys or missed transform keys");
        // G: free Move follows the pointer with no button held.
        observed_actions.clear();
        key(ImGuiKey_G);
        require(panel.sandbox_gizmo_modal() && panel.sandbox_gizmo_mode() == 0 &&
                    panel.sandbox_gizmo_axis() == -1,
                "G did not start a modal Move");
        require(panel.sandbox_interaction_active(),
                "A modal Move does not own Escape (sandbox_interaction_active)");
        io.AddMousePosEvent(at.x + 48, at.y + 40);
        frame();
        require(dolly::scene_sandbox_runtime::drag_override_uid == 1,
                "The modal Move did not stream the live override");
        require(panel.sandbox_gizmo_live(1) != -150.0 || panel.sandbox_gizmo_live(2) != -20.0,
                "The free modal Move stayed on one axis");
        require(panel.sandbox_modal_hud_frame() == ImGui::GetFrameCount(),
                "The modal HUD pill did not draw");
        {
            const ImVec4 hud = panel.sandbox_modal_hud_rect();
            require(hud.y >= 12 && hud.w <= 140 && hud.x >= 4 && hud.z <= 1916 &&
                        std::abs((hud.x + hud.z) * .5f - 960) <= 1.5f,
                    "The modal HUD pill is not centred at the top");
        }
        // X locks world X and re-anchors from the start: Y and Z snap back.
        key(ImGuiKey_X);
        require(panel.sandbox_gizmo_axis() == 0, "X did not lock the modal Move");
        io.AddMousePosEvent(at.x + 70, at.y + 44);
        frame();
        require(panel.sandbox_gizmo_live(1) == -150.0 && panel.sandbox_gizmo_live(2) == -20.0,
                "The X lock kept off-axis travel");
        require(panel.sandbox_gizmo_live(0) != 300.0, "The X lock did not move along X");
        require(panel.sandbox_modal_guide_frame() == ImGui::GetFrameCount(),
                "The X axis guide line did not draw");
        // X again frees the axis; X once more locks it again.
        key(ImGuiKey_X);
        require(panel.sandbox_gizmo_axis() == -1, "X pressed again did not free the axis");
        key(ImGuiKey_X);
        require(panel.sandbox_gizmo_axis() == 0, "X did not lock the axis again");
        const double moved_x = panel.sandbox_gizmo_live(0);
        // A left click commits once and never also picks.
        io.AddMouseButtonEvent(0, true);
        frame();
        require(panel.sandbox_pointer_consumed(), "The confirm click was not consumed");
        io.AddMouseButtonEvent(0, false);
        frame();
        require(!panel.sandbox_gizmo_modal(), "The left click did not end the modal Move");
        require(count_of(dolly::EditorAction::SceneSandboxTransform) == 1,
                "The modal Move did not commit exactly once");
        for (const auto& event : observed_actions)
            if (event.action == dolly::EditorAction::SceneSandboxTransform)
                require(event.value == 0 && event.pose[0] == moved_x &&
                            event.pose[1] == -150.0 && event.pose[2] == -20.0 &&
                            event.pose[4] == 90.0 && event.pose[6] == 1.0,
                        "The modal Move committed more than its X delta");
        require(!action_seen(dolly::EditorAction::SceneSandboxSelect) &&
                    panel.sandbox_selection() == 0,
                "The confirm click also picked an object");
        stub.sequence += 2;
        settle();
        // R, Z, then a right click: the turn is dropped and nothing commits.
        io.AddMousePosEvent(at.x, at.y);
        frame();
        observed_actions.clear();
        key(ImGuiKey_R);
        require(panel.sandbox_gizmo_modal() && panel.sandbox_gizmo_mode() == 1,
                "R did not start a modal Rotate");
        // Holding Ctrl (Fine) while locking Z must lock the Z axis and NEVER
        // trigger UndoShot mid-modal transform.
        io.AddKeyEvent(ImGuiMod_Ctrl, true);
        key(ImGuiKey_Z);
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
        require(panel.sandbox_gizmo_axis() == 2, "Ctrl+Z did not lock the modal Rotate Z axis");
        require(!action_seen(dolly::EditorAction::UndoShot),
                "Ctrl+Z mid-modal Rotate leaked to UndoShot");
        io.AddMousePosEvent(marker.x - 20, marker.y + 70);
        frame();
        io.AddMousePosEvent(marker.x - 70, marker.y + 10);
        frame();
        require(std::abs(std::remainder(panel.sandbox_gizmo_live(4) - 90.0, 360.0)) >= 15.0,
                "The modal Rotate did not turn the yaw");
        require(panel.sandbox_gizmo_live(3) == 0.0 && panel.sandbox_gizmo_live(5) == 0.0,
                "The Z-locked Rotate tilted the object");
        require(panel.sandbox_modal_guide_frame() == ImGui::GetFrameCount(),
                "The Z axis guide line did not draw");
        io.AddMouseButtonEvent(1, true);
        frame();
        io.AddMouseButtonEvent(1, false);
        frame();
        require(!panel.sandbox_gizmo_modal() && !panel.sandbox_override_active() &&
                    dolly::scene_sandbox_runtime::drag_override_uid == 0,
                "The right click did not restore the pose");
        require(count_of(dolly::EditorAction::SceneSandboxTransform) == 0,
                "The cancelled Rotate sent a transform");
        // R, R: the gimbal-free trackball. Travel tilts freely (pitch / roll,
        // not just yaw) and never moves the object; a right click restores the
        // start angles and sends nothing.
        io.AddMousePosEvent(at.x, at.y);
        frame();
        observed_actions.clear();
        key(ImGuiKey_R);
        require(panel.sandbox_gizmo_modal() && panel.sandbox_gizmo_mode() == 1 &&
                    !panel.sandbox_gizmo_trackball(),
                "R did not start a screen-space modal Rotate");
        require((panel.sandbox_transform_keys_mask() &
                 (1u << unsigned(dolly::SceneKey::Rotate))) != 0,
                "A modal Rotate does not claim R (it would level the view)");
        key(ImGuiKey_R);
        require(panel.sandbox_gizmo_trackball() && panel.sandbox_gizmo_axis() == -1,
                "R pressed again did not enter the trackball");
        io.AddMousePosEvent(at.x + 40, at.y + 50);
        frame();
        io.AddMousePosEvent(at.x + 70, at.y + 90);
        frame();
        require(std::abs(panel.sandbox_gizmo_live(3)) > 1.0 ||
                    std::abs(panel.sandbox_gizmo_live(5)) > 1.0,
                "The trackball did not tilt the object");
        require(panel.sandbox_gizmo_live(0) == 300.0 && panel.sandbox_gizmo_live(1) == -150.0 &&
                    panel.sandbox_gizmo_live(2) == -20.0 && panel.sandbox_gizmo_live(6) == 1.0,
                "The trackball moved or scaled the object");
        for (unsigned i = 3; i < 6; ++i)
            require(std::isfinite(panel.sandbox_gizmo_live(i)), "The trackball produced NaN");
        require(panel.sandbox_modal_hud_frame() == ImGui::GetFrameCount(),
                "The trackball HUD pill did not draw");
        // Z leaves the trackball for the Z lock (from the start angles).
        key(ImGuiKey_Z);
        require(!panel.sandbox_gizmo_trackball() && panel.sandbox_gizmo_axis() == 2 &&
                    panel.sandbox_gizmo_live(3) == 0.0 && panel.sandbox_gizmo_live(5) == 0.0,
                "Z did not leave the trackball for the Z lock");
        key(ImGuiKey_R);
        require(panel.sandbox_gizmo_trackball() && panel.sandbox_gizmo_axis() == -1,
                "R did not return to the trackball");
        io.AddMousePosEvent(at.x + 20, at.y + 60);
        frame();
        io.AddMouseButtonEvent(1, true);
        frame();
        // The right click cancels the modal transform; it never flies.
        frame();
        require(!panel.sandbox_fly_active(), "A right click on a modal Rotate started flight");
        io.AddMouseButtonEvent(1, false);
        frame();
        require(!panel.sandbox_gizmo_modal() && !panel.sandbox_gizmo_trackball() &&
                    count_of(dolly::EditorAction::SceneSandboxTransform) == 0,
                "The right click did not cancel the trackball");
        // R, R, travel, Enter: exactly one transform with the tilt, in place.
        io.AddMousePosEvent(at.x, at.y);
        frame();
        observed_actions.clear();
        key(ImGuiKey_R);
        key(ImGuiKey_R);
        io.AddMousePosEvent(at.x - 30, at.y + 60);
        frame();
        key(ImGuiKey_Enter);
        require(!panel.sandbox_gizmo_modal() &&
                    count_of(dolly::EditorAction::SceneSandboxTransform) == 1,
                "Enter did not commit the trackball once");
        for (const auto& event : observed_actions)
            if (event.action == dolly::EditorAction::SceneSandboxTransform)
                require(event.pose[0] == 300.0 && event.pose[1] == -150.0 &&
                            event.pose[2] == -20.0 &&
                            (std::abs(event.pose[3]) > 1.0 || std::abs(event.pose[5]) > 1.0),
                        "The trackball committed the wrong pose");
        stub.sequence += 2;
        settle();
        // G with Left Alt held: the origin lands on the surface (here the map
        // ground fallback) under the pointer; releasing Left Alt carries on
        // the plain move from there without a jump. Esc restores everything.
        io.AddMousePosEvent(at.x, at.y);
        frame();
        observed_actions.clear();
        key(ImGuiKey_G);
        require(panel.sandbox_gizmo_modal() && panel.sandbox_gizmo_mode() == 0,
                "G did not start the surface-snap check");
        io.AddKeyEvent(ImGuiKey_LeftAlt, true);
        io.AddKeyEvent(ImGuiMod_Alt, true);
        // Above the docked Replay bar's guard (it sits 28 px off the bottom, Kara #fit).
        io.AddMousePosEvent(at.x + 30, at.y + 40);
        frame();
        // The snapshot asked for: while it is pending the plain move carries
        // on; without scene depth (WARP) it gives up and the map ground under
        // the pointer answers instead.
        require(dolly::weather_runtime::surface_snapshot_pending(),
                "Left Alt surface snap did not ask for the depth snapshot");
        for (int present = 0; present < 12 && dolly::weather_runtime::surface_snapshot_pending();
             ++present)
            dolly::weather_runtime::surface_snapshot_present(nullptr, nullptr, nullptr);
        frame();
        const bool surfaced = panel.sandbox_gizmo_surface();
        require(surfaced, "Left Alt surface snap found no ground under the pointer");
        for (unsigned i = 0; i < 3; ++i)
            require(std::isfinite(panel.sandbox_gizmo_live(i)) &&
                        std::abs(panel.sandbox_gizmo_live(i)) <= 1.0e6,
                    "Left Alt surface snap produced a non-finite or runaway position");
        if (surfaced)
            require(panel.sandbox_gizmo_live(0) != 300.0 || panel.sandbox_gizmo_live(1) != -150.0,
                    "Left Alt surface snap found a surface but did not move onto it");
        require(!action_seen(dolly::EditorAction::UndoShot) &&
                    !action_seen(dolly::EditorAction::SceneSandboxTransform),
                "Left Alt during a modal Move sent an action");
        const double surf_x = panel.sandbox_gizmo_live(0), surf_y = panel.sandbox_gizmo_live(1),
                     surf_z = panel.sandbox_gizmo_live(2);
        require((panel.sandbox_gizmo_mods() & 4u) == 0,
                "Left Alt surface snap also grid-snapped the move");
        io.AddKeyEvent(ImGuiKey_LeftAlt, false);
        io.AddKeyEvent(ImGuiMod_Alt, false);
        frame();
        require(!panel.sandbox_gizmo_surface() && panel.sandbox_gizmo_live(0) == surf_x &&
                    panel.sandbox_gizmo_live(1) == surf_y && panel.sandbox_gizmo_live(2) == surf_z,
                "Releasing Left Alt jumped the moved object");
        key(ImGuiKey_Escape);
        require(!panel.sandbox_gizmo_modal() &&
                    count_of(dolly::EditorAction::SceneSandboxTransform) == 0,
                "Esc did not cancel the surface-snapped move");
        // Ctrl is the fine pace again while moving (never the surface): the
        // same pointer travel moves the object far less than a plain move.
        auto modal_move_travel = [&](bool fine) {
            io.AddMousePosEvent(at.x, at.y);
            frame();
            key(ImGuiKey_G);
            require(panel.sandbox_gizmo_modal() && panel.sandbox_gizmo_mode() == 0,
                    "G did not start the Ctrl fine check");
            const double x0 = panel.sandbox_gizmo_live(0), y0 = panel.sandbox_gizmo_live(1),
                         z0 = panel.sandbox_gizmo_live(2);
            if (fine) {
                io.AddKeyEvent(ImGuiKey_LeftCtrl, true);
                io.AddKeyEvent(ImGuiMod_Ctrl, true);
                frame();
            }
            io.AddMousePosEvent(at.x + 60, at.y);
            frame();
            frame();
            const double dx = panel.sandbox_gizmo_live(0) - x0,
                         dy = panel.sandbox_gizmo_live(1) - y0,
                         dz = panel.sandbox_gizmo_live(2) - z0;
            if (fine) {
                require((panel.sandbox_gizmo_mods() & 1u) != 0 && !panel.sandbox_gizmo_surface() &&
                            !dolly::weather_runtime::surface_snapshot_pending(),
                        "Ctrl during a modal Move was not the fine pace");
                io.AddKeyEvent(ImGuiKey_LeftCtrl, false);
                io.AddKeyEvent(ImGuiMod_Ctrl, false);
                frame();
            }
            key(ImGuiKey_Escape);
            require(!panel.sandbox_gizmo_modal(), "Esc did not end the Ctrl fine check");
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        };
        const double plain_travel = modal_move_travel(false);
        const double fine_travel = modal_move_travel(true);
        require(plain_travel > 1.0 && fine_travel > 0.0 && fine_travel < plain_travel * 0.5,
                "Ctrl did not slow the modal Move to the fine pace");
        // Right Alt (AltGr) is not the surface key: it keeps the grid snap.
        io.AddMousePosEvent(at.x, at.y);
        frame();
        key(ImGuiKey_G);
        io.AddKeyEvent(ImGuiKey_RightAlt, true);
        io.AddKeyEvent(ImGuiMod_Alt, true);
        io.AddMousePosEvent(at.x + 40, at.y + 20);
        frame();
        frame();
        require(!panel.sandbox_gizmo_surface() && (panel.sandbox_gizmo_mods() & 4u) != 0,
                "Right Alt surface-snapped a Move instead of grid snapping");
        io.AddKeyEvent(ImGuiKey_RightAlt, false);
        io.AddKeyEvent(ImGuiMod_Alt, false);
        frame();
        key(ImGuiKey_Escape);
        require(!panel.sandbox_gizmo_modal() &&
                    count_of(dolly::EditorAction::SceneSandboxTransform) == 0,
                "Esc did not cancel the Right Alt move");
        // S, travel, Enter: one Scale commit.
        io.AddMousePosEvent(at.x, at.y);
        frame();
        observed_actions.clear();
        key(ImGuiKey_S);
        require(panel.sandbox_gizmo_modal() && panel.sandbox_gizmo_mode() == 2,
                "S did not start a modal Scale");
        io.AddMousePosEvent(marker.x + 120, marker.y + 60);
        frame();
        require(panel.sandbox_gizmo_live(6) > 1.5, "The modal Scale did not follow the pointer");
        key(ImGuiKey_Enter);
        require(!panel.sandbox_gizmo_modal(), "Enter did not confirm the modal Scale");
        require(count_of(dolly::EditorAction::SceneSandboxTransform) == 1,
                "The modal Scale did not commit once");
        for (const auto& event : observed_actions)
            if (event.action == dolly::EditorAction::SceneSandboxTransform)
                require(event.pose[6] > 1.5 && event.pose[0] == 300.0,
                        "The modal Scale committed the wrong pose");
        stub.sequence += 2;
        settle();
        // Escape cancels a modal transform and keeps the drawer open.
        open_stage_tab(10);
        stub.flags |= dolly::scene_sandbox::kHeaderActive;
        settle();
        require(panel.rail_drawers_open() && panel.sandbox_page() == 1,
                "The Escape check could not open the Library");
        io.AddMousePosEvent(at.x, at.y);
        frame();
        observed_actions.clear();
        key(ImGuiKey_G);
        require(panel.sandbox_gizmo_modal(), "G did not start a Move with the drawer open");
        io.AddMousePosEvent(at.x + 30, at.y - 20);
        frame();
        key(ImGuiKey_Escape);
        require(!panel.sandbox_gizmo_modal() && dolly::scene_sandbox_runtime::drag_override_uid == 0,
                "Escape did not cancel the modal Move");
        require(panel.rail_drawers_open(), "Escape on a modal Move closed the drawer");
        require(count_of(dolly::EditorAction::SceneSandboxTransform) == 0,
                "The Escape cancel sent a transform");
        panel.close_rail_drawers();
        stub.flags &= ~dolly::scene_sandbox::kHeaderActive;
        settle();
        // A light has no scale: S is ignored; G still moves it.
        stub.selected = 2;
        stub.sequence += 2;
        settle();
        dolly::VisualizationPoint lamp{};
        require(dolly::project_visualization_point(
                    view, std::array<double, 3>{240, -120, 80}, lamp),
                "The modal light did not project");
        io.AddMousePosEvent(lamp.x + 40, lamp.y + 20);
        frame();
        key(ImGuiKey_S);
        require(!panel.sandbox_gizmo_modal(), "S started a Scale on a light");
        key(ImGuiKey_G);
        require(panel.sandbox_gizmo_modal() && panel.sandbox_gizmo_mode() == 0,
                "G did not move the selected light");
        key(ImGuiKey_Escape);
        require(!panel.sandbox_gizmo_modal(), "Escape did not cancel the light Move");
        // Over chrome (a left-edge Stage rail button) the keys stay Replay's: no transform.
        const ImVec4 rail_btn = panel.rail_drawer_rect(6);
        io.AddMousePosEvent((rail_btn.x + rail_btn.z) * 0.5f, (rail_btn.y + rail_btn.w) * 0.5f);
        frame();
        require(!panel.sandbox_transform_keys_live(),
                "The transform keys stayed claimed over the rail chrome");
        key(ImGuiKey_G);
        require(!panel.sandbox_gizmo_modal(), "G started a transform over the rail chrome");
        stub.selected = 0;
        stub.sequence += 2;
        settle();
        // Ctrl+S saves once per press, even with the key held.
        observed_actions.clear();
        io.AddMousePosEvent(at.x, at.y);
        io.AddKeyEvent(ImGuiMod_Ctrl, true);
        io.AddKeyEvent(ImGuiKey_S, true);
        for (int held = 0; held < 40; ++held)
            frame();
        io.AddKeyEvent(ImGuiKey_S, false);
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
        frame();
        require(count_of(dolly::EditorAction::SaveShot) == 1,
                "Ctrl+S did not save exactly once");
        require(!panel.sandbox_gizmo_modal(), "Ctrl+S started a modal Scale");
        snapshot.busy = true;
        observed_actions.clear();
        io.AddKeyEvent(ImGuiMod_Ctrl, true);
        io.AddKeyEvent(ImGuiKey_S, true);
        frame();
        io.AddKeyEvent(ImGuiKey_S, false);
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
        frame();
        require(count_of(dolly::EditorAction::SaveShot) == 0, "Ctrl+S saved while busy");
        snapshot.busy = false;
        settle();
    }
    // Weather drawer (tab 11) opens cleanly at x = 0 and fits without scrolling at 1080p.
    open_stage_tab(11);
    stub.flags &= ~dolly::scene_sandbox::kHeaderActive;
    settle();
    require(panel.sandbox_page() == 0 && panel.rail_drawers_open(),
            "Weather did not open its Stage drawer");
    require(panel.rail_drawer_rect(11).x == 0, "The left Weather drawer lost its anchor");
    // The folded Lens section keeps the whole Weather page inside 786 px at
    // 1080p, so Stop / restore is always visible without a scroller.
    char weather_fit[160];
    std::snprintf(weather_fit, sizeof(weather_fit),
                  "The Weather page does not fit the drawer without scrolling: body %.0f px",
                  panel.rail_body_height(11));
    require(find("##drawer-scroll") == nullptr, weather_fit);
    std::snprintf(weather_fit, sizeof(weather_fit),
                  "The Weather page body %.0f px exceeds the drawer maximum with the tracks note",
                  panel.rail_body_height(11));
    // Reserve the transient hero-tracks note (~38 px) too, so Stop / restore
    // stays visible in every published state, not just the calm one.
    require(panel.rail_body_height(11) + 38 + 2 * 28 <= 820.f, weather_fit);
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
    snapshot = saved_snapshot;
    observed_actions = saved_actions;
    dolly::scene_sandbox_stub = *saved_stub;
    std::filesystem::remove_all(directory, error);
    std::printf("Scene sandbox rail: left-edge pill/slide-out, 3 pages, calm inspector, "
                "HSV colour, drag fade, live override and closed-drawer picking passed.\n");
}
// Stage 39 Scene gizmo: the selected character's X / Y / Z arrows always move
// it (no G needed, after a modal R, with the drawer tool on Rotate, with a
// neighbour standing on the arrow, and 800 units away), the centre runs the
// drawer tool, and there is no dead ring between the centre and the arrows.
// With `output`, writes near / far WARP captures there.
static void scene_gizmo_regressions(const char* output) {
    namespace ss = dolly::scene_sandbox;
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_actions = observed_actions;
    auto saved_stub = std::make_unique<dolly::SceneSandboxConfig>(dolly::scene_sandbox_stub);
    SetEnvironmentVariableA("DOLLY_UI_LAYOUT_FILE", "none");
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    io.DeltaTime = 1.f / 60;
    io.IniFilename = nullptr;
    dolly::OverlayPanel panel;
    panel.style_panel();
    panel.load_panel_fonts(1.5f);
    panel.set_rail_mode(1, false);
    io.Fonts->Build();
    const float s = dolly::rail_layout_scale(io.DisplaySize);
    snapshot = {};
    snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused = true;
    snapshot.manual_active = true;
    snapshot.owner = dolly::EditorOwner::Panel;
    snapshot.camera_count = 2;
    snapshot.horizontal_fov = 90;
    snapshot.duration = 3;
    snapshot.speed = 400;
    snapshot.pose = {0, 0, 140, 8, 0, 0, 1.0};
    auto& sb = dolly::scene_sandbox_stub;
    std::memset(&sb, 0, sizeof(sb));
    sb.sequence = 4;
    sb.flags = ss::kHeaderActive;
    sb.count = 2;
    sb.selected = 0;
    // Haze 400 units ahead; Ivy 20 units to her left, on Haze's Y arrow.
    for (unsigned index = 0; index < 2; ++index) {
        auto& hero = sb.items[index];
        hero.uid = index + 1;
        hero.flags = ss::kRowVisible | ss::kRowShadows | ss::kRowRig;
        hero.library_index = ss::kStockPropIndex;
        hero.scale = 1.0f;
        hero.position[0] = 400.0f;
        hero.position[1] = index ? 20.0f : 0.0f;
        hero.position[2] = 40.0f;
        std::snprintf(hero.name, sizeof(hero.name), "%s", index ? "Ivy" : "Haze");
        std::snprintf(hero.model, sizeof(hero.model), "models/heroes_staging/%s/%s.vmdl",
                      index ? "ivy" : "haze", index ? "ivy" : "haze");
        std::snprintf(hero.wire_model, sizeof(hero.wire_model), "%s_c", hero.model);
    }
    ImTextureID background = 0;
    bool backend = false;
    auto frame = [&] {
        if (backend)
            ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        panel.draw_sandbox_scene(snapshot);
        panel.draw_rail(snapshot, background);
        ImGui::Render();
    };
    auto settle = [&](int count) {
        for (int index = 0; index < count; ++index)
            frame();
    };
    auto view_now = [&] {
        dolly::VisualizationView view{};
        view.pose = snapshot.pose;
        view.horizontal_fov = snapshot.horizontal_fov;
        view.width = 1920;
        view.height = 1080;
        view.near_plane = 1;
        return view;
    };
    auto screen_of = [&](double x, double y, double z) {
        dolly::VisualizationPoint point{};
        require(dolly::project_visualization_point(view_now(), std::array<double, 3>{x, y, z},
                                                   point),
                "Scene gizmo: a test point did not project");
        return ImVec2(point.x, point.y);
    };
    // The selected hero's marker (its published or held pose).
    auto marker = [&] {
        const auto& hero = sb.items[sb.selected];
        if (panel.sandbox_override_active())
            return screen_of(panel.sandbox_gizmo_live(0), panel.sandbox_gizmo_live(1),
                             panel.sandbox_gizmo_live(2));
        return screen_of(hero.position[0], hero.position[1], hero.position[2]);
    };
    auto tip = [&](unsigned axis) {
        const ImVec4 t = panel.sandbox_axis_tip(axis);
        require(t.w == 1.0f, "Scene gizmo: an arrow is not on screen");
        return ImVec2(t.x, t.y);
    };
    auto transform_of = [&](double* pose) {
        bool seen = false;
        for (const auto& event : observed_actions)
            if (event.action == dolly::EditorAction::SceneSandboxTransform && event.value == 0) {
                seen = true;
                for (int i = 0; i < 7; ++i)
                    pose[i] = event.pose[i];
            }
        return seen;
    };
    // Publish the held pose so the next gesture starts from the published row.
    auto publish_held = [&] {
        double pose[7]{};
        if (!transform_of(pose))
            return;
        auto& hero = sb.items[sb.selected];
        for (int i = 0; i < 3; ++i) {
            hero.position[i] = float(pose[i]);
            hero.angles[i] = float(pose[3 + i]);
        }
        hero.scale = float(pose[6]);
        sb.sequence += 2;
        settle(40);
    };
    // Press `frac` of the way along `axis`, drag by (dx, dy) in four steps,
    // release; true when the press held that axis as a Move.
    auto drag_axis = [&](unsigned axis, float frac, ImVec2 by) {
        io.AddMousePosEvent(-100, -100);
        settle(4);
        const ImVec2 from = marker(), to = tip(axis);
        const ImVec2 at(from.x + (to.x - from.x) * frac, from.y + (to.y - from.y) * frac);
        io.AddMousePosEvent(at.x, at.y);
        settle(2);
        const bool hovered = panel.sandbox_hover_axis() == int(axis);
        observed_actions.clear();
        io.AddMouseButtonEvent(0, true);
        frame();
        const bool held = panel.sandbox_gizmo_active() && panel.sandbox_gizmo_axis() == int(axis) &&
                          panel.sandbox_gizmo_mode() == 0;
        for (int step = 1; step <= 4; ++step) {
            io.AddMousePosEvent(at.x + by.x * float(step) / 4.0f, at.y + by.y * float(step) / 4.0f);
            frame();
        }
        io.AddMouseButtonEvent(0, false);
        frame();
        return hovered && held;
    };
    auto key = [&](ImGuiKey which) {
        io.AddKeyEvent(which, true);
        frame();
        io.AddKeyEvent(which, false);
        frame();
    };
    settle(30);
    require(panel.sandbox_selection() == 0 && panel.sandbox_tool() == 0,
            "Scene gizmo: Haze is not selected with the Move tool");

    // Arrow length on screen: about 64 design px at 400 units.
    auto arrow_px = [&](unsigned axis) {
        const ImVec2 from = marker(), to = tip(axis);
        return std::sqrt((to.x - from.x) * (to.x - from.x) + (to.y - from.y) * (to.y - from.y));
    };
    require(arrow_px(1) >= 54.0f * s && arrow_px(1) <= 76.0f * s && arrow_px(2) >= 50.0f * s,
            "Scene gizmo: the arrows are not about 64 px long at 400 units");

    // 1. Freshly selected: the Z arrow drags Haze up at once, no G.
    require(drag_axis(2, .7f, ImVec2(0, -50)), "Scene gizmo: the fresh Z arrow did not grab");
    double pose[7]{};
    require(transform_of(pose) && pose[2] > 45.0 && std::abs(pose[0] - 400.0) < 1e-3 &&
                std::abs(pose[1]) < 1e-3 && panel.sandbox_selection() == 0,
            "Scene gizmo: the fresh Z arrow did not move Haze up along Z");
    publish_held();

    // 2. No dead ring: just past the 13 px centre the arrow owns the press.
    {
        io.AddMousePosEvent(-100, -100);
        settle(4);
        const ImVec2 from = marker(), to = tip(1);
        const float length = arrow_px(1);
        const float along = 13.5f * s / length;
        io.AddMousePosEvent(from.x + (to.x - from.x) * along, from.y + (to.y - from.y) * along);
        settle(2);
        require(panel.sandbox_hover_axis() == 1, "Scene gizmo: a dead ring past the centre");
        io.AddMousePosEvent(from.x + 12.0f * s, from.y);
        settle(2);
        require(panel.sandbox_hover_axis() < 0, "Scene gizmo: an arrow stole the centre handle");
    }

    // 3. After a modal R (cancelled, then confirmed), the arrows still move.
    {
        const ImVec2 m = marker();
        io.AddMousePosEvent(m.x + 90.0f, m.y + 40.0f);
        settle(2);
        key(ImGuiKey_R);
        require(panel.sandbox_gizmo_modal() && panel.sandbox_gizmo_mode() == 1,
                "Scene gizmo: R did not start a modal Rotate");
        key(ImGuiKey_Escape);
        require(!panel.sandbox_gizmo_modal() && panel.sandbox_tool() == 0,
                "Scene gizmo: Esc did not end the modal Rotate or it changed the tool");
        require(drag_axis(1, .6f, ImVec2(-40, 0)),
                "Scene gizmo: the Y arrow did not grab after a cancelled R");
        require(transform_of(pose) && pose[1] > 5.0 && std::abs(pose[0] - 400.0) < 1e-3,
                "Scene gizmo: the Y arrow did not move Haze after a cancelled R");
        publish_held();
        io.AddMousePosEvent(m.x + 90.0f, m.y + 40.0f);
        settle(2);
        key(ImGuiKey_R);
        io.AddMousePosEvent(m.x + 40.0f, m.y + 100.0f);
        frame();
        observed_actions.clear();
        key(ImGuiKey_Enter);
        require(!panel.sandbox_gizmo_modal() && transform_of(pose) && panel.sandbox_tool() == 0,
                "Scene gizmo: Enter did not confirm the modal Rotate");
        publish_held();
        require(drag_axis(2, .7f, ImVec2(0, -30)),
                "Scene gizmo: the Z arrow did not grab after a confirmed R");
        const double z0 = sb.items[0].position[2];
        require(transform_of(pose) && pose[2] > z0 + 3.0,
                "Scene gizmo: the Z arrow did not move Haze after a confirmed R");
        publish_held();
    }

    // 4. Drawer tool Rotate / Scale: arrows still Move, the centre runs the tool.
    for (int tool : {1, 2}) {
        panel.set_sandbox_tool(tool);
        settle(2);
        const double y0 = sb.items[0].position[1];
        require(drag_axis(1, .7f, ImVec2(-30, 0)),
                "Scene gizmo: an arrow is dead under the Rotate / Scale tool");
        require(transform_of(pose) && pose[1] > y0 + 3.0,
                "Scene gizmo: an arrow under the Rotate / Scale tool did not move Haze");
        publish_held();
        io.AddMousePosEvent(-100, -100);
        settle(4);
        const ImVec2 m = marker();
        io.AddMousePosEvent(m.x + 3.0f * s, m.y);
        settle(2);
        io.AddMouseButtonEvent(0, true);
        frame();
        require(panel.sandbox_gizmo_active() && panel.sandbox_gizmo_mode() == tool &&
                    panel.sandbox_gizmo_axis() == -1,
                "Scene gizmo: the centre handle did not run the drawer tool");
        key(ImGuiKey_Escape);
        io.AddMouseButtonEvent(0, false);
        settle(4);
        require(!panel.sandbox_gizmo_active(), "Scene gizmo: Esc left the centre gesture live");
    }
    panel.set_sandbox_tool(0);
    settle(2);
    // 4b. A held Move drag: Ctrl is the fine pace (never the surface) and
    // Left Alt asks for the surface snap; Esc restores and sends nothing.
    {
        io.AddMousePosEvent(-100, -100);
        settle(4);
        const ImVec2 m = marker();
        io.AddMousePosEvent(m.x + 3.0f * s, m.y);
        settle(2);
        io.AddMouseButtonEvent(0, true);
        frame();
        require(panel.sandbox_gizmo_active() && panel.sandbox_gizmo_mode() == 0,
                "Scene gizmo: the centre handle did not start a held Move");
        io.AddKeyEvent(ImGuiKey_LeftCtrl, true);
        io.AddKeyEvent(ImGuiMod_Ctrl, true);
        io.AddMousePosEvent(m.x + 13.0f * s, m.y + 4.0f * s);
        frame();
        require((panel.sandbox_gizmo_mods() & 1u) != 0 && !panel.sandbox_gizmo_surface() &&
                    !dolly::weather_runtime::surface_snapshot_pending(),
                "Scene gizmo: Ctrl during a held Move was not the fine pace");
        io.AddKeyEvent(ImGuiKey_LeftCtrl, false);
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
        io.AddKeyEvent(ImGuiKey_LeftAlt, true);
        io.AddKeyEvent(ImGuiMod_Alt, true);
        io.AddMousePosEvent(m.x + 20.0f * s, m.y + 8.0f * s);
        frame();
        require((panel.sandbox_gizmo_mods() & 5u) == 0 &&
                    (dolly::weather_runtime::surface_snapshot_pending() ||
                     panel.sandbox_gizmo_surface()),
                "Scene gizmo: Left Alt during a held Move did not snap to the surface");
        key(ImGuiKey_Escape);
        io.AddKeyEvent(ImGuiKey_LeftAlt, false);
        io.AddKeyEvent(ImGuiMod_Alt, false);
        io.AddMouseButtonEvent(0, false);
        settle(4);
        require(!panel.sandbox_gizmo_active() && !dolly::weather_runtime::surface_snapshot_pending(),
                "Scene gizmo: Esc left the Left Alt surface move live");
    }

    // 5. Ivy stands on Haze's Y arrow: the arrow still moves Haze.
    {
        for (int i = 0; i < 3; ++i)
            sb.items[1].position[i] = sb.items[0].position[i];
        sb.items[1].position[1] += 20.0f;
        sb.sequence += 2;
        settle(10);
        const ImVec2 ivy = screen_of(sb.items[1].position[0], sb.items[1].position[1],
                                     sb.items[1].position[2]);
        const ImVec2 from = marker(), to = tip(1);
        const float t = ((ivy.x - from.x) * (to.x - from.x) + (ivy.y - from.y) * (to.y - from.y)) /
                        ((to.x - from.x) * (to.x - from.x) + (to.y - from.y) * (to.y - from.y));
        require(t > .15f && t < 1.1f, "Scene gizmo: Ivy is not on Haze's Y arrow");
        const float frac = std::clamp(t - .12f, .3f, .95f);
        const ImVec2 at(from.x + (to.x - from.x) * frac, from.y + (to.y - from.y) * frac);
        require(std::hypot(at.x - ivy.x, at.y - ivy.y) <= 28.0f * s,
                "Scene gizmo: the press is not inside Ivy's marker pick");
        const double y0 = sb.items[0].position[1];
        require(drag_axis(1, frac, ImVec2(-30, 0)),
                "Scene gizmo: Ivy's marker suppressed Haze's Y arrow");
        require(panel.sandbox_selection() == 0 && transform_of(pose) && pose[1] > y0 + 3.0,
                "Scene gizmo: the Y arrow selected Ivy instead of moving Haze");
        publish_held();
        // Off Haze's handles, Ivy's marker still selects her.
        io.AddMousePosEvent(-100, -100);
        settle(4);
        const ImVec2 ivy_now = screen_of(sb.items[1].position[0], sb.items[1].position[1],
                                         sb.items[1].position[2]);
        const ImVec2 below(ivy_now.x, ivy_now.y + 16.0f * s);
        io.AddMousePosEvent(below.x, below.y);
        settle(2);
        require(panel.sandbox_hover_axis() < 0,
                "Scene gizmo: the Ivy check point is on a Haze arrow");
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        settle(2);
        require(panel.sandbox_selection() == 1, "Scene gizmo: Ivy's marker no longer selects");
        sb.selected = 1;
        sb.items[1].position[1] += 60.0f;  // Ivy steps clear of Haze again
        sb.sequence += 2;
        settle(40);
        const ImVec2 haze = screen_of(sb.items[0].position[0], sb.items[0].position[1],
                                      sb.items[0].position[2]);
        io.AddMousePosEvent(haze.x, haze.y);
        settle(2);
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        settle(2);
        require(panel.sandbox_selection() == 0, "Scene gizmo: Haze could not be reselected");
        sb.selected = 0;
        sb.sequence += 2;
        settle(40);
    }

    // Captures: near, the Z arrow hovered.
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    ID3D11Texture2D* target = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    D3D11_TEXTURE2D_DESC desc{};
    if (output) {
        D3D_FEATURE_LEVEL level{};
        require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                            D3D11_SDK_VERSION, &device, &level, &context)),
                "Scene gizmo capture WARP device failed");
        require(ImGui_ImplDX11_Init(device, context), "Scene gizmo capture renderer failed");
        ImGui_ImplDX11_NewFrame();
        background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(device));
        desc.Width = 1920;
        desc.Height = 1080;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)) &&
                    SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &rtv)),
                "Scene gizmo capture target failed");
        backend = true;
        std::error_code error;
        std::filesystem::create_directories(output, error);
    }
    auto capture = [&](const char* name) {
        if (!device)
            return;
        frame();
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        panel.draw_sandbox_scene(snapshot);
        panel.draw_rail(snapshot, background);
        ImGui::Render();
        const float clear[] = {.08f, .09f, .1f, 1};
        context->ClearRenderTargetView(rtv, clear);
        context->OMSetRenderTargets(1, &rtv, nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        D3D11_TEXTURE2D_DESC staging = desc;
        staging.BindFlags = 0;
        staging.Usage = D3D11_USAGE_STAGING;
        staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* readback = nullptr;
        require(SUCCEEDED(device->CreateTexture2D(&staging, nullptr, &readback)),
                "Scene gizmo capture readback failed");
        context->CopyResource(readback, target);
        D3D11_MAPPED_SUBRESOURCE pixels{};
        require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &pixels)),
                "Scene gizmo capture map failed");
        std::ofstream file(std::filesystem::path(output) / (std::string(name) + ".ppm"),
                           std::ios::binary);
        file << "P6\n" << 1920u << " " << 1080u << "\n255\n";
        for (unsigned y = 0; y < 1080; ++y)
            for (unsigned x = 0; x < 1920; ++x)
                file.write(static_cast<const char*>(pixels.pData) + y * pixels.RowPitch + x * 4,
                           3);
        context->Unmap(readback, 0);
        readback->Release();
    };
    auto hover_tip = [&](unsigned axis) {
        io.AddMousePosEvent(-100, -100);
        settle(3);
        const ImVec2 from = marker(), to = tip(axis);
        io.AddMousePosEvent(from.x + (to.x - from.x) * .7f, from.y + (to.y - from.y) * .7f);
        settle(3);
    };
    hover_tip(2);
    capture("stage39_gizmo_character_near_warp");

    // 6. 800 units away the arrows keep a comfortable span and still drag.
    {
        const auto& hero = sb.items[0];
        snapshot.pose = {double(hero.position[0]) - 800.0, double(hero.position[1]),
                         double(hero.position[2]) + 100.0, 7, 0, 0, 1.0};
        settle(10);
        // Default constant-screen-space is OFF, so at 800 units arrows scale
        // naturally in 3D perspective while staying legible and draggable.
        require(arrow_px(1) >= 24.0f * s && arrow_px(1) <= 76.0f * s &&
                    arrow_px(2) >= 24.0f * s,
                "Scene gizmo: the arrows disappeared at 800 units");
        hover_tip(1);
        capture("stage39_gizmo_character_far_warp");
        const double z0 = hero.position[2];
        require(drag_axis(2, .75f, ImVec2(0, -40)),
                "Scene gizmo: the far Z arrow did not grab");
        require(transform_of(pose) && pose[2] > z0 + 10.0,
                "Scene gizmo: the far Z arrow did not move Haze");
        publish_held();
        // The world length grows with distance, inside its clamp.
        const double origin[3]{0, 0, 0};
        dolly::VisualizationView v = view_now();
        v.pose = {-400, 0, 0, 0, 0, 0, 1};
        const double near_len = dolly::gizmo_axis_world_length(v, origin, 1.0f);
        v.pose = {-800, 0, 0, 0, 0, 0, 1};
        const double far_len = dolly::gizmo_axis_world_length(v, origin, 1.0f);
        v.pose = {-1, 0, 0, 0, 0, 0, 1};
        const double touch_len = dolly::gizmo_axis_world_length(v, origin, 1.0f);
        require(std::abs(far_len - 2.0 * near_len) < 1e-6 && std::abs(near_len - 64.0 * 400.0 / 960.0) < 1e-6 &&
                    touch_len == 8.0,
                "Scene gizmo: the arrow world length does not follow the camera distance");
    }
    if (rtv)
        rtv->Release();
    if (target)
        target->Release();
    if (device) {
        ImGui_ImplDX11_Shutdown();
        context->Release();
        device->Release();
    }
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
    snapshot = saved_snapshot;
    observed_actions = saved_actions;
    dolly::scene_sandbox_stub = *saved_stub;
    std::printf("Scene gizmo: always-live X / Y / Z arrows (fresh, after modal R, Rotate / Scale "
                "tool, neighbour on the arrow, 800 units), centre runs the tool, no dead ring "
                "passed.\n");
}
// Fresh WARP captures of the left-edge Scene slide-out for visual review:
// the closed pill, Library, Scene with its 3D gizmo, the HSV popover, Weather
// and a mid-drag fade with the drop reticle at full opacity.
using SandboxRow = std::remove_reference_t<decltype(dolly::scene_sandbox_stub.items[0])>;

// A placed Haze for the rig captures: 24 control bones in an idle-ish stance
// around `hero.position`, the Idle preset and a few edits (head yaw, left arm).
static std::shared_ptr<dolly::scene_sandbox_runtime::RigInfo> install_haze_rig(
    const SandboxRow& hero) {
    auto info = std::make_shared<dolly::scene_sandbox_runtime::RigInfo>();
    info->uid = hero.uid;
    const char* bones[]{"root",       "pelvis",      "spine_0",     "spine_1",
                        "spine_2",    "spine_3",     "neck_0",      "head",
                        "clavicle_L", "arm_upper_L", "arm_lower_L", "hand_L",
                        "clavicle_R", "arm_upper_R", "arm_lower_R", "hand_R",
                        "leg_upper_L", "leg_lower_L", "ankle_L",    "ball_L",
                        "leg_upper_R", "leg_lower_R", "ankle_R",    "ball_R"};
    const std::int16_t parents[]{-1, 0, 1, 2, 3, 4, 5, 6, 5, 8, 9, 10,
                                 5, 12, 13, 14, 1, 16, 17, 18, 1, 20, 21, 22};
    // A small idle-ish stance in hero space (+X forward, +Y left, +Z up);
    // the hero is yawed 180 degrees to face the camera.
    const float stance[][3]{{0, 0, 0},      {0, 0, 40},    {0, 0, 46},    {0, 0, 52},
                            {0, 0, 57},     {0, 0, 62},    {0, 0, 67},    {0, 0, 73},
                            {0, 4, 64},     {0, 9, 63},    {1, 13, 50},   {3, 16, 38},
                            {0, -4, 64},    {0, -9, 63},   {1, -13, 50},  {3, -16, 38},
                            {0, 5, 39},     {1, 6, 21},    {0, 6, 4},     {4, 2, 0.5f},
                            {0, -5, 39},    {1, -6, 21},   {0, -6, 4},    {4, -2, 0.5f}};
    static_assert(std::size(stance) == std::size(bones), "One stance point per bone");
    for (std::size_t bone = 0; bone < std::size(bones); ++bone) {
        info->names.emplace_back(bones[bone]);
        info->classes.push_back(dolly::rig::classify_name(bones[bone]));
        info->parents.push_back(parents[bone]);
        info->world_origins.insert(info->world_origins.end(),
                                   {hero.position[0] - stance[bone][0],
                                    hero.position[1] - stance[bone][1],
                                    hero.position[2] + stance[bone][2]});
    }
    // classify_name alone cannot see that ball/ankle bones sit under a leg
    // chain the way classify() does; the drawer only needs the regions.
    info->control_mask = (1u << dolly::rig::kControlCount) - 1;
    info->idle_available = true;
    info->preset = dolly::rig::Preset::Idle;
    dolly::scene_sandbox_runtime::rig_info_stub = info;
    auto poses = std::make_shared<dolly::rig::PoseConfig>();
    dolly::rig::PoseEntry entry;
    entry.uid = hero.uid;
    entry.pose.set_control(dolly::rig::Control::HeadYaw, 30.0f);
    entry.pose.set_control(dolly::rig::Control::ArmRaiseL, 75.0f);
    entry.pose.set_control(dolly::rig::Control::ElbowL, 45.0f);
    entry.pose.set_bone(dolly::rig::bone_key("neck_0"), {10.0f, 0.0f, 0.0f});
    entry.pose.preset = dolly::rig::Preset::Idle;
    poses->entries.push_back(std::move(entry));
    dolly::rig_pose_stub = poses;
    return info;
}

static void rail_left_captures(const char* output) {
    if (!output)
        return;
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    auto saved_stub = std::make_unique<dolly::SceneSandboxConfig>(dolly::scene_sandbox_stub);
    std::error_code error;
    const auto directory = std::filesystem::path(output);
    std::filesystem::create_directories(directory, error);
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    io.DeltaTime = 1.f / 60;
    io.IniFilename = nullptr;
    dolly::OverlayPanel panel;
    panel.style_panel();
    panel.load_panel_fonts(1.5f);
    panel.set_rail_mode(1, false);
    io.Fonts->Build();
    snapshot = {};
    snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused = true;
    snapshot.manual_active = true;
    snapshot.owner = dolly::EditorOwner::Panel;
    snapshot.camera_count = 4;
    snapshot.horizontal_fov = 90;
    snapshot.duration = 8;
    snapshot.speed = 400;
    snapshot.pose = {-180, 0, 110, 10, 0, 0, 1.0};
    std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Ready.");
    auto& sb = dolly::scene_sandbox_stub;
    std::memset(&sb, 0, sizeof(sb));
    sb.sequence = 8;
    sb.flags = dolly::scene_sandbox::kHeaderActive | dolly::scene_sandbox::kHeaderThumbs;
    sb.count = 4;
    sb.selected = 1;
    if (const char* local = std::getenv("LOCALAPPDATA")) {
        std::snprintf(sb.cache_dir.data(), sb.cache_dir.size(),
                      "%s\\DeadlockDolly\\cache\\scene_sandbox", local);
    }
    for (unsigned idx = 0; idx < 4; ++idx) {
        auto& it = sb.items[idx];
        it.uid = idx + 1;
        it.flags = dolly::scene_sandbox::kRowVisible | dolly::scene_sandbox::kRowShadows;
        if (idx == 0) {
            it.library_index = dolly::scene_sandbox::kStockPropIndex;
            it.position[0] = 170.0f;
            it.position[1] = -210.0f;
            it.position[2] = 35.0f;
            it.scale = 1.25f;
            it.angles[1] = 45.0f;
            std::snprintf(it.name, sizeof(it.name), "Citi Crate 01");
            std::snprintf(it.model, sizeof(it.model),
                          "models/props_street/citi_crate_01.vmdl");
            std::snprintf(it.wire_model, sizeof(it.wire_model),
                          "models/props_street/citi_crate_01.vmdl_c");
        } else {
            it.flags |= dolly::scene_sandbox::kRowLight;
            it.library_index = dolly::scene_sandbox::kFirstLightIndex + idx;
            it.light_type = idx == 1 ? 1u : (idx == 2 ? 0u : 4u);
            it.is_light = true;
            it.scale = 1.0f;
            if (idx == 1) {
                it.position[0] = 220.0f;
                it.position[1] = -150.0f;
                it.position[2] = 140.0f;
                it.angles[0] = 28.0f;
                it.angles[1] = 200.0f;
            } else if (idx == 2) {
                it.position[0] = 300.0f;
                it.position[1] = -280.0f;
                it.position[2] = 70.0f;
            } else {
                it.position[0] = 260.0f;
                it.position[1] = -90.0f;
                it.position[2] = 180.0f;
                it.angles[0] = 35.0f;
                it.angles[1] = 225.0f;
            }
            it.color[0] = 1.0f;
            it.color[1] = 0.85f;
            it.color[2] = 0.65f;
            it.intensity = 6.5f;
            it.radius = 220.0f;
            it.inner_cone = 22.0f;
            it.outer_cone = 42.0f;
            std::snprintf(it.name, sizeof(it.name),
                          idx == 1 ? "Key Spot" : (idx == 2 ? "Warm Fill" : "Rim Barn"));
        }
    }
    ImTextureID background = 0;
    bool backend = false;
    auto frame = [&] {
        if (backend)
            ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        panel.draw_sandbox_scene(snapshot);
        panel.draw_rail(snapshot, background);
        ImGui::Render();
    };
    auto settle = [&](int count) {
        for (int index = 0; index < count; ++index)
            frame();
    };
    auto find = [&](const char* part) -> ImGuiWindow* {
        for (auto* window : ctx->Windows)
            if (window->Active && std::strstr(window->Name, part))
                return window;
        return nullptr;
    };
    auto drawer = [&]() -> ImGuiWindow* {
        if (auto* child = find("##drawer-scroll"))
            return child;
        return find(panel.rail_rig_drawer_open() ? "##rail-tab7" : "##rail-tab6");
    };
    settle(20);

    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    D3D_FEATURE_LEVEL level{};
    require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, &level, &context)),
            "Left rail capture WARP device failed");
    require(ImGui_ImplDX11_Init(device, context), "Left rail capture renderer failed");
    ImGui_ImplDX11_NewFrame();
    background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(device));
    require(background != 0, "Left rail capture background missing");
    dolly::sandbox_catalog::textures::attach(device);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 1920;
    desc.Height = 1080;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D* target = nullptr;
    ID3D11RenderTargetView* view = nullptr;
    require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)),
            "Left rail capture target failed");
    require(SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
            "Left rail capture view failed");
    backend = true;

    auto capture = [&](const char* name) {
        // Warm one frame so ##sandbox-scene is past ImGui's appearing frame,
        // then draw and read the real WARP target back.
        frame();
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        panel.draw_sandbox_scene(snapshot);
        panel.draw_rail(snapshot, background);
        ImGui::Render();
        const float clear[] = {.08f, .09f, .1f, 1};
        context->ClearRenderTargetView(view, clear);
        context->OMSetRenderTargets(1, &view, nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        D3D11_TEXTURE2D_DESC staging = desc;
        staging.BindFlags = 0;
        staging.Usage = D3D11_USAGE_STAGING;
        staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* readback = nullptr;
        require(SUCCEEDED(device->CreateTexture2D(&staging, nullptr, &readback)),
                "Left rail capture readback failed");
        context->CopyResource(readback, target);
        D3D11_MAPPED_SUBRESOURCE pixels{};
        require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &pixels)),
                "Left rail capture map failed");
        std::ofstream file(directory / (std::string(name) + ".ppm"), std::ios::binary);
        file << "P6\n" << 1920u << " " << 1080u << "\n255\n";
        for (unsigned y = 0; y < 1080; ++y)
            for (unsigned x = 0; x < 1920; ++x)
                file.write(static_cast<const char*>(pixels.pData) + y * pixels.RowPitch + x * 4,
                           3);
        context->Unmap(readback, 0);
        readback->Release();
        std::printf("Left rail capture: %s\n", (directory / (std::string(name) + ".ppm")).u8string().c_str());
    };
    auto open_scene = [&] {
        panel.close_rail_drawers();
        settle(40);
        auto* pill = find("##rail-tab6");
        require(pill != nullptr, "Left rail capture pill missing");
        ctx->NavNextActivateId = pill->GetID("##rail-button");
        frame();
        settle(40);
    };

    // 1. Closed stacked pill, flush on the left edge.
    capture("left_closed");
    // 2. Library: real 3D thumbnails, one-row search and category.
    open_scene();
    ctx->NavNextActivateId = drawer()->GetID("Library##scene-page");
    frame();
    settle(40);
    capture("left_library");
    // 2a. The category dropdown applies its pick: Characters narrows the grid
    //     to a subset of All (the real catalog may be absent on CI).
    {
        namespace sc = dolly::sandbox_catalog;
        const std::size_t all = panel.sandbox_visible_count();
        pick_sandbox_filter(ctx, drawer(), int(sc::Filter::Characters), frame);
        require(panel.sandbox_filter() == unsigned(sc::Filter::Characters),
                "Left rail capture: picking Characters did not change the category");
        require(panel.sandbox_visible_count() <= all &&
                    (all == 0 || panel.sandbox_visible_count() < all),
                "Left rail capture: the Characters category did not filter the grid");
        settle(10);
        capture("left_library_characters");
        pick_sandbox_filter(ctx, drawer(), int(sc::Filter::All), frame);
        require(panel.sandbox_filter() == unsigned(sc::Filter::All) &&
                    panel.sandbox_visible_count() == all,
                "Left rail capture: picking All did not restore the grid");
        settle(10);
    }
    // 3. Scene: selected light with its 3D gizmo and light helper.
    sb.selected = 1;
    sb.sequence = 12;
    ctx->NavNextActivateId = drawer()->GetID("Scene (4)##scene-page");
    frame();
    settle(40);
    capture("left_scene");
    // 3a. Stage 37: the selected spot at 40 % softness, the drawer scrolled
    //     so the Softness slider and its key diamond are in view.
    {
        sb.items[1].softness = 0.4f;
        sb.sequence += 2;
        settle(4);
        auto* body = drawer();
        require(body != nullptr, "Left rail capture: Scene drawer missing");
        const ImVec4 diamond = panel.sandbox_key_rect(3);
        require(diamond.z > diamond.x, "Left rail capture: the Softness key diamond is missing");
        if (diamond.w > body->InnerRect.Max.y - 40.0f) {
            ImGui::SetScrollY(body, body->Scroll.y + diamond.w - body->InnerRect.Max.y + 120.0f);
            settle(4);
        }
        dolly::rail_fields::ReadoutRects softness{};
        require(dolly::rail_fields::FindReadout("Softness###sandbox-softness", &softness),
                "Left rail capture: Softness readout missing");
        const ImVec2 at = softness.value.GetCenter();
        io.AddMousePosEvent(at.x, at.y);
        settle(30);
        capture("left_scene_light_softness");
        io.AddMousePosEvent(-100, -100);
        ImGui::SetScrollY(drawer(), 0.0f);
        sb.items[1].softness = 0.0f;
        sb.sequence += 2;
        settle(4);
    }
    // 3c. Stage 38: Blender-style modal transforms on the selected crate,
    //     G then X (red X guide through the start pose, HUD pill under the
    //     top rail), then R then Z (blue Z guide). Escape cancels each.
    {
        sb.selected = 0;
        sb.sequence += 2;
        settle(6);
        dolly::VisualizationView mview{};
        mview.pose = snapshot.pose;
        mview.horizontal_fov = snapshot.horizontal_fov;
        mview.width = 1920;
        mview.height = 1080;
        mview.near_plane = 1;
        dolly::VisualizationPoint crate{};
        require(dolly::project_visualization_point(
                    mview,
                    std::array<double, 3>{sb.items[0].position[0], sb.items[0].position[1],
                                          sb.items[0].position[2]},
                    crate) &&
                    crate.x > 500,
                "Left rail capture: the modal crate is not on the free stage");
        auto tap = [&](ImGuiKey key) {
            io.AddKeyEvent(key, true);
            frame();
            io.AddKeyEvent(key, false);
            frame();
        };
        io.AddMousePosEvent(crate.x + 60, crate.y + 30);
        settle(4);
        tap(ImGuiKey_G);
        require(panel.sandbox_gizmo_modal(), "Left rail capture: G did not start a modal Move");
        io.AddMousePosEvent(crate.x + 190, crate.y + 70);
        frame();
        tap(ImGuiKey_X);
        settle(2);
        require(panel.sandbox_gizmo_axis() == 0, "Left rail capture: X did not lock");
        capture("stage38_modal_move_x");
        tap(ImGuiKey_Escape);
        settle(10);
        io.AddMousePosEvent(crate.x + 60, crate.y + 30);
        settle(2);
        tap(ImGuiKey_R);
        tap(ImGuiKey_Z);
        io.AddMousePosEvent(crate.x + 10, crate.y + 80);
        frame();
        io.AddMousePosEvent(crate.x - 60, crate.y + 40);
        settle(2);
        require(panel.sandbox_gizmo_modal() && panel.sandbox_gizmo_axis() == 2,
                "Left rail capture: R then Z did not lock the Rotate");
        capture("stage38_modal_rotate_z");
        tap(ImGuiKey_Escape);
        // Back to the Move tool (a cancelled G) for the captures that follow.
        io.AddMousePosEvent(crate.x + 60, crate.y + 30);
        settle(2);
        tap(ImGuiKey_G);
        tap(ImGuiKey_Escape);
        io.AddMousePosEvent(-100, -100);
        sb.selected = 1;
        sb.sequence += 2;
        settle(10);
        require(!panel.sandbox_gizmo_modal(), "Left rail capture: the modal Rotate stayed live");
    }
    // 3b. A slider value: the hover pill, then the inline entry typing over it.
    {
        dolly::rail_fields::ReadoutRects intensity{};
        require(dolly::rail_fields::FindReadout("Intensity###sandbox-intensity", &intensity),
                "Left rail capture: Intensity readout missing");
        const ImVec2 at = intensity.value.GetCenter();
        io.AddMousePosEvent(at.x, at.y);
        settle(4);
        capture("left_scene_value_hover");
        // Press and drag the number right: it scrubs (mid-drag proof), never types.
        io.AddMouseButtonEvent(0, true);
        frame();
        for (int step = 1; step <= 6; ++step) {
            io.AddMousePosEvent(at.x + 8.0f * float(step), at.y);
            frame();
        }
        require(ctx->TempInputId == 0 || ctx->TempInputId != ctx->ActiveId,
                "Left rail capture: dragging the Intensity value opened typing");
        capture("stage39_slider_scrub_drag_warp");
        io.AddMouseButtonEvent(0, false);
        frame();
        io.AddMousePosEvent(at.x, at.y);
        settle(30);
        // A single click never types; a double-click does.
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        require(ctx->TempInputId == 0 || ctx->TempInputId != ctx->ActiveId,
                "Left rail capture: a single click on the Intensity value opened typing");
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        settle(3);
        require(ctx->ActiveId != 0 && ctx->TempInputId == ctx->ActiveId,
                "Left rail capture: double-clicking the Intensity value did not open typing");
        capture("left_scene_value_typing");
        capture("stage39_slider_double_click_typing_warp");
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Escape, false);
        io.AddMousePosEvent(-100, -100);
        settle(4);
    }
    // 3d. Stage 43: the Temp kelvin slider under the Colour row, hovered so
    //     its readout and tooltip read in the capture.
    {
        dolly::rail_fields::ReadoutRects temp{};
        require(dolly::rail_fields::FindReadout("Temp###sandbox-kelvin", &temp),
                "Left rail capture: Temp readout missing");
        const ImVec2 at = temp.value.GetCenter();
        io.AddMousePosEvent(at.x, at.y);
        settle(40);
        capture("light_kelvin_temp");
        io.AddMousePosEvent(-100, -100);
        settle(4);
    }
    // 4. The compact HSV colour popover over the Colour row.
    ctx->NavNextActivateId = drawer()->GetID("##sandbox-color-swatch");
    frame();
    settle(6);
    capture("left_scene_hsv");
    // Close the popover, then show Weather inside the 444 px drawer.
    io.AddMousePosEvent(20, 20);
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    settle(6);
    sb.flags &= ~dolly::scene_sandbox::kHeaderActive;
    ctx->NavNextActivateId = drawer()->GetID("Weather##scene-page");
    frame();
    settle(20);
    capture("left_weather");
    // 6. Mid-drag: the chrome is faded to 14 %, the drop reticle stays at 100 %.
    sb.flags |= dolly::scene_sandbox::kHeaderActive;
    ctx->NavNextActivateId = drawer()->GetID("Library##scene-page");
    frame();
    settle(30);
    auto* grid = find("##sandbox-grid");
    require(grid != nullptr, "Left rail capture grid missing");
    io.AddMousePosEvent(grid->Pos.x + 14, grid->Pos.y + 14);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMousePosEvent(1500, 760);
    for (int index = 0; index < 16; ++index)
        frame();
    capture("left_drag_fade");
    io.AddMouseButtonEvent(0, false);
    frame();
    // 7. A placed character: the Scene page keeps one Pose summary row with
    //    Open Rig, which switches to the left Rig drawer.
    {
        auto& hero = sb.items[4];
        hero = sb.items[0];
        hero.uid = 5;
        hero.flags = dolly::scene_sandbox::kRowVisible | dolly::scene_sandbox::kRowShadows |
                     dolly::scene_sandbox::kRowRig;
        hero.scale = 1.0f;
        hero.angles[1] = 180.0f;
        std::snprintf(hero.name, sizeof(hero.name), "Haze");
        std::snprintf(hero.model, sizeof(hero.model), "models/heroes_staging/haze/haze.vmdl");
        std::snprintf(hero.wire_model, sizeof(hero.wire_model),
                      "models/heroes_staging/haze/haze.vmdl_c");
        sb.count = 5;
        sb.selected = 4;
        sb.sequence = 14;
        const auto info = install_haze_rig(hero);
        ctx->NavNextActivateId = drawer()->GetID("Scene (5)##scene-page");
        frame();
        settle(30);
        capture("left_scene_rig");
        // 7a. Stage 43: 3-point rig beside Open Rig opens a compact popover
        //     with three moods; Warm noir sends action 185 with mood 1.
        {
            auto* host = drawer();
            ctx->NavNextActivateId = host->GetID("3-point rig##sandbox-three-point");
            frame();
            settle(6);
            require(!ctx->OpenPopupStack.empty() && ctx->OpenPopupStack.back().Window,
                    "Left rail capture: 3-point rig did not open its popover");
            auto* popup = ctx->OpenPopupStack.back().Window;
            require(popup->Pos.x >= 0 && popup->Pos.y >= 0 &&
                        popup->Pos.x + popup->Size.x <= 1920.0f &&
                        popup->Pos.y + popup->Size.y <= 1080.0f,
                    "Left rail capture: the 3-point popover leaves the screen");
            capture("scene_three_point_rig");
            observed_actions.clear();
            ctx->NavNextActivateId = popup->GetID("Warm noir##sandbox-3pt-1");
            frame();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action ==
                            dolly::EditorAction::SceneSandboxAddThreePointRig &&
                        observed_actions[0].value == 4.0 && observed_actions[0].pose[0] == 1.0 &&
                        observed_actions[0].pose[1] == 0.0,
                    "Left rail capture: Warm noir did not send the 3-point rig action");
            settle(4);
            require(ctx->OpenPopupStack.empty(),
                    "Left rail capture: the 3-point popover stayed open after a mood");
        }
        ctx->NavNextActivateId = drawer()->GetID("Open Rig##sandbox-open-rig");
        frame();
        settle(40);
        require(panel.rail_rig_drawer_open() && panel.sandbox_rig_show_bone(),
                "Left rail capture: Open Rig did not open the Rig drawer with bones shown");
        capture("left_scene_rig_bones");
        // 7b. Posed / Bind sit beside Reset; Bind sends action 172 with preset
        //     0, and the active Posed tab never re-sends its preset.
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Bind##sandbox-rig-bind");
        frame();
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneSandboxRigPreset &&
                    observed_actions[0].value == 4.0 && observed_actions[0].pose[0] == 0.0,
                "Bind did not send the rig preset action");
        settle(70);  // the optimistic Bind highlight expires back to the publication
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Posed##sandbox-rig-posed");
        frame();
        require(observed_actions.empty(), "The active Posed tab re-sent its preset");
        settle(4);
        capture("left_scene_rig_presets");

        // 7c. Viewport bone dots ("All": the main joints). Hover a dot for its
        //     name pill, click it to pick the bone for the sliders.
        dolly::VisualizationView rig_view{};
        rig_view.pose = snapshot.pose;
        rig_view.horizontal_fov = snapshot.horizontal_fov;
        rig_view.width = 1920;
        rig_view.height = 1080;
        rig_view.near_plane = 1;
        auto dot = [&](std::size_t bone) {
            dolly::VisualizationPoint point{};
            const std::array<double, 3> world{info->world_origins[bone * 3],
                                              info->world_origins[bone * 3 + 1],
                                              info->world_origins[bone * 3 + 2]};
            require(dolly::project_visualization_point(rig_view, world, point),
                    "Rig capture: bone dot off screen");
            return ImVec2(point.x, point.y);
        };
        require(panel.sandbox_rig_region() == int(dolly::rig::Region::Count),
                "Selected bone does not open on All");
        // Open Rig picks the region's first bone (the pelvis), and its
        // rotate rings take the pointer over any dot they cross (a ring beats
        // a dot): from this camera the Yaw ring runs over hand_L. Hover the
        // dot on a side clear of every ring stroke, still inside its 9 px
        // pick radius.
        const ImVec2 hand = dot(11);
        ImVec2 hand_at(-1, -1);
        for (const ImVec2 offset : {ImVec2(3, -2), ImVec2(-4, 4), ImVec2(4, 4), ImVec2(-4, -4),
                                    ImVec2(0, 6), ImVec2(0, -6), ImVec2(6, 0), ImVec2(-6, 0)}) {
            io.AddMousePosEvent(hand.x + offset.x, hand.y + offset.y);
            settle(2);
            if (panel.sandbox_ring_hover() < 0) {
                hand_at = ImVec2(hand.x + offset.x, hand.y + offset.y);
                break;
            }
        }
        require(hand_at.x >= 0, "Rig capture: every side of the hand dot sits under a ring");
        settle(2);
        require(panel.sandbox_rig_hover_bone() == 11, "Hovering a bone dot did not highlight it");
        capture("left_scene_rig_viewport_hover");
        observed_actions.clear();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        require(panel.sandbox_rig_bone_key() == dolly::rig::bone_key("hand_L") &&
                    !panel.sandbox_gizmo_active() && panel.sandbox_selection() == 4,
                "Clicking a bone dot did not pick the bone");
        require(observed_actions.empty(), "Picking a bone dot sent an editor action");
        settle(6);
        capture("left_scene_rig_viewport_pick");
        // In the Rig drawer the object gizmo is gone: the ball dot at the
        // feet is pickable.
        dolly::VisualizationPoint feet{};
        require(dolly::project_visualization_point(
                    rig_view, {hero.position[0], hero.position[1], hero.position[2]}, feet),
                "Rig capture: hero origin off screen");
        const ImVec2 ball = dot(19);
        require(std::hypot(ball.x - feet.x, ball.y - feet.y) < 13.0f,
                "Rig capture: ball dot is not inside the gizmo centre");
        io.AddMousePosEvent(ball.x, ball.y);
        settle(2);
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        require(!panel.sandbox_gizmo_active() &&
                    panel.sandbox_rig_bone_key() == dolly::rig::bone_key("ball_L"),
                "In the Rig drawer the ball dot did not win over the object gizmo");
        settle(2);
        // On the Scene page the Move gizmo centre beats the ball dots tucked
        // inside it.
        open_scene();
        require(panel.rail_scene_drawer_open(), "Left rail capture: Scene drawer did not reopen");
        io.AddMousePosEvent(feet.x, feet.y);
        settle(2);
        io.AddMouseButtonEvent(0, true);
        frame();
        require(panel.sandbox_gizmo_active() &&
                    panel.sandbox_rig_bone_key() == dolly::rig::bone_key("ball_L"),
                "A bone dot stole the gizmo centre handle");
        io.AddMouseButtonEvent(0, false);
        frame();
        panel.cancel_sandbox_interaction();
        settle(2);
        // With Show bones off the dots neither draw nor pick.
        panel.set_sandbox_rig_show_bone(false);
        const ImVec2 other = dot(15);
        io.AddMousePosEvent(other.x, other.y);
        settle(2);
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        require(panel.sandbox_rig_hover_bone() == -1 &&
                    panel.sandbox_rig_bone_key() == dolly::rig::bone_key("ball_L"),
                "Hidden bone dots still picked a bone");
        panel.set_sandbox_rig_show_bone(true);
        io.AddMousePosEvent(-100, -100);
        settle(4);
        dolly::scene_sandbox_runtime::rig_info_stub.reset();
        dolly::rig_pose_stub.reset();
    }

    dolly::sandbox_catalog::textures::release_device_resources();
    std::memset(&dolly::scene_sandbox_stub, 0, sizeof(dolly::scene_sandbox_stub));
    reinterpret_cast<ID3D11ShaderResourceView*>(background)->Release();
    view->Release();
    target->Release();
    ImGui_ImplDX11_Shutdown();
    context->ClearState();
    context->Release();
    device->Release();
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
    snapshot = saved_snapshot;
    dolly::scene_sandbox_stub = *saved_stub;
    std::printf("Left rail captures: closed pill, Library, Scene + gizmo, value hover / typing, "
                "Temp kelvin slider, HSV popover, Weather, the mid-drag fade, the Pose "
                "summary with the 3-point rig popover, the Rig drawer "
                "with Idle / Bind and the viewport bone dots (hover, pick, priority) "
                "written to %s\n", output);
}

// The three rail fixes from live review, rendered at the real layout scales:
//  - typing over a slider value draws at the kit's exact text size (a
//    scrolling drawer's child no longer doubles the window font scale) in a
//    whole-pixel 24-26 px box with the text line inside it;
//  - the left drawer's scrollbar keeps 10-14 px of air before the 44 px handle
//    strip, and the rows keep their full 378 px;
//  - a top drawer (Replay and shot, Campaths) and the left Scene drawer are
//    mutually exclusive, and the closed pill slides off the left edge while a
//    top drawer is open, so the two never overlap on any frame.
// With `output`, every scale also writes WARP captures (PPM) there.
static void rail_ui_fix_regressions(const char* output) {
    namespace rf = dolly::rail_fields;
    struct Config {
        ImVec2 size;
        float dpi;
        const char* tag;
    };
    const auto overlap = [](ImVec4 a, ImVec4 b) {
        return std::min(a.z, b.z) > std::max(a.x, b.x) && std::min(a.w, b.w) > std::max(a.y, b.y);
    };
    const auto empty = [](ImVec4 r) { return r.z <= r.x || r.w <= r.y; };
    for (const Config config : {Config{ImVec2(1920, 1080), 1.0f, "1080p"},
                                Config{ImVec2(2560, 1440), 1.0f, "1440p"},
                                Config{ImVec2(3840, 2160), 1.5f, "2160p"},
                                Config{ImVec2(1920, 1080), 1.5f, "1080p_dpi150"}}) {
        auto* previous = ImGui::GetCurrentContext();
        const auto saved_snapshot = snapshot;
        auto saved_stub = std::make_unique<dolly::SceneSandboxConfig>(dolly::scene_sandbox_stub);
        auto* ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(ctx);
        auto& io = ImGui::GetIO();
        io.DisplaySize = config.size;
        io.DeltaTime = 1.f / 60;
        io.IniFilename = nullptr;
        dolly::OverlayPanel panel;
        panel.set_studio_layout(false);
        panel.style_panel();
        panel.load_panel_fonts(config.dpi);
        panel.set_rail_mode(1, false);
        // The overlay scales ImGui's own sizes (the scrollbar among them) by the DPI too.
        if (config.dpi != 1.0f)
            ImGui::GetStyle().ScaleAllSizes(config.dpi);
        io.Fonts->Build();
        const float s = dolly::rail_layout_scale(config.size);
        const unsigned width = unsigned(config.size.x), height = unsigned(config.size.y);
        snapshot = {};
        snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused = true;
        snapshot.manual_active = true;
        snapshot.owner = dolly::EditorOwner::Panel;
        snapshot.camera_count = 4;
        snapshot.horizontal_fov = 90;
        snapshot.duration = 8;
        snapshot.speed = 400;
        snapshot.pose = {-180, 0, 110, 10, 0, 0, 1.0};
        std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Ready.");
        auto& sb = dolly::scene_sandbox_stub;
        std::memset(&sb, 0, sizeof(sb));
        sb.sequence = 8;
        sb.flags = dolly::scene_sandbox::kHeaderActive;
        sb.count = 2;
        sb.selected = 1;
        auto& crate = sb.items[0];
        crate.uid = 1;
        crate.flags = dolly::scene_sandbox::kRowVisible | dolly::scene_sandbox::kRowShadows;
        crate.library_index = dolly::scene_sandbox::kStockPropIndex;
        crate.position[0] = 170.0f;
        crate.position[1] = -210.0f;
        crate.position[2] = 35.0f;
        crate.scale = 1.0f;
        std::snprintf(crate.name, sizeof(crate.name), "Citi Crate 01");
        std::snprintf(crate.model, sizeof(crate.model), "models/props_street/citi_crate_01.vmdl");
        std::snprintf(crate.wire_model, sizeof(crate.wire_model),
                      "models/props_street/citi_crate_01.vmdl_c");
        auto& hero = sb.items[1];
        hero = crate;
        hero.uid = 2;
        hero.flags |= dolly::scene_sandbox::kRowRig;
        hero.angles[1] = 180.0f;
        std::snprintf(hero.name, sizeof(hero.name), "Haze");
        std::snprintf(hero.model, sizeof(hero.model), "models/heroes_staging/haze/haze.vmdl");
        std::snprintf(hero.wire_model, sizeof(hero.wire_model),
                      "models/heroes_staging/haze/haze.vmdl_c");
        {
            // Haze drapes her two forearm ties (6 nodes) on the Cloth page.
            const auto haze = install_haze_rig(hero);
            haze->cloth_pieces[2] = 2;
            haze->cloth_nodes = 6;
            // Every hands / face / extras section, so the Pose page has its
            // tallest section (Face) to scroll.
            haze->detail_features = dolly::rig::kFeatureHands | dolly::rig::kFeatureFace |
                                    dolly::rig::kFeatureExtras;
        }

        ImTextureID background = 0;
        ID3D11Device* device = nullptr;
        ID3D11DeviceContext* context = nullptr;
        ID3D11Texture2D* target = nullptr;
        ID3D11RenderTargetView* view = nullptr;
        D3D11_TEXTURE2D_DESC desc{};
        auto frame = [&] {
            if (device)
                ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            panel.draw_sandbox_scene(snapshot);
            panel.draw_rail(snapshot, background);
            ImGui::Render();
        };
        auto settle = [&](int count) {
            for (int index = 0; index < count; ++index)
                frame();
        };
        auto find = [&](const char* part) -> ImGuiWindow* {
            for (auto* window : ctx->Windows)
                if (window->Active && std::strstr(window->Name, part))
                    return window;
            return nullptr;
        };
        auto drawer = [&]() -> ImGuiWindow* {
            if (auto* child = find("##drawer-scroll"))
                return child;
            return find(panel.rail_rig_drawer_open() ? "##rail-tab7" : "##rail-tab6");
        };
        auto press = [&](const char* window) {
            auto* tab = find(window);
            require(tab != nullptr, "Rail UI fixes: tab window missing");
            ctx->NavNextActivateId = tab->GetID("##rail-button");
            frame();
        };
        settle(20);
        if (output) {
            D3D_FEATURE_LEVEL level{};
            require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                                nullptr, 0, D3D11_SDK_VERSION, &device, &level,
                                                &context)),
                    "Rail UI fix capture WARP device failed");
            require(ImGui_ImplDX11_Init(device, context), "Rail UI fix capture renderer failed");
            ImGui_ImplDX11_NewFrame();
            background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(device));
            require(background != 0, "Rail UI fix capture background missing");
            dolly::sandbox_catalog::textures::attach(device);
            desc.Width = width;
            desc.Height = height;
            desc.MipLevels = desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET;
            require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)) &&
                        SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
                    "Rail UI fix capture target failed");
            std::error_code error;
            std::filesystem::create_directories(output, error);
        }
        // Draws the current frame into the WARP target and writes it out; the
        // frame is a real one, so the state checks around it see it too.
        auto capture = [&](const char* name) {
            if (!device) {
                frame();
                return;
            }
            ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            panel.draw_sandbox_scene(snapshot);
            panel.draw_rail(snapshot, background);
            ImGui::Render();
            const float clear[] = {.08f, .09f, .1f, 1};
            context->ClearRenderTargetView(view, clear);
            context->OMSetRenderTargets(1, &view, nullptr);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            D3D11_TEXTURE2D_DESC staging = desc;
            staging.BindFlags = 0;
            staging.Usage = D3D11_USAGE_STAGING;
            staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ID3D11Texture2D* readback = nullptr;
            require(SUCCEEDED(device->CreateTexture2D(&staging, nullptr, &readback)),
                    "Rail UI fix capture readback failed");
            context->CopyResource(readback, target);
            D3D11_MAPPED_SUBRESOURCE pixels{};
            require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &pixels)),
                    "Rail UI fix capture map failed");
            const auto path = std::filesystem::path(output) /
                              (std::string(config.tag) + "_" + name + ".ppm");
            std::ofstream file(path, std::ios::binary);
            file << "P6\n" << width << " " << height << "\n255\n";
            for (unsigned y = 0; y < height; ++y)
                for (unsigned x = 0; x < width; ++x)
                    file.write(static_cast<const char*>(pixels.pData) + y * pixels.RowPitch + x * 4,
                               3);
            context->Unmap(readback, 0);
            readback->Release();
        };

        // 1. Kara Stage edge solo-recede: opening the Scene drawer (tab 6) makes
        //    sibling left-edge pills (Rig = tab 7) recede cleanly off the left edge
        //    without ever overlapping, then return when Scene closes.
        const ImVec4 pill = panel.rail_drawer_rect(6);
        const ImVec4 rig_pill = panel.rail_drawer_rect(7);
        require(!empty(pill) && pill.x == 0, "Rail UI fixes: closed Scene pill missing");
        require(!empty(rig_pill) && rig_pill.x == 0, "Rail UI fixes: closed Rig pill missing");
        press("##rail-tab6");
        require(panel.rail_drawers_open() && panel.rail_scene_drawer_open(),
                "Scene drawer did not open");
        for (int index = 0; index < 40; ++index) {
            frame();
            require(!overlap(panel.rail_drawer_rect(7), panel.rail_drawer_rect(6)),
                    "A sibling left pill overlaps the opening Scene drawer");
        }
        if (auto* receded = find("##rail-tab7"))
            require(receded->Pos.x + receded->Size.x <= 0.5f,
                    "The hidden Rig pill is still on screen");
        capture("top_open");
        press("##rail-tab6");
        require(!panel.rail_drawers_open(), "Scene drawer did not close");
        for (int index = 0; index < 40; ++index) {
            frame();
            require(!overlap(panel.rail_drawer_rect(7), panel.rail_drawer_rect(6)),
                    "The Rig pill overlaps the closing Scene drawer");
        }
        const ImVec4 back = panel.rail_drawer_rect(7);
        require(std::abs(back.x - rig_pill.x) < .5f && std::abs(back.z - rig_pill.z) < .5f &&
                    std::abs(back.y - rig_pill.y) < .5f && std::abs(back.w - rig_pill.w) < .5f,
                "The Rig pill did not come back after Scene closed");
        capture("top_closed");

        // 2. Left Rig drawer with its tallest Quick pose group (Arms) open
        //    over the taller Curves bar: the page scrolls under its sticky
        //    header, and its scrollbar keeps clear of the handle strip without
        //    narrowing rows.
        auto* bar_tab = find("##kara-bar-tab");
        require(bar_tab != nullptr, "Rail UI fixes: bottom bar tab missing");
        ctx->NavNextActivateId = bar_tab->GetID("##kara-mode-2");
        frame();
        settle(4);
        require(panel.timeline_mode() == 2, "Rail UI fixes: Curves did not open");
        press("##rail-tab7");
        settle(40);
        require(panel.rail_rig_drawer_open() && !panel.rail_other_drawer_open() &&
                    !panel.rail_scene_drawer_open(),
                "Rail UI fixes: the Rig drawer did not open");
        {
            // Pose | Clips | Cloth (Kara UnderlineTabs) and Kara's (i) fit the
            // 360 px header at every scale; the Cloth page's (i) and sliders stay inside too.
            const ImVec4 header = panel.rail_rig_header_rect();
            const auto inside = [&](ImVec4 r) {
                return !empty(r) && r.x >= header.x - .5f && r.z <= header.z + .5f;
            };
            const ImVec4 tabs_bar = panel.sandbox_rig_rect(0), info = panel.sandbox_rig_rect(3);
            require(inside(tabs_bar),
                    "Rail UI fixes: Pose | Clips | Cloth tab bar does not fit the header");
            require(inside(info) && std::abs((info.z - info.x) - 16.0f * s) <= 1.0f &&
                        std::abs((info.w - info.y) - 16.0f * s) <= 1.0f,
                    "Rail UI fixes: the Rig header (i) is not a 16 px button in the header");
            auto pick_rig_tab = [&](int idx) {
                auto* rwin = find("##rail-tab7");
                require(rwin != nullptr, "Rail UI fixes: Rig drawer window missing");
                ctx->NavNextActivateId =
                    ImHashData(&idx, sizeof(idx), rwin->GetID("##sandbox-rig-pages"));
                frame();
                settle(6);
            };
            pick_rig_tab(2);
            require(panel.sandbox_rig_page() == 2, "Rail UI fixes: the Cloth tab did not open");
            const ImVec4 cloth_info = panel.sandbox_rig_rect(4), last = panel.sandbox_rig_rect(5);
            require(inside(cloth_info) && inside(last),
                    "Rail UI fixes: the Cloth page spills out of the column");
            const ImVec4 cloth_key = panel.sandbox_rig_rect(27);
            require(inside(cloth_key) && !overlap(cloth_key, cloth_info) &&
                        cloth_key.z <= cloth_info.x &&
                        std::abs((cloth_key.z - cloth_key.x) - 14.0f * s) <= 1.0f,
                    "Rail UI fixes: the Cloth key diamond is missing, spills or overlaps the (i)");
            capture("cloth_page");
            pick_rig_tab(0);
        }
        {
            // Appearance fits the 378 px column at every scale: a hero with
            // Bebop's bodygroups shows its pills, Reset and (i) inside.
            auto rig = std::const_pointer_cast<dolly::scene_sandbox_runtime::RigInfo>(
                dolly::scene_sandbox_runtime::rig_info_stub);
            require(rig != nullptr, "Rail UI fixes: the Rig stub is missing");
            const char* const groups[]{"default_@0_#&body", "hand_@0_#&default_hand",
                                       "hand_@1_#&hook", "weapon_front_@0_#&empty",
                                       "weapon_front_@1_#&gun_front_choice",
                                       "weapon_base_@0_#&empty",
                                       "weapon_base_@1_#&gun_base_choice"};
            rig->mesh_supported = rig->mesh_loaded = true;
            rig->mesh_groups.assign(std::begin(groups), std::end(groups));
            rig->mesh_default = rig->mesh_mask = 0x2B;
            ctx->NavNextActivateId = drawer()->GetID("Appearance##rig-section-appearance");
            frame();
            settle(20);
            require(panel.sandbox_pose_section() == 6, "Rail UI fixes: Appearance did not open");
            const ImVec4 header = panel.rail_rig_header_rect();
            // The prototype's 20/divider/20 section pitch makes this page scroll at 1440p; the
            // scroll child sits at ImGui's whole-pixel (truncated) x, so the column starts there.
            const auto inside = [&](ImVec4 r) {
                return !empty(r) && r.x >= std::floor(header.x) - .5f && r.z <= header.z + .5f;
            };
            require(inside(panel.sandbox_rig_rect(21)) && inside(panel.sandbox_rig_rect(22)) &&
                        inside(panel.sandbox_rig_rect(23)) && inside(panel.sandbox_rig_rect(25)),
                    "Rail UI fixes: Appearance spills out of 378 px");
            capture("rig_appearance_open");
            rig->mesh_loaded = false;
            rig->mesh_groups.clear();
            panel.set_sandbox_pose_section(4);
            settle(6);
        }
        // The Pose page opens on Selected bone; Quick pose is its own
        // section (opening it closes Selected bone).
        require(panel.sandbox_pose_section() == 4,
                "Rail UI fixes: the Pose page did not open on Selected bone");
        ctx->NavNextActivateId = drawer()->GetID("Quick pose##rig-section-quick");
        frame();
        settle(6);
        require(panel.sandbox_pose_section() == 0, "Rail UI fixes: Quick pose did not open");
        {
            // Section key diamonds: inside the 378 px column, 14 px, right of
            // their header's label and clear of one another.
            const ImVec4 header = panel.rail_rig_header_rect();
            const unsigned headers[6]{6, 7, 8, 9, 10, 14};
            for (unsigned at = 0; at < 6; ++at) {
                const ImVec4 key = panel.sandbox_rig_rect(28 + at);
                const ImVec4 label = panel.sandbox_rig_rect(headers[at]);
                if (empty(label))
                    continue;
                require(!empty(key) && key.x >= header.x - .5f && key.z <= header.z + .5f,
                        "Rail UI fixes: a section key diamond is missing or spills");
                require(std::abs((key.z - key.x) - 14.0f * s) <= 1.0f,
                        "Rail UI fixes: a section key diamond is not 14 px");
                require(key.y >= label.y - .5f && key.w <= label.w + 6.0f * s,
                        "Rail UI fixes: a section key diamond leaves its header row");
                for (unsigned other = at + 1; other < 6; ++other)
                    require(!overlap(key, panel.sandbox_rig_rect(28 + other)),
                            "Rail UI fixes: two section key diamonds overlap");
            }
        }
        ctx->NavNextActivateId = drawer()->GetID("Arms##rig-quick-1");
        frame();
        settle(40);
        require(panel.sandbox_quick_group(1), "Rail UI fixes: Arms did not open");
        // Verify Face & Extras sections open cleanly alone.
        ctx->NavNextActivateId = drawer()->GetID("Face##rig-section-face");
        frame();
        settle(20);
        require(panel.sandbox_pose_section() == 2, "Rail UI fixes: Face did not open alone");
        capture("rig_face_open");
        ctx->NavNextActivateId = drawer()->GetID("Extras##rig-section-extras");
        frame();
        settle(20);
        require(panel.sandbox_pose_section() == 3, "Rail UI fixes: Extras did not open");
        // Kara 12-18 (rail.js dropBottom): a Stage drawer reaches over a tall bottom
        // dock (the bar fades under it) down to 12 px above the window's bottom, so the
        // dock no longer squeezes it; a body taller than the window scrolls. Forty
        // one-choice bodygroups make Appearance that tall, under the sticky Rig header,
        // at every resolution.
        panel.set_dock_mode(3);
        {
            // Kara index.html place3 / rail.js edgeTop: with room beside the bar (at
            // least 75 px) the Stage view tools start at the side pills' top (the taller
            // edge, centred in the window), however tall the dock (here its 560 maximum).
            panel.set_anim_dock_height(560.0f);
            settle(40);
            const std::size_t edge_n = std::max<std::size_t>(
                1, std::max(panel.rail_stage_left().size(), panel.rail_stage_right().size()));
            const float edge_h = float(edge_n) * 65.0f * s + float(edge_n - 1) * 5.0f * s;
            const float pills_top = std::round((io.DisplaySize.y - edge_h) * .5f);
            auto* vtools = ImGui::FindWindowByName("##kara-vtools-win");
            auto* vnav = ImGui::FindWindowByName("##kara-vnav-win");
            // place3's bar clamp still applies to a strip pushed over the bar
            // (beside an open Stage drawer): it stays 22 px above the dock.
            const float bar_side = (io.DisplaySize.x - 1120.0f * s) * .5f;
            const float dock_top = panel.anim_rect(0).y;
            auto placed = [&](ImGuiWindow* w) {
                const bool over_bar =
                    w->Pos.x + w->Size.x > bar_side && w->Pos.x < io.DisplaySize.x - bar_side;
                // Over the bar: lifted clear of the dock and its tab row (at
                // least 22 px above the dock card). Beside it: the pills' top.
                const bool ok = over_bar ? w->Pos.y + w->Size.y <= dock_top - 22.0f * s + 1.5f &&
                                               w->Pos.y < pills_top - 1.5f
                                         : std::abs(w->Pos.y - pills_top) <= 1.5f;
                if (!ok)
                    std::fprintf(stderr, "%s at y %.1f (x %.1f), pills top %.1f, dock top %.1f\n",
                                 w->Name, w->Pos.y, w->Pos.x, pills_top, dock_top);
                return ok;
            };
            require(vtools != nullptr && vtools->Active && vnav != nullptr && vnav->Active &&
                        placed(vtools) && placed(vnav),
                    "Rail UI fixes: the Stage view tools left the side pills' top over a tall dock");
        }
        panel.set_anim_dock_height(460.0f);
        auto tall_rig = std::const_pointer_cast<dolly::scene_sandbox_runtime::RigInfo>(
            dolly::scene_sandbox_runtime::rig_info_stub);
        require(tall_rig != nullptr, "Rail UI fixes: the Rig stub is missing");
        tall_rig->mesh_supported = tall_rig->mesh_loaded = true;
        tall_rig->mesh_groups.clear();
        for (int g = 0; g < 40; ++g) {
            char group[48];
            std::snprintf(group, sizeof(group), "part%02d_@0_#&shown", g);
            tall_rig->mesh_groups.emplace_back(group);
        }
        tall_rig->mesh_default = tall_rig->mesh_mask = 0xFFFFFFFFFFull;
        ctx->NavNextActivateId = drawer()->GetID("Appearance##rig-section-appearance");
        frame();
        settle(40);
        auto* scroll = find("##drawer-scroll");
        require(scroll != nullptr && scroll->ScrollbarY,
                "Rail UI fixes: the open Rig drawer does not scroll");
        {
            const ImVec4 header = panel.rail_rig_header_rect();
            require(!empty(header) && header.w <= scroll->InnerClipRect.Min.y + .5f,
                    "Rail UI fixes: the Rig header is not above its scrolling body");
            const ImVec4 open = panel.rail_drawer_rect(7);
            require(open.w <= io.DisplaySize.y - 12.0f * s + .5f,
                    "Rail UI fixes: the Rig drawer runs past 12 px above the window's bottom");
        }
        ImGui::SetScrollY(scroll, 0.0f);
        settle(8);
        const ImRect bar = ImGui::GetWindowScrollbarRect(scroll, ImGuiAxis_Y);
        const ImVec4 handle = panel.rail_tab_rect(7);
        const float gap = handle.x - bar.Max.x;
        require(gap >= 10.0f * s - .5f && gap <= 40.0f * s,
                "The left drawer scrollbar collided with or drifted far from the handle strip");
        require(!scroll->ScrollbarX && scroll->InnerRect.GetWidth() >= 360.0f * s - 1.0f,
                "The scrolling left drawer narrowed its 360 px rows");
        require(std::abs(handle.z - handle.x - 64.0f * s) < 1.0f,
                "The left drawer handle strip is no longer 64 px");
        capture("left_scrollbar");
        tall_rig->mesh_loaded = false;
        tall_rig->mesh_groups.clear();
        panel.set_sandbox_pose_section(3);
        panel.set_anim_dock_height(210.0f);
        panel.set_dock_mode(2);
        settle(10);

        // 3. Typing "-25" over the Selected bone Pitch value (its section
        //    open again, which folds Quick pose away).
        ctx->NavNextActivateId = drawer()->GetID("Selected bone##rig-section-bone");
        frame();
        settle(40);
        require(panel.sandbox_pose_section() == 4,
                "Rail UI fixes: Selected bone did not reopen");
        char label[64];
        std::snprintf(label, sizeof(label), "Pitch###rig-%u-b%08x-0", hero.uid,
                      panel.sandbox_rig_bone_key());
        rf::ReadoutRects pitch{};
        require(rf::FindReadout(label, &pitch), "Rail UI fixes: Pitch readout missing");
        const ImVec4 rig_open = panel.rail_drawer_rect(7);
        require(pitch.value.Max.x <= panel.rail_tab_rect(7).x + 0.5f &&
                    pitch.value.Max.y <= rig_open.w,
                "The Pitch value sits under the handle or below the drawer");
        const ImVec2 at = pitch.value.GetCenter();
        io.AddMousePosEvent(at.x, at.y);
        frame();
        for (int click = 0; click < 2; ++click) {  // double-click types
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            frame();
        }
        require(ctx->ActiveId != 0 && ctx->TempInputId == ctx->ActiveId,
                "Double-clicking the Pitch value did not open typing");
        io.AddInputCharactersUTF8("-25");
        settle(3);
        rf::TypeInRects typed{};
        require(rf::LastTypeIn(&typed), "Rail UI fixes: no inline entry was drawn");
        if (std::abs(typed.font_px - typed.kit_px) > .01f)
            std::fprintf(stderr, "%s: typed text %.2f px, kit text %.2f px\n", config.tag,
                         typed.font_px, typed.kit_px);
        require(std::abs(typed.font_px - typed.kit_px) <= .01f,
                "Typed text is not drawn at the kit's own text size (window font scale doubled)");
        const float box_height = typed.box.GetHeight();
        require(box_height >= std::round(24.0f * s) && box_height <= 26.0f * s + 1.0f,
                "The inline entry is not 24-26 px tall");
        require(typed.box.Min.x == std::round(typed.box.Min.x) &&
                    typed.box.Min.y == std::round(typed.box.Min.y) &&
                    typed.box.Max.x == std::round(typed.box.Max.x) &&
                    typed.box.Max.y == std::round(typed.box.Max.y) &&
                    typed.text_top == std::round(typed.text_top),
                "The inline entry or its text is off the pixel grid");
        require(typed.text_top >= typed.box.Min.y &&
                    typed.text_top + typed.kit_px <= typed.box.Max.y + .5f,
                "The typed text line is clipped by its box");
        const float above = typed.text_top - typed.box.Min.y;
        const float below = typed.box.Max.y - typed.text_top - typed.kit_px;
        require(std::abs(above - below) <= 2.0f * s + 1.0f, "The typed text is not centred");
        require(typed.box.Max.x <= bar.Min.x, "The inline entry runs under the scrollbar");
        capture("typing");
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Escape, false);
        frame();
        require(ctx->TempInputId == 0 || ctx->TempInputId != ctx->ActiveId,
                "Esc did not cancel typing over Pitch");
        require(panel.rail_rig_drawer_open(), "Esc in Pitch typing closed the Rig drawer");
        io.AddMousePosEvent(-100, -100);
        settle(4);
        ctx->NavNextActivateId = find("##kara-bar-tab")->GetID("##kara-mode-0");
        frame();
        settle(60);
        require(panel.timeline_mode() == 0, "Rail UI fixes: Curves did not return to Replay");

        // 4. Mutual exclusion both ways: in Replay layout, Campaths and Camera
        //    are mutually exclusive; in Stage layout, Rig hides the Scene pill
        //    while open and restores it when closed.
        press("##rail-tab5");
        require(panel.rail_other_drawer_open(), "Opening Campaths did not open its drawer");
        press("##rail-tab0");
        require(panel.rail_other_drawer_open(), "Opening Camera did not replace Campaths");
        panel.close_rail_drawers();
        settle(40);
        panel.set_rail_mode(1, false);
        settle(10);
        require(!empty(panel.rail_drawer_rect(6)) && panel.rail_drawer_rect(6).x == 0 &&
                    !empty(panel.rail_drawer_rect(7)) && panel.rail_drawer_rect(7).x == 0,
                "The Stage left pills did not appear");
        // The Scene pill slides off while the Rig drawer is open and back after.
        press("##rail-tab7");
        settle(40);
        require(empty(panel.rail_drawer_rect(6)) && !overlap(panel.rail_drawer_rect(6),
                                                             panel.rail_drawer_rect(7)),
                "The Scene pill stayed out beside the open Rig drawer");
        press("##rail-tab7");
        settle(40);
        require(!panel.rail_left_drawer_open() && !empty(panel.rail_drawer_rect(6)),
                "The Scene pill did not return after the Rig drawer closed");

        dolly::scene_sandbox_runtime::rig_info_stub.reset();
        dolly::rig_pose_stub.reset();
        if (device) {
            dolly::sandbox_catalog::textures::release_device_resources();
            reinterpret_cast<ID3D11ShaderResourceView*>(background)->Release();
            view->Release();
            target->Release();
            ImGui_ImplDX11_Shutdown();
            context->ClearState();
            context->Release();
            device->Release();
        }
        ImGui::DestroyContext(ctx);
        ImGui::SetCurrentContext(previous);
        snapshot = saved_snapshot;
        dolly::scene_sandbox_stub = *saved_stub;
        std::printf("Rail UI fixes %s: crisp 24 px Pitch typing, scrollbar clear of the handle "
                    "strip, and no top drawer / Scene pill overlap passed.\n",
                    config.tag);
    }
}

// The left Rig drawer and its 3D tools, rendered at 1080p:
//  - one centred Weather / Scene pill with no character, two pills (9 px apart,
//    centred together) once the scene holds one, and the Rig pill hover peek;
//  - the Scene page keeps a one-row Pose summary with Open Rig, which opens
//    the calm Rig drawer (bones shown, Quick pose groups collapsed);
//  - a rotate-ring drag previews through the runtime bone override, commits
//    one SceneSandboxRigBone on release and holds until DLYRIG01 reflects it;
//    Esc restores the angles and sends nothing;
//  - in the Rig drawer a bone dot wins over the object gizmo;
//  - middle-mouse orbit around the torso, Shift pan and the wheel dolly.
// With `output`, writes the four review captures (PPM) there.
static void rig_tab_regressions(const char* output) {
    namespace rf = dolly::rail_fields;
    namespace ss = dolly::scene_sandbox;
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    auto saved_stub = std::make_unique<dolly::SceneSandboxConfig>(dolly::scene_sandbox_stub);
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    io.DeltaTime = 1.f / 60;
    io.IniFilename = nullptr;
    dolly::OverlayPanel panel;
    panel.style_panel();
    panel.load_panel_fonts(1.0f);
    panel.set_rail_mode(1, false);
    io.Fonts->Build();
    const float s = dolly::rail_layout_scale(io.DisplaySize);
    snapshot = {};
    snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused = true;
    snapshot.manual_active = true;
    snapshot.owner = dolly::EditorOwner::Panel;
    snapshot.camera_count = 4;
    snapshot.horizontal_fov = 90;
    snapshot.duration = 8;
    snapshot.speed = 400;
    snapshot.pose = {-180, 0, 110, 10, 0, 0, 1.0};
    std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Ready.");
    auto& sb = dolly::scene_sandbox_stub;
    std::memset(&sb, 0, sizeof(sb));
    sb.sequence = 8;
    sb.flags = ss::kHeaderActive;
    sb.count = 1;
    sb.selected = ~0u;
    auto& crate = sb.items[0];
    crate.uid = 1;
    crate.flags = ss::kRowVisible | ss::kRowShadows;
    crate.library_index = ss::kStockPropIndex;
    crate.position[0] = 260.0f;
    crate.position[1] = -40.0f;
    crate.position[2] = 35.0f;
    crate.scale = 1.0f;
    std::snprintf(crate.name, sizeof(crate.name), "Citi Crate 01");
    std::snprintf(crate.model, sizeof(crate.model), "models/props_street/citi_crate_01.vmdl");
    std::snprintf(crate.wire_model, sizeof(crate.wire_model),
                  "models/props_street/citi_crate_01.vmdl_c");

    ImTextureID background = 0;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    ID3D11Texture2D* target = nullptr;
    ID3D11RenderTargetView* view = nullptr;
    D3D11_TEXTURE2D_DESC desc{};
    auto frame = [&] {
        if (device)
            ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        panel.draw_sandbox_scene(snapshot);
        panel.draw_rail(snapshot, background);
        ImGui::Render();
    };
    auto settle = [&](int count) {
        for (int index = 0; index < count; ++index)
            frame();
    };
    auto find = [&](const char* part) -> ImGuiWindow* {
        for (auto* window : ctx->Windows)
            if (window->Active && std::strstr(window->Name, part))
                return window;
        return nullptr;
    };
    auto drawer = [&]() -> ImGuiWindow* {
        if (auto* child = find("##drawer-scroll"))
            return child;
        return find(panel.rail_rig_drawer_open() ? "##rail-tab7" : "##rail-tab6");
    };
    auto press = [&](const char* window) {
        auto* tab = find(window);
        require(tab != nullptr, "Rig tab: pill window missing");
        ctx->NavNextActivateId = tab->GetID("##rail-button");
        frame();
    };
    const auto empty = [](ImVec4 r) { return r.z <= r.x || r.w <= r.y; };
    settle(20);
    if (output) {
        D3D_FEATURE_LEVEL level{};
        require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
                                            0, D3D11_SDK_VERSION, &device, &level, &context)),
                "Rig tab capture WARP device failed");
        require(ImGui_ImplDX11_Init(device, context), "Rig tab capture renderer failed");
        ImGui_ImplDX11_NewFrame();
        background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(device));
        require(background != 0, "Rig tab capture background missing");
        dolly::sandbox_catalog::textures::attach(device);
        desc.Width = 1920;
        desc.Height = 1080;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)) &&
                    SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
                "Rig tab capture target failed");
        std::error_code error;
        std::filesystem::create_directories(output, error);
    }
    auto capture = [&](const char* name) {
        if (!device) {
            frame();
            return;
        }
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        panel.draw_sandbox_scene(snapshot);
        panel.draw_rail(snapshot, background);
        ImGui::Render();
        const float clear[] = {.08f, .09f, .1f, 1};
        context->ClearRenderTargetView(view, clear);
        context->OMSetRenderTargets(1, &view, nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        D3D11_TEXTURE2D_DESC staging = desc;
        staging.BindFlags = 0;
        staging.Usage = D3D11_USAGE_STAGING;
        staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* readback = nullptr;
        require(SUCCEEDED(device->CreateTexture2D(&staging, nullptr, &readback)),
                "Rig tab capture readback failed");
        context->CopyResource(readback, target);
        D3D11_MAPPED_SUBRESOURCE pixels{};
        require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &pixels)),
                "Rig tab capture map failed");
        const auto path = std::filesystem::path(output) / (std::string(name) + ".ppm");
        std::ofstream file(path, std::ios::binary);
        file << "P6\n" << 1920u << " " << 1080u << "\n255\n";
        for (unsigned y = 0; y < 1080; ++y)
            for (unsigned x = 0; x < 1920; ++x)
                file.write(static_cast<const char*>(pixels.pData) + y * pixels.RowPitch + x * 4,
                           3);
        context->Unmap(readback, 0);
        readback->Release();
        std::printf("Rig tab capture: %s\n", path.u8string().c_str());
    };
    const float centre_y = 1080.0f * .45f;

    // 1. Kara Stage left-edge rail: 5 stacked 65x65 pills (Scene, Library, Weather, FX, Rig).
    {
        const ImVec4 scene_pill = panel.rail_drawer_rect(6);
        const ImVec4 rig_pill = panel.rail_drawer_rect(7);
        require(!empty(scene_pill) && scene_pill.x == 0 &&
                    std::abs(scene_pill.w - scene_pill.y - 65.0f * s) <= 1.0f &&
                    std::abs(scene_pill.z - scene_pill.x - 65.0f * s) <= 1.0f,
                "Rig tab: Stage Scene pill is not 65 x 65 px flush at x = 0");
        require(!empty(rig_pill) && rig_pill.x == 0 &&
                    std::abs(rig_pill.w - rig_pill.y - 65.0f * s) <= 1.0f &&
                    std::abs(rig_pill.z - rig_pill.x - 65.0f * s) <= 1.0f,
                "Rig tab: Stage Rig pill is not 65 x 65 px flush at x = 0");
    }

    // 2. A character arrives: pills stay stacked cleanly on the Stage left edge.
    auto& hero = sb.items[1];
    hero = crate;
    hero.uid = 9;
    hero.flags = ss::kRowVisible | ss::kRowShadows | ss::kRowRig;
    hero.position[0] = 170.0f;
    hero.position[1] = -210.0f;
    hero.position[2] = 35.0f;
    hero.angles[1] = 180.0f;
    std::snprintf(hero.name, sizeof(hero.name), "Haze");
    std::snprintf(hero.model, sizeof(hero.model), "models/heroes_staging/haze/haze.vmdl");
    std::snprintf(hero.wire_model, sizeof(hero.wire_model),
                  "models/heroes_staging/haze/haze.vmdl_c");
    sb.count = 2;
    sb.sequence = 9;
    const auto info = install_haze_rig(hero);
    // The stub offers every hands / face / extras section (an Abrams-like
    // face, Ivy's wings, a tail and Krill) so each one is exercised.
    info->detail_features =
        dolly::rig::kFeatureHands | dolly::rig::kFeatureFace | dolly::rig::kFeatureExtras;
    settle(40);
    {
        const ImVec4 top = panel.rail_drawer_rect(6), low = panel.rail_drawer_rect(7);
        require(!empty(top) && !empty(low) && top.x == 0 && low.x == 0,
                "Rig tab: both left pills must show once the scene holds a character");
        require(low.y > top.w, "Rig tab: the Rig pill does not sit below the Scene pill");
        require(std::abs(low.w - low.y - 65.0f * s) <= 1.0f &&
                    std::abs(low.z - low.x - 65.0f * s) <= 1.0f,
                "Rig tab: the closed Rig pill is not 65 x 65 px");
        const ImVec4 handle = panel.rail_tab_rect(7);
        require(!empty(handle), "Rig tab: the Rig pill has no handle");
    }
    capture("left_dual_pills_closed");
    {
        // Hover peek: the Rig pill widens 65 -> 90 px; the Scene pill stays.
        const ImVec4 low = panel.rail_drawer_rect(7);
        io.AddMousePosEvent(20.0f * s, (low.y + low.w) * .5f);
        settle(30);
        const ImVec4 peek = panel.rail_drawer_rect(7);
        require(std::abs(peek.z - peek.x - 90.0f * s) <= 1.0f &&
                    std::abs(panel.rail_drawer_rect(6).z - 65.0f * s) <= 1.0f,
                "Rig tab: the Rig pill hover peek is not 65 -> 90 px");
        io.AddMousePosEvent(-100, -100);
        settle(30);
    }

    // 3. The Scene page: one Pose summary row and Open Rig, no quick sliders.
    char quick_label[3][96]{};
    {
        const dolly::rig::Control picks[3]{dolly::rig::Control::HeadPitch,
                                           dolly::rig::Control::ArmRaiseL,
                                           dolly::rig::Control::KneeL};
        for (int at = 0; at < 3; ++at)
            std::snprintf(quick_label[at], sizeof(quick_label[at]), "%s###rig-%u-c%zu",
                          dolly::rig::control_info(picks[at]).label, hero.uid,
                          std::size_t(picks[at]));
    }
    sb.selected = 1;
    sb.sequence = 10;
    press("##rail-tab6");
    settle(40);
    require(panel.rail_scene_drawer_open() && panel.sandbox_selection() == 1,
            "Rig tab: the Scene page did not open on the character");
    for (const auto* label : quick_label)
        require(!rf::FindReadout(label, nullptr),
                "Rig tab: the Scene page still draws quick pose sliders");
    observed_actions.clear();
    ctx->NavNextActivateId = drawer()->GetID("Open Rig##sandbox-open-rig");
    frame();
    settle(40);
    require(panel.rail_rig_drawer_open() && !panel.rail_scene_drawer_open() &&
                !panel.rail_other_drawer_open(),
            "Rig tab: Open Rig did not switch to the Rig drawer");
    require(observed_actions.empty(), "Rig tab: Open Rig sent an editor action");

    // 4. The calm Rig drawer: bones shown, Quick pose groups collapsed, no
    //    scrolling, the Scene pill slid away.
    require(panel.sandbox_rig_show_bone(), "Rig tab: opening the Rig drawer did not show bones");
    for (unsigned group = 0; group < 3; ++group)
        require(!panel.sandbox_quick_group(group), "Rig tab: a Quick pose group opened expanded");
    require(find("##drawer-scroll") == nullptr, "Rig tab: the calm Rig drawer scrolls");
    for (const auto* label : quick_label)
        require(!rf::FindReadout(label, nullptr), "Rig tab: collapsed quick sliders were drawn");
    require(empty(panel.rail_drawer_rect(6)), "Rig tab: the Scene pill stayed out beside Rig");
    {
        char pitch[64];
        std::snprintf(pitch, sizeof(pitch), "Pitch###rig-%u-b%08x-0", hero.uid,
                      panel.sandbox_rig_bone_key());
        require(panel.sandbox_rig_bone_key() != 0 && rf::FindReadout(pitch, nullptr),
                "Rig tab: the Selected bone card has no Pitch slider");
    }
    capture("left_rig_drawer_calm");

    // 4b. Stage 43: Mirror and Poses sit flush right on the 18 px Show bones
    //     row (no extra height), Mirror sends action 186, and the Pose
    //     Library popup lists the six built-ins (before poses.idx exists),
    //     then the saved poses with their remove buttons (action 187).
    {
        std::error_code error;
        const auto library = std::filesystem::temp_directory_path(error) /
                             ("DollyPoseLibrary-" + std::to_string(GetTickCount64()));
        std::filesystem::remove_all(library, error);
        std::filesystem::create_directories(library, error);
        require(!error, "Rig tab: the pose library fixture folder could not be created");
        SetEnvironmentVariableA("DOLLY_POSE_LIBRARY_DIR", library.u8string().c_str());
        auto* host = drawer();
        const ImVec4 mirror = panel.sandbox_rig_rect(34), poses = panel.sandbox_rig_rect(35);
        require(!empty(mirror) && !empty(poses), "Rig tab: Mirror / Poses did not draw");
        require(std::abs((mirror.w - mirror.y) - 18.0f * s) <= 1.0f &&
                    std::abs((poses.w - poses.y) - 18.0f * s) <= 1.0f &&
                    std::abs(mirror.y - poses.y) <= .5f,
                "Rig tab: Mirror / Poses are not on one 18 px row");
        require(poses.x >= mirror.z + 4.0f * s && poses.z <= host->InnerRect.Max.x + .5f &&
                    mirror.x >= host->InnerRect.Min.x,
                "Rig tab: Mirror / Poses leave the drawer or overlap");
        observed_actions.clear();
        io.AddMousePosEvent((mirror.x + mirror.z) * .5f, (mirror.y + mirror.w) * .5f);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        bool mirrored = false;
        for (const auto& event : observed_actions)
            mirrored |= event.action == dolly::EditorAction::SceneSandboxRigMirror &&
                        event.value == 1.0 && event.pose[0] == 0.0 && event.pose[6] == 0.0;
        require(mirrored, "Rig tab: Mirror did not send action 186 for the character");
        auto pose_popup = [&]() -> ImGuiWindow* {
            return ctx->OpenPopupStack.empty() ? nullptr : ctx->OpenPopupStack.back().Window;
        };
        auto open_library = [&] {
            io.AddMousePosEvent((poses.x + poses.z) * .5f, (poses.y + poses.w) * .5f);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            settle(3);
            require(pose_popup() != nullptr, "Rig tab: Poses did not open the Pose Library");
        };
        open_library();
        auto send_from = [&](const char* id) {
            observed_actions.clear();
            auto* popup = pose_popup();
            require(popup != nullptr, "Rig tab: the Pose Library closed early");
            ctx->NavNextActivateId = popup->GetID(id);
            frame();
            for (const auto& event : observed_actions)
                if (event.action == dolly::EditorAction::SceneSandboxRigPoseLib)
                    return event;
            return ObservedAction{dolly::EditorAction::Console, -1, 0, 0, {}};
        };
        // Save current pose (the Haze fixture is posed): op 1, id 0.
        auto saved = send_from("+ Save current pose##rig-pose-save");
        require(saved.action == dolly::EditorAction::SceneSandboxRigPoseLib &&
                    saved.value == 1.0 && saved.pose[0] == 1.0 && saved.pose[1] == 0.0,
                "Rig tab: Save current pose did not send op 1");
        require(pose_popup() != nullptr, "Rig tab: saving closed the Pose Library");
        // No poses.idx yet: the built-ins still list (Arms Crossed is id 5).
        auto applied = send_from("##rig-pose-5");
        require(applied.value == 1.0 && applied.pose[0] == 0.0 && applied.pose[1] == 5.0,
                "Rig tab: a built-in pose row did not apply (op 0, id 5)");
        settle(3);
        // The desktop rewrote poses.idx with one saved pose.
        {
            std::ofstream index(library / "poses.idx", std::ios::binary | std::ios::trunc);
            index << "DLYPLIB1\t1\t7\n0\t1\tHeroic Stance\n1\t1\tAction Sprint\n"
                     "2\t1\tGuard Ready\n3\t1\tCasual Wave\n4\t1\tDramatic Look Back\n"
                     "5\t1\tArms Crossed\n100\t0\tHaze Pose 1\n";
        }
        settle(70);  // the throttled reload notices the index within a second
        open_library();
        settle(70);
        capture("rig_pose_library");
        auto removed = send_from("\xC3\x97##rig-pose-delete-100");
        require(removed.value == 1.0 && removed.pose[0] == 2.0 && removed.pose[1] == 100.0,
                "Rig tab: the saved pose remove button did not send op 2");
        require(pose_popup() != nullptr, "Rig tab: removing a pose closed the Pose Library");
        auto user = send_from("##rig-pose-100");
        require(user.pose[0] == 0.0 && user.pose[1] == 100.0,
                "Rig tab: a saved pose row did not apply");
        // A built-in row has no remove button.
        settle(3);
        open_library();
        auto none = send_from("\xC3\x97##rig-pose-delete-0");
        require(none.action != dolly::EditorAction::SceneSandboxRigPoseLib,
                "Rig tab: a built-in pose offered a remove button");
        io.AddMousePosEvent(20, 20);
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        io.AddMousePosEvent(-100, -100);
        settle(6);
        require(pose_popup() == nullptr, "Rig tab: the Pose Library did not close");
        require(panel.rail_rig_drawer_open(), "Rig tab: closing the Pose Library closed the drawer");
        SetEnvironmentVariableA("DOLLY_POSE_LIBRARY_DIR", nullptr);
        std::filesystem::remove_all(library, error);
        settle(2);
    }

    // 5. Quick pose opens as its own section (closing Selected bone); Arms
    //    opens on its own; Head & spine and Legs stay shut.
    ctx->NavNextActivateId = drawer()->GetID("Quick pose##rig-section-quick");
    frame();
    settle(10);
    require(panel.sandbox_pose_section() == 0, "Rig tab: Quick pose did not open");
    ctx->NavNextActivateId = drawer()->GetID("Arms##rig-quick-1");
    frame();
    settle(30);
    require(!panel.sandbox_quick_group(0) && panel.sandbox_quick_group(1) &&
                !panel.sandbox_quick_group(2),
            "Rig tab: Arms did not open alone");
    require(!rf::FindReadout(quick_label[0], nullptr) && rf::FindReadout(quick_label[1], nullptr) &&
                !rf::FindReadout(quick_label[2], nullptr),
            "Rig tab: the open Arms group does not show only its sliders");
    capture("left_rig_drawer_quickpose");

    // 5b. The groups are an accordion: Head & spine closes Arms, and Arms
    //     closes Head & spine again.
    ctx->NavNextActivateId = drawer()->GetID("Head & spine##rig-quick-0");
    frame();
    settle(30);
    require(panel.sandbox_quick_group(0) && !panel.sandbox_quick_group(1) &&
                !panel.sandbox_quick_group(2),
            "Rig tab: opening Head & spine did not close Arms");
    ctx->NavNextActivateId = drawer()->GetID("Arms##rig-quick-1");
    frame();
    settle(30);
    require(!panel.sandbox_quick_group(0) && panel.sandbox_quick_group(1) &&
                !panel.sandbox_quick_group(2),
            "Rig tab: opening Arms did not close Head & spine");

    // 5c. A body taller than the window (the Appearance section of a hero with
    //     forty bodygroups) scrolls under the sticky header: the header keeps
    //     its place above the scroll child, and the hairline under it shows
    //     only once the body scrolls. The Anim dock keeps its real height (its
    //     own lanes decide it, no forced height).
    {
        ctx->NavNextActivateId = drawer()->GetID("Extras##rig-section-extras");
        frame();
        settle(20);
        require(panel.sandbox_pose_section() == 3, "Rig tab: Extras did not open");
        ctx->NavNextActivateId = find("##kara-bar-tab")->GetID("##kara-mode-2");
        frame();
        settle(10);
        require(panel.timeline_mode() == 2, "Rig tab: Curves did not open");
        panel.set_dock_mode(3);
        settle(20);
        // The bar's strength: its card fill and its #tab strip, full while no drawer
        // reaches over it, 40 % under one (Kara 12-18, #fit.under; the 0.9.1
        // bar_over_alpha fade).
        auto bar_alpha = [&] {
            unsigned alpha = 0;
            if (auto* card = ImGui::FindWindowByName("##lite-timeline"))
                for (int v = 0; v < std::min(4, card->DrawList->VtxBuffer.Size); ++v)
                    alpha = std::max(alpha, (card->DrawList->VtxBuffer[v].col >> IM_COL32_A_SHIFT) & 255u);
            if (auto* strip = ImGui::FindWindowByName("##kara-bar-tab"))
                for (const auto& v : strip->DrawList->VtxBuffer)
                    alpha = std::max(alpha, (v.col >> IM_COL32_A_SHIFT) & 255u);
            return alpha;
        };
        auto* rig_host = ImGui::FindWindowByName("##rail-tab7");
        require(rig_host != nullptr, "Rig tab: the Rig drawer window is missing");
        auto* real_tab = ImGui::FindWindowByName("##kara-bar-tab");
        require(real_tab != nullptr, "Rig tab: the bar's #tab strip is missing");
        const float real_dock_y = real_tab->Pos.y;
        // Kara 12-18 (rail.js dropBottom): the drawer reaches over the dock to 12 px
        // above the window's bottom; a body taller than the window scrolls. Forty
        // one-choice bodygroups make Appearance that tall.
        info->mesh_supported = info->mesh_loaded = true;
        info->mesh_groups.clear();
        for (int g = 0; g < 40; ++g) {
            char group[48];
            std::snprintf(group, sizeof(group), "part%02d_@0_#&shown", g);
            info->mesh_groups.emplace_back(group);
        }
        info->mesh_default = info->mesh_mask = 0xFFFFFFFFFFull;
        ctx->NavNextActivateId = drawer()->GetID("Appearance##rig-section-appearance");
        frame();
        settle(40);
        auto* body = find("##drawer-scroll");
        require(body != nullptr && body->ScrollbarY,
                "Rig tab: a body taller than the window does not scroll over the bottom dock");
        const ImVec4 open = panel.rail_drawer_rect(7);
        require(open.w <= io.DisplaySize.y - 12.0f * s + .5f,
                "Rig tab: the drawer runs past 12 px above the window's bottom");
        require(open.w > real_dock_y + 100.0f * s,
                "Rig tab: the drawer stops above the bottom dock instead of reaching over it");
        const ImVec4 header = panel.rail_rig_header_rect();
        auto* host = find("##rail-tab7");
        require(!empty(header) && host != nullptr && header.y >= host->ClipRect.Min.y &&
                    header.w <= body->InnerClipRect.Min.y + .5f &&
                    header.w - header.y >= 64.0f * s,
                "Rig tab: the sticky header is clipped or overlaps the scrolling body");
        require(!panel.rail_rig_hairline() && panel.rail_rig_scroll_y() == 0.0f,
                "Rig tab: the header hairline shows before the body scrolls");
        ImGui::SetScrollY(body, 160.0f * s);
        settle(4);
        const ImVec4 still = panel.rail_rig_header_rect();
        require(panel.rail_rig_scroll_y() > 0.0f && panel.rail_rig_hairline(),
                "Rig tab: the header hairline did not show once the body scrolled");
        require(still.x == header.x && still.y == header.y && still.z == header.z &&
                    still.w == header.w && still.w <= body->InnerClipRect.Min.y + .5f,
                "Rig tab: the sticky header moved while the body scrolled");
        capture("left_rig_sticky_header");
        ImGui::SetScrollY(body, 0.0f);
        settle(4);
        require(!panel.rail_rig_hairline(), "Rig tab: the hairline stayed at the top");

        // 5c'. The drawer over the dock: the bar fades to 40 % under it, and a click
        //      inside the drawer over the dock never reaches the dock (the Anim
        //      lanes, the Curves plot). The bar is moved 300 px to the left so its
        //      lanes / plot lie under the drawer's free strip between its scrollbar
        //      and its handle (no control of the drawer there either).
        require(bar_alpha() <= 115u, "Rig tab: the bar did not fade under the drawer over it");
        auto bare_bar = [&]() {
            auto* dock = ImGui::FindWindowByName("##lite-timeline");
            require(dock != nullptr, "Rig tab: the transport is missing");
            for (float y = dock->Pos.y + dock->Size.y - 6.0f * s; y > dock->Pos.y; y -= 4.0f * s)
                for (float x = dock->Pos.x + dock->Size.x * .5f; x < dock->Pos.x + dock->Size.x;
                     x += 16.0f * s) {
                    io.AddMousePosEvent(x, y);
                    frame();
                    frame();
                    if (ctx->HoveredWindow == dock && ctx->HoveredId == 0)
                        return ImVec2(x, y);
                }
            require(false, "Rig tab: no bare transport background to drag");
            return ImVec2();
        };
        auto move_bar = [&](float dx) {
            const ImVec2 grip = bare_bar();
            io.AddMouseButtonEvent(0, true);
            frame();
            for (int step = 1; step <= 21; ++step) {
                io.AddMousePosEvent(grip.x + dx * float(step) / 21, grip.y);
                frame();
            }
            io.AddMouseButtonEvent(0, false);
            io.AddMousePosEvent(-100, -100);
            settle(30);
            require(std::abs(panel.rail_bar_offset().x - dx) <= 0.1f * std::abs(dx),
                    "Rig tab: the transport did not move by the drag");
        };
        auto dock_bar = [&]() {
            bare_bar();
            for (int click = 0; click < 2; ++click) {
                io.AddMouseButtonEvent(0, true);
                frame();
                io.AddMouseButtonEvent(0, false);
                frame();
            }
            io.AddMousePosEvent(-100, -100);
            settle(30);
            require(panel.rail_bar_offset().x == 0.0f && panel.rail_bar_offset().y == 0.0f,
                    "Rig tab: a double-click did not dock the transport again");
        };
        auto click_over_dock = [&](ImVec4 item, const char* fail) {
            const ImVec4 rig = panel.rail_drawer_rect(7), handle = panel.rail_tab_rect(7);
            const ImVec2 at(std::round(handle.x - 6.0f * s),
                            std::round((std::max(item.y, rig.y) + std::min(item.w, rig.w)) * .5f));
            require(!empty(item) && at.x > item.x + 1.0f && at.x < item.z - 1.0f &&
                        at.y > item.y + 1.0f && at.y < item.w - 1.0f && at.x > rig.x &&
                        at.x < handle.x && at.y > rig.y && at.y < rig.w,
                    fail);
            io.AddMousePosEvent(at.x, at.y);
            settle(3);
            require(ctx->HoveredWindow != nullptr && ctx->HoveredWindow->RootWindow == rig_host,
                    fail);
            observed_actions.clear();
            const int selected = panel.anim_selection_count();
            const float playhead = panel.anim_playhead_x();
            const double view0 = panel.anim_view_start(), view1 = panel.anim_view_end();
            const auto drags = panel.timeline_drags();
            for (int click = 0; click < 2; ++click) {
                io.AddMouseButtonEvent(0, true);
                frame();
                require(ctx->ActiveIdWindow == nullptr || ctx->ActiveIdWindow->RootWindow == rig_host,
                        fail);
                io.AddMouseButtonEvent(0, false);
                frame();
            }
            settle(3);
            require(observed_actions.empty() && panel.anim_selection_count() == selected &&
                        panel.anim_playhead_x() == playhead && panel.anim_view_start() == view0 &&
                        panel.anim_view_end() == view1 && panel.timeline_drags() == drags &&
                        panel.rail_rig_drawer_open(),
                    fail);
            io.AddMousePosEvent(-100, -100);
            settle(2);
        };
        {
            // The Curves plot needs a published camera graph.
            SyntheticViewer viewer;
            const auto saved_cameras = snapshot.camera_count;
            const auto saved_duration = snapshot.duration;
            const auto saved_selected = snapshot.selected_camera;
            snapshot.camera_count = 10;
            snapshot.duration = 27;
            snapshot.selected_camera = 0;
            viewer.publish(curve_packet());
            viewer.tick();
            panel.set_dock_mode(2);
            settle(30);
            require(panel.timeline_mode() == 2 && !empty(panel.curve_plot_rect(0)),
                    "Rig tab: the Curves dock drew no plot under the drawer");
            move_bar(-300.0f * s);
            require(bar_alpha() <= 115u, "Rig tab: the Curves bar did not fade under the drawer");
            click_over_dock(panel.curve_plot_rect(0),
                            "Rig tab: a click in the drawer over the Curves plot reached the plot");
            dock_bar();
            panel.set_dock_mode(3);
            settle(10);
            snapshot.camera_count = saved_cameras;
            snapshot.duration = saved_duration;
            snapshot.selected_camera = saved_selected;
        }
        settle(20);
        require(panel.timeline_mode() == 3, "Rig tab: the Anim dock did not come back");
        move_bar(-300.0f * s);
        require(bar_alpha() <= 115u, "Rig tab: the Anim bar did not fade under the drawer");
        {
            // Over the lanes themselves (right of the names column).
            ImVec4 lanes = panel.anim_rect(10);
            lanes.x = std::max(lanes.x, panel.anim_rect(9).x);
            click_over_dock(lanes, "Rig tab: a click in the drawer over the Anim lanes reached them");
        }
        dock_bar();
        // Moved clear of the drawer, the bar comes back to full strength.
        move_bar(300.0f * s);
        require(bar_alpha() >= 250u, "Rig tab: the bar stayed faded with no drawer over it");
        dock_bar();
        info->mesh_loaded = false;
        info->mesh_groups.clear();
        panel.set_sandbox_pose_section(3);
        panel.set_anim_dock_height(210.0f);
        settle(20);
        require(panel.timeline_mode() == 3, "Rig tab: Anim dock did not stay active");
        // Back to Quick pose: Arms is still the open group.
        ctx->NavNextActivateId = drawer()->GetID("Quick pose##rig-section-quick");
        frame();
        settle(30);
        require(panel.sandbox_pose_section() == 0 && panel.sandbox_quick_group(1),
                "Rig tab: Quick pose did not reopen on Arms");
    }

    // 5d. Dragging the transport up off its dock never crushes the drawer.
    {
        const ImVec4 before = panel.rail_drawer_rect(7);
        auto* dock = find("##lite-timeline");
        require(dock != nullptr, "Rig tab: the transport is missing");
        ImVec2 grip(-1, -1);
        for (float y = dock->Pos.y + dock->Size.y - 6.0f * s; y > dock->Pos.y && grip.x < 0;
             y -= 4.0f * s)
            for (float x = dock->Pos.x + dock->Size.x * .5f; x < dock->Pos.x + dock->Size.x;
                 x += 16.0f * s) {
                io.AddMousePosEvent(x, y);
                frame();
                frame();
                if (ctx->HoveredWindow == dock && ctx->HoveredId == 0) {
                    grip = ImVec2(x, y);
                    break;
                }
            }
        require(grip.x >= 0, "Rig tab: no bare transport background to drag");
        io.AddMouseButtonEvent(0, true);
        frame();
        const float lift = 420.0f * s;
        for (int step = 1; step <= 21; ++step) {
            io.AddMousePosEvent(grip.x, grip.y - lift * float(step) / 21);
            frame();
        }
        io.AddMouseButtonEvent(0, false);
        settle(40);
        require(panel.rail_bar_offset().y < -300.0f * s,
                "Rig tab: the transport did not drag up off its dock");
        const ImVec4 after = panel.rail_drawer_rect(7);
        require(std::abs(after.y - before.y) < .5f && std::abs(after.w - before.w) < .5f &&
                    after.w - after.y >= 360.0f * s,
                "Rig tab: dragging the transport up shrank the Rig drawer");
        capture("left_rig_transport_lifted");
        // A double-click on the same bare background docks it again.
        for (int click = 0; click < 2; ++click) {
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            frame();
        }
        io.AddMousePosEvent(-100, -100);
        settle(20);
        require(panel.rail_bar_offset().x == 0.0f && panel.rail_bar_offset().y == 0.0f,
                "Rig tab: a double-click did not dock the transport again");
    }

    // 6. Pick hand_L by its dot, then drag its Yaw ring.
    dolly::VisualizationView rig_view{};
    rig_view.pose = snapshot.pose;
    rig_view.horizontal_fov = snapshot.horizontal_fov;
    rig_view.width = 1920;
    rig_view.height = 1080;
    rig_view.near_plane = 1;
    auto dot = [&](std::size_t bone) {
        dolly::VisualizationPoint point{};
        const std::array<double, 3> world{info->world_origins[bone * 3],
                                          info->world_origins[bone * 3 + 1],
                                          info->world_origins[bone * 3 + 2]};
        require(dolly::project_visualization_point(rig_view, world, point),
                "Rig tab: bone dot off screen");
        return ImVec2(point.x, point.y);
    };
    auto click = [&](ImVec2 at) {
        io.AddMousePosEvent(at.x, at.y);
        settle(2);
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
    };
    // Rings outrank bone dots, so a dot under the ring of the picked bone is
    // clicked on its own side of the stroke.
    auto pick_bone = [&](std::size_t bone) {
        const ImVec2 centre = dot(bone);
        for (int radius = 0; radius <= 6; radius += 2)
            for (int turn = 0; turn < (radius ? 8 : 1); ++turn) {
                const float angle = float(turn) * 0.785398f;
                const ImVec2 at(centre.x + float(radius) * std::cos(angle),
                                centre.y + float(radius) * std::sin(angle));
                io.AddMousePosEvent(at.x, at.y);
                settle(2);
                if (panel.sandbox_ring_hover() == -1 &&
                    panel.sandbox_rig_hover_bone() == int(bone)) {
                    click(at);
                    return;
                }
            }
        require(false, "Rig tab: every point of the bone dot sits under a ring");
    };
    const std::uint32_t hand_key = dolly::rig::bone_key("hand_L");
    pick_bone(11);
    require(panel.sandbox_rig_bone_key() == hand_key && !panel.sandbox_gizmo_active(),
            "Rig tab: clicking the hand dot did not pick it");
    require(panel.sandbox_pose_section() == 4,
            "Rig tab: a viewport bone pick did not open Selected bone");
    io.AddMousePosEvent(-100, -100);
    settle(4);
    // The same rings the overlay draws: the hand origin, the character frame
    // (no live bone frames in the stub) and the published angles.
    auto rings = [&](float yaw) {
        dolly::rig::RingCamera camera{};
        for (int axis = 0; axis < 6; ++axis)
            camera.pose[axis] = snapshot.pose[std::size_t(axis)];
        camera.horizontal_fov = snapshot.horizontal_fov;
        camera.width = 1920;
        camera.height = 1080;
        ss::Transform transform{};
        require(ss::build_transform(hero, transform), "Rig tab: hero transform failed");
        const dolly::rig::Quat frame_quat{transform.quat[0], transform.quat[1], transform.quat[2],
                                          transform.quat[3]};
        const double centre[3]{info->world_origins[11 * 3], info->world_origins[11 * 3 + 1],
                               info->world_origins[11 * 3 + 2]};
        const double dx = centre[0] - camera.pose[0], dy = centre[1] - camera.pose[1],
                     dz = centre[2] - camera.pose[2];
        const double dist = std::max(8.0, std::sqrt(dx * dx + dy * dy + dz * dz));
        const double half_fov =
            std::clamp(camera.horizontal_fov, 1.0, 170.0) * 0.5 * 3.14159265358979323846 / 180.0;
        const double px_per_unit = (double(camera.width) * 0.5) / (dist * std::tan(half_fov));
        const float ring_px =
            std::clamp(float(10.0 * px_per_unit), 8.0f * s, 220.0f * s);
        dolly::rig::RingShape shape{};
        require(dolly::rig::build_rings(camera, centre, frame_quat, {0.0f, yaw, 0.0f}, ring_px,
                                        shape),
                "Rig tab: the hand rings are off screen");
        return shape;
    };
    auto grab_point = [&](const dolly::rig::RingShape& shape, int ring) {
        // The visible stroke point the picker gives to `ring` alone, farthest
        // from the other two rings.
        ImVec2 best(-1, -1);
        float best_clear = -1;
        for (int k = 0; k < dolly::rig::kRingSegments; ++k) {
            if (!shape.visible[ring][k])
                continue;
            const float x = shape.points[ring][k][0], y = shape.points[ring][k][1];
            if (dolly::rig::pick_ring(shape, x, y, dolly::rig::kRingHitPx * s) != ring)
                continue;
            float clear = 1e9f;
            for (int other = 0; other < 3; ++other)
                for (int j = 0; other != ring && j < dolly::rig::kRingSegments; ++j)
                    clear = std::min(clear, std::hypot(shape.points[other][j][0] - x,
                                                       shape.points[other][j][1] - y));
            if (clear > best_clear) {
                best_clear = clear;
                best = ImVec2(x, y);
            }
        }
        require(best.x >= 0, "Rig tab: no clear grab point on the ring");
        return best;
    };
    auto shape = rings(0.0f);
    const ImVec2 grab = grab_point(shape, 1);
    io.AddMousePosEvent(grab.x, grab.y);
    settle(3);
    require(panel.sandbox_ring_hover() == 1, "Rig tab: hovering the Yaw ring did not light it");
    observed_actions.clear();
    const auto sets_before = dolly::scene_sandbox_runtime::bone_override_sets;
    const auto clears_before = dolly::scene_sandbox_runtime::bone_override_clears;
    io.AddMouseButtonEvent(0, true);
    frame();
    require(panel.sandbox_ring_active() && !panel.sandbox_gizmo_active() &&
                panel.sandbox_ring_angles().w == 1.0f,
            "Rig tab: pressing the Yaw ring did not start its drag");
    require(dolly::scene_sandbox_runtime::bone_override_sets > sets_before && dolly::scene_sandbox_runtime::bone_override_uid == hero.uid &&
                dolly::scene_sandbox_runtime::bone_override_key == hand_key,
            "Rig tab: the ring drag did not take the runtime bone override");
    // A twin of the overlay's drag math, fed the same pointer path.
    dolly::rig::RingDrag twin{};
    require(dolly::rig::ring_drag_begin(shape, 1, grab.x, grab.y, twin),
            "Rig tab: twin ring drag failed");
    double turned = dolly::rig::ring_drag_update(twin, grab.x, grab.y);
    frame();
    for (int step = 1; step <= 8; ++step) {
        const float x = grab.x + twin.tangent[0] * 4.0f * float(step);
        const float y = grab.y + twin.tangent[1] * 4.0f * float(step);
        io.AddMousePosEvent(x, y);
        frame();
        turned = dolly::rig::ring_drag_update(twin, x, y);
    }
    const float expected = dolly::rig::ring_value(0.0f, turned, 1.0, false);
    settle(16);
    const ImVec4 live = panel.sandbox_ring_angles();
    // The overlay projects its own rings, so allow 1 % against the twin.
    require(std::abs(expected) > 5.0f &&
                std::abs(live.y - expected) <= .01f * std::abs(expected) + 1e-3f &&
                live.x == 0.0f && live.z == 0.0f,
            "Rig tab: the Yaw ring drag did not turn yaw alone by the pointer path");
    const float yaw = live.y;
    require(std::abs(dolly::scene_sandbox_runtime::bone_override_angles[1] - yaw) < 1e-3f,
            "Rig tab: the runtime override does not carry the live yaw");
    require(observed_actions.empty(), "Rig tab: the ring drag sent actions before release");
    require(panel.rail_chrome_alpha() < .35f, "Rig tab: the chrome did not fade during the drag");
    capture("viewport_bone_rotate_gizmo");
    io.AddMouseButtonEvent(0, false);
    frame();
    require(observed_actions.size() == 1 &&
                observed_actions[0].action == dolly::EditorAction::SceneSandboxRigBone &&
                observed_actions[0].value == 1.0 &&
                observed_actions[0].pose[0] == double(hand_key) &&
                std::abs(observed_actions[0].pose[2] - double(yaw)) < 1e-6 &&
                observed_actions[0].pose[1] == 0.0 && observed_actions[0].pose[3] == 0.0,
            "Rig tab: the release did not commit one SceneSandboxRigBone");
    require(!panel.sandbox_ring_active() && dolly::scene_sandbox_runtime::bone_override_clears == clears_before,
            "Rig tab: the override was not held after the release");
    // DLYRIG01 reflects the commit: the hold ends.
    {
        auto poses = std::make_shared<dolly::rig::PoseConfig>(*dolly::rig_pose_stub);
        poses->sequence += 1;
        poses->entries[0].pose.set_bone(hand_key, {0.0f, yaw, 0.0f});
        dolly::rig_pose_stub = poses;
    }
    settle(2);
    require(dolly::scene_sandbox_runtime::bone_override_clears == clears_before + 1,
            "Rig tab: the held override did not end when the commit published");
    settle(20);
    require(panel.rail_chrome_alpha() > .9f, "Rig tab: the chrome did not come back");

    // 7. Esc mid-drag restores the published yaw and sends nothing.
    shape = rings(yaw);
    const ImVec2 again = grab_point(shape, 1);
    io.AddMousePosEvent(again.x, again.y);
    settle(3);
    observed_actions.clear();
    io.AddMouseButtonEvent(0, true);
    frame();
    require(panel.sandbox_ring_active(), "Rig tab: the second Yaw drag did not start");
    for (int step = 1; step <= 6; ++step) {
        io.AddMousePosEvent(again.x + 5.0f * float(step), again.y - 3.0f * float(step));
        frame();
    }
    const auto clears_mid = dolly::scene_sandbox_runtime::bone_override_clears;
    io.AddKeyEvent(ImGuiKey_Escape, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Escape, false);
    frame();
    io.AddMouseButtonEvent(0, false);
    settle(3);
    require(!panel.sandbox_ring_active() && observed_actions.empty() &&
                dolly::scene_sandbox_runtime::bone_override_clears > clears_mid &&
                std::abs(panel.sandbox_ring_angles().y - yaw) < 1e-3f,
            "Rig tab: Esc did not cancel the ring drag back to the published yaw");
    require(panel.rail_rig_drawer_open(), "Rig tab: Esc during a ring drag closed the drawer");

    // 8. Rig drawer priority: no object gizmo, the ball dot at the feet wins.
    pick_bone(19);
    require(!panel.sandbox_gizmo_active() &&
                panel.sandbox_rig_bone_key() == dolly::rig::bone_key("ball_L") &&
                observed_actions.empty(),
            "Rig tab: the object gizmo beat a bone dot in the Rig drawer");
    pick_bone(11);
    require(panel.sandbox_rig_bone_key() == hand_key, "Rig tab: re-picking the hand failed");

    // 9. Middle-mouse orbit around the torso (pelvis-head midpoint).
    double torso[3]{};
    for (int axis = 0; axis < 3; ++axis)
        torso[axis] = .5 * (double(info->world_origins[1 * 3 + axis]) +
                            double(info->world_origins[7 * 3 + axis]));
    const ImVec2 stage(1300.0f, 300.0f);
    io.AddMousePosEvent(stage.x, stage.y);
    settle(3);
    dolly::orbit_steps.clear();
    io.AddMouseButtonEvent(2, true);
    frame();
    require(panel.sandbox_orbit_active() && dolly::orbit_steps.empty(),
            "Rig tab: the middle mouse did not start an orbit");
    io.AddMousePosEvent(stage.x + 20.0f, stage.y);
    frame();
    require(dolly::orbit_steps.size() == 1, "Rig tab: the orbit drag sent no step");
    {
        const auto& step = dolly::orbit_steps.back();
        require(step.has_pivot && std::abs(step.pivot[0] - torso[0]) < 1e-3 &&
                    std::abs(step.pivot[1] - torso[1]) < 1e-3 &&
                    std::abs(step.pivot[2] - torso[2]) < 1e-3,
                "Rig tab: the orbit pivot is not the torso");
        require(std::abs(step.yaw + 20.0 * dolly::kOrbitDegreesPerPixel / double(s)) < 1e-9 &&
                    step.pitch == 0.0 && step.aim > 0.0 && step.zoom == 1.0 &&
                    step.pan[0] == 0.0 && step.pan[1] == 0.0 && step.pan[2] == 0.0,
                "Rig tab: the orbit step is not a -0.3 deg/px yaw turn");
    }
    // Shift pans: the pivot travels with the grab.
    io.AddKeyEvent(ImGuiMod_Shift, true);
    frame();
    require(dolly::orbit_steps.size() == 1, "Rig tab: Shift alone moved the orbit");
    io.AddMousePosEvent(stage.x + 20.0f, stage.y + 30.0f);
    frame();
    require(dolly::orbit_steps.size() == 2, "Rig tab: the Shift pan sent no step");
    {
        const auto& step = dolly::orbit_steps.back();
        const ImVec4 pivot = panel.sandbox_orbit_pivot();
        const double length = std::sqrt(step.pan[0] * step.pan[0] + step.pan[1] * step.pan[1] +
                                         step.pan[2] * step.pan[2]);
        require(step.yaw == 0.0 && step.pitch == 0.0 && length > 1.0 && pivot.w == 1.0f &&
                    std::abs(pivot.x - float(torso[0] + step.pan[0])) < 1e-2f &&
                    std::abs(pivot.z - float(torso[2] + step.pan[2])) < 1e-2f,
                "Rig tab: Shift + middle mouse did not pan the pivot");
    }
    io.AddKeyEvent(ImGuiMod_Shift, false);
    io.AddMouseButtonEvent(2, false);
    settle(2);
    require(!panel.sandbox_orbit_active(), "Rig tab: the orbit outlived the middle mouse");
    // The wheel dollies over the stage, never over the drawer.
    dolly::orbit_steps.clear();
    io.AddMouseWheelEvent(0.0f, 1.0f);
    frame();
    require(dolly::orbit_steps.size() == 1 &&
                std::abs(dolly::orbit_steps[0].zoom - dolly::orbit_zoom_factor(1.0, 1.0)) < 1e-12 &&
                dolly::orbit_steps[0].zoom < 1.0 && dolly::orbit_steps[0].yaw == 0.0,
            "Rig tab: the wheel did not dolly toward the pivot");
    const ImVec4 open = panel.rail_drawer_rect(7);
    io.AddMousePosEvent((open.x + open.z) * .5f, (open.y + open.w) * .5f);
    settle(3);
    dolly::orbit_steps.clear();
    io.AddMouseWheelEvent(0.0f, 1.0f);
    frame();
    io.AddMouseButtonEvent(2, true);
    frame();
    io.AddMousePosEvent((open.x + open.z) * .5f + 20.0f, (open.y + open.w) * .5f);
    frame();
    io.AddMouseButtonEvent(2, false);
    frame();
    require(dolly::orbit_steps.empty() && !panel.sandbox_orbit_active(),
            "Rig tab: the wheel or middle mouse over the drawer moved the camera");
    io.AddMousePosEvent(-100, -100);
    settle(4);

    // 9b. The Clips page: search, category counts, favorites, the live hover
    //     and keyboard preview, click to apply, the mini controls, Freeze to
    //     pose streaming and the All heroes & shared scope.
    {
        namespace sr = dolly::scene_sandbox_runtime;
        const auto clip_dir = std::filesystem::temp_directory_path() / "dolly_rail_clip_favorites";
        std::error_code clip_error;
        std::filesystem::remove_all(clip_dir, clip_error);
        std::filesystem::create_directories(clip_dir, clip_error);
        std::snprintf(sb.cache_dir.data(), sb.cache_dir.size(), "%s",
                      clip_dir.u8string().c_str());
        sb.sequence = 21;
        auto make_row = [](const char* stem, const char* name, int category, float duration,
                           bool looping, bool additive, const char* owner) {
            sr::ClipRow row;
            row.path = std::string(owner[0] ? "models/heroes_wip/abrams/clips/"
                                            : "models/heroes_staging/haze/clips/") +
                       stem + ".vnmclip_c";
            std::uint32_t hash = 2166136261u;  // vnmclip::clip_id (FNV-1a 32)
            for (char c : row.path)
                hash = (hash ^ std::uint8_t(std::tolower(static_cast<unsigned char>(c)))) *
                       16777619u;
            row.id = hash;
            row.category = std::uint8_t(category);
            row.duration = duration;
            row.frames = std::uint32_t(duration * 30.0f) + 1;
            row.looping = looping;
            row.additive = additive;
            row.own = !owner[0];
            row.name = name;
            row.owner = owner;
            row.haystack = name;
            for (auto& c : row.haystack)
                c = char(std::tolower(static_cast<unsigned char>(c)));
            row.haystack += std::string(" ") + owner + " " + stem;
            for (auto& c : row.haystack)
                c = char(std::tolower(static_cast<unsigned char>(c)));
            return row;
        };
        auto own = std::make_shared<sr::ClipCatalog>();
        own->model = "models/heroes_staging/haze/haze.vmdl";
        own->ready = true;
        const struct {
            const char *stem, *name;
            int category;
            float duration;
            bool looping, additive;
        } own_rows[]{
            {"idle_stand", "Idle Stand", 0, 3.33f, true, false},
            {"out_of_combat_run_n", "Out Of Combat Run N", 1, 0.73f, true, false},
            {"sprint_n", "Sprint N", 1, 0.63f, true, false},
            {"jump_start", "Jump Start", 1, 0.40f, false, false},
            {"shoot_primary", "Shoot Primary", 2, 0.27f, false, true},
            {"reload", "Reload", 2, 1.60f, false, true},
            {"ability_sleep_dagger", "Ability Sleep Dagger", 3, 0.87f, false, false},
            {"ability_bullet_dance_loop", "Ability Bullet Dance Loop", 3, 1.20f, true, false},
            {"melee_light_a", "Melee Light A", 4, 0.83f, false, false},
            {"melee_light_b", "Melee Light B", 4, 0.80f, false, false},
            {"melee_heavy_hold", "Melee Heavy Hold", 4, 1.40f, true, false},
            {"hideout_wave", "Hideout Wave", 5, 2.50f, false, false},
            {"death_back", "Death Back", 6, 1.97f, false, false},
        };
        for (const auto& r : own_rows)
            own->rows.push_back(
                make_row(r.stem, r.name, r.category, r.duration, r.looping, r.additive, ""));
        own->own_count = std::uint32_t(own->rows.size());
        auto all = std::make_shared<sr::ClipCatalog>(*own);
        all->shared = true;
        // A shared additive-only aim layer (ADDITIVE) and a one-frame pose
        // (STATIC) for the Browse clips status badges.
        all->rows.push_back(make_row("aim_matrix_add", "Aim Matrix", 2, 1.00f, true, true,
                                     "Shared"));
        all->rows.back().additive_only = true;
        all->rows.push_back(make_row("pose_victory", "Pose Victory", 5, 0.0f, false, false,
                                     "Shared"));
        all->rows.push_back(make_row("melee_light_a", "Melee Light A", 4, 0.90f, false, false,
                                     "Abrams"));
        all->rows.push_back(
            make_row("ability_charge_start", "Ability Charge Start", 3, 0.53f, false, false,
                     "Abrams"));
        all->rows.push_back(make_row("run_n", "Run N", 1, 0.70f, true, false, "Shared"));
        sr::clip_catalog_stub = own;
        sr::clip_catalog_shared_stub = all;
        sr::clip_catalog_shared_asked = false;
        sr::clip_preview_uid = sr::clip_preview_id = 0;
        sr::clip_preview_sets = sr::clip_preview_clears = 0;
        sr::clip_status_live = false;

        auto host = [&]() { return find("##rail-tab7"); };
        auto pick_rig_tab = [&](int idx) {
            ctx->NavNextActivateId =
                ImHashData(&idx, sizeof(idx), host()->GetID("##sandbox-rig-pages"));
            frame();
        };
        pick_rig_tab(1);
        settle(20);
        require(sr::clip_catalog_model == hero.model && !sr::clip_catalog_shared_asked,
                "Clips: the page did not ask for the character's own catalog");
        require(panel.sandbox_clip_visible() == own->rows.size(),
                "Clips: the list does not show every own clip");
        const ImVec4 list = panel.sandbox_clip_rect(2), first = panel.sandbox_clip_rect(0);
        const ImVec4 open_rect = panel.rail_drawer_rect(7);
        require(!empty(list) && !empty(first) && list.x >= open_rect.x &&
                    list.z <= open_rect.z - 12.0f * s && list.w <= open_rect.w &&
                    std::abs((first.w - first.y) - 28.0f * s) <= 1.0f,
                "Clips: the list is clipped or its rows are not 28 px");
        require(std::abs((list.z - list.x) - 360.0f * s) <= 1.5f,
                "Clips: the list does not fill the 360 px content width");

        // Multi-token search: "light melee a" finds Melee Light A only.
        // The search field sits 8 + 30 + 8 px above the list (30 px tall).
        io.AddMousePosEvent(list.x + 40.0f * s, list.y - 61.0f * s);
        settle(2);
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        io.AddMousePosEvent(-100, -100);
        frame();
        io.AddInputCharactersUTF8("light melee a");
        settle(3);
        require(panel.sandbox_clip_visible() == 1, "Clips: the multi-token search did not narrow");
        io.AddKeyEvent(ImGuiMod_Ctrl, true);
        io.AddKeyEvent(ImGuiKey_A, true);
        frame();
        io.AddKeyEvent(ImGuiKey_A, false);
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
        io.AddKeyEvent(ImGuiKey_Backspace, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Backspace, false);
        io.AddKeyEvent(ImGuiKey_Enter, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Enter, false);
        settle(3);
        require(panel.sandbox_clip_visible() == own->rows.size() && observed_actions.empty(),
                "Clips: clearing the search did not bring every clip back");
        // Category: Melee (index 2 + 4).
        panel.set_sandbox_clip_category(2 + 4);
        settle(2);
        require(panel.sandbox_clip_visible() == 3, "Clips: the Melee category is not 3 clips");
        panel.set_sandbox_clip_category(0);
        settle(2);

        // Hover: nothing before the 80 ms delay, then the first row previews.
        const auto& row0 = own->rows[0];
        const ImVec2 row_centre((first.x + first.z) * .5f, (first.y + first.w) * .5f);
        observed_actions.clear();
        io.AddMousePosEvent(row_centre.x, row_centre.y);
        frame();
        frame();
        require(sr::clip_preview_id == 0, "Clips: the hover preview started before 80 ms");
        settle(8);
        require(sr::clip_preview_uid == hero.uid && sr::clip_preview_id == row0.id &&
                    sr::clip_preview_time < 0.0f,
                "Clips: hovering a row did not preview it live");
        // Leaving the list ends the preview and records nothing.
        const auto clears = sr::clip_preview_clears;
        io.AddMousePosEvent(-100, -100);
        settle(3);
        require(sr::clip_preview_id == 0 && sr::clip_preview_clears == clears + 1 &&
                    observed_actions.empty(),
                "Clips: leaving the list did not snap the preview back");
        // Up / Down walk the list and preview at once; leaving ends it.
        io.AddMousePosEvent(row_centre.x, row_centre.y);
        settle(2);
        io.AddKeyEvent(ImGuiKey_DownArrow, true);
        frame();
        io.AddKeyEvent(ImGuiKey_DownArrow, false);
        frame();
        io.AddKeyEvent(ImGuiKey_DownArrow, true);
        frame();
        io.AddKeyEvent(ImGuiKey_DownArrow, false);
        settle(2);
        require(panel.sandbox_clip_cursor() == 1 && sr::clip_preview_id == own->rows[1].id,
                "Clips: Down did not preview the next row");
        io.AddMousePosEvent(-100, -100);
        settle(3);
        require(sr::clip_preview_id == 0 && observed_actions.empty(),
                "Clips: the keyboard preview outlived the pointer leaving");

        // Favorite star: gold, persisted next to the prop favorites.
        const ImVec4 star = panel.sandbox_clip_rect(1);
        io.AddMousePosEvent((star.x + star.z) * .5f, (star.y + star.w) * .5f);
        settle(2);
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        settle(2);
        require(panel.sandbox_clip_favorite(row0.id) && observed_actions.empty(),
                "Clips: the star did not favorite the clip");
        {
            std::ifstream saved(clip_dir / "clip_favorites.txt");
            std::string header, line;
            std::getline(saved, header);
            std::getline(saved, line);
            char hex[12];
            std::snprintf(hex, sizeof(hex), "%08x", row0.id);
            require(header == "DLYCLIPFAV 1" && line.rfind(hex, 0) == 0 &&
                        line.find(row0.path) != std::string::npos,
                    "Clips: the favorite was not saved to clip_favorites.txt");
        }
        panel.set_sandbox_clip_category(1);
        settle(2);
        require(panel.sandbox_clip_visible() == 1, "Clips: Favorites does not list the star");
        panel.set_sandbox_clip_category(0);
        settle(2);

        // Click applies the melee clip: one SceneSandboxRigClip, Loop and In
        // place on, from 0 s at 1x.
        const auto& melee = own->rows[8];
        const ImVec2 melee_at(row_centre.x, first.y + 8.5f * (first.w - first.y));
        io.AddMousePosEvent(melee_at.x, melee_at.y);
        settle(8);
        require(sr::clip_preview_id == melee.id, "Clips: hovering the melee row did not preview");
        observed_actions.clear();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        settle(2);
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneSandboxRigClip &&
                    observed_actions[0].value == 1.0 &&
                    observed_actions[0].pose[0] == double(melee.id) &&
                    observed_actions[0].pose[1] == 0.0 && observed_actions[0].pose[2] == 1.0 &&
                    observed_actions[0].pose[3] == 3.0 && observed_actions[0].pose[4] == 0.0,
                "Clips: a click did not apply the clip as one action");
        require(sr::clip_preview_id == 0,
                "Clips: the applied clip is still previewed over itself");
        // DLYRIG01 publishes it; the runtime shows 0.42 s of 0.83 s.
        {
            auto poses = std::make_shared<dolly::rig::PoseConfig>(*dolly::rig_pose_stub);
            poses->sequence += 1;
            auto& clip = poses->entries[0].pose.clip;
            clip.id = melee.id;
            clip.time = 0.0f;
            clip.speed = 1.0f;
            clip.loop = clip.in_place = true;
            clip.paused = false;
            dolly::rig_pose_stub = poses;
        }
        sr::clip_status_stub = {};
        sr::clip_status_stub.uid = hero.uid;
        sr::clip_status_stub.clip_id = melee.id;
        sr::clip_status_stub.time = 0.42f;
        sr::clip_status_stub.duration = 0.83f;
        sr::clip_status_stub.frames = 26;
        sr::clip_status_stub.matched = 24;
        sr::clip_status_live = true;
        io.AddMousePosEvent(row_centre.x, first.y + 5.5f * (first.w - first.y));
        settle(10);
        capture("left_rig_clips_browser");

        // Pause keeps the shown time and sets the paused flag (its own step).
        observed_actions.clear();
        io.AddMousePosEvent(-100, -100);
        settle(3);
        ctx->NavNextActivateId = drawer()->GetID("Pause##sandbox-clip-play");
        frame();
        settle(2);
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneSandboxRigClip &&
                    observed_actions[0].pose[0] == double(melee.id) &&
                    std::abs(observed_actions[0].pose[1] - 0.42) < 1e-6 &&
                    observed_actions[0].pose[3] == 7.0 && observed_actions[0].pose[4] == 0.0,
                "Clips: Pause did not hold the shown frame");
        // Tie motion on (in_place off): one step that keeps Loop.
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Tie motion###sandbox-clip-in-place");
        frame();
        settle(2);
        require(observed_actions.size() == 1 && observed_actions[0].pose[3] == 1.0,
                "Clips: In place did not toggle on its own");

        // Freeze to pose: the runtime solves, then one event per bone in
        // order with one token; the last slot is the commit.
        observed_actions.clear();
        sr::clip_freeze_requested = 0;
        ctx->NavNextActivateId = drawer()->GetID("Freeze to pose##sandbox-clip-freeze");
        frame();
        settle(2);
        require(sr::clip_freeze_requested == hero.uid && panel.sandbox_clip_freezing() &&
                    observed_actions.empty(),
                "Clips: Freeze to pose did not ask the runtime for the shown frame");
        sr::clip_freeze_stub.clear();
        for (const char* bone : {"pelvis", "spine_1", "arm_upper_R"}) {
            dolly::rig::BoneOverride o;
            o.key = dolly::rig::bone_key(bone);
            o.angles = {5.0f, -10.0f, 2.5f};
            sr::clip_freeze_stub.push_back(o);
        }
        sr::clip_freeze_ready = true;
        settle(3);
        require(!panel.sandbox_clip_freezing() && observed_actions.size() == 3,
                "Clips: the frozen bones were not streamed");
        for (std::size_t slot = 0; slot < 3; ++slot) {
            const auto& a = observed_actions[slot];
            require(a.action == dolly::EditorAction::SceneSandboxRigFreeze && a.value == 1.0 &&
                        a.pose[0] == observed_actions[0].pose[0] && a.pose[0] >= 1.0 &&
                        a.pose[1] == double(slot) && a.pose[2] == 3.0 &&
                        a.pose[3] == double(sr::clip_freeze_stub[slot].key) &&
                        a.pose[4] == 5.0 && a.pose[5] == -10.0 && a.pose[6] == 2.5,
                    "Clips: a frozen bone event is out of order or wrong");
        }
        // Clear: one RigClip with id 0 (once the freeze's optimistic stop
        // times out; the stub publication still carries the clip).
        settle(100);
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Clear##sandbox-clip-clear");
        frame();
        settle(2);
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneSandboxRigClip &&
                    observed_actions[0].pose[0] == 0.0,
                "Clips: Clear did not stop the clip");

        // All heroes and shared: another hero's and the shared clips join.
        ctx->NavNextActivateId = drawer()->GetID("All heroes and shared##sandbox-clip-scope");
        frame();
        settle(4);
        require(sr::clip_catalog_shared_asked &&
                    panel.sandbox_clip_visible() == all->rows.size(),
                "Clips: All heroes & shared did not list the shared catalog");
        // Ready for the capture: Abrams' melee hovered (owner tag visible).
        {
            const ImVec4 list_now = panel.sandbox_clip_rect(2);
            auto* list_window = find("##sandbox-clip-list");
            require(list_window != nullptr, "Clips: the list child is missing");
            ImGui::SetScrollY(list_window, 1e6f);
            settle(3);
            io.AddMousePosEvent((list_now.x + list_now.z) * .5f, list_now.w - 14.0f * s - 28.0f * s);
            settle(10);
            require(sr::clip_preview_id != 0 && sr::clip_preview_uid == hero.uid,
                    "Clips: hovering a shared clip did not preview it");
        }
        capture("left_rig_clips_all_heroes");

        // 9c. Browse clips: the compact floating popup (facet rail, list and
        //     the bottom deck) and its 3D Preview column. Facet counts and
        //     status badges, live hover / selection / keyboard previews with
        //     no editor action, the stick figure, orbit, Apply, Freeze to pose
        //     and every way it closes (X, Escape, deselection, a cancel with
        //     no ImGui context), at 720p, 1080p, 1440p and 4K.
        {
            auto click_at = [&](float x, float y) {
                io.AddMousePosEvent(x, y);
                settle(2);
                io.AddMouseButtonEvent(0, true);
                frame();
                io.AddMouseButtonEvent(0, false);
                settle(2);  // the filters rebuild the frame after the click
            };
            auto click = [&](const ImVec4& r) {
                click_at(std::round((r.x + r.z) * .5f), std::round((r.y + r.w) * .5f));
            };
            auto open_popup = [&]() {
                io.AddMousePosEvent(-100, -100);
                settle(2);
                ctx->NavNextActivateId =
                    drawer()->GetID("Browse clips##sandbox-clip-browse");
                frame();
                settle(6);
            };
            auto whole = [](float v) { return std::abs(v - std::round(v)) < 1e-3f; };
            observed_actions.clear();
            const auto sets_before = sr::clip_preview_sets;
            open_popup();
            require(panel.clip_popup_open() && panel.rail_drawers_open(),
                    "Browse clips: the button did not open the popup");
            // Kara clips-window.js: opens as fixed 3-column 900 x 580 with always-visible 3D preview.
            const ImVec4 win = panel.clip_popup_widget_rect(0);
            const ImVec4 rig_drawer = panel.rail_drawer_rect(7);
            require(!empty(win) && win.x >= 0 && win.y >= 0 && win.z <= 1920 &&
                        win.w <= 1080,
                    "Browse clips: the popup is off screen");
            require(panel.clip_popup_preview_open() &&
                        std::abs((win.z - win.x) - std::round(900 * s)) <= 1.0f &&
                        std::abs((win.w - win.y) - std::round(580 * s)) <= 1.0f &&
                        whole(win.x) && whole(win.y) && whole(win.z) &&
                        whole(win.w),
                    "Browse clips: the popup does not open at 900 x 580 on whole pixels");
            require(win.x >= rig_drawer.z || win.z <= rig_drawer.x,
                    "Browse clips: the popup covers the Rig drawer");
            {
                const ImVec4 list_rect = panel.clip_popup_widget_rect(3);
                const ImVec4 deck = panel.clip_popup_widget_rect(42);
                const ImVec4 canvas = panel.clip_popup_widget_rect(6);
                require(!empty(canvas),
                        "Browse clips: the 3D preview canvas is missing");
                // Kara clips-window.js: the deck sits under the 3D view in the
                // preview column, right of the list.
                require(!empty(deck) && deck.y > canvas.w && deck.x == canvas.x &&
                            deck.x > list_rect.z && deck.z <= win.z && deck.w < win.w,
                        "Browse clips: the deck does not sit under the 3D view");
                capture("stage40_browse_clips_compact_warp");
            }
            require(panel.clip_popup_rect().z > panel.clip_popup_rect().x,
                    "Browse clips: the scene overlay does not know the popup rect");
            // All heroes & shared carried over from the drawer: every row,
            // one status each.
            require(panel.clip_popup_visible() == all->rows.size() &&
                        panel.clip_popup_badge_count(0) == int(all->rows.size()) &&
                        panel.clip_popup_badge_count(1) == int(own->rows.size()) &&
                        panel.clip_popup_badge_count(2) == 3 &&
                        panel.clip_popup_badge_count(3) == 1 &&
                        panel.clip_popup_badge_count(4) == 1,
                    "Browse clips: OK / RETARGET / ADDITIVE / STATIC counts are wrong");
            require(panel.clip_popup_category_count(0) == int(all->rows.size()) &&
                        panel.clip_popup_category_count(1 + 4) == 4,
                    "Browse clips: the category counts are wrong");
            require(observed_actions.empty(), "Browse clips: opening sent an editor action");
            // Panes sit inside the window, rows are 28 px whole pixels.
            const ImVec4 list_rect = panel.clip_popup_widget_rect(3);
            const ImVec4 canvas = panel.clip_popup_widget_rect(6);
            const ImVec4 first_row = panel.clip_popup_widget_rect(4);
            // Kara .cw-view: the stage is 286 x 222 at the top of its column.
            require(!empty(list_rect) && !empty(canvas) && list_rect.x > win.x &&
                        canvas.z < win.z && canvas.x > list_rect.z && list_rect.w < win.w &&
                        canvas.w < win.w && canvas.y < list_rect.y + 1.0f &&
                        std::abs((canvas.z - canvas.x) - std::round(286 * s)) <= 1.0f &&
                        std::abs((canvas.w - canvas.y) - std::round(222 * s)) <= 1.0f,
                    "Browse clips: a pane spills out of the popup or the stage is not 286 x 222");
            require(std::abs((first_row.w - first_row.y) - std::round(28 * s)) <= 0.5f &&
                        whole(first_row.x) && whole(first_row.y),
                    "Browse clips: list rows are not 28 px on whole pixels");

            // Status facet: RETARGET lists the three retargeted clips; the
            // category counts follow it.
            click(panel.clip_popup_widget_rect(20 + 2));
            require(panel.clip_popup_visible() == 3 && panel.clip_popup_category_count(0) == 3,
                    "Browse clips: the RETARGET status did not filter");
            click(panel.clip_popup_widget_rect(20));
            // Category: Melee (facet 1 + 4) is three own clips and Abrams'.
            click(panel.clip_popup_widget_rect(12 + 5));
            require(panel.clip_popup_visible() == 4, "Browse clips: Melee is not 4 clips");
            click(panel.clip_popup_widget_rect(12));
            require(panel.clip_popup_visible() == all->rows.size(),
                    "Browse clips: All did not bring every clip back");
            // Scope: This hero lists the own clips only.
            click(panel.clip_popup_widget_rect(9));
            settle(2);
            require(panel.clip_popup_visible() == own->rows.size(),
                    "Browse clips: This hero did not list the own clips");
            click(panel.clip_popup_widget_rect(10));
            settle(2);
            require(panel.clip_popup_visible() == all->rows.size(),
                    "Browse clips: All heroes & shared did not come back");
            // Favorites toggle: the starred Idle Stand only.
            click(panel.clip_popup_widget_rect(11));
            require(panel.clip_popup_visible() == 1, "Browse clips: Favorites is not one clip");
            click(panel.clip_popup_widget_rect(11));
            // Real typing: "light melee a" finds both Melee Light A clips; the
            // field's x clears it.
            click(panel.clip_popup_widget_rect(7));
            io.AddInputCharactersUTF8("light melee a");
            settle(3);
            require(panel.clip_popup_visible() == 2,
                    "Browse clips: the multi-word search did not narrow");
            {
                const ImVec4 field = panel.clip_popup_widget_rect(7);
                click_at(field.z - 18.0f * s, (field.y + field.w) * .5f);
                settle(2);
            }
            require(panel.clip_popup_visible() == all->rows.size(),
                    "Browse clips: the clear button did not empty the search");
            require(observed_actions.empty(), "Browse clips: filtering sent an editor action");

            // Hover: after 80 ms the row is the focus, previewed live in game
            // on the popup's clock (a held time, In place) and on the stick
            // figure. No editor action.
            const ImVec4 row = panel.clip_popup_widget_rect(4);
            const ImVec2 row_centre((row.x + row.z) * .5f, (row.y + row.w) * .5f);
            const float row_h = row.w - row.y;
            io.AddMousePosEvent(row_centre.x, row_centre.y);
            frame();
            require(panel.clip_popup_focus() != own->rows[0].id ||
                        sr::clip_preview_id != own->rows[0].id,
                    "Browse clips: the hover preview started before 80 ms");
            settle(10);
            require(panel.clip_popup_focus() == own->rows[0].id &&
                        sr::clip_preview_uid == hero.uid && sr::clip_preview_id == own->rows[0].id &&
                        sr::clip_preview_time >= 0.0f && sr::clip_preview_in_place == 1 &&
                        sr::clip_preview_sets > sets_before,
                    "Browse clips: hovering a row did not preview it in game");
            require(sr::clip_pose_last_id == own->rows[0].id && sr::clip_pose_last_in_place,
                    "Browse clips: the stick figure did not sample the hovered clip");
            {
                const unsigned bones = panel.clip_popup_stick_bones();
                require(bones >= 20 && bones < info->names.size(),
                        "Browse clips: the stick figure did not drop the root and helpers");
                const ImVec4 last = panel.clip_popup_joint(0);
                require(unsigned(last.w) == bones,
                        "Browse clips: not every stick joint projected");
                for (unsigned kept = 0; kept < bones; ++kept) {
                    const ImVec4 j = panel.clip_popup_joint(kept);
                    require(std::isfinite(j.x) && std::isfinite(j.y) && j.z == 1.0f &&
                                j.x > canvas.x && j.x < canvas.z && j.y > canvas.y &&
                                j.y < canvas.w,
                            "Browse clips: a stick joint left the canvas");
                }
            }
            // The clock runs: a later frame samples a later time.
            {
                const double before = panel.clip_popup_clock();
                settle(6);
                require(panel.clip_popup_clock() > before,
                        "Browse clips: the preview clock does not run");
            }
            require(observed_actions.empty(), "Browse clips: hovering sent an editor action");
            // Off the list: the committed melee clip shows by itself again.
            const auto clears = sr::clip_preview_clears;
            io.AddMousePosEvent((win.x + win.z) * .5f, win.y + 8.0f * s);
            settle(3);
            require(sr::clip_preview_id == 0 && sr::clip_preview_clears == clears + 1 &&
                        panel.clip_popup_focus() == melee.id,
                    "Browse clips: leaving the row did not restore the active clip");
            // Click selects (no action) and previews at once; Down walks.
            click_at(row_centre.x, row_centre.y + row_h);
            require(panel.clip_popup_selected() == own->rows[1].id &&
                        sr::clip_preview_id == own->rows[1].id && observed_actions.empty(),
                    "Browse clips: a click did not select and preview the row");
            io.AddKeyEvent(ImGuiKey_DownArrow, true);
            frame();
            io.AddKeyEvent(ImGuiKey_DownArrow, false);
            io.AddMousePosEvent((win.x + win.z) * .5f, win.y + 8.0f * s);
            settle(3);
            require(panel.clip_popup_selected() == own->rows[2].id &&
                        sr::clip_preview_id == own->rows[2].id && observed_actions.empty(),
                    "Browse clips: Down did not move the selection and preview");

            // Orbit: drag turns, the wheel zooms (and never dollies the game
            // camera), double-click resets.
            {
                const ImVec2 c((canvas.x + canvas.z) * .5f, (canvas.y + canvas.w) * .5f);
                const ImVec4 orbit0 = panel.clip_popup_orbit();
                io.AddMousePosEvent(c.x, c.y);
                settle(2);
                io.AddMouseButtonEvent(0, true);
                frame();
                io.AddMousePosEvent(c.x + 60.0f, c.y + 20.0f);
                frame();
                io.AddMousePosEvent(c.x + 100.0f, c.y + 30.0f);
                frame();
                require(panel.clip_popup_orbit().w == 3.0f, "Browse clips: no orbit gesture");
                io.AddMouseButtonEvent(0, false);
                frame();
                const ImVec4 orbit1 = panel.clip_popup_orbit();
                require(orbit1.x < orbit0.x - 10.0f && orbit1.y > orbit0.y,
                        "Browse clips: dragging the canvas did not orbit");
                dolly::orbit_steps.clear();
                io.AddMouseWheelEvent(0.0f, 2.0f);
                frame();
                require(panel.clip_popup_orbit().z > orbit1.z && dolly::orbit_steps.empty(),
                        "Browse clips: the wheel did not zoom the stick figure only");
                io.AddMouseButtonEvent(0, true);
                frame();
                io.AddMouseButtonEvent(0, false);
                frame();
                io.AddMouseButtonEvent(0, true);
                frame();
                io.AddMouseButtonEvent(0, false);
                frame();
                const ImVec4 orbit2 = panel.clip_popup_orbit();
                require(orbit2.x == orbit0.x && orbit2.y == orbit0.y && orbit2.z == 1.0f,
                        "Browse clips: double-click did not reset the orbit");
                require(observed_actions.empty(), "Browse clips: orbiting sent an editor action");
            }

            // Apply: one SceneSandboxRigClip for the selection with the
            // popup's Loop / In place / Speed.
            observed_actions.clear();
            {
                auto* popup_window = find("##clip-popup");
                require(popup_window != nullptr, "Browse clips: popup window missing");
                ctx->NavNextActivateId = popup_window->GetID("Apply##clip-popup-apply");
                frame();
                settle(2);
            }
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SceneSandboxRigClip &&
                        observed_actions[0].value == 1.0 &&
                        observed_actions[0].pose[0] == double(own->rows[2].id) &&
                        observed_actions[0].pose[1] == 0.0 && observed_actions[0].pose[2] == 1.0 &&
                        observed_actions[0].pose[3] == 3.0 && observed_actions[0].pose[4] == 0.0,
                    "Browse clips: Apply did not send the selected clip as one action");
            require(sr::clip_preview_id == 0 && panel.clip_popup_focus() == own->rows[2].id,
                    "Browse clips: the applied clip is still previewed over itself");

            // The capture: All heroes & shared with every badge in view, a
            // gold star, and Abrams' Melee Light A (RETARGET) hovered.
            {
                std::uint32_t abrams_melee = 0;
                for (const auto& r : all->rows)
                    if (r.owner == "Abrams" && r.category == 4)
                        abrams_melee = r.id;
                sr::clip_pose_retargeted = {abrams_melee};
                int at = -1;
                for (std::size_t i = 0; i < all->rows.size(); ++i)
                    if (all->rows[i].id == abrams_melee)
                        at = int(i);
                require(at >= 0, "Browse clips: Abrams' melee row missing");
                auto* list_window = find("##clip-popup-list");
                require(list_window != nullptr, "Browse clips: the list child is missing");
                ImGui::SetScrollY(list_window, 1e6f);
                settle(3);
                const ImVec4 lr = panel.clip_popup_widget_rect(3);
                const float row_y = lr.y + 4.0f * s + (float(at) + .5f) * row_h -
                                    list_window->Scroll.y;
                // Its star: a gold favorite, saved with the drawer's.
                click_at(lr.x + 4.0f * s + 14.0f * s, row_y);
                require(panel.clip_popup_category_count(0) == int(all->rows.size()) &&
                            observed_actions.size() == 1,
                        "Browse clips: the star click changed the filters or sent an action");
                {
                    std::ifstream saved(clip_dir / "clip_favorites.txt");
                    std::string text((std::istreambuf_iterator<char>(saved)),
                                     std::istreambuf_iterator<char>());
                    char hex[12];
                    std::snprintf(hex, sizeof(hex), "%08x", abrams_melee);
                    require(text.find(hex) != std::string::npos,
                            "Browse clips: the star was not saved to clip_favorites.txt");
                }
                io.AddMousePosEvent(lr.x + 120.0f * s, row_y);
                settle(30);
                require(panel.clip_popup_focus() == abrams_melee &&
                            sr::clip_preview_id == abrams_melee,
                        "Browse clips: the retargeted clip is not previewed");
                capture("clip_popup_warp");
                capture("stage40_browse_clips_preview_on_warp");
                if (output) {
                    std::uint32_t run_id = 0;
                    int run_at = -1;
                    for (std::size_t i = 0; i < all->rows.size(); ++i)
                        if (all->rows[i].name == "Run N") {
                            run_id = all->rows[i].id;
                            run_at = int(i);
                        }
                    if (run_id && run_at >= 0) {
                        sr::clip_motion_stub_id = run_id;
                        sr::clip_motion_stub_val = {2, 182.0f, true};
                        const float run_y =
                            lr.y + 4.0f * s + (float(run_at) + .5f) * row_h - list_window->Scroll.y;
                        io.AddMousePosEvent(lr.x + 120.0f * s, run_y);
                        settle(12);
                        capture("clip_popup_tied_motion_warp");
                        sr::clip_motion_stub_id = 0;
                        sr::clip_motion_stub_val = {};
                        io.AddMousePosEvent(lr.x + 120.0f * s, row_y);
                        settle(12);
                    }
                }
            }

            // Freeze to pose: holds the shown frame, asks the runtime, streams
            // the solved bones in order.
            observed_actions.clear();
            sr::clip_freeze_requested = 0;
            {
                auto* popup_window = find("##clip-popup");
                ctx->NavNextActivateId = popup_window->GetID("###clip-popup-freeze");
                frame();
                frame();
            }
            require(sr::clip_freeze_requested == hero.uid && panel.sandbox_clip_freezing() &&
                        sr::clip_preview_id != 0 && sr::clip_preview_time >= 0.0f &&
                        observed_actions.empty(),
                    "Browse clips: Freeze to pose did not hold and request the shown frame");
            {
                const double held = panel.clip_popup_clock();
                settle(3);
                require(panel.clip_popup_clock() == held || !panel.sandbox_clip_freezing(),
                        "Browse clips: the frame moved while freezing");
            }
            sr::clip_freeze_stub.clear();
            for (const char* bone : {"pelvis", "arm_upper_L"}) {
                dolly::rig::BoneOverride o;
                o.key = dolly::rig::bone_key(bone);
                o.angles = {3.0f, 4.0f, -5.0f};
                sr::clip_freeze_stub.push_back(o);
            }
            sr::clip_freeze_ready = true;
            settle(3);
            require(!panel.sandbox_clip_freezing() && observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::SceneSandboxRigFreeze &&
                        observed_actions[1].pose[1] == 1.0 && observed_actions[1].pose[2] == 2.0,
                    "Browse clips: the frozen frame was not streamed");
            io.AddMousePosEvent((win.x + win.z) * .5f, win.y + 8.0f * s);
            settle(3);
            require(panel.clip_popup_selected() == 0 && sr::clip_preview_id == 0,
                    "Browse clips: a preview covers the frozen pose");
            require(panel.clip_popup_focus() != 0 || panel.clip_popup_joint(0).w == 0.0f,
                    "Browse clips: a stale stick figure stayed with nothing focused");

            // Loading and failed clips never stall a frame and say so.
            sr::clip_pose_loading_id = own->rows[3].id;
            {
                ImGui::SetScrollY(find("##clip-popup-list"), 0.0f);
                settle(3);
                const ImVec4 top = panel.clip_popup_widget_rect(4);
                io.AddMousePosEvent(top.x + 120.0f * s, top.y + 3.5f * row_h);
                settle(8);
                require(panel.clip_popup_focus() == own->rows[3].id &&
                            sr::clip_preview_id == own->rows[3].id,
                        "Browse clips: a decoding clip was not previewed in game");
            }
            sr::clip_pose_loading_id = 0;

            // Close: the X button.
            click(panel.clip_popup_widget_rect(2));
            require(!panel.clip_popup_open() && sr::clip_preview_id == 0 &&
                        panel.rail_rig_drawer_open(),
                    "Browse clips: X did not close the popup and end its preview");
            settle(2);
            require(empty(panel.clip_popup_rect()), "Browse clips: a closed popup kept its rect");

            // Escape: the popup's own Escape closes it, and the editor's
            // Escape right after does not also close the drawer.
            open_popup();
            {
                const ImVec4 r = panel.clip_popup_widget_rect(4);
                io.AddMousePosEvent(r.x + 120.0f * s, (r.y + r.w) * .5f);
                settle(8);
                require(sr::clip_preview_id != 0, "Browse clips: no preview before Escape");
            }
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            frame();
            require(!panel.clip_popup_open() && sr::clip_preview_id == 0,
                    "Browse clips: Escape did not close the popup");
            panel.escape_rail_drawers();
            frame();
            require(panel.rail_rig_drawer_open(),
                    "Browse clips: one Escape closed both the popup and the drawer");
            // The editor's Escape alone (hook path) closes the popup first.
            open_popup();
            settle(30);
            require(panel.clip_popup_open() && panel.rail_drawers_open(),
                    "Browse clips: did not reopen");
            panel.escape_rail_drawers();
            frame();
            require(!panel.clip_popup_open() && panel.rail_rig_drawer_open(),
                    "Browse clips: the editor's Escape did not close the popup first");

            // Deletion: once the character leaves the scene the popup closes
            // and ends its preview. (Selecting a prop while the Rig drawer is
            // open hands the drawer straight back to the character.)
            open_popup();
            require(panel.clip_popup_open(), "Browse clips: did not reopen");
            {
                const auto saved_uid = hero.uid;
                hero.uid = saved_uid + 1000;
                sb.sequence += 1;
                frame();
                frame();
                require(!panel.clip_popup_open() && sr::clip_preview_id == 0,
                        "Browse clips: deleting the character did not close the popup");
                hero.uid = saved_uid;
                sb.sequence += 1;
                settle(30);
                require(panel.rail_rig_drawer_open(), "Browse clips: the Rig drawer closed");
                observed_actions.clear();
            }

            // A cancel from outside any frame, with and without an ImGui
            // context: the preview ends, nothing touches ImGui.
            open_popup();
            {
                const ImVec4 r = panel.clip_popup_widget_rect(4);
                io.AddMousePosEvent(r.x + 120.0f * s, (r.y + r.w) * .5f);
                settle(8);
                require(panel.clip_popup_open() && sr::clip_preview_id != 0,
                        "Browse clips: no preview before the cancel");
            }
            ImGui::SetCurrentContext(nullptr);
            panel.cancel_sandbox_interaction();
            ImGui::SetCurrentContext(ctx);
            require(!panel.clip_popup_open() && sr::clip_preview_id == 0 &&
                        empty(panel.clip_popup_widget_rect(0)),
                    "Browse clips: a context-free cancel left the popup or its preview");
            open_popup();
            panel.cancel_sandbox_interaction();
            require(!panel.clip_popup_open(), "Browse clips: a cancel left the popup open");
            // Kara clips-window.js: 900 x 580 3-column layout stays on screen at every resolution.
            open_popup();
            require(panel.clip_popup_open() && panel.clip_popup_preview_open(),
                    "Browse clips: popup did not reopen with 3D Preview");
            for (const ImVec2 display :
                 {ImVec2(1280, 720), ImVec2(2560, 1440), ImVec2(3840, 2160), ImVec2(1920, 1080)}) {
                io.DisplaySize = display;
                settle(6);
                const float ds = dolly::rail_layout_scale(display);
                const auto inside = [&](const ImVec4& r, const ImVec4& in) {
                    return !empty(r) && r.x >= in.x - .5f && r.y >= in.y - .5f &&
                           r.z <= in.z + .5f && r.w <= in.w + .5f;
                };
                const ImVec4 screen(0, 0, display.x, display.y);
                const ImVec4 roomy = panel.clip_popup_widget_rect(0);
                const ImVec4 stage = panel.clip_popup_widget_rect(6);
                require(panel.clip_popup_open() && panel.clip_popup_preview_open() &&
                            inside(roomy, screen) &&
                            std::abs((roomy.z - roomy.x) -
                                     std::round(std::min(900 * ds, display.x - 32 * ds))) <= 1.0f &&
                            inside(stage, roomy) && stage.x > panel.clip_popup_widget_rect(3).z,
                        "Browse clips: 900 x 580 popup is off screen or wrong width at this resolution");
                for (unsigned part : {1u, 2u, 3u, 6u, 7u, 40u, 42u})
                    require(inside(panel.clip_popup_widget_rect(part), roomy),
                            "Browse clips: a popup part leaves the window");
                require(inside(panel.clip_popup_widget_rect(40), panel.clip_popup_widget_rect(42)),
                        "Browse clips: + Chain leaves the deck");
                if (display.x == 1920 && display.y == 1080) {
                    const ImVec4 title_bar = panel.clip_popup_widget_rect(1);
                    const ImVec2 grab((title_bar.x + title_bar.z) * 0.5f,
                                      (title_bar.y + title_bar.w) * 0.5f);
                    const float before_x = roomy.x;
                    io.AddMousePosEvent(grab.x, grab.y);
                    frame();
                    io.AddMouseButtonEvent(0, true);
                    frame();
                    io.AddMousePosEvent(grab.x - 40.0f, grab.y);
                    frame();
                    io.AddMouseButtonEvent(0, false);
                    settle(2);
                    const float dragged_x = panel.clip_popup_widget_rect(0).x;
                    require(std::abs(dragged_x - (before_x - 40.0f)) <= 2.0f,
                            "Browse clips: dragging the title bar did not move the popup");
                }
            }
            require(observed_actions.empty(),
                    "Browse clips: resizing across resolutions sent an editor action");
            // Closing the Rig drawer closes it as well.
            require(panel.clip_popup_open(), "Browse clips: did not reopen");
            press("##rail-tab7");
            settle(3);
            require(!panel.clip_popup_open() && sr::clip_preview_id == 0,
                    "Browse clips: the popup outlived its drawer");
            press("##rail-tab7");
            settle(40);
            require(panel.rail_rig_drawer_open(), "Browse clips: the Rig drawer did not reopen");
            io.AddMousePosEvent(-100, -100);
            settle(3);
            sr::clip_pose_retargeted.clear();
            observed_actions.clear();
        }
        // Leaving the page ends the preview.
        pick_rig_tab(0);
        settle(3);
        require(sr::clip_preview_id == 0, "Clips: the preview outlived the Clips page");
        io.AddMousePosEvent(-100, -100);
        settle(3);
        sr::clip_status_live = false;
        sr::clip_catalog_stub.reset();
        sr::clip_catalog_shared_stub.reset();
        std::memset(sb.cache_dir.data(), 0, sb.cache_dir.size());
        std::filesystem::remove_all(clip_dir, clip_error);
    }

    // 9d. Cloth page: Simulate cloth / Freeze drape / Reset each send one
    //     action 175 (no merge); Reset also snaps the drape; a character
    //     with nothing to drape shows the calm empty state.
    {
        info->cloth_pieces[0] = 0;
        info->cloth_pieces[2] = 2;
        info->cloth_nodes = 6;
        auto host = [&]() { return find("##rail-tab7"); };
        auto pick_rig_tab = [&](int idx) {
            ctx->NavNextActivateId =
                ImHashData(&idx, sizeof(idx), host()->GetID("##sandbox-rig-pages"));
            frame();
        };
        io.AddMousePosEvent(-100, -100);
        pick_rig_tab(2);
        settle(6);
        require(panel.sandbox_rig_page() == 2, "Cloth: the tab did not open the page");
        {
            const ImVec4 header = panel.rail_rig_header_rect();
            const ImVec4 tab = panel.sandbox_rig_rect(2), about = panel.sandbox_rig_rect(4),
                         last = panel.sandbox_rig_rect(5), head_info = panel.sandbox_rig_rect(3);
            require(!empty(tab) && tab.z <= header.z + .5f && !empty(head_info) &&
                        head_info.z <= header.z + .5f,
                    "Cloth: the tab or the header (i) leaves the header");
            require(!empty(about) && !empty(last) && last.z <= header.z + .5f &&
                        std::abs((about.z - about.x) - 16.0f * s) <= 1.0f,
                    "Cloth: the page (i) or its sliders are missing or spill");
        }
        {
            // The (i) tooltip names what drapes.
            const ImVec4 about = panel.sandbox_rig_rect(4);
            io.AddMousePosEvent((about.x + about.z) * .5f, (about.y + about.w) * .5f);
            settle(4);
            capture("cloth_ui");
            io.AddMousePosEvent(-100, -100);
            settle(2);
        }
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Simulate cloth##sandbox-cloth-on");
        frame();
        settle(2);
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneSandboxRigCloth &&
                    observed_actions[0].pose[0] == 0.0 &&
                    std::abs(observed_actions[0].pose[1] - 0.45) < 1e-6 &&
                    observed_actions[0].pose[5] == 0.0,
                "Cloth: Simulate cloth did not send one unmerged action 175");
        require(!panel.sandbox_cloth_shown().enabled,
                "Cloth: the toggle did not hold until DLYRIG01 agrees");
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Freeze drape##sandbox-cloth-freeze");
        frame();
        settle(2);
        require(observed_actions.empty(), "Cloth: Freeze drape is live while cloth is off");
        ctx->NavNextActivateId = drawer()->GetID("Simulate cloth##sandbox-cloth-on");
        frame();
        ctx->NavNextActivateId = drawer()->GetID("Freeze drape##sandbox-cloth-freeze");
        frame();
        settle(2);
        require(observed_actions.size() == 2 && observed_actions[1].pose[0] == 3.0,
                "Cloth: Freeze drape did not send enabled + freeze");
        observed_actions.clear();
        dolly::scene_sandbox_runtime::cloth_reset_requested = 0;
        ctx->NavNextActivateId = drawer()->GetID("Reset##sandbox-cloth-reset");
        frame();
        settle(2);
        require(observed_actions.size() == 1 && observed_actions[0].pose[0] == 1.0 &&
                    std::abs(observed_actions[0].pose[3] - 0.55) < 1e-6 &&
                    std::abs(observed_actions[0].pose[4] - 0.50) < 1e-6 &&
                    dolly::scene_sandbox_runtime::cloth_reset_requested == hero.uid,
                "Cloth: Reset did not send the defaults and snap the drape");
        // Nothing to drape: the calm empty state, no controls.
        info->cloth_nodes = 0;
        info->cloth_pieces[2] = 0;
        settle(3);
        require(empty(panel.sandbox_rig_rect(4)) && empty(panel.sandbox_rig_rect(5)),
                "Cloth: a character without chains still shows the controls");
        info->cloth_nodes = 6;
        info->cloth_pieces[2] = 2;
        pick_rig_tab(0);
        settle(3);
        observed_actions.clear();
    }

    // 9e. Hands / Face / Extras: one section open at a time; a preset, the
    //     Look at camera toggle and each section Reset send one unmerged
    //     action 176 with the whole group packed; a typed slider merges.
    {
        auto packed = [](const std::int8_t* v) {
            std::uint32_t bits = 0;
            for (unsigned at = 0; at < 4; ++at)
                bits |= std::uint32_t(int(v[at]) + dolly::rig::kDetailBias) << (8 * at);
            return double(bits);
        };
        auto group_sent = [&](int group, std::array<std::int8_t, 8> values, double merge) {
            for (const auto& a : observed_actions)
                if (a.action == dolly::EditorAction::SceneSandboxRigDetail &&
                    a.pose[0] == double(group) && a.pose[1] == packed(values.data()) &&
                    a.pose[2] == packed(values.data() + 4) && a.pose[3] == merge &&
                    a.pose[4] == 0 && a.pose[5] == 0 && a.pose[6] == 0)
                    return true;
            return false;
        };
        auto open_section = [&](const char* id, int section) {
            ctx->NavNextActivateId = drawer()->GetID(id);
            frame();
            settle(10);
            require(panel.sandbox_pose_section() == section, "Rig details: a section did not open");
            const ImVec4 header = panel.rail_rig_header_rect();
            for (int at = 0; at < 5; ++at) {
                const ImVec4 r = panel.sandbox_rig_rect(6 + unsigned(at));
                require(empty(r) || r.z <= header.z + .5f,
                        "Rig details: a section header spills past the drawer");
            }
        };
        io.AddMousePosEvent(-100, -100);
        open_section("Hands##rig-section-hands", 1);
        require(panel.sandbox_hand_side() == 1, "Hands: the page did not start on the right hand");
        {
            const ImVec4 header = panel.rail_rig_header_rect();
            const ImVec4 last = panel.sandbox_rig_rect(13), slider = panel.sandbox_rig_rect(11);
            require(!empty(last) && last.z <= header.z + .5f && !empty(slider) &&
                        slider.z <= header.z + .5f,
                    "Hands: the presets or sliders spill past the drawer");
        }
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Fist##rig-hand-preset-2");
        frame();
        settle(2);
        require(observed_actions.size() == 1 &&
                    group_sent(0, {0, 0, 0, 0, 2, 100, 0, 90}, 0.0),
                "Hands: Fist did not send one unmerged action 176 for the right hand");
        require(panel.sandbox_detail_shown(unsigned(dolly::rig::Detail::HandCurlR)) == 100,
                "Hands: Fist did not show at once");
        ctx->NavNextActivateId = drawer()->GetID("Left##rig-hand-left");
        frame();
        settle(4);
        require(panel.sandbox_hand_side() == 0, "Hands: Left did not switch sides");
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Point##rig-hand-preset-4");
        frame();
        settle(4);
        require(observed_actions.size() == 1 &&
                    group_sent(0, {4, 100, 0, 85, 2, 100, 0, 90}, 0.0),
                "Hands: Point on the left did not keep the right fist");
        capture("rig_hands_open");
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Reset##rig-hands-reset");
        frame();
        settle(2);
        require(observed_actions.size() == 1 && group_sent(0, {}, 0.0),
                "Hands: Reset did not clear both hands in one step");

        open_section("Face##rig-section-face", 2);
        {
            const ImVec4 header = panel.rail_rig_header_rect(), about = panel.sandbox_rig_rect(12);
            require(!empty(about) && about.z <= header.z + .5f &&
                        std::abs((about.z - about.x) - 16.0f * s) <= 1.0f,
                    "Face: the (i) is missing or spills");
            // The expression pills: two rows of four inside the drawer.
            const ImVec4 last = panel.sandbox_rig_rect(13);
            require(!empty(last) && last.z <= header.z + .5f && last.x >= header.x - .5f,
                    "Face: the expression presets are missing or spill");
        }
        capture("rig_face_open");
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Look at camera##rig-face-look");
        frame();
        settle(4);
        require(observed_actions.size() == 1 && group_sent(1, {1, 0, 0, 0, 0, 0, 0, 0}, 0.0),
                "Face: Look at camera did not send one unmerged action 176");
        capture("rig_face_look");
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Reset##rig-face-reset");
        frame();
        settle(2);
        require(observed_actions.size() == 1 && group_sent(1, {}, 0.0),
                "Face: Reset did not clear the face");
        // An expression preset: one click sets it at full Strength in one
        // unmerged step on the FaceExpr group; the lit pill clears it.
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Happy##rig-face-preset-1");
        frame();
        settle(4);
        require(observed_actions.size() == 1 && group_sent(3, {1, 100, 0, 0, 0, 0, 0, 0}, 0.0),
                "Face: Happy did not send one unmerged FaceExpr action 176");
        require(panel.sandbox_detail_shown(unsigned(dolly::rig::Detail::FacePreset)) == 1 &&
                    panel.sandbox_detail_shown(unsigned(dolly::rig::Detail::ExprStrength)) == 100,
                "Face: Happy did not show at once");
        {
            char label[64];
            std::snprintf(label, sizeof(label), "Strength###rig-%u-d%zu", hero.uid,
                          std::size_t(dolly::rig::Detail::ExprStrength));
            rf::ReadoutRects strength{};
            require(rf::FindReadout(label, &strength), "Face: the Strength slider is missing");
            const ImVec4 header = panel.rail_rig_header_rect();
            require(strength.value.Max.x <= header.z + .5f,
                    "Face: the Strength slider spills past the drawer");
        }
        capture("rig_face_preset");
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Happy##rig-face-preset-1");
        frame();
        settle(4);
        require(observed_actions.size() == 1 && group_sent(3, {}, 0.0),
                "Face: clicking the lit Happy did not clear the expression");
        // Reset clears the look and the expression together: one step each.
        ctx->NavNextActivateId = drawer()->GetID("Look at camera##rig-face-look");
        frame();
        settle(4);
        ctx->NavNextActivateId = drawer()->GetID("Wink##rig-face-preset-8");
        frame();
        settle(4);
        // Extras Reset clears only group 2 and keeps the active Wink expression.
        open_section("Extras##rig-section-extras", 3);
        ctx->NavNextActivateId = drawer()->GetID("Reset##rig-extras-reset");
        frame();
        settle(2);
        require(panel.sandbox_detail_shown(unsigned(dolly::rig::Detail::FacePreset)) ==
                    int(dolly::rig::FacePreset::Wink),
                "Extras: Reset wiped FaceExpr");
        open_section("Face##rig-section-face", 2);
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Reset##rig-face-reset");
        frame();
        settle(2);
        require(observed_actions.size() == 2 && group_sent(1, {}, 2.0) && group_sent(3, {}, 2.0),
                "Face: Reset did not pair both groups into one undo step");
        // Disabled preset pills ignore clicks when their feature bit is absent.
        {
            const std::uint32_t saved_features = info->detail_features;
            info->detail_features = dolly::rig::kFeatureBrows;
            settle(3);
            observed_actions.clear();
            const ImVec4 wink_rect = panel.sandbox_rig_rect(13);  // last pill: Wink (id 8)
            const ImVec2 at((wink_rect.x + wink_rect.z) * 0.5f,
                            (wink_rect.y + wink_rect.w) * 0.5f);
            io.AddMousePosEvent(at.x, at.y);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            settle(3);
            require(observed_actions.empty() &&
                        panel.sandbox_detail_shown(unsigned(dolly::rig::Detail::FacePreset)) == 0,
                    "Face: clicking a disabled preset pill sent an edit");
            io.AddMousePosEvent(-100, -100);
            info->detail_features = saved_features;
            settle(3);
        }

        open_section("Extras##rig-section-extras", 3);
        {
            char label[64];
            std::snprintf(label, sizeof(label), "Wing flap###rig-%u-d%zu", hero.uid,
                          std::size_t(dolly::rig::Detail::WingFlap));
            rf::ReadoutRects flap{};
            require(rf::FindReadout(label, &flap), "Extras: the Wing flap readout is missing");
            const ImVec2 at = flap.value.GetCenter();
            io.AddMousePosEvent(at.x, at.y);
            frame();
            for (int click = 0; click < 2; ++click) {  // double-click types
                io.AddMouseButtonEvent(0, true);
                frame();
                io.AddMouseButtonEvent(0, false);
                frame();
            }
            require(ctx->ActiveId != 0 && ctx->TempInputId == ctx->ActiveId,
                    "Extras: double-clicking the Wing flap value did not open typing");
            observed_actions.clear();
            io.AddInputCharactersUTF8("40");
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, false);
            settle(3);
            require(group_sent(2, {0, 0, 0, 0, 40, 0, 0, 0}, 1.0),
                    "Extras: a typed Wing flap did not send a merged action 176");
            io.AddMousePosEvent(-100, -100);
            settle(2);
        }
        // A hero without hands, face or extras shows none of those sections.
        const std::uint32_t features = info->detail_features;
        info->detail_features = 0;
        settle(4);
        require(empty(panel.sandbox_rig_rect(7)) && empty(panel.sandbox_rig_rect(8)) &&
                    empty(panel.sandbox_rig_rect(9)) && !empty(panel.sandbox_rig_rect(6)),
                "Rig details: sections the hero lacks are still offered");
        info->detail_features = features;
        panel.set_sandbox_pose_section(0);
        settle(4);
        observed_actions.clear();
    }

    // 9f. Limb IK: a calm section right under Quick pose (Pin feet, its (i),
    //     Reset, Pelvis height, four centred limb pills); a pill turns its
    //     limb on exactly where the pose holds it; the viewport diamond drags
    //     the target live (free or along one model axis) and commits one
    //     action 177 on release, Esc sends nothing; Off bakes the limb into
    //     merged bone overrides; Reset clears it all in one step.
    {
        namespace rig = dolly::rig;
        namespace rt = dolly::scene_sandbox_runtime;
        const float ends[4][3]{{3, 16, 38}, {3, -16, 38}, {0, 6, 4}, {0, -6, 4}};
        const float rolls[4]{12.34f, -8.0f, -3.68f, 10.07f};
        info->ik_mask = 0xF;
        std::memcpy(info->ik_fk_end, ends, sizeof(ends));
        std::memcpy(info->ik_end, ends, sizeof(ends));
        std::memcpy(info->ik_natural_roll, rolls, sizeof(rolls));
        for (int axis = 0; axis < 3; ++axis)
            info->root_position[axis] = hero.position[axis];
        info->root_rotation = rig::Quat{0.0f, 0.0f, 1.0f, 0.0f};  // the hero's yaw 180
        info->root_scale = 1.0f;
        auto ik_sent = [&](std::size_t at, int op, const float* target, double roll, double on,
                           double merge) {
            if (at >= observed_actions.size())
                return false;
            const auto& a = observed_actions[at];
            if (a.action != dolly::EditorAction::SceneSandboxRigIk || a.value != 1.0 ||
                a.pose[0] != double(op) || a.pose[6] != merge || a.pose[5] != on)
                return false;
            for (int axis = 0; axis < 3; ++axis)
                if (std::abs(a.pose[std::size_t(axis) + 1] - double(target ? target[axis] : 0.0f)) >
                    1e-4)
                    return false;
            return std::abs(a.pose[4] - roll) < 1e-6;
        };
        auto publish = [&](const auto& edit) {
            auto poses = std::make_shared<rig::PoseConfig>(*dolly::rig_pose_stub);
            poses->sequence += 1;
            edit(poses->entries[0].pose.ik);
            dolly::rig_pose_stub = poses;
            settle(3);
        };
        io.AddMousePosEvent(-100, -100);
        ctx->NavNextActivateId = drawer()->GetID("Limb IK##rig-section-ik");
        frame();
        settle(10);
        require(panel.sandbox_pose_section() == 5, "Limb IK: the section did not open");
        const ImVec4 header = panel.rail_rig_header_rect();
        {
            const ImVec4 quick = panel.sandbox_rig_rect(6), section = panel.sandbox_rig_rect(14),
                         hands = panel.sandbox_rig_rect(7);
            require(!empty(section) && section.y > quick.w && (empty(hands) || section.w < hands.y),
                    "Limb IK: the section is not right under Quick pose");
            const ImVec4 about = panel.sandbox_rig_rect(18), pin = panel.sandbox_rig_rect(16),
                         pelvis = panel.sandbox_rig_rect(17), pills = panel.sandbox_rig_rect(15);
            require(!empty(about) && about.z <= header.z + .5f &&
                        std::abs((about.z - about.x) - 16.0f * s) <= 1.0f,
                    "Limb IK: the (i) is missing or spills");
            require(!empty(pin) && !empty(pelvis) && pelvis.z <= header.z + .5f,
                    "Limb IK: Pin feet or Pelvis height is missing");
            const float row = 4.0f * 72.0f + 3.0f * 4.0f;
            require(!empty(pills) && std::abs((pills.z - pills.x) - row * s) <= 2.0f &&
                        pills.z <= header.z + .5f,
                    "Limb IK: the four limb pills are missing or spill");
            // Centred in the section's content width: Pin feet starts at its
            // left edge, the section Reset ends flush right.
            const ImVec4 reset = panel.sandbox_rig_rect(20);
            require(!empty(reset) && reset.z <= header.z + .5f,
                    "Limb IK: the section Reset is missing or spills");
            require(std::abs((pills.x + pills.z) * .5f - (pin.x + reset.z) * .5f) <= 1.5f,
                    "Limb IK: the limb pills are not centred");
            require(empty(panel.sandbox_rig_rect(19)),
                    "Limb IK: a limb's controls show before any limb is picked");
        }
        // A pill turns its limb on where the pose holds it (zero pop).
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("L Leg##rig-ik-limb-2");
        frame();
        settle(4);
        require(observed_actions.size() == 1 &&
                    ik_sent(0, 2, ends[2], double(rig::quantize_ik_roll(rolls[2])), 1.0, 0.0),
                "Limb IK: L Leg did not turn on at its pose in one unmerged action 177");
        require(panel.sandbox_ik_limb() == 2 && panel.sandbox_ik_shown().limbs[2].enabled &&
                    !empty(panel.sandbox_rig_rect(19)),
                "Limb IK: L Leg is not selected with its controls");
        // Every event of one Pin feet or Off click shares one fresh batch
        // token (pose[6], a whole number >= 2): exactly one undo step that
        // never merges with the step before or after it.
        auto batch_token = [&](std::size_t expected) {
            if (expected == 0 || observed_actions.size() != expected)
                return -1.0;
            const double token = observed_actions[0].pose[6];
            if (token < 2.0 || token != std::floor(token))
                return -1.0;
            for (const auto& a : observed_actions)
                if (a.action != dolly::EditorAction::SceneSandboxRigIk || a.pose[6] != token)
                    return -1.0;
            return token;
        };
        // Pin feet adds the other ankle as its own undo step.
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Pin feet##rig-ik-pin");
        frame();
        settle(4);
        const double pin_token = batch_token(1);
        require(pin_token >= 2.0 &&
                    ik_sent(0, 3, ends[3], double(rig::quantize_ik_roll(rolls[3])), 1.0,
                            pin_token),
                "Limb IK: Pin feet did not pin the right ankle under its own batch token");
        publish([&](rig::LimbIk& ik) {
            for (std::size_t leg = 2; leg < 4; ++leg) {
                ik.limbs[leg].enabled = true;
                std::memcpy(ik.limbs[leg].target, ends[leg], sizeof(ends[leg]));
                ik.limbs[leg].roll = rig::quantize_ik_roll(rolls[leg]);
            }
        });
        // A typed Pelvis height merges like every slider.
        {
            rf::ReadoutRects pelvis{};
            require(rf::FindReadout("Pelvis height###rig-ik-pelvis", &pelvis),
                    "Limb IK: the Pelvis height readout is missing");
            const ImVec2 at = pelvis.value.GetCenter();
            io.AddMousePosEvent(at.x, at.y);
            frame();
            for (int click = 0; click < 2; ++click) {  // double-click types
                io.AddMouseButtonEvent(0, true);
                frame();
                io.AddMouseButtonEvent(0, false);
                frame();
            }
            require(ctx->ActiveId != 0 && ctx->TempInputId == ctx->ActiveId,
                    "Limb IK: double-clicking the Pelvis height value did not open typing");
            observed_actions.clear();
            io.AddInputCharactersUTF8("-16");
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, false);
            settle(3);
            bool pelvis_sent = false;
            for (const auto& a : observed_actions)
                pelvis_sent |= a.action == dolly::EditorAction::SceneSandboxRigIk &&
                               a.pose[0] == 4.0 && a.pose[1] == -16.0 && a.pose[6] == 1.0;
            require(pelvis_sent, "Limb IK: a typed Pelvis height did not send a merged op 4");
            io.AddMousePosEvent(-100, -100);
            settle(2);
            publish([&](rig::LimbIk& ik) { ik.pelvis_z = -16.0f; });
        }
        // Legs: Limit | Stretch, Limit by default; Stretch is one unmerged op 7.
        {
            const ImVec4 limit = panel.sandbox_rig_rect(36), stretch = panel.sandbox_rig_rect(37);
            require(!empty(limit) && !empty(stretch) && stretch.x > limit.z &&
                        stretch.z <= header.z + .5f && !panel.sandbox_ik_shown().stretch,
                    "Limb IK: the legs Limit | Stretch toggle is missing or spills");
            observed_actions.clear();
            ctx->NavNextActivateId = drawer()->GetID("Stretch##rig-ik-stretch");
            frame();
            settle(4);
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SceneSandboxRigIk &&
                        observed_actions[0].pose[0] == 7.0 && observed_actions[0].pose[1] == 1.0 &&
                        observed_actions[0].pose[6] == 0.0,
                    "Limb IK: Stretch did not send one unmerged op 7");
            publish([&](rig::LimbIk& ik) { ik.stretch = true; });
            observed_actions.clear();
            ctx->NavNextActivateId = drawer()->GetID("Stretch##rig-ik-stretch");
            frame();
            settle(4);
            require(observed_actions.empty(), "Limb IK: Stretch again sent another action");
            ctx->NavNextActivateId = drawer()->GetID("Limit##rig-ik-limit");
            frame();
            settle(4);
            require(observed_actions.size() == 1 && observed_actions[0].pose[0] == 7.0 &&
                        observed_actions[0].pose[1] == 0.0,
                    "Limb IK: Limit did not send op 7 off");
            publish([&](rig::LimbIk& ik) { ik.stretch = false; });
        }
        // The viewport diamond of the selected L Leg (the hero is yawed 180).
        dolly::VisualizationView ik_view{};
        ik_view.pose = snapshot.pose;
        ik_view.horizontal_fov = snapshot.horizontal_fov;
        ik_view.width = 1920;
        ik_view.height = 1080;
        ik_view.near_plane = 1;
        auto ik_screen = [&](const float model[3]) {
            const std::array<double, 3> world{double(hero.position[0]) - model[0],
                                              double(hero.position[1]) - model[1],
                                              double(hero.position[2]) + model[2]};
            dolly::VisualizationPoint point{};
            require(dolly::project_visualization_point(ik_view, world, point),
                    "Limb IK: the diamond is off screen");
            return ImVec2(point.x, point.y);
        };
        const ImVec2 diamond = ik_screen(ends[2]);
        io.AddMousePosEvent(diamond.x, diamond.y);
        settle(3);
        require(panel.sandbox_ik_hover().x == 2.0f && panel.sandbox_ik_hover().y == -1.0f &&
                    panel.sandbox_rig_hover_bone() == -1 && panel.sandbox_ring_hover() == -1,
                "Limb IK: the L Leg diamond did not win the hover over the ankle dot");
        observed_actions.clear();
        auto sets = rt::ik_override_sets;
        auto clears = rt::ik_override_clears;
        io.AddMouseButtonEvent(0, true);
        frame();
        require(panel.sandbox_ik_drag_active() && !panel.sandbox_ring_active() &&
                    !panel.sandbox_gizmo_active() && rt::ik_override_sets > sets &&
                    rt::ik_override_uid == hero.uid && rt::ik_override_limb == 2,
                "Limb IK: pressing the diamond did not start its drag");
        for (int step = 1; step <= 8; ++step) {
            io.AddMousePosEvent(diamond.x + 2.0f * float(step), diamond.y - 4.0f * float(step));
            frame();
        }
        settle(4);
        const ImVec4 dragged = panel.sandbox_ik_live();
        require(dragged.w == 2.0f && dragged.z > ends[2][2] + 1.0f &&
                    std::abs(rt::ik_override_target[2] - dragged.z) < 1e-4f,
                "Limb IK: the diamond drag did not lift the ankle target live");
        require(observed_actions.empty(), "Limb IK: the diamond drag sent actions before release");
        capture("limb_ik_ui_warp");
        io.AddMouseButtonEvent(0, false);
        frame();
        const float committed[3]{dragged.x, dragged.y, dragged.z};
        require(observed_actions.size() == 1 &&
                    ik_sent(0, 2, committed, double(rig::quantize_ik_roll(rolls[2])), 1.0, 0.0),
                "Limb IK: the release did not commit one unmerged action 177");
        require(!panel.sandbox_ik_drag_active() && rt::ik_override_clears == clears,
                "Limb IK: the override was not held after the release");
        publish([&](rig::LimbIk& ik) {
            std::memcpy(ik.limbs[2].target, committed, sizeof(committed));
        });
        require(rt::ik_override_clears == clears + 1,
                "Limb IK: the held override did not end when the commit published");
        // Esc mid-drag puts the target back and sends nothing.
        const ImVec2 lifted = ik_screen(committed);
        io.AddMousePosEvent(lifted.x, lifted.y);
        settle(3);
        observed_actions.clear();
        io.AddMouseButtonEvent(0, true);
        frame();
        require(panel.sandbox_ik_drag_active(), "Limb IK: the second diamond drag did not start");
        for (int step = 1; step <= 5; ++step) {
            io.AddMousePosEvent(lifted.x + 6.0f * float(step), lifted.y + 2.0f * float(step));
            frame();
        }
        clears = rt::ik_override_clears;
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Escape, false);
        frame();
        io.AddMouseButtonEvent(0, false);
        settle(3);
        require(!panel.sandbox_ik_drag_active() && observed_actions.empty() &&
                    rt::ik_override_clears > clears &&
                    std::abs(panel.sandbox_ik_live().z - committed[2]) < 1e-4f,
                "Limb IK: Esc did not cancel the diamond drag");
        require(panel.rail_rig_drawer_open(), "Limb IK: Esc during a diamond drag closed the drawer");
        // The selected diamond's Z arm moves along model Z alone.
        {
            const float tip_model[3]{committed[0], committed[1], committed[2] + 14.0f * 0.6f};
            const ImVec2 arm = ik_screen(tip_model);
            io.AddMousePosEvent(arm.x, arm.y);
            settle(3);
            require(panel.sandbox_ik_hover().x == 2.0f && panel.sandbox_ik_hover().y == 2.0f,
                    "Limb IK: hovering the Z arm did not light it");
            observed_actions.clear();
            io.AddMouseButtonEvent(0, true);
            frame();
            for (int step = 1; step <= 6; ++step) {
                io.AddMousePosEvent(arm.x + 5.0f * float(step), arm.y + 3.0f * float(step));
                frame();
            }
            settle(3);
            const ImVec4 along = panel.sandbox_ik_live();
            require(along.x == committed[0] && along.y == committed[1] &&
                        std::abs(along.z - committed[2]) > 0.5f,
                    "Limb IK: the Z arm drag moved off model Z");
            io.AddMouseButtonEvent(0, false);
            frame();
            const float moved[3]{along.x, along.y, along.z};
            require(observed_actions.size() == 1 &&
                        ik_sent(0, 2, moved, double(rig::quantize_ik_roll(rolls[2])), 1.0, 0.0),
                    "Limb IK: the Z arm release did not commit one action 177");
            publish([&](rig::LimbIk& ik) {
                std::memcpy(ik.limbs[2].target, moved, sizeof(moved));
            });
            io.AddMousePosEvent(-100, -100);
            settle(3);
        }
        // Off keeps the pose: the solved leg bakes into bone overrides, then
        // the limb goes off; the first event starts one undo step and every
        // later one merges into it.
        info->ik_solved = 0xC;
        info->ik_bake[2] = {{rig::bone_key("leg_upper_L"), {5.0f, -2.0f, 0.5f}},
                            {rig::bone_key("leg_lower_L"), {-12.0f, 0.0f, 0.0f}},
                            {rig::bone_key("ankle_L"), {7.0f, 2.0f, 0.0f}}};
        settle(2);
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Off##rig-ik-off");
        frame();
        settle(3);
        double off_token = -1.0;
        {
            off_token = batch_token(4);
            bool baked = off_token >= 2.0 && off_token != pin_token &&
                         ik_sent(3, 2, nullptr, 0.0, 0.0, off_token);
            for (std::size_t at = 0; baked && at < 3; ++at) {
                const auto& a = observed_actions[at];
                const auto& bone = info->ik_bake[2][at];
                baked = a.action == dolly::EditorAction::SceneSandboxRigIk && a.pose[0] == 6.0 &&
                        a.pose[1] == double(bone.key) && a.pose[2] == double(bone.angles.pitch) &&
                        a.pose[3] == double(bone.angles.yaw) &&
                        a.pose[4] == double(bone.angles.roll) && a.pose[5] == 0.0;
            }
            require(baked, "Limb IK: Off did not bake the leg under one batch token");
            require(panel.sandbox_ik_limb() == -1 && !panel.sandbox_ik_shown().limbs[2].enabled,
                    "Limb IK: Off did not let go of the limb");
        }
        // Off on a leg whose baked bones already match the pose skips the
        // no-op bakes and sends only the limb-off event.
        {
            info->ik_bake[3] = {{rig::bone_key("leg_upper_R"), {1.0f, 2.0f, 3.0f}},
                                {rig::bone_key("leg_lower_R"), {0.0f, 0.0f, 0.0f}}};
            auto poses = std::make_shared<rig::PoseConfig>(*dolly::rig_pose_stub);
            poses->sequence += 1;
            require(poses->entries[0].pose.set_bone(rig::bone_key("leg_upper_R"),
                                                    {1.0f, 2.0f, 3.0f}),
                    "Limb IK: the test pose did not take its bone override");
            dolly::rig_pose_stub = poses;
            io.AddMousePosEvent(-100, -100);
            settle(3);
            require(panel.sandbox_ik_shown().limbs[3].enabled,
                    "Limb IK: the right ankle is not pinned before its no-op Off");
            observed_actions.clear();
            ctx->NavNextActivateId = drawer()->GetID("R Leg##rig-ik-limb-3");
            frame();
            settle(3);
            require(observed_actions.empty() && panel.sandbox_ik_limb() == 3,
                    "Limb IK: picking an enabled leg sent an action or did not select it");
            ctx->NavNextActivateId = drawer()->GetID("Off##rig-ik-off");
            frame();
            settle(3);
            const double lone = batch_token(1);
            require(lone >= 2.0 && lone != off_token && ik_sent(0, 3, nullptr, 0.0, 0.0, lone),
                    "Limb IK: Off on an unmoved leg sent no-op bakes or reused a batch token");
            require(panel.sandbox_ik_limb() == -1 && !panel.sandbox_ik_shown().limbs[3].enabled,
                    "Limb IK: the no-op Off did not let go of the limb");
            publish([&](rig::LimbIk& ik) { ik.limbs[3] = rig::LimbTarget{}; });
        }
        // A playing clip that owns the legs: Pin feet and the leg pills
        // cannot turn on dead leg IK.
        {
            info->clip_driving_legs = true;
            settle(2);
            observed_actions.clear();
            ctx->NavNextActivateId = drawer()->GetID("Pin feet##rig-ik-pin");
            frame();
            settle(3);
            ctx->NavNextActivateId = drawer()->GetID("L Leg##rig-ik-limb-2");
            frame();
            settle(3);
            require(observed_actions.empty() && !panel.sandbox_ik_shown().limbs[2].enabled &&
                        !panel.sandbox_ik_shown().limbs[3].enabled && panel.sandbox_ik_limb() == -1,
                    "Limb IK: a playing clip's legs still took Pin feet or a leg pill");
            info->clip_driving_legs = false;
            settle(2);
        }
        // Pin feet ON pins both ankles under one token; while a playing clip
        // owns the legs a pinned leg's Snap to pose and Limit | Stretch are
        // dead; Pin feet OFF bakes and frees both legs under one more token
        // and, with too few free ring slots for the whole click, sends nothing.
        {
            settle(70);  // earlier local holds run out; the published pose shows
            publish([&](rig::LimbIk& ik) {
                ik.limbs[2] = rig::LimbTarget{};
                ik.limbs[3] = rig::LimbTarget{};
            });
            require(!panel.sandbox_ik_shown().limbs[2].enabled &&
                        !panel.sandbox_ik_shown().limbs[3].enabled,
                    "Limb IK: the legs are not free before Pin feet ON");
            observed_actions.clear();
            ctx->NavNextActivateId = drawer()->GetID("Pin feet##rig-ik-pin");
            frame();
            settle(3);
            const double on_token = batch_token(2);
            require(on_token >= 2.0 && on_token != pin_token && on_token != off_token &&
                        ik_sent(0, 2, ends[2], double(rig::quantize_ik_roll(rolls[2])), 1.0,
                                on_token) &&
                        ik_sent(1, 3, ends[3], double(rig::quantize_ik_roll(rolls[3])), 1.0,
                                on_token),
                    "Limb IK: Pin feet ON did not pin both ankles under one fresh batch token");
            publish([&](rig::LimbIk& ik) {
                for (std::size_t leg = 2; leg < 4; ++leg) {
                    ik.limbs[leg].enabled = true;
                    std::memcpy(ik.limbs[leg].target, ends[leg], sizeof(ends[leg]));
                    ik.limbs[leg].roll = rig::quantize_ik_roll(rolls[leg]);
                }
            });
            ctx->NavNextActivateId = drawer()->GetID("L Leg##rig-ik-limb-2");
            frame();
            settle(3);
            require(panel.sandbox_ik_limb() == 2, "Limb IK: the pinned L Leg is not selected");
            info->clip_driving_legs = true;
            settle(2);
            observed_actions.clear();
            ctx->NavNextActivateId = drawer()->GetID("Snap to pose##rig-ik-snap");
            frame();
            settle(3);
            ctx->NavNextActivateId = drawer()->GetID("Stretch##rig-ik-stretch");
            frame();
            settle(3);
            require(observed_actions.empty() && !panel.sandbox_ik_shown().stretch,
                    "Limb IK: a playing clip's legs still took Snap to pose or Stretch");
            info->clip_driving_legs = false;
            settle(2);
            info->ik_bake[3] = {{rig::bone_key("leg_upper_R"), {4.0f, 5.0f, 6.0f}},
                                {rig::bone_key("leg_lower_R"), {-9.0f, 0.0f, 0.0f}}};
            settle(2);
            // 3 left bakes + its off + 2 right bakes + its off = 7 events.
            dolly::event_ring_free_stub = 6;
            observed_actions.clear();
            ctx->NavNextActivateId = drawer()->GetID("Pin feet##rig-ik-pin");
            frame();
            settle(3);
            dolly::event_ring_free_stub = dolly::kEditorEventCount;
            require(observed_actions.empty() && panel.sandbox_ik_shown().limbs[2].enabled &&
                        panel.sandbox_ik_shown().limbs[3].enabled,
                    "Limb IK: Pin feet OFF started with too few free ring slots");
            ctx->NavNextActivateId = drawer()->GetID("Pin feet##rig-ik-pin");
            frame();
            settle(3);
            const double free_token = batch_token(7);
            require(free_token >= 2.0 && free_token != on_token &&
                        observed_actions[0].pose[0] == 6.0 &&
                        ik_sent(3, 2, nullptr, 0.0, 0.0, free_token) &&
                        observed_actions[4].pose[0] == 6.0 &&
                        observed_actions[4].pose[1] == double(rig::bone_key("leg_upper_R")) &&
                        ik_sent(6, 3, nullptr, 0.0, 0.0, free_token),
                    "Limb IK: Pin feet OFF did not bake and free both legs under one batch token");
            require(!panel.sandbox_ik_shown().limbs[2].enabled &&
                        !panel.sandbox_ik_shown().limbs[3].enabled,
                    "Limb IK: Pin feet OFF did not let go of both legs");
            publish([&](rig::LimbIk& ik) {
                ik.limbs[2] = rig::LimbTarget{};
                ik.limbs[3] = rig::LimbTarget{};
            });
        }
        // Reset: every limb off and the pelvis back, one unmerged step.
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Reset##rig-ik-reset");
        frame();
        settle(3);
        require(observed_actions.size() == 1 && ik_sent(0, 5, nullptr, 0.0, 0.0, 0.0) &&
                    observed_actions[0].pose[1] == 0.0,
                "Limb IK: Reset did not send one op 5");
        require(!panel.sandbox_ik_shown().active(), "Limb IK: Reset did not show at once");
        publish([&](rig::LimbIk& ik) { ik = rig::LimbIk{}; });
        // A character without arm or leg chains has no Limb IK section.
        info->ik_mask = 0;
        settle(4);
        require(empty(panel.sandbox_rig_rect(14)) && empty(panel.sandbox_rig_rect(15)),
                "Limb IK: a character without chains still offers the section");
        info->ik_mask = 0xF;
        info->ik_solved = 0;
        info->ik_bake[2].clear();
        panel.set_sandbox_pose_section(0);
        settle(4);
        observed_actions.clear();
    }

    // 9g. Appearance: a calm section above Selected bone, only for a hero
    //     with bodygroups or curated props. Bodygroup pills pick one choice
    //     (one action 178 with the whole mask), Reset goes back to the model
    //     default, a hero prop pill sends one action 179 and lights while
    //     the prop rides on the hero; a build without the reviewed mask
    //     layout greys the toggles and sends nothing.
    {
        namespace rig = dolly::rig;
        const char* const bebop_groups[]{"default_@0_#&body",
                                         "hand_@0_#&default_hand",
                                         "hand_@1_#&hook",
                                         "weapon_front_@0_#&empty",
                                         "weapon_front_@1_#&gun_front_choice",
                                         "weapon_base_@0_#&empty",
                                         "weapon_base_@1_#&gun_base_choice"};
        // Haze offers neither: no section.
        settle(4);
        require(empty(panel.sandbox_rig_rect(21)),
                "Appearance: a hero without bodygroups or props offers the section");
        std::snprintf(hero.name, sizeof(hero.name), "Bebop");
        std::snprintf(hero.model, sizeof(hero.model), "models/heroes_staging/bebop/bebop.vmdl");
        std::snprintf(hero.wire_model, sizeof(hero.wire_model),
                      "models/heroes_staging/bebop/bebop.vmdl_c");
        sb.sequence += 1;
        info->mesh_supported = true;
        info->mesh_loaded = true;
        info->mesh_groups.assign(std::begin(bebop_groups), std::end(bebop_groups));
        info->mesh_default = info->mesh_mask = 0x2B;
        settle(6);
        {
            const ImVec4 section = panel.sandbox_rig_rect(21), bone = panel.sandbox_rig_rect(10);
            require(!empty(section) && !empty(bone) && section.w <= bone.y,
                    "Appearance: the section is missing or not above Selected bone");
        }
        io.AddMousePosEvent(-100, -100);
        ctx->NavNextActivateId = drawer()->GetID("Appearance##rig-section-appearance");
        frame();
        settle(10);
        require(panel.sandbox_pose_section() == 6, "Appearance: the section did not open");
        const ImVec4 header = panel.rail_rig_header_rect();
        const auto inside = [&](ImVec4 r) {
            return !empty(r) && r.x >= header.x - .5f && r.z <= header.z + .5f;
        };
        require(inside(panel.sandbox_rig_rect(22)) && inside(panel.sandbox_rig_rect(23)) &&
                    inside(panel.sandbox_rig_rect(25)) && empty(panel.sandbox_rig_rect(24)),
                "Appearance: a control is missing or spills out of 378 px");
        require(std::abs((panel.sandbox_rig_rect(25).z - panel.sandbox_rig_rect(25).x) -
                         16.0f * s) <= 1.0f,
                "Appearance: the bodygroups (i) is not Kara's 16 px button");
        // Hook: bit 2 on, bit 1 off, one unmerged action 178.
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Hook##rig-body-1-1");
        frame();
        settle(3);
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneSandboxRigMeshGroups &&
                    observed_actions[0].value == 1.0 && observed_actions[0].pose[0] == 0.0 &&
                    observed_actions[0].pose[1] == double(0x2D) && observed_actions[0].pose[2] == 0.0,
                "Appearance: Hook did not send the whole mask once");
        auto publish = [&](const auto& edit) {
            auto poses = std::make_shared<rig::PoseConfig>(*dolly::rig_pose_stub);
            poses->sequence += 1;
            edit(*poses);
            dolly::rig_pose_stub = poses;
            settle(3);
        };
        publish([&](rig::PoseConfig& poses) {
            poses.entries[0].pose.mesh = {true, 0x2D};
        });
        // The same choice again sends nothing; Reset goes back to the default.
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Hook##rig-body-1-1");
        frame();
        settle(3);
        require(observed_actions.empty(), "Appearance: the shown choice sent again");
        ctx->NavNextActivateId = drawer()->GetID("Reset##rig-appearance-reset");
        frame();
        settle(3);
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneSandboxRigMeshGroups &&
                    observed_actions[0].pose[0] == 1.0 && observed_actions[0].pose[1] == 0.0 &&
                    observed_actions[0].pose[2] == 0.0,
                "Appearance: Reset did not send one op 1");
        // The lone body part is a checkbox; turning it off keeps the rest.
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Body##rig-body-0");
        frame();
        settle(3);
        require(observed_actions.size() == 1 &&
                    observed_actions[0].pose[1] == double(0x2D & ~1u),
                "Appearance: the Body checkbox did not clear only its bit");
        // The editor publishes the Hook pick; the shown mask follows it.
        publish([&](rig::PoseConfig& poses) { poses.entries[0].pose.mesh = {true, 0x2D}; });
        settle(70);
        // Hero props UI is intentionally removed from Appearance; only bodygroups appear.
        require(empty(panel.sandbox_rig_rect(24)),
                "Appearance: Hero props section should not render in Appearance");
        capture("appearance_ui_warp");
        // Without the reviewed mask layout the toggles are greyed and silent.
        info->mesh_supported = false;
        settle(3);
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Default hand##rig-body-1-0");
        frame();
        settle(3);
        require(observed_actions.empty(), "Appearance: an unsupported build sent a mask");
        // Back to Haze: no bodygroups, no props, no section.
        sb.count = 2;
        sb.sequence += 1;
        publish([&](rig::PoseConfig& poses) { poses.entries.resize(1); });
        std::snprintf(hero.name, sizeof(hero.name), "Haze");
        std::snprintf(hero.model, sizeof(hero.model), "models/heroes_staging/haze/haze.vmdl");
        std::snprintf(hero.wire_model, sizeof(hero.wire_model),
                      "models/heroes_staging/haze/haze.vmdl_c");
        info->mesh_loaded = false;
        info->mesh_groups.clear();
        info->attach_valid = 0;
        panel.set_sandbox_pose_section(0);
        settle(6);
        require(empty(panel.sandbox_rig_rect(21)),
                "Appearance: the section outlived the hero's bodygroups");
        observed_actions.clear();
    }

    // 9h. Prop Attachment (Scene drawer prop inspector): the Character
    //     dropdown attaches the crate keeping its world pose, the socket pills
    //     and the Any bone list retarget it, Snap to bone zeroes the offset and
    //     Detach bakes the world pose back; each is one action 194.
    {
        namespace rig = dolly::rig;
        namespace ss = dolly::scene_sandbox;
        // The runtime publishes every bone's world frame for any-bone props.
        info->bone_frames.assign(info->names.size(), rig::BoneTransform{});
        for (std::size_t bone = 0; bone < info->names.size(); ++bone) {
            const float yaw[3]{0.0f, float(bone) * 15.0f, 0.0f};
            const float origin[3]{info->world_origins[bone * 3], info->world_origins[bone * 3 + 1],
                                  info->world_origins[bone * 3 + 2]};
            require(rig::local_transform(origin, yaw, 1.0f, info->bone_frames[bone]),
                    "Attachment: fixture bone frame");
        }
        auto publish = [&](const auto& edit) {
            auto poses = std::make_shared<rig::PoseConfig>(*dolly::rig_pose_stub);
            poses->sequence += 1;
            edit(*poses);
            dolly::rig_pose_stub = poses;
            settle(3);
        };
        const auto sent = [&](unsigned op, unsigned parent, std::uint32_t target) {
            rig::AttachRequest request;
            return observed_actions.size() == 1 &&
                   observed_actions[0].action == dolly::EditorAction::SceneSandboxAttach &&
                   rig::decode_attach_request(observed_actions[0].value, request) &&
                   request.index == 0 && request.op == op && request.parent == parent &&
                   request.target == target;
        };
        // The crate's world pose, re-derived from the offset the drawer sent.
        const auto free_crate = crate;
        const auto lands_on_crate = [&](const rig::BoneTransform& frame) {
            double local[7]{}, world[7]{};
            for (int i = 0; i < 7; ++i)
                local[i] = observed_actions[0].pose[std::size_t(i)];
            if (!rig::attached_pose_to_world(frame, local, world))
                return false;
            for (int axis = 0; axis < 3; ++axis)
                if (std::abs(world[axis] - free_crate.position[axis]) > 1e-2)
                    return false;
            return std::abs(world[6] - free_crate.scale) < 1e-4;
        };
        // The editor stores the sent offset on the prop's row.
        const auto store_offset = [&] {
            const auto& pose = observed_actions[0].pose;
            for (int axis = 0; axis < 3; ++axis) {
                crate.position[axis] = float(pose[std::size_t(axis)]);
                crate.angles[axis] = float(pose[std::size_t(axis) + 3]);
            }
            crate.scale = float(pose[6]);
            sb.sequence += 1;
        };
        ss::Transform root{};
        require(ss::build_transform(hero, root), "Attachment: hero transform");
        rig::BoneTransform hero_frame{};
        for (int axis = 0; axis < 3; ++axis)
            hero_frame.position[axis] = root.position[axis];
        hero_frame.scale = root.scale;
        hero_frame.rotation = {root.quat[0], root.quat[1], root.quat[2], root.quat[3]};

        // The Scene pill slides off while the Rig drawer is open.
        panel.close_rail_drawers();
        settle(40);
        sb.selected = 0;
        sb.sequence += 1;
        press("##rail-tab6");
        settle(40);
        require(panel.rail_scene_drawer_open() && panel.sandbox_selection() == 0,
                "Attachment: the Scene drawer did not open on the crate");
        io.AddMousePosEvent(-100, -100);
        ctx->NavNextActivateId = drawer()->GetID("Attachment");
        frame();
        settle(10);
        // The quick Give to row sits above the dropdown: bring it into view.
        drawer()->Scroll.y = 9999.0f;
        frame();
        frame();
        // Character: Haze. Keep world pose (the default): the crate stays put.
        observed_actions.clear();
        pick_combo_row(ctx, drawer(), "##sandbox-attach-parent", 1, frame);
        settle(3);
        require(sent(rig::kAttachOpAttach, 1, std::uint32_t(rig::AttachPoint::HandR)),
                "Attachment: picking Haze did not send one attach to Hand R");
        require(lands_on_crate(hero_frame), "Attachment: Keep world pose moved the crate");
        store_offset();
        publish([&](rig::PoseConfig& poses) {
            rig::PoseEntry entry;
            entry.uid = crate.uid;
            entry.pose.attach = {hero.uid, rig::AttachPoint::HandR};
            poses.entries.push_back(entry);
        });
        settle(4);
        capture("attachment_ui_warp");
        // A socket pill retargets; the lit one sends nothing.
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Hand R##sandbox-attach-socket0");
        frame();
        settle(3);
        require(observed_actions.empty(), "Attachment: the lit socket sent again");
        ctx->NavNextActivateId = drawer()->GetID("Head##sandbox-attach-socket2");
        frame();
        settle(3);
        require(sent(rig::kAttachOpAttach, 1, std::uint32_t(rig::AttachPoint::Head)),
                "Attachment: the Head pill did not retarget");
        // Any bone: opening the live bone list and picking a row sends its bone
        // key and the crate still lands on its world pose through that bone.
        constexpr int kBone = 9;
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Browse##sandbox-attach-bone-browse");
        frame();
        settle(15);
        ImGuiWindow* bone_list = nullptr;
        for (auto* w : ctx->Windows)
            if (w->Active && std::strstr(w->Name, "##sandbox-attach-bone-list"))
                bone_list = w;
        require(bone_list != nullptr, "Attachment: Browse did not open the live bone list");
        drawer()->Scroll.y = 9999.0f;
        bone_list->Scroll.y = 9999.0f;
        frame();
        frame();
        const ImGuiID row_id = ImHashData(&kBone, sizeof(kBone), bone_list->IDStack.back());
        ctx->NavNextActivateId = ImHashStr("##b", 0, row_id);
        frame();
        settle(3);
        require(sent(rig::kAttachOpAttach, 1, rig::bone_key(info->names[kBone])),
                "Attachment: the Any bone list did not send the bone key");
        require(lands_on_crate(info->bone_frames[kBone]),
                "Attachment: Keep world pose onto a bone moved the crate");
        store_offset();
        publish([&](rig::PoseConfig& poses) {
            poses.entries.back().pose.attach.bone = rig::bone_key(info->names[kBone]);
        });
        // Snap to bone: the same bone, a zero offset.
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Snap to bone##sandbox-attach-snap");
        frame();
        settle(3);
        require(sent(rig::kAttachOpAttach, 1, rig::bone_key(info->names[kBone])),
                "Attachment: Snap to bone did not send one attach");
        require(observed_actions[0].pose[0] == 0.0 && observed_actions[0].pose[1] == 0.0 &&
                    observed_actions[0].pose[2] == 0.0 && observed_actions[0].pose[3] == 0.0 &&
                    observed_actions[0].pose[4] == 0.0 && observed_actions[0].pose[5] == 0.0 &&
                    std::abs(observed_actions[0].pose[6] - 1.0) < 1e-5,
                "Attachment: Snap to bone kept an offset");
        store_offset();
        settle(3);
        // Detach: the crate's row (a bone-local offset now) bakes to world.
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Detach##sandbox-attach-detach");
        frame();
        settle(3);
        require(sent(rig::kAttachOpDetach, 0, 0), "Attachment: Detach did not send op 0");
        {
            const double row[7]{crate.position[0], crate.position[1], crate.position[2],
                                crate.angles[0],   crate.angles[1],   crate.angles[2],
                                crate.scale};
            double world[7]{};
            require(rig::attached_pose_to_world(info->bone_frames[kBone], row, world),
                    "Attachment: detach fixture");
            for (int axis = 0; axis < 3; ++axis)
                require(std::abs(observed_actions[0].pose[std::size_t(axis)] - world[axis]) <
                            1e-2,
                        "Attachment: Detach did not bake the world pose");
        }
        // Character: None detaches as well.
        observed_actions.clear();
        pick_combo_row(ctx, drawer(), "##sandbox-attach-parent", 0, frame);
        settle(3);
        require(sent(rig::kAttachOpDetach, 0, 0), "Attachment: None did not detach");
        // A free prop picking None again sends nothing.
        publish([&](rig::PoseConfig& poses) { poses.entries.resize(1); });
        observed_actions.clear();
        // Free again: the Give to row is back above the dropdown.
        drawer()->Scroll.y = 9999.0f;
        frame();
        frame();
        pick_combo_row(ctx, drawer(), "##sandbox-attach-parent", 0, frame);
        settle(3);
        require(observed_actions.empty(), "Attachment: None on a free prop sent an action");
        // Give to <nearest character>: one click attaches and snaps the free
        // crate onto Haze's head (zero offset), one action 194.
        observed_actions.clear();
        ctx->NavNextActivateId = drawer()->GetID("Head##sandbox-give-to-2");
        frame();
        settle(3);
        require(sent(rig::kAttachOpAttach, 1, std::uint32_t(rig::AttachPoint::Head)),
                "Attachment: Give to Head did not send one attach to Head");
        require(observed_actions[0].pose[0] == 0.0 && observed_actions[0].pose[1] == 0.0 &&
                    observed_actions[0].pose[2] == 0.0,
                "Attachment: Give to kept an offset instead of snapping");
        observed_actions.clear();
        // The character inspector: Give prop / weapon... lists every entry;
        // one click on a universal weapon sends one action 179 for Haze.
        sb.selected = 1;
        sb.sequence += 1;
        settle(10);
        ctx->NavNextActivateId = drawer()->GetID("Give prop / weapon...##sandbox-give-prop");
        frame();
        settle(6);
        ImGuiWindow* give_popup = nullptr;
        for (auto* w : ctx->Windows)
            if (w->Active && (w->Flags & ImGuiWindowFlags_Popup) &&
                std::strncmp(w->Name, "##Popup_", 8) == 0)
                give_popup = w;
        require(give_popup != nullptr, "Props: Give prop / weapon did not open its popup");
        {
            std::size_t prop_count = 0;
            const rig::HeroProp* table = rig::hero_props(prop_count);
            std::size_t shield = prop_count;
            for (std::size_t id = 0; id < prop_count; ++id)
                if (std::strcmp(table[id].label, "Riot Shield") == 0)
                    shield = id;
            require(shield < prop_count, "Props: the Riot Shield entry is missing");
            char row[40];
            std::snprintf(row, sizeof(row), "##sandbox-give-prop-%zu", shield);
            observed_actions.clear();
            ImGuiWindow* give_list = nullptr;
            for (auto* w : ctx->Windows)
                if (w->Active && std::strstr(w->Name, "##sandbox-give-prop-list") != nullptr)
                    give_list = w;
            ctx->NavNextActivateId =
                ImHashStr(row, 0, give_list ? give_list->ID : give_popup->ID);
            frame();
            settle(3);
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SceneSandboxRigProp &&
                        observed_actions[0].value == 1.0 &&
                        observed_actions[0].pose[0] == double(shield),
                    "Props: picking the Riot Shield did not send one action 179 for Haze");
        }
        ImGui::ClosePopupsOverWindow(nullptr, false);
        settle(3);
        sb.selected = 0;
        sb.sequence += 1;
        settle(6);
        observed_actions.clear();
        info->bone_frames.clear();
        crate = free_crate;
        sb.selected = 1;
        sb.sequence += 1;
        panel.close_rail_drawers();
        settle(40);
        press("##rail-tab7");
        settle(40);
        require(panel.rail_rig_drawer_open(), "Attachment: the Rig drawer did not come back");
        observed_actions.clear();
    }

    // 10. The last character leaves: Kara's Stage left rail keeps Rig mounted
    //     showing its calm empty state; closing Rig brings Scene back cleanly.
    sb.count = 1;
    sb.selected = ~0u;
    sb.sequence = 20;
    settle(20);
    panel.close_rail_drawers();
    settle(40);
    require(!panel.rail_left_drawer_open() && !empty(panel.rail_drawer_rect(7)) &&
                !empty(panel.rail_drawer_rect(6)) && panel.rail_drawer_rect(6).x == 0,
            "Rig tab: Stage left pills did not restore after the last character left");

    // The game cancels sandbox gestures from outside any frame, before the
    // overlay even has an ImGui context: that path must not touch ImGui.
    ImGui::SetCurrentContext(nullptr);
    panel.cancel_sandbox_interaction();
    ImGui::SetCurrentContext(ctx);
    panel.cancel_sandbox_interaction();
    dolly::scene_sandbox_runtime::rig_info_stub.reset();
    dolly::rig_pose_stub.reset();
    if (device) {
        dolly::sandbox_catalog::textures::release_device_resources();
        reinterpret_cast<ID3D11ShaderResourceView*>(background)->Release();
        view->Release();
        target->Release();
        ImGui_ImplDX11_Shutdown();
        context->ClearState();
        context->Release();
        device->Release();
    }
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
    snapshot = saved_snapshot;
    dolly::scene_sandbox_stub = *saved_stub;
    std::printf("Rig tab: dual centred pills, Open Rig, calm Rig drawer, Quick pose accordion, "
                "sticky header and scroll hairline, 22 px transport clearance, transport "
                "drag / dock, Yaw ring drag / commit / Esc, bone-dot priority and middle-mouse "
                "orbit, pan and wheel, Clips search / category / favorites / hover and keyboard "
                "preview / apply / Pause / In place / Freeze stream / Clear / shared scope, "
                "Browse clips popup facets / badges / search / hover and keyboard preview / "
                "stick figure / orbit / Apply / Freeze / X, Limb IK section / pills / Pin feet / "
                "Pelvis height / diamond drag / axis arm / Esc / bake Off / Reset, Appearance "
                "bodygroup pills / checkbox / Reset / hero prop toggle / greyed build, Esc, deletion "
                "and context-free cancel passed.\n");
}

static void rail_regressions(const char* output, bool motion = false) {
    rail_motion_regressions();
    sandbox_regressions();
    rail_ui_fix_regressions(nullptr);
    rig_tab_regressions(nullptr);
    anim_dock_regressions(nullptr);
    SyntheticViewer viewer;
    SetEnvironmentVariableA("DOLLY_OVERLAY_UI", nullptr);
    auto* previous = ImGui::GetCurrentContext();
    const auto old_snapshot = snapshot;
    for (const auto size :
         {ImVec2(1280, 720), ImVec2(1920, 1080), ImVec2(2560, 1440), ImVec2(3840, 2160)}) {
        auto* ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(ctx);
        auto& io = ImGui::GetIO();
        io.DisplaySize = size;
        io.DeltaTime = 1.f / 60;
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        dolly::OverlayPanel panel;
        panel.set_studio_layout(false);
        panel.style_panel();
        panel.load_panel_fonts(1.5f);
        io.Fonts->Build();
        snapshot = {};
        snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused =
            snapshot.manual_active = true;
        snapshot.owner = dolly::EditorOwner::Panel;
        snapshot.camera_count = 2;
        snapshot.selected_camera = 0;
        snapshot.horizontal_fov = 90;
        snapshot.duration = 3;
        snapshot.tick = 3470;
        snapshot.playback_speed = .25;
        snapshot.attach_available = snapshot.attach_selected = true;
        snapshot.attach_point = 1;
        snapshot.follow_available = snapshot.dof_available = snapshot.citadel_dof_available = true;
        std::snprintf(snapshot.shot_name, sizeof(snapshot.shot_name), "Rail integration fixture");
        auto frame = [&] {
            ImGui::NewFrame();
            panel.draw_rail(snapshot);
            ImGui::Render();
        };
        auto settle = [&] {
            for (int n = 0; n < 55; ++n)
                frame();
        };
        auto find = [&](const char* part) -> ImGuiWindow* {
            for (auto* w : ctx->Windows)
                if (w->Active && std::strcmp(w->Name, part) == 0)
                    return w;
            for (auto* w : ctx->Windows)
                if (w->Active && std::strstr(w->Name, part))
                    return w;
            return nullptr;
        };
        frame();
        frame();
        require(panel.rail_enabled() && !panel.rail_drawers_open(),
                "Rail must default to closed drawers");
        require(find("##lite-timeline") && find("##rail-status"),
                "Closed rail lost transport or status");
        require(!find("Deadlock Dolly"), "Rail drew the classic panel as well");
        auto activate_tab = [&](unsigned tab) {
            panel.close_rail_drawers();
            settle();
            char name[32];
            std::snprintf(name, sizeof(name), "##rail-tab%u", tab);
            auto* button = find(name);
            require(button != nullptr, "Rail tab missing");
            ctx->NavNextActivateId = button->GetID("##rail-button");
            frame();
            settle();
        };
        constexpr const char* cards[] = {
            "##rail-tab0", "##rail-tab1", "##rail-tab2", "##rail-tab3",
            "##rail-tab4", "##rail-tab5", "##rail-tab6", "##rail-tab7",
            "##rail-tab8", "##rail-tab9", "##rail-tab10", "##rail-tab11"};
        observed_actions.clear();
        // Replay top-rail drawers: 1-col = 400 px, 2-col = 810 px.
        for (unsigned tab : {0u, 1u, 2u, 3u, 4u, 5u}) {
            activate_tab(tab);
            require(panel.rail_drawers_open(), "Keyboard could not open a Replay rail drawer");
            if (!find(cards[tab])) {
                for (auto* w : ctx->Windows)
                    if (w->Active)
                        std::fprintf(stderr, "Rail active: %s\n", w->Name);
                throw std::runtime_error(std::string("Rail shared control missing: ") + cards[tab]);
            }
            const auto rect = panel.rail_tab_rect(tab);
            require(rect.x >= -1 && rect.z <= size.x + 1, "Rail tab escaped the viewport");
            auto* bar = find("##lite-timeline");
            require(bar && bar->Pos.y >= 0 && bar->Pos.y + bar->Size.y <= size.y + 1,
                    "Rail transport clipped");
            require(observed_actions.empty(),
                    "Drawing or opening a rail drawer emitted an editor action");
            const float expected =
                (tab == 3 || tab == 4 ? 810.f : 400.f) * size.y / 1080;
            require(std::abs(find(cards[tab])->Size.x - expected) < 1.5f,
                    "Rail drawer no longer uses Kara's 400/810 px width");
        }
        // Stage left-edge drawers: flush at x = 0, body (400 or 720) + 64 px handle (+ optional scroll gutter).
        panel.set_rail_mode(1, false);
        settle();
        for (unsigned tab : {6u, 8u, 10u, 11u}) {
            activate_tab(tab);
            require(panel.rail_drawers_open(), "Keyboard could not open a Stage rail drawer");
            require(find(cards[tab]) != nullptr, "Stage drawer window missing");
            const float base_w = ((tab == 8 ? 720.f : 400.f) + 64.f) * size.y / 1080;
            const float max_w = base_w + 30.f * size.y / 1080;
            const float actual_w = find(cards[tab])->Size.x;
            require(actual_w >= base_w - 1.5f && actual_w <= max_w + 1.5f,
                    "Stage side drawer width outside Kara's card + 64 px handle range");
            require(panel.rail_drawer_rect(tab).x == 0,
                    "Left Stage slide-out is not flush at x = 0");
        }
        panel.set_rail_mode(0, false);
        settle();
        if (size.x == 1920) {
            // Slider readouts: left-click types over the value, Esc cancels without closing the
            // drawer, Ctrl+drag on the track scrubs finely and never opens typing, right-click resets.
            namespace rf = dolly::rail_fields;
            const auto sent = [&](dolly::EditorAction action, double* value) {
                bool seen = false;
                for (const auto& event : observed_actions)
                    if (event.action == action) {
                        seen = true;
                        *value = event.value;
                    }
                return seen;
            };
            const auto typing = [&] {
                return ctx->ActiveId != 0 && ctx->TempInputId == ctx->ActiveId &&
                       ctx->InputTextState.ID == ctx->ActiveId;
            };
            const auto click = [&](ImVec2 at, int button) {
                io.AddMousePosEvent(at.x, at.y);
                frame();
                io.AddMouseButtonEvent(button, true);
                frame();
                io.AddMouseButtonEvent(button, false);
                frame();
            };
            const auto double_click = [&](ImVec2 at) {
                click(at, 0);
                io.AddMouseButtonEvent(0, true);
                frame();
                io.AddMouseButtonEvent(0, false);
                frame();
            };
            // A press on the readout, `dx` px of horizontal travel in `steps`, release.
            const auto drag_readout = [&](ImVec2 at, float dx, int steps) {
                io.AddMousePosEvent(-100, -100);
                settle();  // well past the double-click window
                io.AddMousePosEvent(at.x, at.y);
                frame();
                io.AddMouseButtonEvent(0, true);
                frame();
                for (int step = 1; step <= steps; ++step) {
                    io.AddMousePosEvent(at.x + dx * float(step) / float(steps), at.y);
                    frame();
                }
                const bool held_typing = typing();
                io.AddMouseButtonEvent(0, false);
                frame();
                return held_typing;
            };
            snapshot.speed = 400;
            activate_tab(0);
            rf::ReadoutRects speed{};
            require(rf::FindReadout("Movement speed", &speed), "Movement speed has no readout");
            require(speed.value.Max.y <= size.y && speed.value.GetWidth() > 0,
                    "Movement speed readout is off screen");
            require(speed.value.Max.x <= speed.track.Max.x + 1 &&
                        speed.value.Max.y <= speed.track.Min.y,
                    "Movement speed readout left its label row");
            observed_actions.clear();
            // A single click on the value never types and sends nothing.
            // (The mouse moves onto it, as a user's does: keyboard navigation
            // opened the drawer and suppresses hover until the mouse moves.)
            io.AddMousePosEvent(-100, -100);
            frame();
            io.AddMousePosEvent(speed.value.GetCenter().x, speed.value.GetCenter().y);
            frame();
            require(ctx->MouseCursor == ImGuiMouseCursor_ResizeEW,
                    "Hovering a slider value does not show the horizontal scrub cursor");
            click(speed.value.GetCenter(), 0);
            require(!typing() && observed_actions.empty(),
                    "A single click on a slider value opened typing or sent a value");
            io.AddMousePosEvent(-100, -100);
            settle();
            double_click(speed.value.GetCenter());
            require(typing(), "Double-clicking a slider value did not open typing");
            frame();
            require(io.WantTextInput, "Typing over a slider value does not own text input");
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            frame();
            require(!typing(), "Esc did not cancel slider typing");
            require(panel.rail_drawers_open(), "Esc in slider typing closed the drawer");
            double value = 0;
            require(!sent(dolly::EditorAction::SetSpeed, &value),
                    "Esc in slider typing should cancel without emitting an action");
            observed_actions.clear();
            io.AddMousePosEvent(-100, -100);
            settle();
            double_click(speed.value.GetCenter());
            require(typing(), "A second double-click on the value did not reopen typing");
            io.AddInputCharactersUTF8("nan");
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, false);
            frame();
            require(!typing() && (!sent(dolly::EditorAction::SetSpeed, &value) || std::isfinite(value)),
                    "Typing nan into a slider emitted a non-finite value");
            observed_actions.clear();
            io.AddMousePosEvent(-100, -100);
            settle();
            double_click(speed.value.GetCenter());
            require(typing(), "A third double-click on the value did not reopen typing");
            io.AddInputCharactersUTF8("1234");
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, false);
            frame();
            require(!typing() && sent(dolly::EditorAction::SetSpeed, &value) && value == 1234,
                    "A typed slider value was not applied on Enter");
            snapshot.speed = 1234;
            settle();
            // Ctrl+press at the far left of the track: absolute positioning would jump to ~1.
            observed_actions.clear();
            const float cy = speed.track.GetCenter().y;
            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddMousePosEvent(speed.track.Min.x + 20, cy);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            require(ctx->ActiveId != 0 && !typing(), "Ctrl+press on a slider opened typing");
            io.AddMousePosEvent(speed.track.Min.x + 60, cy);
            frame();
            frame();
            io.AddMouseButtonEvent(0, false);
            frame();
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            frame();
            require(sent(dolly::EditorAction::SetSpeed, &value) && value > 1234 && value < 1500,
                    "Ctrl+drag did not scrub finely from the current value");
            snapshot.speed = value;
            settle();
            // Dragging the readout itself scrubs relative to the current value, never types;
            // Ctrl is 10x finer; Alt snaps; leftward drags lower the value.
            {
                snapshot.speed = 1000;
                settle();
                require(rf::FindReadout("Movement speed", &speed), "Movement speed has no readout");
                const ImVec2 at = speed.value.GetCenter();
                observed_actions.clear();
                require(!drag_readout(at, 60.0f, 6), "Dragging a slider value opened typing");
                double plain = 0;
                require(sent(dolly::EditorAction::SetSpeed, &plain) && plain > 1000.5,
                        "Dragging a slider value right did not raise it");
                snapshot.speed = 1000;
                settle();
                observed_actions.clear();
                io.AddKeyEvent(ImGuiMod_Ctrl, true);
                require(!drag_readout(at, 60.0f, 6), "Ctrl+dragging a slider value opened typing");
                io.AddKeyEvent(ImGuiMod_Ctrl, false);
                frame();
                double fine = 0;
                require(sent(dolly::EditorAction::SetSpeed, &fine) && fine > 1000.0 &&
                            fine - 1000.0 < (plain - 1000.0) * 0.2,
                        "Ctrl+dragging a slider value did not scrub finely");
                snapshot.speed = 1000;
                settle();
                observed_actions.clear();
                require(!drag_readout(at, -60.0f, 6), "Dragging a slider value left opened typing");
                double lower = 0;
                require(sent(dolly::EditorAction::SetSpeed, &lower) && lower < 999.5,
                        "Dragging a slider value left did not lower it");
                snapshot.speed = 1000;
                settle();
                observed_actions.clear();
                io.AddKeyEvent(ImGuiMod_Alt, true);
                require(!drag_readout(at, 47.0f, 5), "Alt+dragging a slider value opened typing");
                io.AddKeyEvent(ImGuiMod_Alt, false);
                frame();
                double snapped = 0;
                require(sent(dolly::EditorAction::SetSpeed, &snapped) && snapped > 1000.0 &&
                            std::fmod(snapped, 5.0) == 0.0,
                        "Alt+dragging a slider value did not snap to a clean step");
                snapshot.speed = value;
                settle();
                observed_actions.clear();
            }
            // ReadoutScrubStep stays finite for unclamped Log / Log1p sliders even under extreme Shift drags.
            {
                rf::SliderOpts log_opts;
                log_opts.map = dolly::scrub::Map::Log;
                log_opts.unclamped_entry = true;
                dolly::scrub::FieldScrub sc{};
                sc.mods = ~0u;
                const dolly::scrub::Mods shift = dolly::scrub::FromKeys(false, true, false);
                const float out_log = rf::ReadoutScrubStep(sc, 100.0f, 100000.0f, 1.0f, 1.0f,
                                                           10000.0f, "%.1f", log_opts, shift);
                require(std::isfinite(out_log) && out_log >= 1.0f,
                        "ReadoutScrubStep overflowed float on unclamped Log slider");
                rf::SliderOpts log1p_opts;
                log1p_opts.map = dolly::scrub::Map::Log1p;
                log1p_opts.unclamped_entry = true;
                sc.mods = ~0u;
                const float out_log1p = rf::ReadoutScrubStep(sc, 50.0f, 100000.0f, 1.0f, 0.0f,
                                                             10000.0f, "%.1f", log1p_opts, shift);
                require(std::isfinite(out_log1p) && out_log1p >= 0.0f,
                        "ReadoutScrubStep overflowed float on unclamped Log1p slider");
            }
            // Clipped SliderRow track: clicking/dragging the visible readout must never wedge ActiveId,
            // single click emits released == false, and drag-away-and-return emits released == true.
            {
                dolly::rail_kit::Context clipped_kit;
                float clipped_val = 50.0f;
                rf::Edit last_edit{};
                rf::ReadoutRects clipped_rects{};
                auto run_clipped = [&] {
                    io.DeltaTime = 1.0f / 60.0f;
                    ImGui::NewFrame();
                    dolly::rail_kit::Scope kscope(clipped_kit);
                    dolly::rail_kit::SetScale(1.0f);
                    ImGui::SetNextWindowPos(ImVec2(20, 20));
                    ImGui::SetNextWindowSize(ImVec2(260, 26));
                    if (ImGui::Begin("##clipped-sliderrow-test", nullptr,
                                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                         ImGuiWindowFlags_NoSavedSettings |
                                         ImGuiWindowFlags_NoScrollbar)) {
                        dolly::rail_kit::BeginRegion(ImGui::GetCursorScreenPos(), 240.0f);
                        last_edit = rf::SliderRow("ClippedTestRow", &clipped_val, 0.0f, 100.0f,
                                                  "%.0f");
                        dolly::rail_kit::EndRegion();
                    }
                    ImGui::End();
                    ImGui::Render();
                    rf::FindReadout("ClippedTestRow", &clipped_rects);
                };
                run_clipped();
                require(clipped_rects.value.GetWidth() > 0.0f,
                        "Clipped SliderRow test: readout rect missing");
                const ImVec2 rc = clipped_rects.value.GetCenter();
                // Single click on readout with track clipped: must release cleanly and not emit released.
                io.AddMousePosEvent(rc.x, rc.y);
                run_clipped();
                io.AddMouseButtonEvent(0, true);
                run_clipped();
                io.AddMouseButtonEvent(0, false);
                run_clipped();
                require(ctx->ActiveId == 0 && !last_edit.released && clipped_val == 50.0f,
                        "Clipped SliderRow test: single click wedged ActiveId or emitted release");
                // Drag right then back to start value: must emit released == true on mouse-up.
                for (int w = 0; w < 25; ++w)
                    run_clipped();
                io.AddMousePosEvent(rc.x, rc.y);
                run_clipped();
                io.AddMouseButtonEvent(0, true);
                run_clipped();
                io.AddMousePosEvent(rc.x + 24.0f, rc.y);
                run_clipped();
                require(clipped_val > 50.0f,
                        "Clipped SliderRow test: dragging visible readout did not change value");
                io.AddMousePosEvent(rc.x, rc.y);
                run_clipped();
                io.AddMouseButtonEvent(0, false);
                run_clipped();
                require(ctx->ActiveId == 0 && last_edit.released,
                        "Clipped SliderRow test: drag-and-return wedged ActiveId or dropped release");
                io.AddMousePosEvent(-100, -100);
                run_clipped();
            }
            // Segmented: the hit cells stay put whatever is selected (the selected item is only drawn
            // 26 px wider), so the same spot always picks the same item.
            {
                dolly::rail_kit::Context seg_kit;
                static const char* const seg_labels[3]{"One", "Two", "Three"};
                int seg_current = 0;
                auto run_seg = [&] {
                    io.DeltaTime = 1.0f / 60.0f;
                    ImGui::NewFrame();
                    dolly::rail_kit::Scope kscope(seg_kit);
                    dolly::rail_kit::SetScale(1.0f);
                    ImGui::SetNextWindowPos(ImVec2(20, 20));
                    ImGui::SetNextWindowSize(ImVec2(340, 60));
                    if (ImGui::Begin("##segmented-hit-test", nullptr,
                                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                         ImGuiWindowFlags_NoSavedSettings |
                                         ImGuiWindowFlags_NoScrollbar)) {
                        dolly::rail_kit::BeginRegion(ImGui::GetCursorScreenPos(), 300.0f);
                        dolly::rail_kit::Segmented("##seg-hit", &seg_current, seg_labels, 3, 300.0f);
                        dolly::rail_kit::EndRegion();
                    }
                    ImGui::End();
                    ImGui::Render();
                };
                const ImVec2 seg_origin(20.0f + ImGui::GetStyle().WindowPadding.x,
                                        20.0f + ImGui::GetStyle().WindowPadding.y);
                // 110 px in: inside the first item while it is the wide selected one, inside the
                // second item's equal share.
                int picked[3]{-1, -1, -1};
                for (int start = 0; start < 3; ++start) {
                    seg_current = start;
                    io.AddMousePosEvent(-100, -100);
                    for (int w = 0; w < 30; ++w)
                        run_seg();
                    io.AddMousePosEvent(seg_origin.x + 110.0f, seg_origin.y + 17.0f);
                    run_seg();
                    io.AddMouseButtonEvent(0, true);
                    run_seg();
                    io.AddMouseButtonEvent(0, false);
                    run_seg();
                    picked[start] = seg_current;
                }
                require(picked[0] == 1 && picked[1] == 1 && picked[2] == 1,
                        "Segmented: a hit cell moved with the selection");
                io.AddMousePosEvent(-100, -100);
                run_seg();
            }
            // Right-click on the readout resets to the slider's default.
            snapshot.citadel_dof_enabled = true;
            snapshot.citadel_dof_sensor = 2;
            activate_tab(3);
            rf::ReadoutRects sensor{};
            require(rf::FindReadout("Sensor size", &sensor), "Sensor size has no readout");
            observed_actions.clear();
            click(sensor.value.GetCenter(), 1);
            require(!typing() && sent(dolly::EditorAction::SetCitadelDofSensorSize, &value) &&
                        value == 1,
                    "Right-clicking a slider value did not reset it");
            rf::ReadoutRects focus{};
            require(rf::FindReadout("Focus distance###focus", &focus) && focus.value.GetWidth() > 0,
                    "Focus distance lost its clickable value readout");
            snapshot.citadel_dof_enabled = false;
            observed_actions.clear();
        }
        {
            activate_tab(3);
            auto* look = find("##rail-tab3");
            const dolly::EditorAction actions[] = {dolly::EditorAction::ToggleCitadelGlow,
                dolly::EditorAction::ToggleHealthbars, dolly::EditorAction::NearPlayerOpacityFix};
            const char* labels[] = {"Hide Citadel glow", "Hide floating health bars", "Near player opacity fix"};
            for (unsigned state : {0u, 7u}) {
                snapshot.scene_appearance_flags = static_cast<std::uint8_t>(state);
                for (unsigned i = 0; i < 3; ++i) {
                    observed_actions.clear();
                    ctx->NavNextActivateId = look->GetID(labels[i]);
                    frame();
                    require(observed_actions.size() == 1 && observed_actions[0].action == actions[i] && observed_actions[0].value == 0,
                            "Scene checkbox lost its toggle dispatch");
                    auto* nav = ctx->NavWindow;
                    require(nav != nullptr, "Scene checkbox is not keyboard accessible");
                    auto rect = nav->NavRectRel[ImGuiNavLayer_Main];
                    rect.Translate(nav->Pos);
                    require(rect.Min.x >= look->Pos.x && rect.Max.x <= look->Pos.x + look->Size.x,
                            "Scene checkbox escapes the existing drawer");
                }
            }
            observed_actions.clear();
            snapshot.playing = true;
            for (const auto* label : labels) {
                ctx->NavNextActivateId = look->GetID(label);
                frame();
            }
            require(observed_actions.empty(), "Scene checkboxes bypass playback guard");
            snapshot.playing = false;
            snapshot.scene_appearance_flags = 0;
            // Pause map events: Stage only. Replay never draws or sends it.
            {
                const bool saved_stage = snapshot.stage;
                const bool saved_choice = panel.stage_map_events_paused();
                const unsigned saved_mode = panel.timeline_mode();
                snapshot.stage = false;
                frame();
                frame();
                require(panel.stage_map_events_rect().z == 0,
                        "Pause map events is drawn in a Replay session");
                observed_actions.clear();
                ctx->NavNextActivateId = look->GetID("Pause map events##stage-map-events");
                frame();
                panel.set_stage_map_events_paused(false);
                for (int i = 0; i < 4; ++i)
                    frame();
                for (const auto& sent_action : observed_actions)
                    require(sent_action.action != dolly::EditorAction::SetStageMapEvents,
                            "Replay sent a Pause map events action");
                // Stage, published paused (bit 3): the box is checked; a click
                // resumes the map's events with one action and remembers it.
                snapshot.stage = true;
                snapshot.scene_appearance_flags = 8;
                panel.set_stage_map_events_paused(true);
                activate_tab(3);
                look = find("##rail-tab3");
                ctx->NavNextActivateId = look->GetID("More look and Post-FX##look-more");
                frame();
                frame();
                const ImVec4 box = panel.stage_map_events_rect();
                require(box.z > box.x && box.x >= look->Pos.x &&
                            box.z <= look->Pos.x + look->Size.x,
                        "Pause map events is missing from the Stage drawer");
                observed_actions.clear();
                ctx->NavNextActivateId = look->GetID("Pause map events##stage-map-events");
                frame();
                require(observed_actions.size() == 1 &&
                            observed_actions[0].action == dolly::EditorAction::SetStageMapEvents &&
                            observed_actions[0].value == 0 && !panel.stage_map_events_paused(),
                        "Pause map events did not send one Stage action to resume them");
                // A Stage session still publishing the default is re-sent the
                // remembered "off" (after the backoff), never "on".
                observed_actions.clear();
                const double until = ImGui::GetTime() + 2.0;
                while (ImGui::GetTime() < until)
                    frame();
                bool resent = false;
                for (const auto& sent_action : observed_actions)
                    if (sent_action.action == dolly::EditorAction::SetStageMapEvents) {
                        require(sent_action.value == 0, "The re-apply sent the wrong state");
                        resent = true;
                    }
                require(resent, "A remembered off was not re-applied to the Stage session");
                // Once the session publishes "running", nothing more is sent.
                snapshot.scene_appearance_flags = 0;
                observed_actions.clear();
                for (int i = 0; i < 4; ++i)
                    frame();
                for (const auto& sent_action : observed_actions)
                    require(sent_action.action != dolly::EditorAction::SetStageMapEvents,
                            "A matching Stage session was sent Pause map events again");
                panel.set_stage_map_events_paused(saved_choice);
                snapshot.stage = saved_stage;
                snapshot.scene_appearance_flags = 0;
                frame();
                panel.set_dock_mode(saved_mode);
                frame();
                observed_actions.clear();
            }
            // Debug view dropdown in the Look drawer: enabled state, dispatch, and guards.
            snapshot.debug_view = 0;
            snapshot.debug_view_available = true;
            frame();
            observed_actions.clear();
            const ImGuiID dbg_id = look->GetID("##look-debug-view");
            ctx->NavNextActivateId = dbg_id;
            frame();
            auto* nav = ctx->NavWindow;
            require(nav != nullptr, "Debug view dropdown is not keyboard accessible");
            auto dbg_rect = nav->NavRectRel[ImGuiNavLayer_Main];
            dbg_rect.Translate(nav->Pos);
            require(dbg_rect.Min.x >= look->Pos.x && dbg_rect.Max.x <= look->Pos.x + look->Size.x,
                    "Debug view dropdown escapes the Look drawer");
            auto* popup = find("##Popup_");
            require(popup != nullptr, "Debug view dropdown did not open its menu");
            const int pick = 2;
            ctx->NavNextActivateId =
                ImHashStr("##item", 0, ImHashData(&pick, sizeof(pick), popup->ID));
            frame();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SetDebugView &&
                        observed_actions[0].value == 2,
                    "Debug view dropdown did not dispatch SetDebugView");
            observed_actions.clear();
            for (unsigned guard = 0; guard < 5; ++guard) {
                snapshot.debug_view_available = guard != 0;
                snapshot.playing = guard == 1;
                snapshot.busy = guard == 2;
                snapshot.blender_exporting = guard == 3;
                dolly::recording_status_stub.state =
                    guard == 4 ? dolly::video::State::recording : dolly::video::State::idle;
                frame();
                ctx->NavNextActivateId = dbg_id;
                frame();
                require(!find("##Popup_"), "Disabled debug view dropdown opened its menu");
            }
            snapshot.debug_view_available = false;
            snapshot.playing = snapshot.busy = snapshot.blender_exporting = false;
            dolly::recording_status_stub = {};
        }
        {
            // Blender scene (.blend): Kara's section pattern in the Export drawer's right column.
            activate_tab(4);
            auto* exporter = find("##rail-tab4");
            const auto saved = snapshot;
            snapshot.camera_count = 2;
            snapshot.busy = snapshot.playing = snapshot.video_pov = false;
            snapshot.blender_exporting = false;
            frame();
            observed_actions.clear();
            ctx->NavNextActivateId = exporter->GetID("Export .blend");
            frame();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::ExportBlenderScene,
                    "Export .blend lost its ExportBlenderScene dispatch");
            auto* nav = ctx->NavWindow;
            require(nav != nullptr, "Export .blend is not keyboard accessible");
            auto rect = nav->NavRectRel[ImGuiNavLayer_Main];
            rect.Translate(nav->Pos);
            require(rect.Min.x >= exporter->Pos.x && rect.Max.x <= exporter->Pos.x + exporter->Size.x &&
                        rect.Min.x > exporter->Pos.x + exporter->Size.x * .4f,
                    "Export .blend escapes the drawer or left the right-hand column");
            for (unsigned guard = 0; guard < 2; ++guard) {
                snapshot.playing = guard == 0;
                snapshot.busy = guard == 1;
                frame();
                observed_actions.clear();
                ctx->NavNextActivateId = exporter->GetID("Export .blend");
                frame();
                require(observed_actions.empty(), "Export .blend bypasses its playback/busy guard");
            }
            snapshot.playing = snapshot.busy = snapshot.video_pov = false;
            snapshot.camera_count = 2;
            snapshot.busy = snapshot.blender_exporting = true;
            frame();
            observed_actions.clear();
            ctx->NavNextActivateId = exporter->GetID("Cancel Blender export");
            frame();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::CancelBlenderScene,
                    "A running Blender export cannot be cancelled from the drawer");
            snapshot = saved;
            frame();
            observed_actions.clear();
        }
        {
            // Relocated camera actions keep their real dispatch and use the same
            // full-width rows, drawer insets and gaps as Save Path at every scale.
            const float scale = size.y / 1080;
            activate_tab(0);
            ctx->NavNextActivateId = find("##rail-tab0")->GetID("Replace selected");
            frame();
            require(observed_actions.empty(), "Camera drawer still exposes Replace selected");
            activate_tab(5);
            auto* paths = find("##rail-tab5");
            auto activate = [&](ImGuiWindow* window, const char* label) {
                ctx->NavNextActivateId = window->GetID(label);
                frame();
                auto* nav = ctx->NavWindow;
                require(nav != nullptr, "Relocated button lost keyboard focus");
                auto rect = nav->NavRectRel[ImGuiNavLayer_Main];
                rect.Translate(nav->Pos);
                return rect;
            };
            const auto seek = activate(paths, "Seek##cp-seek");
            require(observed_actions.size() == 1 &&
                        observed_actions.back().action == dolly::EditorAction::SeekCamera &&
                        observed_actions.back().value == snapshot.selected_camera &&
                        observed_actions.back().revision == camera_revision_stub,
                    "Campaths Seek camera lost its selected-camera/revision request");
            const auto replace = activate(paths, "Replace##cp-replace");
            require(observed_actions.size() == 2 &&
                        observed_actions.back().action == dolly::EditorAction::Replace,
                    "Campaths Replace selected is disconnected");
            const auto save = activate(paths, "Save path");
            require(observed_actions.size() == 3 &&
                        observed_actions.back().action == dolly::EditorAction::SaveShot,
                    "Campaths Save path changed its action");
            observed_actions.clear();
            snapshot.bone_picker = true;
            activate(paths, "Delete##cp-del");
            activate(paths, "Clear all...##cp-clear");
            require(observed_actions.empty(), "Campaths offers deletion during Bone Picker inspection");
            activate(paths, "Cancel Bone Picker");
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::CancelBonePicker,
                    "Campaths offers no way to finish inspecting before editing cameras");
            snapshot.bone_picker = false;
            observed_actions.clear();
            snapshot.attach_preview = true;
            activate(paths, "Delete##cp-del");
            activate(paths, "Clear all...##cp-clear");
            require(observed_actions.empty(), "Attached preview permits camera deletion before detaching");
            const auto detach = activate(paths, "Detach preview");
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::AttachPreview &&
                        observed_actions[0].value == 0,
                    "Campaths offers no way to detach after finishing Bone Picker");
            observed_actions.clear();
            io.AddMousePosEvent(detach.GetCenter().x, detach.GetCenter().y);
            frame(); frame();
            io.AddMouseButtonEvent(0, true); frame();
            io.AddMouseButtonEvent(0, false); frame();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::AttachPreview &&
                        observed_actions[0].value == 0,
                    "Campaths mouse detach is disconnected");
            observed_actions.clear();
            snapshot.busy = true;
            activate(paths, "Detach preview");
            snapshot.busy = false;
            snapshot.paused = false;
            activate(paths, "Detach preview");
            snapshot.paused = true;
            snapshot.playing = true;
            activate(paths, "Detach preview");
            snapshot.playing = false;
            dolly::recording_status_stub.state = dolly::video::State::recording;
            activate(paths, "Detach preview");
            require(observed_actions.empty(), "Campaths detach bypasses operation/recording guards");
            dolly::recording_status_stub = {};
            snapshot.attach_preview = false; // Existing detach operation has acknowledged free view.
            activate(paths, "Delete##cp-del");
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::DeleteCamera,
                    "Campaths Delete remains unavailable after detaching");
            observed_actions.clear();
            activate(paths, "Clear all...##cp-clear");
            settle();
            require(observed_actions.empty(), "Campaths Clear All skipped confirmation after detaching");
            activate(paths, "Clear");
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::ClearCameraPath,
                    "Campaths Clear remains unavailable after detaching");
            observed_actions.clear();
            settle();
            // Kara Campaths toolbar: Seek and Replace sit inline on one row inside the
            // 40 px toolbar above the full-width 34 px Save path CTA (campaths.js: the
            // toolbar buttons touch, each with its own 10 px padding).
            require(seek.Min.x >= paths->Pos.x + 20 * scale &&
                        replace.Min.x >= seek.Max.x - 0.5f &&
                        std::abs(replace.Min.y - seek.Min.y) <= 1.1f &&
                        save.Min.y > replace.Max.y &&
                        std::abs(save.Min.x - paths->Pos.x - 20 * scale) <= 1.5f &&
                        std::abs(paths->Pos.x + paths->Size.x - save.Max.x - 20 * scale) <= 1.5f,
                    "Campaths toolbar and Save path do not match Kara's layout");
            observed_actions.clear();
            snapshot.paused = false;
            activate(paths, "Seek##cp-seek");
            snapshot.paused = true;
            snapshot.attach_preview = true;
            activate(paths, "Seek##cp-seek");
            snapshot.attach_preview = false;
            snapshot.playing = true;
            activate(paths, "Seek##cp-seek");
            snapshot.playing = false;
            dolly::recording_status_stub.state = dolly::video::State::recording;
            activate(paths, "Seek##cp-seek");
            activate(paths, "Replace##cp-replace");
            require(observed_actions.empty(),
                    "Relocated actions bypassed their editing/recording guards");
            dolly::recording_status_stub = {};
            auto* bar = find("##lite-timeline");
            observed_actions.clear();
            activate(bar, "Seek here###kara-seek-here");
            require(observed_actions.size() == 1 &&
                        observed_actions.back().action == dolly::EditorAction::SeekShot,
                    "Replay Bar v5 Seek here is disconnected");
            observed_actions.clear();
            std::printf(
                "Moved buttons %.0fx%.0f: Campaths toolbar + Save path, Replay Seek here, actions and guards passed.\n",
                size.x, size.y);
        }
        activate_tab(2);
        auto* card = find("##rail-tab2");
        require(card != nullptr, "Bone framing missing");
        ctx->NavNextActivateId = card->GetID("Lock vertical aim");
        frame();
        require(observed_actions.size() == 1 &&
                    observed_actions.back().action ==
                        dolly::EditorAction::SetAttachVerticalAimLock &&
                    observed_actions.back().revision == camera_revision_stub &&
                    observed_actions.back().time == 0,
                "Rail vertical aim toggle lost its real revision-bound action");
        observed_actions.clear();
        snapshot.attach_point = 0;
        frame();
        ctx->NavNextActivateId = card->GetID("Lock vertical aim");
        frame();
        for (const auto& action : observed_actions)
            std::fprintf(stderr, "Eyes action %u value %.0f\n", unsigned(action.action),
                         action.value);
        require(observed_actions.empty(), "Eyes incorrectly enabled the vertical aim toggle");
        snapshot.attach_point = 1;
        // Real numeric input must preserve Snap's large offsets and untouched axes.
        snapshot.attach_offsets[0] = 80.5;
        snapshot.attach_offsets[1] = -31.25;
        snapshot.attach_offsets[2] = 8.75;
        frame();
        ctx->NavNextActivateId = ImHashStr("##slider", 0, ImHashStr("Forward", 0, card->ID));
        ctx->NavNextActivateFlags = ImGuiActivateFlags_PreferInput;
        frame();
        frame();
        require(ctx->InputTextState.ID == ctx->ActiveId && ctx->ActiveId,
                "Kara's slider lost exact keyboard entry for a snapped offset");
        io.AddInputCharactersUTF8("75.25");
        frame();
        io.AddKeyEvent(ImGuiKey_Enter, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Enter, false);
        frame();
        frame();
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SetAttachOffsets &&
                    observed_actions[0].pose[0] == 75.25 && observed_actions[0].pose[1] == -31.25 &&
                    observed_actions[0].pose[2] == 8.75,
                "Kara's offset field lost the released value or changed another axis");
        observed_actions.clear();
        // Exercise the actual kit buttons, including a disabled group and a live safety footer.
        activate_tab(0);
        auto* camera = find("##rail-tab0");
        ctx->NavNextActivateId = camera->GetID("Capture camera here");
        frame();
        require(observed_actions.size() == 1 &&
                    observed_actions.back().action == dolly::EditorAction::Capture,
                "Kara's Capture button does not call Dolly");
        observed_actions.clear();
        dolly::recording_status_stub.state = dolly::video::State::recording;
        ctx->NavNextActivateId = camera->GetID("Capture camera here");
        frame();
        require(observed_actions.empty(), "Recording did not lock Kara's Capture button");
        ctx->NavNextActivateId = camera->GetID("Finish recording");
        frame();
        require(observed_actions.size() == 1 &&
                    observed_actions.back().action == dolly::EditorAction::StopVideo,
                "Kara's footer cannot finish recording");
        observed_actions.clear();
        dolly::recording_status_stub = {};
        snapshot.busy = true;
        ctx->NavNextActivateId = camera->GetID("Capture camera here");
        frame();
        require(observed_actions.empty(), "Waiting/working grey group emitted a camera action");
        ctx->NavNextActivateId = camera->GetID("Stop / restore");
        frame();
        require(observed_actions.size() == 1 &&
                    observed_actions.back().action == dolly::EditorAction::Stop,
                "Working state disabled Stop / restore");
        observed_actions.clear();
        snapshot.busy = false;
        activate_tab(4);
        auto* exports = find("##rail-tab4");
        ctx->NavNextActivateId = exports->GetID("Export USD camera (.usda)");
        frame();
        require(observed_actions.size() == 1 &&
                    observed_actions.back().action == dolly::EditorAction::SetVideoUsdCamera,
                "Kara's export format checkbox is disconnected");
        observed_actions.clear();
        // The custom table must own its numeric cells, preserve live Bank preview,
        // and deliver the final release after the outstanding revision is acknowledged.
        activate_tab(5);
        auto* paths = find("##rail-tab5");
        const float scale = size.y / 1080;
        const ImVec2 bank(paths->Pos.x + 323 * scale, 156 * scale);
        io.AddMousePosEvent(bank.x, bank.y);
        frame();
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMousePosEvent(bank.x + 16, bank.y);
        frame();
        require(observed_actions.size() == 1 &&
                    observed_actions.back().action == dolly::EditorAction::SetCameraRoll &&
                    observed_actions.back().revision == camera_revision_stub &&
                    observed_actions.back().time == 4,
                "Kara's Bank cell did not retain the real revision-bound live preview");
        io.AddMousePosEvent(bank.x + 24, bank.y);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        require(observed_actions.size() == 1, "Bank release bypassed the outstanding revision");
        ++camera_revision_stub;
        frame();
        require(observed_actions.size() == 2 &&
                    observed_actions.back().action == dolly::EditorAction::SetCameraRoll &&
                    observed_actions.back().revision == camera_revision_stub &&
                    observed_actions.back().time == 6,
                "Bank lost the final value while waiting for its preview acknowledgement");
        --camera_revision_stub;
        observed_actions.clear();
        io.AddMousePosEvent(-100, -100);
        frame();
        // The first step of a Bank drag selects its camera. The drag must
        // carry on from there, not stop when the selection changes.
        {
            require(snapshot.camera_count >= 2 && snapshot.selected_camera == 0,
                    "Bank drag fixture needs an unselected second camera");
            const ImVec2 other(bank.x, bank.y + 35 * scale);
            io.AddMousePosEvent(other.x, other.y);
            frame();
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMousePosEvent(other.x + 16, other.y);
            frame();
            require(observed_actions.size() == 1 &&
                        observed_actions.back().action == dolly::EditorAction::SetCameraRoll &&
                        observed_actions.back().value == 1,
                    "Bank drag on an unselected camera did not start");
            snapshot.selected_camera = 1;
            ++camera_revision_stub;
            frame();
            io.AddMousePosEvent(other.x + 32, other.y);
            frame();
            require(observed_actions.size() == 2 &&
                        observed_actions.back().action == dolly::EditorAction::SetCameraRoll &&
                        observed_actions.back().value == 1 &&
                        observed_actions.back().revision == camera_revision_stub,
                    "Bank drag stopped when its camera became the selected one");
            io.AddMouseButtonEvent(0, false);
            frame();
            ++camera_revision_stub;
            frame();
            frame();
            camera_revision_stub -= 2;
            snapshot.selected_camera = 0;
            observed_actions.clear();
            io.AddMousePosEvent(-100, -100);
            frame();
            frame();
        }
        // Curves is the live editor, with the redesigned mode tabs and bounded chrome.
        auto* bar_tab = find("##kara-bar-tab");
        require(bar_tab != nullptr, "Bottom bar tab window missing");
        ctx->NavNextActivateId = bar_tab->GetID("##kara-mode-2");
        frame();
        frame();
        require(panel.timeline_mode() == 2 &&
                    find("##lite-timeline")->Size.y <= 381 * size.y / 1080 + 1,
                "Curves did not use Kara's compact graph bar");
        bar_tab = find("##kara-bar-tab");
        ctx->NavNextActivateId = bar_tab->GetID("##kara-mode-0");
        frame();
        frame();
        require(panel.timeline_mode() == 0, "Curves could not return to Replay");
        // Replay timeline Alt+scroll zoom must update span synchronously before
        // painting ruler, cameras and playhead so frame 0 matches settled frame 1
        // with zero left/right flash or jitter.
        if (auto* tl = find("##lite-timeline")) {
            const float span_before = panel.timeline_view_end() - panel.timeline_view_start();
            const ImVec2 probe_pos(tl->Pos.x + tl->Size.x * 0.55f, tl->Pos.y + tl->Size.y * 0.45f);
            io.AddMousePosEvent(probe_pos.x, probe_pos.y);
            frame();
            io.AddKeyEvent(ImGuiMod_Alt, true);
            io.AddKeyEvent(ImGuiKey_LeftAlt, true);
            io.AddMouseWheelEvent(0.f, 1.0f);
            frame();
            const float start_z0 = panel.timeline_view_start();
            const float end_z0 = panel.timeline_view_end();
            auto capture_ruler_xs = [&]() {
                std::vector<float> xs;
                if (auto* w = find("##lite-timeline")) {
                    const float y_hi = w->Pos.y + w->Size.y * 0.72f;
                    for (const auto& v : w->DrawList->VtxBuffer)
                        if (v.pos.y <= y_hi && v.col == IM_COL32(93, 93, 93, 255))
                            xs.push_back(v.pos.x);
                }
                return xs;
            };
            const auto xs_frame0 = capture_ruler_xs();
            frame();
            const auto xs_frame1 = capture_ruler_xs();
            io.AddKeyEvent(ImGuiMod_Alt, false);
            io.AddKeyEvent(ImGuiKey_LeftAlt, false);
            io.AddMousePosEvent(-100, -100);
            frame();
            require((end_z0 - start_z0) < span_before * 0.92f,
                    "Replay timeline Alt+scroll did not zoom in");
            require(xs_frame0.size() == xs_frame1.size() && !xs_frame0.empty(),
                    "Replay timeline ruler major ticks flashed between zoom frame 0 and frame 1");
            for (std::size_t vi = 0; vi < xs_frame0.size(); ++vi)
                require(std::abs(xs_frame0[vi] - xs_frame1[vi]) <= 0.5f,
                        "Replay timeline ruler/camera geometry shifted left/right on Alt+scroll zoom");
        }
        const dolly::PickerPortrait portrait{[]() noexcept {},
                                             [](const dolly::PickerFrame&) noexcept {},
                                             []() noexcept -> ImTextureID { return 0; }};
        dolly::CameraPose picker_pose{200, 300, 400, 0, 0, 0, double(size.x / size.y)};
        dolly::picker_camera(0, 0, false, false, picker_pose, 90, {}, nullptr, nullptr);
        auto catalog = std::make_shared<dolly::PickerCatalog>();
        catalog->sequence = unsigned(size.y);
        catalog->total = 4;
        dolly::PickerSample bone_sample{};
        bone_sample.count = 4;
        const char* bone_names[] = {"head", "pelvis", "hand_R", "ankle_L"};
        for (unsigned i = 0; i < 4; ++i) {
            dolly::PickerBone bone{};
            bone.source_index = i;
            std::strcpy(bone.name, bone_names[i]);
            catalog->bones.push_back(bone);
            bone_sample.transforms[i][2] = 90 - 25 * float(i);
        }
        bone_sample.transforms[2][1] = -35;
        dolly::picker_publish(catalog);
        snapshot.bone_picker = true;
        auto sample_bones = [&] {
            dolly::picker_camera(
                catalog->sequence, 10, true, true, picker_pose, 90, {},
                [](void* p, dolly::PickerSample& out, const char*&) noexcept {
                    out = *static_cast<dolly::PickerSample*>(p);
                    return true;
                },
                &bone_sample);
        };
        auto bone_frame = [&] {
            sample_bones();
            ImGui::NewFrame();
            panel.draw_bone_picker(snapshot, portrait);
            ImGui::Render();
        };
        bone_frame();
        bone_frame();
        auto* picker = find("Bone Picker");
        require(picker && std::abs(picker->Pos.x - 59 * size.y / 1080) < 1 &&
                    std::abs(picker->Size.x - 444 * size.y / 1080) < 1,
                "Bone Picker retained the old right-side window");
        dolly::PickerFrame bone_state{};
        require(dolly::picker_snapshot(bone_state) && bone_state.ready,
                "Rail picker synthetic pose is not ready");
        std::array<double, 3> bone_point{};
        dolly::VisualizationPoint hand{};
        require(dolly::picker_position(bone_state.sample, catalog->bones[2], bone_point) &&
                    dolly::project_visualization_point(
                        {bone_state.view, bone_state.fov, size.x, size.y, 1}, bone_point, hand),
                "Rail picker hand projection failed");
        auto marker_vertices = [&](ImU32 color) {
            unsigned count = 0;
            const float radius = 14 * size.y / 1080;
            for (const auto& v : ImGui::GetBackgroundDrawList()->VtxBuffer)
                if (std::abs(v.pos.x - float(hand.x)) < radius &&
                    std::abs(v.pos.y - float(hand.y)) < radius && (!color || v.col == color))
                    ++count;
            return count;
        };
        require(marker_vertices(0) > 12,
                "Rail picker clipped the scene's hand marker behind its left drawer");
        require(marker_vertices(IM_COL32(47, 92, 183, 255)) > 8 &&
                    marker_vertices(IM_COL32(255, 255, 255, 255)) > 8,
                "Rail picker lost Kara blue marker fill or its contrasting ring");
        io.AddMousePosEvent(float(hand.x), float(hand.y));
        bone_frame();
        bone_frame();
        io.AddMouseButtonEvent(0, true);
        bone_frame();
        io.AddMouseButtonEvent(0, false);
        bone_frame();
        bone_frame();
        require(dolly::picker_snapshot(bone_state) && bone_state.selected == 2,
                "Clicking the rail scene hand marker did not select its source bone");
        // The upper switcher remains the sole preview control.
        ctx->NavNextActivateId = picker->GetID("Preview attached view");
        bone_frame();
        bone_frame();
        require(dolly::picker_snapshot(bone_state) && !bone_state.preview,
                "Duplicate footer preview action is still present");
        ctx->NavNextActivateId = picker->GetID("Attached preview");
        bone_frame();
        bone_frame();
        require(dolly::picker_snapshot(bone_state) && bone_state.preview &&
                    !find("##picker-canvas"),
                "Upper attached-preview switch did not hide overview markers/canvas");
        ctx->NavNextActivateId = picker->GetID("Return to hero overview");
        bone_frame();
        bone_frame();
        require(dolly::picker_snapshot(bone_state) && bone_state.preview,
                "Duplicate footer return action is still present");
        ctx->NavNextActivateId = picker->GetID("Hero overview");
        bone_frame();
        bone_frame();
        require(dolly::picker_snapshot(bone_state) && !bone_state.preview &&
                    marker_vertices(0) > 12,
                "Returning to hero overview did not restore bone markers");
        io.AddMousePosEvent(-100, -100);
        bone_frame();
        std::printf(
            "Bone Picker %.0fx%.0f: blue circles/rings, scene click, top view switcher and removed footer passed.\n",
            size.x, size.y);
        ctx->NavNextActivateId = picker->GetID("Cancel");
        bone_frame();
        require(observed_actions.size() == 1 &&
                    observed_actions.back().action == dolly::EditorAction::CancelBonePicker,
                "Redesigned Bone Picker lost Cancel");
        observed_actions.clear();
        dolly::picker_camera(catalog->sequence, 10, false, true, picker_pose, 90, {}, nullptr,
                             nullptr);
        snapshot.bone_picker = false;
        snapshot.object_picker = true;
        auto object_frame = [&] {
            ImGui::NewFrame();
            panel.draw_object_picker(snapshot);
            ImGui::Render();
        };
        object_frame();
        object_frame();
        picker = find("##object-picker");
        require(picker && std::abs(picker->Pos.x - 59 * size.y / 1080) < 1,
                "Object Picker retained the old right-side window");
        ctx->NavNextActivateId = picker->GetID("Close");
        object_frame();
        require(observed_actions.size() == 1 &&
                    observed_actions.back().action == dolly::EditorAction::ObjectPickerCancel,
                "Redesigned Object Picker lost Close");
        observed_actions.clear();
        snapshot.object_picker = false;
        panel.close_rail_drawers();
        settle();
        require(!panel.rail_drawers_open() && panel.rail_tab_rect(0).w < 100 * size.y / 1080,
                "Closing drawers left a live drawer");
        if (output && size.x == (motion ? 1280 : 1920)) {
            ID3D11Device* device = nullptr;
            ID3D11DeviceContext* context = nullptr;
            D3D_FEATURE_LEVEL level{};
            require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
                                                0, D3D11_SDK_VERSION, &device, &level, &context)),
                    "Rail screenshot WARP device failed");
            require(ImGui_ImplDX11_Init(device, context), "Rail screenshot renderer failed");
            ImGui_ImplDX11_NewFrame();
            auto* background = dolly::load_rail_background(device);
            require(background != nullptr, "Rail background resource missing");
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = unsigned(size.x);
            desc.Height = unsigned(size.y);
            desc.MipLevels = desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET;
            ID3D11Texture2D* target = nullptr;
            ID3D11RenderTargetView* view = nullptr;
            require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)),
                    "Rail screenshot target failed");
            require(SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
                    "Rail screenshot view failed");
            if (motion) {
                panel.close_rail_drawers();
                io.DeltaTime = 1.f / 60;
                settle();
            }
            dolly::sandbox_catalog::textures::attach(device);
            for (unsigned shot = 0; shot < (motion ? 180u : 16u); ++shot) {
                const unsigned tab = motion ? 0 : shot;
                if (motion) {
                    const float scale = size.y / 1080;
                    io.AddMousePosEvent(shot < 12 ? 80 * scale : -100,
                                        shot < 12 ? 20 * scale : -100);
                    int change = -1;
                    if (shot == 20 || shot == 55)
                        change = 0;
                    if (shot == 45)
                        change = 1;
                    if (shot == 62)
                        change = 3;
                    if (shot == 90 || shot == 130)
                        change = 5;
                    if (shot == 120 || shot == 150)
                        panel.close_rail_drawers();
                    if (change >= 0) {
                        char name[32];
                        std::snprintf(name, sizeof(name), "##rail-tab%d", change);
                        ctx->NavNextActivateId = find(name)->GetID("##rail-button");
                    }
                } else if (tab < 6)
                    activate_tab(tab);
                else if (tab == 13) { // the left-edge Scene drawer (Weather page)
                    // Publish a shot's weather the way the editor does, so the drawer shows it.
                    // The full mapping is read: poll_editor_block also accepts the hero-trails
                    // block that follows the weather page.
                    static std::vector<unsigned char> mapping(dolly::kMappingBytes);
                    const auto wire = dolly::weather::encode(
                        dolly::weather::preset_settings(dolly::weather::Preset::Blizzard), 2u,
                        "dl_midtown", 0);
                    std::memcpy(mapping.data() + dolly::weather::kWireOffset, &wire, sizeof(wire));
                    dolly::weather_runtime::poll_editor_block(mapping.data());
                    activate_tab(6);
                } else if (tab == 14 || tab == 15) {
                    // Scene -> Library / Scene: shot 14 = Props + selected Spot
                    // light, shot 15 = Lights + selected Prop.
                    snapshot.busy = snapshot.blender_exporting = false;
                    snapshot.pose = {-180, 0, 110, 10, 0, 0, 1.0};
                    std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Ready.");
                    auto& sb = dolly::scene_sandbox_stub;
                    std::memset(&sb, 0, sizeof(sb));
                    sb.sequence = tab == 14 ? 4 : 6;
                    sb.flags = dolly::scene_sandbox::kHeaderActive | dolly::scene_sandbox::kHeaderThumbs;
                    sb.count = 4;
                    sb.selected = tab == 14 ? 1 : 0;
                    if (const char* local = std::getenv("LOCALAPPDATA")) {
                        std::snprintf(sb.cache_dir.data(), sb.cache_dir.size(),
                                      "%s\\DeadlockDolly\\cache\\scene_sandbox", local);
                    }
                    for (unsigned idx = 0; idx < 4; ++idx) {
                        auto& it = sb.items[idx];
                        it.uid = idx + 1;
                        it.flags = dolly::scene_sandbox::kRowVisible | dolly::scene_sandbox::kRowShadows;
                        if (idx == 0) {
                            it.library_index = dolly::scene_sandbox::kStockPropIndex;
                            it.position[0] = 170.0f;
                            it.position[1] = -210.0f;
                            it.position[2] = 35.0f;
                            it.scale = 1.25f;
                            it.angles[1] = 45.0f;
                            std::snprintf(it.name, sizeof(it.name), "Citi Crate 01");
                            std::snprintf(it.model, sizeof(it.model), "models/props_street/citi_crate_01.vmdl");
                            std::snprintf(it.wire_model, sizeof(it.wire_model), "models/props_street/citi_crate_01.vmdl_c");
                        } else {
                            it.flags |= dolly::scene_sandbox::kRowLight;
                            it.library_index = dolly::scene_sandbox::kFirstLightIndex + idx;
                            it.light_type = idx == 1 ? 1u : (idx == 2 ? 0u : 4u);
                            it.is_light = true;
                            it.scale = 1.0f;
                            if (idx == 1) {
                                it.position[0] = 220.0f;
                                it.position[1] = -150.0f;
                                it.position[2] = 140.0f;
                                it.angles[0] = 28.0f;
                                it.angles[1] = 200.0f;
                            } else if (idx == 2) {
                                it.position[0] = 300.0f;
                                it.position[1] = -280.0f;
                                it.position[2] = 70.0f;
                            } else {
                                it.position[0] = 260.0f;
                                it.position[1] = -90.0f;
                                it.position[2] = 180.0f;
                                it.angles[0] = 35.0f;
                                it.angles[1] = 225.0f;
                            }
                            it.color[0] = 1.0f;
                            it.color[1] = 0.85f;
                            it.color[2] = 0.65f;
                            it.intensity = 6.5f;
                            it.radius = 220.0f;
                            it.inner_cone = 22.0f;
                            it.outer_cone = 42.0f;
                            std::snprintf(it.name, sizeof(it.name), idx == 1 ? "Key Spot" : (idx == 2 ? "Warm Fill" : "Rim Barn"));
                        }
                    }
                    if (auto* timeline = find("##lite-timeline")) {
                        ctx->NavNextActivateId = timeline->GetID("Replay");
                        frame();
                        settle();
                    }
                    activate_tab(6);
                    auto* scene_win = find("##rail-tab6");
                    if (scene_win) {
                        auto target_win = [&]() -> ImGuiWindow* {
                            if (auto* child = find("##drawer-scroll"))
                                return child;
                            return scene_win;
                        };
                        ctx->NavNextActivateId = target_win()->GetID(
                            "Library##scene-page");
                        frame();
                        settle();
                        ctx->NavNextActivateId = target_win()->GetID(
                            tab == 14 ? "Props##sandbox-source" : "Lights##sandbox-source");
                        frame();
                        settle();
                    }
                }
                else if (tab == 6) {
                    panel.close_rail_drawers();
                    settle();
                    viewer.publish(curve_packet());
                    viewer.tick();
                    snapshot.camera_count = 10;
                    snapshot.duration = 27;
                    snapshot.selected_camera = 0;
                    // The Curves mode lives in the bar's top #tab strip.
                    auto* bar = find("##kara-bar-tab");
                    ctx->NavNextActivateId = bar->GetID("##kara-mode-2");
                    frame();
                    settle();
                    require(panel.curve_plot_rect(0).z > panel.curve_plot_rect(0).x,
                            "Redesigned Curves did not draw the real published graph");
                    {
                        // Ease bar (After Effects): Linear, Easy Ease and Step
                        // set the selected key's outgoing segment ease on every
                        // camera group; F9 over the dock is Easy Ease. Each is
                        // one SetCameraEase carrying the preset word.
                        viewer.publish(curve_packet(10, 7, 0x12345678abcdef01ULL, 0, false, 0, 0,
                                                    false, false, 3, 0, nullptr, nullptr, true,
                                                    3, 5));
                        viewer.tick();
                        frame();
                        frame();
                        // Fit is a secondary button, clickable, apart from Ease: Fit sits
                        // in the top row, the Ease bar in the bottom row.
                        const ImVec4 fit = panel.curve_fit_rect();
                        require(fit.z > fit.x && fit.w > fit.y && fit.w <= panel.curve_ease_rect(0).y,
                                "Curves: the camera Fit button is missing or overlaps the Ease bar");
                        const ImVec4 linear = panel.curve_ease_rect(0),
                                     smooth = panel.curve_ease_rect(1),
                                     step = panel.curve_ease_rect(2);
                        require(linear.z > linear.x && smooth.x > linear.z && step.x > smooth.z &&
                                    panel.curve_source() == 0 &&
                                    panel.curve_source_rect().z > panel.curve_source_rect().x,
                                "Curves: the camera Ease bar or source switcher is missing");
                        auto press_at = [&](const ImVec4& r) {
                            io.AddMousePosEvent((r.x + r.z) * .5f, (r.y + r.w) * .5f);
                            frame();
                            io.AddMouseButtonEvent(0, true);
                            frame();
                            io.AddMouseButtonEvent(0, false);
                            frame();
                        };
                        auto ease_sent = [&](unsigned preset) {
                            for (const auto& a : observed_actions)
                                if (a.action == dolly::EditorAction::SetCameraEase && a.value == 0 &&
                                    a.pose[0] == 7 &&
                                    a.pose[2] == double(dolly::kCameraEasePreset | preset) &&
                                    a.pose[3] == 0)
                                    return true;
                            return false;
                        };
                        observed_actions.clear();
                        press_at(fit);
                        require(observed_actions.empty(), "Curves: Fit sent an edit");
                        observed_actions.clear();
                        press_at(smooth);
                        require(observed_actions.size() == 1 && ease_sent(1) &&
                                    panel.curve_camera_ease_held() &&
                                    panel.curve_camera_ease_held_word() ==
                                        (dolly::kCameraEasePreset | 1u) &&
                                    !panel.curve_camera_draft_line().empty(),
                                "Curves: Easy Ease did not send one held SetCameraEase");
                        observed_actions.clear();
                        press_at(smooth);
                        require(observed_actions.empty(), "Curves: a repeated Easy Ease was resent");
                        press_at(linear);
                        require(observed_actions.size() == 1 && ease_sent(0),
                                "Curves: Linear did not send its SetCameraEase");
                        observed_actions.clear();
                        press_at(step);
                        require(observed_actions.size() == 1 && ease_sent(2),
                                "Curves: Step is not available on a camera segment");
                        // Rotation and Framing groups ease the same segment.
                        for (int group = 1; group < 3; ++group) {
                            press_at(panel.curve_group_rect(unsigned(group)));
                            frame();
                            require(panel.curve_group() == group,
                                    "Curves: a camera group tab did not open");
                            require(panel.curve_ease_rect(1).z > panel.curve_ease_rect(1).x,
                                    "Curves: the Ease bar is missing on a camera group");
                            observed_actions.clear();
                            press_at(panel.curve_ease_rect(group == 1 ? 1 : 0));
                            require(observed_actions.size() == 1 && ease_sent(group == 1 ? 1 : 0),
                                    "Curves: the Ease bar is disabled on a camera group");
                        }
                        press_at(panel.curve_group_rect(0));
                        frame();
                        observed_actions.clear();
                        press_at(step);
                        observed_actions.clear();
                        {
                            // Over the graph (the Ease bar is the card's bottom row).
                            const ImVec4 graph = panel.curve_plot_rect(0);
                            io.AddMousePosEvent((graph.x + graph.z) * .5f, (graph.y + graph.w) * .5f);
                        }
                        frame();
                        require(panel.curve_ease_key_live(),
                                "Curves: F9 is not claimed over the camera Curves dock");
                        observed_actions.clear();
                        io.AddKeyEvent(ImGuiKey_F9, true);
                        frame();
                        io.AddKeyEvent(ImGuiKey_F9, false);
                        frame();
                        require(observed_actions.size() == 1 && ease_sent(1),
                                "Curves: F9 did not apply Easy Ease to the camera key");
                        io.AddMousePosEvent(-100, -100);
                        viewer.publish(curve_packet());
                        viewer.tick();
                        frame();
                        observed_actions.clear();
                    }
                } else if (tab == 7) {
                    // The camera graph is the single After Effects-style canvas:
                    // one lane, no stacked graphs or original overlay. An interior
                    // key shows both gold Bezier handles (left: the incoming
                    // segment's x2 / y2, right: the outgoing x1 / y1); a drag
                    // bends the segment live, Esc cancels it, a release is one
                    // SetCameraEase held on screen until the list revision
                    // publishes, and a graph that is ahead of the list keeps
                    // the last plot (no "Updating").
                    require(panel.curve_lane_count() == 1 && !panel.curve_compare() &&
                                panel.curve_before_revision() == 0,
                            "Curves: the camera graph still stacks lanes or an original");
                    snapshot.selected_camera = 2;
                    viewer.publish(curve_packet(10, 7, 0x12345678abcdef01ULL, 0, false, 2, 0,
                                                false, false, 3, 0, nullptr, nullptr, true, 3,
                                                5));
                    viewer.tick();
                    frame();
                    frame();
                    const ImVec2 key = panel.curve_selected_point(0),
                                 left = panel.curve_camera_handle_point(2),
                                 right = panel.curve_camera_handle_point(0);
                    require(key.x > 0 && left.x > 0 && left.x < key.x && right.x > key.x &&
                                panel.curve_tangent_point(0).x == 0,
                            "Curves: an interior camera key lacks its left and right Bezier handles");
                    // Esc cancels a handle drag: nothing is sent.
                    observed_actions.clear();
                    io.AddMousePosEvent(left.x, left.y);
                    frame();
                    io.AddMouseButtonEvent(0, true);
                    frame();
                    io.AddMousePosEvent(left.x - 12, left.y + 20);
                    frame();
                    require(panel.curve_camera_ease_dragging() &&
                                panel.curve_camera_ease_segment() == 1,
                            "Curves: the left handle does not drag the incoming segment");
                    io.AddKeyEvent(ImGuiKey_Escape, true);
                    frame();
                    io.AddKeyEvent(ImGuiKey_Escape, false);
                    io.AddMouseButtonEvent(0, false);
                    frame();
                    require(observed_actions.empty() && !panel.curve_camera_ease_dragging(),
                            "Curves: Esc did not cancel a camera handle drag");
                    observed_actions.clear();
                    io.AddMousePosEvent(right.x, right.y);
                    frame();
                    io.AddMouseButtonEvent(0, true);
                    frame();
                    io.AddMousePosEvent(right.x + 20, right.y - 24);
                    frame();
                    io.AddMousePosEvent(right.x + 22, right.y - 25);
                    frame();
                    require(panel.curve_camera_ease_dragging() &&
                                panel.curve_camera_ease_segment() == 2 &&
                                panel.curve_camera_draft_line().size() > 32 &&
                                observed_actions.empty(),
                            "Curves: a right handle drag does not bend its segment live");
                    io.AddMouseButtonEvent(0, false);
                    frame();
                    require(observed_actions.size() == 1 &&
                                observed_actions[0].action == dolly::EditorAction::SetCameraEase &&
                                observed_actions[0].value == 2 &&
                                (std::uint32_t(observed_actions[0].pose[2]) &
                                 dolly::kCameraEaseBezier) != 0 &&
                                panel.curve_camera_ease_held(),
                            "Curves: a camera handle release is not one held SetCameraEase");
                    // The editor publishes ahead of the list: the plot stays.
                    viewer.publish(curve_packet(10, 8, 0x12345678abcdef01ULL, 0, false, 2, 0,
                                                false, false, 3, 0, nullptr, nullptr, true, 3,
                                                9));
                    viewer.tick();
                    frame();
                    require(panel.curve_showing_last_graph() &&
                                panel.curve_plot_rect(0).z > panel.curve_plot_rect(0).x,
                            "Curves: a catching-up camera edit blanked the graph");
                    io.AddMousePosEvent(-100, -100);
                    snapshot.selected_camera = 0;
                    viewer.publish(curve_packet());
                    viewer.tick();
                    frame();
                    frame();
                    observed_actions.clear();
                } else if (tab == 8)
                    snapshot.bone_picker = true;
                else if (tab == 9) {
                    snapshot.bone_picker = false;
                    snapshot.object_picker = true;
                }
                if (tab == 11) {
                    snapshot.bone_picker = snapshot.object_picker = false;
                    snapshot.scene_appearance_flags = 7;
                    snapshot.debug_view = 2;
                    snapshot.debug_view_available = true;
                    activate_tab(3);
                }
                if (tab == 12) {
                    // Export drawer while a Blender .blend export runs (Dolly busy).
                    snapshot.scene_appearance_flags = 0;
                    snapshot.debug_view = 0;
                    snapshot.debug_view_available = false;
                    snapshot.busy = snapshot.blender_exporting = true;
                    std::snprintf(snapshot.message, sizeof(snapshot.message), "%s",
                                  "Exporting camera: Dolly plays the shot once without recording video...");
                    activate_tab(4);
                }
                if (tab == 5) {
                    ctx->NavNextActivateId = find("##rail-tab0")->GetID("##rail-button");
                    frame();
                    settle();
                }
                ImGui_ImplDX11_NewFrame();
                if (tab == 8) {
                    sample_bones();
                    dolly::picker_select(catalog->sequence, 2);
                    sample_bones();
                }
                ImGui::NewFrame();
                if (tab == 8)
                    panel.draw_bone_picker(snapshot, portrait);
                else if (tab == 9)
                    panel.draw_object_picker(snapshot);
                else if (tab == 10)
                    panel.draw_shader_notice();
                else {
                    if (tab == 14 || tab == 15) {
                        // Warm one frame so ##sandbox-scene is past ImGui's appearing frame.
                        panel.draw_sandbox_scene(snapshot);
                        panel.draw_rail(snapshot, reinterpret_cast<ImTextureID>(background));
                        ImGui::Render();
                        ImGui_ImplDX11_NewFrame();
                        ImGui::NewFrame();
                        panel.draw_sandbox_scene(snapshot);
                    }
                    panel.draw_rail(snapshot, reinterpret_cast<ImTextureID>(background));
                }
                ImGui::Render();
                const float clear[] = {.08f, .09f, .1f, 1};
                context->ClearRenderTargetView(view, clear);
                context->OMSetRenderTargets(1, &view, nullptr);
                ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
                desc.BindFlags = 0;
                desc.Usage = D3D11_USAGE_STAGING;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                ID3D11Texture2D* readback = nullptr;
                require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &readback)),
                        "Rail readback failed");
                context->CopyResource(readback, target);
                D3D11_MAPPED_SUBRESOURCE pixels{};
                require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &pixels)),
                        "Rail map failed");
                std::ofstream file(std::string(output) + "-" + std::to_string(shot) + ".ppm",
                                   std::ios::binary);
                file << "P6\n" << unsigned(size.x) << " " << unsigned(size.y) << "\n255\n";
                for (unsigned y = 0; y < unsigned(size.y); ++y)
                    for (unsigned x = 0; x < unsigned(size.x); ++x)
                        file.write(static_cast<const char*>(pixels.pData) + y * pixels.RowPitch +
                                       x * 4,
                                   3);
                context->Unmap(readback, 0);
                readback->Release();
            }
            dolly::sandbox_catalog::textures::release_device_resources();
            std::memset(&dolly::scene_sandbox_stub, 0, sizeof(dolly::scene_sandbox_stub));
            background->Release();
            view->Release();
            target->Release();
            ImGui_ImplDX11_Shutdown();
            context->ClearState();
            context->Release();
            device->Release();
        }
        dolly::picker_camera(catalog->sequence, 10, false, true, picker_pose, 90, {}, nullptr,
                             nullptr);
        ImGui::DestroyContext(ctx);
        std::printf(
            "Rail %.0fx%.0f: six top drawers, the left Scene slide-out, live transport, "
            "keyboard, state guards, vertical aim revision and close passed.\n",
            size.x, size.y);
    }
    ImGui::SetCurrentContext(previous);
    snapshot = old_snapshot;
    observed_actions.clear();
}
