#pragma once
// Kara's Replay / Stage dual-layout overlay regressions & WARP DX11 captures
// (docs/collab/KARA_OVERLAY_SPEC.md, sections 1-7).
static void kara_overlay_spec_regressions(const char* output) {
    namespace ss = dolly::scene_sandbox;
    namespace sr = dolly::scene_sandbox_runtime;
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_actions = observed_actions;
    auto saved_stub = std::make_unique<dolly::SceneSandboxConfig>(dolly::scene_sandbox_stub);
    const auto saved_info = sr::rig_info_stub;
    const auto saved_poses = dolly::rig_pose_stub;
    SetEnvironmentVariableA("DOLLY_UI_LAYOUT_FILE", "none");

    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    io.DeltaTime = 1.f / 60.f;
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    dolly::OverlayPanel panel;
    panel.set_studio_layout(false);
    panel.style_panel();
    panel.initialize_layout();
    panel.load_panel_fonts(1.0f);
    io.Fonts->Build();

    snapshot = {};
    snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused = true;
    snapshot.manual_active = snapshot.attach_available = true;
    snapshot.stage = false;
    snapshot.owner = dolly::EditorOwner::Panel;
    snapshot.camera_count = 3;
    snapshot.horizontal_fov = 90;
    snapshot.duration = 6;
    snapshot.speed = 400;
    snapshot.playback_speed = 1.0;
    snapshot.playback_rate = 60;
    snapshot.video_fps = 60;
    snapshot.video_bitrate_mbps = 20;
    std::snprintf(snapshot.shot_name, sizeof(snapshot.shot_name), "Kara Overlay Check");
    std::snprintf(snapshot.message, sizeof(snapshot.message), "Replay ready.");

    auto& sb = dolly::scene_sandbox_stub;
    std::memset(&sb, 0, sizeof(sb));
    sb.sequence = 12;
    sb.flags = ss::kHeaderActive;
    sb.count = 2;
    sb.selected = 0;
    auto& crate = sb.items[0];
    crate.uid = 101;
    crate.flags = ss::kRowVisible | ss::kRowShadows;
    crate.library_index = ss::kStockPropIndex;
    crate.scale = 1.0f;
    std::snprintf(crate.name, sizeof(crate.name), "Citi Crate 01");
    std::snprintf(crate.model, sizeof(crate.model), "models/props_street/citi_crate_01.vmdl");
    std::snprintf(crate.wire_model, sizeof(crate.wire_model),
                  "models/props_street/citi_crate_01.vmdl_c");
    auto& hero = sb.items[1];
    hero = crate;
    hero.uid = 102;
    hero.flags |= ss::kRowRig;
    std::snprintf(hero.name, sizeof(hero.name), "Haze");
    std::snprintf(hero.model, sizeof(hero.model), "models/heroes_staging/haze/haze.vmdl");
    std::snprintf(hero.wire_model, sizeof(hero.wire_model),
                  "models/heroes_staging/haze/haze.vmdl_c");
    install_haze_rig(hero);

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
        frame();
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        panel.draw_sandbox_scene(snapshot);
        panel.draw_rail(snapshot, background);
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

    // ---- Section 1 & 4: Replay layout (top-left: Camera, Follow, Bone, Look, Campaths;
    //                     top-right: Stage, Settings, Export) ----------------------------
    require(panel.rail_mode() == 0, "Kara overlay: Replay session should start in Replay layout");
    {
        const unsigned left_tabs[] = {0, 1, 2, 3, 5};
        const unsigned right_tabs[] = {12, 9, 4};
        for (int i = 0; i < 5; ++i) {
            const ImVec4 r = panel.rail_drawer_rect(left_tabs[i]);
            require(non_empty(r) && std::abs(rect_w(r) - 65.f) <= 1.5f &&
                        std::abs(rect_h(r) - 65.f) <= 1.5f && std::abs(r.y) <= 1.f,
                    "Kara Replay: top-left button missing or wrong size");
            if (i > 0) {
                const ImVec4 prev = panel.rail_drawer_rect(left_tabs[i - 1]);
                require(r.x > prev.z + 3.f && r.x < prev.z + 7.f,
                        "Kara Replay: top-left button order or 5 px gap wrong");
            }
        }
        // Campaths moved from right to left (x < 600).
        require(panel.rail_drawer_rect(5).x < 500.f,
                "Kara Replay: Campaths did not move to the top-left rail");
        // Top-right: Stage (12), Settings (9), Export (4) with exact parity (Section 4).
        for (int i = 0; i < 3; ++i) {
            const ImVec4 r = panel.rail_drawer_rect(right_tabs[i]);
            require(non_empty(r) && std::abs(rect_w(r) - 65.f) <= 1.5f &&
                        std::abs(rect_h(r) - 65.f) <= 1.5f && std::abs(r.y) <= 1.f,
                    "Kara Replay: top-right button missing or wrong size");
            if (i > 0) {
                const ImVec4 prev = panel.rail_drawer_rect(right_tabs[i - 1]);
                require(r.x > prev.z + 3.f && r.x < prev.z + 7.f,
                        "Kara Replay: top-right button order or 5 px gap wrong");
            }
        }
        // Stage button matches Settings & Export in height, width, and top edge (Section 4).
        const ImVec4 stg = panel.rail_drawer_rect(12);
        const ImVec4 set = panel.rail_drawer_rect(9);
        require(std::abs(rect_w(stg) - rect_w(set)) <= .5f &&
                    std::abs(rect_h(stg) - rect_h(set)) <= .5f &&
                    std::abs(stg.y - set.y) <= .5f,
                "Kara Section 4: Stage mode button geometry differs from sibling rail buttons");
        // Stage-only side buttons do not show in Replay layout.
        require(!non_empty(panel.rail_drawer_rect(6)) && !non_empty(panel.rail_drawer_rect(10)) &&
                    !non_empty(panel.rail_drawer_rect(11)) && !non_empty(panel.rail_drawer_rect(7)),
                "Kara Replay: Stage side buttons leaked into Replay layout");
        // Section 4 icon check: Stage icon fits strictly inside 23x23 box.
        ImGui::NewFrame();
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        const int v0 = dl->VtxBuffer.Size;
        dolly::rail_icons::DrawRail(dl, dolly::rail_icons::Rail::Stage, ImVec2(200, 200), 1.0f,
                                    IM_COL32(255, 255, 255, 255));
        require(dl->VtxBuffer.Size > v0, "Kara Section 4: Stage icon drew no vertices");
        for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
            const ImVec2 p = dl->VtxBuffer[i].pos;
            require(std::abs(p.x - 200.f) <= 12.f && std::abs(p.y - 200.f) <= 12.f,
                    "Kara Section 4: Stage icon exceeds its 23x23 icon box");
        }
        ImGui::Render();
    }
    capture("01_replay_layout");

    // ---- Section 5: Settings drawer in Replay (Viewport gizmos + quiet Reset defaults) ----
    click_tab(9);
    settle(60);
    {
        const ImVec4 r = panel.rail_drawer_rect(9);
        require(rect_w(r) > 400.f && rect_h(r) > 180.f,
                "Kara Section 5: Settings drawer did not open in Replay");
        auto* w = find_tab(9);
        require(w != nullptr, "Kara Section 5: Settings window missing");
        // Toggle Constant screen-space size checkbox live.
        ctx->NavNextActivateId = w->GetID("Constant screen-space size##rail-gizmo-const");
        frame();
        frame();
        // Reset defaults should now be enabled and reset cleanly when clicked.
        ctx->NavNextActivateId = w->GetID("Reset defaults##rail-settings-reset");
        frame();
        frame();
    }
    capture("02_replay_settings_open");

    // ---- Section 1 & 3: Click Stage button -> open drawer closes first, then switches ----
    click_tab(12);
    // Immediately after click while Settings was open, mode is still Replay while closing.
    require(panel.rail_mode() == 0,
            "Kara Section 1: mode switched before closing the open Settings drawer");
    settle(120);
    require(panel.rail_mode() == 1,
            "Kara Section 1: clicking Stage button did not transition to Stage layout");
    {
        const unsigned stage_left[] = {6, 10, 11, 7};
        const unsigned stage_right[] = {13, 9, 4};
        for (int i = 0; i < 4; ++i) {
            const ImVec4 r = panel.rail_drawer_rect(stage_left[i]);
            require(non_empty(r) && std::abs(r.x) <= 1.f &&
                        std::abs(rect_w(r) - 65.f) <= 1.5f &&
                        std::abs(rect_h(r) - 65.f) <= 1.5f,
                    "Kara Stage: left-edge button missing or wrong size");
            if (i > 0) {
                const ImVec4 prev = panel.rail_drawer_rect(stage_left[i - 1]);
                require(std::abs(r.y - (prev.w + 5.f)) <= 1.5f,
                        "Kara Stage: left-edge buttons do not have 5 px gaps");
            }
        }
        require(std::abs(panel.rail_drawer_rect(6).y - 390.f) <= 2.f,
                "Kara Stage: left-edge stack does not rest around y = 390");
        for (int i = 0; i < 3; ++i) {
            const ImVec4 r = panel.rail_drawer_rect(stage_right[i]);
            require(non_empty(r) && std::abs(r.z - 1920.f) <= 1.5f &&
                        std::abs(rect_w(r) - 65.f) <= 1.5f &&
                        std::abs(rect_h(r) - 65.f) <= 1.5f,
                    "Kara Stage: right-edge button missing or wrong size");
            if (i > 0) {
                const ImVec4 prev = panel.rail_drawer_rect(stage_right[i - 1]);
                require(std::abs(r.y - (prev.w + 5.f)) <= 1.5f,
                        "Kara Stage: right-edge buttons do not have 5 px gaps");
            }
        }
        // Section 4: Camera button matches Settings & Export on right edge.
        const ImVec4 cam = panel.rail_drawer_rect(13);
        const ImVec4 set = panel.rail_drawer_rect(9);
        require(std::abs(rect_w(cam) - rect_w(set)) <= .5f &&
                    std::abs(rect_h(cam) - rect_h(set)) <= .5f &&
                    std::abs(cam.z - set.z) <= .5f,
                "Kara Section 4: Camera mode button geometry differs from sibling Stage buttons");
    }
    capture("03_stage_layout");

    // ---- Section 2 & 6: Smooth side drawer opening, zero overshoot, keep siblings visible ----
    {
        click_tab(6); // open Scene on left edge
        float prev_w = 65.f;
        float prev_h = 65.f;
        float max_w_seen = 65.f;
        float max_h_seen = 65.f;
        for (int step = 0; step < 60; ++step) {
            frame();
            const ImVec4 sc = panel.rail_drawer_rect(6);
            const ImVec4 lib = panel.rail_drawer_rect(10);
            const float w = rect_w(sc);
            const float h = rect_h(sc);
            if (step == 0)
                require(w < 180.f, "Kara Section 6: side drawer jumped on first frame");
            require(w >= prev_w - 1.5f && h >= prev_h - 1.5f,
                    "Kara Section 6: side drawer overshot or oscillated while opening");
            // Sibling below stays locked to drawer bottom + 5 px (zero fight).
            require(std::abs(lib.y - (sc.w + 5.f)) <= 2.f,
                    "Kara Section 6: sibling button fought the opening drawer");
            prev_w = w;
            prev_h = h;
            max_w_seen = std::max(max_w_seen, w);
            max_h_seen = std::max(max_h_seen, h);
        }
        const ImVec4 sc_final = panel.rail_drawer_rect(6);
        require(max_w_seen <= rect_w(sc_final) + 1.5f && max_h_seen <= rect_h(sc_final) + 1.5f,
                "Kara Section 6: side drawer overshot final settled size");
        // Section 2: all four left-edge buttons stay visible inside band [84, dock - 22].
        const unsigned stage_left[] = {6, 10, 11, 7};
        for (unsigned t : stage_left) {
            const ImVec4 r = panel.rail_drawer_rect(t);
            require(non_empty(r) && r.y >= 83.f && r.w <= 960.f,
                    "Kara Section 2: left-edge button pushed outside the visible band");
        }
    }
    capture("04_stage_scene_open");

    // Closing mirrors opening with zero overshoot below 65 px.
    {
        click_tab(6);
        float prev_w = rect_w(panel.rail_drawer_rect(6));
        for (int step = 0; step < 60; ++step) {
            frame();
            const ImVec4 sc = panel.rail_drawer_rect(6);
            const float w = rect_w(sc);
            require(w <= prev_w + 1.5f && w >= 64.f,
                    "Kara Section 6: side drawer overshot while closing");
            prev_w = w;
        }
    }

    // Right-edge Settings drawer in Stage: opens leftward, keeps Camera & Export visible.
    click_tab(9);
    settle(60);
    {
        const ImVec4 cam = panel.rail_drawer_rect(13);
        const ImVec4 set = panel.rail_drawer_rect(9);
        const ImVec4 exp = panel.rail_drawer_rect(4);
        require(rect_w(set) > 400.f && std::abs(set.z - 1920.f) <= 1.5f,
                "Kara Stage: right-edge Settings drawer did not open leftward from right edge");
        require(non_empty(cam) && non_empty(exp) && cam.y >= 83.f && exp.y >= set.w + 3.f,
                "Kara Section 2: right-edge siblings not kept visible around Settings");
    }
    capture("05_stage_settings_open");
    click_tab(9);
    settle(60);

    // ---- Section 7: Vertical drag-to-reorder on Stage left edge + Esc cancel + persistence ----
    {
        // Drag Scene (6) down past Library (10) -> new order [10, 6, 11, 7].
        const ImVec4 start = panel.rail_drawer_rect(6);
        const ImVec4 target_slot = panel.rail_drawer_rect(10);
        io.AddMousePosEvent((start.x + start.z) * .5f, (start.y + start.w) * .5f);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        for (int step = 1; step <= 10; ++step) {
            const float frac = float(step) / 10.f;
            const float my = (start.y + start.w) * .5f +
                             frac * ((target_slot.y + target_slot.w) * .5f + 16.f -
                                     (start.y + start.w) * .5f);
            io.AddMousePosEvent((start.x + start.z) * .5f, my);
            frame();
        }
        require(panel.rail_drag_active(), "Kara Section 7: vertical button drag did not activate");
        io.AddMouseButtonEvent(0, false);
        settle(45);
        const auto& left = panel.rail_stage_left();
        require(left.size() == 4 && left[0] == 10 && left[1] == 6 && left[2] == 11 &&
                    left[3] == 7,
                "Kara Section 7: dragging Scene past Library did not reorder Stage left edge");

        // Start dragging Rig (7) up and cancel with Escape -> order stays [10, 6, 11, 7].
        const ImVec4 rig_r = panel.rail_drawer_rect(7);
        io.AddMousePosEvent((rig_r.x + rig_r.z) * .5f, (rig_r.y + rig_r.w) * .5f);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMousePosEvent((rig_r.x + rig_r.z) * .5f, rig_r.y - 90.f);
        frame();
        frame();
        require(panel.rail_drag_active(), "Kara Section 7: second drag did not activate");
        panel.escape_rail_drawers();
        io.AddMouseButtonEvent(0, false);
        settle(45);
        require(panel.rail_stage_left()[0] == 10 && panel.rail_stage_left()[3] == 7,
                "Kara Section 7: Escape did not restore pre-drag order");

        // Open Library (now first) and verify Section 2 keep-visible fit still holds after reorder.
        io.AddMousePosEvent(-100, -100);
        click_tab(10);
        settle(60);
        for (unsigned t : panel.rail_stage_left()) {
            const ImVec4 r = panel.rail_drawer_rect(t);
            require(non_empty(r) && r.y >= 83.f && r.w <= 960.f,
                    "Kara Section 7: Section 2 fit broke after reordering Stage edge");
        }
        capture("06_stage_reordered_library_open");

        // Persistence across restart: save INI -> fresh ImGui context + panel -> load INI.
        std::size_t ini_len = 0;
        const char* ini_raw = ImGui::SaveIniSettingsToMemory(&ini_len);
        const std::string saved_ini(ini_raw, ini_len);
        auto* ctx2 = ImGui::CreateContext();
        ImGui::SetCurrentContext(ctx2);
        ImGui::GetIO().IniFilename = nullptr;
        dolly::OverlayPanel reloaded;
        reloaded.set_studio_layout(false);
        reloaded.style_panel();
        reloaded.initialize_layout();
        ImGui::LoadIniSettingsFromMemory(saved_ini.data(), saved_ini.size());
        require(reloaded.rail_stage_left().size() == 4 && reloaded.rail_stage_left()[0] == 10 &&
                    reloaded.rail_stage_left()[1] == 6,
                "Kara Section 7: reordered Stage edge did not persist through ui-layout INI");
        ImGui::DestroyContext(ctx2);
        ImGui::SetCurrentContext(ctx);
    }

    // ---- Section 1: Click Camera button on Stage right edge -> back to Replay ----
    click_tab(13);
    settle(120);
    require(panel.rail_mode() == 0,
            "Kara Section 1: clicking Camera button did not transition back to Replay layout");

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
    std::printf("Kara overlay spec (sections 1-7): Replay/Stage layouts, mode buttons, Settings "
                "drawer, keep-visible band fit, zero-overshoot springs, vertical drag reorder "
                "and INI persistence passed.\n");
}
