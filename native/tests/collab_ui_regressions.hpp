#pragma once
// Stage Collab in the Unified Studio at 1920x1080 (WARP proof captures when
// `output` is set):
//  - the searchable Kara Collab modal: Host / Join while disconnected, the
//    room strip, three live peers and the workshop actions while hosting,
//    live filtering, keyboard Join from a typed room code and Esc;
//  - viewport presence: two remote camera frustums with name tags, an
//    "Edited by Alex" soft-lock ring on Key Spot, the Outliner's "Editing:
//    Alex" chip and the tool strip's live Collab pill;
//  - the local soft lock: a gizmo drag sends CollabCommand drag_lock acquire
//    and release, and releases it the frame playback starts or the role drops
//    to Viewer mid-drag; a guest never grabs an object another peer holds;
//    a Viewer's gizmo (mouse or modal G) never starts, not even for a frame;
//  - join codes: a room code, a full 21-byte IPv4 LAN host:port and a
//    24-byte maximum ride as four exact chunks in pose[1..4].
static std::shared_ptr<dolly::CollabSnapshot> collab_fixture(std::uint32_t state,
                                                             std::uint32_t local_role) {
    auto c = std::make_shared<dolly::CollabSnapshot>();
    c->sequence = 2;
    c->state = state;
    c->mode = dolly::kCollabModeRelay;
    if (state != dolly::kCollabConnected)
        return c;
    c->local_peer_id = 100;
    c->local_role = local_role;
    c->default_role = dolly::kCollabRoleViewer;
    c->peer_count = 3;
    std::snprintf(c->room_code, sizeof(c->room_code), "DOLLY-7K4M9P");
    auto& andrew = c->peers[0];
    andrew.peer_id = 100;
    andrew.role = local_role;
    andrew.flags = dolly::kPeerSelf | dolly::kPeerCameraValid;
    andrew.color_rgba = 0xF5A524FF;
    andrew.camera = {-180, 0, 110, 10, 0, 0, 90};
    std::snprintf(andrew.name, sizeof(andrew.name), "Andrew");
    auto& alex = c->peers[1];
    alex.peer_id = 101;
    alex.role = dolly::kCollabRoleEditor;
    alex.flags = dolly::kPeerCameraValid | dolly::kPeerDragging;
    alex.color_rgba = 0x4FC3F7FF;
    alex.selected_uid = alex.dragging_uid = 9;
    alex.camera = {60, 90, 140, 0, -56.3, 0, 80};
    std::snprintf(alex.name, sizeof(alex.name), "Alex");
    std::snprintf(alex.activity, sizeof(alex.activity), "Dragging Key Spot");
    auto& sam = c->peers[2];
    sam.peer_id = 102;
    sam.role = dolly::kCollabRoleViewer;
    sam.flags = dolly::kPeerCameraValid | dolly::kPeerFollowingMe;
    sam.color_rgba = 0xB388FFFF;
    sam.follow_peer_id = 100;
    sam.camera = {140, -40, 60, 26.6, 0, 0, 0};
    std::snprintf(sam.name, sizeof(sam.name), "Sam");
    std::snprintf(sam.activity, sizeof(sam.activity), "Following you");
    return c;
}

