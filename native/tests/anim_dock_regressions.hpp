#pragma once
// The bottom dock's Anim mode, at 720p, 1080p, 1440p and 4K:
//  - one Replay | Campaths | Curves | Anim pill strip in every mode, with no
//    overlap between the pills, the Curves divider / groups and Play
//    cinematic;
//  - the Anim toolbar fits the dock in one row with no overlaps;
//  - a ruler drag scrubs through the runtime override (no action) and the
//    release commits the playhead once;
//  - a diamond click selects the key and jumps the playhead; a diamond drag
//    and a clip-bar drag each send exactly one retime / edit action;
//  - + Key Pose captures the selected character at the playhead, Delete
//    removes the selected key, and Escape clears every override;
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
            sr::ClipRow run, melee;
            run.id = 0x1001;
            run.name = "Item Run N";
            run.duration = 0.6f;
            melee.id = 0x1002;
            melee.name = "Melee Quick 1";
            melee.duration = 0.67f;
            catalog->rows = {run, melee};
            catalog->own_count = 2;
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
        timeline->strips = {run, melee};
        an::PoseKey look;
        look.uid = 2;
        look.time = 1.4f;
        look.pose.set_detail(dolly::rig::Detail::LookAt, 1);
        timeline->poses = {look};
        an::MoveKey slide;
        slide.uid = 1;
        slide.time = 0.0f;
        an::MoveKey slid = slide;
        slid.time = 2.2f;
        slid.position[0] = 120.0f;
        timeline->moves = {slide, slid};
        dolly::anim_timeline_stub = timeline;
        sr::anim_clock_stub = {};
        sr::anim_clock_stub.active = true;
        sr::anim_clock_stub.duration = 4.0f;
        sr::anim_clock_stub.loop = true;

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
        auto activate = [&](const char* id) {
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
        if (output && config.size.x == 1920) {
            D3D_FEATURE_LEVEL level{};
            require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                                nullptr, 0, D3D11_SDK_VERSION, &device, &level,
                                                &context)),
                    "Anim dock capture WARP device failed");
            require(ImGui_ImplDX11_Init(device, context), "Anim dock capture renderer failed");
            ImGui_ImplDX11_NewFrame();
            background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(device));
            require(background != 0, "Anim dock capture background missing");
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

        // 1. One pill strip in Replay and Curves, clear of what follows it.
        auto pills_clear = [&](const char* mode, float next_x) {
            auto* bar = find("##lite-timeline");
            require(bar != nullptr, "Anim dock: bottom dock window missing");
            for (unsigned i = 0; i < 4; ++i) {
                const ImVec4 pill = panel.dock_mode_rect(i);
                require(!empty(pill), "Anim dock: a mode pill is missing");
                require(pill.x >= bar->Pos.x && pill.z <= bar->Pos.x + bar->Size.x,
                        "Anim dock: a mode pill leaves the dock");
                for (unsigned j = i + 1; j < 4; ++j)
                    require(!overlap(pill, panel.dock_mode_rect(j)),
                            "Anim dock: two mode pills overlap");
            }
            if (panel.dock_mode_rect(3).z > bar->Pos.x + next_x * s + .5f) {
                std::fprintf(stderr, "%s %s: Anim pill ends %.1f, next starts %.1f\n", config.tag,
                             mode, panel.dock_mode_rect(3).z, bar->Pos.x + next_x * s);
                require(false, "Anim dock: the Anim pill runs into the controls after it");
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
        require(dock != nullptr && std::abs(dock->Size.y - 230.0f * s) <= 1.0f,
                "Anim dock: the dock is not 230 px tall");
        require(dock->Pos.y + dock->Size.y <= config.size.y,
                "Anim dock: the dock leaves the screen");

        // 2. The toolbar: one row, no overlaps, inside the dock.
        const ImVec4 area = panel.anim_rect(0);
        for (unsigned i = 1; i <= 8; ++i) {
            const ImVec4 r = panel.anim_rect(i);
            require(!empty(r), "Anim dock: a toolbar control is missing");
            require(r.x >= area.x && r.z <= area.z && r.y >= area.y && r.w <= area.w,
                    "Anim dock: a toolbar control leaves the dock");
            for (unsigned pill = 0; pill < 4; ++pill)
                require(!overlap(r, panel.dock_mode_rect(pill)),
                        "Anim dock: a toolbar control overlaps a mode pill");
            for (unsigned j = i + 1; j <= 8; ++j)
                require(!overlap(r, panel.anim_rect(j)), "Anim dock: two toolbar controls overlap");
        }
        const ImVec4 ruler = panel.anim_rect(9), lanes = panel.anim_rect(10);
        require(!empty(ruler) && !empty(lanes) && ruler.w <= lanes.y + 1.0f &&
                    lanes.w <= area.w,
                "Anim dock: ruler and lanes out of place");
        const float x0 = ruler.x, x1 = ruler.z;
        auto x_at = [&](double time) { return x0 + float(time / 4.0) * (x1 - x0); };
        auto y_at = [&](float design) { return dock->Pos.y + design * s; };
        capture("anim_dock_ui_warp");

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
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline &&
                    observed_actions[0].pose[0] == 1 &&
                    std::abs(observed_actions[0].pose[1] - 2.0) < 0.02,
                "Anim dock: the release did not commit the playhead once");
        sr::anim_clock_stub.time = 2.0;
        settle(2);

        // 4. Diamond: a click selects and jumps; a drag retimes in one action.
        const float pose_y = y_at(140.0f);  // Abrams' Pose lane centre
        observed_actions.clear();
        move(ImVec2(x_at(1.4), pose_y));
        button(0, true);
        button(0, false);
        require(panel.anim_selection_kind() == 2 && panel.anim_selection_index() == 0,
                "Anim dock: a diamond click did not select the pose key");
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneAnimTimeline &&
                    std::abs(observed_actions[0].pose[1] - 1.4) < 0.01,
                "Anim dock: a diamond click did not jump the playhead");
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

        // 5. Clip bar: a body drag moves the melee in one edit action.
        const float clip_y = y_at(115.0f);  // Abrams' Clip lane centre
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
        activate("Delete###anim-delete");
        require(!observed_actions.empty() &&
                    observed_actions.back().action == dolly::EditorAction::SceneAnimClip &&
                    observed_actions.back().value == 1 && observed_actions.back().pose[0] == 2,
                "Anim dock: Delete did not remove the selected strip");
        require(panel.anim_selection_kind() == 0, "Anim dock: Delete kept the selection");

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
        // Back to Replay: the 188 px dock returns.
        activate("Replay");
        require(panel.timeline_mode() == 0, "Anim dock: Replay did not return");

        if (device) {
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
        sr::clip_catalog_stub = saved_catalog;
        dolly::anim_timeline_stub.reset();
        sr::anim_clock_stub = {};
        std::printf("Anim dock %s: 4 mode pills clear of Play cinematic and the Curves groups, "
                    "one-row toolbar, scrub, diamond select / retime, clip drag, + Key Pose, "
                    "Delete and Escape passed.\n",
                    config.tag);
    }
}
