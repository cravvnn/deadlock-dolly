#pragma once
#include "dolly_optical_dof_wire.hpp"
// Kara's Replay / Stage dual-layout overlay regressions, motion checks & WARP DX11
// captures (docs/collab/KARA_OVERLAY_SPEC.md & docs/collab/KARA_MOTION_GUIDE.md).
static void kara_overlay_spec_regressions(const char* output) {
    namespace ss = dolly::scene_sandbox;
    namespace sr = dolly::scene_sandbox_runtime;
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_actions = observed_actions;
    auto saved_stub = std::make_unique<dolly::SceneSandboxConfig>(dolly::scene_sandbox_stub);
    const auto saved_info = sr::rig_info_stub;
    const auto saved_poses = dolly::rig_pose_stub;
    const auto saved_audio = dolly::anim_audio_stub;
    const auto saved_bus = dolly::anim_bus_stub;
    const auto saved_layers = dolly::editor_anim_layers_snapshot();
    const auto saved_dense = dolly::editor_dense_anim_snapshot();
    const auto saved_phys_shake = dolly::editor_phys_shake_config();
    const auto saved_pov_smooth = dolly::editor_pov_smooth_config();
    const auto saved_proj_v2 = dolly::editor_proj_follow_v2_config();
    const auto saved_map_edit = dolly::editor_map_edit_snapshot();
    const auto saved_actor_look = dolly::editor_actor_look_snapshot();
    const auto saved_dxr_sun = dolly::editor_dxr_sun_snapshot();
    const auto saved_fx = dolly::fx_filter_stub;
    const auto saved_ws = dolly::demo_workspace_stub;
    const auto saved_ev_hook = dolly::preview_replay_events_hook;
    const auto saved_lite_hook = dolly::preview_lite_info_hook;
    const auto saved_ros_hook = dolly::preview_roster_hook;
    SetEnvironmentVariableA("DOLLY_UI_LAYOUT_FILE", "none");

    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    io.DeltaTime = 1.f / 60.f;
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    dolly::OverlayPanel panel;
    panel.style_panel();
    panel.initialize_layout();
    panel.load_panel_fonts(1.0f);
    io.Fonts->Build();

    populate_kara_sample_data(false);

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
        draw_preview_3d_backdrop(snapshot, io.DisplaySize, true);
        panel.draw_sandbox_scene(snapshot);
        panel.draw_rail(snapshot, background);
        panel.draw_camera_pip(snapshot);
        if (panel.native_killfeed_visible(snapshot))
            panel.draw_native_killfeed(snapshot);
        ImGui::Render();
    };
    auto settle = [&](int count = 60) {
        for (int i = 0; i < count; ++i)
            frame();
    };
    auto find_tab = [&](unsigned tab) -> ImGuiWindow* {
        char name[32];
        std::snprintf(name, sizeof(name), "##rail-tab%u", tab);
        return ImGui::FindWindowByName(name);
    };
    auto click_tab = [&](unsigned tab) {
        auto* w = find_tab(tab);
        require(w != nullptr, "Kara overlay: expected rail tab window missing");
        ctx->NavNextActivateId = w->GetID("##rail-button");
        frame();
    };
    auto rect_w = [](const ImVec4& r) { return r.z - r.x; };
    auto rect_h = [](const ImVec4& r) { return r.w - r.y; };
    auto non_empty = [](const ImVec4& r) { return r.z > r.x + 1.f && r.w > r.y + 1.f; };

    if (output) {
        D3D_FEATURE_LEVEL level{};
        require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                            D3D11_SDK_VERSION, &device, &level, &context)),
                "Kara preview WARP device failed");
        require(ImGui_ImplDX11_Init(device, context), "Kara preview DX11 init failed");
        ImGui_ImplDX11_NewFrame();
        background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(device));
        desc.Width = 1920;
        desc.Height = 1080;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)) &&
                    SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
                "Kara preview target failed");
        std::error_code ec;
        std::filesystem::create_directories(output, ec);
    }

    auto capture = [&](const char* name) {
        if (!device || !output)
            return;
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        draw_preview_3d_backdrop(snapshot, io.DisplaySize, true);
        panel.draw_sandbox_scene(snapshot);
        panel.draw_rail(snapshot, background);
        panel.draw_camera_pip(snapshot);
        if (panel.native_killfeed_visible(snapshot))
            panel.draw_native_killfeed(snapshot);
        ImGui::Render();
        const float clear[] = {.08f, .09f, .11f, 1.f};
        context->ClearRenderTargetView(view, clear);
        context->OMSetRenderTargets(1, &view, nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        D3D11_TEXTURE2D_DESC staging = desc;
        staging.BindFlags = 0;
        staging.Usage = D3D11_USAGE_STAGING;
        staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* readback = nullptr;
        require(SUCCEEDED(device->CreateTexture2D(&staging, nullptr, &readback)),
                "Kara preview readback failed");
        context->CopyResource(readback, target);
        D3D11_MAPPED_SUBRESOURCE pixels{};
        require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &pixels)),
                "Kara preview map failed");
        const auto path = std::filesystem::path(output) / (std::string(name) + ".ppm");
        std::ofstream file(path, std::ios::binary);
        file << "P6\n" << desc.Width << " " << desc.Height << "\n255\n";
        for (unsigned y = 0; y < desc.Height; ++y)
            for (unsigned x = 0; x < desc.Width; ++x)
                file.write(static_cast<const char*>(pixels.pData) + y * pixels.RowPitch + x * 4,
                           3);
        context->Unmap(readback, 0);
        readback->Release();
    };

    io.AddMousePosEvent(-100, -100);
    settle(20);

    // ---- Section 1 & 4: Replay layout (Weather + Map on Replay rail; FX stays in Stage + Replay Look) ----
    require(panel.rail_mode() == 0, "Kara overlay: Replay session should start in Replay layout");
    {
        const unsigned left_tabs[] = {0, 1, 2, 3, 11, 15, 5};
        const unsigned right_tabs[] = {12, 14, 4};
        for (int i = 0; i < 7; ++i) {
            const ImVec4 r = panel.rail_drawer_rect(left_tabs[i]);
            require(non_empty(r) && std::abs(rect_w(r) - 65.f) <= 1.5f &&
                        std::abs(rect_h(r) - 65.f) <= 1.5f && std::abs(r.y) <= 1.f,
                    "Kara Replay: top-left button missing or wrong size");
        }
        require(panel.rail_drawer_rect(5).x < 560.f,
                "Kara Replay: Campaths did not move to the top-left rail");
        for (int i = 0; i < 3; ++i) {
            const ImVec4 r = panel.rail_drawer_rect(right_tabs[i]);
            require(non_empty(r) && std::abs(rect_w(r) - 65.f) <= 1.5f &&
                        std::abs(rect_h(r) - 65.f) <= 1.5f && std::abs(r.y) <= 1.f,
                    "Kara Replay: top-right button missing or wrong size");
        }
        // FX (8) does NOT appear as a top-rail pill in Replay (Live FX filter lives inside Look).
        require(!non_empty(panel.rail_drawer_rect(8)),
                "Kara Replay: FX button leaked into Replay layout");
    }
    capture("01_replay_layout");

    // ---- Section 5 + v2 compact collapsed defaults + Checkbox Rim Contrast (>= 3:1) in Look drawer (tab 3) ----
    click_tab(3);
    settle(60);
    {
        const ImVec4 r_compact = panel.rail_drawer_rect(3);
        require(rect_w(r_compact) > 700.f && rect_h(r_compact) > 120.f && rect_h(r_compact) < 520.f,
                "Kara v2 defaults: Look drawer did not open compactly collapsed on first download");
        require(panel.kara_section_is_collapsed(6, 0) && panel.kara_section_is_collapsed(10, 0) &&
                    panel.kara_section_is_collapsed(29, 0),
                "Kara v2 defaults: Look multi-sections should start collapsed");
        require(!panel.kara_section_is_collapsed(19, 1) && !panel.kara_section_is_collapsed(20, 0) &&
                    !panel.kara_section_is_collapsed(37, 1),
                "Kara v2 defaults: LibraryAssets, WeatherMain, and SettingsGizmos should stay open");
        capture("02a_replay_look_collapsed");

        panel.kara_section_expand_all(0);
        settle(45);
        const ImVec4 r = panel.rail_drawer_rect(3);
        require(rect_w(r) > 700.f && rect_h(r) > 180.f,
                "Kara Section 5: Look drawer did not open in Replay");
        auto* w = find_tab(3);
        require(w != nullptr, "Kara Section 5: Look window missing");
        // Verify unchecked checkbox rim (#666972 -> R=102, G=105, B=114) is emitted.
        bool found_rim = false;
        for (const auto& v : w->DrawList->VtxBuffer) {
            const unsigned cr = (v.col >> IM_COL32_R_SHIFT) & 255u;
            const unsigned cg = (v.col >> IM_COL32_G_SHIFT) & 255u;
            const unsigned cb = (v.col >> IM_COL32_B_SHIFT) & 255u;
            if (cr >= 98 && cr <= 106 && cg >= 101 && cg <= 109 && cb >= 110 && cb <= 118)
                found_rim = true;
        }
        require(found_rim, "Kara Checkbox rim: >= 3:1 contrast rim (#666972) not drawn");
    }
    capture("02_replay_look_open");
    panel.kara_section_reset(-1);

    // ---- Section 1 & 3 + Motion strip: Replay -> Stage mode switch ----
    click_tab(12);
    require(panel.rail_mode() == 0,
            "Kara Section 1: mode switched before closing the open Settings drawer");
    // Capture 6 evenly spaced frames across the Replay -> Stage switch.
    for (int f = 0; f < 90; ++f) {
        if (f == 4 || f == 16 || f == 30 || f == 44 || f == 58 || f == 78) {
            char nm[64];
            std::snprintf(nm, sizeof(nm), "strip_mode_%02d", f);
            capture(nm);
        }
        frame();
    }
    settle(40);
    require(panel.rail_mode() == 1,
            "Kara Section 1: clicking Stage button did not transition to Stage layout");
    {
        // Stage left edge has 5 buttons: Scene (6), Library (10), Weather (11), FX (8), Rig (7).
        // Stage right edge has 4 buttons: Camera (13), Viewport (14), Map (15), Export (4).
        const unsigned stage_left[] = {6, 10, 11, 8, 7};
        const unsigned stage_right[] = {13, 14, 15, 4};
        for (int i = 0; i < 5; ++i) {
            const ImVec4 r = panel.rail_drawer_rect(stage_left[i]);
            require(non_empty(r) && std::abs(r.x) <= 1.f &&
                        std::abs(rect_w(r) - 65.f) <= 1.5f &&
                        std::abs(rect_h(r) - 65.f) <= 1.5f,
                    "Kara Stage: 5-button left edge missing button or wrong size");
            if (i > 0) {
                const ImVec4 prev = panel.rail_drawer_rect(stage_left[i - 1]);
                require(std::abs(r.y - (prev.w + 5.f)) <= 1.5f,
                        "Kara Stage: left-edge buttons do not have 5 px gaps");
            }
        }
        for (int i = 0; i < 4; ++i) {
            const ImVec4 r = panel.rail_drawer_rect(stage_right[i]);
            require(non_empty(r) && std::abs(r.z - 1920.f) <= 1.5f &&
                        std::abs(rect_w(r) - 65.f) <= 1.5f &&
                        std::abs(rect_h(r) - 65.f) <= 1.5f,
                    "Kara Stage: right-edge button missing or wrong size");
        }
    }
    capture("03_stage_layout");

    // ---- Stage FX drawer (wide two-column card) + 5-button Section 2 fit ----
    {
        click_tab(8);
        for (int f = 0; f < 36; ++f) {
            if (f == 1 || f == 6 || f == 12 || f == 20 || f == 32) {
                char nm[64];
                std::snprintf(nm, sizeof(nm), "strip_fx_open_%02d", f);
                capture(nm);
            }
            frame();
        }
        settle(30);
        const ImVec4 fx_r = panel.rail_drawer_rect(8);
        require(rect_w(fx_r) > 700.f,
                "Kara Stage FX: FX side drawer did not open as a wide two-column card");
        // Kara final prototype (Stage edge-solo): opening a left-edge drawer recedes
        // the sibling buttons off-edge while keeping the chosen drawer cleanly on screen.
        require(fx_r.x >= -1.f && fx_r.y >= 8.f && fx_r.w <= 1080.f,
                "Kara Stage FX: opened drawer left the viewport");
        capture("04_stage_fx_open");
        click_tab(8);
        for (int f = 0; f < 36; ++f) {
            if (f == 4 || f == 12 || f == 24) {
                char nm[64];
                std::snprintf(nm, sizeof(nm), "strip_fx_close_%02d", f);
                capture(nm);
            }
            frame();
        }
        settle(30);
    }

    // ---- Stage Scene drawer with 5 buttons on left edge + Section 6 zero overshoot ----
    {
        click_tab(6);
        float prev_w = 65.f, prev_h = 65.f;
        for (int step = 0; step < 50; ++step) {
            frame();
            const ImVec4 sc = panel.rail_drawer_rect(6);
            const float w = rect_w(sc), h = rect_h(sc);
            if (step == 0)
                require(w < 180.f, "Kara Section 6: side drawer jumped on first frame");
            require(w >= prev_w - 1.5f && h >= prev_h - 1.5f,
                    "Kara Section 6: side drawer overshot while opening");
            prev_w = w;
            prev_h = h;
        }
        const ImVec4 sc_open = panel.rail_drawer_rect(6);
        require(rect_w(sc_open) > 400.f && sc_open.y >= 8.f && sc_open.w <= 1080.f,
                "Kara Stage Scene: opened Scene drawer left the viewport");
        capture("05_stage_scene_open_5btn");
        click_tab(6);
        settle(50);
    }

    // ---- Section 7 + A5 (contact push, half-pitch hop, cross-edge drag, INI migration) ----
    {
        // 1. Verify A5 contact push before half-pitch hop: drag Scene (6) down 18 px
        // (gap shrinks below 2 px -> Library (10) yields downward BEFORE swapping!).
        const ImVec4 sc0 = panel.rail_drawer_rect(6);
        const ImVec4 lib0 = panel.rail_drawer_rect(10);
        io.AddMousePosEvent((sc0.x + sc0.z) * .5f, (sc0.y + sc0.w) * .5f);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        for (int step = 1; step <= 6; ++step) {
            io.AddMousePosEvent((sc0.x + sc0.z) * .5f,
                                (sc0.y + sc0.w) * .5f + float(step) * 3.5f);
            frame();
        }
        require(panel.rail_drag_active(), "Kara Section 7: drag did not activate");
        const ImVec4 lib_pushed = panel.rail_drawer_rect(10);
        require(lib_pushed.y > lib0.y + 1.5f,
                "Kara A5: neighbour did not give on contact before hop");
        capture("strip_drag_01_push");

        // Continue past half pitch (35 px) -> swaps with Library (10).
        for (int step = 7; step <= 14; ++step) {
            io.AddMousePosEvent((sc0.x + sc0.z) * .5f,
                                (sc0.y + sc0.w) * .5f + float(step) * 3.5f);
            frame();
        }
        capture("strip_drag_02_hop");
        require(panel.rail_stage_left()[0] == 10 && panel.rail_stage_left()[1] == 6,
                "Kara A5: half-pitch hop did not swap Scene and Library");

        // Now drag Scene across to the RIGHT edge (Section 7 cross-edge transfer!).
        io.AddMousePosEvent(1650.f, (sc0.y + sc0.w) * .5f + 50.f);
        frame();
        frame();
        capture("strip_drag_03_cross");
        io.AddMouseButtonEvent(0, false);
        settle(45);
        require(panel.rail_stage_left().size() == 4 && panel.rail_stage_right().size() == 5,
                "Kara Section 7: dragging Scene across screen did not move it to Stage right edge");
        capture("06_stage_cross_edge_reordered");

        // Verify cross-edge Scene drawer opens cleanly on the right edge!
        io.AddMousePosEvent(-100, -100);
        click_tab(6); // Scene is now on the right edge!
        settle(50);
        {
            const ImVec4 sr = panel.rail_drawer_rect(6);
            require(rect_w(sr) > 400.f && sr.z <= 1921.f && sr.y >= 8.f && sr.w <= 1080.f,
                    "Kara Section 2: cross-edge Scene drawer broke right-edge fit");
        }
        click_tab(6);
        settle(50);

        // Verify cross-edge INI persistence + legacy 7-button Stage migration (adds FX 8 after Weather 11).
        std::size_t ini_len = 0;
        const char* ini_raw = ImGui::SaveIniSettingsToMemory(&ini_len);
        const std::string saved_ini(ini_raw, ini_len);
        auto* ctx2 = ImGui::CreateContext();
        ImGui::SetCurrentContext(ctx2);
        ImGui::GetIO().IniFilename = nullptr;
        auto reloaded = std::make_unique<dolly::OverlayPanel>();
        reloaded->style_panel();
        reloaded->initialize_layout();
        ImGui::LoadIniSettingsFromMemory(saved_ini.data(), saved_ini.size());
        require(reloaded->rail_stage_left().size() == 4 && reloaded->rail_stage_right().size() == 5,
                "Kara Section 7: cross-edge Stage arrangement did not persist via INI");
        // Legacy 4-left / 3-right save migration: inserts FX (8) right after Weather (11)
        // and Map (15) right before Export (4).
        ImGui::LoadIniSettingsFromMemory(
            "[DollyUI][RailLayout]\nStageLeft=6,10,11,7\nStageRight=13,14,4\n");
        require(reloaded->rail_stage_left().size() == 5 && reloaded->rail_stage_left()[2] == 11 &&
                    reloaded->rail_stage_left()[3] == 8 && reloaded->rail_stage_left()[4] == 7 &&
                    reloaded->rail_stage_right().size() == 4 &&
                    reloaded->rail_stage_right()[2] == 15 && reloaded->rail_stage_right()[3] == 4,
                "Kara FX+Map migration: legacy Stage INI did not insert FX and Map cleanly");
        reloaded.reset();
        ImGui::DestroyContext(ctx2);
        ImGui::SetCurrentContext(ctx);
    }

    // ---- Verify Anim <-> Replay coupled rail mode animation & Stage View Tools ----
    {
        // Starting in Stage (rail_mode == 1), Stage View Tools windows must exist even with Weather open!
        click_tab(11);
        settle(45);
        auto* vt = ImGui::FindWindowByName("##kara-vtools-win");
        auto* vn = ImGui::FindWindowByName("##kara-vnav-win");
        auto* vb = ImGui::FindWindowByName("##kara-vball-win");
        require(vt && vt->Active && vn && vn->Active && vb && vb->Active,
                "Kara Stage View Tools: #vtools/#vnav/#ball disappeared when Weather drawer opened");
        click_tab(11);
        settle(45);

        // Coupled Anim <-> Replay rail mode animation: switching dock to Replay animates back to rail_mode 0,
        // and switching dock to Anim animates smoothly to rail_mode 1.
        snapshot.stage = false;
        panel.set_dock_mode(0);
        settle(90);
        require(panel.rail_mode() == 0,
                "Kara Anim -> Replay: switching dock to Replay did not animate back to Replay rail layout");
        panel.set_dock_mode(3);
        settle(90);
        require(panel.rail_mode() == 1,
                "Kara Replay -> Anim: switching dock to Anim did not animate to Stage rail layout");
    }

    // ---- Kara 0.9.0-beta handoff regressions (#1, #4, #16, #24-#27) ----
    {
        // #1: Windows DPI scaling matches the browser prototype on 16:10 hi-DPI screens
        // (2560x1600 @ 150% DPI -> 1.5x instead of 1.333x) while keeping 4K / 1080p safe.
        require(std::abs(dolly::rail_layout_scale(ImVec2(2560, 1600), 1.5f) - 1.5f) < 1e-4f,
                "Kara #1: 2560x1600 @ 150% DPI did not scale to 1.5x");
        const float s_1080_150 = dolly::rail_layout_scale(ImVec2(1920, 1080), 1.5f);
        require(s_1080_150 > 1.30f && s_1080_150 <= 1.33f,
                "Kara #1: 1920x1080 @ 150% DPI was not clamped cleanly to vertical fit");
        require(std::abs(dolly::rail_layout_scale(ImVec2(3840, 2160), 1.5f) - 2.0f) < 1e-4f,
                "Kara #1: 4K @ 150% DPI shrank below 2.0x");
        require(std::abs(dolly::rail_layout_scale(ImVec2(2560, 1440), 1.0f) - 2560.f / 1920.f) <
                    1e-4f,
                "Kara #1: 1440p @ 100% DPI changed unexpectedly");

        // #4: Stage mode keeps all three mode pills (Replay | Curves | Anim) in order.
        snapshot.stage = true;
        settle(12);
        const ImVec4 rp = panel.dock_mode_rect(0);
        const ImVec4 cp = panel.dock_mode_rect(2);
        const ImVec4 ap = panel.dock_mode_rect(3);
        require(rect_w(rp) > 40.f && rect_w(cp) > 40.f && rect_w(ap) > 40.f && rp.z < cp.x &&
                    cp.z < ap.x,
                "Kara #4: Stage mode did not keep Replay | Curves | Anim tabs in order");

        // #16: Tab-filtered Customise panel exposes Anim parts on Anim tab and toggles them live.
        auto* tab_w = ImGui::FindWindowByName("##kara-bar-tab");
        require(tab_w != nullptr, "Kara #16: top tab window missing");
        ctx->NavNextActivateId = tab_w->GetID("##tab-customise");
        frame();
        settle(6);
        auto* cust_w = ImGui::FindWindowByName("##kara-customise-panel");
        require(cust_w != nullptr && cust_w->Active,
                "Kara #16: clicking Customise in top bar did not open Customise panel");
        const ImVec4 trails_before = panel.anim_rect(28);
        require(rect_w(trails_before) > 10.f,
                "Kara #16: Anim Overlays (Trails) missing before Customise toggle");
        // Toggle View overlays (kPartAnimOverlays = 27) off then back on via Customise.
        ctx->NavNextActivateId = cust_w->GetID("##custom-part-27");
        frame();
        settle(4);
        require(rect_w(panel.anim_rect(28)) <= 0.5f,
                "Kara #16: toggling View overlays in Anim Customise did not hide Trails");
        ctx->NavNextActivateId = cust_w->GetID("##custom-part-27");
        frame();
        settle(4);
        require(rect_w(panel.anim_rect(28)) > 10.f,
                "Kara #16: toggling View overlays back on did not restore Trails");
        // Close Customise cleanly.
        ctx->NavNextActivateId = cust_w->GetID("##kara-custom-close");
        frame();
        settle(6);

        // #24/#25/#26: Collapsing #bar keeps all tabs + Outliner + Customise and lets the
        // collapsed #tab drag all the way to the right screen edge without sticky center-snap.
        ctx->NavNextActivateId = tab_w->GetID("##kara-bar-fold");
        frame();
        settle(45);
        tab_w = ImGui::FindWindowByName("##kara-bar-tab");
        require(tab_w != nullptr && tab_w->Active,
                "Kara #24: collapsing #bar hid the top tab strip");
        require(rect_w(panel.dock_mode_rect(0)) > 40.f && rect_w(panel.dock_mode_rect(2)) > 40.f &&
                    rect_w(panel.dock_mode_rect(3)) > 40.f,
                "Kara #24: collapsed #bar.low dropped mode pills");
        const float pre_drag_right = tab_w->Pos.x + tab_w->Size.x;
        // Drag from unused gap beside the fold chevron (or top-right inside tab bar background).
        const ImVec2 grab(tab_w->Pos.x + tab_w->Size.x - 42.f, tab_w->Pos.y + 4.f);
        io.AddMousePosEvent(grab.x, grab.y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        for (int step = 1; step <= 12; ++step) {
            io.AddMousePosEvent(grab.x + float(step) * 55.f, grab.y);
            frame();
        }
        io.AddMouseButtonEvent(0, false);
        settle(4);
        tab_w = ImGui::FindWindowByName("##kara-bar-tab");
        require(tab_w != nullptr && (tab_w->Pos.x + tab_w->Size.x) > pre_drag_right + 300.f &&
                    (tab_w->Pos.x + tab_w->Size.x) <= 1920.f,
                "Kara #25: collapsed #bar.low could not drag cleanly to the right screen edge");
        // Uncollapse and reset bar position via double-click / Customise Reset.
        io.AddMousePosEvent(-100.f, -100.f);
        ctx->NavNextActivateId = tab_w->GetID("##kara-bar-fold");
        frame();
        settle(45);
        tab_w = ImGui::FindWindowByName("##kara-bar-tab");
        ctx->NavNextActivateId = tab_w->GetID("##tab-customise");
        frame();
        settle(6);
        if (auto* cw2 = ImGui::FindWindowByName("##kara-customise-panel")) {
            ctx->NavNextActivateId = cw2->GetID("##kara-custom-reset");
            frame();
            settle(4);
            ctx->NavNextActivateId = cw2->GetID("##kara-custom-close");
            frame();
            settle(6);
        }

        // #27: FX drawer opens at 810 px width with real Stage FX browser + Live FX filter.
        click_tab(8);
        settle(55);
        const ImVec4 fx_r = panel.rail_drawer_rect(8);
        require(rect_w(fx_r) > 750.f,
                "Kara #27: FX drawer did not widen to 810 px for Stage FX browser + Live FX filter");
        click_tab(8);
        settle(55);

        // #28: Weather Preset JoinedStepper dropdown opens its popup cleanly on click.
        auto find_open_popup = [&]() -> ImGuiWindow* {
            for (auto* w : ctx->Windows)
                if (w && w->Active && (w->Flags & ImGuiWindowFlags_Popup))
                    return w;
            return nullptr;
        };
        {
            std::vector<unsigned char> wx_map(dolly::kMappingBytes);
            const auto wx_wire = dolly::weather::encode(
                dolly::weather::preset_settings(dolly::weather::Preset::Off), 2u, "dl_midtown", 0);
            std::memcpy(wx_map.data() + dolly::weather::kWireOffset, &wx_wire, sizeof(wx_wire));
            dolly::weather_runtime::poll_editor_block(wx_map.data());
        }
        click_tab(11);
        settle(55);
        {
            ImGuiWindow* wx_w = nullptr;
            for (auto* w : ctx->Windows)
                if (w && w->Active && std::strstr(w->Name, "##drawer-scroll"))
                    wx_w = w;
            if (!wx_w)
                wx_w = ImGui::FindWindowByName("##rail-tab11");
            require(wx_w != nullptr, "Kara #28: Weather drawer window missing");
            const ImGuiID step_id = wx_w->GetID("##wx-preset");
            ctx->NavNextActivateId = ImHashStr("dd", 0, step_id);
            frame();
            settle(4);
            ImGuiWindow* pop = find_open_popup();
            require(pop != nullptr && pop->Size.x >= 150.f && pop->Size.y >= 120.f &&
                        pop->Pos.y >= 0.f && pop->Pos.y + pop->Size.y <= 1080.f,
                    "Kara #28: Weather Preset JoinedStepper dropdown did not open on screen");
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            settle(4);
        }
        click_tab(11);
        settle(55);

        // #29: Anim Add v opens Kara-styled padded popup menu (not raw 0-padding ImGui).
        if (auto* tw = ImGui::FindWindowByName("##kara-bar-tab")) {
            ctx->NavNextActivateId = tw->GetID("##kara-mode-3");
            frame();
            settle(25);
        }
        if (auto* tl_w = ImGui::FindWindowByName("##lite-timeline")) {
            ctx->NavNextActivateId = tl_w->GetID("##anim-add-menu-btn");
            frame();
            settle(4);
            ImGuiWindow* pop = find_open_popup();
            require(pop != nullptr && pop->WindowPadding.x >= 6.f && pop->WindowPadding.y >= 4.f,
                    "Kara #29: Anim Add menu did not open with Kara popup padding");
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            settle(4);
        }

        // #30: Outliner is removed from the top #tab bar and from Customise -> Tab.
        if (auto* tw = ImGui::FindWindowByName("##kara-bar-tab")) {
            ctx->NavNextActivateId = tw->GetID("##tab-customise");
            frame();
            settle(6);
            if (auto* cw = ImGui::FindWindowByName("##kara-customise-panel")) {
                const ImGuiID out_id = cw->GetID("##custom-part-2");
                ctx->NavNextActivateId = out_id;
                frame();
                require(ImGui::FindWindowByName("##kara-customise-panel") != nullptr,
                        "Kara #30: Customise panel unexpectedly closed");
            }
            ctx->NavNextActivateId = tw->GetID("##tab-customise");
            frame();
            settle(6);
        }

        // #31: Stage Rig opens vertically centered around display midpoint (not near bottom).
        click_tab(7);
        settle(60);
        {
            const ImVec4 rr = panel.rail_drawer_rect(7);
            const float mid_y = (rr.y + rr.w) * 0.5f;
            require(rect_w(rr) > 350.f && std::abs(mid_y - 540.f) <= 90.f,
                    "Kara #31: Stage Rig drawer did not open centered vertically");
        }
        click_tab(7);
        settle(55);

        // #32: Anim (i) opens Kara's visual Shortcuts & Anatomy modal (##kara-keys-panel).
        if (auto* tl_w = ImGui::FindWindowByName("##lite-timeline")) {
            ctx->NavNextActivateId = tl_w->GetID("##anim-info");
            frame();
            settle(6);
            auto* kw = ImGui::FindWindowByName("##kara-keys-panel");
            require(kw != nullptr && kw->Active && kw->Size.x >= 700.f,
                    "Kara #32: Anim (i) did not open Kara Shortcuts & Anatomy modal");
            ctx->NavNextActivateId = kw->GetID("##kara-keys-close");
            frame();
            settle(6);
        }

        // #33: Curves RMB hold see-through fade attenuates ALL Curves draw colors (no opaque black canvas/blue ruler).
        if (auto* tw = ImGui::FindWindowByName("##kara-bar-tab")) {
            ctx->NavNextActivateId = tw->GetID("##kara-mode-2");
            frame();
            settle(25);
        }
        {
            io.AddMousePosEvent(960.f, 220.f);
            frame();
            io.AddMouseButtonEvent(1, true);
            for (int f = 0; f < 30; ++f)
                frame();
            require(panel.rail_chrome_alpha() <= 0.35f,
                    "Kara #33: RMB hold did not fade rail chrome alpha");
            auto* tl_w = ImGui::FindWindowByName("##lite-timeline");
            require(tl_w != nullptr && tl_w->DrawList != nullptr,
                    "Kara #33: Curves window missing during RMB fade");
            unsigned max_alpha = 0;
            for (const ImDrawVert& v : tl_w->DrawList->VtxBuffer) {
                const unsigned a = (v.col >> 24) & 0xFFu;
                if (a > max_alpha)
                    max_alpha = a;
            }
            require(max_alpha <= 120u,
                    "Kara #33: Curves left opaque (unfaded) draw vertices while holding RMB");
            io.AddMouseButtonEvent(1, false);
            io.AddMousePosEvent(-100.f, -100.f);
            settle(20);
        }

        // #34: Replay clickable menus (Player picker, 1x speed) & Quick Search Console toggle (value=1.0).
        snapshot.stage = false;
        panel.set_rail_mode(0, true);
        settle(40);
        if (auto* tw = ImGui::FindWindowByName("##kara-bar-tab")) {
            ctx->NavNextActivateId = tw->GetID("##kara-mode-0");
            frame();
            settle(20);
        }
        if (auto* tl_w = ImGui::FindWindowByName("##lite-timeline")) {
            ctx->NavNextActivateId = tl_w->GetID("##kara-player-drop");
            frame();
            settle(4);
            ImGuiWindow* ppop = find_open_popup();
            require(ppop != nullptr && ppop->Size.x >= 180.f && ppop->Size.y >= 100.f,
                    "Kara #34: Replay Player picker popup did not open");
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            settle(4);

            ctx->NavNextActivateId = tl_w->GetID("##rail-speed");
            frame();
            settle(4);
            ImGuiWindow* spop = find_open_popup();
            require(spop != nullptr && spop->Size.y >= 100.f,
                    "Kara #34: Replay 1x speed dropdown did not open");
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            settle(4);
        }
        if (auto* tw = ImGui::FindWindowByName("##kara-bar-tab")) {
            observed_actions.clear();
            ctx->NavNextActivateId = tw->GetID("##tab-search");
            frame();
            settle(4);
            io.AddInputCharactersUTF8("Console");
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, false);
            settle(4);
            bool sent_console_on = false;
            for (const auto& a : observed_actions) {
                if (a.action == dolly::EditorAction::Console && a.value > 0.5)
                    sent_console_on = true;
            }
            require(sent_console_on,
                    "Kara #34: Quick Search Console did not toggle console on (value == 1.0)");
        }
        // Restore Stage mode cleanly for subsequent preview captures / exit check.
        snapshot.stage = true;
        panel.set_rail_mode(1, true);
        settle(45);
    }

    // ---- 0.8.24-beta Anim Multi-Bus Audio preview capture (for Kara's Figma timeline polish) ----
    if (output) {
        panel.kara_section_expand_all(-1);
        snapshot.stage = true;
        ImGui::LoadIniSettingsFromMemory(
            "[DollyUI][RailLayout]\nStageLeft=6,10,11,8,7\nStageRight=13,14,4\n");
        settle(20);
        if (auto* tab_w = ImGui::FindWindowByName("##kara-bar-tab")) {
            ctx->NavNextActivateId = tab_w->GetID("##kara-mode-3");
            frame();
            settle(25);
        }
        capture("07_new_0824_anim_multibus_audio");

        // Capture Kara-styled Anim Add v popup menu and Anim (i) Shortcuts & Anatomy modal.
        if (auto* tl_w = ImGui::FindWindowByName("##lite-timeline")) {
            ctx->NavNextActivateId = tl_w->GetID("##anim-add-menu-btn");
            frame();
            settle(4);
            capture("25_anim_add_menu_open");
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            settle(4);

            ctx->NavNextActivateId = tl_w->GetID("##anim-info");
            frame();
            settle(6);
            capture("26_anim_shortcuts_anatomy");
            if (auto* kw = ImGui::FindWindowByName("##kara-keys-panel")) {
                ctx->NavNextActivateId = kw->GetID("##kara-keys-close");
                frame();
                settle(6);
            }
        }

        // Also capture + Library -> Props & Audio
        click_tab(10); // Library drawer on Stage left edge
        settle(55);
        capture("19_stage_library_props");
        ImGuiWindow* lib_target = nullptr;
        for (auto* w : ctx->Windows) {
            if (w->Active && std::strstr(w->Name, "##drawer-scroll"))
                lib_target = w;
        }
        if (!lib_target)
            lib_target = ImGui::FindWindowByName("##rail-tab10");
        if (lib_target) {
            const ImGuiID tabs_id = lib_target->GetID("##sandbox-source-tabs");
            const int audio_idx = 3;
            ctx->NavNextActivateId = ImHashData(&audio_idx, sizeof(audio_idx), tabs_id);
            frame();
            settle(30);
        }
        capture("08_new_0824_library_audio");
        click_tab(10);
        settle(50);

        // Additional Kara final-package captures: Weather (4 tabs), Rig, Export, Camera + raw PiP,
        // Follow, Bone, Campaths, Curves, Replay Customise panel, and Shortcuts & Anatomy panel.
        click_tab(11); // Weather (4 segmented tabs)
        settle(55);
        capture("09_stage_weather_4tabs");
        {
            ImGuiWindow* wx_w = nullptr;
            for (auto* w : ctx->Windows)
                if (w && w->Active && std::strstr(w->Name, "##drawer-scroll"))
                    wx_w = w;
            if (!wx_w)
                wx_w = ImGui::FindWindowByName("##rail-tab11");
            if (wx_w) {
                ctx->NavNextActivateId = ImHashStr("dd", 0, wx_w->GetID("##wx-preset"));
                frame();
                settle(4);
                capture("09b_stage_weather_preset_open");
                io.AddKeyEvent(ImGuiKey_Escape, true);
                frame();
                io.AddKeyEvent(ImGuiKey_Escape, false);
                settle(4);
            }
        }
        click_tab(11);
        settle(50);

        click_tab(7); // Rig (Pose | Clips | Cloth)
        settle(55);
        capture("10_stage_rig_open");
        click_tab(7);
        settle(50);

        // Switch to Replay mode for Camera + raw PiP, Follow, Bone, Campaths, Export, Curves, Customise, Shortcuts.
        snapshot.stage = false;
        panel.set_rail_mode(0, true);
        settle(40);
        if (auto* tab_w = ImGui::FindWindowByName("##kara-bar-tab")) {
            ctx->NavNextActivateId = tab_w->GetID("##kara-mode-0");
            frame();
            settle(20);
        }
        // Capture Replay zoomed-in timeline right over the 10:25..11:35 camera cluster.
        if (auto* tl_w = ImGui::FindWindowByName("##lite-timeline")) {
            const ImVec2 mid(tl_w->Pos.x + tl_w->Size.x * 0.295f, tl_w->Pos.y + 115.f);
            io.AddMousePosEvent(mid.x, mid.y);
            frame();
            for (int z = 0; z < 10; ++z) {
                io.AddMouseWheelEvent(0.f, 1.f);
                frame();
            }
            io.AddMousePosEvent(-100.f, -100.f);
            settle(12);
            capture("20_replay_timeline_zoomed");
            // Reset zoom cleanly back to full span.
            io.AddMousePosEvent(mid.x, mid.y);
            frame();
            for (int z = 0; z < 12; ++z) {
                io.AddMouseWheelEvent(0.f, -1.f);
                frame();
            }
            io.AddMousePosEvent(-100.f, -100.f);
            settle(12);
        }
        click_tab(0); // Camera drawer
        panel.set_pip_open(true);
        settle(55);
        capture("11_replay_camera_and_pip");
        panel.set_pip_open(false);
        click_tab(0);
        settle(50);

        click_tab(1); // Follow drawer
        settle(55);
        capture("16_replay_follow_open");
        click_tab(1);
        settle(50);

        click_tab(11); // Replay Weather drawer
        settle(55);
        capture("39_replay_weather_open");
        click_tab(11);
        settle(50);

        click_tab(2); // Bone drawer
        settle(55);
        capture("17_replay_bone_open");
        click_tab(2);
        settle(50);

        click_tab(5); // Campaths drawer
        settle(55);
        capture("18_replay_campaths_open");
        click_tab(5);
        settle(50);

        click_tab(4); // Unified Export drawer
        settle(55);
        capture("12_replay_export_open");
        click_tab(4);
        settle(50);

        // Curves dock
        if (auto* tab_w = ImGui::FindWindowByName("##kara-bar-tab")) {
            ctx->NavNextActivateId = tab_w->GetID("##kara-mode-2");
            frame();
            settle(25);
        }
        capture("15_replay_curves_open");
        {
            io.AddMousePosEvent(960.f, 220.f);
            frame();
            io.AddMouseButtonEvent(1, true);
            for (int f = 0; f < 28; ++f)
                frame();
            capture("27_curves_rmb_faded");
            io.AddMouseButtonEvent(1, false);
            io.AddMousePosEvent(-100.f, -100.f);
            settle(16);
        }
        if (auto* tab_w = ImGui::FindWindowByName("##kara-bar-tab")) {
            ctx->NavNextActivateId = tab_w->GetID("##tab-customise");
            frame();
            settle(20);
            capture("24_curves_customise");
            ctx->NavNextActivateId = tab_w->GetID("##tab-customise");
            frame();
            settle(20);
        }
        if (auto* tl_w = ImGui::FindWindowByName("##lite-timeline")) {
            ctx->NavNextActivateId = tl_w->GetID("Speed");
            frame();
            settle(15);
            capture("21_replay_curves_speed");
            ctx->NavNextActivateId = tl_w->GetID("Position");
            frame();
            settle(15);
        }
        if (auto* tab_w = ImGui::FindWindowByName("##kara-bar-tab")) {
            ctx->NavNextActivateId = tab_w->GetID("##kara-mode-0");
            frame();
            settle(25);
        }
        if (auto* tl_w = ImGui::FindWindowByName("##lite-timeline")) {
            ctx->NavNextActivateId = tl_w->GetID("##kara-player-drop");
            frame();
            settle(4);
            capture("28_replay_player_menu_open");
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            settle(4);
        }

        if (auto* tab_w = ImGui::FindWindowByName("##kara-bar-tab")) {
            ctx->NavNextActivateId = tab_w->GetID("##tab-customise");
            frame();
            settle(20);
        }
        capture("13_replay_customise_panel");
        if (auto* tl_w = ImGui::FindWindowByName("##lite-timeline")) {
            ctx->NavNextActivateId = tl_w->GetID("##kara-bar-keys-btn");
            frame();
            settle(20);
        }
        capture("14_replay_shortcuts_anatomy");
        if (auto* tl_w = ImGui::FindWindowByName("##lite-timeline")) {
            ctx->NavNextActivateId = tl_w->GetID("##kara-bar-keys-btn");
            frame();
            settle(20);
        }
        if (auto* tab_w = ImGui::FindWindowByName("##kara-bar-tab")) {
            ctx->NavNextActivateId = tab_w->GetID("##kara-bar-fold");
            frame();
            settle(35);
            capture("22_replay_collapsed");
            ctx->NavNextActivateId = tab_w->GetID("##kara-bar-fold");
            frame();
            settle(35);
        }
        snapshot.stage = true;
        panel.set_rail_mode(1, true);
        settle(45);
        if (auto* tab_w = ImGui::FindWindowByName("##kara-bar-tab")) {
            ctx->NavNextActivateId = tab_w->GetID("##kara-mode-1");
            frame();
            settle(25);
            ctx->NavNextActivateId = tab_w->GetID("##tab-customise");
            frame();
            settle(20);
            capture("23_anim_customise");
            ctx->NavNextActivateId = tab_w->GetID("##tab-customise");
            frame();
            settle(20);
        }
    }

    // ---- Switch back to Replay via Camera button (13) ----
    click_tab(13);
    settle(120);
    require(panel.rail_mode() == 0,
            "Kara Section 1: clicking Camera button did not transition back to Replay layout");

    // ---- Cinema Craft UI Polish & Section Customization Verification ----
    {
        panel.kara_section_reset();
        snapshot.stage = false;
        snapshot.ready = true;
        snapshot.paused = true;
        snapshot.manual_active = true;
        snapshot.follow_available = true;
        snapshot.attach_available = true;

        // 1) Look drawer default state: compact balanced 2-column height (<= 780 px)
        //    plus Kara left-gutter grip + [Pop out][Collapse] tools on hover.
        panel.open_rail_tab(dolly::OverlayPanel::kRailTabLook, false);
        panel.set_test_section_hover(7); // Optical DOF (HDR) header hover showcase
        settle(20);
        const ImVec4 look_default_r = panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabLook);
        require(rect_h(look_default_r) <= 780.f,
                "Look drawer default height exceeded Kara compact viewport budget (780 px)");
        capture("30_cinema_look_default_hover");

        // 2) Look drawer with Lens & grain (Moustache + Glass-edge optics), Optical DOF,
        //    and Color & film (Pre-tonemap HDR AgX) expanded: verify zero slider label overlap.
        {
            static std::vector<unsigned char> pfx_mem(dolly::kMappingBytes);
            ::post_fx::Settings pfx{};
            pfx.flags = ::post_fx::kFlagLut | ::post_fx::kFlagGrain | ::post_fx::kFlagWarpAutoZoom;
            const auto pwire = ::post_fx::encode(pfx, 102u);
            std::memcpy(pfx_mem.data() + ::post_fx::kWireOffset, &pwire, sizeof(pwire));
            ::post_fx::OpticsSettings opt{};
            opt.flags = ::post_fx::kOpticsFlagMoustache | ::post_fx::kOpticsFlagGlassEdge |
                        ::post_fx::kOpticsFlagStillWarp;
            opt.k1 = 0.223f;
            opt.k2 = -0.082f;
            opt.edge_ca = 0.69f;
            opt.edge_softness = 0.93f;
            opt.glass_rim = 1.00f;
            opt.barrel_ring = 0.56f;
            const auto owire = ::post_fx::encode_optics(opt, 102u);
            std::memcpy(pfx_mem.data() + ::post_fx::kOpticsOffset, &owire, sizeof(owire));
            ::optical_dof::Wire dwire{};
            std::memcpy(dwire.magic, ::optical_dof::kWireMagic, 8);
            dwire.sequence = 102u;
            dwire.abi = ::optical_dof::kWireAbi;
            dwire.flags = ::optical_dof::kFlagEnabled | ::optical_dof::kFlagRackLink;
            dwire.blades = 7u;
            dwire.aperture_fstop = 2.0f;
            dwire.focal_length_mm = 85.0f;
            dwire.focus_distance = 320.0f;
            dwire.sensor_width_mm = 36.0f;
            dwire.max_coc_px = 28.0f;
            dwire.blade_rotation = 0.0f;
            dwire.anamorphic_squeeze = 1.0f;
            dwire.catseye_strength = 0.35f;
            dwire.bokeh_highlight_boost = 1.0f;
            dwire.bokeh_threshold = 1.5f;
            dwire.near_bias = 1.0f;
            dwire.far_bias = 1.0f;
            dwire.pull_push_strength = 0.85f;
            dwire.quality = ::optical_dof::kQualityBalanced;
            std::memcpy(pfx_mem.data() + ::optical_dof::kWireOffset, &dwire, sizeof(dwire));
            dolly::post_fx_runtime::poll_editor_block(pfx_mem.data());
            auto w2p = std::make_shared<::wave2::PostFxExt>();
            w2p->flags = ::wave2::kPfx2PreTonemapPostFx | (1u << ::wave2::kPfx2OdtShift); // AgX
            dolly::wave2_post_fx_stub = w2p;
        }
        panel.set_test_section_hover(-1);
        panel.kara_section_set_collapsed(7, false);  // Optical DOF (HDR)
        panel.kara_section_set_collapsed(8, false);  // Lens & grain
        panel.kara_section_set_collapsed(11, false); // Color & film
        settle(20);
        capture("31_cinema_look_optics_expanded");

        // 2b) Optical DOF (HDR) actively tracking a Replay hero live via Link Rack Focus.
        {
            const auto saved_cine = dolly::cinema_stub;
            const bool saved_pub = dolly::cinema_stub_published;
            const auto saved_roster = dolly::preview_roster_hook;
            dolly::preview_roster_hook = [](dolly::EditorRoster& out) {
                out = {};
                out.sequence = 1u;
                out.count = 2u;
                out.players[0].entity_index = 1u;
                out.players[0].handle = 101u;
                std::snprintf(out.players[0].model_path, sizeof(out.players[0].model_path),
                              "models/heroes_staging/haze/haze.vmdl");
                out.players[1].entity_index = 2u;
                out.players[1].handle = 102u;
                std::snprintf(out.players[1].model_path, sizeof(out.players[1].model_path),
                              "models/heroes_staging/atlas/atlas.vmdl");
                return true;
            };
            dolly::cinema_stub.focus_uid = dolly::kPickReplayUidBit | 1u;
            dolly::cinema_stub.focus_anchor = dolly::cinema::Anchor::Head;
            dolly::cinema_stub.focus_offset = 12.0;
            dolly::cinema_stub.focus_smoothing = 0.25;
            dolly::cinema_stub_published = true;
            dolly::post_fx_runtime::publish_rack_focus(342.0, true);
            panel.kara_section_set_collapsed(8, true); // Focus on Optical DOF + Color & film
            settle(20);
            capture("41_optical_dof_hero_tracking");
            dolly::post_fx_runtime::publish_rack_focus(-1.0, false);
            dolly::cinema_stub = saved_cine;
            dolly::cinema_stub_published = saved_pub;
            dolly::preview_roster_hook = saved_roster;
            panel.kara_section_set_collapsed(8, false);
        }

        // 2c) Keyframed Optical DOF (HDR) with inline Kara diamonds + Anim & Replay timeline lanes.
        {
            std::vector<unsigned char> kf_mem(dolly::kMappingBytes);
            ::optical_dof::Wire dwire{};
            std::memcpy(dwire.magic, ::optical_dof::kWireMagic, 8);
            dwire.sequence = 106u;
            dwire.abi = ::optical_dof::kWireAbi;
            dwire.flags = ::optical_dof::kFlagEnabled | ::optical_dof::kFlagCatseye;
            dwire.blades = 7u;
            dwire.aperture_fstop = 1.8f;
            dwire.focal_length_mm = 85.0f;
            dwire.focus_distance = 140.0f;
            dwire.sensor_width_mm = 36.0f;
            dwire.max_coc_px = 28.0f;
            dwire.anamorphic_squeeze = 1.0f;
            dwire.catseye_strength = 0.35f;
            dwire.bokeh_highlight_boost = 1.0f;
            dwire.bokeh_threshold = 1.5f;
            dwire.near_bias = 1.0f;
            dwire.far_bias = 1.0f;
            dwire.pull_push_strength = 0.85f;
            dwire.quality = ::optical_dof::kQualityBalanced;
            std::memcpy(kf_mem.data() + ::optical_dof::kWireOffset, &dwire, sizeof(dwire));
            ::optical_dof::KeyframeTrack kt{};
            kt.count = 3;
            kt.keys[0] = {1.45f, 140.0f, 1.8f, 85.0f, 28.0f, ::optical_dof::kEaseSmooth};
            kt.keys[1] = {3.05f, 640.0f, 2.4f, 65.0f, 24.0f, ::optical_dof::kEaseOut};
            kt.keys[2] = {4.65f, 1400.0f, 2.8f, 50.0f, 20.0f, ::optical_dof::kEaseHold};
            const auto kw = ::optical_dof::encode_keyframes(kt, 106u);
            std::memcpy(kf_mem.data() + ::optical_dof::kKeyframesWireOffset, &kw, sizeof(kw));
            dolly::post_fx_runtime::poll_editor_block(kf_mem.data());
            const double saved_odof_playhead = snapshot.playhead;
            snapshot.playhead = 1.45;
            panel.kara_section_set_collapsed(7, false);
            panel.kara_section_set_collapsed(8, true);
            panel.kara_section_set_collapsed(11, true);
            // Already in Anim dock with Look drawer open: proves inline gold diamonds + Anim Optical DOF lane together.
            settle(20);
            capture("42_optical_dof_keyframed");
            // Replay timeline capture: place 3 DOF keys across the Replay camera span and open Look drawer.
            snapshot.playhead = 15.0;
            ::optical_dof::KeyframeTrack rkt{};
            rkt.count = 3;
            rkt.keys[0] = {0.0f, 140.0f, 1.8f, 85.0f, 28.0f, ::optical_dof::kEaseSmooth};
            rkt.keys[1] = {30.0f, 640.0f, 2.4f, 65.0f, 24.0f, ::optical_dof::kEaseOut};
            rkt.keys[2] = {60.0f, 1400.0f, 2.8f, 50.0f, 20.0f, ::optical_dof::kEaseHold};
            const auto rkw = ::optical_dof::encode_keyframes(rkt, 108u);
            std::memcpy(kf_mem.data() + ::optical_dof::kKeyframesWireOffset, &rkw, sizeof(rkw));
            dolly::post_fx_runtime::poll_editor_block(kf_mem.data());
            panel.set_dock_mode(0);
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabLook, false);
            settle(20);
            capture("43_optical_dof_replay_timeline");
            snapshot.playhead = saved_odof_playhead;
            panel.set_dock_mode(3);
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabLook, false);
            // Reset keyframes back to empty so later captures see static default.
            ::optical_dof::KeyframeTrack empty_kt{};
            const auto empty_kw = ::optical_dof::encode_keyframes(empty_kt, 110u);
            std::memcpy(kf_mem.data() + ::optical_dof::kKeyframesWireOffset, &empty_kw,
                        sizeof(empty_kw));
            dolly::post_fx_runtime::poll_editor_block(kf_mem.data());
            panel.kara_section_set_collapsed(8, false);
            panel.kara_section_set_collapsed(11, false);
        }

        // 3) Kara Section Pop-Out Floating Panel: Lens & grain popped out beside Look drawer.
        panel.kara_section_set_collapsed(7, true);
        panel.kara_section_set_collapsed(11, true);
        panel.kara_section_float(8, 1140.f, 110.f);
        panel.set_test_section_hover(8);
        settle(20);
        capture("32_cinema_section_float");

        // 4) Follow drawer with HUD follows camera kind + Kara Native Killfeed overlay.
        panel.set_test_section_hover(-1);
        panel.kara_section_reset();
        panel.kara_section_expand_all(0);
        snapshot.hud_follows_camera_kind = true;
        snapshot.hud_presets[0] = 1; // Free = Clean + Killfeed
        snapshot.hud_presets[1] = 0; // Path = Clean
        snapshot.hud_presets[2] = 2; // Follow = Broadcast
        snapshot.hud_presets[3] = 3; // POV = POV Full
        panel.set_test_killfeed_preview(true);
        panel.open_rail_tab(dolly::OverlayPanel::kRailTabFollow, false);
        settle(20);
        capture("33_cinema_follow_hud_killfeed");
        panel.set_test_killfeed_preview(false);

        // 5) Bone drawer with hero portrait, Attach here enabled, and Kara Death & aim section.
        snapshot.attach_selected = true;
        snapshot.attach_target_index = 1;
        snapshot.attach_point = 0;
        snapshot.attach_dead_eyes_ragdoll = true;
        snapshot.attach_free_aim = true;
        panel.open_rail_tab(dolly::OverlayPanel::kRailTabBone, false);
        settle(20);
        // Click Death & aim disclosure so it renders expanded in the screenshot.
        if (auto* bw = find_tab(dolly::OverlayPanel::kRailTabBone)) {
            ctx->NavNextActivateId = bw->GetID("Death & aim##attach-death-aim");
            frame();
            settle(10);
        }
        capture("34_cinema_bone_dead_eyes");

        // 6) Viewport Pick Kara Toast banner (.dk-toast, zero raw stock ImGui chrome).
        panel.close_rail_drawers();
        panel.set_test_viewport_pick(true);
        settle(15);
        capture("35_cinema_viewport_pick_toast");
        panel.set_test_viewport_pick(false);
        panel.kara_section_reset();
        panel.kara_section_expand_all(-1);
        settle(10);

        // 7) Stage Kara Section & Column Customization (side-rail mode 1 + Stage top-rail Bone):
        //    Verify Scene, FX 2-column -> 1-column shrink on pop-out, cross-drawer docking,
        //    independent Replay vs Stage Export layouts, and floating Weather Wind card.
        snapshot.stage = true;
        panel.set_rail_mode(1, false);
        panel.open_rail_tab(dolly::OverlayPanel::kRailTabScene, false);
        panel.set_test_section_hover(17); // Scene objects header hover showcase
        settle(20);
        capture("36_stage_scene_kara_sections");
        panel.set_test_section_hover(-1);

        panel.open_rail_tab(dolly::OverlayPanel::kRailTabFx, false);
        settle(20);
        require(panel.kara_drawer_cols(dolly::OverlayPanel::kRailTabFx, 1) == 2,
                "Stage FX drawer should start with 2 columns");
        const ImVec4 fx_wide_r = panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabFx);
        panel.kara_section_float(29, 960.f, 110.f, 1); // Live FX filter popped out
        panel.set_test_section_hover(29);
        settle(24);
        require(panel.kara_section_is_floating(29, 1),
                "Stage Live FX filter should be floating after pop_out");
        require(panel.kara_drawer_cols(dolly::OverlayPanel::kRailTabFx, 1) == 1,
                "Stage FX drawer should collapse to 1 column when column 1 is popped out");
        const ImVec4 fx_narrow_r = panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabFx);
        require(rect_w(fx_wide_r) - rect_w(fx_narrow_r) > 300.f,
                "Stage FX drawer width did not shrink from 2 columns to 1 column");
        capture("37_stage_fx_column_float");
        panel.set_test_section_hover(-1);

        // Cross-drawer docking + independent Stage vs Replay Export layout isolation.
        panel.kara_section_dock(29, dolly::OverlayPanel::kRailTabScene, 0, 2, 1);
        require(panel.kara_section_tab(29, 1) == int(dolly::OverlayPanel::kRailTabScene) &&
                    !panel.kara_section_is_floating(29, 1),
                "Stage Live FX filter failed to dock into Scene drawer");
        panel.kara_section_dock(14, dolly::OverlayPanel::kRailTabExport, 1, 2, 1); // ExportCapture -> col 1 in Stage
        require(panel.kara_section_col(14, 1) == 1 && panel.kara_section_col(14, 0) == 0,
                "Stage Export section move must stay isolated from Replay Export layout");

        // Floating Weather sub-section stays visible even while Weather drawer shows another tab.
        panel.open_rail_tab(dolly::OverlayPanel::kRailTabWeather, false);
        panel.kara_section_float(21, 540.f, 120.f, 1); // WeatherWind popped out
        panel.set_test_section_hover(21);
        settle(20);
        capture("38_stage_weather_wind_float");
        panel.set_test_section_hover(-1);

        // Reset Stage section layout restores FX to 2 columns and Stage Export home column.
        panel.kara_section_reset(1);
        settle(12);
        require(panel.kara_drawer_cols(dolly::OverlayPanel::kRailTabFx, 1) == 2 &&
                    panel.kara_section_tab(29, 1) == int(dolly::OverlayPanel::kRailTabFx) &&
                    panel.kara_section_col(29, 1) == 1 &&
                    panel.kara_section_col(14, 1) == 0,
                "Stage kara_section_reset(1) did not restore Stage columns and homes");

        // Stage top-rail Bone tab (mode 0) also supports Kara section customization.
        panel.set_rail_mode(0, false);
        panel.open_rail_tab(dolly::OverlayPanel::kRailTabBone, false);
        panel.kara_section_float(5, 640.f, 110.f, 0); // BoneFrame popped out in Stage Camera mode
        settle(16);
        require(panel.kara_section_is_floating(5, 0),
                "Stage top-rail BoneFrame should float in Camera mode");
        // 8) Drag-drop into Column 1 lower empty space + instant closed-pill drop + Replay Weather & Live FX filter + v1->v2 INI migration.
        {
            panel.kara_section_reset(-1);
            snapshot.stage = false;
            panel.set_rail_mode(0, false);
            dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(false));
            // Verify Live FX filter (29) is docked natively in Replay Look (tab 3, col 1),
            // and balanced Option C puts Debug view (12) in col 0 and Color & film (11) in col 1.
            require(panel.kara_section_tab(29, 0) == int(dolly::OverlayPanel::kRailTabLook) &&
                        panel.kara_section_col(29, 0) == 1 &&
                        panel.kara_section_col(12, 0) == 0 &&
                        panel.kara_section_col(11, 0) == 1,
                    "Replay Look Option C layout mismatch");
            // Open Look with Optical DOF (7) expanded in col 0 and col 1 collapsed (exact user repro).
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabLook, false);
            panel.kara_section_set_collapsed(7, false, 0);
            settle(20);
            const ImVec4 look_r = panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabLook);
            const ImVec4 col0_r = panel.kara_section_slot_rect(8, 0);  // Lens & grain in col 0
            const ImVec4 col1_r = panel.kara_section_slot_rect(11, 0); // Color & film at bottom of col 1
            require(non_empty(col0_r) && non_empty(col1_r) && col1_r.x > col0_r.z + 10.f,
                    "Kara drag-drop: Look col 0 and col 1 slots must have distinct X bounds");
            // Drag Lens & grain (8) from col 0 into the lower empty space of col 1 below Color & film!
            const ImVec2 grab(col0_r.x + 80.f, col0_r.y + 12.f);
            const ImVec2 drop_col1((col1_r.x + col1_r.z) * 0.5f,
                                   std::min(look_r.w - 30.f, col1_r.w + 90.f));
            io.AddMousePosEvent(grab.x, grab.y);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            for (int st = 1; st <= 6; ++st) {
                const float t = float(st) / 6.f;
                io.AddMousePosEvent(grab.x + (drop_col1.x - grab.x) * t,
                                    grab.y + (drop_col1.y - grab.y) * t);
                frame();
            }
            io.AddMouseButtonEvent(0, false);
            settle(6);
            require(!panel.kara_section_is_floating(8, 0) &&
                        panel.kara_section_tab(8, 0) == int(dolly::OverlayPanel::kRailTabLook) &&
                        panel.kara_section_col(8, 0) == 1,
                    "Kara drag-drop: dropping Lens & grain into Look col 1 lower empty space failed");

            // Now drag Lens & grain (8) directly onto the closed Replay Weather pill (11) and release immediately.
            const ImVec4 col1_r2 = panel.kara_section_slot_rect(8, 0);
            const ImVec4 wx_pill = panel.rail_tab_rect(dolly::OverlayPanel::kRailTabWeather);
            require(non_empty(col1_r2) && non_empty(wx_pill),
                    "Kara drag-drop: Replay Weather pill or docked Lens & grain rect missing");
            const ImVec2 grab2(col1_r2.x + 80.f, col1_r2.y + 12.f);
            const ImVec2 wx_mid((wx_pill.x + wx_pill.z) * 0.5f, (wx_pill.y + wx_pill.w) * 0.5f);
            io.AddMousePosEvent(grab2.x, grab2.y);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            for (int st = 1; st <= 6; ++st) {
                const float t = float(st) / 6.f;
                io.AddMousePosEvent(grab2.x + (wx_mid.x - grab2.x) * t,
                                    grab2.y + (wx_mid.y - grab2.y) * t);
                frame();
            }
            io.AddMouseButtonEvent(0, false);
            settle(12);
            require(!panel.kara_section_is_floating(8, 0) &&
                        panel.kara_section_tab(8, 0) == int(dolly::OverlayPanel::kRailTabWeather),
                    "Kara drag-drop: releasing Lens & grain onto closed Replay Weather pill did not dock it");
            io.AddMousePosEvent(-100.f, -100.f);
            panel.kara_section_reset(-1);

            // Capture Replay Look with Live FX filter expanded in col 1.
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabLook, false);
            panel.kara_section_set_collapsed(10, false, 0);
            panel.kara_section_set_collapsed(29, false, 0);
            settle(60);
            capture("40_replay_look_fx_filter");
            panel.kara_section_reset(-1);
            panel.close_rail_drawers();
            dolly::editor_set_fx_filter_snapshot_for_test(nullptr);

            // Verify v1 -> v2 INI upgrade via real ui-layout.ini load/save/reload preserves
            // existing users' open/collapsed sections (ignoring removed legacy look.dof) AND restores Weather (11).
            {
                const auto mig_dir = layout_test_directory();
                const auto mig_path = mig_dir + L"\\ui-layout.ini";
                const std::string v1_ini =
                    "[DollyUI][Preferences]\nReducedMotion=0\n\n"
                    "[DollyUI][RailLayout]\n"
                    "ReplayLeft=0,1,2,3\n"
                    "ReplayRight=5,12,14,4\n"
                    "StageLeft=6,10,11,8,7\n"
                    "StageRight=13,14,4\n\n"
                    "[DollyUI][SectionLayout]\n"
                    "SectionCollapsed=look.dof=1\n"
                    "SectionCollapsed=look.citadel=1\n"
                    "SectionCollapsed=look.optical_dof=0\n"
                    "SectionCollapsed=look.particles=1\n"
                    "SectionCollapsed=look.debug=1\n\n";
                require(dolly::save_ui_layout(mig_path, v1_ini),
                        "Kara INI migration: could not write v1 layout fixture");
                SetEnvironmentVariableW(L"DOLLY_UI_LAYOUT_FILE", mig_path.c_str());

                auto* mctx = ImGui::CreateContext();
                ImGui::SetCurrentContext(mctx);
                ImGui::GetIO().IniFilename = nullptr;
                ImGui::GetIO().DisplaySize = ImVec2(1920, 1080);
                {
                    auto migrated = std::make_unique<dolly::OverlayPanel>();
                    migrated->style_panel();
                    migrated->initialize_layout();
                    require(migrated->rail_replay_left().size() == 6 &&
                                migrated->rail_replay_left()[3] == 3u &&
                                migrated->rail_replay_left()[4] == 11u &&
                                migrated->rail_replay_left()[5] == 15u &&
                                migrated->rail_replay_right().size() == 4 &&
                                migrated->rail_replay_right()[0] == 5u,
                            "Kara INI migration: Replay Weather (11) and Map (15) were not inserted right after Look (3)");
                    require(!migrated->kara_section_is_collapsed(7, 0),
                            "Kara INI migration: user's open Optical DOF was unexpectedly collapsed");
                    require(migrated->kara_section_is_collapsed(9, 0),
                            "Kara INI migration: user's collapsed Particles did not stay collapsed");
                    require(!migrated->kara_section_is_collapsed(10, 0),
                            "Kara INI migration: user's legacy-open Scene appearance was unexpectedly collapsed");
                    require(!migrated->kara_section_is_collapsed(2, 0),
                            "Kara INI migration: user's legacy-open Follow target was unexpectedly collapsed");
                    require(migrated->kara_section_is_collapsed(29, 0),
                            "Kara INI migration: newly exposed Replay Live FX filter should default collapsed");
                    require(migrated->flush_layout(true),
                            "Kara INI migration: flush_layout failed to persist migrated v2 INI");
                }
                ImGui::DestroyContext(mctx);

                // Reload the flushed v2 INI and confirm everything round-trips cleanly.
                auto* rctx = ImGui::CreateContext();
                ImGui::SetCurrentContext(rctx);
                ImGui::GetIO().IniFilename = nullptr;
                ImGui::GetIO().DisplaySize = ImVec2(1920, 1080);
                {
                    auto reloaded_v2 = std::make_unique<dolly::OverlayPanel>();
                    reloaded_v2->style_panel();
                    reloaded_v2->initialize_layout();
                    require(!reloaded_v2->kara_section_is_collapsed(7, 0) &&
                                reloaded_v2->kara_section_is_collapsed(9, 0) &&
                                !reloaded_v2->kara_section_is_collapsed(10, 0) &&
                                reloaded_v2->kara_section_is_collapsed(29, 0),
                            "Kara INI migration: reloaded v2 INI lost user's preserved layout");
                }
                ImGui::DestroyContext(rctx);

                // Brand-new v2 user who quits before opening drawers stays compact on second launch!
                const auto fresh_path = mig_dir + L"\\fresh-layout.ini";
                SetEnvironmentVariableW(L"DOLLY_UI_LAYOUT_FILE", fresh_path.c_str());
                auto* fctx = ImGui::CreateContext();
                ImGui::SetCurrentContext(fctx);
                ImGui::GetIO().IniFilename = nullptr;
                ImGui::GetIO().DisplaySize = ImVec2(1920, 1080);
                {
                    auto fresh1 = std::make_unique<dolly::OverlayPanel>();
                    fresh1->style_panel();
                    fresh1->initialize_layout();
                    ImGui::MarkIniSettingsDirty();
                    require(fresh1->flush_layout(true), "Kara v2 fresh save failed");
                }
                ImGui::DestroyContext(fctx);

                auto* fctx2 = ImGui::CreateContext();
                ImGui::SetCurrentContext(fctx2);
                ImGui::GetIO().IniFilename = nullptr;
                ImGui::GetIO().DisplaySize = ImVec2(1920, 1080);
                {
                    auto fresh2 = std::make_unique<dolly::OverlayPanel>();
                    fresh2->style_panel();
                    fresh2->initialize_layout();
                    require(fresh2->kara_section_is_collapsed(10, 0) &&
                                fresh2->kara_section_is_collapsed(4, 0) &&
                                !fresh2->kara_section_is_collapsed(0, 0) &&
                                !fresh2->kara_section_is_collapsed(2, 0),
                            "Kara v2 fresh reload: brand-new user lost compact collapsed defaults on second launch");
                }
                ImGui::DestroyContext(fctx2);

                SetEnvironmentVariableA("DOLLY_UI_LAYOUT_FILE", "none");
                DeleteFileW(mig_path.c_str());
                DeleteFileW((mig_path + L".bak").c_str());
                DeleteFileW(fresh_path.c_str());
                DeleteFileW((fresh_path + L".bak").c_str());
                RemoveDirectoryW(mig_dir.c_str());
                ImGui::SetCurrentContext(ctx);
            }
        }

        // 9) Drop 7A (C5-3 & C5-4): Animation Layers (Anim dock sub-lanes + Rig banner pill)
        //    and S2FM Curve Sculpting (Bone mode unwrapped P/Y/R + FaceLR + [t0..t3] SO(3) Smooth).
        {
            namespace al = dolly::anim_layers;
            auto stack = std::make_shared<al::LayerStack>();
            stack->sequence = 4u;
            const std::uint32_t haze_uid = 102u;

            al::Layer l1{};
            l1.layer_id = 1u;
            l1.uid = haze_uid;
            l1.name = "UpperAim";
            l1.mode = al::LayerMode::Additive;
            l1.mask = al::LayerMask::UpperBody;
            l1.order = 0u;
            l1.weight = 0.85f;
            l1.active = true;
            l1.weight_keys = {{0.0, 0.30f, 1u}, {1.2, 1.00f, 1u}, {3.8, 0.95f, 1u}, {5.4, 0.35f, 1u}};
            const std::uint32_t arm_r = dolly::rig::bone_key("arm_upper_R");
            const std::uint32_t spine2 = dolly::rig::bone_key("spine_2");
            const double k_times[7]{0.4, 1.1, 1.8, 2.5, 3.2, 4.0, 5.0};
            const float k_pitch[7]{-18.f, 12.f, -26.f, 22.f, -15.f, 14.f, -8.f};
            // Yaw crosses +-180 deg boundary smoothly so unwrap_euler_deg is visibly exercised.
            const float k_yaw[7]{148.f, 174.f, -168.f, -138.f, -162.f, 178.f, 152.f};
            const float k_roll[7]{6.f, -14.f, 18.f, -12.f, 10.f, -6.f, 4.f};
            for (int ki = 0; ki < 7; ++ki) {
                al::LayerPoseKey pk{};
                pk.key_id = std::uint32_t(ki + 1);
                pk.time = k_times[ki];
                pk.easing = 1u;
                pk.pose.set_bone(arm_r, {k_pitch[ki], k_yaw[ki], k_roll[ki]});
                pk.pose.set_bone(spine2, {k_pitch[ki] * 0.35f, 12.f, k_roll[ki] * 0.25f});
                l1.pose_keys.push_back(std::move(pk));
            }

            al::Layer l2{};
            l2.layer_id = 2u;
            l2.uid = haze_uid;
            l2.name = "HeadTurn";
            l2.mode = al::LayerMode::Override;
            l2.mask = al::LayerMask::Head;
            l2.order = 1u;
            l2.weight = 1.00f;
            l2.muted = true;
            l2.active = false;
            l2.weight_keys = {{0.8, 0.15f, 1u}, {2.2, 1.00f, 1u}, {4.4, 0.75f, 1u}};
            const std::uint32_t head_k = dolly::rig::bone_key("head");
            const double h_times[3]{0.8, 2.2, 4.2};
            const float h_yaw[3]{-24.f, 32.f, -10.f};
            for (int ki = 0; ki < 3; ++ki) {
                al::LayerPoseKey pk{};
                pk.key_id = std::uint32_t(10 + ki);
                pk.time = h_times[ki];
                pk.easing = 1u;
                pk.pose.set_bone(head_k, {5.f, h_yaw[ki], 0.f});
                l2.pose_keys.push_back(std::move(pk));
            }

            stack->layers = {std::move(l1), std::move(l2)};
            dolly::editor_set_anim_layers_snapshot_for_test(stack);

            // Capture 42: Anim dock with expanded Animation Layers sub-lanes + key diamonds + weight curve.
            snapshot.stage = true;
            panel.set_rail_mode(1, false);
            panel.close_rail_drawers();
            panel.set_anim_waveform_open(false);
            panel.set_dock_mode(3);
            settle(30);
            capture("42_anim_dock_layers");

            // Capture 43: Rig drawer open with slim active-layer banner pill at top.
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabRig, false);
            settle(45);
            require(non_empty(panel.rail_rig_header_rect()),
                    "Drop 7A: Rig drawer header missing with active-layer pill");
            capture("43_rig_active_layer_pill");
            panel.close_rail_drawers();
            settle(20);

            // Capture 44: Curves dock in Bone mode (unwrapped P/Y/R) + S2FM Sculpt active.
            panel.set_dock_mode(2);
            settle(20);
            if (auto* tl_w = ImGui::FindWindowByName("##lite-timeline")) {
                ctx->NavNextActivateId = tl_w->GetID("##kara-csrc-2");
                frame();
                settle(8);
                require(panel.curve_source() == 2,
                        "Drop 7A: Curves dock did not switch to Bone source (2)");
                ctx->NavNextActivateId = tl_w->GetID("##kara-curve-sculpt");
                frame();
                settle(16);
            }
            capture("44_curves_bone_facelr_sculpt");

            // Also verify Face (+ FaceLR) source tab (3) switches cleanly, then clean up Sculpt.
            if (auto* tl_w = ImGui::FindWindowByName("##lite-timeline")) {
                ctx->NavNextActivateId = tl_w->GetID("##kara-csrc-3");
                frame();
                settle(8);
                require(panel.curve_source() == 3,
                        "Drop 7A: Curves dock did not switch to Face (+ FaceLR) source (3)");
                ctx->NavNextActivateId = tl_w->GetID("##kara-curve-sculpt");
                frame();
                settle(6);
                ctx->NavNextActivateId = tl_w->GetID("##kara-csrc-0");
                frame();
                settle(6);
            }
            dolly::editor_set_anim_layers_snapshot_for_test(saved_layers);
        }

        // 10) Wave D1 + C8-1 + Interactive Map Editing shots (1920x1080, 2560x1440, 3440x1440).
        {
            auto resize_capture_target = [&](unsigned w, unsigned h) {
                io.DisplaySize = ImVec2(float(w), float(h));
                snapshot.view_width = w;
                snapshot.view_height = h;
                if (!device || !output)
                    return;
                if (view) {
                    view->Release();
                    view = nullptr;
                }
                if (target) {
                    target->Release();
                    target = nullptr;
                }
                desc.Width = w;
                desc.Height = h;
                require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)) &&
                            SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
                        "Wave D1 multi-res WARP target failed");
            };

            auto find_drawer_scroll = [&](unsigned tab_idx) -> ImGuiWindow* {
                char prefix[32];
                std::snprintf(prefix, sizeof(prefix), "##rail-tab%u/", tab_idx);
                for (auto* win : ctx->Windows)
                    if (win && win->Active && std::strstr(win->Name, prefix) &&
                        std::strstr(win->Name, "##drawer-scroll"))
                        return win;
                return find_tab(tab_idx);
            };

            auto activate_in_tab = [&](unsigned tab_idx, const char* widget_id) {
                if (auto* w = find_drawer_scroll(tab_idx)) {
                    ctx->NavNextActivateId = w->GetID(widget_id);
                    frame();
                    settle(12);
                }
            };

            auto scroll_drawer_ratio = [&](unsigned tab_idx, float ratio) {
                if (auto* win = find_drawer_scroll(tab_idx)) {
                    win->Scroll.y = win->ScrollMax.y * ratio;
                    win->ScrollTarget.y = FLT_MAX;
                }
                settle(6);
            };

            auto switch_replay_dock = [&]() {
                snapshot.stage = false;
                panel.set_rail_mode(0, false);
                settle(12);
                panel.set_dock_mode(0);
                settle(20);
            };

            panel.kara_section_reset(-1);
            snapshot.follow_active = true;
            switch_replay_dock();

            // Shot 45: Replay top rail + open Map drawer (2 edited pieces + 2 muted lamps + Invert minimap).
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabMap, false);
            settle(45);
            const ImVec4 map_r_replay = panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabMap);
            require(rect_w(map_r_replay) > 360.f && rect_h(map_r_replay) > 200.f,
                    "Wave D1: Replay Map drawer did not open");
            capture("45_replay_map_open");
            panel.close_rail_drawers();
            settle(20);

            // Shot 46: Stage right rail + open Map drawer (with active Edit map pieces state matching gizmo).
            snapshot.stage = true;
            panel.set_rail_mode(1, false);
            settle(12);
            {
                auto mc = dolly::editor_map_edit_snapshot();
                if (mc) {
                    auto next_mc = std::make_shared<dolly::map_edit_wire::Config>(*mc);
                    next_mc->piece_pick_mode = true;
                    dolly::editor_set_map_edit_snapshot_for_test(next_mc);
                }
            }
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabMap, false);
            settle(45);
            const ImVec4 map_r_stage = panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabMap);
            require(rect_w(map_r_stage) > 360.f && rect_h(map_r_stage) > 200.f,
                    "Wave D1: Stage Map drawer did not open");
            require(map_r_stage.w < 735.f,
                    "Wave D1: Stage Map drawer overlapped the Anim timeline at 1080p");
            capture("46_stage_map_open");
            panel.close_rail_drawers();
            settle(20);

            // Shot 49: Stage Export drawer with Capture (left col) + Animation mod (.vpk) (right col) expanded.
            panel.kara_section_set_collapsed(14, false, 1); // ExportCapture
            panel.kara_section_set_collapsed(42, false, 1); // ExportAnimMod
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabExport, false);
            settle(45);
            const ImVec4 exp_r = panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabExport);
            require(rect_w(exp_r) > 700.f,
                    "C8-1: Stage Export drawer did not open with Animation mod (.vpk)");
            capture("49_stage_export_anim_mod");
            panel.close_rail_drawers();
            settle(20);

            // Shots 47..47d: Replay Follow drawer across all 4 clean tabs (HUD | Smooth | Projectiles | Offset).
            switch_replay_dock();
            panel.kara_section_set_collapsed(2, false, 0); // FollowPlayer
            {
                auto kf_v2 = dolly::editor_killfeed_config();
                kf_v2.flags |= ::killfeed_wire::kFlagProjectileFollow;
                dolly::editor_set_killfeed_config_for_test(&kf_v2);
            }
            panel.set_follow_tab(0);
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabFollow, false);
            settle(40);
            const ImVec4 follow_r = panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabFollow);
            require(follow_r.w < 795.f,
                    "Wave D1: Replay Follow drawer overlapped bottom transport bar at 1080p");
            capture("47_replay_follow_hud");
            panel.set_follow_tab(1);
            settle(20);
            require(panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabFollow).w < 795.f,
                    "Wave D1: Replay Follow Smooth tab overlapped bottom transport bar at 1080p");
            capture("47b_replay_follow_smooth");
            panel.set_follow_tab(2);
            const bool prev_follow_47c = snapshot.follow_active;
            snapshot.follow_active = true;
            {
                dolly::proj_follow_runtime::LiveTelemetry telem{};
                telem.active = true;
                telem.phase = dolly::proj_follow_runtime::FollowPhase::Following;
                telem.source = dolly::proj_follow_runtime::TrackSource::EntityProjectile;
                telem.tracked_slot = 3;
                telem.tracked_entity_index = 412;
                telem.distance_hu = 184.0f;
                std::snprintf(telem.tracked_name, sizeof(telem.tracked_name),
                              "paradox_carbine_proj");
                telem.recent_count = 2;
                telem.recent[0].entity_index = 412;
                telem.recent[0].ability_slot = 3;
                telem.recent[0].distance_hu = 184.0f;
                telem.recent[0].owned_by_hero = true;
                telem.recent[0].active_now = true;
                std::snprintf(telem.recent[0].name, sizeof(telem.recent[0].name),
                              "paradox_carbine_proj");
                telem.recent[1].entity_index = 408;
                telem.recent[1].ability_slot = 1;
                telem.recent[1].distance_hu = 510.0f;
                telem.recent[1].owned_by_hero = true;
                telem.recent[1].active_now = false;
                std::snprintf(telem.recent[1].name, sizeof(telem.recent[1].name),
                              "paradox_pulse_grenade");
                dolly::editor_set_proj_follow_telemetry_for_test(&telem);
            }
            settle(20);
            require(panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabFollow).w < 795.f,
                    "Wave D1: Replay Follow Projectiles tab overlapped bottom transport bar at 1080p");
            capture("47c_replay_follow_projectiles");
            snapshot.follow_active = prev_follow_47c;
            dolly::editor_set_proj_follow_telemetry_for_test(nullptr);
            panel.set_follow_tab(3);
            settle(20);
            require(panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabFollow).w < 795.f,
                    "Wave D1: Replay Follow Offset tab overlapped bottom transport bar at 1080p");
            capture("47d_replay_follow_offset");
            panel.close_rail_drawers();
            settle(20);

            // Shot 47e: Replay Export drawer in Player POV mode (Set In / Set Out, duration slider, Hero + plate).
            {
                const bool prev_pov = snapshot.video_pov;
                const bool prev_follow = snapshot.follow_active;
                snapshot.video_pov = true;
                snapshot.follow_active = true;
                panel.kara_section_set_collapsed(13, false, 0); // ExportStills
                panel.kara_section_set_collapsed(14, false, 0); // ExportCapture
                panel.kara_section_set_collapsed(15, false, 0); // ExportSource
                panel.open_rail_tab(dolly::OverlayPanel::kRailTabExport, false);
                settle(40);
                const ImVec4 exp_pov_r = panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabExport);
                require(rect_w(exp_pov_r) > 360.f && exp_pov_r.w < 795.f,
                        "Track A: Replay POV Export drawer overlapped bottom transport bar at 1080p");
                capture("47e_replay_export_pov");
                panel.close_rail_drawers();
                snapshot.video_pov = prev_pov;
                snapshot.follow_active = prev_follow;
                settle(20);
            }

            // Shots 48..48d: Replay Camera drawer across all 4 clean tabs (Shot | Shake | Motion | Guides).
            panel.kara_section_set_collapsed(0, false, 0); // CamShot
            panel.set_cam_tab(0);
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabCamera, false);
            settle(40);
            const ImVec4 cam_r0 = panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabCamera);
            require(cam_r0.w < 795.f,
                    "Wave D1: Replay Camera Shot tab overlapped bottom transport bar at 1080p");
            capture("48a_replay_camera_shot");
            panel.set_cam_tab(1);
            settle(25);
            const ImVec4 cam_r = panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabCamera);
            require(cam_r.w < 795.f,
                    "Wave D1: Replay Camera Shake tab overlapped bottom transport bar at 1080p");
            capture("48_replay_camera_phys_shake");
            panel.set_cam_tab(2);
            settle(25);
            require(panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabCamera).w < 795.f,
                    "Wave D1: Replay Camera Motion tab overlapped bottom transport bar at 1080p");
            capture("48c_replay_camera_motion");
            panel.set_cam_tab(3);
            settle(25);
            require(panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabCamera).w < 795.f,
                    "Wave D1: Replay Camera Guides tab overlapped bottom transport bar at 1080p");
            capture("48d_replay_camera_guides");
            panel.set_cam_tab(1);
            settle(15);

            // Multi-resolution WARP captures at 2560x1440 and 3440x1440 for brutal parity audit.
            if (device && output) {
                resize_capture_target(2560, 1440);
                settle(20);
                capture("52_replay_camera_shake_2560x1440");

                panel.open_rail_tab(dolly::OverlayPanel::kRailTabMap, false);
                settle(30);
                capture("50_replay_map_2560x1440");

                panel.set_follow_tab(2);
                panel.open_rail_tab(dolly::OverlayPanel::kRailTabFollow, false);
                settle(30);
                capture("51_replay_follow_2560x1440");

                snapshot.stage = true;
                panel.set_rail_mode(1, false);
                settle(12);
                panel.open_rail_tab(dolly::OverlayPanel::kRailTabExport, false);
                settle(30);
                capture("53_stage_export_anim_mod_2560x1440");

                resize_capture_target(3440, 1440);
                settle(20);
                panel.open_rail_tab(dolly::OverlayPanel::kRailTabMap, false);
                settle(30);
                capture("55_stage_map_3440x1440");

                switch_replay_dock();
                panel.open_rail_tab(dolly::OverlayPanel::kRailTabMap, false);
                settle(30);
                capture("54_replay_map_3440x1440");

                panel.set_cam_tab(1);
                panel.open_rail_tab(dolly::OverlayPanel::kRailTabCamera, false);
                settle(30);
                capture("56_replay_camera_shake_3440x1440");

                resize_capture_target(1920, 1080);
                settle(15);
            }
            panel.close_rail_drawers();

            // Verify end-to-end Wave D1 + C8-1 + Map action dispatch (Actions 279..283).
            observed_actions.clear();
            switch_replay_dock();
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabMap, false);
            settle(20);
            activate_in_tab(dolly::OverlayPanel::kRailTabMap, "###map-piece-pick");
            activate_in_tab(dolly::OverlayPanel::kRailTabMap, "All lights off##map-all-lights-off");
            activate_in_tab(dolly::OverlayPanel::kRailTabMap, "All lights off##map-all-lights-off");
            activate_in_tab(dolly::OverlayPanel::kRailTabMap, "Invert minimap##map-invert-minimap");
            panel.close_rail_drawers();
            settle(12);
            panel.set_cam_tab(1);
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabCamera, false);
            settle(20);
            activate_in_tab(dolly::OverlayPanel::kRailTabCamera, "###cam-ps-knock-add");
            panel.close_rail_drawers();
            settle(12);
            panel.set_follow_tab(1);
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabFollow, false);
            settle(20);
            activate_in_tab(dolly::OverlayPanel::kRailTabFollow,
                            "Smooth POV camera##pov-smooth-on");
            panel.close_rail_drawers();
            panel.set_cam_tab(0);
            panel.set_follow_tab(0);
            settle(12);
            snapshot.stage = true;
            panel.set_rail_mode(1, false);
            settle(12);
            panel.open_rail_tab(dolly::OverlayPanel::kRailTabExport, false);
            settle(20);
            activate_in_tab(dolly::OverlayPanel::kRailTabExport, "Export .vpk##anim-mod-export");
            auto saw_action = [&](dolly::EditorAction act) {
                for (const auto& a : observed_actions)
                    if (a.action == act)
                        return true;
                return false;
            };
            require(saw_action(dolly::EditorAction::SetPovSmoothing),
                    "Wave D1: Follow POV smoothing toggle did not emit Action 279");
            require(saw_action(dolly::EditorAction::SetPhysicalShake),
                    "Wave D1: Camera + Knock did not emit Action 280");
            require(saw_action(dolly::EditorAction::SetProjectileFollowV2),
                    "Wave D1: Map Invert minimap did not emit Action 281");
            require(saw_action(dolly::EditorAction::MapEditAction),
                    "Wave D1: Edit map pieces did not emit Action 282");
            require(saw_action(dolly::EditorAction::ExportVnmClipMod),
                    "C8-1: Export .vpk did not emit Action 283");
            panel.close_rail_drawers();

            // Regression: Stage hovered side-rail pills must paint ABOVE #kara-vtools-win
            // and #kara-vnav-win (never sliced behind the floating toolbars).
            {
                snapshot.stage = true;
                panel.set_rail_mode(1, false);
                panel.set_dock_mode(3);
                settle(20);
                auto* scene_pill = ImGui::FindWindowByName("##rail-tab6");
                auto* vtools_win = ImGui::FindWindowByName("##kara-vtools-win");
                auto* vnav_win = ImGui::FindWindowByName("##kara-vnav-win");
                require(scene_pill && vtools_win && vnav_win,
                        "Stage Z-order check: side rail pill or floating toolbar missing");
                auto win_z = [&](ImGuiWindow* target) {
                    for (int wi = 0; wi < ctx->Windows.Size; ++wi)
                        if (ctx->Windows[wi] == target)
                            return wi;
                    return -1;
                };
                io.MousePos = ImVec2(scene_pill->Pos.x + scene_pill->Size.x * 0.5f,
                                     scene_pill->Pos.y + scene_pill->Size.y * 0.5f);
                settle(12);
                require(win_z(scene_pill) > win_z(vtools_win),
                        "Stage Z-order: hovered Scene pill rendered behind #kara-vtools-win");
                capture("57_stage_hover_pill_zorder");

                auto* vp_pill = ImGui::FindWindowByName("##rail-tab14");
                require(vp_pill != nullptr, "Stage Z-order check: Camera viewport pill missing");
                io.MousePos = ImVec2(vp_pill->Pos.x + vp_pill->Size.x * 0.5f,
                                     vp_pill->Pos.y + vp_pill->Size.y * 0.5f);
                settle(12);
                require(win_z(vp_pill) > win_z(vnav_win),
                        "Stage Z-order: hovered Camera viewport pill rendered behind #kara-vnav-win");
                io.MousePos = ImVec2(960.f, 540.f);
                settle(8);
            }

            // Regression: Live take dense stream must render a visible, selectable,
            // deletable strip on the actor's Base/Keys lane (never hidden after Move delete).
            {
                auto dense = std::make_shared<dolly::dense_anim::DenseBundle>();
                dense->sequence = 2;
                dolly::dense_anim::DenseStream ds{};
                ds.uid = dolly::scene_sandbox_stub.items[1].uid; // Haze character
                ds.start_s = 0.5f;
                ds.duration_s = 3.0f;
                ds.fps = 30.0f;
                ds.frame_count = 91;
                ds.bone_hashes = {0x91223344u, 0xD5667788u};
                dense->streams.push_back(std::move(ds));
                dolly::editor_set_dense_anim_snapshot_for_test(dense);
                panel.set_dock_mode(3);
                settle(12);
                capture("58_stage_anim_live_take_strip");
                dolly::editor_set_dense_anim_snapshot_for_test(saved_dense);
                settle(6);
            }

            // Regression + WARP preview: Map drawer clean All lights off + movable vs hide-only
            // baked map chunk UI, plus Stage Scene 3D Text HSV color picker popup parity.
            {
                namespace mer = dolly::map_edit_runtime;
                mer::reset_for_test();
                constexpr std::uintptr_t kFakeBase = 0x7FF600000000ULL;
                mer::set_scene_module_base(kFakeBase);

                struct alignas(16) MiniBounds {
                    float mins[3]{};
                    float p0 = 0.0f;
                    float maxs[3]{};
                    float p1 = 0.0f;
                };
                struct alignas(16) MiniObj {
                    unsigned char raw[0x120]{};
                    MiniBounds b{};
                };
                struct alignas(16) MiniWorld {
                    unsigned char raw[0x100]{};
                };
                struct alignas(16) MiniEntry {
                    float mins[3]{};
                    float p0 = 0.0f;
                    float maxs[3]{};
                    float p1 = 0.0f;
                    std::uint64_t tf = 0;
                    void* obj = nullptr;
                };
                MiniWorld fake_world{};
                MiniObj fake_arch{};
                fake_arch.b.mins[0] = 200.f; fake_arch.b.mins[1] = -200.f; fake_arch.b.mins[2] = 0.f;
                fake_arch.b.maxs[0] = 600.f; fake_arch.b.maxs[1] = 200.f; fake_arch.b.maxs[2] = 300.f;
                *reinterpret_cast<std::uintptr_t*>(fake_arch.raw + 0x00) =
                    kFakeBase + mer::kVtableAggregateObject;
                *reinterpret_cast<MiniBounds**>(fake_arch.raw + mer::kObjectBoundsBlock) =
                    &fake_arch.b;
                *reinterpret_cast<std::uint64_t*>(fake_arch.raw + mer::kObjectFlags) =
                    mer::kObjectFlagVisible;
                *reinterpret_cast<std::uint64_t*>(fake_arch.raw + mer::kObjectTypeFlags) = 0x10ULL;
                *reinterpret_cast<void**>(fake_arch.raw + mer::kObjectWorld) = &fake_world;
                *reinterpret_cast<std::uint32_t*>(fake_arch.raw + mer::kObjectOwner) = mer::kNoOwner;

                MiniEntry entries[1]{};
                entries[0].obj = &fake_arch;
                *reinterpret_cast<std::uint32_t*>(fake_world.raw + mer::kWorldStaticList +
                                                  mer::kWorldListCountOff) = 1u;
                *reinterpret_cast<void**>(fake_world.raw + mer::kWorldStaticList +
                                          mer::kWorldListPtrOff) = entries;

                dolly::map_edit_wire::Config empty_map{};
                mer::sync_desired_with_generation(&empty_map, &fake_world, 1u, nullptr, nullptr,
                                                  nullptr, nullptr, nullptr);
                mer::scan_scene_world(&fake_world, 1u);
                const float arch_pos[3]{400.f, 0.f, 150.f};
                const float arch_sz[3]{400.f, 400.f, 300.f};
                const std::uint64_t arch_key = dolly::map_edit_wire::make_piece_key(
                    dolly::map_edit_wire::kKindPiece, arch_pos, arch_sz);
                require(!mer::is_piece_movable(arch_key),
                        "WARP Map preview: baked CAggregateSceneObject must report hide-only");

                auto map_preview = std::make_shared<dolly::map_edit_wire::Config>();
                map_preview->sequence = 99;
                map_preview->piece_pick_mode = true;
                map_preview->all_lights_off = true;
                map_preview->count = 2;
                // Row 0: movable multi-part prop (not in fake_world -> defaults movable=true).
                auto& r0 = map_preview->rows[0];
                r0.uid = 101;
                r0.kind = dolly::map_edit_wire::kKindPiece;
                r0.piece_key = 0x1122334455667788ULL;
                r0.transformed = true;
                r0.scale = 1.0f;
                r0.pos[0] = 320.f; r0.pos[1] = -80.f; r0.pos[2] = 48.f;
                r0.orig_pos[0] = 280.f; r0.orig_pos[1] = -80.f; r0.orig_pos[2] = 48.f;
                r0.orig_size[0] = 160.f; r0.orig_size[1] = 80.f; r0.orig_size[2] = 72.f;
                std::snprintf(r0.label, sizeof(r0.label), "Sedan prop");
                // Row 1: baked architecture chunk (hide-only!).
                auto& r1 = map_preview->rows[1];
                r1.uid = 102;
                r1.kind = dolly::map_edit_wire::kKindPiece;
                r1.piece_key = arch_key;
                r1.hidden = false;
                r1.scale = 1.0f;
                for (int a = 0; a < 3; ++a) {
                    r1.pos[a] = r1.orig_pos[a] = arch_pos[a];
                    r1.orig_size[a] = arch_sz[a];
                }
                std::snprintf(r1.label, sizeof(r1.label), "Arch wall");

                map_preview->selected_index = 0;
                dolly::editor_set_map_edit_snapshot_for_test(map_preview);
                snapshot.stage = true;
                panel.set_rail_mode(1, false);
                panel.open_rail_tab(dolly::OverlayPanel::kRailTabMap, false);
                settle(30);
                capture("59a_stage_map_movable_selected");

                auto map_baked = std::make_shared<dolly::map_edit_wire::Config>(*map_preview);
                map_baked->selected_index = 1;
                dolly::editor_set_map_edit_snapshot_for_test(map_baked);
                settle(20);
                capture("59b_stage_map_baked_hide_only");
                panel.close_rail_drawers();
                mer::reset_for_test();
                dolly::editor_set_map_edit_snapshot_for_test(saved_map_edit);
                settle(10);

                // Stage Scene 3D Text selected + Light-style HSV Tint color picker popup OPEN.
                const auto saved_cm = dolly::editor_custom_mesh_snapshot();
                auto saved_sb_local = dolly::scene_sandbox_stub;
                auto& sb = dolly::scene_sandbox_stub;
                const std::uint32_t t3d_idx = std::min<std::uint32_t>(sb.count, 3u);
                sb.sequence += 2;
                sb.flags |= dolly::scene_sandbox::kHeaderActive;
                sb.count = t3d_idx + 1;
                sb.selected = int(t3d_idx);
                auto& titem = sb.items[t3d_idx];
                titem = dolly::scene_sandbox::Item{};
                titem.uid = 777;
                titem.flags = dolly::scene_sandbox::kRowVisible |
                              dolly::scene_sandbox::kRowCustomMesh;
                titem.library_index = dolly::scene_sandbox::kText3dIndex;
                titem.position[0] = 240.f; titem.position[1] = 0.f; titem.position[2] = 95.f;
                titem.scale = 1.0f;
                titem.color[0] = 0.95f; titem.color[1] = 0.28f; titem.color[2] = 0.30f;
                std::snprintf(titem.name, sizeof(titem.name), "DOLLY 3D Title");

                auto cm_cfg = std::make_shared<dolly::custom_mesh_wire::Config>();
                cm_cfg->sequence = 12;
                cm_cfg->count = 1;
                auto& mrow = cm_cfg->rows[0];
                mrow.uid = 777;
                mrow.mesh_kind = dolly::custom_mesh_wire::kMeshKindText3d;
                mrow.shader_mode = dolly::custom_mesh_wire::kShaderLitNpr;
                mrow.tint_rgba[0] = 0.95f; mrow.tint_rgba[1] = 0.28f;
                mrow.tint_rgba[2] = 0.30f; mrow.tint_rgba[3] = 1.0f;
                mrow.emissive_rgb[0] = 1.00f; mrow.emissive_rgb[1] = 0.78f;
                mrow.emissive_rgb[2] = 0.25f;
                mrow.emissive_intensity = 0.35f;
                mrow.roughness = 0.45f;
                mrow.text_size = 36.0f;
                mrow.text_extrude = 6.0f;
                mrow.text_bevel = 0.6f;
                std::snprintf(mrow.font_name, sizeof(mrow.font_name), "Impact");
                std::snprintf(mrow.source_text_or_path, sizeof(mrow.source_text_or_path),
                              "DOLLY 3D");
                dolly::editor_set_custom_mesh_snapshot_for_test(cm_cfg);

                panel.kara_section_expand_all();
                panel.open_rail_tab(dolly::OverlayPanel::kRailTabScene, false);
                settle(35);
                scroll_drawer_ratio(dolly::OverlayPanel::kRailTabScene, 0.65f);
                settle(8);
                // Open the 3D Text Tint HSV color picker popup directly (exact same path as click).
                activate_in_tab(dolly::OverlayPanel::kRailTabScene, "##sandbox-mesh-tint-swatch");
                ImGuiWindow* tint_pop = nullptr;
                for (auto* w : ctx->Windows)
                    if (w->Active && (w->Flags & ImGuiWindowFlags_Popup) &&
                        std::strstr(w->Name, "##Popup_"))
                        tint_pop = w;
                require(panel.sandbox_color_popup() && tint_pop != nullptr,
                        "3D Text Tint HSV color picker popup did not open");
                auto win_z_pos = [&](ImGuiWindow* target) {
                    for (int wi = 0; wi < ctx->Windows.Size; ++wi)
                        if (ctx->Windows[wi] == target)
                            return wi;
                    return -1;
                };
                require(win_z_pos(tint_pop) > win_z_pos(find_tab(dolly::OverlayPanel::kRailTabScene)),
                        "3D Text Tint HSV color picker popup rendered behind the Scene drawer");
                require(tint_pop->Pos.x >= 0.f && tint_pop->Pos.y >= 0.f &&
                            tint_pop->Pos.x + tint_pop->Size.x <= 1921.f &&
                            tint_pop->Pos.y + tint_pop->Size.y <= 1081.f,
                        "3D Text Tint HSV color picker popup clipped outside 1080p viewport");
                capture("60_stage_scene_text3d_color_picker");

                panel.close_rail_drawers();
                dolly::editor_set_custom_mesh_snapshot_for_test(saved_cm);
                dolly::scene_sandbox_stub = saved_sb_local;
                settle(10);
            }

            // Frontier D2 Kara UI WARP preview shots + zero-overlap & action assertions:
            //   1. warp_kara_c82_rig_shader     (Stage Rig -> Shader pill + Replay Look Hero shader)
            //   2. warp_kara_c75_weather_volumes (Stage Weather -> Volumes tab)
            //   3. warp_kara_c83_map_sun         (Stage Map -> Sun & Ray Shadows)
            {
                panel.kara_section_reset(-1);
                snapshot.stage = true;
                panel.set_rail_mode(1, false);
                panel.set_dock_mode(3);
                settle(15);

                // 1. C8-2 Stage Rig -> Shader pill (Action 285).
                std::uint32_t hero_uid = 1u;
                for (std::uint32_t i = 0; i < dolly::scene_sandbox_stub.count; ++i) {
                    if (dolly::scene_sandbox_stub.items[i].rig()) {
                        hero_uid = dolly::scene_sandbox_stub.items[i].uid;
                        break;
                    }
                }
                {
                    auto al_cfg = std::make_shared<dolly::actor_look_wire::Config>();
                    al_cfg->sequence = 10;
                    al_cfg->count = 2;
                    al_cfg->rows[0] = dolly::actor_look_wire::preset_row(
                        dolly::actor_look_wire::kPresetCelNpr, hero_uid);
                    al_cfg->rows[1] = dolly::actor_look_wire::preset_row(
                        dolly::actor_look_wire::kPresetRimLit,
                        dolly::actor_look_wire::kUidAllHeroes);
                    dolly::editor_set_actor_look_for_test(al_cfg);
                }
                panel.open_rail_tab(dolly::OverlayPanel::kRailTabRig, false);
                settle(30);
                activate_in_tab(dolly::OverlayPanel::kRailTabRig, "Shader##rig-section-shader");
                settle(25);
                require(panel.sandbox_pose_section() == 7,
                        "C8-2: Stage Rig Shader pill did not activate pose section 7");
                const ImVec4 rig_hdr = panel.rail_rig_header_rect();
                const ImVec4 face_pill = panel.sandbox_rig_rect(8);
                const ImVec4 shader_pill = panel.sandbox_rig_rect(38);
                require(non_empty(shader_pill) && shader_pill.x >= rig_hdr.x - 0.5f &&
                            shader_pill.z <= rig_hdr.z + 0.5f &&
                            std::abs(shader_pill.y - face_pill.y) <= 1.5f &&
                            shader_pill.x >= face_pill.z - 1.5f,
                        "C8-2: Shader pill misaligned or spilled outside 360dp Rig column");
                const ImVec4 rig_r = panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabRig);
                require(rect_w(rig_r) > 360.f && rect_h(rig_r) > 300.f && rig_r.w <= 1069.f,
                        "C8-2: Stage Rig Shader drawer out of 1080p bounds");
                capture("warp_kara_c82_rig_shader");

                observed_actions.clear();
                activate_in_tab(dolly::OverlayPanel::kRailTabRig, "Chrome##rig-shd-pre-2");
                bool saw_rig_shader = false;
                for (const auto& a : observed_actions) {
                    if (a.action == dolly::EditorAction::SetActorLook &&
                        a.value == double(dolly::actor_look_wire::kOpSetPreset) &&
                        a.pose[0] == double(hero_uid) &&
                        a.pose[1] == double(dolly::actor_look_wire::kPresetChrome))
                        saw_rig_shader = true;
                }
                require(saw_rig_shader,
                        "C8-2: Stage Rig Shader preset did not emit Action 285 with exact uid/preset");
                panel.close_rail_drawers();
                settle(12);

                // Verify Replay Look -> Hero shader collapsible section targets uid 0.
                switch_replay_dock();
                panel.kara_section_set_collapsed(44, false, 0); // LookHeroShader
                panel.open_rail_tab(dolly::OverlayPanel::kRailTabLook, false);
                settle(30);
                observed_actions.clear();
                activate_in_tab(dolly::OverlayPanel::kRailTabLook, "Cel##look-shd-pre-1");
                bool saw_replay_shader = false;
                for (const auto& a : observed_actions) {
                    if (a.action == dolly::EditorAction::SetActorLook &&
                        a.value == double(dolly::actor_look_wire::kOpSetPreset) &&
                        a.pose[0] == 0.0 &&
                        a.pose[1] == double(dolly::actor_look_wire::kPresetCelNpr))
                        saw_replay_shader = true;
                }
                require(saw_replay_shader,
                        "C8-2: Replay Look Hero shader did not emit Action 285 for All Heroes (uid=0)");
                panel.close_rail_drawers();
                settle(12);

                // 2. C8-3 Stage Map -> Sun & Ray Shadows (Action 287).
                snapshot.stage = true;
                panel.set_rail_mode(1, false);
                panel.set_dock_mode(3);
                settle(12);
                {
                    auto sun_cfg = std::make_shared<dolly::dxr_sun_wire::Config>(
                        dolly::dxr_sun_wire::preset_config(dolly::dxr_sun_wire::kPresetGolden,
                                                           true));
                    sun_cfg->sequence = 10;
                    dolly::editor_set_dxr_sun_for_test(sun_cfg);
                }
                panel.kara_section_set_collapsed(40, true, 1);  // MapPieces
                panel.kara_section_set_collapsed(41, true, 1);  // MapLamps
                panel.kara_section_set_collapsed(45, false, 1); // MapSun
                panel.open_rail_tab(dolly::OverlayPanel::kRailTabMap, false);
                settle(35);
                const ImVec4 sun_r = panel.rail_drawer_rect(dolly::OverlayPanel::kRailTabMap);
                require(rect_w(sun_r) > 360.f && rect_h(sun_r) > 300.f && sun_r.w < 735.f,
                        "C8-3: Stage Map Sun & Ray Shadows drawer overlapped Anim timeline at 1080p");
                capture("warp_kara_c83_map_sun");

                observed_actions.clear();
                activate_in_tab(dolly::OverlayPanel::kRailTabMap, "Noon##map-sun-pre-2");
                bool saw_sun_preset = false;
                for (const auto& a : observed_actions) {
                    if (a.action == dolly::EditorAction::SetDxrSun &&
                        a.value == double(dolly::dxr_sun_wire::kOpSetPreset) &&
                        a.pose[0] == double(dolly::dxr_sun_wire::kPresetNoon) &&
                        a.pose[1] == 1.0)
                        saw_sun_preset = true;
                }
                require(saw_sun_preset,
                        "C8-3: Map Sun & Ray Shadows Noon pill did not emit Action 287 kOpSetPreset");
                panel.close_rail_drawers();
                settle(10);
            }
        }

        panel.kara_section_reset(-1);
        panel.close_rail_drawers();
        snapshot.stage = false;
        settle(10);
    }

    if (device) {
        if (background)
            reinterpret_cast<ID3D11ShaderResourceView*>(background)->Release();
        ImGui_ImplDX11_Shutdown();
        view->Release();
        target->Release();
        context->Release();
        device->Release();
    }
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
    snapshot = saved_snapshot;
    observed_actions = saved_actions;
    dolly::scene_sandbox_stub = *saved_stub;
    sr::rig_info_stub = saved_info;
    dolly::rig_pose_stub = saved_poses;
    dolly::anim_audio_stub = saved_audio;
    dolly::anim_bus_stub = saved_bus;
    dolly::editor_set_anim_layers_snapshot_for_test(saved_layers);
    dolly::editor_set_dense_anim_snapshot_for_test(saved_dense);
    dolly::editor_set_phys_shake_config_for_test(&saved_phys_shake);
    dolly::editor_set_pov_smooth_config_for_test(&saved_pov_smooth);
    dolly::editor_set_proj_follow_v2_config_for_test(&saved_proj_v2);
    dolly::editor_set_map_edit_snapshot_for_test(saved_map_edit);
    dolly::editor_set_actor_look_for_test(saved_actor_look);
    dolly::editor_set_dxr_sun_for_test(saved_dxr_sun);
    dolly::fx_filter_stub = saved_fx;
    dolly::demo_workspace_stub = saved_ws;
    dolly::preview_replay_events_hook = saved_ev_hook;
    dolly::preview_lite_info_hook = saved_lite_hook;
    dolly::preview_roster_hook = saved_ros_hook;
    std::printf("Kara overlay spec (v2: FX in Stage, cross-edge drag, checkbox >=3:1 rim, "
                "A1/A2/A4/A5/A7/A18 motion, legacy INI migration) passed.\n");
}
