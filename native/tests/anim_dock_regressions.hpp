#pragma once
#include "../src/dolly_rail_design.hpp"
#include "dolly_source_axes.hpp"
// The bottom dock's Anim mode, at 720p, 1080p, 1440p and 4K:
//  - one Replay | Campaths | Curves | Anim pill strip in every mode, with no
//    overlap between the pills, the Curves divider / groups and Play
//    cinematic;
//  - the Anim toolbar fits the dock in one row with no overlaps;
//  - a ruler drag scrubs through the runtime override (no action) and the
//    release commits the playhead once; Shift + drag snaps it to clip edges,
//    pose / move / camera keys and the ends, and the ruler marks where Loop
//    repeats (the end of the longest animation);
//  - a diamond click selects the key and jumps the playhead; a diamond drag
//    and a clip-bar drag each send exactly one retime / edit action;
//  - + Key Pose captures the selected character at the playhead, Delete
//    removes the selected key, and Escape clears every override;
//  - Option A crossfades: overlapping strips fuse into one band with an X,
//    trim handles show only on a hovered strip (an edge inside a crossfade
//    only while it is the edge under the pointer), the band names its length;
//  - the Blend field sits in the toolbar row; right-click Duplicate after
//    chains a copy; + Add Clip opens Browse clips over the dock and its
//    + Chain sends one chain action and keeps the popup open;
//  - Delete or Backspace with both a Scene character and an Anim item
//    selected deletes only the timeline item, never the character;
//  - overflowing lanes show a right-edge vertical scrollbar; the wheel scrolls
//    them, Ctrl+Wheel / the ruler / the bottom bar zoom, right- and
//    middle-drag pan both ways, and Escape cancels a scrollbar drag;
//  - the top edge shows a centred resize grip pill;
//  - the Camera lane: a Cam / Free lock pill that toggles the camera lock,
//    the shot's cameras as gold diamonds; a click selects and jumps the
//    playhead, a drag retimes with one full-shot SetCameraTime, a double
//    click views the camera, Delete / Backspace delete the camera (never a
//    Scene object), and the right-click menus view / replace / delete a
//    camera or capture one at the clicked time;
//  - cancelling with no ImGui context makes no ImGui call.
// With `output`, writes the 1080p review capture (PPM) there.
static void anim_dock_regressions(const char* output) {
    namespace sr = dolly::scene_sandbox_runtime;
    namespace ss = dolly::scene_sandbox;
    namespace an = dolly::anim;
    struct Config {
        ImVec2 size;
        float dpi;
        const char* tag;
    };
    const auto overlap = [](ImVec4 a, ImVec4 b) {
        return std::min(a.z, b.z) > std::max(a.x, b.x) && std::min(a.w, b.w) > std::max(a.y, b.y);
    };
    const auto empty = [](ImVec4 r) { return r.z <= r.x || r.w <= r.y; };
    for (const Config config : {Config{ImVec2(1280, 720), 1.0f, "720p"},
                                Config{ImVec2(1920, 1080), 1.0f, "1080p"},
                                Config{ImVec2(2560, 1440), 1.0f, "1440p"},
                                Config{ImVec2(3840, 2160), 1.5f, "2160p"}}) {
        auto* previous = ImGui::GetCurrentContext();
        const auto saved_snapshot = snapshot;
        auto saved_stub = std::make_unique<dolly::SceneSandboxConfig>(dolly::scene_sandbox_stub);
        const auto saved_catalog = sr::clip_catalog_stub;
        auto* ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(ctx);
        auto& io = ImGui::GetIO();
        io.DisplaySize = config.size;
        io.DeltaTime = 1.f / 60;
        io.IniFilename = nullptr;
        dolly::OverlayPanel panel;
        panel.style_panel();
        panel.load_panel_fonts(config.dpi);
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
        snapshot.view_width = width;
        snapshot.view_height = height;
        snapshot.duration = 8;
        snapshot.speed = 400;
        snapshot.pose = {-180, 0, 110, 10, 0, 0, 1.0};
        std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Ready.");

        // A crate (keyed to move) and Abrams (two crossfading clips, a pose key).
        auto& sb = dolly::scene_sandbox_stub;
        std::memset(&sb, 0, sizeof(sb));
        sb.sequence = 8;
        sb.flags = ss::kHeaderActive;
        sb.count = 2;
        sb.selected = 1;
        auto& crate = sb.items[0];
        crate.uid = 1;
        crate.flags = ss::kRowVisible | ss::kRowShadows;
        crate.library_index = ss::kStockPropIndex;
        crate.scale = 1.0f;
        std::snprintf(crate.name, sizeof(crate.name), "Citi Crate 01");
        std::snprintf(crate.model, sizeof(crate.model), "models/props_street/citi_crate_01.vmdl");
        std::snprintf(crate.wire_model, sizeof(crate.wire_model),
                      "models/props_street/citi_crate_01.vmdl_c");
        auto& hero = sb.items[1];
        hero = crate;
        hero.uid = 2;
        hero.flags |= ss::kRowRig;
        std::snprintf(hero.name, sizeof(hero.name), "Abrams");
        std::snprintf(hero.model, sizeof(hero.model), "models/heroes_wip/abrams/abrams.vmdl");
        std::snprintf(hero.wire_model, sizeof(hero.wire_model),
                      "models/heroes_wip/abrams/abrams.vmdl_c");
        {
            auto catalog = std::make_shared<sr::ClipCatalog>();
            catalog->model = hero.model;
            catalog->ready = true;
            sr::ClipRow run, melee, idle;
            run.id = 0x1001;
            run.name = "Item Run N";
            run.duration = 0.6f;
            run.frames = 19;
            run.looping = true;
            melee.id = 0x1002;
            melee.name = "Melee Quick 1";
            melee.duration = 0.67f;
            melee.frames = 21;
            melee.category = 4;
            idle.id = 0x1003;
            idle.name = "Hideout Stand Idle";
            idle.duration = 1.8f;
            idle.frames = 55;
            idle.looping = true;
            idle.category = 0;
            catalog->rows = {run, melee, idle};
            catalog->own_count = 3;
            sr::clip_catalog_stub = catalog;
        }
        auto timeline = std::make_shared<an::Timeline>();
        timeline->sequence = 2;
        timeline->duration = 4.0f;
        timeline->loop = true;
        an::Strip run;
        run.uid = 2;
        run.clip_id = 0x1001;
        run.start = 0.0f;
        run.length = 1.0f;
        an::Strip melee = run;
        melee.clip_id = 0x1002;
        melee.start = 0.6f;
        melee.length = 1.6f;
        melee.loop = false;
        an::Strip idle = run;
        idle.clip_id = 0x1003;
        idle.start = 2.05f;  // a 0.15 s crossfade out of the melee
        idle.length = 1.8f;
        timeline->strips = {run, melee, idle};
        an::PoseKey look;
        look.uid = 2;
        look.time = 1.4f;
        look.pose.set_detail(dolly::rig::Detail::LookAt, 1);
        timeline->poses = {look};
        an::MoveKey slide;
        slide.uid = 1;
        slide.time = 0.0f;
        slide.easing = an::Easing::Smooth;  // Curves Bezier handle test starts from Easy Ease
        an::MoveKey slid = slide;
        slid.time = 2.2f;
        slid.position[0] = 120.0f;
        timeline->moves = {slide, slid};
        dolly::anim_timeline_stub = timeline;
        sr::anim_clock_stub = {};
        sr::anim_clock_stub.active = true;
        sr::anim_clock_stub.running = true;
        sr::anim_clock_stub.duration = 4.0f;
        sr::anim_clock_stub.loop = true;

        ImTextureID background = 0;
        ID3D11ShaderResourceView* help_backdrop = nullptr;
        ID3D11ShaderResourceView* help_emblem = nullptr;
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
        auto activate = [&](const char* id) {
            if (std::strcmp(id, "Replay") == 0 || std::strcmp(id, "Curves") == 0 ||
                std::strcmp(id, "Anim") == 0) {
                auto* tab = find("##kara-bar-tab");
                require(tab != nullptr, "Anim dock: bottom bar tab window missing");
                const char* mid = std::strcmp(id, "Curves") == 0 ? "##kara-mode-2"
                                : std::strcmp(id, "Anim") == 0   ? "##kara-mode-3"
                                                                 : "##kara-mode-0";
                ctx->NavNextActivateId = tab->GetID(mid);
                frame();
                settle(3);
                return;
            }
            auto* bar = find("##lite-timeline");
            require(bar != nullptr, "Anim dock: bottom dock window missing");
            ctx->NavNextActivateId = bar->GetID(id);
            frame();
            settle(3);
        };
        auto move = [&](ImVec2 at) {
            io.AddMousePosEvent(at.x, at.y);
            frame();
        };
        auto button = [&](int which, bool down) {
            io.AddMouseButtonEvent(which, down);
            frame();
        };
        settle(20);
        // WARP captures at 1080p (and 720p for the help card proof; the 1080p
        // run overwrites every shared name after it).
        if (output && (config.size.x == 1920 || config.size.x == 1280)) {
            D3D_FEATURE_LEVEL level{};
            require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                                nullptr, 0, D3D11_SDK_VERSION, &device, &level,
                                                &context)),
                    "Anim dock capture WARP device failed");
            require(ImGui_ImplDX11_Init(device, context), "Anim dock capture renderer failed");
            ImGui_ImplDX11_NewFrame();
            background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(device));
            require(background != 0, "Anim dock capture background missing");
            help_backdrop = dolly::load_help_card_backdrop(device);
            help_emblem = dolly::load_help_card_emblem(device);
            require(help_backdrop && help_emblem, "Anim dock capture help card art missing");
            dolly::rail_kit::SetHelpCardArt(reinterpret_cast<ImTextureID>(help_backdrop),
                                            reinterpret_cast<ImTextureID>(help_emblem));
            desc.Width = width;
            desc.Height = height;
            desc.MipLevels = desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET;
            require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)) &&
                        SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
                    "Anim dock capture target failed");
            std::error_code error;
            std::filesystem::create_directories(output, error);
        }
        bool capture_guides = false;  // also draw the viewport path guides
        auto capture = [&](const char* name) {
            if (!device) {
                frame();
                return;
            }
            ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            if (capture_guides) {
                panel.reset_guides();
                panel.draw_path_guides(snapshot, dolly::visualization_snapshot());
            }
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
                    "Anim dock capture readback failed");
            context->CopyResource(readback, target);
            D3D11_MAPPED_SUBRESOURCE pixels{};
            require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &pixels)),
                    "Anim dock capture map failed");
            const auto path = std::filesystem::path(output) / (std::string(name) + ".ppm");
            std::ofstream file(path, std::ios::binary);
            file << "P6\n" << width << " " << height << "\n255\n";
            for (unsigned y = 0; y < height; ++y)
                for (unsigned x = 0; x < width; ++x)
                    file.write(static_cast<const char*>(pixels.pData) + y * pixels.RowPitch + x * 4,
                               3);
            context->Unmap(readback, 0);
            readback->Release();
        };

        // 1. Kara Replay Bar v5 #tab strip in Replay, Curves, and Anim:
        //    Replay (0), Curves (2), Anim (3) pills sit inside ##kara-bar-tab without overlap.
        auto pills_clear = [&](const char*, float) {
            auto* tab = find("##kara-bar-tab");
            require(tab != nullptr, "Anim dock: bottom bar tab window missing");
            constexpr unsigned kModes[3]{0u, 2u, 3u};
            for (unsigned ai = 0; ai < 3; ++ai) {
                const ImVec4 pill = panel.dock_mode_rect(kModes[ai]);
                require(!empty(pill), "Anim dock: a mode pill is missing");
                require(pill.x >= tab->Pos.x && pill.z <= tab->Pos.x + tab->Size.x,
                        "Anim dock: a mode pill leaves the tab bar");
                for (unsigned aj = ai + 1; aj < 3; ++aj)
                    require(!overlap(pill, panel.dock_mode_rect(kModes[aj])),
                            "Anim dock: two mode pills overlap");
            }
        };
        require(panel.timeline_mode() == 0, "Anim dock: the dock does not open in Replay");
        pills_clear("Replay", 312);  // Play cinematic
        activate("Curves");
        require(panel.timeline_mode() == 2, "Anim dock: Curves did not open");
        pills_clear("Curves", 312);  // the divider before Position / Rotation / Lens
        activate("Anim");
        require(panel.timeline_mode() == 3, "Anim dock: Anim did not open");
        settle(4);
        pills_clear("Anim", 312);
        auto* dock = find("##lite-timeline");
        require(dock != nullptr && dock->Size.y >= 240.0f * s - 1.0f &&
                    dock->Size.y <= 560.0f * s + 1.0f,
                "Anim dock: default auto-fit height is out of range");
        require(dock->Pos.y + dock->Size.y <= config.size.y,
                "Anim dock: the dock leaves the screen");
        // 1b. The scene viewport refuses input over the whole Anim dock, at
        //     its default height and resized to its tallest.
        auto guards_dock = [&](const char* what) {
            auto* shown = find("##lite-timeline");
            require(shown != nullptr, "Anim dock: bottom dock window missing");
            const ImVec4 guard = panel.scene_transport_guard(snapshot, config.size, s);
            if (!(guard.x <= shown->Pos.x && guard.z >= shown->Pos.x + shown->Size.x &&
                  guard.y <= shown->Pos.y && guard.w >= shown->Pos.y + shown->Size.y)) {
                std::fprintf(stderr, "%s %s: guard y %.1f..%.1f, dock y %.1f..%.1f\n",
                             config.tag, what, guard.y, guard.w, shown->Pos.y,
                             shown->Pos.y + shown->Size.y);
                require(false, "Anim dock: the scene viewport takes input over the dock");
            }
        };
        guards_dock("240 px");
        // 1c. A drawer slider drag whose section stops drawing lapses after a
        //     frame, and a cancel drops every drawer drag at once.
        {
            dolly::SandboxUiState ui{};
            dolly::mark_drag(ui.cloth_edit, true);
            dolly::mark_drag(ui.detail_edit, true);
            dolly::mark_drag(ui.ik_edit, true);
            dolly::settle_stale_drag(ui.cloth_edit);
            require(ui.cloth_edit.dragging, "Anim dock: a drawn drag lapsed at once");
            frame();
            frame();
            dolly::settle_stale_drag(ui.cloth_edit);
            require(!ui.cloth_edit.dragging, "Anim dock: an undrawn cloth drag never lapses");
            require(ui.detail_edit.dragging, "Anim dock: settling one drag touched another");
            dolly::clear_drawer_drags(ui);
            require(!ui.detail_edit.dragging && !ui.ik_edit.dragging,
                    "Anim dock: a cancel leaves a drawer drag");
        }
        panel.set_anim_dock_height(560.0f);
        settle(3);
        require(find("##lite-timeline")->Size.y > 300.0f * s,
                "Anim dock: the dock did not grow");
        guards_dock("560 px");
        panel.set_anim_dock_height(310.0f);
        settle(3);
        dock = find("##lite-timeline");

        // 2. The toolbar: Kara's one-row #top (Add v, Rec|Key, Transport, Time,
        //    Tools, Blend, Overlays, Audio, Info), no overlaps, inside the dock.
        const ImVec4 area = panel.anim_rect(0);
        constexpr unsigned kToolbar[]{13, 4, 1, 2, 3, 11, 28, 29, 31, 8};
        constexpr unsigned kTools = unsigned(std::size(kToolbar));
        for (unsigned at = 0; at < kTools; ++at) {
            const ImVec4 r = panel.anim_rect(kToolbar[at]);
            require(!empty(r), "Anim dock: a toolbar control is missing");
            require(r.x >= area.x && r.z <= area.z && r.y >= area.y && r.w <= area.w,
                    "Anim dock: a toolbar control leaves the dock");
            for (unsigned pill = 0; pill < 4; ++pill)
                require(!overlap(r, panel.dock_mode_rect(pill)),
                        "Anim dock: a toolbar control overlaps a mode pill");
            for (unsigned next = at + 1; next < kTools; ++next)
                require(!overlap(r, panel.anim_rect(kToolbar[next])),
                        "Anim dock: two toolbar controls overlap");
            if (at)
                require(r.x >= panel.anim_rect(kToolbar[at - 1]).z - 1.0f,
                        "Anim dock: the toolbar is not one left-to-right row");
        }
        // 2'. Balanced margins: the (i) button ends flush with kTrackEnd = 1100
        //     (20 px from the 1120 px dock edge, matching Kara #top padding), with
        //     clear air around Blend and Overlays.
        {
            const ImVec4 info = panel.anim_rect(8), blend = panel.anim_rect(11),
                         time_r = panel.anim_rect(3);
            const float right_margin = dock->Pos.x + 1120.0f * s - info.z;
            if (std::abs(right_margin - 20.0f * s) > 1.5f) {
                std::fprintf(stderr, "%s: toolbar right margin %.1f (expected %.1f)\n", config.tag,
                             right_margin, 20.0f * s);
                require(false, "Anim dock: the (i) button's right margin is not 20 px");
            }
            require(empty(panel.anim_audio_button_rect()) &&
                        blend.x - time_r.z >= 10.0f * s - .5f && info.x > blend.z,
                    "Anim dock: the toolbar's right groups are cramped or extra audio pill returned");
        }
        const ImVec4 ruler = panel.anim_rect(9), lanes = panel.anim_rect(10);
        require(!empty(ruler) && !empty(lanes) && ruler.w <= lanes.y + 1.0f &&
                    lanes.w <= area.w,
                "Anim dock: ruler and lanes out of place");
        const float x0 = ruler.x, x1 = ruler.z;
        auto x_at = [&](double time) {
            const float pad = 14.0f * s;
            return (x0 + pad) + float(time / 4.0) * ((x1 - x0) - 2.0f * pad);
        };
        // Lane centres in design px: with 0 markers the marker strip collapses
        // to 0 px (ruler at 57, lanes at 79).
        auto y_at = [&](float design) { return dock->Pos.y + design * s; };
        capture("anim_dock_ui_warp");

        // 2a. The (i) Shortcuts & visual timeline anatomy modal (Kara #keys):
        //     clicking (i) opens it cleanly above the bar, fully on screen.
        {
            const ImVec4 info = panel.anim_rect(8);
            const ImVec2 ic((info.x + info.z) * .5f, (info.y + info.w) * .5f);
            move(ic);
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            settle(3);
            ImGuiWindow* keys_win = find("##kara-keys-panel");
            require(keys_win != nullptr && keys_win->Active,
                    "Anim dock: clicking (i) did not open Kara's Shortcuts & anatomy panel");
            require(keys_win->Pos.x >= 0.0f && keys_win->Pos.y >= 0.0f &&
                        keys_win->Pos.x + keys_win->Size.x <= config.size.x + 1.0f &&
                        keys_win->Pos.y + keys_win->Size.y <= config.size.y + 1.0f &&
                        keys_win->Size.x >= 1000.0f * s && keys_win->Size.y >= 400.0f * s,
                    "Anim dock: Kara's Shortcuts & anatomy panel leaves the display");
            capture((std::string("stage39_anim_help_card_") + config.tag + "_warp").c_str());
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            move(ImVec2(-100, -100));
            settle(3);
            keys_win = find("##kara-keys-panel");
            require(keys_win == nullptr || !keys_win->Active,
                    "Anim dock: clicking (i) again did not close Kara's Shortcuts panel");
        }

        // 2b. Option A crossfades: two fused bands with an X, no trim handle
        //     at rest, handles only where the pointer is.
        const float lane_y = y_at(129.0f);  // Abrams' Clip lane centre
        move(ImVec2(-100, -100));
        frame();
        require(panel.anim_crossfades_drawn() == 2, "Anim dock: the two crossfades are not drawn");
        const ImVec4 band = panel.anim_rect(12);
        require(!empty(band) && std::abs(band.x - x_at(0.6)) <= 1.5f &&
                    std::abs(band.z - x_at(1.0)) <= 1.5f && band.y >= lanes.y && band.w <= lanes.w,
                "Anim dock: the first crossfade band is out of place");
        require(panel.anim_trims_drawn() == 0, "Anim dock: trim handles show with no hover");
        move(ImVec2(x_at(0.3), lane_y));
        frame();
        require(panel.anim_trims_drawn() == 1,
                "Anim dock: a hovered strip shows more than its free edge");
        move(ImVec2(x_at(0.6) + 2.0f * s, lane_y));
        frame();
        require(panel.anim_trims_drawn() == 1,
                "Anim dock: the edge inside the crossfade does not show alone under the pointer");
        move(ImVec2(x_at(1.4), lane_y));
        frame();
        require(panel.anim_trims_drawn() == 0,
                "Anim dock: a strip between two crossfades shows its inner edges on hover");
        move(ImVec2(x_at(3.2), lane_y));
        frame();
        require(panel.anim_trims_drawn() == 1, "Anim dock: the last strip's free edge is hidden");
        move(ImVec2(x_at(0.8), lane_y));
        for (int f = 0; f < 24; ++f)
            frame();
        bool named = false;
        for (auto* window : ctx->Windows)
            named |= window->Active && std::strstr(window->Name, "##Tooltip") != nullptr;
        require(named, "Anim dock: hovering a crossfade does not show its length");
        move(ImVec2(-100, -100));
        frame();

        // 3. Ruler scrub: the runtime override follows; the release commits once.
        observed_actions.clear();
        const auto sets = sr::anim_scrub_sets, clears = sr::anim_scrub_clears;
        move(ImVec2(x_at(1.0), (ruler.y + ruler.w) * .5f));
        button(0, true);
        require(panel.anim_drag() == 1 && sr::anim_scrub_sets > sets,
                "Anim dock: a ruler press did not start a scrub");
        move(ImVec2(x_at(2.0), (ruler.y + ruler.w) * .5f));
        require(std::abs(sr::anim_clock_stub.time - 2.0) < 0.02,
                "Anim dock: the scrub does not follow the pointer");
        require(observed_actions.empty(), "Anim dock: scrubbing sent an action");
        button(0, false);
        require(panel.anim_drag() == 0 && sr::anim_scrub_clears > clears,
                "Anim dock: the release did not end the scrub");
        require(observed_actions.size() == 2 &&
                    observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline &&
                    observed_actions[0].pose[0] == 1 &&
                    std::abs(observed_actions[0].pose[1] - 2.0) < 0.02 &&
                    observed_actions[1].action == dolly::EditorAction::SeekReplayTick &&
                    std::abs(observed_actions[1].value -
                             (3389.0 + std::round(observed_actions[0].pose[1] * 64.0))) <= 1.0,
                "Anim dock: the release did not commit the playhead and sync replay tick once");

        // 3b. Loop repeats at the end of the longest animation: Hideout Stand
        //     Idle ends at 3.85 s of the 4 s timeline, and the ruler marks it
        //     with a quiet loop-end bracket. The playhead still scrubs past it.
        {
            const float mid_ruler = (ruler.y + ruler.w) * .5f;
            require(std::abs(an::playback_end(*dolly::anim_timeline_stub) - 3.85) < 1e-4,
                    "Anim dock: the playback end is not the longest clip's end");
            require(std::abs(panel.anim_loop_end_x() - x_at(3.85)) <= 1.5f,
                    "Anim dock: the loop-end marker is not at the end of the longest clip");
            move(ImVec2(x_at(3.95), mid_ruler));
            button(0, true);
            require(std::abs(sr::anim_clock_stub.time - 3.95) < 0.02 && !panel.anim_scrub_snapped(),
                    "Anim dock: the playhead does not scrub past the loop end");
            button(0, false);
            observed_actions.clear();
            // Shift + drag playhead snaps to clip edges, keys and the ends
            // within 10 px, with a snap mark on the playhead.
            auto snaps_to = [&](double time) {
                return panel.anim_scrub_snapped() &&
                       std::abs(sr::anim_clock_stub.time - time) < 1e-4 &&
                       std::abs(panel.anim_scrub_time() - time) < 1e-4;
            };
            io.AddKeyEvent(ImGuiMod_Shift, true);
            move(ImVec2(x_at(0.6) + 6.0f * s, mid_ruler));
            button(0, true);
            require(panel.anim_drag() == 1 && snaps_to(0.6) && panel.anim_snap_shown(),
                    "Anim dock: Shift + press did not snap to the clip start");
            move(ImVec2(x_at(1.0) - 7.0f * s, mid_ruler));
            require(snaps_to(1.0), "Anim dock: Shift + drag did not snap to the clip end");
            move(ImVec2(x_at(1.4) + 5.0f * s, mid_ruler));
            require(snaps_to(1.4) && panel.anim_snap_shown(),
                    "Anim dock: Shift + drag did not snap to the pose key");
            if (output && config.size.x == 1920)
                capture("stage40_anim_loop_marker_snap_warp");
            move(ImVec2(x_at(3.85) + 5.0f * s, mid_ruler));
            require(snaps_to(3.85), "Anim dock: Shift + drag did not snap to the loop end");
            move(ImVec2(x_at(3.2), mid_ruler));
            require(!panel.anim_scrub_snapped() && !panel.anim_snap_shown() &&
                        std::abs(sr::anim_clock_stub.time - 3.2) < 0.02,
                    "Anim dock: Shift + drag snapped with nothing near");
            move(ImVec2(x_at(2.2) - 6.0f * s, mid_ruler));
            require(snaps_to(2.2), "Anim dock: Shift + drag did not snap to the clip / move key");
            button(0, false);
            require(observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline &&
                        observed_actions[0].pose[0] == 1 &&
                        std::abs(observed_actions[0].pose[1] - 2.2) < 1e-4 &&
                        observed_actions[1].action == dolly::EditorAction::SeekReplayTick &&
                        std::abs(observed_actions[1].value - (3389.0 + std::round(2.2 * 64.0))) <= 1.0 &&
                        !panel.anim_scrub_snapped(),
                    "Anim dock: the release did not commit the snapped playhead and sync replay once");
            // A lone move key snaps too.
            {
                const auto saved = dolly::anim_timeline_stub;
                auto keyed = std::make_shared<an::Timeline>(*saved);
                an::MoveKey extra = keyed->moves[1];
                extra.time = 2.7f;
                keyed->moves.push_back(extra);
                keyed->sequence += 1;
                dolly::anim_timeline_stub = keyed;
                settle(2);
                move(ImVec2(x_at(2.7) + 6.0f * s, mid_ruler));
                button(0, true);
                require(snaps_to(2.7), "Anim dock: Shift + press did not snap to the move key");
                button(0, false);
                dolly::anim_timeline_stub = saved;
                settle(2);
            }
            io.AddKeyEvent(ImGuiMod_Shift, false);
            // Without Shift nothing snaps.
            move(ImVec2(x_at(0.6) + 6.0f * s, mid_ruler));
            button(0, true);
            require(!panel.anim_scrub_snapped() && !panel.anim_snap_shown() &&
                        std::abs(sr::anim_clock_stub.time - 0.6) > 1e-3,
                    "Anim dock: a plain scrub snapped");
            button(0, false);
            move(ImVec2(-100, -100));
            observed_actions.clear();
            sr::anim_clock_stub.time = 2.0;
            settle(2);
        }
        sr::anim_clock_stub.time = 2.0;
        settle(2);

        // 4. Diamond: a click selects and jumps; a drag retimes in one action.
        const float pose_y = y_at(162.0f);  // Abrams' Pose lane centre
        observed_actions.clear();
        move(ImVec2(x_at(1.4), pose_y));
        button(0, true);
        button(0, false);
        require(panel.anim_selection_kind() == 2 && panel.anim_selection_index() == 0,
                "Anim dock: a diamond click did not select the pose key");
        require(observed_actions.size() == 2 &&
                    observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline &&
                    std::abs(observed_actions[0].pose[1] - 1.4) < 0.01 &&
                    observed_actions[1].action == dolly::EditorAction::SeekReplayTick &&
                    std::abs(observed_actions[1].value - (3389.0 + std::round(1.4 * 64.0))) <= 1.0,
                "Anim dock: a diamond click did not jump the playhead and sync replay");
        observed_actions.clear();
        move(ImVec2(x_at(1.4), pose_y));
        button(0, true);
        for (int step = 1; step <= 4; ++step)
            move(ImVec2(x_at(1.4 + 0.1 * step), pose_y));
        require(panel.anim_drag() == 5, "Anim dock: a diamond drag did not start");
        require(observed_actions.empty(), "Anim dock: a diamond drag streamed actions");
        button(0, false);
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneAnimPoseKey &&
                    observed_actions[0].value == 0 && observed_actions[0].pose[0] == 1 &&
                    std::abs(observed_actions[0].pose[1] - 1.8) < 0.02,
                "Anim dock: a diamond drag is not one retime action");
        // No counterstep: the dropped key holds until the timeline publishes.
        require(panel.anim_key_hold_active(),
                "Anim dock: a released key drag stepped back before it published");

        // 5. Clip bar: a body drag moves the melee in one edit action.
        const float clip_y = y_at(129.0f);  // Abrams' Clip lane centre
        observed_actions.clear();
        move(ImVec2(x_at(1.4), clip_y));
        button(0, true);
        for (int step = 1; step <= 3; ++step)
            move(ImVec2(x_at(1.4 + 0.1 * step), clip_y));
        require(panel.anim_drag() == 2, "Anim dock: a clip-bar drag did not start");
        button(0, false);
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneAnimClip &&
                    observed_actions[0].value == 1 && observed_actions[0].pose[0] == 1 &&
                    std::abs(observed_actions[0].pose[1] - 0.9) < 0.02 &&
                    std::abs(observed_actions[0].pose[2] - 1.6) < 1e-4,
                "Anim dock: a clip-bar drag is not one edit action");
        require(panel.anim_selection_kind() == 1 && panel.anim_selection_index() == 1,
                "Anim dock: the dragged strip is not selected");
        move(ImVec2(-100, -100));

        // 6. + Key Pose captures the selected character at the playhead, and
        //    Delete removes the selected strip.
        observed_actions.clear();
        activate("+ Key Pose###anim-key-pose");
        require(!observed_actions.empty() &&
                    observed_actions.back().action == dolly::EditorAction::SceneAnimPoseKey &&
                    observed_actions.back().value == 1 && observed_actions.back().pose[0] == 0 &&
                    std::abs(observed_actions.back().pose[1] - 2.0) < 0.01,
                "Anim dock: + Key Pose did not capture at the playhead");
        observed_actions.clear();
        io.AddKeyEvent(ImGuiKey_Delete, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Delete, false);
        frame();
        require(!observed_actions.empty() &&
                    observed_actions.back().action == dolly::EditorAction::SceneAnimClip &&
                    observed_actions.back().value == 1 && observed_actions.back().pose[0] == 2,
                "Anim dock: Delete did not remove the selected strip");
        require(panel.anim_selection_kind() == 0, "Anim dock: Delete kept the selection");

        // 6'. Delete and Backspace with Abrams selected in the Scene AND a clip
        //     selected on the timeline remove only the clip: the viewport's
        //     Delete never also deletes Abrams (which would prune the very
        //     clip and fail the timeline delete), even with the pointer drifted
        //     off the dock over the viewport.
        {
            auto press = [&](ImGuiKey key) {
                io.AddKeyEvent(key, true);
                frame();
                io.AddKeyEvent(key, false);
                frame();
            };
            auto sandbox_deleted = [&] {
                for (const auto& event : observed_actions)
                    if (event.action == dolly::EditorAction::SceneSandboxDelete)
                        return true;
                return false;
            };
            require(panel.sandbox_selection() == 1, "Anim dock: Abrams is not the Scene selection");
            const ImVec2 viewport(config.size.x * .5f, config.size.y * .35f);
            for (const ImGuiKey key : {ImGuiKey_Delete, ImGuiKey_Backspace}) {
                const char* name = key == ImGuiKey_Delete ? "Delete" : "Backspace";
                settle(20);  // out of the double-click window
                move(ImVec2(x_at(1.4), clip_y));
                button(0, true);
                button(0, false);
                require(panel.anim_selection_kind() == 1 && panel.anim_selection_index() == 1,
                        "Anim dock: a clip click did not select the strip");
                move(viewport);
                observed_actions.clear();
                press(key);
                require(!sandbox_deleted(),
                        key == ImGuiKey_Delete
                            ? "Anim dock: Delete with a clip selected also deleted the character"
                            : "Anim dock: Backspace with a clip selected deleted the character");
                require(observed_actions.size() == 1 &&
                            observed_actions[0].action == dolly::EditorAction::SceneAnimClip &&
                            observed_actions[0].value == 1 && observed_actions[0].pose[0] == 2,
                        key == ImGuiKey_Delete ? "Anim dock: Delete did not delete the clip once"
                                               : "Anim dock: Backspace did not delete the clip once");
                require(panel.anim_selection_kind() == 0 && panel.sandbox_selection() == 1,
                        name[0] == 'D' ? "Anim dock: Delete changed the wrong selection"
                                       : "Anim dock: Backspace changed the wrong selection");
            }
            // A pose key the same way, by Backspace.
            settle(20);
            move(ImVec2(x_at(1.4), pose_y));
            button(0, true);
            button(0, false);
            require(panel.anim_selection_kind() == 2, "Anim dock: a diamond click did not select");
            move(viewport);
            observed_actions.clear();
            press(ImGuiKey_Backspace);
            bool key_deleted = false;
            for (const auto& event : observed_actions)
                key_deleted |= event.action == dolly::EditorAction::SceneAnimPoseKey &&
                               event.value == 0 && event.pose[0] == 3;
            require(key_deleted && !sandbox_deleted(),
                    "Anim dock: Backspace did not delete only the selected pose key");
            // Nothing selected, the pointer over the dock: neither key acts.
            move(ImVec2(x_at(2.5), y_at(95.0f)));
            observed_actions.clear();
            press(ImGuiKey_Delete);
            press(ImGuiKey_Backspace);
            require(observed_actions.empty(),
                    "Anim dock: Delete or Backspace over the dock acted with nothing selected");
            // The guard is live, not vacuous: with nothing selected on the
            // timeline and the pointer over the viewport, Delete still deletes
            // the selected character.
            move(viewport);
            observed_actions.clear();
            press(ImGuiKey_Delete);
            require(sandbox_deleted(),
                    "Anim dock: the viewport's Delete no longer deletes the selected object");
            ++sb.sequence;
            move(ImVec2(-100, -100));
            settle(90);
            require(panel.sandbox_selection() == 1, "Anim dock: the Scene selection did not return");
        }

        // 6a. Auto-Key: a click sends SceneAnimTimeline op 3 and shows on at
        //     once; the publication then agrees (the header flag).
        require(!panel.anim_autokey_shown(), "Anim dock: Auto-Key starts on");
        observed_actions.clear();
        activate("   Auto###anim-autokey");
        require(!observed_actions.empty() &&
                    observed_actions.back().action == dolly::EditorAction::SceneAnimTimeline &&
                    observed_actions.back().value == 0 && observed_actions.back().pose[0] == 3 &&
                    observed_actions.back().pose[1] == 1,
                "Anim dock: Auto-Key did not send op 3 on");
        require(panel.anim_autokey_shown(), "Anim dock: Auto-Key does not show on while sent");
        {
            auto on = std::make_shared<an::Timeline>(*dolly::anim_timeline_stub);
            on->autokey = true;
            dolly::anim_timeline_stub = on;
        }
        settle(2);
        require(panel.anim_autokey_shown(), "Anim dock: the published Auto-Key is not shown");
        observed_actions.clear();
        activate("   Auto###anim-autokey");
        require(!observed_actions.empty() && observed_actions.back().pose[0] == 3 &&
                    observed_actions.back().pose[1] == 0,
                "Anim dock: Auto-Key did not send op 3 off");
        {
            auto off = std::make_shared<an::Timeline>(*dolly::anim_timeline_stub);
            off->autokey = false;
            dolly::anim_timeline_stub = off;
        }
        settle(2);
        require(!panel.anim_autokey_shown(), "Anim dock: Auto-Key did not turn off");
        // The left panel reads the same clock: Abrams' pose key at 1.4 s.
        {
            const auto clock = sr::anim_clock_stub;
            sr::anim_clock_stub.time = 1.41;
            const auto near_key = dolly::pose_key_state(2, false);
            require(near_key.mark == dolly::KeyMark::Keyed && near_key.index == 0,
                    "Anim dock: the left panel does not see the pose key at the clock");
            require(dolly::pose_key_state(2, true).mark == dolly::KeyMark::None,
                    "Anim dock: a pose key without cloth counts as a cloth key");
            sr::anim_clock_stub.time = 3.0;
            require(dolly::pose_key_state(2, false).mark == dolly::KeyMark::Animated,
                    "Anim dock: a pose key elsewhere is not blue");
            dolly::rig::Pose keyed;
            const dolly::rig::Pose* shown = dolly::anim_shown_pose(2, nullptr, keyed);
            require(shown == &keyed && keyed.details[std::size_t(dolly::rig::Detail::LookAt)] == 1,
                    "Anim dock: the left panel does not show the evaluated pose");
            sr::anim_clock_stub = clock;
        }

        // 6a. The Blend drag field: the horizontal scrub cursor on hover, a
        //     drag scrubs (Ctrl finer), a single click never types, a
        //     double-click types (Enter applies, Esc restores).
        {
            const ImVec4 field = panel.anim_rect(11);
            const ImVec2 at((field.x + field.z) * .5f, (field.y + field.w) * .5f);
            const auto typing = [&] {
                return ctx->ActiveId != 0 && ctx->TempInputId == ctx->ActiveId;
            };
            const auto drag = [&](float dx) {
                move(ImVec2(-100, -100));
                settle(30);
                move(at);
                button(0, true);
                for (int step = 1; step <= 5; ++step)
                    move(ImVec2(at.x + dx * float(step) / 5.0f, at.y));
                const bool held_typing = typing();
                button(0, false);
                settle(2);
                return held_typing;
            };
            const float blend0 = panel.anim_chain_blend();
            move(at);
            frame();
            require(ctx->MouseCursor == ImGuiMouseCursor_ResizeEW,
                    "Anim dock: hovering Blend does not show the horizontal scrub cursor");
            require(!drag(20.0f) && panel.anim_chain_blend() > blend0 + .05f,
                    "Anim dock: dragging Blend did not scrub it up without typing");
            const float plain = panel.anim_chain_blend() - blend0;
            require(!drag(-20.0f) && std::abs(panel.anim_chain_blend() - blend0) < .015f,
                    "Anim dock: dragging Blend back did not return it");
            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            const bool fine_typed = drag(20.0f);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            frame();
            require(!fine_typed && panel.anim_chain_blend() - blend0 < plain * .5f,
                    "Anim dock: Ctrl+dragging Blend did not scrub finely");
            const float before = panel.anim_chain_blend();
            move(ImVec2(-100, -100));
            settle(30);
            move(at);
            button(0, true);
            button(0, false);
            settle(2);
            require(!typing() && panel.anim_chain_blend() == before,
                    "Anim dock: a single click on Blend opened typing or changed it");
            button(0, true);
            button(0, false);
            settle(2);
            require(typing(), "Anim dock: double-clicking Blend did not open typing");
            io.AddInputCharactersUTF8("0.4");
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, false);
            settle(2);
            require(!typing() && std::abs(panel.anim_chain_blend() - .4f) < 1e-4f,
                    "Anim dock: a typed Blend was not applied on Enter");
            move(ImVec2(-100, -100));
            settle(30);
            move(at);
            for (int click = 0; click < 2; ++click) {
                button(0, true);
                button(0, false);
            }
            settle(2);
            require(typing(), "Anim dock: a second double-click on Blend did not open typing");
            io.AddInputCharactersUTF8("0.9");
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            settle(2);
            require(!typing() && std::abs(panel.anim_chain_blend() - .4f) < 1e-4f,
                    "Anim dock: Esc did not restore Blend");
            // Back to the default for the chain checks below.
            move(ImVec2(-100, -100));
            settle(30);
            move(at);
            button(1, true);
            button(1, false);
            settle(2);
            require(std::abs(panel.anim_chain_blend() - an::kChainBlendDefault) < 1e-6f,
                    "Anim dock: right-clicking Blend did not reset it");
            move(ImVec2(-100, -100));
            settle(2);
        }

        // 6b. Right-click a strip: Duplicate after chains a copy (op 4).
        observed_actions.clear();
        move(ImVec2(x_at(0.3), lane_y));
        button(1, true);
        button(1, false);
        settle(2);
        ImGuiWindow* menu = nullptr;
        for (auto* window : ctx->Windows)
            if (window->Active && std::strstr(window->Name, "##Popup"))
                menu = window;
        require(menu != nullptr, "Anim dock: right-click did not open the strip menu");
        ctx->NavNextActivateId = menu->GetID("Duplicate after");
        settle(3);
        require(!observed_actions.empty() &&
                    observed_actions.back().action == dolly::EditorAction::SceneAnimClip &&
                    observed_actions.back().value == 0 && observed_actions.back().pose[0] == 4 &&
                    std::abs(observed_actions.back().pose[1] - an::kChainBlendDefault) < 1e-6,
                "Anim dock: Duplicate after is not one chain action");
        move(ImVec2(-100, -100));
        settle(2);

        // 6c. After Effects Shift-snap while trimming + Marquee multi-select +
        //     group move + multi-delete in descending index order.
        {
            // Seeded strips: 0=[0.00..1.00], 1=[0.60..2.20], 2=[2.05..3.85]; Pose key at 1.40 s.
            // Hold Shift while dragging Strip 2's right edge near 2.20 s (Strip 1's end)
            // -> snaps cleanly to 2.20 s (length = 0.15 s).
            observed_actions.clear();
            move(ImVec2(x_at(3.85) - 2.0f * s, lane_y));
            button(0, true);
            io.AddKeyEvent(ImGuiMod_Shift, true);
            frame();
            move(ImVec2(x_at(2.21), lane_y));
            require(panel.anim_drag_snapped() && std::abs(panel.anim_drag_snap_time() - 2.20) < 1e-4,
                    "Anim dock: Shift+trim did not snap the strip edge to the 2.20 s landmark");
            button(0, false);
            io.AddKeyEvent(ImGuiMod_Shift, false);
            frame();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimClip &&
                        observed_actions[0].value == 2 &&
                        std::abs(observed_actions[0].pose[2] - 0.15) < 1e-4,
                    "Anim dock: Shift+trim did not commit the snapped strip length");

            // Marquee drag on empty space inside the clip lane from 3.93 s left to 1.20 s:
            // selects Strip 1 [0.60..2.20] and Strip 2 [2.05..3.85] (not Strip 0 [0..1.00]).
            observed_actions.clear();
            move(ImVec2(x_at(3.93), lane_y - 6.0f * s));
            button(0, true);
            move(ImVec2(x_at(1.20), lane_y + 6.0f * s));
            button(0, false);
            frame();
            require(panel.anim_selection_count() == 2,
                    "Anim dock: marquee box-select did not select both right-hand strips");

            // Drag Strip 2 left by -0.20 s -> both Strip 1 and Strip 2 move together!
            observed_actions.clear();
            move(ImVec2(x_at(2.80), lane_y));
            button(0, true);
            move(ImVec2(x_at(2.60), lane_y));
            button(0, false);
            frame();
            require(observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimClip &&
                        observed_actions[1].action == dolly::EditorAction::SceneAnimClip &&
                        observed_actions[0].value == 1 && observed_actions[1].value == 2 &&
                        std::abs(observed_actions[0].pose[1] - 0.40) < 0.03 &&
                        std::abs(observed_actions[1].pose[1] - 1.85) < 0.03,
                    "Anim dock: multi-select group drag did not shift both strips together");

            // Delete removes both selected strips in descending index order (2 then 1).
            observed_actions.clear();
            io.AddKeyEvent(ImGuiKey_Delete, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Delete, false);
            frame();
            require(observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimClip &&
                        observed_actions[0].value == 2 && observed_actions[0].pose[0] == 2 &&
                        observed_actions[1].action == dolly::EditorAction::SceneAnimClip &&
                        observed_actions[1].value == 1 && observed_actions[1].pose[0] == 2 &&
                        panel.anim_selection_count() == 0,
                    "Anim dock: multi-select Delete did not delete strips in descending order");
            move(ImVec2(-100, -100));
            settle(2);
        }

        // 6d. Space plays and pauses (Pause commits the playhead); at the end
        //     of a timeline that does not loop, Play replays from 0.00 s. Not
        //     while flying.
        {
            auto space = [&] {
                io.AddKeyEvent(ImGuiKey_Space, true);
                frame();
                io.AddKeyEvent(ImGuiKey_Space, false);
                frame();
            };
            auto set_loop = [&](bool on) {
                auto next = std::make_shared<an::Timeline>(*dolly::anim_timeline_stub);
                next->loop = on;
                dolly::anim_timeline_stub = next;
                sr::anim_clock_stub.loop = on;
                settle(2);
            };
            require(panel.anim_loop_shown(), "Anim dock: Loop on is not shown on");
            sr::anim_clock_stub.playing = false;
            sr::anim_clock_stub.time = 1.0;
            observed_actions.clear();
            space();
            require(sr::anim_clock_stub.playing && panel.anim_replay_sync_playing() &&
                        observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::SeekReplayTick &&
                        observed_actions[0].value == 3389.0 + 64.0 &&
                        observed_actions[1].action == dolly::EditorAction::PlayPause,
                    "Anim dock: Space did not start synced replay playback");
            observed_actions.clear();
            space();
            require(!sr::anim_clock_stub.playing && !panel.anim_replay_sync_playing() &&
                        observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::PlayPause &&
                        observed_actions[1].action == dolly::EditorAction::SceneAnimTimeline &&
                        observed_actions[1].pose[0] == 1 &&
                        std::abs(observed_actions[1].pose[1] - 1.0) < 1e-6,
                    "Anim dock: Space did not pause synced replay playback and commit playhead");
            set_loop(false);
            require(!panel.anim_loop_shown(), "Anim dock: Loop off still shows on");
            sr::anim_clock_stub.time = 4.0;
            observed_actions.clear();
            space();
            require(sr::anim_clock_stub.playing && panel.anim_replay_sync_playing() &&
                        observed_actions.size() == 3 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline &&
                        observed_actions[0].pose[0] == 1 && observed_actions[0].pose[1] == 0.0 &&
                        observed_actions[1].action == dolly::EditorAction::SeekReplayTick &&
                        observed_actions[1].value == 3389.0 &&
                        observed_actions[2].action == dolly::EditorAction::PlayPause,
                    "Anim dock: Play at the end did not replay from 0.00 s in sync");
            space();
            sr::anim_clock_stub.playing = false;
            sr::anim_clock_stub.time = 2.0;
            snapshot.owner = dolly::EditorOwner::Flight;
            space();
            require(!sr::anim_clock_stub.playing, "Anim dock: Space played while flying");
            snapshot.owner = dolly::EditorOwner::Panel;
            set_loop(true);
            require(panel.anim_loop_shown(), "Anim dock: Loop did not return on");
        }

        // 6e. The view: wheel zooms around the pointer inside [0, duration]
        //     (never past it), Shift+Wheel pans, the bottom bar pans
        //     and zooms, right / middle drag pans, double-clicks fit all.
        {
            const ImVec4 lanes_now = panel.anim_rect(10), bar = panel.anim_rect(14);
            require(!empty(bar) && bar.y >= lanes_now.w && bar.w <= area.w &&
                        std::abs(bar.x - ruler.x) <= 1.0f && std::abs(bar.z - ruler.z) <= 1.0f &&
                        !overlap(bar, lanes_now) && !overlap(bar, ruler),
                    "Anim dock: the zoom bar is out of place or overlaps the lanes");
            require(std::abs(bar.w - bar.y - 20.0f * s) <= 1.0f,
                    "Anim dock: the zoom bar is not 20 px tall");
            auto view_is = [&](double a, double b) {
                return std::abs(panel.anim_view_start() - a) < 1e-6 &&
                       std::abs(panel.anim_view_end() - b) < 1e-6;
            };
            auto span = [&] { return panel.anim_view_end() - panel.anim_view_start(); };
            auto set_loop = [&](bool on) {
                auto next = std::make_shared<an::Timeline>(*dolly::anim_timeline_stub);
                next->loop = on;
                dolly::anim_timeline_stub = next;
                sr::anim_clock_stub.loop = on;
                settle(2);
            };
            auto wheel = [&](float notches) {
                io.AddMouseWheelEvent(0, notches);
                frame();
            };
            require(view_is(0, 4), "Anim dock: the view does not start fitted");
            {
                const ImVec4 thumb = panel.anim_rect(15);
                require(std::abs(thumb.x - bar.x) <= 1.0f && std::abs(thumb.z - bar.z) <= 1.0f,
                        "Anim dock: the fitted thumb does not fill the trough");
            }
            const float pose_lane = y_at(162.0f);
            move(ImVec2(x_at(1.0), pose_lane));
            wheel(4);
            require(span() < 4.0 - 1e-3 && panel.anim_view_start() >= 0.0 &&
                        panel.anim_view_end() <= 4.0 + 1e-9,
                    "Anim dock: the wheel over the lanes did not zoom in");
            wheel(-40);
            require(view_is(0, 4), "Anim dock: zooming out went past the timeline's duration");
            wheel(5);
            const double zoomed = span();
            require(zoomed < 2.0, "Anim dock: the wheel did not zoom far enough in");
            const float scroll = panel.anim_scroll();
            io.AddKeyEvent(ImGuiMod_Shift, true);
            wheel(1);
            io.AddKeyEvent(ImGuiMod_Shift, false);
            frame();
            require(std::abs(span() - zoomed) < 1e-9 && panel.anim_scroll() == scroll,
                    "Anim dock: Shift+Wheel zoomed or scrolled lanes instead of panning");
            // The thumb: at least 20 px, inside the trough.
            ImVec4 thumb = panel.anim_rect(15);
            require(thumb.z - thumb.x >= 20.0f * s - .5f && thumb.x >= bar.x - .5f &&
                        thumb.z <= bar.z + .5f,
                    "Anim dock: the thumb is too thin or leaves the trough");
            // Thumb body drag pans with the same span.
            {
                const double start = panel.anim_view_start();
                const float cx = (thumb.x + thumb.z) * .5f, cy = (thumb.y + thumb.w) * .5f;
                move(ImVec2(cx, cy));
                button(0, true);
                move(ImVec2(cx + 60.0f * s, cy));
                button(0, false);
                require(panel.anim_view_start() > start + 1e-3 && std::abs(span() - zoomed) < 1e-6,
                        "Anim dock: dragging the thumb did not pan");
            }
            // Its right edge zooms out.
            {
                thumb = panel.anim_rect(15);
                const float ex = thumb.z - 3.0f * s, cy = (thumb.y + thumb.w) * .5f;
                const double start = panel.anim_view_start();
                move(ImVec2(ex, cy));
                button(0, true);
                move(ImVec2(ex + 50.0f * s, cy));
                button(0, false);
                require(span() > zoomed + 1e-3 && std::abs(panel.anim_view_start() - start) < 1e-6,
                        "Anim dock: dragging the thumb's right edge did not zoom");
            }
            // Its left edge zooms back in.
            {
                thumb = panel.anim_rect(15);
                const float ex = thumb.x + 3.0f * s, cy = (thumb.y + thumb.w) * .5f;
                const double before = span(), end = panel.anim_view_end();
                move(ImVec2(ex, cy));
                button(0, true);
                move(ImVec2(ex + 30.0f * s, cy));
                button(0, false);
                require(span() < before - 1e-3 && std::abs(panel.anim_view_end() - end) < 1e-6,
                        "Anim dock: dragging the thumb's left edge did not zoom");
            }
            settle(20);  // out of the double-click window
            // Right-drag on empty lane space pans and opens no menu.
            auto popup_open = [&] {
                for (auto* window : ctx->Windows)
                    if (window->Active && std::strstr(window->Name, "##Popup"))
                        return true;
                return false;
            };
            const float camera_y = y_at(95.0f);
            for (int which : {1, 2}) {
                const double start = panel.anim_view_start();
                const double width = span();
                // Toward whichever end has room.
                const float way = panel.anim_view_end() < 3.9 ? -1.0f : 1.0f;
                move(ImVec2(x_at(2.0), camera_y));
                button(which, true);
                for (int step = 1; step <= 3; ++step)
                    move(ImVec2(x_at(2.0) + way * 25.0f * s * step, camera_y));
                require(panel.anim_panning(), "Anim dock: a drag did not start panning");
                button(which, false);
                settle(2);
                require(std::abs(panel.anim_view_start() - start) > 1e-3 &&
                            std::abs(span() - width) < 1e-6,
                        which == 1 ? "Anim dock: right-drag did not pan"
                                   : "Anim dock: middle-drag did not pan");
                require(!popup_open(), "Anim dock: a pan opened the strip menu");
            }
            // Right-drag starting on a strip pans too, with no menu.
            {
                const double start = panel.anim_view_start();
                const float clip_lane = y_at(129.0f);
                // The Clip lane is strips from 0 to 3.85 s.
                const double on_strip =
                    std::clamp((panel.anim_view_start() + panel.anim_view_end()) * .5, 0.1, 3.8);
                const float sx = ruler.x + (ruler.z - ruler.x) *
                                               float((on_strip - start) / span());
                const float way = panel.anim_view_end() < 3.9 ? -1.0f : 1.0f;
                move(ImVec2(sx, clip_lane));
                button(1, true);
                for (int step = 1; step <= 3; ++step)
                    move(ImVec2(sx + way * 20.0f * s * step, clip_lane));
                button(1, false);
                settle(2);
                require(std::abs(panel.anim_view_start() - start) > 1e-3 && !popup_open(),
                        "Anim dock: a right-drag over a strip opened its menu");
            }
            if (output && config.size.x == 1920) {
                set_loop(true);
                capture("stage35_anim_zoom_loop_on_warp");
                set_loop(false);
                capture("stage35_anim_zoom_loop_off_warp");
                set_loop(true);
            }
            // Double-click on the bar fits all.
            {
                const ImVec4 trough = panel.anim_rect(14);
                const ImVec2 at(trough.x + 30.0f * s, (trough.y + trough.w) * .5f);
                move(at);
                button(0, true);
                button(0, false);
                button(0, true);
                button(0, false);
                require(view_is(0, 4), "Anim dock: double-clicking the zoom bar did not fit all");
            }
            // Clicking the trough jumps the view's centre there.
            move(ImVec2(x_at(1.0), pose_lane));
            wheel(5);
            settle(20);
            {
                const ImVec4 trough = panel.anim_rect(14);
                const ImVec2 at(trough.z - 4.0f * s, (trough.y + trough.w) * .5f);
                move(at);
                button(0, true);
                button(0, false);
                require(std::abs(panel.anim_view_end() - 4.0) < 1e-6,
                        "Anim dock: clicking the trough did not jump the view");
            }
            settle(20);
            // Double-click on the ruler fits all.
            move(ImVec2((ruler.x + ruler.z) * .5f, (ruler.y + ruler.w) * .5f));
            button(0, true);
            button(0, false);
            button(0, true);
            button(0, false);
            require(view_is(0, 4), "Anim dock: double-clicking the ruler did not fit all");
            sr::anim_clock_stub.time = 2.0;
            move(ImVec2(-100, -100));
            settle(20);
        }

        // 6f. Overflowing lanes: three characters and three keyed props. A
        //     10 px vertical scrollbar takes a 14 px gutter right of the
        //     tracks; the wheel over the lanes scrolls them, Ctrl+Wheel and
        //     the wheel over the ruler or bottom bar zoom; the thumb drags,
        //     the trough jumps, Escape cancels; right / middle drag pan time
        //     and lanes together. The top edge carries the resize grip pill.
        {
            require(empty(panel.anim_rect(16)) && empty(panel.anim_rect(17)),
                    "Anim dock: lanes that fit show a vertical scrollbar");
            const auto saved_scene = std::make_unique<dolly::SceneSandboxConfig>(sb);
            const auto saved_timeline = dolly::anim_timeline_stub;
            auto add = [&](unsigned index, std::uint32_t uid, const char* name, bool rig,
                           bool light) {
                auto& item = sb.items[index];
                item = sb.items[rig ? 1 : 0];
                item.uid = uid;
                item.is_light = light;
                std::snprintf(item.name, sizeof(item.name), "%s", name);
            };
            add(2, 3, "Ivy", true, false);
            add(3, 4, "Haze", true, false);
            add(4, 5, "Key Spot", false, true);
            add(5, 6, "Barrel", false, false);
            sb.count = 6;
            ++sb.sequence;
            auto busy = std::make_shared<an::Timeline>(*saved_timeline);
            for (std::uint32_t uid : {3u, 4u}) {
                an::Strip strip = saved_timeline->strips[0];
                strip.uid = uid;
                strip.start = 0.4f * float(uid - 2);
                busy->strips.push_back(strip);
            }
            for (std::uint32_t uid : {3u, 4u, 5u, 6u})
                for (float time : {0.5f, 3.0f}) {
                    an::MoveKey key;
                    key.uid = uid;
                    key.time = time;
                    busy->moves.push_back(key);
                }
            busy->sequence += 1;
            dolly::anim_timeline_stub = busy;
            move(ImVec2(-100, -100));
            settle(4);
            const ImVec4 trough = panel.anim_rect(16), vthumb = panel.anim_rect(17);
            const ImVec4 lanes_v = panel.anim_rect(10), ruler_v = panel.anim_rect(9),
                         bar_v = panel.anim_rect(14), dock_v = panel.anim_rect(0);
            require(!empty(trough) && !empty(vthumb),
                    "Anim dock: overflowing lanes show no vertical scrollbar");
            require(trough.x >= lanes_v.z + 3.0f * s - 1.0f && trough.z <= dock_v.z &&
                        std::abs(trough.y - lanes_v.y) <= 1.0f &&
                        std::abs(trough.w - lanes_v.w) <= 1.0f &&
                        std::abs((trough.z - trough.x) - 10.0f * s) <= 1.0f,
                    "Anim dock: the vertical scrollbar is out of place");
            require(!overlap(trough, lanes_v) && !overlap(trough, ruler_v) &&
                        !overlap(trough, bar_v),
                    "Anim dock: the vertical scrollbar overlaps the lanes, ruler or zoom bar");
            require(std::abs(ruler_v.z - (ruler.z - 14.0f * s)) <= 1.0f &&
                        std::abs(bar_v.z - ruler_v.z) <= 1.0f &&
                        std::abs(lanes_v.z - ruler_v.z) <= 1.0f,
                    "Anim dock: the tracks, ruler and zoom bar do not end at the gutter");
            require(vthumb.x >= trough.x - .5f && vthumb.z <= trough.z + .5f &&
                        vthumb.y >= trough.y - .5f && vthumb.w <= trough.w + .5f &&
                        vthumb.w - vthumb.y >= 20.0f * s - .5f &&
                        vthumb.w - vthumb.y < trough.w - trough.y - 1.0f,
                    "Anim dock: the vertical thumb is out of its trough or the wrong size");
            {
                // Kara right-edge #side lane-height slider (x = 1084..1100, ruler_v.y..lanes_v.w).
                const ImVec4 side = panel.anim_rect(18);
                require(!empty(side) && std::abs(side.x - (dock_v.x + 1084.0f * s)) <= 1.5f &&
                            std::abs((side.z - side.x) - 16.0f * s) <= 1.5f &&
                            std::abs(side.y - ruler_v.y) <= 1.5f &&
                            std::abs(side.w - lanes_v.w) <= 1.5f && !overlap(side, trough),
                        "Anim dock: the right-edge #side lane-height slider is missing or out of place");
            }
            auto x_v = [&](double time) {
                const float pad = 14.0f * s;
                return (ruler_v.x + pad) +
                       float((time - panel.anim_view_start()) /
                             (panel.anim_view_end() - panel.anim_view_start())) *
                           ((ruler_v.z - ruler_v.x) - 2.0f * pad);
            };
            auto span = [&] { return panel.anim_view_end() - panel.anim_view_start(); };
            auto wheel = [&](float notches) {
                io.AddMouseWheelEvent(0, notches);
                frame();
            };
            auto with_key = [&](ImGuiKey key, auto&& action) {
                io.AddKeyEvent(key, true);
                frame();
                action();
                io.AddKeyEvent(key, false);
                frame();
            };
            const float lane_mid = (lanes_v.y + lanes_v.w) * .5f;
            require(panel.anim_scroll() == 0.0f && std::abs(span() - 4.0) < 1e-6,
                    "Anim dock: the overflowing timeline does not start at the top, fitted");
            // Plain wheel over the lanes scrolls them, never zooms.
            move(ImVec2(x_v(2.0), lane_mid));
            wheel(-1);
            require(panel.anim_scroll() > 20.0f && std::abs(span() - 4.0) < 1e-9,
                    "Anim dock: the wheel over overflowing lanes did not scroll them");
            require(panel.anim_rect(17).y > vthumb.y + .5f,
                    "Anim dock: the vertical thumb did not follow the scroll");
            wheel(1);
            require(panel.anim_scroll() == 0.0f, "Anim dock: the wheel did not scroll back up");
            // Shift+Wheel pans time, never the lanes, even while they overflow
            // (fitted, there is no time to pan: nothing moves).
            with_key(ImGuiMod_Shift, [&] { wheel(-1); });
            require(panel.anim_scroll() == 0.0f && std::abs(span() - 4.0) < 1e-9,
                    "Anim dock: Shift+Wheel over overflowing lanes scrolled them");
            wheel(-1);
            require(panel.anim_scroll() > 20.0f, "Anim dock: the wheel stopped scrolling lanes");
            // Ctrl+Wheel and Alt+Wheel over the lanes zoom around the pointer.
            {
                const float scroll = panel.anim_scroll();
                with_key(ImGuiMod_Ctrl, [&] { wheel(2); });
                const double after_ctrl = span();
                require(after_ctrl < 4.0 - 1e-3 && panel.anim_scroll() == scroll,
                        "Anim dock: Ctrl+Wheel over the lanes did not zoom");
                with_key(ImGuiMod_Alt, [&] { wheel(1); });
                require(span() < after_ctrl - 1e-3 && panel.anim_scroll() == scroll,
                        "Anim dock: Alt+Wheel over the lanes did not zoom");
            }
            // Zoomed in with overflowing lanes: Shift+Wheel pans the window
            // left / right at a fixed span with the scroll untouched; plain
            // Wheel still scrolls the lanes; Shift+Wheel over the scrollbar
            // scrolls them too.
            {
                const float scroll = panel.anim_scroll();
                const double width = span();
                require(!empty(panel.anim_rect(16)), "Anim dock: the lanes stopped overflowing");
                const double start0 = panel.anim_view_start();
                with_key(ImGuiMod_Shift, [&] { wheel(-1); });
                const double start1 = panel.anim_view_start();
                require(start1 > start0 + width * .05 && std::abs(span() - width) < 1e-9 &&
                            panel.anim_scroll() == scroll,
                        "Anim dock: Shift+Wheel over overflowing lanes did not pan time right");
                with_key(ImGuiMod_Shift, [&] { wheel(1); });
                require(panel.anim_view_start() < start1 - width * .05 &&
                            std::abs(span() - width) < 1e-9 && panel.anim_scroll() == scroll,
                        "Anim dock: Shift+Wheel over overflowing lanes did not pan time left");
                const double start2 = panel.anim_view_start();
                wheel(1);
                require(panel.anim_scroll() < scroll - 1.0f &&
                            std::abs(panel.anim_view_start() - start2) < 1e-9 &&
                            std::abs(span() - width) < 1e-9,
                        "Anim dock: plain Wheel over overflowing lanes did not scroll them");
                wheel(-1);
                const float scroll2 = panel.anim_scroll();
                const ImVec4 vbar = panel.anim_rect(16);
                move(ImVec2((vbar.x + vbar.z) * .5f, (vbar.y + vbar.w) * .5f));
                with_key(ImGuiMod_Shift, [&] { wheel(-1); });
                require(panel.anim_scroll() > scroll2 + 1.0f &&
                            std::abs(panel.anim_view_start() - start2) < 1e-9,
                        "Anim dock: Shift+Wheel over the scrollbar did not scroll the lanes");
                move(ImVec2(x_v(2.0), lane_mid));
            }
            // The wheel over the ruler and over the bottom bar zooms too,
            // while Shift+Wheel still pans time horizontally over both.
            {
                const float scroll = panel.anim_scroll();
                double before = span();
                move(ImVec2(x_v(2.0), (ruler_v.y + ruler_v.w) * .5f));
                wheel(-1);
                require(span() > before + 1e-3 && panel.anim_scroll() == scroll,
                        "Anim dock: the wheel over the ruler did not zoom");
                double width = span(), start0 = panel.anim_view_start();
                with_key(ImGuiMod_Shift, [&] { wheel(-1); });
                require(panel.anim_view_start() > start0 + width * .05 &&
                            std::abs(span() - width) < 1e-9 && panel.anim_scroll() == scroll,
                        "Anim dock: Shift+Wheel over the ruler did not pan time");
                with_key(ImGuiMod_Shift, [&] { wheel(1); });
                before = span();
                move(ImVec2((bar_v.x + bar_v.z) * .5f, (bar_v.y + bar_v.w) * .5f));
                wheel(1);
                require(span() < before - 1e-3 && panel.anim_scroll() == scroll,
                        "Anim dock: the wheel over the bottom bar did not zoom");
                width = span();
                start0 = panel.anim_view_start();
                with_key(ImGuiMod_Shift, [&] { wheel(-1); });
                require(panel.anim_view_start() > start0 + width * .05 &&
                            std::abs(span() - width) < 1e-9 && panel.anim_scroll() == scroll,
                        "Anim dock: Shift+Wheel over the bottom bar did not pan time");
                with_key(ImGuiMod_Shift, [&] { wheel(1); });
            }
            // The thumb drags the lanes; Escape mid-drag restores the scroll.
            move(ImVec2(x_v(2.0), lane_mid));
            wheel(20);
            require(panel.anim_scroll() == 0.0f, "Anim dock: the lanes did not return to the top");
            {
                ImVec4 thumb = panel.anim_rect(17);
                const float cx = (thumb.x + thumb.z) * .5f, cy = (thumb.y + thumb.w) * .5f;
                move(ImVec2(cx, cy));
                button(0, true);
                move(ImVec2(cx, cy + 30.0f * s));
                require(panel.anim_vbar_dragging() && panel.anim_scroll() > 30.0f,
                        "Anim dock: dragging the vertical thumb did not scroll the lanes");
                require(panel.sandbox_interaction_active(),
                        "Anim dock: a vertical scrollbar drag is not an active interaction");
                thumb = panel.anim_rect(17);
                require(std::abs((thumb.y + thumb.w) * .5f - (cy + 30.0f * s)) <= 1.5f,
                        "Anim dock: the vertical thumb does not stay under the pointer");
                button(0, false);
                const float kept = panel.anim_scroll();
                require(!panel.anim_vbar_dragging() && kept > 30.0f,
                        "Anim dock: releasing the vertical thumb lost the scroll");
                thumb = panel.anim_rect(17);
                const float cy2 = (thumb.y + thumb.w) * .5f;
                move(ImVec2(cx, cy2));
                button(0, true);
                move(ImVec2(cx, cy2 + 20.0f * s));
                require(panel.anim_scroll() > kept + 1.0f, "Anim dock: a second thumb drag stuck");
                io.AddKeyEvent(ImGuiKey_Escape, true);
                frame();
                io.AddKeyEvent(ImGuiKey_Escape, false);
                frame();
                require(!panel.anim_vbar_dragging() && std::abs(panel.anim_scroll() - kept) < 1e-4f,
                        "Anim dock: Escape did not cancel the vertical scrollbar drag");
                button(0, false);
                require(std::abs(panel.anim_scroll() - kept) < 1e-4f,
                        "Anim dock: releasing after Escape moved the lanes");
            }
            // Clicking the trough jumps there and keeps dragging.
            {
                settle(20);
                move(ImVec2((trough.x + trough.z) * .5f, trough.w - 3.0f * s));
                button(0, true);
                require(panel.anim_vbar_dragging() &&
                            panel.anim_rect(17).w >= trough.w - 2.0f * s,
                        "Anim dock: clicking the trough did not jump to the bottom");
                move(ImVec2((trough.x + trough.z) * .5f, trough.y + 2.0f * s));
                require(panel.anim_scroll() < 1.0f, "Anim dock: the trough jump did not keep dragging");
                button(0, false);
            }
            // Right- and middle-drag pan time and lanes together.
            settle(20);
            for (const int which : {1, 2}) {
                move(ImVec2(x_v(2.0), lane_mid));
                wheel(20);
                const double start = panel.anim_view_start(), width = span();
                const float scroll = panel.anim_scroll();
                const float way = panel.anim_view_end() < 3.9 ? -1.0f : 1.0f;
                button(which, true);
                for (int step = 1; step <= 3; ++step)
                    move(ImVec2(x_v(2.0) + way * 20.0f * s * step, lane_mid - 12.0f * s * step));
                require(panel.anim_panning(), "Anim dock: a drag over overflowing lanes did not pan");
                button(which, false);
                settle(2);
                require(std::abs(panel.anim_view_start() - start) > 1e-3 &&
                            std::abs(span() - width) < 1e-6 && panel.anim_scroll() > scroll + 20.0f,
                        which == 1 ? "Anim dock: right-drag did not pan time and lanes together"
                                   : "Anim dock: middle-drag did not pan time and lanes together");
            }
            if (output && config.size.x == 1920) {
                // The proof: mid-scroll, zoomed in, the grip under the pointer.
                const ImVec4 grip = panel.anim_rect(18);
                move(ImVec2((grip.x + grip.z) * .5f, (grip.y + grip.w) * .5f));
                settle(2);
                capture("stage36_anim_vscroll_warp");
            }
            // Back to the two-object timeline, fitted, lanes at the top.
            move(ImVec2(-100, -100));
            sb = *saved_scene;
            ++sb.sequence;
            dolly::anim_timeline_stub = saved_timeline;
            settle(20);
            move(ImVec2((ruler.x + ruler.z) * .5f, (ruler.y + ruler.w) * .5f));
            button(0, true);
            button(0, false);
            button(0, true);
            button(0, false);
            move(ImVec2(-100, -100));
            settle(20);
            require(std::abs(panel.anim_view_start()) < 1e-6 && std::abs(span() - 4.0) < 1e-6 &&
                        panel.anim_scroll() == 0.0f && empty(panel.anim_rect(16)),
                    "Anim dock: the timeline did not return fitted with no vertical scrollbar");
        }

        // 6c. Add -> Animation clip with no playing clip opens Browse clips over the
        //     dock; + Chain sends one chain action and the popup stays.
        observed_actions.clear();
        activate("##anim-add-menu-btn");
        ImGuiWindow* add_pop = nullptr;
        for (auto* w : ctx->Windows)
            if (w->Active && std::strstr(w->Name, "##Popup"))
                add_pop = w;
        if (add_pop) {
            ctx->NavNextActivateId = add_pop->GetID("Animation clip");
            frame();
        }
        settle(4);
        require(panel.clip_popup_open(), "Anim dock: + Add Clip did not open Browse clips");
        const ImVec4 popup_rect = panel.clip_popup_widget_rect(0);
        require(!panel.clip_popup_preview_open() && empty(panel.clip_popup_widget_rect(6)) &&
                    std::abs((popup_rect.z - popup_rect.x) -
                             std::round(std::min(632 * s, config.size.x - 32 * s))) <= 1.0f &&
                    popup_rect.x >= 0 && popup_rect.z <= config.size.x,
                "Browse clips: + Add Clip did not open the 632 x 580 popup on screen");
        const ImVec4 chain_rect = panel.clip_popup_widget_rect(40);
        require(!empty(chain_rect) && chain_rect.x >= popup_rect.x && chain_rect.z <= popup_rect.z &&
                    chain_rect.w <= popup_rect.w,
                "Browse clips: + Chain is missing or leaves the popup");
        const ImVec4 row = panel.clip_popup_widget_rect(4);
        require(!empty(row), "Browse clips: no first row");
        move(ImVec2(row.x + (row.z - row.x) * .5f, (row.y + row.w) * .5f));
        button(0, true);
        button(0, false);
        settle(8);
        observed_actions.clear();
        const ImVec2 chain_at((chain_rect.x + chain_rect.z) * .5f, (chain_rect.y + chain_rect.w) * .5f);
        move(chain_at);
        settle(2);
        button(0, true);
        button(0, false);
        settle(2);
        // + Chain may first hand the editor the dock's live time (a playhead
        // set, no undo step) so it chains where the clock is, not where it was.
        const auto drop_playhead_syncs = [&] {
            observed_actions.erase(
                std::remove_if(observed_actions.begin(), observed_actions.end(),
                               [](const auto& event) {
                                   return event.action == dolly::EditorAction::SceneAnimTimeline &&
                                          event.value == 0 && event.pose[0] == 1;
                               }),
                observed_actions.end());
        };
        drop_playhead_syncs();
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneAnimClip &&
                    observed_actions[0].value == 1 && observed_actions[0].pose[0] == 3 &&
                    observed_actions[0].pose[1] >= 0x1001 && observed_actions[0].pose[1] <= 0x1003 &&
                    observed_actions[0].pose[2] >= 0.6 - 1e-4 &&
                    std::abs(observed_actions[0].pose[3] - an::kChainBlendDefault) < 1e-6 &&
                    observed_actions[0].pose[6] == 0.0,
                "Browse clips: + Chain is not one chain action");
        {
            double p[7];
            for (int i = 0; i < 7; ++i)
                p[i] = observed_actions[0].pose[i];
            require(an::valid_action(1, observed_actions[0].value, p),
                    "Browse clips: the chain action does not validate");
        }
        require(panel.clip_popup_open(), "Browse clips: + Chain closed the popup");
        // From the dock, double-click and Enter add to the timeline too (one
        // chain action each), never Apply's single looping clip.
        {
            auto one_chain = [&](const char* what) {
                drop_playhead_syncs();
                require(observed_actions.size() == 1 &&
                            observed_actions[0].action == dolly::EditorAction::SceneAnimClip &&
                            observed_actions[0].value == 1 && observed_actions[0].pose[0] == 3,
                        what);
                require(panel.clip_popup_open(), "Browse clips: adding to the timeline closed it");
            };
            observed_actions.clear();
            move(ImVec2(row.x + (row.z - row.x) * .5f, (row.y + row.w) * .5f));
            button(0, true);
            button(0, false);
            button(0, true);
            button(0, false);
            settle(2);
            one_chain("Browse clips: double-click from the dock is not one chain action");
            observed_actions.clear();
            io.AddKeyEvent(ImGuiKey_Enter, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, false);
            settle(2);
            one_chain("Browse clips: Enter from the dock is not one chain action");
        }
        // The proof capture: the chain's X crossfades with a hovered strip,
        // beside Browse clips and its + Chain.
        move(ImVec2(x_at(3.2), lane_y));
        settle(2);
        capture("anim_crossfade_option_a_warp");
        move(ImVec2(-100, -100));

        // 6e. The Camera lane: four cameras at 0, 1, 2 and 3 s.
        {
            SyntheticViewer viewer;
            viewer.publish(curve_packet(4, camera_revision_stub, 0x12345678abcdef01ULL, 0, false,
                                        0, 0, false, false, 1.0, 0.0));
            viewer.tick();
            const bool saved_stage = snapshot.stage;
            snapshot.stage = true;
            dolly::anim_camera_lock_stub = false;
            move(ImVec2(-100, -100));
            settle(20);
            auto center = [](ImVec4 r) { return ImVec2((r.x + r.z) * .5f, (r.y + r.w) * .5f); };
            require(panel.anim_camera_diamonds_drawn() == 4,
                    "Camera lane: the four cameras are not drawn as diamonds");
            const ImVec4 first = panel.anim_rect(20);
            const float camera_y = center(first).y;
            // Kara #21: the active white camera chip at 0 s stays completely inside the lane
            // (never cut in half at the left edge), so first.x >= ruler.x and centered near x_at(0).
            require(!empty(first) && first.x >= ruler.x &&
                        std::abs(center(first).x - x_at(0.0)) <= 12.0f * s + 1.0f &&
                        first.y >= lanes.y && first.w <= panel.anim_rect(10).w,
                    "Camera lane: the first camera chip is out of place");
            // Kara #11: [Free] pill removed from gutter; toggle via hotkey C or Cam A menu.
            require(empty(panel.anim_rect(19)),
                    "Camera lane: legacy [Free] pill should not draw in gutter");
            auto toggle_cam_lock = [&] {
                move(ImVec2(x_at(2.0), camera_y));
                io.AddKeyEvent(ImGuiKey_C, true);
                frame();
                io.AddKeyEvent(ImGuiKey_C, false);
                settle(2);
            };
            require(!panel.anim_camera_lock_shown(), "Camera lane: the lock starts on");
            // Shift + drag playhead snaps to a camera chip (3.00 s).
            {
                const double saved_time = sr::anim_clock_stub.time;
                const ImVec4 ruler_now = panel.anim_rect(9);
                const float pad = 14.0f * s;
                auto xr = [&](double time) {
                    return (ruler_now.x + pad) +
                           float(time / 4.0) * ((ruler_now.z - ruler_now.x) - 2.0f * pad);
                };
                io.AddKeyEvent(ImGuiMod_Shift, true);
                move(ImVec2(xr(3.0) + 6.0f * s, (ruler_now.y + ruler_now.w) * .5f));
                button(0, true);
                require(panel.anim_scrub_snapped() &&
                            std::abs(sr::anim_clock_stub.time - 3.0) < 1e-4,
                        "Camera lane: Shift + drag playhead did not snap to the camera key");
                button(0, false);
                io.AddKeyEvent(ImGuiMod_Shift, false);
                move(ImVec2(-100, -100));
                observed_actions.clear();
                sr::anim_clock_stub.time = saved_time;
                settle(20);  // out of the double-click window
            }
            auto click = [&](ImVec2 at) {
                move(at);
                button(0, true);
                button(0, false);
                settle(2);
            };
            // Free staging: the Guides toggle in #top Overlays (guides
            // shown by default) hides the path guides and scene overlays.
            {
                const ImVec4 guides = panel.anim_rect(21), label = panel.anim_rect(22);
                require(!empty(guides) && !empty(label) && guides.x >= dock->Pos.x &&
                            guides.z <= dock->Pos.x + dock->Size.x &&
                            guides.y >= dock->Pos.y && guides.w <= ruler.y,
                        "Camera lane: the free-staging Guides toggle is missing or out of #top");
                require(panel.anim_free_guides() && panel.anim_guides_shown() &&
                            !panel.camera_preview_clean() && panel.guides_visible(snapshot),
                        "Camera lane: free staging does not start with guides");
                click(center(guides));
                require(!panel.anim_free_guides() && !panel.anim_guides_shown() &&
                            panel.camera_preview_clean() && !panel.guides_visible(snapshot) &&
                            !dolly::anim_camera_lock_stub && !find("##sandbox-scene"),
                        "Camera lane: Guides off did not hide the free-staging guides");
                require(!panel.anim_camera_preview_guides(),
                        "Camera lane: free-staging Guides changed the Camera Preview choice");
                click(center(guides));
                require(panel.anim_free_guides() && panel.guides_visible(snapshot) &&
                            find("##sandbox-scene") != nullptr,
                        "Camera lane: Guides on did not bring the free-staging guides back");
                move(ImVec2(-100, -100));
                settle(20);  // out of the double-click window
            }
            // Hotkey C toggles the camera lock: on (Cam), then off (Free).
            toggle_cam_lock();
            require(dolly::anim_camera_lock_stub && panel.anim_camera_lock_shown(),
                    "Camera lane: hotkey C did not turn the camera lock on");
            move(ImVec2(-100, -100));
            settle(2);
            capture("anim_camera_lock_on_warp");
            settle(20);
            // Camera Preview: the Guides toggle in #top Overlays stays off by default
            // for a clean preview with no path guides or scene overlays; on, both draw again.
            {
                const ImVec4 guides = panel.anim_rect(21), label = panel.anim_rect(22);
                require(!empty(guides) && !empty(label),
                        "Camera lane: the Guides pill or Camera label is missing under Cam");
                require(label.z < first.x && guides.x >= dock->Pos.x &&
                            guides.z <= dock->Pos.x + dock->Size.x &&
                            guides.y >= dock->Pos.y && guides.w <= ruler.y,
                        "Camera lane: Camera, Guides and the 0 s chip overlap");
                require(!panel.anim_camera_preview_guides() && !panel.anim_guides_shown() &&
                            panel.camera_preview_clean() && !panel.guides_visible(snapshot),
                        "Camera lane: Camera Preview does not start clean");
                require(!find("##sandbox-scene") && panel.sandbox_transform_keys_mask() == 0,
                        "Camera lane: the clean Camera Preview still draws scene overlays");
                move(center(guides));
                settle(30);
                capture("stage39_camera_preview_guides_off_warp");
                button(0, true);
                button(0, false);
                settle(2);
                require(panel.anim_camera_preview_guides() && panel.anim_guides_shown() &&
                            !panel.camera_preview_clean() && panel.guides_visible(snapshot) &&
                            dolly::anim_camera_lock_stub,
                        "Camera lane: the Guides pill did not show the viewport guides");
                require(find("##sandbox-scene") != nullptr,
                        "Camera lane: Guides on did not bring the scene overlays back");
                settle(30);
                capture("stage39_camera_preview_guides_on_warp");
                button(0, true);
                button(0, false);
                settle(2);
                require(!panel.anim_camera_preview_guides() && panel.camera_preview_clean() &&
                            !panel.guides_visible(snapshot) && !find("##sandbox-scene"),
                        "Camera lane: the Guides pill did not hide the viewport guides again");
                // Middle-mouse orbit in the clean preview still unlocks Cam lock.
                move(ImVec2(config.size.x * 0.25f, config.size.y * 0.35f));
                button(2, true);
                button(2, false);
                settle(2);
                require(!dolly::anim_camera_lock_stub && !panel.camera_preview_clean() &&
                            panel.guides_visible(snapshot),
                        "Camera lane: middle-mouse orbit did not unlock a clean Camera Preview");
                // Re-lock Cam for the toggle-off check below.
                toggle_cam_lock();
                require(dolly::anim_camera_lock_stub && panel.camera_preview_clean(),
                        "Camera lane: re-locking Cam did not restore clean preview");
                move(ImVec2(-100, -100));
                settle(2);
            }
            toggle_cam_lock();
            require(!dolly::anim_camera_lock_stub && !panel.anim_camera_lock_shown(),
                    "Camera lane: hotkey C did not turn the camera lock off");
            require(!empty(panel.anim_rect(21)) && panel.anim_guides_shown() &&
                        !panel.camera_preview_clean() && find("##sandbox-scene") != nullptr,
                    "Camera lane: Free did not keep Guides visible and restore the scene overlays");
            move(ImVec2(-100, -100));
            settle(2);
            capture("anim_camera_lock_off_warp");
            // Multi-camera cut switcher: the Camera lane's label is the camera
            // selector pill (Cam A), clear of Guides / Cam and the 0 s diamond;
            // a single-camera shot shows no Cuts lane.
            {
                auto press = [&](ImGuiKey key) {
                    io.AddKeyEvent(key, true);
                    frame();
                    io.AddKeyEvent(key, false);
                    frame();
                };
                const ImVec4 cam_pill = panel.anim_rect(26);
                require(!empty(cam_pill) && cam_pill.x >= dock->Pos.x &&
                            cam_pill.z < first.x - 2.0f * s &&
                            std::abs(center(cam_pill).y - camera_y) <= 2.0f * s,
                        "Cut switcher: the camera selector is missing or overlaps the lane");
                require(panel.anim_rect(22).x == cam_pill.x && panel.anim_rect(22).z == cam_pill.z,
                        "Cut switcher: the Camera label rect is not the selector pill");
                require(!panel.anim_cuts_lane_shown() && panel.anim_cut_strips_drawn() == 0,
                        "Cut switcher: a single-camera shot shows the Cuts lane");
                click(center(cam_pill));
                settle(2);
                require(panel.anim_camera_menu_open(),
                        "Cut switcher: the camera pill did not open its menu");
                capture("multicam_camera_menu_warp");
                // A click outside (here the pill itself) closes it again.
                click(center(cam_pill));
                settle(2);
                require(!panel.anim_camera_menu_open(),
                        "Cut switcher: a click outside left the camera menu open");
                // Two cameras and two cut strips: the Cuts lane under Camera.
                auto cuts = std::make_shared<dolly::camera_cuts::Config>();
                cuts->sequence = 2;
                cuts->camera_mask = 0b11;
                cuts->keys[0] = 4;
                cuts->keys[1] = 2;
                std::snprintf(cuts->names[0], sizeof(cuts->names[0]), "Cam A");
                std::snprintf(cuts->names[1], sizeof(cuts->names[1]), "Cam B");
                cuts->cuts = {{1, 0.5f, 1.0f}, {0, 2.0f, 0.8f}};
                dolly::camera_cuts_stub = cuts;
                move(ImVec2(-100, -100));
                settle(4);
                require(panel.anim_cuts_lane_shown() && panel.anim_cut_strips_drawn() == 2,
                        "Cut switcher: the Cuts lane or its two strips are missing");
                // The extra lane can overflow the lanes (a vertical scrollbar
                // then narrows the track): place times on the current ruler.
                const ImVec4 track = panel.anim_rect(9);
                auto cut_x = [&](double time) {
                    const float pad = 14.0f * s;
                    return (track.x + pad) +
                           float(time / 4.0) * ((track.z - track.x) - 2.0f * pad);
                };
                const ImVec4 strip = panel.anim_rect(27);
                require(!empty(strip) && strip.y > first.w - 1.0f &&
                            std::abs(strip.x - cut_x(0.5)) <= 1.5f &&
                            std::abs(strip.z - cut_x(1.5)) <= 1.5f,
                        "Cut switcher: the first cut strip is out of place");
                capture("multicam_cuts_lane_warp");
                // + Cut sits in the Cuts lane gutter, clear of Cam A's pill,
                // the label and the track; inside a strip it splits that strip
                // and hands the second half to the next camera (one action).
                const ImVec4 plus = panel.anim_rect(30);
                require(!empty(plus) && plus.x >= dock->Pos.x &&
                            plus.z + 2.0f * s <= track.x && plus.y > cam_pill.w - 1.0f &&
                            std::abs(center(plus).y - center(strip).y) <= 2.0f * s,
                        "Cut switcher: the + Cut pill is missing or overlaps the lane");
                const double clock_before = sr::anim_clock_stub.time;
                sr::anim_clock_stub.time = 1.0;
                settle(2);
                observed_actions.clear();
                click(center(plus));
                require(observed_actions.size() == 1 &&
                            observed_actions[0].action == dolly::EditorAction::SceneAnimCut &&
                            observed_actions[0].value == 0 &&
                            observed_actions[0].pose[0] == dolly::camera_cuts::kCutSplit &&
                            std::abs(observed_actions[0].pose[1] - 1.0) <= 1e-4 &&
                            observed_actions[0].pose[2] == 1.0,
                        "Cut switcher: + Cut inside Cam B's strip did not split it to Cam A");
                // In the gap between the strips it cuts to the edited camera.
                sr::anim_clock_stub.time = 1.75;
                settle(2);
                observed_actions.clear();
                click(center(plus));
                require(observed_actions.size() == 1 &&
                            observed_actions[0].action == dolly::EditorAction::SceneAnimCut &&
                            observed_actions[0].value == 0 &&
                            observed_actions[0].pose[0] == dolly::camera_cuts::kCutAdd &&
                            std::abs(observed_actions[0].pose[1] - 1.75) <= 1e-4 &&
                            std::abs(observed_actions[0].pose[2] - 0.25) <= 1e-4,
                        "Cut switcher: + Cut in a gap did not cut to the edited camera");
                sr::anim_clock_stub.time = clock_before;
                settle(20);  // out of the double-click window
                // Double-clicking Cam B's strip edits Cam B (one camera select).
                observed_actions.clear();
                move(center(strip));
                button(0, true);
                button(0, false);
                button(0, true);
                button(0, false);
                settle(2);
                {
                    // The first click's release may move the playhead; only
                    // one camera select (and no cut edit) may follow.
                    int selects = 0, cut_edits = 0;
                    for (const auto& sent : observed_actions) {
                        if (sent.action == dolly::EditorAction::SceneAnimCamera &&
                            sent.value == 1 && sent.pose[0] == dolly::camera_cuts::kCameraSelect)
                            ++selects;
                        if (sent.action == dolly::EditorAction::SceneAnimCut)
                            ++cut_edits;
                    }
                    require(selects == 1 && cut_edits == 0,
                            "Cut switcher: double-clicking a strip did not edit its camera");
                }
                require(!panel.anim_empty_camera_hint(),
                        "Cut switcher: the empty-camera hint shows for Cam A's keys");
                // A freshly added camera without keys: its lane shows the hint.
                auto fresh = std::make_shared<dolly::camera_cuts::Config>(*cuts);
                fresh->camera_mask = 0b111;
                fresh->active = 2;
                std::snprintf(fresh->names[2], sizeof(fresh->names[2]), "Cam C");
                dolly::camera_cuts_stub = fresh;
                move(ImVec2(-100, -100));
                settle(4);
                require(panel.anim_empty_camera_hint() && panel.anim_camera_diamonds_drawn() == 0,
                        "Cut switcher: an empty new camera shows no capture hint");
                capture("multicam_empty_camera_warp");
                dolly::camera_cuts_stub = cuts;
                settle(20);
                // Click selects (no edit); dragging the body sends one move.
                observed_actions.clear();
                click(center(strip));
                require(panel.anim_cut_selected() == 0,
                        "Cut switcher: a click did not select the cut strip");
                settle(20);
                const ImVec2 grab = center(strip);
                move(grab);
                button(0, true);
                move(ImVec2(grab.x + (cut_x(0.75) - cut_x(0.5)) * .5f, grab.y));
                move(ImVec2(grab.x + (cut_x(0.75) - cut_x(0.5)), grab.y));
                observed_actions.clear();
                button(0, false);
                require(observed_actions.size() == 1 &&
                            observed_actions[0].action == dolly::EditorAction::SceneAnimCut &&
                            observed_actions[0].value == 0 && observed_actions[0].pose[0] == 1 &&
                            std::abs(observed_actions[0].pose[1] - 0.75) <= 0.02 &&
                            std::abs(observed_actions[0].pose[2] - 1.0) <= 1e-4,
                        "Cut switcher: dragging a cut strip did not move it once");
                // Delete removes the selected strip, not a Scene object.
                move(ImVec2(config.size.x * .5f, config.size.y * .35f));
                observed_actions.clear();
                press(ImGuiKey_Delete);
                require(observed_actions.size() == 1 &&
                            observed_actions[0].action == dolly::EditorAction::SceneAnimCut &&
                            observed_actions[0].value == 0 && observed_actions[0].pose[0] == 4,
                        "Cut switcher: Delete did not delete the selected cut strip once");
                // Shift+C expands the Cuts lane into 42 px camera cards and
                // back; the Cam A menu offers the same toggle.
                {
                    const ImVec4 lanes_before = panel.anim_rect(10);
                    const bool lock_before = dolly::anim_camera_lock_stub;
                    require(!panel.anim_cuts_expanded() && panel.anim_cut_cards_drawn() == 0,
                            "Expanded cuts: the Cuts lane does not start collapsed");
                    move(ImVec2(cut_x(3.6), lanes_before.w - 4.0f * s));
                    settle(2);
                    io.AddKeyEvent(ImGuiMod_Shift, true);
                    io.AddKeyEvent(ImGuiKey_C, true);
                    frame();
                    io.AddKeyEvent(ImGuiKey_C, false);
                    io.AddKeyEvent(ImGuiMod_Shift, false);
                    frame();
                    require(panel.anim_cuts_expanded(), "Expanded cuts: Shift+C did not expand");
                    require(dolly::anim_camera_lock_stub == lock_before,
                            "Expanded cuts: Shift+C also flipped the camera lock");
                    move(ImVec2(-100, -100));
                    settle(3);
                    require(panel.anim_cut_cards_drawn() == 2,
                            "Expanded cuts: the two cut cards are not drawn");
                    const ImVec4 card = panel.anim_rect(27);
                    require(!empty(card) && std::abs((card.w - card.y) - 38.0f * s) <= 1.5f,
                            "Expanded cuts: the cut card does not fill its 42 px lane");
                    capture((std::string("multicam_cut_cards_") + config.tag + "_warp").c_str());
                    // Clicking a card still selects its cut and queues a thumbnail.
                    click(center(card));
                    require(panel.anim_cut_selected() == 0,
                            "Expanded cuts: a click did not select the cut card");
                    settle(20);
                    // The Cam A menu's Expanded cuts item collapses them again.
                    click(center(panel.anim_rect(26)));
                    settle(2);
                    require(panel.anim_camera_menu_open(),
                            "Expanded cuts: the camera pill did not open its menu");
                    capture((std::string("multicam_camera_menu_expanded_") + config.tag + "_warp").c_str());
                    panel.set_anim_cuts_expanded(false);
                    click(center(panel.anim_rect(26)));
                    settle(3);
                    require(!panel.anim_camera_menu_open() && !panel.anim_cuts_expanded() &&
                                panel.anim_cut_cards_drawn() == 0 &&
                                std::abs(panel.anim_rect(27).w - panel.anim_rect(27).y -
                                         (strip.w - strip.y)) <= 1.0f,
                            "Expanded cuts: collapsing did not restore the 18 px Cuts lane");
                    settle(20);
                }
                // B-10 cut blends (DLYTME01): Cam B blends in from Cam A over
                // 0.5 s (smooth); Cam C blends in from Cam A after a gap over
                // 0.3 s (ease out). Wedges draw where a blend plays; the
                // diamond on a hovered or selected strip drags the blend.
                {
                    auto blended = std::make_shared<dolly::camera_cuts::Config>();
                    blended->sequence = 6;
                    blended->camera_mask = 0b111;
                    blended->keys[0] = 4;
                    blended->keys[1] = 2;
                    blended->keys[2] = 2;
                    std::snprintf(blended->names[0], sizeof(blended->names[0]), "Cam A");
                    std::snprintf(blended->names[1], sizeof(blended->names[1]), "Cam B");
                    std::snprintf(blended->names[2], sizeof(blended->names[2]), "Cam C");
                    blended->cuts = {{0, 0.0f, 1.2f}, {1, 1.2f, 1.3f}, {2, 2.6f, 1.2f}};
                    dolly::camera_cuts_stub = blended;
                    auto timing = std::make_shared<shot_timing::Config>();
                    timing->sequence = 2;
                    timing->cut_count = 3;
                    timing->blends[1] = {0.5f, 0.5f, 1u};
                    timing->blends[2] = {0.3f, 0.3f, 3u};
                    timing->shot_duration = timing->out_duration = 3.8;
                    dolly::editor_set_shot_timing_snapshot_for_test(timing);
                    const double clock_saved = sr::anim_clock_stub.time;
                    sr::anim_clock_stub.time = 1.35;
                    move(ImVec2(-100, -100));
                    settle(4);
                    require(panel.anim_cut_strips_drawn() == 3 &&
                                panel.anim_cut_blend_wedges_drawn() == 2,
                            "Cut blends: the two blend wedges are not drawn");
                    // Only a hovered or selected strip shows its diamond (the
                    // earlier tests may leave Cam A's strip selected: its
                    // diamond rests 10 px inside its left edge).
                    if (panel.anim_cut_selected() < 0)
                        require(empty(panel.anim_cut_blend_handle()),
                                "Cut blends: a diamond shows with no strip hovered or selected");
                    else
                        require(panel.anim_cut_selected() == 0 &&
                                    std::abs(center(panel.anim_cut_blend_handle()).x -
                                             (cut_x(0.0) + 10.0f * s)) <= 2.0f * s,
                                "Cut blends: a hard cut's diamond is not at rest");
                    const float lane_y = center(panel.anim_rect(27)).y;
                    click(ImVec2(cut_x(2.2), lane_y));
                    require(panel.anim_cut_selected() == 1,
                            "Cut blends: a click did not select Cam B's strip");
                    settle(20);
                    move(ImVec2(-100, -100));
                    settle(2);
                    const ImVec4 diamond = panel.anim_cut_blend_handle();
                    require(!empty(diamond) && std::abs(center(diamond).x - cut_x(1.7)) <= 2.0f * s,
                            "Cut blends: the selected strip's diamond is not at its blend end");
                    capture("b10_real_kara_cut_blend");
                    // A mismatched cut count hides every wedge (DLYCUT01 and
                    // DLYTME01 are published one after the other).
                    {
                        auto stale = std::make_shared<shot_timing::Config>(*timing);
                        stale->cut_count = 2;
                        dolly::editor_set_shot_timing_snapshot_for_test(stale);
                        settle(2);
                        require(panel.anim_cut_blend_wedges_drawn() == 0 &&
                                    empty(panel.anim_cut_blend_handle()),
                                "Cut blends: wedges drawn from a stale DLYTME01");
                        dolly::editor_set_shot_timing_snapshot_for_test(timing);
                        settle(2);
                    }
                    // Dragging the diamond sends one blend edit on release.
                    const ImVec2 hold = center(panel.anim_cut_blend_handle());
                    move(hold);
                    button(0, true);
                    move(ImVec2(hold.x + (cut_x(2.0) - cut_x(1.7)) * .5f, hold.y));
                    move(ImVec2(cut_x(2.0), hold.y));
                    require(panel.anim_cut_blend_wedges_drawn() == 2,
                            "Cut blends: the dragged wedge is not drawn");
                    observed_actions.clear();
                    button(0, false);
                    require(observed_actions.size() == 1 &&
                                observed_actions[0].action == dolly::EditorAction::SceneAnimCut &&
                                observed_actions[0].value == 1 &&
                                observed_actions[0].pose[0] == dolly::camera_cuts::kCutBlend &&
                                std::abs(observed_actions[0].pose[1] - 0.8) <= 0.02 &&
                                observed_actions[0].pose[2] == 1.0,
                            "Cut blends: dragging the diamond did not send one blend edit");
                    settle(20);
                    // Dragged back to the strip's start: a hard cut.
                    const ImVec2 again = center(panel.anim_cut_blend_handle());
                    move(again);
                    button(0, true);
                    move(ImVec2(again.x - 10.0f * s, again.y));
                    move(ImVec2(cut_x(1.0), again.y));
                    observed_actions.clear();
                    button(0, false);
                    require(observed_actions.size() == 1 &&
                                observed_actions[0].pose[0] == dolly::camera_cuts::kCutBlend &&
                                observed_actions[0].pose[1] == 0.0,
                            "Cut blends: dragging the diamond to the start did not hard cut");
                    settle(20);
                    // The right-click menu offers the Blend submenu.
                    move(ImVec2(cut_x(2.2), lane_y));
                    button(1, true);
                    button(1, false);
                    settle(3);
                    // Hover its Blend row (the third under the header) so the
                    // capture shows the submenu.
                    move(ImVec2(cut_x(2.2) + 40.0f * s, lane_y + 56.0f * s));
                    settle(8);
                    capture("b10_real_kara_cut_blend_menu");
                    press(ImGuiKey_Escape);
                    move(ImVec2(-100, -100));
                    settle(20);
                    // B-10 Speed group: the Curves dock's speed curve (the first
                    // golden curve over a 10 s shot), key 2 selected.
                    {
                        auto speed = std::make_shared<shot_timing::Config>(*timing);
                        speed->keys = {{0, 1, 1u}, {3, 0.1, 1u}, {6, 2.5, 0u}, {9, 1, 1u}};
                        speed->shot_duration = 10.0;
                        speed->out_duration = 17.818311486793093;
                        dolly::editor_set_shot_timing_snapshot_for_test(speed);
                        sr::anim_clock_stub.time = 4.2;
                        activate("Curves");
                        require(panel.timeline_mode() == 2, "Speed curve: Curves did not open");
                        settle(2);
                        click(center(panel.curve_group_rect(3)));
                        settle(3);
                        require(panel.curve_group() == 3, "Speed curve: the Speed tab did not open");
                        const ImVec4 plot = panel.curve_speed_rect(5);
                        require(!empty(plot) && !empty(panel.curve_speed_rect(3)) &&
                                    !empty(panel.curve_speed_rect(4)) &&
                                    panel.curve_speed_rect(3).z <= panel.curve_fullscreen_rect().x &&
                                    panel.curve_speed_rect(4).z <= plot.z,
                                "Speed curve: the plot or its readouts are missing or overlap");
                        for (unsigned i = 0; i < 3; ++i)
                            require(!empty(panel.curve_speed_rect(i)) &&
                                        !overlap(panel.curve_speed_rect(i),
                                                 panel.curve_speed_rect(i + 1 < 3 ? i + 1 : 4)),
                                    "Speed curve: a row 2 button is missing or overlaps");
                        // Clicking a key selects it and sends nothing.
                        observed_actions.clear();
                        click(panel.curve_speed_key_point(1));
                        require(panel.curve_speed_selected() == 1 && observed_actions.empty(),
                                "Speed curve: a click did not select key 2");
                        settle(20);
                        move(ImVec2(plot.x + 4.0f * s, plot.y + 4.0f * s));
                        settle(2);
                        capture("b10_real_kara_speed_curve");
                        // Dragging key 3 up sends one op 1 edit on release.
                        const ImVec2 key3 = panel.curve_speed_key_point(2);
                        move(key3);
                        button(0, true);
                        move(ImVec2(key3.x, key3.y - 10.0f * s));
                        move(ImVec2(key3.x, key3.y - 20.0f * s));
                        require(panel.curve_speed_dragging(),
                                "Speed curve: the key drag did not start");
                        observed_actions.clear();
                        button(0, false);
                        require(observed_actions.size() == 1 &&
                                    observed_actions[0].action ==
                                        dolly::EditorAction::SceneAnimSpeed &&
                                    observed_actions[0].value == 2 &&
                                    observed_actions[0].pose[0] == dolly::speed_curve::kOpEdit &&
                                    std::abs(observed_actions[0].pose[1] - 6.0) <= 1e-4 &&
                                    observed_actions[0].pose[2] > 2.5 &&
                                    observed_actions[0].pose[2] <= 4.0,
                                "Speed curve: a key drag did not send one edit");
                        settle(20);
                        // + Key adds a key at the playhead; Delete removes the
                        // selected one.
                        observed_actions.clear();
                        click(center(panel.curve_speed_rect(0)));
                        require(observed_actions.size() == 1 &&
                                    observed_actions[0].action ==
                                        dolly::EditorAction::SceneAnimSpeed &&
                                    observed_actions[0].pose[0] == dolly::speed_curve::kOpAdd &&
                                    std::abs(observed_actions[0].pose[1] - 4.2) <= 1e-3 &&
                                    observed_actions[0].pose[2] == 0.0,
                                "Speed curve: + Key did not add a key at the playhead");
                        settle(20);
                        click(panel.curve_speed_key_point(1));
                        settle(20);
                        observed_actions.clear();
                        click(center(panel.curve_speed_rect(1)));
                        require(observed_actions.size() == 1 &&
                                    observed_actions[0].pose[0] == dolly::speed_curve::kOpDelete &&
                                    observed_actions[0].value == 1,
                                "Speed curve: Delete did not delete the selected key");
                        settle(20);
                        // No keys: the constant 1.0x line and its hint.
                        auto flat = std::make_shared<shot_timing::Config>(*speed);
                        flat->keys.clear();
                        flat->out_duration = 10.0;
                        dolly::editor_set_shot_timing_snapshot_for_test(flat);
                        move(ImVec2(-100, -100));
                        settle(3);
                        require(panel.curve_speed_selected() == -1,
                                "Speed curve: the selection outlived its key");
                        capture("b10_real_kara_speed_curve_empty");
                        // Back to Position, then the Anim dock.
                        click(center(panel.curve_group_rect(0)));
                        settle(2);
                        require(panel.curve_group() == 0, "Speed curve: Position did not reopen");
                        activate("Anim");
                        require(panel.timeline_mode() == 3, "Speed curve: Anim did not reopen");
                        settle(4);
                    }
                    dolly::editor_set_shot_timing_snapshot_for_test(nullptr);
                    dolly::camera_cuts_stub = cuts;
                    sr::anim_clock_stub.time = clock_saved;
                    observed_actions.clear();
                    move(ImVec2(-100, -100));
                    settle(20);
                }
                dolly::camera_cuts_stub.reset();
                observed_actions.clear();
                move(ImVec2(-100, -100));
                settle(4);
                require(!panel.anim_cuts_lane_shown() && panel.anim_cut_selected() == -1,
                        "Cut switcher: the Cuts lane outlived its cuts");
            }
            // Kara #top Overlays capsule (Trails / Ghosts / Bones / Guides):
            // inside #top, clear of each other and above the ruler; Trails on,
            // Ghosts off by default; Bones mirrors the Rig drawer's Show bones.
            {
                const ImVec4 trails = panel.anim_rect(28), ghosts = panel.anim_rect(29);
                const ImVec4 bones = panel.anim_rect(31);
                const ImVec4 ruler = panel.anim_rect(9);
                require(!empty(trails) && !empty(ghosts) && !empty(bones) &&
                            trails.x >= dock->Pos.x && trails.z + 1.0f * s <= ghosts.x &&
                            ghosts.z + 1.0f * s <= bones.x &&
                            bones.z <= dock->Pos.x + dock->Size.x &&
                            trails.y >= dock->Pos.y && trails.w <= ruler.y + 1.0f &&
                            ghosts.y >= dock->Pos.y && ghosts.w <= ruler.y + 1.0f &&
                            bones.y >= dock->Pos.y && bones.w <= ruler.y + 1.0f,
                        "Blocking: the Trails / Ghosts / Bones pills overflow the #top Overlays capsule");
                {
                    const bool bones_before = panel.sandbox_rig_show_bone();
                    click(center(bones));
                    require(panel.sandbox_rig_show_bone() != bones_before,
                            "Bones: the pill did not toggle the Rig drawer's Show bones");
                    click(center(bones));
                    require(panel.sandbox_rig_show_bone() == bones_before,
                            "Bones: the pill did not toggle Show bones back");
                }
                require(!panel.anim_motion_trails() && !panel.anim_onion_ghosts(),
                        "Blocking: Trails and Ghosts should start off");
                click(center(ghosts));
                require(panel.anim_onion_ghosts(), "Blocking: the Ghosts pill did not turn on");
                click(center(ghosts));
                click(center(trails));
                require(!panel.anim_onion_ghosts() && panel.anim_motion_trails(),
                        "Blocking: Trails did not turn on or Ghosts did not turn off");
                click(center(trails));
                require(!panel.anim_motion_trails(), "Blocking: the Trails pill did not turn off");
                move(ImVec2(-100, -100));
                settle(20);
            }
            // C flips Cam / Free with no modifier, never with Shift held and
            // never when the user bound plain C to another action.
            {
                auto press_c = [&](bool shift) {
                    if (shift)
                        io.AddKeyEvent(ImGuiMod_Shift, true);
                    io.AddKeyEvent(ImGuiKey_C, true);
                    frame();
                    io.AddKeyEvent(ImGuiKey_C, false);
                    if (shift)
                        io.AddKeyEvent(ImGuiMod_Shift, false);
                    frame();
                };
                require(!dolly::anim_camera_lock_stub, "C flip: the lock does not start off");
                press_c(false);
                require(dolly::anim_camera_lock_stub && panel.anim_camera_lock_shown(),
                        "C flip: C did not switch Free to Cam");
                press_c(false);
                require(!dolly::anim_camera_lock_stub && !panel.anim_camera_lock_shown(),
                        "C flip: C did not switch Cam back to Free");
                press_c(true);
                require(!dolly::anim_camera_lock_stub, "C flip: Shift + C flipped the lock");
                const auto saved_move = dolly::scene_keys_stub[0];
                dolly::scene_keys_stub[0] = {'C', 0};
                press_c(false);
                require(!dolly::anim_camera_lock_stub,
                        "C flip: C flipped though a Scene Builder chord claims plain C");
                dolly::scene_keys_stub[0] = saved_move;
                settle(2);
            }
            // Free-cam frustum: the camera path evaluated at the Anim clock
            // draws as an eleven-edge wireframe with its CAM tag; Cam (looking
            // through that camera) draws none.
            {
                const auto saved_view = snapshot;
                const auto viz = dolly::visualization_snapshot();
                require(viz != nullptr, "Frustum: the camera path fixture is missing");
                dolly::CameraPose camera{};
                double lens = 0.0;
                require(viz->evaluate_pose(sr::anim_clock_stub.time, camera, &lens),
                        "Frustum: the camera path did not evaluate");
                const auto axes = dolly::source_axes(camera[3], camera[4], camera[5]);
                snapshot.enabled = snapshot.ready = snapshot.paused = true;
                snapshot.manual_active = true;
                snapshot.playing = snapshot.busy = false;
                snapshot.view_width = 1920;
                snapshot.view_height = 1080;
                snapshot.horizontal_fov = 90;
                for (int axis = 0; axis < 3; ++axis)
                    snapshot.pose[std::size_t(axis)] =
                        camera[std::size_t(axis)] - 360.0 * axes.forward[std::size_t(axis)];
                snapshot.pose[3] = camera[3];
                snapshot.pose[4] = camera[4];
                snapshot.pose[5] = camera[5];
                snapshot.pose[6] = 16.0 / 9;
                auto guide_frame = [&] {
                    if (device)
                        ImGui_ImplDX11_NewFrame();
                    ImGui::NewFrame();
                    panel.reset_guides();
                    panel.draw_path_guides(snapshot, viz);
                    panel.draw_sandbox_scene(snapshot);
                    panel.draw_rail(snapshot, background);
                    ImGui::Render();
                };
                guide_frame();
                guide_frame();
                require(panel.guides_visible(snapshot) &&
                            panel.anim_camera_frustum().line_count ==
                                dolly::kVisualizationFrustumLines &&
                            panel.anim_camera_frustum().tag_visible,
                        "Frustum: Free did not draw the evaluated camera frustum");
                require(std::abs(panel.anim_camera_frustum_time() - sr::anim_clock_stub.time) <
                            1e-9,
                        "Frustum: the wireframe is not at the Anim clock");
                require(std::strcmp(panel.anim_camera_frustum_tag(), "CAM") == 0,
                        "Frustum: a single-camera shot's badge is not CAM");
                {
                    // Multi-camera: the badge names the camera on screen.
                    auto tagged = std::make_shared<dolly::camera_cuts::Config>();
                    tagged->sequence = 2;
                    tagged->camera_mask = 0b11;
                    tagged->keys[0] = 4;
                    tagged->keys[1] = 2;
                    std::snprintf(tagged->names[0], sizeof(tagged->names[0]), "Cam A");
                    std::snprintf(tagged->names[1], sizeof(tagged->names[1]), "Cam B");
                    const float at = float(sr::anim_clock_stub.time);
                    tagged->cuts = {{1, std::max(0.0f, at - 0.5f), 1.0f}};
                    dolly::camera_cuts_stub = tagged;
                    guide_frame();
                    require(std::strcmp(panel.anim_camera_frustum_tag(), "CAM B") == 0,
                            "Frustum: the multi-camera badge does not name Cam B");
                    dolly::camera_cuts_stub.reset();
                    guide_frame();
                }
                capture_guides = true;
                capture("anim_camera_frustum_free_warp");
                capture_guides = false;
                dolly::editor_set_anim_camera_lock(true);
                guide_frame();
                require(panel.anim_camera_frustum().line_count == 0,
                        "Frustum: Cam still drew the camera it looks through");
                dolly::editor_set_anim_camera_lock(false);
                dolly::recording_status_stub.state = dolly::video::State::recording;
                guide_frame();
                require(panel.anim_camera_frustum().line_count == 0,
                        "Frustum: the wireframe drew while recording");
                dolly::recording_status_stub.state = dolly::video::State::idle;
                snapshot = saved_view;
                settle(2);
            }
            // Not while flying: hotkey C stays inert.
            snapshot.owner = dolly::EditorOwner::Flight;
            settle(20);
            toggle_cam_lock();
            require(!dolly::anim_camera_lock_stub, "Camera lane: hotkey C locked while flying");
            snapshot.owner = dolly::EditorOwner::Panel;
            settle(20);

            // A click selects the camera and jumps the playhead to it.
            observed_actions.clear();
            click(ImVec2(x_at(2.0), camera_y));
            require(panel.anim_selection_kind() == 4 && panel.anim_selection_index() == 2,
                    "Camera lane: a diamond click did not select the camera");
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline &&
                        observed_actions[0].pose[0] == 1 &&
                        std::abs(observed_actions[0].pose[1] - 2.0) < 1e-6,
                    "Camera lane: a diamond click did not jump the playhead once");
            // A drag retimes in one full-shot SetCameraTime (0.01 s steps).
            settle(20);
            observed_actions.clear();
            move(ImVec2(x_at(1.0), camera_y));
            button(0, true);
            move(ImVec2(x_at(1.2), camera_y));
            move(ImVec2(x_at(1.5), camera_y));
            require(panel.anim_drag() != 0 && observed_actions.empty(),
                    "Camera lane: a diamond drag sent before its release");
            button(0, false);
            settle(2);
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SetCameraTime &&
                        observed_actions[0].value == 1 &&
                        observed_actions[0].pose[0] == double(camera_revision_stub) &&
                        std::abs(observed_actions[0].pose[1] - 1.5) < 0.011 &&
                        std::abs(observed_actions[0].pose[1] * 100.0 -
                                 std::round(observed_actions[0].pose[1] * 100.0)) < 1e-6 &&
                        observed_actions[0].pose[2] == 0.0 && observed_actions[0].pose[3] == 1.0 &&
                        observed_actions[0].pose[4] == dolly::kEditorFullShotCameraTarget,
                    "Camera lane: a diamond drag is not one full-shot SetCameraTime");
            require(panel.anim_key_hold_active(),
                    "Camera lane: a released camera key stepped back before it published");
            // A double click views the camera and moves the playhead there.
            settle(20);
            observed_actions.clear();
            move(ImVec2(x_at(3.0), camera_y));
            button(0, true);
            button(0, false);
            button(0, true);
            button(0, false);
            settle(2);
            bool viewed = false, jumped = false;
            for (const auto& event : observed_actions) {
                viewed |= event.action == dolly::EditorAction::SelectView && event.value == 3;
                jumped |= event.action == dolly::EditorAction::SceneAnimTimeline &&
                          std::abs(event.pose[1] - 3.0) < 1e-6;
                require(event.action == dolly::EditorAction::SelectView ||
                            event.action == dolly::EditorAction::SceneAnimTimeline,
                        "Camera lane: a double click sent an unrelated action");
            }
            require(viewed && jumped,
                    "Camera lane: a double click did not view the camera at the playhead");
            // Delete and Backspace delete the selected camera, never the
            // selected Scene object, even with the pointer over the viewport.
            const ImVec2 viewport(config.size.x * .5f, config.size.y * .35f);
            for (const ImGuiKey key : {ImGuiKey_Delete, ImGuiKey_Backspace}) {
                settle(20);
                click(ImVec2(x_at(2.0), camera_y));
                require(panel.anim_selection_kind() == 4, "Camera lane: the camera is not selected");
                move(viewport);
                observed_actions.clear();
                io.AddKeyEvent(key, true);
                frame();
                io.AddKeyEvent(key, false);
                settle(2);
                require(observed_actions.size() == 1 &&
                            observed_actions[0].action == dolly::EditorAction::DeleteCamera &&
                            observed_actions[0].value == 2 && observed_actions[0].pose[3] == 2.0 &&
                            observed_actions[0].pose[4] == dolly::kEditorFullShotCameraTarget &&
                            observed_actions[0].pose[0] == double(camera_revision_stub),
                        key == ImGuiKey_Delete
                            ? "Camera lane: Delete did not delete only the selected camera"
                            : "Camera lane: Backspace did not delete only the selected camera");
                require(panel.anim_selection_kind() == 0,
                        "Camera lane: deleting the camera kept the selection");
            }
            // Right-click menus.
            auto open_menu = [&](ImVec2 at) -> ImGuiWindow* {
                settle(20);
                move(at);
                button(1, true);
                button(1, false);
                settle(2);
                ImGuiWindow* menu = nullptr;
                for (auto* window : ctx->Windows)
                    if (window->Active && std::strstr(window->Name, "##Popup"))
                        menu = window;
                return menu;
            };
            auto choose = [&](ImGuiWindow* menu, const char* item) {
                require(menu != nullptr, "Camera lane: right-click did not open a menu");
                observed_actions.clear();
                ctx->NavNextActivateId = menu->GetID(item);
                settle(3);
            };
            choose(open_menu(ImVec2(x_at(1.0), camera_y)), "View camera");
            require(observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::SelectView &&
                        observed_actions[0].value == 1 &&
                        observed_actions[1].action == dolly::EditorAction::SceneAnimTimeline &&
                        std::abs(observed_actions[1].pose[1] - 1.0) < 1e-6,
                    "Camera lane: View camera did not view camera 2 at its time");
            choose(open_menu(ImVec2(x_at(1.0), camera_y)), "Replace with current view");
            require(observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::SelectCamera &&
                        observed_actions[0].value == 1 && observed_actions[0].pose[2] == 1.0 &&
                        observed_actions[0].pose[3] == 1.0 &&
                        observed_actions[0].pose[4] == dolly::kEditorFullShotCameraTarget &&
                        observed_actions[1].action == dolly::EditorAction::Replace,
                    "Camera lane: Replace did not select then replace exactly that camera");
            choose(open_menu(ImVec2(x_at(1.0), camera_y)), "Replace & move here");
            require(observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::SelectCamera &&
                        observed_actions[0].value == 1 && observed_actions[0].pose[2] == 1.0 &&
                        observed_actions[0].pose[3] == 1.0 &&
                        observed_actions[0].pose[4] == dolly::kEditorFullShotCameraTarget &&
                        observed_actions[1].action == dolly::EditorAction::ReplaceTime,
                    "Camera lane: Replace & move here did not select then replace-time that camera");
            choose(open_menu(ImVec2(x_at(1.0), camera_y)), "Delete camera");
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::DeleteCamera &&
                        observed_actions[0].value == 1 && observed_actions[0].pose[3] == 1.0,
                    "Camera lane: the menu's Delete camera is not one full-shot delete");
            choose(open_menu(ImVec2(std::round(x_at(2.5)), camera_y)),
                   "Capture camera here (2.50 s)");
            require(observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline &&
                        std::abs(observed_actions[0].pose[1] - 2.5) < 0.01 &&
                        observed_actions[1].action == dolly::EditorAction::Capture,
                    "Camera lane: Capture camera here did not capture at the clicked time");
            for (const auto& event : observed_actions)
                require(event.action != dolly::EditorAction::SceneSandboxDelete,
                        "Camera lane: a camera gesture deleted a Scene object");
            move(ImVec2(-100, -100));
            settle(20);
            snapshot.stage = saved_stage;
            dolly::anim_camera_lock_stub = false;
            viewer.close();
            settle(2);
        }

        // 6b. The Curves dock graphs the Scene selection's keys: Move for the
        //    crate, Face for Abrams. A key drag is one op 4 action (value,
        //    plus a retime when it moved sideways); the Ease bar and F9 set
        //    the key's easing; Normalize toggles; Camera is always there.
        {
            const auto saved_timeline = dolly::anim_timeline_stub;
            auto keyed = std::make_shared<an::Timeline>(*saved_timeline);
            keyed->moves[1].easing = an::Easing::Linear;
            an::PoseKey grin;
            grin.uid = 2;
            grin.time = 2.6f;
            grin.easing = an::Easing::Linear;
            grin.pose.set_detail(dolly::rig::Detail::Smile, 40);
            keyed->poses.push_back(grin);
            keyed->sequence += 1;
            dolly::anim_timeline_stub = keyed;
            auto press_key = [&](ImGuiKey key) {
                io.AddKeyEvent(key, true);
                frame();
                io.AddKeyEvent(key, false);
                frame();
            };
            auto click_at = [&](ImVec2 at) {
                move(at);
                button(0, true);
                button(0, false);
                settle(2);
            };
            auto center = [](const ImVec4& r) {
                return ImVec2((r.x + r.z) * .5f, (r.y + r.w) * .5f);
            };
            auto drag_key = [&](ImVec2 from, ImVec2 by) {
                settle(20);
                move(from);
                button(0, true);
                for (int step = 1; step <= 4; ++step)
                    move(ImVec2(from.x + by.x * step / 4, from.y + by.y * step / 4));
                button(0, false);
                settle(2);
            };
            // The crate: Camera | Move.
            sb.selected = 0;
            sb.sequence += 1;
            settle(4);
            require(panel.sandbox_selection() == 0, "Curves: the crate is not the Scene selection");
            activate("Curves");
            require(panel.timeline_mode() == 2, "Curves: the Curves dock did not open");
            require(panel.curve_sources_available() == 3,
                    "Curves: the crate's sources are not Camera | Move");
            const ImVec4 source = panel.curve_source_rect();
            require(source.z > source.x && panel.curve_normalize_rect().z > 0,
                    "Curves: the source switcher or Normalize is missing");
            panel.set_curve_source(1);
            settle(20);
            require(panel.curve_source() == 1, "Curves: Move did not become the source");
            const ImVec4 plot = panel.curve_anim_plot_rect();
            const ImVec2 k0 = panel.curve_anim_key_point(0), k1 = panel.curve_anim_key_point(1);
            require(plot.z > plot.x && k0.x > plot.x && k1.x > k0.x && k1.y < k0.y &&
                        k1.x <= plot.z && k0.y <= plot.w,
                    "Curves: the crate's move keys are not plotted (X rises 0 -> 120)");
            // Vertical drag: one op 4 value edit of key 1 (X), no retime.
            observed_actions.clear();
            drag_key(k1, ImVec2(0, -24));
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimMoveKey &&
                        observed_actions[0].value == 1 && observed_actions[0].pose[0] == 4 &&
                        observed_actions[0].pose[1] == 0 && observed_actions[0].pose[2] > 120 &&
                        observed_actions[0].pose[3] == 0 && observed_actions[0].pose[4] == 0,
                    "Curves: a vertical key drag is not one op 4 value edit");
            require(an::valid_action(3, observed_actions[0].value, observed_actions[0].pose.data()),
                    "Curves: the drag's op 4 payload is invalid");
            require(panel.curve_anim_key() == 1 && std::strstr(panel.curve_value_pill(), "X"),
                    "Curves: the dragged key is not selected / the value pill lost it");
            // No counterstep: until the timeline publishes the edit, the key
            // stays where it was dropped (and the value range holds).
            const double sent_x = observed_actions[0].pose[2];
            const double held_low = panel.curve_anim_view_low(),
                         held_high = panel.curve_anim_view_high();
            settle(3);
            require(panel.curve_anim_commit_pending() &&
                        panel.curve_anim_key_point(1).y < k1.y - 3 &&
                        panel.curve_anim_view_low() == held_low &&
                        panel.curve_anim_view_high() == held_high,
                    "Curves: a released key drag stepped back (or re-zoomed) before publishing");
            {
                // The editor publishes the edit: the hold ends, the key stays.
                auto published = std::make_shared<an::Timeline>(*dolly::anim_timeline_stub);
                published->moves[1].position[0] = float(sent_x);
                published->sequence += 2;
                dolly::anim_timeline_stub = published;
            }
            const float dropped_y = panel.curve_anim_key_point(1).y;
            settle(2);
            require(!panel.curve_anim_commit_pending() && panel.curve_anim_key() == 1 &&
                        std::abs(panel.curve_anim_key_point(1).y - dropped_y) < 1.5f,
                    "Curves: the published edit moved the key or lost its selection");
            // Sideways drag: the same key retimes earlier, value unchanged.
            observed_actions.clear();
            drag_key(panel.curve_anim_key_point(1), ImVec2(-60, 0));
            require(observed_actions.size() == 1 && observed_actions[0].pose[0] == 4 &&
                        observed_actions[0].pose[3] == 1 && observed_actions[0].pose[4] < 2.2 &&
                        observed_actions[0].pose[4] > 0.5 &&
                        std::abs(observed_actions[0].pose[2] - float(sent_x)) < 1e-4,
                    "Curves: a sideways key drag is not one op 4 retime");
            // The retimed key keeps its selection while the edit travels.
            require(panel.curve_anim_key() == 1 && panel.curve_anim_commit_pending(),
                    "Curves: a retime lost the selected key");
            settle(40);
            require(an::valid_action(3, observed_actions[0].value, observed_actions[0].pose.data()),
                    "Curves: the retime's op 4 payload is invalid");
            // Right-click cancels a drag: nothing is sent.
            observed_actions.clear();
            settle(20);
            move(panel.curve_anim_key_point(1));
            button(0, true);
            move(ImVec2(panel.curve_anim_key_point(1).x, panel.curve_anim_key_point(1).y - 30));
            require(panel.curve_anim_dragging(), "Curves: the key drag did not start");
            button(1, true);
            button(1, false);
            button(0, false);
            settle(2);
            require(observed_actions.empty() && !panel.curve_anim_dragging(),
                    "Curves: right-click did not cancel the key drag");
            // Ease bar: Step on the selected (Linear) key; F9 = Easy Ease.
            settle(20);
            click_at(panel.curve_anim_key_point(1));
            require(panel.curve_anim_key() == 1, "Curves: clicking a key did not select it");
            observed_actions.clear();
            click_at(center(panel.curve_ease_rect(2)));
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimMoveKey &&
                        observed_actions[0].value == 1 && observed_actions[0].pose[0] == 2 &&
                        observed_actions[0].pose[1] == 2,
                    "Curves: Step did not set the key's easing");
            move(center(plot));
            require(panel.curve_ease_key_live(), "Curves: F9 is not claimed over the dock");
            observed_actions.clear();
            press_key(ImGuiKey_F9);
            require(observed_actions.size() == 1 && observed_actions[0].pose[0] == 2 &&
                        observed_actions[0].pose[1] == 1,
                    "Curves: F9 did not apply Easy Ease");
            // Bezier handles on key 0's segment (to key 1): drawn between the
            // two keys; a drag previews live, Esc / right-click cancel, a
            // release is one op 5; a release on a preset point sends nothing.
            settle(20);
            click_at(panel.curve_anim_key_point(0));
            require(panel.curve_anim_key() == 0, "Curves: clicking key 0 did not select it");
            settle(2);
            const ImVec2 h0 = panel.curve_bezier_point(0), h1 = panel.curve_bezier_point(1);
            const ImVec2 kp0 = panel.curve_anim_key_point(0), kp1 = panel.curve_anim_key_point(1);
            require(h0.x > kp0.x + 4 && h0.x < h1.x && h1.x < kp1.x - 4,
                    "Curves: the selected key's Bezier handles are not on its segment");
            auto drag_handle = [&](ImVec2 from, ImVec2 by, int cancel) {
                settle(20);
                move(from);
                button(0, true);
                for (int step = 1; step <= 4; ++step)
                    move(ImVec2(from.x + by.x * step / 4, from.y + by.y * step / 4));
                if (cancel == 1) {
                    button(1, true);
                    button(1, false);
                } else if (cancel == 2) {
                    press_key(ImGuiKey_Escape);
                }
                button(0, false);
                settle(2);
            };
            observed_actions.clear();
            settle(20);
            move(h0);
            button(0, true);
            move(ImVec2(h0.x, h0.y - 30));
            require(panel.curve_bezier_dragging() && panel.curve_bezier_draft(1) > 0.05f &&
                        !panel.curve_anim_dragging(),
                    "Curves: grabbing a handle did not start a live Bezier draft");
            button(0, false);
            settle(2);
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimMoveKey &&
                        observed_actions[0].value == 0 && observed_actions[0].pose[0] == 5 &&
                        observed_actions[0].pose[2] > 0.05 &&
                        std::abs(observed_actions[0].pose[3] - 85.0 / 127.0) < 1e-6 &&
                        std::abs(observed_actions[0].pose[4] - 1.0) < 1e-6 &&
                        !panel.curve_bezier_dragging(),
                    "Curves: a handle release is not one op 5 with the new handles");
            require(an::valid_action(3, observed_actions[0].value, observed_actions[0].pose.data()),
                    "Curves: the handle release's op 5 payload is invalid");
            for (int cancel : {1, 2}) {
                observed_actions.clear();
                drag_handle(panel.curve_bezier_point(1), ImVec2(-20, 25), cancel);
                require(observed_actions.empty() && !panel.curve_bezier_dragging(),
                        cancel == 1 ? "Curves: right-click did not cancel a handle drag"
                                    : "Curves: Esc did not cancel a handle drag");
            }
            // Within 6 px of Easy Ease's point the handle snaps back: no edit.
            observed_actions.clear();
            drag_handle(panel.curve_bezier_point(0), ImVec2(3, -3), 0);
            require(observed_actions.empty(), "Curves: a handle did not snap to its preset");
            capture("curves_move_bezier_handles");
            // The last key shows its left (incoming) handle: it shapes the
            // previous key's segment (x2, y2 of key 0) in one op 5, and the
            // shaped curve holds until the timeline publishes it.
            settle(40);
            click_at(panel.curve_anim_key_point(1));
            require(panel.curve_anim_key() == 1, "Curves: clicking the last key did not select it");
            settle(2);
            {
                const ImVec2 left = panel.curve_bezier_point(2);
                const ImVec2 first = panel.curve_anim_key_point(0),
                             last = panel.curve_anim_key_point(1);
                require(left.x > first.x + 4 && left.x < last.x - 4 &&
                            panel.curve_bezier_point(0).x == 0 &&
                            panel.curve_bezier_point(1).x == 0,
                        "Curves: the last key shows no left Bezier handle");
                observed_actions.clear();
                drag_handle(left, ImVec2(-20, 25), 0);
                require(observed_actions.size() == 1 &&
                            observed_actions[0].action == dolly::EditorAction::SceneAnimMoveKey &&
                            observed_actions[0].value == 0 && observed_actions[0].pose[0] == 5 &&
                            std::abs(observed_actions[0].pose[1] - 42.0 / 127.0) < 1e-6 &&
                            std::abs(observed_actions[0].pose[2]) < 1e-6 &&
                            observed_actions[0].pose[3] < 85.0 / 127.0 &&
                            observed_actions[0].pose[4] < 1.0,
                        "Curves: the left handle did not shape the previous key's segment");
                require(an::valid_action(3, observed_actions[0].value,
                                         observed_actions[0].pose.data()),
                        "Curves: the left handle's op 5 payload is invalid");
                require(panel.curve_anim_key() == 1 && panel.curve_anim_commit_pending() &&
                            std::abs(panel.curve_bezier_point(2).x - (left.x - 20)) < 4.f,
                        "Curves: the shaped left handle stepped back before publishing");
                // Right-click cancels a left-handle drag: nothing is sent.
                settle(40);
                observed_actions.clear();
                drag_handle(panel.curve_bezier_point(2), ImVec2(-10, 20), 1);
                require(observed_actions.empty() && !panel.curve_bezier_dragging(),
                        "Curves: right-click did not cancel a left-handle drag");
            }
            // Fit and the wheel: zoom holds across edits; Fit restores it.
            {
                const ImVec4 plot_now = panel.curve_anim_plot_rect();
                move(ImVec2((plot_now.x + plot_now.z) * .5f, (plot_now.y + plot_now.w) * .5f));
                io.AddMouseWheelEvent(0, 2);
                settle(2);
                require(panel.curve_anim_time_end() - panel.curve_anim_time_start() <
                            dolly::anim_timeline_stub->duration * .9,
                        "Curves: the wheel did not zoom the Move graph");
                click_at(center(panel.curve_fit_rect()));
                require(std::abs(panel.curve_anim_time_start()) < 1e-9 &&
                            std::abs(panel.curve_anim_time_end() -
                                     dolly::anim_timeline_stub->duration) < 1e-6,
                        "Curves: Fit did not restore the whole timeline");
            }
            // Normalize toggles; the plot stays.
            click_at(center(panel.curve_normalize_rect()));
            require(panel.curve_normalize(), "Curves: Normalize did not turn on");
            capture("curves_move_normalize_warp");
            click_at(center(panel.curve_normalize_rect()));
            require(!panel.curve_normalize(), "Curves: Normalize did not turn off");
            // Abrams: Camera | Bone | Face (no Move); a Smile drag is op 4 on the Smile detail.
            sb.selected = 1;
            sb.sequence += 1;
            settle(4);
            require(panel.curve_sources_available() == 13 && panel.curve_source() == 0,
                    "Curves: Abrams's sources are not Camera | Bone | Face (or Move stayed)");
            panel.set_curve_source(3);
            panel.set_curve_anim_channel(2);
            settle(3);
            const ImVec2 smile = panel.curve_anim_key_point(1);
            require(panel.curve_source() == 3 && smile.x > 0 &&
                        smile.y < panel.curve_anim_key_point(0).y,
                    "Curves: Abrams's Smile keys are not plotted");
            capture("curves_face_source_warp");
            // Vertical drag with mild horizontal drift stays locked to Value (no accidental retime).
            observed_actions.clear();
            drag_key(smile, ImVec2(14, 24));
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimPoseKey &&
                        observed_actions[0].value == 1 && observed_actions[0].pose[0] == 4 &&
                        observed_actions[0].pose[1] == double(unsigned(dolly::rig::Detail::Smile)) &&
                        observed_actions[0].pose[2] < 40 &&
                        observed_actions[0].pose[2] == std::round(observed_actions[0].pose[2]) &&
                        observed_actions[0].pose[3] == 0 && observed_actions[0].pose[4] == 0,
                    "Curves: a Smile drag is not one value-locked whole-number op 4 face edit");
            require(an::valid_action(2, observed_actions[0].value, observed_actions[0].pose.data()),
                    "Curves: the face edit's op 4 payload is invalid");
            // FaceLR detail op 4 payload is accepted by valid_action.
            {
                const double lr_pose[7]{4, double(unsigned(dolly::rig::Detail::SmileDelta)),
                                        50.0, 0, 0, 0, 0};
                require(an::valid_action(2, 1, lr_pose),
                        "Curves: FaceLR detail op 4 payload was rejected");
            }
            // Publishing higher Smile + sibling Pucker auto-expands Y range so neither clips.
            {
                auto expanded = std::make_shared<an::Timeline>(*dolly::anim_timeline_stub);
                expanded->poses[1].pose.set_detail(dolly::rig::Detail::Smile, 100.0f);
                expanded->poses[1].pose.set_detail(dolly::rig::Detail::MouthPucker, 100.0f);
                expanded->sequence += 2;
                dolly::anim_timeline_stub = expanded;
            }
            settle(3);
            require(panel.curve_anim_view_high() >= 100.0 &&
                        panel.curve_anim_key_point(1).y > panel.curve_anim_plot_rect().y + 3.0f,
                    "Curves: Y axis did not auto-expand for Smile/Pucker = 100");
            // Sculpt mode toggle at every resolution (including 1440p fractional scale) must
            // render live dashed preview without stalling or hanging, and its feather handles
            // and center drag rail must be directly draggable (not blocked by the plot button).
            {
                ImGuiWindow* cwin = ImGui::FindWindowByName("##lite-timeline");
                if (cwin) {
                    ctx->NavNextActivateId = cwin->GetID("##kara-curve-sculpt");
                    frame();
                    settle(3);
                    capture("curves_face_sculpt_warp");
                    // Drag left inner handle (h1) + center body and confirm Apply sends SceneCurveSculpt
                    // without accidentally triggering a key drag or pan on the plot.
                    const ImVec4 plot_r = panel.curve_anim_plot_rect();
                    observed_actions.clear();
                    const float top_y = plot_r.y - 4.0f;
                    const float mid_x = (plot_r.x + plot_r.z) * 0.5f;
                    move(ImVec2(mid_x, top_y));
                    settle(1);
                    io.AddMouseButtonEvent(0, true);
                    frame();
                    move(ImVec2(mid_x + 30.0f, top_y));
                    frame();
                    io.AddMouseButtonEvent(0, false);
                    frame();
                    require(observed_actions.empty(),
                            "Curves: dragging Sculpt feather body leaked an edit onto the plot");
                    ctx->NavNextActivateId = cwin->GetID("##kara-sculpt-apply");
                    frame();
                    settle(2);
                    bool saw_sculpt_apply = false;
                    for (const auto& oa : observed_actions)
                        if (oa.action == dolly::EditorAction::SceneCurveSculpt)
                            saw_sculpt_apply = true;
                    require(saw_sculpt_apply, "Curves: Sculpt Apply did not emit SceneCurveSculpt");
                }
            }
            // Active Animation Layer (Layer 1 with 3 pose keys, Base empty):
            // 1) Bone Curves opens cleanly with Sculpt auto-framed over keys & Ease wired;
            // 2) Face Curves plots and edits Layer 1 pose keys via Op 20;
            // 3) Anim timeline hides the empty hint, selects/retimes/deletes Layer 1 keys.
            {
                const auto saved_layers = dolly::editor_anim_layers_snapshot();
                auto empty_tl = std::make_shared<an::Timeline>();
                empty_tl->duration = 15.0f;
                empty_tl->playhead = 0.0f;
                empty_tl->sequence = dolly::anim_timeline_stub->sequence + 4u;
                dolly::anim_timeline_stub = empty_tl;

                auto ls = std::make_shared<dolly::anim_layers::LayerStack>();
                ls->sequence = (saved_layers ? saved_layers->sequence : 0u) + 2u;
                dolly::anim_layers::Layer ly{};
                ly.layer_id = 1;
                ly.uid = 2; // Abrams
                ly.name = "Layer 1";
                ly.mode = dolly::anim_layers::LayerMode::Additive;
                ly.mask = dolly::anim_layers::LayerMask::Full;
                ly.order = 0;
                ly.weight = 1.0f;
                ly.active = true;
                const std::uint32_t pelvis_bk = dolly::rig::bone_key("pelvis");
                auto mk_pk = [&](std::uint32_t kid, double t_s, float pitch, float sm) {
                    dolly::anim_layers::LayerPoseKey pk{};
                    pk.key_id = kid;
                    pk.time = t_s;
                    pk.easing = 1u;
                    pk.pose.bones.push_back({pelvis_bk, {pitch, 0.f, 0.f}});
                    pk.pose.set_detail(dolly::rig::Detail::Smile, sm);
                    return pk;
                };
                ly.pose_keys.push_back(mk_pk(1, 0.0, -60.f, 0.f));
                ly.pose_keys.push_back(mk_pk(2, 0.25, -48.f, 80.f));
                ly.pose_keys.push_back(mk_pk(3, 2.7, 57.f, 10.f));
                ls->layers.push_back(std::move(ly));
                dolly::editor_set_anim_layers_snapshot_for_test(ls);

                // Bone Curves on Layer 1 + Sculpt auto-framed over [0.0..2.7] + Ease Linear!
                panel.set_curve_source(2);
                settle(3);
                ImGuiWindow* cwin = ImGui::FindWindowByName("##lite-timeline");
                if (cwin) {
                    ctx->NavNextActivateId = cwin->GetID("##kara-curve-sculpt");
                    frame();
                    settle(3);
                    capture("curves_bone_sculpt_warp");
                    observed_actions.clear();
                    const ImVec4 ease_lin = panel.curve_ease_rect(0);
                    if (ease_lin.z > ease_lin.x) {
                        click_at(center(ease_lin));
                        bool saw_layer_ease = false;
                        for (const auto& oa : observed_actions)
                            if (oa.action == dolly::EditorAction::SceneAnimLayer &&
                                oa.pose[0] == double(dolly::kAnimLayerOpSetPoseKeyEasing))
                                saw_layer_ease = true;
                        require(saw_layer_ease,
                                "Bone Curves: Ease Linear did not dispatch kAnimLayerOpSetPoseKeyEasing");
                    }
                    ctx->NavNextActivateId = cwin->GetID("##kara-curve-sculpt");
                    frame();
                    settle(2);
                }

                // Face Curves on Layer 1 -> edits via kAnimLayerOpSetPoseKeyFace (20)!
                panel.set_curve_source(3);
                panel.set_curve_anim_channel(2); // Smile
                settle(3);
                const ImVec2 lsmile = panel.curve_anim_key_point(1);
                require(lsmile.x > 0 && lsmile.y < panel.curve_anim_key_point(0).y,
                        "Face Curves: Layer 1 Smile keys were not plotted");
                capture("curves_face_layer_warp");
                observed_actions.clear();
                drag_key(lsmile, ImVec2(0, 22));
                bool saw_layer_face = false;
                for (const auto& oa : observed_actions)
                    if (oa.action == dolly::EditorAction::SceneAnimLayer &&
                        oa.pose[0] == double(dolly::kAnimLayerOpSetPoseKeyFace) &&
                        oa.pose[1] == 1.0 && oa.pose[2] == 2.0)
                        saw_layer_face = true;
                require(saw_layer_face,
                        "Face Curves: dragging Layer 1 Smile key did not emit kAnimLayerOpSetPoseKeyFace");

                // Camera is always a source; switch to Anim while Layer 1 is still active
                // to verify Layer 1 keyframe selection, drag-retime, Delete, and clean no-hint view.
                panel.set_curve_source(0);
                settle(2);
                require(panel.curve_source() == 0 && !panel.curve_ease_key_live(),
                        "Curves: Camera did not return as the source");
                move(ImVec2(-100, -100));
                activate("Anim");
                require(panel.timeline_mode() == 3, "Curves: the Anim dock did not return");
                settle(4);
                capture("anim_layer_keys_warp");
                dolly::editor_set_anim_layers_snapshot_for_test(saved_layers);
                dolly::anim_timeline_stub = saved_timeline;
                settle(16);
            }
        }

        // 6z. After Effects keys over the dock: Ctrl+A selects every clip,
        //     key and FX; Ctrl+C stages the selection (begin, one mask per
        //     kind) and copies; Ctrl+V pastes at the playhead; Ctrl+D stages
        //     and duplicates; [ / ] move the selected strip's start / end to
        //     the playhead, Alt+[ / Alt+] trim its in / out point there;
        //     Home / End jump the playhead. None of them while typing.
        {
            auto chord = [&](ImGuiKey key, bool ctrl, bool alt) {
                if (ctrl)
                    io.AddKeyEvent(ImGuiMod_Ctrl, true);
                if (alt)
                    io.AddKeyEvent(ImGuiMod_Alt, true);
                io.AddKeyEvent(key, true);
                frame();
                io.AddKeyEvent(key, false);
                if (ctrl)
                    io.AddKeyEvent(ImGuiMod_Ctrl, false);
                if (alt)
                    io.AddKeyEvent(ImGuiMod_Alt, false);
                frame();
            };
            auto count_op = [&](unsigned op) {
                int n = 0;
                for (const auto& a : observed_actions)
                    n += a.action == dolly::EditorAction::SceneAnimClipboard && a.value == op;
                return n;
            };
            auto staged_mask = [&](unsigned kind) {
                for (const auto& a : observed_actions)
                    if (a.action == dolly::EditorAction::SceneAnimClipboard &&
                        a.value == dolly::kAnimClipStage && a.pose[0] == kind && a.pose[1] == 0)
                        return std::uint64_t(a.pose[2]);
                return std::uint64_t(0);
            };
            const float clip_lane = y_at(129.0f);
            sr::anim_clock_stub.playing = false;
            sr::anim_clock_stub.time = 2.0;
            move(ImVec2(x_at(3.6), y_at(195.0f)));
            settle(2);
            require(panel.anim_shortcuts_live(), "Anim dock: the After Effects keys are not live");
            observed_actions.clear();
            chord(ImGuiKey_A, true, false);
            require(observed_actions.empty() && panel.anim_selection_kind() != 0,
                    "Anim dock: Ctrl+A did not select everything");
            chord(ImGuiKey_C, true, false);
            require(count_op(dolly::kAnimClipBegin) == 1 && count_op(dolly::kAnimClipCopy) == 1 &&
                        staged_mask(1) == 0b111 && staged_mask(2) == 0b1 && staged_mask(3) == 0b11 &&
                        observed_actions.back().value == dolly::kAnimClipCopy,
                    "Anim dock: Ctrl+C did not stage and copy every selected item once");
            for (const auto& a : observed_actions)
                require(a.action != dolly::EditorAction::SceneSandboxDuplicate,
                        "Anim dock: Ctrl+C also reached the Scene viewport");
            observed_actions.clear();
            chord(ImGuiKey_V, true, false);
            require(observed_actions.size() == 1 && count_op(dolly::kAnimClipPaste) == 1 &&
                        std::abs(observed_actions[0].pose[0] - 2.0) < 1e-6,
                    "Anim dock: Ctrl+V did not paste once at the playhead");
            observed_actions.clear();
            chord(ImGuiKey_D, true, false);
            require(count_op(dolly::kAnimClipBegin) == 1 && count_op(dolly::kAnimClipDuplicate) == 1 &&
                        observed_actions.back().value == dolly::kAnimClipDuplicate,
                    "Anim dock: Ctrl+D did not stage and duplicate once");
            for (const auto& a : observed_actions)
                require(a.action != dolly::EditorAction::SceneSandboxDuplicate,
                        "Anim dock: Ctrl+D also duplicated the Scene object");
            // [ / ] and Alt+[ / Alt+] on the first Item Run N strip (0 .. 1 s).
            move(ImVec2(x_at(0.3), clip_lane));
            button(0, true);
            button(0, false);
            require(panel.anim_selection_kind() == 1 && panel.anim_selection_index() == 0,
                    "Anim dock: a click did not select the first strip");
            auto strip_edit = [&](double start, double length) {
                return observed_actions.size() == 1 &&
                       observed_actions[0].action == dolly::EditorAction::SceneAnimClip &&
                       observed_actions[0].value == 0 && observed_actions[0].pose[0] == 1 &&
                       std::abs(observed_actions[0].pose[1] - start) < 1e-4 &&
                       std::abs(observed_actions[0].pose[2] - length) < 1e-4;
            };
            sr::anim_clock_stub.time = 2.0;
            move(ImVec2(x_at(3.6), y_at(195.0f)));
            observed_actions.clear();
            chord(ImGuiKey_LeftBracket, false, false);
            require(strip_edit(2.0, 1.0), "Anim dock: [ did not move the strip start to the playhead");
            observed_actions.clear();
            chord(ImGuiKey_RightBracket, false, false);
            require(strip_edit(1.0, 1.0), "Anim dock: ] did not move the strip end to the playhead");
            sr::anim_clock_stub.time = 0.5;
            observed_actions.clear();
            chord(ImGuiKey_LeftBracket, false, true);
            require(strip_edit(0.5, 0.5) && observed_actions[0].pose[3] > 0.0,
                    "Anim dock: Alt+[ did not trim the in point to the playhead");
            observed_actions.clear();
            chord(ImGuiKey_RightBracket, false, true);
            require(strip_edit(0.0, 0.5), "Anim dock: Alt+] did not trim the out point to the playhead");
            observed_actions.clear();
            chord(ImGuiKey_End, false, false);
            require(observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline &&
                        observed_actions[0].pose[0] == 1 &&
                        std::abs(observed_actions[0].pose[1] - 4.0) < 1e-6 &&
                        observed_actions[1].action == dolly::EditorAction::SeekReplayTick &&
                        observed_actions[1].value == 3389.0 + 256.0,
                    "Anim dock: End did not jump the playhead to the end and sync replay");
            observed_actions.clear();
            chord(ImGuiKey_Home, false, false);
            require(observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline &&
                        observed_actions[0].pose[0] == 1 &&
                        observed_actions[0].pose[1] == 0.0 &&
                        observed_actions[1].action == dolly::EditorAction::SeekReplayTick &&
                        observed_actions[1].value == 3389.0,
                    "Anim dock: Home did not jump the playhead to the start and sync replay");
            observed_actions.clear();
            sr::anim_clock_stub.time = 2.0;
            move(ImVec2(-100, -100));
            settle(2);
        }

        // 6zy. Audio & markers: the M pill sits in the toolbar row clear of
        //      its neighbours; at rest the waveform drawer takes no height;
        //      M drops one marker at the playhead, Shift+M eases the drawer
        //      open (36 px waveform + 18 px Face bar) and shut again; the
        //      M menu opens over the dock; beat pins and marker flags draw on
        //      the ruler and a right-click on a flag deletes that marker.
        {
            auto chord = [&](ImGuiKey key, bool shift) {
                if (shift)
                    io.AddKeyEvent(ImGuiMod_Shift, true);
                io.AddKeyEvent(key, true);
                frame();
                io.AddKeyEvent(key, false);
                if (shift)
                    io.AddKeyEvent(ImGuiMod_Shift, false);
                frame();
            };
            auto audio_ops = [&](int op) {
                int n = 0;
                for (const auto& a : observed_actions)
                    n += a.action == dolly::EditorAction::SceneAnimAudio && a.value == 0 &&
                         a.pose[0] == op;
                return n;
            };
            // Kara #6: extra #top waveform button removed; Audio & markers opens from Add / Music RMB / Shift+M.
            require(empty(panel.anim_audio_button_rect()),
                    "Anim audio: legacy #top waveform button should stay removed");
            require(panel.anim_audio_drawer_height() == 0.0f && !panel.anim_waveform_open() &&
                        panel.anim_beat_pins_drawn() == 0 && panel.anim_marker_flags_drawn() == 0,
                    "Anim audio: the dock at rest is not the plain layout");
            const ImVec4 lanes_rest = panel.anim_rect(10);
            sr::anim_clock_stub.playing = false;
            sr::anim_clock_stub.time = 1.5;
            move(ImVec2(x_at(3.6), y_at(195.0f)));
            settle(2);
            observed_actions.clear();
            chord(ImGuiKey_M, false);
            require(audio_ops(dolly::kAnimAudioAddMarker) == 1 &&
                        std::abs(observed_actions.back().pose[1] - 1.5) < 1e-4,
                    "Anim audio: M did not drop one marker at the playhead");
            observed_actions.clear();
            chord(ImGuiKey_M, true);
            require(panel.anim_waveform_open() && audio_ops(dolly::kAnimAudioAddMarker) == 0,
                    "Anim audio: Shift+M did not open the waveform drawer (or sent a marker)");
            // A loaded track with beats, two markers and a Face bar.
            auto track = std::make_shared<dolly::EditorAnimAudioConfig>();
            std::memcpy(track->magic, "DLYAUD01", 8);
            track->sequence = 2;
            track->abi = 1;
            track->flags = dolly::kAnimAudioHasAudio | dolly::kAnimAudioSnapBeats |
                           dolly::kAnimAudioHasFaceBar;
            track->duration_s = 4.0f;
            track->bpm = 120.0f;
            std::snprintf(track->name, sizeof(track->name), "%s", "song.wav");
            track->peak_count = 64;
            for (unsigned i = 0; i < 64; ++i)
                track->peaks[i] = std::uint8_t(40 + (i * 37) % 200);
            track->face_peak_count = 32;
            for (unsigned i = 0; i < 32; ++i)
                track->face_peaks[i] = std::uint8_t(i < 16 ? 0 : 180);
            track->beat_count = 8;
            for (unsigned i = 0; i < 8; ++i)
                track->beats[i] = 0.5f * float(i) + 0.25f;
            track->marker_count = 2;
            track->markers[0].time_s = 1.0f;
            std::snprintf(track->markers[0].label, sizeof(track->markers[0].label), "M1");
            track->markers[1].time_s = 3.0f;
            std::snprintf(track->markers[1].label, sizeof(track->markers[1].label), "Drop");
            dolly::anim_audio_stub = track;
            move(ImVec2(-100, -100));
            settle(30);
            require(panel.anim_audio_drawer_height() == 54.0f,
                    "Anim audio: the drawer did not ease to 36 px waveform + 18 px Face bar");
            require(panel.anim_wave_bars_drawn() > 0 && panel.anim_face_bars_drawn() > 0,
                    "Anim audio: the waveform or Face bar is not painted");
            require(panel.anim_beat_pins_drawn() == 8 && panel.anim_marker_flags_drawn() == 2 &&
                        panel.anim_beat_lines_drawn() > 0,
                    "Anim audio: beat pins, marker flags or snap hairlines are missing");
            const ImVec4 wave = panel.anim_waveform_rect(), face = panel.anim_face_bar_rect();
            require(!empty(wave) && !empty(face) && face.y >= wave.w - .5f &&
                        panel.anim_rect(10).y >= face.w - .5f &&
                        std::abs((face.y - wave.y) - 36.0f * s) <= 1.0f &&
                        std::abs((face.w - face.y) - 16.0f * s) <= 1.0f,  // 18 px slot, 2 px gap
                    "Anim audio: the drawer pushes the lanes out of place");
            capture((std::string("anim_audio_drawer_") + config.tag + "_warp").c_str());
            // The high-resolution DLYWAV01 waveform: one continuous column
            // per physical pixel (no gaps), and DLYAUD01's peaks again once
            // the block goes away.
            {
                const int low_res_columns = panel.anim_wave_bars_drawn();
                require(!panel.anim_wave_hi_res(),
                        "Anim audio: the waveform claims DLYWAV01 bins without the block");
                auto hi = std::make_shared<dolly::EditorAnimWaveConfig>();
                std::memcpy(hi->magic, "DLYWAV01", 8);
                hi->sequence = 2;
                hi->abi = dolly::kEditorAnimWaveAbi;
                hi->flags = dolly::kAnimWaveHasRms;
                hi->bin_count = std::uint32_t(dolly::kAnimWaveBins);
                for (std::size_t i = 0; i < dolly::kAnimWaveBins; ++i) {
                    hi->peaks[i] = std::uint8_t(60 + (i * 53) % 190);
                    hi->rms[i] = std::uint8_t(hi->peaks[i] / 2);
                }
                dolly::anim_wave_stub = hi;
                settle(2);
                const float wave_px = wave.z - wave.x;
                require(panel.anim_wave_hi_res() &&
                            float(panel.anim_wave_bars_drawn()) >= wave_px * .9f,
                        "Anim audio: DLYWAV01 does not paint one continuous column per pixel");
                capture((std::string("anim_audio_wave_hi_") + config.tag + "_warp").c_str());
                dolly::anim_wave_stub.reset();
                settle(2);
                require(!panel.anim_wave_hi_res() && panel.anim_wave_bars_drawn() > 0 &&
                            panel.anim_wave_bars_drawn() >= low_res_columns - 2,
                        "Anim audio: the DLYAUD01 fallback waveform is missing");
            }
            // Marker pins: in the slim strip above the ruler, tips on the
            // ruler at the marker's time, labels beside them.
            const ImVec4 flag = panel.anim_marker_rect(1);
            const ImVec4 ruler_now = panel.anim_rect(9);
            // The ruler as laid out now (the open drawer can add the lane scrollbar).
            auto xr = [&](double time) {
                const float pad = 14.0f * s;
                return (ruler_now.x + pad) +
                       float(time / 4.0) * ((ruler_now.z - ruler_now.x) - 2.0f * pad);
            };
            require(!empty(flag), "Anim audio: the marker pin has no hit rect");
            require(flag.w <= ruler_now.y + .5f && flag.y >= ruler_now.y - 12.0f * s - .5f &&
                        std::abs((flag.x + flag.z) * .5f - xr(3.0)) <= 1.5f &&
                        std::abs((flag.z - flag.x) - 9.0f * s) <= 1.5f,
                    "Anim audio: the marker pin is not a 9 px pin in the strip above the ruler");
            require(panel.anim_marker_labels_drawn() == 2,
                    "Anim audio: the marker labels are not drawn beside their pins");
            // Hovering a pin (even grazing the ruler seam inside the loop bar)
            // never shows the loop cursor or any tooltip; the gold hairline shows.
            const ImVec2 pin_at((flag.x + flag.z) * .5f, (flag.y + flag.w) * .5f);
            for (const float y : {pin_at.y, flag.w + .5f * s}) {
                move(ImVec2(pin_at.x, y));
                frame();
                require(panel.anim_loop_hover() == 0 && panel.anim_marker_hairline(),
                        "Anim audio: a marker pin lost to the loop bar or shows no hairline");
                require(ImGui::GetMouseCursor() != ImGuiMouseCursor_ResizeAll,
                        "Anim audio: the 4-way loop cursor showed on a marker");
                require(!dolly::rail_kit::LastTooltip(nullptr),
                        "Anim audio: a marker pin showed a tooltip");
            }
            if (panel.anim_loop_shown()) {
                move(ImVec2(xr(2.0), ruler_now.y + 2.0f * s));
                frame();
                require(panel.anim_loop_hover() == 3 && !panel.anim_marker_hairline(),
                        "Anim audio: the loop bar away from the markers stopped working");
            }
            // A click without a drag jumps the playhead to the marker.
            move(pin_at);
            frame();
            observed_actions.clear();
            button(0, true);
            button(0, false);
            require(observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline &&
                        observed_actions[0].pose[0] == 1 &&
                        std::abs(observed_actions[0].pose[1] - 3.0) < 1e-4 &&
                        observed_actions[1].action == dolly::EditorAction::SeekReplayTick &&
                        observed_actions[1].value == 3389.0 + 192.0,
                    "Anim audio: a click on a marker pin did not jump the playhead and sync replay");
            // A drag retimes it: one MoveMarker on release, at the dragged time.
            move(pin_at);
            frame();
            observed_actions.clear();
            button(0, true);
            move(ImVec2(xr(3.5), pin_at.y + 3.0f * s));
            move(ImVec2(xr(3.5), pin_at.y + 3.0f * s));
            require(panel.anim_marker_drag_index() == 1 &&
                        std::abs(panel.anim_marker_draft() - 3.5) <= .02 &&
                        panel.anim_loop_hover() == 0 && observed_actions.empty(),
                    "Anim audio: dragging a marker pin does not retime its draft live");
            capture((std::string("anim_audio_marker_drag_") + config.tag + "_warp").c_str());
            button(0, false);
            require(audio_ops(dolly::kAnimAudioMoveMarker) == 1 && observed_actions.size() == 1 &&
                        observed_actions[0].pose[1] == 1.0 &&
                        std::abs(observed_actions[0].pose[2] - 3.5) <= .02 &&
                        observed_actions[0].pose[2] ==
                            std::round(observed_actions[0].pose[2] * 10000.0) / 10000.0,
                    "Anim audio: releasing a marker drag did not send one MoveMarker");
            require(panel.anim_marker_drag_index() == -1,
                    "Anim audio: the marker drag did not end on release");
            settle(70);  // the held drop time lapses (the stub never republishes)
            // Right-click opens the marker menu (nothing deleted yet, no tooltip).
            move(pin_at);
            frame();
            observed_actions.clear();
            button(1, true);
            button(1, false);
            settle(2);
            require(panel.anim_marker_menu_open() && observed_actions.empty(),
                    "Anim audio: right-click on a marker did not open its menu alone");
            capture((std::string("anim_audio_marker_menu_") + config.tag + "_warp").c_str());
            auto click_menu = [&](int item) {
                const ImVec4 r = panel.anim_marker_menu_rect(item);
                require(!empty(r), "Anim audio: a marker menu item is missing");
                move(ImVec2((r.x + r.z) * .5f, (r.y + r.w) * .5f));
                frame();
                button(0, true);
                button(0, false);
                settle(2);
            };
            click_menu(2);
            require(audio_ops(dolly::kAnimAudioRemoveMarker) == 1 &&
                        observed_actions.back().pose[1] == 1.0 && !panel.anim_marker_menu_open(),
                    "Anim audio: Delete marker did not delete marker 1 once");
            // Rename marker...: Enter commits one RenameMarker with the label
            // packed as exact 48-bit chunks.
            move(pin_at);
            frame();
            button(1, true);
            button(1, false);
            settle(2);
            observed_actions.clear();
            click_menu(1);
            require(panel.anim_marker_rename_open(),
                    "Anim audio: Rename marker... did not open the rename popup");
            io.AddInputCharactersUTF8("Chorus \xC2\xB7 B");
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, false);
            settle(2);
            require(audio_ops(dolly::kAnimAudioRenameMarker) == 1 &&
                        !panel.anim_marker_rename_open(),
                    "Anim audio: Enter did not send one RenameMarker");
            {
                const auto& sent = observed_actions.back();
                char decoded[25]{};
                for (unsigned k = 0; k < dolly::kAnimAudioRenameChunks; ++k) {
                    const std::uint64_t chunk = std::uint64_t(sent.pose[2 + k]);
                    require(double(chunk) == sent.pose[2 + k] && chunk < (1ull << 48),
                            "Anim audio: a rename chunk is not an exact 48-bit integer");
                    for (unsigned b = 0; b < 6; ++b)
                        decoded[k * 6 + b] = char((chunk >> (8 * b)) & 0xFF);
                }
                require(sent.pose[1] == 1.0 && std::strcmp(decoded, "Chorus \xC2\xB7 B") == 0,
                        "Anim audio: the renamed label did not round-trip");
            }
            move(ImVec2(-100, -100));
            settle(2);
            // Right-clicking the Music gutter opens the Audio & markers menu.
            const ImVec4 wave_g = panel.anim_waveform_rect();
            move(ImVec2(dock->Pos.x + 60.0f * s, (wave_g.y + wave_g.w) * .5f));
            button(1, true);
            button(1, false);
            settle(2);
            require(panel.anim_audio_menu_open(), "Anim audio: Music gutter RMB did not open its menu");
            capture((std::string("anim_audio_menu_") + config.tag + "_warp").c_str());
            // A click outside closes it again.
            move(ImVec2(dock->Pos.x + 12.0f * s, dock->Pos.y + 12.0f * s));
            button(0, true);
            button(0, false);
            settle(2);
            require(!panel.anim_audio_menu_open(), "Anim audio: a click outside left the Audio menu open");
            // Shift+M again collapses the drawer to no height at all (markers still
            // hold their 10 px strip until cleared, then lanes return to lanes_rest.y).
            move(ImVec2(x_at(3.6), y_at(195.0f) + 64.0f * s));
            settle(2);
            chord(ImGuiKey_M, true);
            move(ImVec2(-100, -100));
            settle(30);
            require(!panel.anim_waveform_open() && panel.anim_audio_drawer_height() == 0.0f &&
                        std::abs(panel.anim_rect(10).y - (lanes_rest.y + 10.0f * s)) <= .5f,
                    "Anim audio: Shift+M did not collapse the drawer (keeping marker strip)");
            dolly::anim_audio_stub.reset();
            sr::anim_clock_stub.time = 2.0;
            observed_actions.clear();
            settle(2);
            require(std::abs(panel.anim_rect(10).y - lanes_rest.y) <= .5f,
                    "Anim audio: clearing markers did not auto-collapse the marker strip");
        }

        // 6zy. Multi-bus Voice clips without a primary Music track: auto-open
        //      drawer, gutter Solo/Mute clicks, horizontal clip drag (op 18),
        //      and Space playback sync (op 9) all work end-to-end.
        {
            auto bus_cfg = std::make_shared<dolly::EditorAnimBusConfig>();
            std::memcpy(bus_cfg->magic, "DLYBUS01", 8);
            bus_cfg->sequence = 2;
            bus_cfg->abi = 1;
            bus_cfg->flags = 0;
            bus_cfg->clip_count = 1;
            bus_cfg->duck_amount_db = -12.0f;
            auto& vc = bus_cfg->clips[0];
            vc.clip_id = 7;
            vc.bus = 0; // Voice
            vc.flags = 0;
            vc.start_s = 1.0f;
            vc.duration_s = 2.0f;
            vc.gain_db = 0.0f;
            std::snprintf(vc.label, sizeof(vc.label), "Abrams 01");
            for (auto& pk : vc.peaks)
                pk = 160;
            dolly::anim_bus_stub = bus_cfg;
            settle(24);
            const ImVec4 vr = panel.anim_voice_rect();
            require(panel.anim_waveform_open() && !empty(vr),
                    "Anim bus: dropping a Voice clip did not auto-open the Voice lane");
            const float vcy = (vr.y + vr.w) * .5f;
            const ImVec4 dock_r = panel.anim_rect(0);

            auto click_pt = [&](ImVec2 pt) {
                move(pt);
                settle(1);
                button(0, true);
                button(0, false);
                settle(1);
            };
            // Gutter Solo (S) and Mute (Speaker) clicks must not be swallowed by ##anim-tracks.
            observed_actions.clear();
            click_pt(ImVec2(dock_r.x + 124.0f * s, vcy));
            require(!observed_actions.empty() &&
                        observed_actions.back().action == dolly::EditorAction::SceneAnimAudio &&
                        observed_actions.back().pose[0] == dolly::kAnimAudioToggleBusSolo &&
                        observed_actions.back().pose[1] == 1.0,
                    "Anim bus: Voice Solo button click was dropped");
            observed_actions.clear();
            click_pt(ImVec2(dock_r.x + 144.0f * s, vcy));
            require(!observed_actions.empty() &&
                        observed_actions.back().action == dolly::EditorAction::SceneAnimAudio &&
                        observed_actions.back().pose[0] == dolly::kAnimAudioToggleBusMute &&
                        observed_actions.back().pose[1] == 1.0,
                    "Anim bus: Voice Mute button click was dropped");

            // Drag Voice clip horizontally to retime (op 18 = kAnimAudioMoveClip).
            observed_actions.clear();
            const ImVec2 clip_pt(x_at(2.0), vcy);
            move(clip_pt);
            settle(2);
            button(0, true);
            for (int step = 1; step <= 4; ++step)
                move(ImVec2(clip_pt.x + 20.0f * step * s, vcy));
            button(0, false);
            settle(2);
            bool moved_clip = false;
            for (const auto& act : observed_actions) {
                if (act.action == dolly::EditorAction::SceneAnimAudio &&
                    act.pose[0] == dolly::kAnimAudioMoveClip && act.pose[1] == 7.0 &&
                    act.pose[2] > 1.25)
                    moved_clip = true;
            }
            require(moved_clip,
                    "Anim bus: dragging a Voice clip did not emit kAnimAudioMoveClip");

            // Space Play with NO primary Music track still syncs op 9 (kAnimAudioPlayback).
            observed_actions.clear();
            io.AddKeyEvent(ImGuiKey_Space, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Space, false);
            frame();
            bool sent_play = false;
            for (const auto& act : observed_actions) {
                if (act.action == dolly::EditorAction::SceneAnimAudio &&
                    act.pose[0] == dolly::kAnimAudioPlayback && act.pose[1] == 1.0)
                    sent_play = true;
            }
            require(sent_play,
                    "Anim bus: Play on a Voice-only timeline did not send kAnimAudioPlayback");
            observed_actions.clear();
            io.AddKeyEvent(ImGuiKey_Space, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Space, false);
            frame();
            bool sent_stop = false;
            for (const auto& act : observed_actions) {
                if (act.action == dolly::EditorAction::SceneAnimAudio &&
                    act.pose[0] == dolly::kAnimAudioPlayback && act.pose[1] == 0.0)
                    sent_stop = true;
            }
            require(sent_stop,
                    "Anim bus: Pause on a Voice-only timeline did not stop kAnimAudioPlayback");

            move(ImVec2(-100, -100));
            dolly::anim_bus_stub.reset();
            panel.set_anim_waveform_open(false);
            settle(30);
            observed_actions.clear();
        }

        // 6zz. An empty timeline (no tracks; camera keys only) still scrubs
        //      0 .. duration, plays, pauses and loops.
        {
            const auto saved_timeline = dolly::anim_timeline_stub;
            const auto saved_clock = sr::anim_clock_stub;
            auto bare = std::make_shared<an::Timeline>();
            bare->sequence = saved_timeline->sequence + 40;
            bare->duration = 10.0f;
            bare->loop = true;
            dolly::anim_timeline_stub = bare;
            sr::anim_clock_stub = {};
            sr::anim_clock_stub.running = true;
            sr::anim_clock_stub.duration = 10.0f;
            sr::anim_clock_stub.loop = true;
            settle(4);
            const ImVec4 bare_ruler = panel.anim_rect(9);
            const double vs = panel.anim_view_start(), ve = panel.anim_view_end();
            require(!empty(bare_ruler) && ve > vs, "Anim dock: an empty timeline has no ruler");
            const double target = vs + (ve - vs) * 0.6;
            const float tx = (bare_ruler.x + 14.0f * s) +
                             float((target - vs) / (ve - vs)) *
                                 ((bare_ruler.z - bare_ruler.x) - 28.0f * s);
            observed_actions.clear();
            const auto bare_sets = sr::anim_scrub_sets;
            move(ImVec2(tx, (bare_ruler.y + bare_ruler.w) * .5f));
            button(0, true);
            require(panel.anim_drag() == 1 && sr::anim_scrub_sets > bare_sets &&
                        std::abs(sr::anim_clock_stub.time - target) < 0.05,
                    "Anim dock: an empty timeline does not scrub");
            button(0, false);
            require(observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline &&
                        observed_actions[0].pose[0] == 1 &&
                        std::abs(observed_actions[0].pose[1] - target) < 0.05 &&
                        observed_actions[1].action == dolly::EditorAction::SeekReplayTick &&
                        std::abs(observed_actions[1].value -
                                 (3389.0 + std::round(observed_actions[0].pose[1] * 64.0))) <= 1.0,
                    "Anim dock: an empty timeline's scrub did not commit its playhead and sync replay");
            require(panel.anim_loop_shown(), "Anim dock: Loop is off on an empty timeline");
            observed_actions.clear();
            io.AddKeyEvent(ImGuiKey_Space, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Space, false);
            frame();
            require(sr::anim_clock_stub.playing && panel.anim_replay_sync_playing(),
                    "Anim dock: Space did not play an empty timeline in sync");
            observed_actions.clear();
            io.AddKeyEvent(ImGuiKey_Space, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Space, false);
            frame();
            require(!sr::anim_clock_stub.playing && !panel.anim_replay_sync_playing() &&
                        observed_actions.size() == 2 &&
                        observed_actions[0].action == dolly::EditorAction::PlayPause &&
                        observed_actions[1].action == dolly::EditorAction::SceneAnimTimeline,
                    "Anim dock: Space did not pause an empty timeline and replay");
            move(ImVec2(-100, -100));
            dolly::anim_timeline_stub = saved_timeline;
            sr::anim_clock_stub = saved_clock;
            settle(4);
            observed_actions.clear();
        }

        // 7. Escape stops the dock's playback; a scrub left open is cleared
        //    with no ImGui context.
        sr::set_anim_playing(true);
        const auto override_clears = sr::anim_override_clears;
        panel.escape_rail_drawers();
        require(sr::anim_override_clears > override_clears && !sr::anim_clock_stub.playing,
                "Anim dock: Escape did not stop the dock's playback");
        move(ImVec2(x_at(0.5), (ruler.y + ruler.w) * .5f));
        button(0, true);
        require(panel.anim_drag() == 1, "Anim dock: a second scrub did not start");
        ImGui::SetCurrentContext(nullptr);
        const auto before_cancel = sr::anim_scrub_clears;
        panel.cancel_sandbox_interaction();
        require(panel.anim_drag() == 0 && sr::anim_scrub_clears > before_cancel,
                "Anim dock: cancelling without a context left the scrub");
        ImGui::SetCurrentContext(ctx);
        button(0, false);
        // 13. Anim Replay Sync pill, Fast Replay live drag, Ruler right-click
        //     Clip In/Out & duration menu, and Stage-mode isolation.
        {
            const auto saved_ws = dolly::demo_workspace_stub;
            const bool saved_stage_flag = snapshot.stage;
            settle(2);
            const ImVec4 sync_pill = panel.anim_replay_sync_rect();
            require(!empty(sync_pill) && panel.anim_replay_sync(),
                    "Anim dock: Replay Sync pill is missing or off by default in Replay mode");
            const ImVec4 r_now = panel.anim_rect(9);
            const double vs = panel.anim_view_start(), ve = panel.anim_view_end();
            auto xr_sync = [&](double t) {
                const float pad = 14.0f * s;
                return (r_now.x + pad) +
                       float((t - vs) / std::max(1e-6, ve - vs)) *
                           ((r_now.z - r_now.x) - 2.0f * pad);
            };
            const float r_mid = (r_now.y + r_now.w) * 0.5f;

            // 13a. Fast Replay seamless live drag streams SeekReplayTick during drag.
            auto ws = std::make_shared<demo_workspace_wire::Snapshot>();
            ws->flags = demo_workspace_wire::kFlagAvailable | demo_workspace_wire::kFlagSeamless |
                        demo_workspace_wire::kFlagHasIn | demo_workspace_wire::kFlagHasOut;
            ws->in_tick = 3389 + 32;
            ws->out_tick = 3389 + 192;
            dolly::demo_workspace_stub = ws;
            settle(2);
            observed_actions.clear();
            move(ImVec2(xr_sync(1.0), r_mid));
            button(0, true);
            for (int f = 0; f < 4; ++f) {
                move(ImVec2(xr_sync(1.0 + 0.4 * (f + 1)), r_mid));
                frame();
            }
            bool saw_live_seek = false;
            for (const auto& ev : observed_actions)
                saw_live_seek |= ev.action == dolly::EditorAction::SeekReplayTick;
            require(saw_live_seek && panel.anim_replay_scrub_settling(),
                    "Anim dock: Fast Replay drag did not stream live SeekReplayTick");
            button(0, false);
            settle(2);

            // 13b. Right-clicking the ruler opens Clip In/Out & timeline length menu.
            move(ImVec2(xr_sync(1.5), r_mid));
            button(1, true);
            button(1, false);
            settle(2);
            ImGuiWindow* rmenu = nullptr;
            for (auto* w : ctx->Windows)
                if (w->Active && std::strstr(w->Name, "##Popup"))
                    rmenu = w;
            require(rmenu != nullptr, "Anim dock: right-clicking the ruler did not open a menu");
            observed_actions.clear();
            ctx->NavNextActivateId = rmenu->GetID("Set Clip Start (In) here");
            settle(3);
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SetLoopIn &&
                        std::abs(observed_actions[0].value - (3389.0 + 96.0)) <= 2.0,
                    "Anim dock: Set Clip Start (In) here did not send SetLoopIn at ruler tick");

            // 13c. Toggling Sync OFF decouples Anim Play and scrubbing from the replay.
            auto click_rect = [&](const ImVec4& rect) {
                move(ImVec2((rect.x + rect.z) * 0.5f, (rect.y + rect.w) * 0.5f));
                button(0, true);
                button(0, false);
                settle(2);
            };
            click_rect(sync_pill);
            require(!panel.anim_replay_sync(), "Anim dock: clicking Sync pill did not toggle off");
            observed_actions.clear();
            move(ImVec2(xr_sync(2.2), r_mid));
            button(0, true);
            move(ImVec2(xr_sync(2.6), r_mid));
            button(0, false);
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline,
                    "Anim dock: scrubbing with Sync off still sent SeekReplayTick");
            observed_actions.clear();
            io.AddKeyEvent(ImGuiKey_Space, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Space, false);
            frame();
            require(sr::anim_clock_stub.playing && !panel.anim_replay_sync_playing() &&
                        observed_actions.empty(),
                    "Anim dock: Play with Sync off sent a replay action");
            io.AddKeyEvent(ImGuiKey_Space, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Space, false);
            frame();
            click_rect(sync_pill);
            require(panel.anim_replay_sync(), "Anim dock: clicking Sync pill did not restore on");

            // 13d. Synced Anim Play keeps Cam A lock & editability while replay runs,
            //      and loops the replay back when Anim wraps around.
            {
                SyntheticViewer sync_viewer;
                sync_viewer.publish(curve_packet(4, camera_revision_stub, 0x12345678abcdef01ULL,
                                                 0, false, 0, 0, false, false, 1.0, 0.0));
                sync_viewer.tick();
                const bool saved_paused = snapshot.paused;
                const std::uint32_t saved_cams = snapshot.camera_count;
                snapshot.camera_count = 4;
                dolly::anim_camera_lock_stub = true;
                sr::anim_clock_stub.time = 1.0;
                settle(2);
                observed_actions.clear();
                io.AddKeyEvent(ImGuiKey_Space, true);
                frame();
                io.AddKeyEvent(ImGuiKey_Space, false);
                frame();
                require(panel.anim_replay_sync_playing() && panel.anim_replay_scrub_settling(),
                        "Anim dock: synced Play did not enter active replay sync state");
                snapshot.paused = false;
                sr::anim_clock_stub.time = 2.5;
                settle(2);
                require(panel.anim_replay_sync_playing() && panel.anim_replay_scrub_settling() &&
                            dolly::anim_camera_lock_stub,
                        "Anim dock: unpaused replay dropped synced Play or Cam A lock");
                observed_actions.clear();
                sr::anim_clock_stub.time = 0.05;
                frame();
                bool saw_loop_seek = false;
                for (const auto& ev : observed_actions)
                    saw_loop_seek |= ev.action == dolly::EditorAction::SeekReplayTick;
                require(saw_loop_seek,
                        "Anim dock: loop wrap during synced Play did not seek replay back");
                observed_actions.clear();
                io.AddKeyEvent(ImGuiKey_Space, true);
                frame();
                io.AddKeyEvent(ImGuiKey_Space, false);
                frame();
                require(!panel.anim_replay_sync_playing() && !sr::anim_clock_stub.playing &&
                            !observed_actions.empty() &&
                            observed_actions[0].action == dolly::EditorAction::PlayPause,
                        "Anim dock: Space did not pause synced replay playback");

                // 13d-bis. Realistic Python worker handoff: state.busy flips true while
                //          PlayPause runs, then clears as replay unpauses. Anim must stay
                //          synced so a second Space pauses it cleanly.
                snapshot.paused = true;
                snapshot.busy = false;
                sr::anim_clock_stub.time = 1.2;
                settle(2);
                observed_actions.clear();
                io.AddKeyEvent(ImGuiKey_Space, true);
                frame();
                io.AddKeyEvent(ImGuiKey_Space, false);
                frame();
                require(panel.anim_replay_sync_playing() && sr::anim_clock_stub.playing,
                        "Anim dock: Space did not start synced play before worker busy");
                snapshot.busy = true;
                settle(3);
                require(panel.anim_replay_sync_playing() && sr::anim_clock_stub.playing,
                        "Anim dock: worker busy during PlayPause aborted synced Anim playback");
                snapshot.busy = false;
                snapshot.paused = false;
                settle(2);
                require(panel.anim_replay_sync_playing() && sr::anim_clock_stub.playing,
                        "Anim dock: synced playback dropped after replay unpaused");
                observed_actions.clear();
                io.AddKeyEvent(ImGuiKey_Space, true);
                frame();
                io.AddKeyEvent(ImGuiKey_Space, false);
                frame();
                require(!panel.anim_replay_sync_playing() && !sr::anim_clock_stub.playing &&
                            !observed_actions.empty() &&
                            observed_actions[0].action == dolly::EditorAction::PlayPause,
                        "Anim dock: second Space after busy handoff did not pause replay");

                // Standalone running replay (e.g., entered Anim while replay was playing)
                // still pauses on Space instead of disabling the transport.
                snapshot.paused = false;
                sr::anim_clock_stub.playing = false;
                settle(2);
                observed_actions.clear();
                io.AddKeyEvent(ImGuiKey_Space, true);
                frame();
                io.AddKeyEvent(ImGuiKey_Space, false);
                frame();
                require(observed_actions.size() == 1 &&
                            observed_actions[0].action == dolly::EditorAction::PlayPause,
                        "Anim dock: Space did not pause an already-running replay");

                // Active cinematic stops cleanly on Space from Anim.
                snapshot.playing = true;
                settle(2);
                observed_actions.clear();
                io.AddKeyEvent(ImGuiKey_Space, true);
                frame();
                io.AddKeyEvent(ImGuiKey_Space, false);
                frame();
                require(observed_actions.size() == 1 &&
                            observed_actions[0].action == dolly::EditorAction::Stop,
                        "Anim dock: Space did not stop an active cinematic");
                snapshot.playing = false;
                snapshot.paused = saved_paused;
                snapshot.camera_count = saved_cams;
                dolly::anim_camera_lock_stub = false;
                sync_viewer.close();
                settle(2);
            }

            // 13e. Stage mode hides Sync pill and never emits SeekReplayTick or PlayPause.
            snapshot.stage = true;
            settle(2);
            require(empty(panel.anim_replay_sync_rect()),
                    "Anim dock: Replay Sync pill still showed in Stage mode");
            observed_actions.clear();
            move(ImVec2(xr_sync(1.8), r_mid));
            button(0, true);
            button(0, false);
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline,
                    "Anim dock: Stage scrub emitted SeekReplayTick");

            snapshot.stage = saved_stage_flag;
            dolly::demo_workspace_stub = saved_ws;
            settle(2);
        }
        // Back to Replay: the 188 px dock returns.
        activate("Replay");
        require(panel.timeline_mode() == 0, "Anim dock: Replay did not return");
        // 14. Consistent Spacebar transport across Replay, Campaths drawer, and Curves Speed,
        //     without stealing Space during Flight.
        {
            auto tap_space = [&] {
                io.AddKeyEvent(ImGuiKey_Space, true);
                frame();
                io.AddKeyEvent(ImGuiKey_Space, false);
                frame();
            };
            const bool saved_paused_14 = snapshot.paused;
            const bool saved_playing_14 = snapshot.playing;
            const std::uint32_t saved_cams_14 = snapshot.camera_count;
            const auto saved_owner_14 = snapshot.owner;
            const auto saved_cine_14 = dolly::cinematic_status_stub;

            // Replay tab: Space toggles replay Play/Pause.
            snapshot.paused = true;
            snapshot.playing = false;
            settle(2);
            observed_actions.clear();
            tap_space();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::PlayPause,
                    "Replay tab: Space did not toggle replay Play/Pause");

            // Campaths side drawer open on Replay bar: Space still toggles replay Play/Pause.
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabCampaths, false);
            settle(2);
            observed_actions.clear();
            tap_space();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::PlayPause,
                    "Campaths drawer: Space did not toggle replay Play/Pause");

            // Active cinematic in Replay/Campaths: Space stops cinematic.
            snapshot.playing = true;
            settle(2);
            observed_actions.clear();
            tap_space();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::Stop,
                    "Replay/Campaths: Space did not stop active cinematic");
            snapshot.playing = false;

            // Flight mode: Space must belong to Move Up and never emit PlayPause.
            snapshot.owner = dolly::EditorOwner::Flight;
            settle(2);
            observed_actions.clear();
            tap_space();
            require(observed_actions.empty(),
                    "Replay/Campaths: Space fired while in Flight mode");
            snapshot.owner = saved_owner_14;
            panel.escape_rail_drawers();
            settle(2);

            // Curves -> Speed view: Space prepares & plays cinematic and stops it cleanly.
            SyntheticViewer speed_viewer;
            speed_viewer.publish(curve_packet(4, camera_revision_stub, 0x12345678abcdef02ULL,
                                              0, false, 0, 0, false, false, 1.0, 0.0));
            speed_viewer.tick();
            snapshot.camera_count = 4;
            snapshot.paused = true;
            snapshot.playing = false;
            panel.set_dock_mode(2);
            settle(3);
            activate("Speed");
            settle(2);
            observed_actions.clear();
            tap_space();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::PrepareCinematic,
                    "Curves Speed: Space did not prepare cinematic");
            dolly::cinematic_status_stub = {};
            dolly::cinematic_status_stub.token = std::uint32_t(observed_actions[0].value);
            dolly::cinematic_status_stub.revision = camera_revision_stub;
            dolly::cinematic_status_stub.state = 2;
            observed_actions.clear();
            frame();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::PlayPath,
                    "Curves Speed: prepared cinematic did not start PlayPath");
            snapshot.playing = true;
            settle(2);
            observed_actions.clear();
            tap_space();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::Stop,
                    "Curves Speed: Space did not stop active cinematic");

            snapshot.paused = saved_paused_14;
            snapshot.playing = saved_playing_14;
            snapshot.camera_count = saved_cams_14;
            snapshot.owner = saved_owner_14;
            dolly::cinematic_status_stub = saved_cine_14;
            speed_viewer.close();
            panel.set_dock_mode(0);
            settle(3);
        }
        // Scene viewport: Ctrl+C remembers the selected object, Ctrl+V pastes
        // a duplicate of it beside the original (one SceneSandboxDuplicate).
        {
            move(ImVec2(config.size.x * .5f, config.size.y * .35f));
            settle(2);
            auto chord = [&](ImGuiKey key) {
                io.AddKeyEvent(ImGuiMod_Ctrl, true);
                io.AddKeyEvent(key, true);
                frame();
                io.AddKeyEvent(key, false);
                io.AddKeyEvent(ImGuiMod_Ctrl, false);
                frame();
            };
            observed_actions.clear();
            chord(ImGuiKey_C);
            require(observed_actions.empty() && panel.scene_clipboard_uid() == 2,
                    "Scene: Ctrl+C did not copy the selected object");
            chord(ImGuiKey_V);
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SceneSandboxDuplicate &&
                        observed_actions[0].value == 1,
                    "Scene: Ctrl+V did not paste one duplicate of the copied object");
            observed_actions.clear();
            move(ImVec2(-100, -100));
        }

        if (device) {
            reinterpret_cast<ID3D11ShaderResourceView*>(background)->Release();
            dolly::rail_kit::SetHelpCardArt(0, 0);
            help_backdrop->Release();
            help_emblem->Release();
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
        sr::clip_catalog_stub = saved_catalog;
        dolly::anim_timeline_stub.reset();
        sr::anim_clock_stub = {};
        std::printf("Anim dock %s: 4 mode pills clear of Play cinematic and the Curves groups, "
                    "one-row toolbar with Blend, Option A crossfades and hover-only trims, "
                    "scrub, diamond select / retime, clip drag, + Key Pose, Delete, Delete / "
                    "Backspace over a Scene selection, vertical lane scrollbar and NLE wheel, "
                    "Duplicate after, Browse clips + Chain, Camera lane lock / diamonds / "
                    "retime / view / delete / capture-here and Escape passed.\n",
                    config.tag);
    }
}
