#pragma once
// Stage mode's top drawers and the Rig drawer at 1080p (WARP proof captures
// when `output` is set):
//  - Camera: "Stage and shot", no replay tick stepper, a Timescale dropdown
//    that still sends SetPlaybackSpeed, and no "Show game HUD during replay";
//  - Follow: a Kara notice and inert controls (Preview Follow sends nothing);
//  - Bone camera: a Kara notice and inert controls (no attach action);
//  - Export: Camera path only (no Player POV even when the config still asks
//    for it), the .jsx / .usda camera files still toggle, and Export .crav is
//    off behind the RenderLock notice;
//  - Rig: the header Reset sends one whole-pose reset (action 171), then shows
//    the reset at once (the button rests until the publication moves on)
//    while the Anim timeline keeps its clip strips.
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
    open_tab(0);
    require(activate(0, "##cam-back").empty() && activate(0, "##cam-next").empty(),
            "Stage UI: the replay tick stepper is still offered on a stage");
    require(!sent(activate(0, "Show game HUD during replay"), dolly::EditorAction::SetReplayHud),
            "Stage UI: Show game HUD during replay is still offered on a stage");
    require(activate(0, "Capture camera here").size() == 1,
            "Stage UI: Capture camera here stopped working on a stage");
    capture("stage_camera");
    // The same ids still step a replay (the guard is the Stage bit, not a typo).
    snapshot.stage = false;
    settle(4);
    require(sent(activate(0, "##cam-next"), dolly::EditorAction::StepReplayTicks),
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

    // 4. Export: Camera path only, the camera files stay, .crav is Replay-only.
    open_tab(4);
    require(activate(4, "Export .crav").empty(),
            "Stage UI: Export .crav still sends RenderLock on a stage");
    require(!sent(activate(4, "##source"), dolly::EditorAction::SetVideoSource) &&
                !sent(activate(4, "##duration"), dolly::EditorAction::SetPovDuration),
            "Stage UI: the Player POV source or its replay duration is still offered");
    require(sent(activate(4, "Export After Effects camera (.jsx)"),
                 dolly::EditorAction::SetVideoAeCamera) &&
                sent(activate(4, "Export USD camera (.usda)"),
                     dolly::EditorAction::SetVideoUsdCamera),
            "Stage UI: the .jsx / .usda camera files stopped toggling on a stage");
    for (const char* label : {"Depth master (.mov)", "World layer", "Players layer",
                              "Effects layer", "Fixed-step export"})
        require(activate(4, label).size() == 1,
                "Stage UI: a capture layer or fixed-step toggle stopped working on a stage");
    require(activate(4, "Record POV").empty(),
            "Stage UI: the Record button still reads Record POV on a stage");
    require(sent(activate(4, "Record video"), dolly::EditorAction::StartVideo),
            "Stage UI: Record video stopped working on a stage");
    capture("stage_export");

    // 5. Rig: Reset keeps the Anim clips, ends the pose edits at once.
    panel.close_rail_drawers();
    settle(40);
    {
        auto* pill = find("##rail-tab7");
        require(pill != nullptr, "Stage UI: the Rig pill is missing");
        ctx->NavNextActivateId = pill->GetID("##rail-button");
        frame();
        settle(40);
        require(panel.rail_rig_drawer_open(), "Stage UI: the Rig drawer did not open");
    }
    {
        auto* bar = find("##lite-timeline");
        require(bar != nullptr, "Stage UI: the bottom dock is missing");
        ctx->NavNextActivateId = bar->GetID("Anim");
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
    std::printf("Stage UI: Camera, Follow, Bone camera, Export and Rig drawers passed on a "
                "live stage.\n");
}
