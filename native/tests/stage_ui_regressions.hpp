#pragma once
// Stage mode's top drawers and the Rig drawer at 1080p (WARP proof captures
// when `output` is set):
//  - Camera: "Stage and shot", no replay tick stepper, a Timescale dropdown
//    that still sends SetPlaybackSpeed, and no "Show game HUD during replay";
//  - Follow: a Kara notice and inert controls (Preview Follow sends nothing);
//  - Bone camera: a Kara notice and inert controls (no attach action);
//  - Export: one calm card, Camera path only (no Player POV even when the
//    config still asks for it), Blender scene export enabled, the .jsx / .usda / .wav
//    files toggling behind "Camera & audio files", and EXR / Clean World plate
//    shown only under their own pass;
//  - Rig: the header Reset sends one whole-pose reset (action 171), then shows
//    the reset at once (the button rests until the publication moves on)
//    while the Anim timeline keeps its clip strips.
//  - Stage FX: the Anim dock's FX sub-lane and Stage FX lane with + FX, strip
//    selection and Delete (193), and Browse FX adding a row at the playhead
//    (192).
static void stage_ui_captures(const char* output) {
    namespace ss = dolly::scene_sandbox;
    namespace sr = dolly::scene_sandbox_runtime;
    namespace an = dolly::anim;
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_actions = observed_actions;
    auto saved_stub = std::make_unique<dolly::SceneSandboxConfig>(dolly::scene_sandbox_stub);
    const auto saved_info = sr::rig_info_stub;
    const auto saved_poses = dolly::rig_pose_stub;
    const auto saved_timeline = dolly::anim_timeline_stub;
    const auto saved_catalog = sr::clip_catalog_stub;
    const auto saved_clock = sr::anim_clock_stub;
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    io.DeltaTime = 1.f / 60;
    io.IniFilename = nullptr;
    dolly::OverlayPanel panel;
    panel.style_panel();
    panel.kara_section_expand_all();
    panel.load_panel_fonts(1.0f);
    io.Fonts->Build();

    snapshot = {};
    snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused = true;
    snapshot.manual_active = true;
    snapshot.stage = true;
    snapshot.owner = dolly::EditorOwner::Panel;
    snapshot.camera_count = 4;
    snapshot.horizontal_fov = 90;
    snapshot.duration = 8;
    snapshot.speed = 400;
    snapshot.playback_speed = .25;
    snapshot.playback_rate = 60;
    snapshot.pose = {-180, 0, 110, 10, 0, 0, 1.0};
    // Replay-only features the build offers: a stage must still keep them off.
    snapshot.follow_available = snapshot.attach_available = true;
    snapshot.replay_show_hud = true;
    // Export: a config left on Player POV from a replay, both camera files on,
    // a fixed-step 0.25x take.
    snapshot.video_pov = true;
    snapshot.pov_duration = 5;
    snapshot.video_fps = 60;
    snapshot.video_bitrate_mbps = 20;
    snapshot.video_fixed_step = true;
    snapshot.video_speed = .25;
    snapshot.video_ae_camera = snapshot.video_usd_camera = true;
    std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Stage ready.");

    // A crate and Haze (posed, with two Anim timeline clips).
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
    hero.uid = 5;
    hero.flags |= ss::kRowRig;
    hero.position[0] = 260.0f;
    hero.position[1] = -40.0f;
    hero.position[2] = 0.0f;
    hero.angles[1] = 180.0f;
    std::snprintf(hero.name, sizeof(hero.name), "Haze");
    std::snprintf(hero.model, sizeof(hero.model), "models/heroes_staging/haze/haze.vmdl");
    std::snprintf(hero.wire_model, sizeof(hero.wire_model),
                  "models/heroes_staging/haze/haze.vmdl_c");
    install_haze_rig(hero);
    {
        auto catalog = std::make_shared<sr::ClipCatalog>();
        catalog->model = hero.model;
        catalog->ready = true;
        sr::ClipRow run, melee;
        run.id = 0x1001;
        run.name = "Item Run N";
        run.duration = 0.6f;
        run.frames = 19;
        run.looping = true;
        melee.id = 0x1002;
        melee.name = "Melee Light A";
        melee.duration = 0.67f;
        melee.frames = 21;
        melee.category = 4;
        catalog->rows = {run, melee};
        catalog->own_count = 2;
        sr::clip_catalog_stub = catalog;
    }
    auto timeline = std::make_shared<an::Timeline>();
    timeline->sequence = 2;
    timeline->duration = 4.0f;
    timeline->loop = true;
    an::Strip run;
    run.uid = hero.uid;
    run.clip_id = 0x1001;
    run.start = 0.0f;
    run.length = 1.2f;
    an::Strip melee = run;
    melee.clip_id = 0x1002;
    melee.start = 1.05f;
    melee.length = 1.6f;
    melee.loop = false;
    timeline->strips = {run, melee};
    dolly::anim_timeline_stub = timeline;
    sr::anim_clock_stub = {};
    sr::anim_clock_stub.active = true;
    sr::anim_clock_stub.running = true;
    sr::anim_clock_stub.duration = 4.0f;
    sr::anim_clock_stub.loop = true;

    ImTextureID background = 0;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    ID3D11Texture2D* target = nullptr;
    ID3D11RenderTargetView* view = nullptr;
    D3D11_TEXTURE2D_DESC desc{};
    // The viewport guides draw under the rail, as in the overlay.
    bool show_guides = false;
    auto frame = [&] {
        if (device)
            ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        if (show_guides)
            panel.draw_framing_grid(snapshot);
        if (snapshot.owner == dolly::EditorOwner::Panel) {
            panel.draw_sandbox_scene(snapshot);
            panel.draw_rail(snapshot, background);
        }
        if (panel.hero_take_notice_visible(snapshot))
            panel.draw_hero_take_notice(snapshot);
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
    settle(20);
    if (output) {
        D3D_FEATURE_LEVEL level{};
        require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
                                            0, D3D11_SDK_VERSION, &device, &level, &context)),
                "Stage UI capture WARP device failed");
        require(ImGui_ImplDX11_Init(device, context), "Stage UI capture renderer failed");
        ImGui_ImplDX11_NewFrame();
        background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(device));
        require(background != 0, "Stage UI capture background missing");
        dolly::sandbox_catalog::textures::attach(device);
        desc.Width = 1920;
        desc.Height = 1080;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)) &&
                    SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
                "Stage UI capture target failed");
        std::error_code error;
        std::filesystem::create_directories(output, error);
    }
    auto capture = [&](const char* name) {
        if (!device) {
            frame();
            return;
        }
        frame();
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        if (show_guides)
            panel.draw_framing_grid(snapshot);
        if (snapshot.owner == dolly::EditorOwner::Panel) {
            panel.draw_sandbox_scene(snapshot);
            panel.draw_rail(snapshot, background);
        }
        if (panel.hero_take_notice_visible(snapshot))
            panel.draw_hero_take_notice(snapshot);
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
                "Stage UI capture readback failed");
        context->CopyResource(readback, target);
        D3D11_MAPPED_SUBRESOURCE pixels{};
        require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &pixels)),
                "Stage UI capture map failed");
        const auto path = std::filesystem::path(output) / (std::string(name) + ".ppm");
        std::ofstream file(path, std::ios::binary);
        file << "P6\n" << 1920u << " " << 1080u << "\n255\n";
        for (unsigned y = 0; y < 1080; ++y)
            for (unsigned x = 0; x < 1920; ++x)
                file.write(static_cast<const char*>(pixels.pData) + y * pixels.RowPitch + x * 4,
                           3);
        context->Unmap(readback, 0);
        readback->Release();
        std::printf("Stage UI capture: %s\n", path.u8string().c_str());
    };
    auto open_tab = [&](unsigned tab) {
        panel.close_rail_drawers();
        settle(40);
        const bool stage_tab =
            tab == 6 || tab == 7 || tab == 8 || tab == 10 || tab == 11;
        panel.set_rail_mode(stage_tab ? 1 : 0, false);
        settle(4);
        char name[32];
        std::snprintf(name, sizeof(name), "##rail-tab%u", tab);
        auto* pill = find(name);
        require(pill != nullptr, "Stage UI: a rail pill is missing");
        ctx->NavNextActivateId = pill->GetID("##rail-button");
        frame();
        settle(40);
        require(find(name) != nullptr, "Stage UI: a rail drawer did not open");
    };
    // Activates `label` in the drawer window (or its scrolling body) and
    // returns the actions it queued.
    auto activate = [&](unsigned tab, const char* label) {
        char name[32];
        std::snprintf(name, sizeof(name), "##rail-tab%u", tab);
        observed_actions.clear();
        for (const char* part : {static_cast<const char*>(name), "##drawer-scroll"}) {
            auto* window = find(part);
            if (!window)
                continue;
            ctx->NavNextActivateId = window->GetID(label);
            frame();
            if (!observed_actions.empty())
                break;
        }
        return observed_actions;
    };
    const auto sent = [](const std::vector<ObservedAction>& actions, dolly::EditorAction action) {
        for (const auto& observed : actions)
            if (observed.action == action)
                return true;
        return false;
    };

    // 1. Camera: Stage and shot, Timescale, no tick stepper, no replay HUD.
    auto activate_cam_step = [&](const char* sub) {
        observed_actions.clear();
        for (const char* part : {"##rail-tab0", "##drawer-scroll"}) {
            auto* window = find(part);
            if (!window)
                continue;
            const ImGuiID step_id = window->GetID("##cam-step");
            ctx->NavNextActivateId = ImHashStr(sub, 0, step_id);
            frame();
            if (!observed_actions.empty())
                break;
        }
        return observed_actions;
    };
    open_tab(0);
    require(activate_cam_step("prev").empty() && activate_cam_step("next").empty(),
            "Stage UI: the replay tick stepper is still offered on a stage");
    require(!sent(activate(0, "Game HUD"), dolly::EditorAction::SetReplayHud),
            "Stage UI: Game HUD is still offered on a stage");
    require(activate(0, "Capture camera here").size() == 1,
            "Stage UI: Capture camera here stopped working on a stage");
    capture("stage_camera");
    // The same ids still step a replay (the guard is the Stage bit, not a typo).
    snapshot.stage = false;
    settle(4);
    require(sent(activate_cam_step("next"), dolly::EditorAction::StepReplayTicks),
            "Stage UI: the replay tick stepper is gone from a replay");
    snapshot.stage = true;
    settle(4);

    // 2. Follow: a calm notice and inert controls.
    open_tab(1);
    require(activate(1, "Preview Follow").empty() && activate(1, "Restore rig").empty(),
            "Stage UI: Follow still sends an action on a stage");
    require(!sent(activate(1, "Show game HUD during replay"), dolly::EditorAction::SetReplayHud),
            "Stage UI: the Follow drawer still offers the replay HUD on a stage");
    capture("stage_follow");

    // 3. Bone camera: a calm notice; every target, point and button is inert.
    open_tab(2);
    for (const char* label : {"Cycle target", "Reset", "Attach here", "Lock vertical aim"})
        require(activate(2, label).empty(), "Stage UI: the bone camera still acts on a stage");
    capture("stage_bone");

    // 4. Export: one calm card. Camera path only, Blender scene (.blend) export
    //    available, the camera / audio files behind their disclosure, and EXR /
    //    Clean World plate only under their own pass.
    open_tab(4);
    require(sent(activate(4, "Export .blend"), dolly::EditorAction::ExportBlenderScene),
            "Stage UI: Export .blend stopped dispatching ExportBlenderScene on a stage");
    require(activate(4, "Cancel Blender export").empty(),
            "Stage UI: Cancel Blender export shows when no Blender export is running");
    require(!sent(activate(4, "##source"), dolly::EditorAction::SetVideoSource) &&
                !sent(activate(4, "##duration"), dolly::EditorAction::SetPovDuration),
            "Stage UI: the Player POV source or its replay duration is still offered");
    require(!sent(activate(4, "Camera path##source"), dolly::EditorAction::SetVideoSource) &&
                !sent(activate(4, "F9 / POV clip##source"), dolly::EditorAction::SetVideoSource),
            "Stage UI: the Replay source pills are offered on a stage");
    require(activate(4, "EXR sequence (float)").empty() && activate(4, "Clean World plate").empty(),
            "Stage UI: EXR or Clean World plate shows with its pass off");
    snapshot.video_depth = snapshot.video_layer_world = true;
    settle(4);
    require(sent(activate(4, "EXR sequence (float)"), dolly::EditorAction::SetVideoDepthExr) &&
                sent(activate(4, "Clean World plate"), dolly::EditorAction::SetVideoCleanWorldPlate),
            "Stage UI: EXR or Clean World plate is missing with its pass on");
    snapshot.video_depth = snapshot.video_layer_world = false;
    settle(4);
    require(sent(activate(4, "Export reference SFX (.wav)"), dolly::EditorAction::SetVideoSfxRef),
            "Stage UI: Export reference SFX (.wav) stopped toggling on a stage");
    require(sent(activate(4, "Export After Effects camera (.jsx)"),
                 dolly::EditorAction::SetVideoAeCamera) &&
                sent(activate(4, "Export USD camera (.usda)"),
                     dolly::EditorAction::SetVideoUsdCamera),
            "Stage UI: the .jsx / .usda camera files stopped toggling on a stage");
    for (const char* label : {"Depth master (.mov)", "World", "Players",
                              "Effects", "Sky", "Fixed-step export"})
        require(activate(4, label).size() == 1,
                "Stage UI: a capture layer or fixed-step toggle stopped working on a stage");
    // Cinema HDR EXR & AOVs disclosure on the Stage right-side Export pill.
    activate(4, "Cinema HDR EXR & AOVs");
    settle(4);
    require(activate(4, "Include SSAO / DF-AO").empty(),
            "Stage UI: Include SSAO / DF-AO shows before Dynamic Shadows EXR is enabled");
    {
        const auto acts = activate(4, "Beauty HDR EXR (pre-tonemap)");
        require(acts.size() == 1 && acts[0].action == dolly::EditorAction::SetVideoAov &&
                    acts[0].value == 1.0,
                "Stage UI: Beauty HDR EXR did not dispatch SetVideoAov on a stage");
    }
    snapshot.video_aov_shadows = true;
    settle(40);
    {
        const auto acts = activate(4, "Include SSAO / DF-AO");
        require(acts.size() == 1 && acts[0].action == dolly::EditorAction::SetVideoAov &&
                    acts[0].value == double(4u * 256u + 1u),
                "Stage UI: Include SSAO / DF-AO did not dispatch SetVideoAov when Shadows EXR is on");
    }
    capture("replay_export_aov");
    // Also verify the exact same Export drawer opens flush on the Stage right-side pill (rail_mode 1).
    panel.set_rail_mode(1, false);
    settle(4);
    {
        auto* pill = find("##rail-tab4");
        require(pill != nullptr, "Stage UI: Export side pill missing in Stage mode");
        ctx->NavNextActivateId = pill->GetID("##rail-button");
        frame();
        settle(40);
        auto* drawer = find("##rail-tab4");
        require(drawer != nullptr &&
                    std::abs((drawer->Pos.x + drawer->Size.x) - io.DisplaySize.x) <= 2.0f,
                "Stage UI: Export side-pill drawer does not sit flush against the right edge");
        const auto acts = activate(4, "Beauty HDR EXR (pre-tonemap)");
        require(acts.size() == 1 && acts[0].action == dolly::EditorAction::SetVideoAov &&
                    acts[0].value == 1.0,
                "Stage UI: Beauty HDR EXR did not dispatch SetVideoAov on the Stage side pill");
        capture("stage_export_aov");
    }
    snapshot.video_aov_shadows = false;
    activate(4, "Cinema HDR EXR & AOVs");
    settle(40);
    panel.set_rail_mode(0, false);
    settle(4);
    open_tab(4);
    require(activate(4, "Record POV").empty(),
            "Stage UI: the Record button still reads Record POV on a stage");
    require(sent(activate(4, "Record video"), dolly::EditorAction::StartVideo),
            "Stage UI: Record video stopped working on a stage");
    require(sent(activate(4, "Hero + plate"), dolly::EditorAction::TakeScreenshot),
            "Stage UI: Hero + plate stopped working on a stage");
    require(sent(activate(4, "Screenshot"), dolly::EditorAction::TakeScreenshot),
            "Stage UI: Screenshot stopped working on a stage");
    // A Blender export running on a stage keeps its Cancel live outside busy dimming.
    snapshot.busy = snapshot.blender_exporting = true;
    settle(4);
    require(sent(activate(4, "Cancel Blender export"), dolly::EditorAction::CancelBlenderScene),
            "Stage UI: an active Blender export cannot be cancelled on a stage");
    snapshot.busy = snapshot.blender_exporting = false;
    settle(4);
    capture("stage_export");

    // 5. Rig: Reset keeps the Anim clips, ends the pose edits at once.
    open_tab(7);
    require(panel.rail_rig_drawer_open(), "Stage UI: the Rig drawer did not open");
    {
        auto* tab_bar = find("##kara-bar-tab");
        require(tab_bar != nullptr, "Stage UI: the bottom bar tab is missing");
        ctx->NavNextActivateId = tab_bar->GetID("##kara-mode-3");
        frame();
        settle(6);
        require(panel.timeline_mode() == 3, "Stage UI: the Anim dock did not open");
    }
    capture("stage_rig_posed");
    const auto reset_actions = activate(7, "Reset##sandbox-rig-reset");
    require(reset_actions.size() == 1 &&
                reset_actions[0].action == dolly::EditorAction::SceneSandboxRigReset &&
                reset_actions[0].value == 1.0 && reset_actions[0].pose[0] == 0.0,
            "Stage UI: the Rig Reset did not send one whole-pose reset");
    settle(2);
    require(activate(7, "Reset##sandbox-rig-reset").empty(),
            "Stage UI: Reset still offers a reset the drawer already shows");
    require(dolly::anim_timeline_stub && dolly::anim_timeline_stub->strips.size() == 2,
            "Stage UI: the Rig Reset touched the Anim timeline clips");
    if (auto* nav = ctx->NavWindow) {
        auto r = nav->NavRectRel[ImGuiNavLayer_Main];
        r.Translate(nav->Pos);
        io.AddMousePosEvent((r.Min.x + r.Max.x) * .5f, (r.Min.y + r.Max.y) * .5f);
        settle(30);
    }
    capture("stage_rig");
    // The publication moving on (the reset reflected) ends the hold; then test
    // Pose + active Limb IK so the viewport IK pass never undoes the hold.
    {
        auto posed_ik = std::make_shared<dolly::rig::PoseConfig>();
        posed_ik->sequence = 12;
        {
            dolly::rig::PoseEntry entry;
            entry.uid = hero.uid;
            entry.pose.preset = dolly::rig::Preset::Idle;
            entry.pose.controls[0] = 20.0f;
            entry.pose.ik.limbs[0].enabled = true;
            entry.pose.ik.limbs[0].target[0] = 10.0f;
            entry.pose.ik.limbs[0].target[1] = 12.0f;
            entry.pose.ik.limbs[0].target[2] = 45.0f;
            posed_ik->entries.push_back(std::move(entry));
        }
        dolly::rig_pose_stub = posed_ik;
        settle(4);
        const auto reset_ik = activate(7, "Reset##sandbox-rig-reset");
        require(!reset_ik.empty() &&
                    reset_ik.back().action == dolly::EditorAction::SceneSandboxRigReset,
                "Stage UI: Reset did not fire for a character with Limb IK");
        // Keep the old pre-reset publication for 3 frames: Reset must stay
        // disabled (not undone by draw_sandbox_scene running before draw_rail).
        settle(3);
        require(activate(7, "Reset##sandbox-rig-reset").empty(),
                "Stage UI: viewport IK draw undid the optimistic Rig Reset hold");
        // Publication catches up with no edits: Reset stays disabled.
        auto poses = std::make_shared<dolly::rig::PoseConfig>();
        poses->sequence = 14;
        dolly::rig::PoseEntry entry;
        entry.uid = hero.uid;
        entry.pose.preset = dolly::rig::Preset::Idle;
        poses->entries.push_back(std::move(entry));
        dolly::rig_pose_stub = poses;
        settle(4);
        require(activate(7, "Reset##sandbox-rig-reset").empty(),
                "Stage UI: Reset stayed live on a pose with no edits");
    }
    // 6. Cinematography pack: viewport guides, Look-At + shake, rack focus.
    {
        namespace cn = dolly::cinema;
        const auto saved_flags = dolly::framing_grid_flags_stub;
        const auto saved_cinema = dolly::cinema_stub;
        const auto saved_published = dolly::cinema_stub_published;
        const auto action_of = [](const std::vector<ObservedAction>& actions,
                                  dolly::EditorAction action) -> const ObservedAction* {
            for (const auto& observed : actions)
                if (observed.action == action)
                    return &observed;
            return nullptr;
        };
        auto activate_seg = [&](unsigned tab, const char* seg, int idx) {
            char name[32];
            std::snprintf(name, sizeof(name), "##rail-tab%u", tab);
            observed_actions.clear();
            for (const char* part : {static_cast<const char*>(name), "##drawer-scroll"}) {
                auto* window = find(part);
                if (!window)
                    continue;
                const ImGuiID sid = window->GetID(seg);
                ctx->NavNextActivateId = ImHashData(&idx, sizeof(idx), sid);
                frame();
                if (!observed_actions.empty())
                    break;
            }
            return observed_actions;
        };
        panel.close_rail_drawers();
        panel.set_cam_tab(0);
        settle(10);
        // Camera starts on the Shot tab (Guides/Shake/Motion are on their own tabs).
        open_tab(0);
        require(activate(0, "Center cross##guide-cross").empty(),
                "Stage UI: Guides controls leaked onto the Shot tab");
        require(activate_seg(0, "##cam-page", 3).empty(),
                "Stage UI: switching to Guides tab queued an action");
        settle(4);
        // A 2.39:1 matte with safe frames and thirds at 60 % opacity.
        dolly::framing_grid_flags_stub =
            cn::encode_framing_flags(cn::FramingGuide{cn::kGuideThirds | cn::kGuideSafe, 1, 60});
        snapshot.view_width = 1920;
        snapshot.view_height = 1080;
        require(panel.framing_grid_visible(snapshot),
                "Stage UI: a matte-only or safe-frame guide is hidden");
        show_guides = true;
        settle(4);
        const auto cross = activate(0, "Center cross##guide-cross");
        const auto* guide = action_of(cross, dolly::EditorAction::SetFramingGuide);
        require(guide && guide->value == 0 && guide->pose[0] == 1 && guide->pose[1] == 60 &&
                    guide->pose[2] == double(cn::kGuideBits),
                "Stage UI: Center cross did not send the whole guide (188)");
        const auto safe = activate(0, "Safe frames##guide-safe");
        guide = action_of(safe, dolly::EditorAction::SetFramingGuide);
        require(guide && guide->pose[0] == 1 && guide->pose[2] == double(cn::kGuideThirds),
                "Stage UI: Safe frames did not toggle its bit (188)");
        settle(4);
        capture("stage_cinema_guides");
        show_guides = false;
        dolly::framing_grid_flags_stub = saved_flags;

        // Look-At on Haze (Motion tab) and handheld shake (Shake tab).
        dolly::cinema_stub = cn::Settings{};
        dolly::cinema_stub.look_at_uid = hero.uid;
        dolly::cinema_stub.look_at_weight = 0.8;
        dolly::cinema_stub.shake = cn::Shake::Handheld;
        dolly::cinema_stub_published = true;
        settle(4);
        require(activate(0, "Head##look-anchor-0").empty(),
                "Stage UI: Look-At controls leaked onto the Guides tab");
        activate_seg(0, "##cam-page", 2);  // Motion tab
        settle(4);
        const auto chest = activate(0, "Chest##look-anchor-1");
        const auto* look = action_of(chest, dolly::EditorAction::SetCameraLookAt);
        require(look && look->value == hero.uid && look->pose[0] == double(cn::Anchor::Chest) &&
                    look->pose[1] == 0.8,
                "Stage UI: the Look-At anchor did not send SetCameraLookAt (189)");
        activate_seg(0, "##cam-rig", 3);  // Orbit
        settle(4);
        capture("stage_camera_rig");
        {
            const auto rig_acts = activate(0, "Build camera path##cam-rig-build");
            const auto* rig = action_of(rig_acts, dolly::EditorAction::ApplyCameraRig);
            require(rig && rig->pose[0] == 3.0 && rig->pose[2] == 4.0,
                    "Stage UI: Build camera path did not send ApplyCameraRig (247) for Orbit");
        }
        activate_seg(0, "##cam-rig", 0);  // Off
        activate_seg(0, "##cam-page", 1);  // Shake tab
        settle(4);
        const auto walk = activate_seg(0, "##cam-shake", int(cn::Shake::Walk));
        const auto* pshake = action_of(walk, dolly::EditorAction::SetPhysicalShake);
        require(pshake && pshake->value == double(dolly::phys_shake_wire::kOpApplyRecipe) &&
                    pshake->pose[0] == double(cn::Shake::Walk),
                "Stage UI: the shake preset did not send SetPhysicalShake (280)");
        require(activate_seg(0, "##cam-shake", int(cn::Shake::Handheld)).empty(),
                "Stage UI: re-picking the current shake preset queued an action");
        settle(4);
        capture("stage_cinema_camera");
        panel.set_cam_tab(0);
        settle(4);

        // Rack focus on Haze from the Effects drawer's Citadel DOF.
        snapshot.citadel_dof_available = true;
        snapshot.citadel_dof_enabled = true;
        dolly::cinema_stub = cn::Settings{};
        dolly::cinema_stub.focus_uid = hero.uid;
        dolly::cinema_stub.focus_smoothing = 0.5;
        settle(4);
        open_tab(3);
        const auto origin = activate(3, "Origin##focus-anchor-3");
        const auto* focus = action_of(origin, dolly::EditorAction::SetDofFocusTarget);
        require(focus && focus->value == hero.uid &&
                    focus->pose[0] == double(cn::Anchor::Origin) && focus->pose[1] == 0 &&
                    focus->pose[2] == 0.5,
                "Stage UI: the focus anchor did not send SetDofFocusTarget (190)");
        settle(4);
        capture("stage_cinema_dof");
        panel.close_rail_drawers();
        settle(10);
        dolly::cinema_stub = saved_cinema;
        dolly::cinema_stub_published = saved_published;
        snapshot.citadel_dof_available = saved_snapshot.citadel_dof_available;
        snapshot.citadel_dof_enabled = saved_snapshot.citadel_dof_enabled;
    }
    // 7. Stage FX: the Anim dock's FX lanes (an attached strip under Haze, a
    //    world strip on the bottom Stage FX lane), selection and Delete, then
    //    Browse FX over a seeded vpk_particles.idx adding at the playhead.
    {
        namespace fxw = dolly::stage_fx;
        const auto saved_fx = dolly::stage_fx_stub;
        const auto saved_timeline_fx = dolly::anim_timeline_stub;
        auto center = [](const ImVec4& r) {
            return ImVec2((r.x + r.z) * .5f, (r.y + r.w) * .5f);
        };
        auto empty_rect = [](const ImVec4& r) { return r.z <= r.x || r.w <= r.y; };
        auto overlap = [](const ImVec4& a, const ImVec4& b) {
            return a.x < b.z && b.x < a.z && a.y < b.w && b.y < a.w;
        };
        auto inside = [](const ImVec4& a, const ImVec4& outer) {
            return a.x >= outer.x - .5f && a.z <= outer.z + .5f && a.y >= outer.y - .5f &&
                   a.w <= outer.w + .5f;
        };
        auto move = [&](ImVec2 at) {
            io.AddMousePosEvent(at.x, at.y);
            frame();
        };
        auto click = [&](ImVec2 at) {
            move(at);
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            frame();
        };
        auto cue = [](std::uint32_t id, const char* path, float start, float length,
                      std::uint32_t uid, fxw::Anchor anchor) {
            fxw::Cue c;
            c.id = id;
            c.uid = uid;
            c.anchor = anchor;
            c.start = start;
            c.duration = length;
            std::snprintf(c.path, sizeof(c.path), "%s", path);
            return c;
        };
        auto cues = std::make_shared<fxw::Config>();
        cues->sequence = 4;
        cues->cues[0] = cue(1, "particles/world/fire/fire_large.vpcf", 0.3f, 1.4f, 0,
                            fxw::Anchor::Origin);
        cues->cues[0].position[0] = 120.0f;
        cues->cues[1] = cue(2, "particles/abilities/dynamo/dynamo_singularity.vpcf", 1.6f, 2.0f,
                            hero.uid, fxw::Anchor::HandR);
        cues->count = 2;
        dolly::stage_fx_stub = cues;
        {
            auto next = std::make_shared<an::Timeline>(*dolly::anim_timeline_stub);
            next->fx_end = float(fxw::content_end(*cues));
            dolly::anim_timeline_stub = next;
        }
        panel.close_rail_drawers();
        settle(10);
        if (panel.timeline_mode() != 3) {
            auto* tab_bar = find("##kara-bar-tab");
            require(tab_bar != nullptr, "Stage FX: the bottom bar tab is missing");
            ctx->NavNextActivateId = tab_bar->GetID("##kara-mode-3");
            frame();
        }
        move(ImVec2(-100, -100));
        settle(6);
        require(panel.timeline_mode() == 3, "Stage FX: the Anim dock did not open");
        require(panel.anim_fx_lanes_drawn() == 2 && panel.anim_fx_strips_drawn() == 2,
                "Stage FX: Haze's FX sub-lane, the Stage FX lane or a strip is missing");
        // Adding an overlapping FX cue on Haze blends on the same single FX
        // track with an Option A crossfade band; putting it on track 1 opens a
        // dedicated FX 2 lane without crossfading against track 0.
        {
            const float prev_h = panel.anim_dock_height();
            panel.set_anim_dock_height(380.0f);
            auto blended = std::make_shared<fxw::Config>(*cues);
            blended->sequence = 5;
            blended->cues[2] = cue(3, "particles/world/fire/fire_large.vpcf", 2.0f, 1.5f,
                                   hero.uid, fxw::Anchor::Head);
            blended->count = 3;
            dolly::stage_fx_stub = blended;
            settle(2);
            require(panel.anim_fx_lanes_drawn() == 2 && panel.anim_fx_strips_drawn() == 3 &&
                        panel.anim_fx_crossfades_drawn() == 1,
                    "Stage FX: overlapping cues on one track did not blend on a single FX lane");
            auto multi_track = std::make_shared<fxw::Config>(*blended);
            multi_track->sequence = 6;
            multi_track->cues[2].track = 1;
            dolly::stage_fx_stub = multi_track;
            settle(2);
            require(panel.anim_fx_lanes_drawn() == 3 && panel.anim_fx_strips_drawn() == 3 &&
                        panel.anim_fx_crossfades_drawn() == 0,
                    "Stage FX: cue on track 1 did not render on its own FX 2 lane");
            dolly::stage_fx_stub = cues;
            panel.set_anim_dock_height(prev_h);
            settle(2);
        }
        // Kara #18: inline [+ FX] pill removed from Stage FX gutter; Add / FX drawer / RMB add FX.
        const ImVec4 strip = panel.anim_rect(24);
        const ImVec4 lanes = panel.anim_rect(10), dock = panel.anim_rect(0);
        require(empty_rect(panel.anim_rect(23)) && !empty_rect(strip) && inside(strip, lanes),
                "Stage FX: the inline + FX pill returned or the first strip is out of place");
        for (unsigned index : {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 11u, 13u, 19u, 22u})
            require(!overlap(strip, panel.anim_rect(index)),
                    "Stage FX: the FX strip overlaps the Anim toolbar, ruler or Camera lane");
        require(inside(lanes, dock), "Stage FX: the lanes leave the Anim dock");
        // A click selects the attached strip (cue 1) and sends nothing.
        observed_actions.clear();
        click(center(strip));
        require(panel.anim_fx_selected() == 1 && observed_actions.empty(),
                "Stage FX: a click on the FX strip did not select it, or sent an action");
        move(ImVec2(-100, -100));
        settle(4);
        capture("stage_fx_timeline");
        // Delete removes the selected cue: SceneAnimFxEdit (193) op 1.
        observed_actions.clear();
        io.AddKeyEvent(ImGuiKey_Delete, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Delete, false);
        frame();
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneAnimFxEdit &&
                    observed_actions[0].value == 1.0 &&
                    observed_actions[0].pose[0] == double(fxw::kEditDelete) &&
                    panel.anim_fx_selected() == -1,
                "Stage FX: Delete did not send one SceneAnimFxEdit delete (193, op 1)");
        settle(2);

        // Browse FX over a seeded index.
        std::error_code error;
        const auto catalog_dir =
            std::filesystem::temp_directory_path(error) / "dolly-stage-fx-browser";
        std::filesystem::create_directories(catalog_dir, error);
        {
            std::ofstream index(catalog_dir / "vpk_particles.idx", std::ios::binary);
            index << "DLYVPIDX\t1\t4096\t1700000000000000000\t6\tC:/game/citadel/pak01_dir.vpk\n"
                     "0\tAbilities\t0\tAbrams Shoulder Charge\t"
                     "particles/abilities/abrams/abrams_shoulder_charge.vpcf\n"
                     "1\tAbilities\t1\tDynamo Singularity\t"
                     "particles/abilities/dynamo/dynamo_singularity.vpcf\n"
                     "2\tWeapons\t0\tTracer Heavy\tparticles/weapons/tracer_heavy.vpcf\n"
                     "3\tEnvironment\t1\tFire Large\tparticles/world/fire/fire_large.vpcf\n"
                     "4\tItems\t0\tHeal Burst\tparticles/items/heal/heal_burst.vpcf\n"
                     "5\tNPC\t0\tTrooper Spawn\tparticles/npc/trooper/trooper_spawn.vpcf\n";
        }
        SetEnvironmentVariableA("DOLLY_PARTICLE_CATALOG_DIR", catalog_dir.u8string().c_str());
        observed_actions.clear();
        // Open Browse FX via the Anim Add menu -> Stage effect
        if (auto* anim_win = find("##lite-timeline")) {
            ctx->NavNextActivateId = anim_win->GetID("##anim-add-menu-btn");
            frame();
            ImGuiWindow* add_pop = nullptr;
            for (auto* w : ctx->Windows)
                if (w->Active && std::strstr(w->Name, "##Popup"))
                    add_pop = w;
            if (add_pop) {
                ctx->NavNextActivateId = add_pop->GetID("Stage effect");
                frame();
            }
        }
        settle(3);
        require(panel.fx_browser_open() && observed_actions.empty(),
                "Stage FX: Add -> Stage FX... did not open Browse FX (or it sent an action)");
        const ImVec4 browser = panel.fx_browser_rect(0), first_row = panel.fx_browser_rect(4);
        require(!empty_rect(browser) && !empty_rect(first_row) && inside(first_row, browser) &&
                    !empty_rect(panel.fx_browser_rect(2)) && !empty_rect(panel.fx_browser_rect(1)),
                "Stage FX: Browse FX did not list the seeded effects");
        for (unsigned pill_index = 5; pill_index < 12; ++pill_index) {
            const ImVec4 r = panel.fx_browser_rect(pill_index);
            require(!empty_rect(r) && inside(r, browser),
                    "Stage FX: a Browse FX category pill is missing or outside the popup");
            if (pill_index > 5)
                require(!overlap(r, panel.fx_browser_rect(pill_index - 1)),
                        "Stage FX: two Browse FX category pills overlap");
        }
        // Favorites keeps the two starred rows; hover the first for the proof.
        click(center(panel.fx_browser_rect(6)));
        settle(2);
        move(center(panel.fx_browser_rect(4)));
        settle(2);
        require(dolly::stage_fx_runtime::preview_stub.active &&
                    std::strcmp(dolly::stage_fx_runtime::preview_stub.path,
                                "particles/abilities/dynamo/dynamo_singularity.vpcf") == 0,
                "Stage FX: hovering a Browse FX row did not activate the isolated 3D preview");
        // Scrolling inside Browse FX must never dolly the camera behind it.
        dolly::orbit_steps.clear();
        io.AddMouseWheelEvent(0.0f, -2.0f);
        frame();
        io.AddMouseWheelEvent(0.0f, 0.0f);
        frame();
        require(dolly::orbit_steps.empty(),
                "Stage FX: scrolling inside Browse FX leaked a zoom step to the viewport camera");
        capture("stage_fx_browser");
        // The first row's star toggles its favorite (SceneAnimFxFavorite, 211,
        // the row id, no pose); it never adds the effect or closes the popup.
        {
            const ImVec4 star = panel.fx_browser_rect(
                5 + unsigned(dolly::sandbox_catalog::particles::kFilterCount));
            require(!empty_rect(star) && inside(star, panel.fx_browser_rect(4)),
                    "Stage FX: the first Browse FX row has no star hit box");
            observed_actions.clear();
            click(center(star));
            settle(2);
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SceneAnimFxFavorite &&
                        observed_actions[0].value == 1.0 && panel.fx_browser_open(),
                    "Stage FX: a Browse FX star did not send one SceneAnimFxFavorite (211)");
            move(center(panel.fx_browser_rect(4)));
            settle(2);
        }
        // A row click adds it at the playhead on the selected character (Haze)
        // and closes Browse FX.
        observed_actions.clear();
        click(center(panel.fx_browser_rect(4)));
        settle(2);
        require(!dolly::stage_fx_runtime::preview_stub.active,
                "Stage FX: closing Browse FX did not clear the isolated 3D preview");
        require(observed_actions.size() == 1 &&
                    observed_actions[0].action == dolly::EditorAction::SceneAnimFxAdd &&
                    observed_actions[0].value == 1.0 &&
                    observed_actions[0].pose[0] == double(hero.uid) &&
                    observed_actions[0].pose[1] == 0.0 &&
                    observed_actions[0].pose[3] == double(fxw::kDurationDefault) &&
                    !panel.fx_browser_open(),
                "Stage FX: a Browse FX row did not send one SceneAnimFxAdd (192) and close");
        // Viewport MMB orbit resilience: a transient busy tick or a held
        // non-manual camera (saved view / completed path) must not eat a held
        // middle-mouse press in the 3D scene.
        {
            const ImVec2 scene_pt(960.0f, 360.0f);
            move(scene_pt);
            snapshot.busy = true;
            io.AddMouseButtonEvent(2, true);
            frame();
            require(!panel.sandbox_orbit_active(), "orbit waits while busy");
            snapshot.busy = false;
            frame();
            require(panel.sandbox_orbit_active(),
                    "Stage UI: MMB pressed during a transient busy tick did not activate orbit");
            require(!panel.viewport_fly_hides_cursor() &&
                        dolly::overlay_draws_cursor(true, true,
                                                    panel.viewport_fly_hides_cursor()),
                    "Stage UI: MMB orbit hid the cursor");
            io.AddMouseButtonEvent(2, false);
            frame();
            require(!panel.sandbox_orbit_active(), "orbit releases with MMB");

            observed_actions.clear();
            snapshot.manual_active = false;
            io.AddMouseButtonEvent(2, true);
            frame();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::Panel &&
                        observed_actions[0].value == 2.0,
                    "Stage UI: MMB on a held non-manual view did not request in-place manual handoff");
            snapshot.manual_active = true;
            frame();
            require(panel.sandbox_orbit_active(),
                    "Stage UI: MMB orbit did not resume once manual_active arrived");
            io.AddMouseButtonEvent(2, false);
            frame();
        }
        // The overlay hides its cursor only for a live / armed RMB flight in a
        // drawn viewport; a hidden panel never draws one.
        static_assert(dolly::overlay_draws_cursor(true, true, false) &&
                          !dolly::overlay_draws_cursor(true, true, true) &&
                          dolly::overlay_draws_cursor(true, false, true) &&
                          !dolly::overlay_draws_cursor(false, true, false) &&
                          !dolly::overlay_draws_cursor(false, false, false),
                      "overlay cursor policy");
        // RMB-hold viewport flight: over the open viewport the right button
        // flies (mouse look, W A S D, E / Q, Shift boost, wheel pace) and
        // ends on release; over the dock or a drawer it never flies.
        {
            const ImVec2 scene_pt(960.0f, 360.0f);
            move(scene_pt);
            settle(2);
            dolly::orbit_steps.clear();
            dolly::editor_set_anim_camera_lock(true);
            io.AddMouseButtonEvent(1, true);
            frame();
            require(panel.sandbox_fly_active() && !dolly::editor_anim_camera_lock(),
                    "Stage UI: RMB over the viewport did not start flight (or kept the lock)");
            require(panel.viewport_fly_hides_cursor() &&
                        !dolly::overlay_draws_cursor(true, true,
                                                     panel.viewport_fly_hides_cursor()),
                    "Stage UI: RMB flight kept the cursor visible");
            require(panel.sandbox_interaction_active(),
                    "Stage UI: flight does not own Escape and the panel hotkeys");
            // Mouse look: one turn step about the camera itself.
            move(ImVec2(scene_pt.x + 40, scene_pt.y + 10));
            require(!dolly::orbit_steps.empty() && dolly::orbit_steps.back().yaw < 0 &&
                        dolly::orbit_steps.back().pitch > 0 &&
                        dolly::orbit_steps.back().has_pivot &&
                        dolly::orbit_steps.back().pivot[0] == snapshot.pose[0] &&
                        dolly::orbit_steps.back().pan[0] == 0 &&
                        dolly::orbit_steps.back().zoom == 1,
                    "Stage UI: flight mouse look did not turn the camera in place");
            // W flies forward along the camera's view (yaw 0 looks down +X).
            dolly::orbit_steps.clear();
            const double saved_yaw = snapshot.pose[4], saved_pitch = snapshot.pose[3];
            snapshot.pose[3] = 0;
            snapshot.pose[4] = 0;
            io.AddKeyEvent(ImGuiKey_W, true);
            frame();
            frame();
            io.AddKeyEvent(ImGuiKey_W, false);
            frame();
            require(!dolly::orbit_steps.empty() && dolly::orbit_steps.back().pan[0] > 0 &&
                        std::abs(dolly::orbit_steps.back().pan[1]) < 1e-6 &&
                        std::abs(dolly::orbit_steps.back().pan[2]) < 1e-6,
                    "Stage UI: W did not fly forward");
            // E rises in world Z; Shift boosts.
            dolly::orbit_steps.clear();
            io.AddKeyEvent(ImGuiKey_E, true);
            frame();
            const double rise = dolly::orbit_steps.empty() ? 0 : dolly::orbit_steps.back().pan[2];
            io.AddKeyEvent(ImGuiMod_Shift, true);
            frame();
            const double boosted =
                dolly::orbit_steps.empty() ? 0 : dolly::orbit_steps.back().pan[2];
            io.AddKeyEvent(ImGuiMod_Shift, false);
            io.AddKeyEvent(ImGuiKey_E, false);
            frame();
            require(rise > 0 && boosted > rise * 2.0,
                    "Stage UI: E did not rise or Shift did not boost the flight");
            snapshot.pose[3] = saved_pitch;
            snapshot.pose[4] = saved_yaw;
            // The wheel sets the pace and never dollies.
            const double pace = panel.sandbox_fly_speed();
            dolly::orbit_steps.clear();
            io.AddMouseWheelEvent(0.0f, 1.0f);
            frame();
            io.AddMouseWheelEvent(0.0f, 0.0f);
            frame();
            require(panel.sandbox_fly_speed() > pace, "Stage UI: the wheel did not raise the pace");
            // The flight keeps the center depth probe warm before any Shift,
            // so the first Shift + Scroll notch finds the depth ready.
            require(dolly::weather_runtime::wants_surface_probe(),
                    "Stage UI: the flight did not keep the center depth probe warm");
            for (const auto& step : dolly::orbit_steps)
                require(step.zoom == 1, "Stage UI: the wheel dollied during flight");
            require(dolly::dolly_zoom_steps_stub.empty(),
                    "Stage UI: the plain wheel sent a Dolly Zoom step during flight");
            // Shift + Scroll: a live Dolly Zoom about a locked subject; the pace
            // is untouched and no orbit zoom is sent.
            {
                const double kept_pace = panel.sandbox_fly_speed();
                const double saved_distance = dolly::dolly_zoom_distance_stub;
                dolly::dolly_zoom_distance_stub = 640.0;
                dolly::dolly_zoom_steps_stub.clear();
                dolly::orbit_steps.clear();
                require(panel.sandbox_fly_dolly_distance() == 0.0,
                        "Stage UI: a Dolly Zoom subject was locked before Shift + Scroll");
                io.AddKeyEvent(ImGuiMod_Shift, true);
                frame();
                io.AddMouseWheelEvent(0.0f, 1.0f);
                frame();
                require(dolly::dolly_zoom_steps_stub.size() == 1 &&
                            std::abs(dolly::dolly_zoom_steps_stub[0].first - .9) < 1e-12,
                        "Stage UI: Shift + Scroll did not send one Dolly Zoom step");
                const double locked = dolly::dolly_zoom_steps_stub[0].second;
                if (panel.sandbox_selection() == ~0u)
                    require(std::abs(locked - 640.0) < 1e-9,
                            "Stage UI: with no depth or selection Shift + Scroll did not lock "
                            "the drawer's Dolly Zoom distance");
                require(locked >= 20.0 && locked <= 20000.0,
                        "Stage UI: the locked Dolly Zoom distance left 20..20000");
                require(panel.sandbox_fly_speed() == kept_pace,
                        "Stage UI: Shift + Scroll changed the fly pace");
                for (const auto& step : dolly::orbit_steps)
                    require(step.zoom == 1, "Stage UI: Shift + Scroll sent an orbit zoom");
                // The tracked subject follows the Vertigo invariant d * zoom.
                const double zoom0 = std::clamp(snapshot.pose[6], 0.5, 4.0);
                double zoom1 = 0, d1 = 0;
                require(dolly::dolly_zoom_plan(zoom0, .9, locked, zoom1, d1) &&
                            std::abs(panel.sandbox_fly_dolly_distance() - d1) < 1e-9 &&
                            std::abs(d1 * zoom1 - locked * zoom0) < 1e-6,
                        "Stage UI: the tracked Dolly Zoom distance broke d * tan(FOV/2)");
                io.AddMouseWheelEvent(0.0f, 0.0f);
                io.AddMouseWheelEvent(0.0f, -1.0f);
                frame();
                require(dolly::dolly_zoom_steps_stub.size() == 2 &&
                            std::abs(dolly::dolly_zoom_steps_stub[1].second - d1) < 1e-9 &&
                            std::abs(dolly::dolly_zoom_steps_stub[1].first - 1.0 / .9) < 1e-12,
                        "Stage UI: the second notch did not continue from the tracked subject");
                // W A S D unlocks; the next notch locks again from the new spot.
                io.AddKeyEvent(ImGuiKey_W, true);
                frame();
                io.AddKeyEvent(ImGuiKey_W, false);
                frame();
                require(panel.sandbox_fly_dolly_distance() == 0.0,
                        "Stage UI: flying with W kept the old Dolly Zoom subject");
                io.AddMouseWheelEvent(0.0f, 1.0f);
                frame();
                require(dolly::dolly_zoom_steps_stub.size() == 3 &&
                            std::abs(dolly::dolly_zoom_steps_stub[2].second - locked) < 1e-9,
                        "Stage UI: Shift + Scroll after W did not lock a fresh subject");
                io.AddKeyEvent(ImGuiMod_Shift, false);
                io.AddMouseWheelEvent(0.0f, 0.0f);
                frame();
                require(panel.sandbox_fly_speed() == kept_pace,
                        "Stage UI: Dolly Zoom notches changed the fly pace");
                dolly::dolly_zoom_distance_stub = saved_distance;
                dolly::dolly_zoom_steps_stub.clear();
            }
            // No plain panel hotkey fires while flying.
            observed_actions.clear();
            io.AddKeyEvent(ImGuiKey_Space, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Space, false);
            frame();
            require(observed_actions.empty(), "Stage UI: Space acted on the dock while flying");
            // Ctrl+D (descend + strafe right while flying) must never duplicate the selected item.
            observed_actions.clear();
            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddKeyEvent(ImGuiKey_D, true);
            frame();
            io.AddKeyEvent(ImGuiKey_D, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            frame();
            require(observed_actions.empty(),
                    "Stage UI: Ctrl+D during RMB flight duplicated the selected object");
            // Release ends the flight; later motion sends nothing.
            io.AddMouseButtonEvent(1, false);
            frame();
            require(!panel.sandbox_fly_active(), "Stage UI: flight outlived the right button");
            require(panel.sandbox_fly_dolly_distance() == 0.0,
                    "Stage UI: the Dolly Zoom subject outlived the right button");
            require(!panel.viewport_fly_hides_cursor() &&
                        dolly::overlay_draws_cursor(true, true,
                                                    panel.viewport_fly_hides_cursor()),
                    "Stage UI: the cursor stayed hidden after RMB release");
            dolly::orbit_steps.clear();
            move(ImVec2(scene_pt.x + 80, scene_pt.y + 30));
            io.AddKeyEvent(ImGuiKey_W, true);
            frame();
            io.AddKeyEvent(ImGuiKey_W, false);
            frame();
            require(dolly::orbit_steps.empty(), "Stage UI: flight kept moving after release");
            // Escape ends a held flight cleanly even while the right button stays down.
            move(scene_pt);
            io.AddMouseButtonEvent(1, true);
            frame();
            require(panel.sandbox_fly_active(), "Stage UI: the second flight did not start");
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            require(!panel.sandbox_fly_active(), "Stage UI: Escape did not end held flight");
            require(!panel.viewport_fly_hides_cursor(),
                    "Stage UI: Escape left the cursor hidden while RMB stayed down");
            io.AddMouseButtonEvent(1, false);
            frame();
            // Losing manual camera ends a held flight too.
            move(scene_pt);
            io.AddMouseButtonEvent(1, true);
            frame();
            require(panel.sandbox_fly_active(), "Stage UI: the third flight did not start");
            snapshot.manual_active = false;
            frame();
            require(!panel.sandbox_fly_active(), "Stage UI: flight outlived the manual camera");
            require(!panel.viewport_fly_hides_cursor(),
                    "Stage UI: the cursor stayed hidden after the manual camera went away");
            snapshot.manual_active = true;
            io.AddMouseButtonEvent(1, false);
            frame();
            // An armed flight (waiting on the manual handoff) already hides
            // the cursor; releasing before the handoff lands restores it.
            {
                snapshot.manual_active = false;
                move(scene_pt);
                io.AddMouseButtonEvent(1, true);
                frame();
                require(!panel.sandbox_fly_active() && panel.viewport_fly_hides_cursor(),
                        "Stage UI: an armed RMB flight did not hide the cursor");
                frame();
                require(panel.viewport_fly_hides_cursor(),
                        "Stage UI: an armed RMB flight lost the hidden cursor");
                io.AddMouseButtonEvent(1, false);
                frame();
                require(!panel.viewport_fly_hides_cursor(),
                        "Stage UI: releasing an armed flight kept the cursor hidden");
                snapshot.manual_active = true;
                frame();
            }
            // Focus loss ends the flight and brings the cursor back.
            {
                move(scene_pt);
                io.AddMouseButtonEvent(1, true);
                frame();
                require(panel.viewport_fly_hides_cursor(), "Stage UI: the fourth flight did not start");
                snapshot.focused = false;
                frame();
                require(!panel.sandbox_fly_active() && !panel.viewport_fly_hides_cursor(),
                        "Stage UI: focus loss left the cursor hidden");
                snapshot.focused = true;
                io.AddMouseButtonEvent(1, false);
                frame();
            }
            // RMB-hold flight must still work in an empty scene (0 placed items).
            {
                const unsigned saved_count = dolly::scene_sandbox_stub.count;
                dolly::scene_sandbox_stub.count = 0;
                move(scene_pt);
                io.AddMouseButtonEvent(1, true);
                frame();
                frame();
                require(panel.sandbox_fly_active(),
                        "Stage UI: RMB-hold flight failed in an empty scene");
                io.AddMouseButtonEvent(1, false);
                frame();
                dolly::scene_sandbox_stub.count = saved_count;
            }
            // RMB over the Anim / Campaths dock never flies.
            const ImVec4 dock_rect = panel.anim_rect(0);
            const ImVec2 over_dock = dock_rect.z > dock_rect.x
                                         ? ImVec2((dock_rect.x + dock_rect.z) * .5f,
                                                  (dock_rect.y + dock_rect.w) * .5f)
                                         : ImVec2(960.0f, 1060.0f);
            move(over_dock);
            dolly::orbit_steps.clear();
            io.AddMouseButtonEvent(1, true);
            frame();
            move(ImVec2(over_dock.x + 30, over_dock.y));
            require(!panel.sandbox_fly_active() && dolly::orbit_steps.empty(),
                    "Stage UI: RMB over the dock started flight");
            require(!panel.viewport_fly_hides_cursor(),
                    "Stage UI: RMB over the dock hid the cursor");
            io.AddMouseButtonEvent(1, false);
            frame();
            move(ImVec2(-100, -100));
            settle(2);
        }
        SetEnvironmentVariableA("DOLLY_PARTICLE_CATALOG_DIR", nullptr);
        std::filesystem::remove_all(catalog_dir, error);
        dolly::stage_fx_stub = saved_fx;
        dolly::anim_timeline_stub = saved_timeline_fx;
        move(ImVec2(-100, -100));
        settle(4);
    }
    // Replay-to-Stage animated span lift (L2-02) disclosure in Replay Export drawer.
    {
        const bool was_stage = snapshot.stage;
        snapshot.stage = false;
        snapshot.paused = true;
        snapshot.busy = false;
        settle(4);
        open_tab(4);
        settle(4);
        activate(4, "Lift to Stage##replay-lift");
        settle(4);
        auto pick_seg = [&](const char* seg_id, int idx) {
            for (const char* part : {"##rail-tab4", "##drawer-scroll"}) {
                auto* w = find(part);
                if (!w)
                    continue;
                ctx->NavNextActivateId = ImHashData(&idx, sizeof(idx), w->GetID(seg_id));
                frame();
            }
        };
        pick_seg("##lift-filter", 1);
        settle(2);
        pick_seg("##lift-cam", 1);
        settle(2);
        capture("replay_lift_stage");
        const auto lift_acts = activate(4, "Lift to Stage##replay-lift-go");
        bool saw_lift = false;
        for (const auto& act : lift_acts) {
            if (act.action == dolly::EditorAction::ReplayLiftToStage && act.value == 1.0 &&
                act.pose[3] == 1.0)
                saw_lift = true;
        }
        require(saw_lift,
                "Replay UI: Lift to Stage did not send ReplayLiftToStage (246) with camera_source");
        activate(4, "Lift to Stage##replay-lift");
        panel.close_rail_drawers();
        // Kara glass Loading & "Stage shot ready -> Open in Stage" modals.
        snapshot.replay_lift_state = dolly::kEditorLiftSampling;
        std::snprintf(snapshot.message, sizeof(snapshot.message),
                      "Sampling 3 heroes and live F9 camera motion (3.0 s)...");
        settle(6);
        capture("replay_lift_modal_loading");
        snapshot.replay_lift_state = dolly::kEditorLiftReady;
        std::snprintf(snapshot.message, sizeof(snapshot.message),
                      "Lifted 3 heroes + live F9 camera: midtown_fight.dolly.json");
        settle(6);
        capture("replay_lift_modal_ready");
        {
            auto* mw = find("##replay-lift-modal");
            require(mw != nullptr, "Replay UI: Lift to Stage Ready modal did not draw");
            const std::size_t before = observed_actions.size();
            ctx->NavNextActivateId = mw->GetID("Open in Stage##lift-modal-open");
            frame();
            frame();
            bool saw_open = false;
            for (std::size_t i = before; i < observed_actions.size(); ++i)
                if (observed_actions[i].action == dolly::EditorAction::ReplayLiftToStage &&
                    observed_actions[i].value == double(dolly::kReplayLiftOpOpenInStage))
                    saw_open = true;
            require(saw_open, "Replay UI: Open in Stage button did not send op 10");
        }
        snapshot.replay_lift_state = dolly::kEditorLiftIdle;
        std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Stage ready.");
        snapshot.stage = was_stage;
        settle(2);
    }
    auto find_act = [](const std::vector<ObservedAction>& actions,
                       dolly::EditorAction kind) -> const ObservedAction* {
        for (const auto& act : actions)
            if (act.action == kind)
                return &act;
        return nullptr;
    };
    // Replay Camera Rig (L3-19) in Replay Camera drawer.
    {
        const bool was_stage = snapshot.stage;
        snapshot.stage = false;
        snapshot.paused = true;
        snapshot.busy = false;
        settle(4);
        open_tab(0);
        panel.set_cam_tab(2);  // Motion tab (Auto path)
        settle(4);
        {
            auto activate_seg_r = [&](unsigned tab, const char* seg, int idx) {
                char name[32];
                std::snprintf(name, sizeof(name), "##rail-tab%u", tab);
                observed_actions.clear();
                for (const char* part : {static_cast<const char*>(name), "##drawer-scroll"}) {
                    auto* window = find(part);
                    if (!window)
                        continue;
                    const ImGuiID sid = window->GetID(seg);
                    ctx->NavNextActivateId = ImHashData(&idx, sizeof(idx), sid);
                    frame();
                    if (!observed_actions.empty())
                        break;
                }
            };
            activate_seg_r(0, "##cam-rig", 3);  // Orbit
            settle(4);
            capture("replay_camera_rig");
            const auto rig_acts = activate(0, "Build camera path##cam-rig-build");
            const auto* rig = find_act(rig_acts, dolly::EditorAction::ApplyCameraRig);
            require(rig && rig->pose[0] == 3.0 && rig->pose[2] == 4.0,
                    "Replay UI: Build camera path did not send ApplyCameraRig (247)");
            activate_seg_r(0, "##cam-rig", 0);  // Off
        }
        panel.set_cam_tab(0);
        snapshot.stage = was_stage;
        settle(4);
    }
    // Stage Library Lights (+ Plume + Fog volume), Fog Volume Inspector + 3D helper,
    // Constraints & 1-Click Prop Hand-Off Inspector, and Rig Hero Take + Ragdoll Settle.
    {
        snapshot.stage = true;
        snapshot.paused = true;
        snapshot.busy = false;
        const auto saved_scene = dolly::scene_sandbox_stub;
        const auto saved_cons = dolly::stage_constraints_stub;
        auto ext_scene = saved_scene;
        // Append a localized SDF Fog Volume in front of the camera.
        dolly::SceneSandboxItem fog_item{};
        fog_item.uid = 109;
        fog_item.library_index = dolly::scene_sandbox::kFogVolumeIndex;
        fog_item.light_type = dolly::scene_sandbox::kWireOmni; // Box
        fog_item.flags = dolly::scene_sandbox::kRowVisible | dolly::scene_sandbox::kRowFogVolume;
        fog_item.position[0] = 280.0f;
        fog_item.position[1] = 20.0f;
        fog_item.position[2] = 72.0f;
        fog_item.scale = 1.0f;
        fog_item.color[0] = 0.68f;
        fog_item.color[1] = 0.78f;
        fog_item.color[2] = 0.90f;
        fog_item.intensity = 0.85f;
        fog_item.radius = 256.0f;
        fog_item.inner_cone = 1.0f;
        fog_item.outer_cone = 0.5f;
        fog_item.softness = 0.35f;
        fog_item.fog_height_falloff = 0.25f;
        std::snprintf(fog_item.name, sizeof(fog_item.name), "Alley Fog");
        const unsigned fog_idx = ext_scene.count;
        if (fog_idx < dolly::scene_sandbox::kMaxItems) {
            ext_scene.items[fog_idx] = fog_item;
            ext_scene.count = fog_idx + 1;
            ext_scene.sequence += 2;
        }
        dolly::scene_sandbox_stub = ext_scene;

        // Populate DLYCON01 with one active Parent constraint on the Prop (item 0 -> Hero item 1).
        auto cons_cfg = std::make_shared<dolly::stage_constraints::Config>();
        cons_cfg->sequence = 2;
        cons_cfg->constraint_count = 1;
        auto& c0 = cons_cfg->constraints[0];
        c0.id = 1;
        c0.slave_uid = ext_scene.items[0].uid;
        c0.target_uid = ext_scene.items[1].uid;
        c0.kind = dolly::stage_constraints::Kind::Parent;
        c0.target_anchor = dolly::stage_constraints::Anchor::HandR;
        c0.maintain_offset = true;
        c0.muted = false;
        c0.influence = 1.0f;
        dolly::stage_constraints_stub = cons_cfg;
        settle(4);

        // 1. Stage Library -> Lights tab (shows 5 lights + Plume + Fog volume)
        open_tab(10);
        settle(4);
        if (auto* lib = find("##drawer-scroll") ? find("##drawer-scroll") : find("##rail-tab10")) {
            const int lights_idx = 2;
            ctx->NavNextActivateId =
                ImHashData(&lights_idx, sizeof(lights_idx), lib->GetID("##sandbox-source-tabs"));
            frame();
        }
        settle(4);
        capture("stage_library_fog");

        // 2. Stage Scene -> Fog Volume Inspector + 3D wireframe helper
        {
            dolly::scene_sandbox_stub.selected = int(fog_idx);
            dolly::scene_sandbox_stub.sequence += 2;
            open_tab(6);
            settle(6);
        }
        capture("stage_fog_volume");

        // 3. Stage Scene -> Prop selected + Constraints & Prop Hand-Off disclosure
        dolly::scene_sandbox_stub.selected = 0;
        dolly::scene_sandbox_stub.sequence += 2;
        settle(6);
        activate(6, "Constraints");
        settle(6);
        if (auto* sc = find("##drawer-scroll")) {
            sc->Scroll.y = sc->ScrollMax.y;
            settle(3);
        }
        capture("stage_constraints");
        {
            const auto handoff_acts = activate(6, "Hand off here##con-handoff");
            const auto* ho = find_act(handoff_acts, dolly::EditorAction::SceneStageConstraint);
            require(ho && ho->pose[0] == double(dolly::kConstraintOpHandoff),
                    "Stage UI: Hand off here did not send SceneStageConstraint (248)");
        }
        activate(6, "Constraints");
        settle(2);

        // 4. Stage Rig drawer -> Live Hero Take Recorder & Ragdoll Pose Settle
        dolly::scene_sandbox_stub.selected = 1;
        dolly::scene_sandbox_stub.sequence += 2;
        panel.close_rail_drawers();
        settle(40);
        {
            auto* pill = find("##rail-tab7");
            require(pill != nullptr, "Stage UI: the Rig pill is missing for hero take/ragdoll");
            ctx->NavNextActivateId = pill->GetID("##rail-button");
            frame();
            settle(40);
            require(panel.rail_rig_drawer_open(),
                    "Stage UI: the Rig drawer did not open for hero take/ragdoll");
        }
        activate(7, "Ragdoll settle");
        settle(12);
        activate(7, "Fwd##ragdoll-pre-1");
        settle(30);
        if (auto* sc = find("##drawer-scroll")) {
            sc->Scroll.y = sc->ScrollMax.y;
            settle(4);
        }
        capture("stage_rig_take_ragdoll");
        {
            const auto rag_acts = activate(7, "Settle pose at playhead##ragdoll-go");
            const auto* rag = find_act(rag_acts, dolly::EditorAction::SceneRagdollSettle);
            require(rag && rag->pose[0] == 1.0,
                    "Stage UI: Settle pose at playhead did not send SceneRagdollSettle (250)");
            const auto take_acts = activate(7, "Record live take##rig-hero-take-start");
            const auto* tk = find_act(take_acts, dolly::EditorAction::SceneHeroTake);
            require(tk && tk->pose[0] == double(dolly::kHeroTakeOpStart) && tk->pose[1] == 0.0,
                    "Stage UI: Record live take did not send default full-body+FX SceneHeroTake");
            // Open Live take options and verify Pose keys + VFX toggle layout cleanly.
            activate(7, "Live take options");
            settle(8);
            if (auto* sc = find("##drawer-scroll")) {
                sc->Scroll.y = sc->ScrollMax.y;
                settle(4);
            }
            capture("stage_rig_take_options");
            activate(7, "Live take options");
            settle(4);
        }
        snapshot.hero_take_recording = true;
        settle(4);
        if (auto* sc = find("##drawer-scroll")) {
            sc->Scroll.y = sc->ScrollMax.y;
            settle(3);
        }
        capture("stage_rig_take_active");
        // Verify the non-interactive Play-Hero live-take HUD pill when owner == GameUI.
        {
            const auto prev_owner = snapshot.owner;
            snapshot.owner = dolly::EditorOwner::GameUI;
            require(panel.hero_take_notice_visible(snapshot),
                    "Stage UI: Play-Hero live-take HUD pill did not activate under GameUI");
            settle(6);
            auto* take_win = find("##hero-take-recording");
            require(take_win != nullptr && take_win->Active,
                    "Stage UI: Play-Hero live-take HUD pill window was not drawn");
            capture("stage_hero_take_pill");
            snapshot.owner = prev_owner;
            panel.reset_hero_take_notice_clock();
        }
        snapshot.hero_take_recording = false;
        activate(7, "Ragdoll settle");
        // Verify Face tab stays always visible in the proportional 7-tab Pose bar,
        // both for a full-face hero and a no-face hero (kFeatureFace == 0).
        {
            const auto saved_rig_info = sr::rig_info_stub;
            auto full_info = std::make_shared<sr::RigInfo>();
            if (saved_rig_info)
                *full_info = *saved_rig_info;
            full_info->detail_features =
                dolly::rig::kFeatureHands | dolly::rig::kFeatureFace | dolly::rig::kFeatureExtras;
            full_info->ik_mask = 0xFu;
            full_info->mesh_groups = {"Jacket", "Hat"};
            full_info->mesh_default = 3ull;
            sr::rig_info_stub = full_info;
            settle(6);
            if (auto* sc = find("##drawer-scroll"))
                sc->Scroll.y = 0.0f;
            activate(7, "Face##rig-section-face");
            settle(8);
            capture("stage_rig_face_full");
            auto no_face_info = std::make_shared<sr::RigInfo>(*full_info);
            no_face_info->detail_features = dolly::rig::kFeatureHands;
            no_face_info->mesh_groups.clear();
            sr::rig_info_stub = no_face_info;
            settle(6);
            require(panel.sandbox_rig_rect(36).z > panel.sandbox_rig_rect(36).x,
                    "Stage UI: Face Cap link disappeared when kFeatureFace == 0");
            capture("stage_rig_face_none");
            sr::rig_info_stub = saved_rig_info;
            settle(4);
        }
        dolly::scene_sandbox_stub = saved_scene;
        dolly::stage_constraints_stub = saved_cons;
        settle(4);

        // 5. Stage prop deselection: empty-space click, Esc cascade, Deselect button, and
        //    freeing the MMB orbit pivot away from the placed prop's XYZ orb.
        {
            dolly::scene_sandbox_stub = saved_scene;
            dolly::scene_sandbox_stub.selected = 0; // Crate prop at (300, -150, -20)
            dolly::scene_sandbox_stub.sequence += 2;
            panel.close_rail_drawers();
            settle(20);
            require(panel.sandbox_selection() == 0 && panel.sandbox_has_selection(),
                    "Stage deselect: crate was not selected");
            // Empty-space left click deselects the prop and emits SceneSandboxSelect(-1).
            observed_actions.clear();
            const ImVec2 empty_vp(1400.0f, 180.0f);
            io.AddMousePosEvent(empty_vp.x, empty_vp.y);
            settle(2);
            io.AddMouseButtonEvent(0, true);
            frame();
            require(panel.sandbox_pointer_consumed(),
                    "Stage deselect: empty-space click was not consumed");
            io.AddMouseButtonEvent(0, false);
            frame();
            require(panel.sandbox_selection() == ~0u && !panel.sandbox_has_selection(),
                    "Stage deselect: empty-space click did not clear selection");
            const auto* sel_act = find_act(observed_actions, dolly::EditorAction::SceneSandboxSelect);
            require(sel_act && sel_act->value == -1.0,
                    "Stage deselect: empty-space click did not emit SceneSandboxSelect(-1)");
            dolly::scene_sandbox_stub.selected = dolly::scene_sandbox::kAllSelected;
            dolly::scene_sandbox_stub.sequence += 2;
            settle(4);

            // With no prop selected, MMB orbit pivots in front of the camera instead of the crate.
            dolly::orbit_steps.clear();
            io.AddMousePosEvent(empty_vp.x, empty_vp.y);
            settle(2);
            io.AddMouseButtonEvent(2, true);
            frame();
            io.AddMousePosEvent(empty_vp.x + 20.0f, empty_vp.y);
            frame();
            require(!dolly::orbit_steps.empty(), "Stage deselect: MMB orbit did not run when deselected");
            const auto& step = dolly::orbit_steps.back();
            const double crate_dist = std::hypot(step.pivot[0] - 300.0, step.pivot[1] - (-150.0));
            require(crate_dist > 50.0,
                    "Stage deselect: orbit pivot stayed locked on the deselected prop");
            io.AddMouseButtonEvent(2, false);
            settle(2);

            // Esc cascade: with Scene drawer open, first Esc closes drawer (keeping selection),
            // second Esc deselects the prop.
            dolly::scene_sandbox_stub.selected = 0;
            dolly::scene_sandbox_stub.sequence += 2;
            settle(4);
            if (auto* pill = find("##rail-tab6")) {
                ctx->NavNextActivateId = pill->GetID("##rail-button");
                frame();
                settle(30);
            }
            require(panel.rail_scene_drawer_open() && panel.sandbox_selection() == 0,
                    "Stage deselect: Scene drawer did not open with crate selected");
            panel.escape_rail_drawers();
            settle(12);
            require(!panel.rail_scene_drawer_open() && panel.sandbox_selection() == 0,
                    "Stage deselect: first Esc did not close the drawer while keeping selection");
            observed_actions.clear();
            panel.escape_rail_drawers();
            frame();
            require(panel.sandbox_selection() == ~0u,
                    "Stage deselect: second Esc did not deselect the prop");
            const auto* esc_act = find_act(observed_actions, dolly::EditorAction::SceneSandboxSelect);
            require(esc_act && esc_act->value == -1.0,
                    "Stage deselect: Esc did not emit SceneSandboxSelect(-1)");

            // Scene drawer Deselect button clears selection cleanly.
            dolly::scene_sandbox_stub.selected = 0;
            dolly::scene_sandbox_stub.sequence += 2;
            settle(4);
            if (auto* pill = find("##rail-tab6")) {
                ctx->NavNextActivateId = pill->GetID("##rail-button");
                frame();
                settle(30);
            }
            const auto desel_acts = activate(6, "Deselect##sandbox-deselect");
            const auto* btn_act = find_act(desel_acts, dolly::EditorAction::SceneSandboxSelect);
            require(btn_act && btn_act->value == -1.0 && panel.sandbox_selection() == ~0u,
                    "Stage deselect: Deselect button did not clear selection");

            // Rig drawer open on a character rig: empty-space click must NOT drop the character.
            dolly::scene_sandbox_stub.selected = 1; // Character rig
            dolly::scene_sandbox_stub.sequence += 2;
            panel.close_rail_drawers();
            settle(40);
            if (auto* pill = find("##rail-tab7")) {
                ctx->NavNextActivateId = pill->GetID("##rail-button");
                frame();
                settle(40);
            }
            require(panel.rail_rig_drawer_open() && panel.sandbox_selection() == 1,
                    "Stage deselect: Rig drawer did not open with character selected");
            observed_actions.clear();
            io.AddMousePosEvent(empty_vp.x, empty_vp.y);
            settle(2);
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            frame();
            require(panel.sandbox_selection() == 1 && observed_actions.empty(),
                    "Stage deselect: empty click in Rig drawer unexpectedly dropped the character");

            panel.close_rail_drawers();
            dolly::scene_sandbox_stub = saved_scene;
            settle(4);
        }
    }
    io.AddMousePosEvent(-100, -100);
    settle(2);

    if (device) {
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
    dolly::anim_timeline_stub = saved_timeline;
    sr::clip_catalog_stub = saved_catalog;
    sr::anim_clock_stub = saved_clock;
    std::printf("Stage UI: Camera, Follow, Bone camera, Export, Rig, cinematography "
                "drawers and Stage FX passed on a live stage.\n");
}