static void collab_ui_regressions(const char* output) {
    namespace ss = dolly::scene_sandbox;
    namespace sr = dolly::scene_sandbox_runtime;
    const ImVec2 size(1920, 1080);
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_actions = observed_actions;
    auto saved_stub = std::make_unique<dolly::SceneSandboxConfig>(dolly::scene_sandbox_stub);
    const auto saved_info = sr::rig_info_stub;
    const auto saved_poses = dolly::rig_pose_stub;
    const auto saved_collab = dolly::editor_collab_snapshot();
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.DisplaySize = size;
    io.DeltaTime = 1.f / 60;
    io.IniFilename = nullptr;
    dolly::OverlayPanel panel;
    panel.set_studio_layout(true);
    panel.set_studio_outliner_open(true);
    panel.set_studio_library_open(false);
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
    snapshot.pose = {-180, 0, 110, 10, 0, 0, 1.0};
    std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Stage ready.");

    // The Studio fixture: a crate, Haze, a held crate and the Key Spot light.
    auto& sb = dolly::scene_sandbox_stub;
    std::memset(&sb, 0, sizeof(sb));
    sb.sequence = 8;
    sb.flags = ss::kHeaderActive | ss::kHeaderThumbs;
    sb.count = 4;
    sb.selected = 0;
    if (const char* local = std::getenv("LOCALAPPDATA"))
        std::snprintf(sb.cache_dir.data(), sb.cache_dir.size(),
                      "%s\\DeadlockDolly\\cache\\scene_sandbox", local);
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
    auto& held = sb.items[2];
    held = crate;
    held.uid = 7;
    held.position[0] = 60.0f;
    held.position[1] = -260.0f;
    std::snprintf(held.name, sizeof(held.name), "Citi Crate 02");
    auto& light = sb.items[3];
    light.uid = 9;
    light.flags = ss::kRowVisible | ss::kRowShadows | ss::kRowLight;
    light.library_index = ss::kFirstLightIndex + 1;
    light.light_type = 1u;
    light.is_light = true;
    light.scale = 1.0f;
    light.position[0] = 220.0f;
    light.position[1] = -150.0f;
    light.position[2] = 140.0f;
    light.color[0] = 1.0f;
    light.color[1] = 0.85f;
    light.color[2] = 0.65f;
    light.intensity = 6.5f;
    light.radius = 220.0f;
    light.inner_cone = 22.0f;
    light.outer_cone = 42.0f;
    std::snprintf(light.name, sizeof(light.name), "Key Spot");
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
        // As render_overlay: playback skips the viewport and cancels its
        // gestures instead.
        if (snapshot.playing)
            panel.cancel_sandbox_interaction();
        else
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
    auto key = [&](ImGuiKey k) {
        io.AddKeyEvent(k, true);
        frame();
        io.AddKeyEvent(k, false);
        frame();
    };
    auto collab_ops = [&](unsigned op) {
        std::vector<ObservedAction> hits;
        for (const auto& a : observed_actions)
            if (a.action == dolly::EditorAction::CollabCommand && unsigned(a.pose[0]) == op)
                hits.push_back(a);
        return hits;
    };
    if (output) {
        D3D_FEATURE_LEVEL level{};
        require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
                                            0, D3D11_SDK_VERSION, &device, &level, &context)),
                "Collab capture WARP device failed");
        require(ImGui_ImplDX11_Init(device, context), "Collab capture renderer failed");
        ImGui_ImplDX11_NewFrame();
        background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(device));
        require(background != 0, "Collab capture background missing");
        dolly::sandbox_catalog::textures::attach(device);
        desc.Width = static_cast<UINT>(size.x);
        desc.Height = static_cast<UINT>(size.y);
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)) &&
                    SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
                "Collab capture target failed");
        std::error_code error;
        std::filesystem::create_directories(output, error);
    }
    auto capture = [&](const char* name) {
        frame();
        if (!device)
            return;
        frame();
        const float clear[] = {.36f, .38f, .42f, 1};
        context->ClearRenderTargetView(view, clear);
        context->OMSetRenderTargets(1, &view, nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        D3D11_TEXTURE2D_DESC staging = desc;
        staging.BindFlags = 0;
        staging.Usage = D3D11_USAGE_STAGING;
        staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* readback = nullptr;
        require(SUCCEEDED(device->CreateTexture2D(&staging, nullptr, &readback)),
                "Collab capture readback failed");
        context->CopyResource(readback, target);
        D3D11_MAPPED_SUBRESOURCE pixels{};
        require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &pixels)),
                "Collab capture map failed");
        const auto path = std::filesystem::path(output) / (std::string(name) + ".ppm");
        std::ofstream file(path, std::ios::binary);
        file << "P6\n" << desc.Width << " " << desc.Height << "\n255\n";
        for (unsigned y = 0; y < desc.Height; ++y)
            for (unsigned x = 0; x < desc.Width; ++x)
                file.write(static_cast<const char*>(pixels.pData) + y * pixels.RowPitch + x * 4,
                           3);
        context->Unmap(readback, 0);
        readback->Release();
        std::printf("Collab capture: %s\n", path.u8string().c_str());
    };
    auto modal_on_screen = [&](const char* what) {
        const ImVec4 card = panel.studio_rect(5);
        if (!find("##studio-collab") || card.z <= card.x || card.w <= card.y ||
            card.x < 0 || card.y < 0 || card.z > size.x || card.w > size.y) {
            std::fprintf(stderr, "%s: collab card %.1f %.1f %.1f %.1f\n", what, card.x, card.y,
                         card.z, card.w);
            require(false, "Collab: the modal is missing or leaves the screen");
        }
    };

    // 1. Disconnected: the strip's Host / Join and four searchable actions.
    dolly::editor_set_collab_snapshot_for_test(collab_fixture(dolly::kCollabDisconnected, 0));
    settle(20);
    require(panel.collab_drawn().strip_pill, "Collab: the Stage tool strip has no Collab pill");
    require(panel.collab_drawn().frustums == 0 && panel.collab_drawn().tags == 0,
            "Collab: presence drew while disconnected");
    panel.set_studio_collab_open(true);
    settle(6);
    modal_on_screen("disconnected");
    require(panel.collab_drawn().modal_rows == 4 && panel.collab_drawn().peer_rows == 0,
            "Collab: the disconnected modal does not list its four actions");
    require(panel.rail_drawers_open(), "Collab: rail_drawers_open ignores the Collab modal");
    capture("collab_modal_disconnected");
    // Local LAN: the code field asks for a host:port (or a room code).
    panel.set_studio_collab_mode(1);
    settle(3);
    capture("collab_modal_lan");
    panel.set_studio_collab_mode(0);
    settle(2);
    // Live filter.
    panel.set_studio_collab_query("lan");
    settle(3);
    require(panel.collab_drawn().modal_rows == 1, "Collab: the filter did not narrow to LAN");
    // A typed room code joins from the list with Enter (three exact chunks).
    panel.set_studio_collab_query("dolly-7k4m9p");
    settle(3);
    require(panel.collab_drawn().modal_rows == 1, "Collab: a typed room code offers no Join");
    observed_actions.clear();
    key(ImGuiKey_Enter);
    {
        const auto joins = collab_ops(dolly::kCollabOpJoin);
        require(joins.size() == 1 && joins[0].value == 0,
                "Collab: Enter on the Join row sent no Relay join");
        char code[dolly::kCollabCodeMaxBytes + 1]{};
        require(dolly::decode_room_code_chunks(&joins[0].pose[1], code, sizeof(code)) &&
                    std::strcmp(code, "DOLLY-7K4M9P") == 0 && joins[0].pose[5] == 0 &&
                    joins[0].pose[6] == 0,
                "Collab: the join carried the wrong room code chunks");
    }
    // A full IPv4 LAN host:port (21 bytes) and a 24-byte maximum join whole.
    for (const char* lan : {"192.168.100.200:47830", "WKST-LAN-HOST.LOCAL:4783"}) {
        panel.set_studio_collab_query(lan);
        settle(3);
        require(panel.collab_drawn().modal_rows == 1, "Collab: a typed LAN address offers no Join");
        observed_actions.clear();
        key(ImGuiKey_Enter);
        const auto joins = collab_ops(dolly::kCollabOpJoin);
        require(joins.size() == 1, "Collab: Enter on a LAN Join row sent no join");
        char code[dolly::kCollabCodeMaxBytes + 1]{};
        require(dolly::decode_room_code_chunks(&joins[0].pose[1], code, sizeof(code)) &&
                    std::strcmp(code, lan) == 0 && joins[0].pose[5] == 0 && joins[0].pose[6] == 0 &&
                    dolly::valid_collab_command(joins[0].value, joins[0].pose),
                "Collab: a LAN host:port did not ride whole in pose[1..4]");
    }
    panel.set_studio_collab_query("");
    settle(2);
    // Escape closes it (and the hotkey path ran this frame).
    panel.escape_rail_drawers();
    settle(2);
    require(!panel.studio_collab_open(), "Collab: escape_rail_drawers did not close the modal");

    // 2. Hosting a How-to workshop: three peers, the room strip and the
    //    Host's workshop actions.
    dolly::editor_set_collab_snapshot_for_test(
        collab_fixture(dolly::kCollabConnected, dolly::kCollabRoleHost));
    panel.set_studio_collab_open(true);
    settle(8);
    modal_on_screen("workshop");
    require(panel.collab_drawn().peer_rows == 3, "Collab: the host modal does not list 3 peers");
    require(panel.collab_drawn().modal_rows == 3 + 6,
            "Collab: the host modal does not list its six room actions");
    capture("collab_modal_workshop");
    panel.set_studio_collab_query("alex");
    settle(3);
    require(panel.collab_drawn().peer_rows == 1, "Collab: the filter did not narrow to Alex");
    observed_actions.clear();
    key(ImGuiKey_Enter);
    {
        const auto jumps = collab_ops(dolly::kCollabOpJumpPeer);
        require(jumps.size() == 1 && jumps[0].value == 101,
                "Collab: Enter on Alex's row did not jump to Alex");
    }
    require(!panel.studio_collab_open(), "Collab: Jump did not close the modal");
    panel.set_studio_collab_query("");

    // 3. Viewport presence with the modal closed.
    settle(10);
    {
        const auto& drawn = panel.collab_drawn();
        if (drawn.frustums != 2 || drawn.tags != 2 || drawn.lock_badges != 1 ||
            drawn.outliner_badges != 1 || !drawn.strip_pill) {
            std::fprintf(stderr, "presence: %u frustums, %u tags, %u locks, %u outliner, %d pill\n",
                         drawn.frustums, drawn.tags, drawn.lock_badges, drawn.outliner_badges,
                         int(drawn.strip_pill));
            require(false, "Collab: viewport presence is incomplete");
        }
    }
    capture("collab_viewport_presence");
    // Playback hides presence.
    snapshot.playing = true;
    settle(2);
    require(panel.collab_drawn().frustums == 0 && panel.collab_drawn().lock_badges == 0,
            "Collab: presence drew during playback");
    snapshot.playing = false;
    settle(2);

    // 4. The local soft lock follows a gizmo drag on the selected crate.
    dolly::VisualizationView vv{};
    vv.pose = snapshot.pose;
    vv.horizontal_fov = 90;
    vv.width = size.x;
    vv.height = size.y;
    vv.near_plane = 1;
    dolly::VisualizationPoint marker{};
    // Haze (uid 5) sits in the free middle of the stage.
    require(dolly::project_visualization_point(vv, std::array<double, 3>{260, -40, 0}, marker),
            "Collab: Haze did not project");
    sb.selected = 1;
    ++sb.sequence;
    settle(10);
    io.AddMousePosEvent(marker.x, marker.y);
    frame();
    observed_actions.clear();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMousePosEvent(marker.x + 40, marker.y + 20);
    settle(3);
    require(panel.sandbox_gizmo_active(), "Collab: the gizmo grab missed Haze");
    {
        const auto locks = collab_ops(dolly::kCollabOpDragLock);
        require(locks.size() == 1 && locks[0].value == 5 && locks[0].pose[1] == 1,
                "Collab: a gizmo drag did not acquire the soft lock");
        require(panel.collab_drag_lock_uid() == 5, "Collab: the held soft lock is not Haze");
    }
    io.AddMouseButtonEvent(0, false);
    settle(3);
    io.AddMousePosEvent(-100, -100);
    settle(2);
    {
        const auto locks = collab_ops(dolly::kCollabOpDragLock);
        require(locks.size() == 2 && locks[1].value == 5 && locks[1].pose[1] == 0,
                "Collab: the drag end did not release the soft lock");
        require(panel.collab_drag_lock_uid() == 0, "Collab: the soft lock outlived the drag");
    }
    // Let the post-release pose hold (.35 s) lapse so Haze is back where the
    // stub publishes it.
    settle(30);
    auto grab = [&](const dolly::VisualizationPoint& at) {
        io.AddMousePosEvent(at.x, at.y);
        frame();
        observed_actions.clear();
        io.AddMouseButtonEvent(0, true);
        frame();
    };
    auto let_go = [&] {
        io.AddMouseButtonEvent(0, false);
        settle(2);
        io.AddMousePosEvent(-100, -100);
        settle(2);
    };
    // Playback starting mid-drag releases the lock that very frame (the
    // viewport is skipped; cancel_sandbox_interaction ends the gesture).
    grab(marker);
    io.AddMousePosEvent(marker.x + 30, marker.y + 10);
    settle(2);
    require(panel.sandbox_gizmo_active() && panel.collab_drag_lock_uid() == 5,
            "Collab: the second drag did not take the soft lock");
    observed_actions.clear();
    snapshot.playing = true;
    frame();
    {
        const auto locks = collab_ops(dolly::kCollabOpDragLock);
        require(!panel.sandbox_gizmo_active() && panel.collab_drag_lock_uid() == 0 &&
                    locks.size() == 1 && locks[0].value == 5 && locks[0].pose[1] == 0,
                "Collab: playback did not release the soft lock at once");
    }
    snapshot.playing = false;
    let_go();
    // The Host's workshop switch demoting this editor to Viewer mid-drag ends
    // the drag and releases the lock on the same frame.
    dolly::editor_set_collab_snapshot_for_test(
        collab_fixture(dolly::kCollabConnected, dolly::kCollabRoleEditor));
    settle(2);
    grab(marker);
    io.AddMousePosEvent(marker.x + 30, marker.y + 10);
    settle(2);
    require(panel.sandbox_gizmo_active() && panel.collab_drag_lock_uid() == 5,
            "Collab: an Editor's drag did not take the soft lock");
    observed_actions.clear();
    dolly::editor_set_collab_snapshot_for_test(
        collab_fixture(dolly::kCollabConnected, dolly::kCollabRoleViewer));
    frame();
    require(!panel.sandbox_gizmo_active() && panel.collab_drag_lock_uid() == 0 &&
                collab_ops(dolly::kCollabOpDragLock).size() == 1,
            "Collab: a demotion to Viewer mid-drag kept the gesture or the lock");
    let_go();
    // A guest never grabs Key Spot while Alex holds its soft lock.
    dolly::editor_set_collab_snapshot_for_test(
        collab_fixture(dolly::kCollabConnected, dolly::kCollabRoleEditor));
    dolly::VisualizationPoint spot{};
    require(dolly::project_visualization_point(vv, std::array<double, 3>{220, -150, 140}, spot),
            "Collab: Key Spot did not project");
    sb.selected = 3;
    ++sb.sequence;
    settle(10);
    grab(spot);
    require(!panel.sandbox_gizmo_active(), "Collab: a locked object's gizmo started");
    io.AddMousePosEvent(spot.x + 40, spot.y + 20);
    settle(3);
    require(!panel.sandbox_gizmo_active() && collab_ops(dolly::kCollabOpDragLock).empty(),
            "Collab: a guest dragged an object another peer holds");
    let_go();
    sb.selected = 1;
    ++sb.sequence;
    settle(6);
    // The modal Move chord (G) over the stage: an Editor's starts (and takes
    // the lock); a Viewer's below never does.
    auto press_g = [&] {
        io.AddMousePosEvent(marker.x + 6, marker.y + 6);
        settle(2);
        observed_actions.clear();
        io.AddKeyEvent(ImGuiKey_G, true);
        frame();
        const bool started = panel.sandbox_gizmo_modal();
        io.AddKeyEvent(ImGuiKey_G, false);
        frame();
        return started;
    };
    require(press_g(), "Collab: an Editor's modal G did not start");
    require(panel.collab_drag_lock_uid() == 5, "Collab: a modal G did not take the soft lock");
    key(ImGuiKey_Escape);
    settle(2);
    require(!panel.sandbox_gizmo_active() && panel.collab_drag_lock_uid() == 0,
            "Collab: Esc did not end the modal G and release its lock");
    io.AddMousePosEvent(-100, -100);
    settle(2);

    // 5. A Viewer: the inspector says View only and a gizmo never starts.
    dolly::editor_set_collab_snapshot_for_test(
        collab_fixture(dolly::kCollabConnected, dolly::kCollabRoleViewer));
    settle(6);
    require(panel.collab_drawn().view_only_badge, "Collab: a Viewer's inspector lacks View only");
    grab(marker);
    require(!panel.sandbox_gizmo_active(), "Collab: a Viewer's gizmo started for a frame");
    io.AddMousePosEvent(marker.x + 40, marker.y + 20);
    settle(3);
    require(!panel.sandbox_gizmo_active(), "Collab: a Viewer's gizmo drag started");
    require(collab_ops(dolly::kCollabOpDragLock).empty(), "Collab: a Viewer asked for a lock");
    let_go();
    require(!press_g() && !panel.sandbox_gizmo_active(), "Collab: a Viewer's modal G started");
    require(collab_ops(dolly::kCollabOpDragLock).empty(),
            "Collab: a Viewer's modal G asked for a lock");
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
    dolly::editor_set_collab_snapshot_for_test(saved_collab);
    std::printf("Stage Collab: searchable modal (Host / Join, LAN host:port joins, peers, "
                "workshop actions, filter, Enter, Esc), presence frustums and tags, soft-lock "
                "badges, drag locks (playback / demotion release, foreign locks) and Viewer "
                "read-only passed.\n");
}
