#pragma once
#include "dolly_post_fx_runtime.hpp"
#include "dolly_post_fx_wire.hpp"
#include "dolly_fx_filter_wire.hpp"
#include "dolly_demo_workspace_wire.hpp"
// The Unified Studio overlay at one resolution (WARP proof captures when
// `output` is set): every card is a Kara surface that hugs its content.
//  - + Library: Kara's asset browser at its real 378 px column, no second
//    "Asset browser" title and no Stop / restore footer inside the shelf;
//  - Scene Outliner: hugs its rows under the shelf, never under the dock;
//  - inspector: one header, hugging Kara's inspector with no dead space and
//    no footer; a hero adds Object | Rig;
//  - tool strip: docked flush on the dock's top edge, following a dragged
//    dock; Kara's drawers open upward from it and hug their bodies;
//  - Whisper Bar and Quick Search stay on screen.
// Publish a Post-FX block the way the editor does (a fresh even sequence each
// time) and let the runtime accept it, so the Look drawer draws those settings.
static void publish_test_post_fx(const ::post_fx::Settings& settings) {
    static std::uint32_t sequence = 0;
    static std::vector<unsigned char> memory(dolly::kMappingBytes);
    sequence += 2;
    const auto wire = ::post_fx::encode(settings, sequence);
    std::memcpy(memory.data() + ::post_fx::kWireOffset, &wire, sizeof(wire));
    dolly::post_fx_runtime::poll_editor_block(memory.data());
}

// The B-14 preview look: Print Film Warm LUT, halation, Panini warp and grain.
static ::post_fx::Settings test_post_fx_active() {
    ::post_fx::Settings p;
    p.flags = ::post_fx::kFlagLut | ::post_fx::kFlagHalation | ::post_fx::kFlagGrain |
              ::post_fx::kFlagWarpAutoZoom;
    p.warp = ::post_fx::kWarpPanini;
    p.values[::post_fx::kWarpStrength] = 0.55f;
    return p;
}

// A Live FX filter list as the publisher writes it (DLYFXF01): replay systems
// around a teamfight, or the Stage's placed cues. Headshot is muted.
static std::shared_ptr<const ::fx_filter::Snapshot> test_fx_filter(bool stage,
                                                                    bool hide_all = false) {
    struct Row {
        std::uint64_t hash;
        std::uint8_t category, flags;
        std::uint16_t instances;
        const char *path, *name, *owner;
    };
    namespace fx = ::fx_filter;
    static const Row replay[]{
        {0x8db03fa97c3b43ddull, fx::kAbilities, fx::kItemEmitting, 3,
         "particles/abilities/kelvin/ice_beam_dmg.vpcf", "Ice Beam Dmg", "Kelvin"},
        {0x2b6ecfac619c1c2eull, fx::kCombat, fx::kItemEmitting, 6,
         "particles/weapon_fx/trooper/trooper_muzzle_flash.vpcf", "Muzzle Flash", "Trooper"},
        {0x7645af4f3cbadb29ull, fx::kAbilities, fx::kItemEmitting, 1,
         "particles/abilities/seven/seven_storm_cloud.vpcf", "Storm Cloud", "Seven"},
        {0x82c84e544b1ab301ull, fx::kWorld, fx::kItemEmitting, 2,
         "particles/generic/sprint.vpcf", "Sprint", "World"},
        {0x5636d1a1b37609e7ull, fx::kCombat, fx::kItemEmitting, 4,
         "particles/impact_glass.vpcf", "Impact Glass", "Combat"},
        {0x6fb00b4ffb416d04ull, fx::kCombat, fx::kItemHidden, 1,
         "particles/generic/headshot.vpcf", "Headshot", "Combat"},
        {0xf6558e8d15c9278aull, fx::kAbilities, 0, 1,
         "particles/upgrades/mystical_piano_hit.vpcf", "Mystical Piano Hit", "Abilities"},
        {0x6fc231bc160f6595ull, fx::kWorld, 0, 1,
         "particles/trooper/trooper_death_sn.vpcf", "Death Sn", "Trooper"},
        {0x7dc56c7b53b8d9d9ull, fx::kWorld, 0, 1,
         "particles/npc/neutrals/generic_neutral/neutral_ambient.vpcf", "Neutral Ambient", "NPC"},
    };
    static const Row cues[]{
        {0x5755985a185c1aceull, fx::kWorld, fx::kItemEmitting, 2,
         "particles/environment/creep_campfire.vpcf", "Creep Campfire", "Stage"},
        {0x8db03fa97c3b43ddull, fx::kAbilities, fx::kItemEmitting, 1,
         "particles/abilities/kelvin/ice_beam_dmg.vpcf", "Ice Beam Dmg", "Kelvin"},
        {0x6fb00b4ffb416d04ull, fx::kCombat, fx::kItemHidden, 1,
         "particles/generic/headshot.vpcf", "Headshot", "Stage"},
        {0x7645af4f3cbadb29ull, fx::kAbilities, 0, 1,
         "particles/abilities/seven/seven_storm_cloud.vpcf", "Storm Cloud", "Stage"},
    };
    auto snap = std::make_shared<fx::Snapshot>();
    const Row* rows = stage ? cues : replay;
    const std::uint32_t count = stage ? std::uint32_t(std::size(cues))
                                      : std::uint32_t(std::size(replay));
    for (std::uint32_t i = 0; i < count; ++i) {
        auto& it = snap->items[i];
        it.hash = rows[i].hash;
        it.category = rows[i].category;
        it.flags = rows[i].flags;
        it.instances = rows[i].instances;
        fx::copy_text(it.path, rows[i].path);
        fx::copy_text(it.name, rows[i].name);
        fx::copy_text(it.owner, rows[i].owner);
        snap->live += it.emitting() ? 1u : 0u;
        snap->hidden += it.hidden() ? 1u : 0u;
    }
    snap->count = count;
    snap->sequence = 2;
    snap->revision = 1;
    snap->tick = stage ? 4200 : 41260;
    snap->key = 'V';
    snap->flags = fx::kFlagAvailable | (stage ? fx::kFlagStage : 0u) |
                  (hide_all ? fx::kFlagHideAll : 0u);
    return snap;
}

// Clicks a list row's Solo pill or mute eye (screen px from the published well rect).
static ImVec2 fx_filter_row_control(const ImVec4& well, float s, unsigned row, bool eye,
                                    bool scrolls) {
    const float pad = 4.0f * s;
    const float right = well.z - pad - (scrolls ? 10.0f * s : 0.0f);
    const float cy = well.y + pad + row * 40.0f * s + 19.0f * s;
    const float eye_x = right - 28.0f * s;
    if (eye)
        return ImVec2(eye_x + 12.0f * s, cy);
    return ImVec2(eye_x - 6.0f * s - 12.0f * s, cy);
}

// A replay loop workspace as the publisher writes it (DLYDWS01): In / Out
// around two kills (ticks 4000 and 5000), loop on and seamless, four
// bookmarks in three colours (one inside the region, one on the kill at 6000)
// and, optionally, the Resume offer.
static std::shared_ptr<const ::demo_workspace_wire::Snapshot> test_demo_workspace(
    bool resume, std::uint32_t flags = ~0u) {
    namespace dw = ::demo_workspace_wire;
    auto ws = std::make_shared<dw::Snapshot>();
    ws->sequence = 2;
    ws->revision = 3;
    ws->flags = flags != ~0u ? flags
                             : dw::kFlagAvailable | dw::kFlagHasIn | dw::kFlagHasOut |
                                   dw::kFlagLoopOn | dw::kFlagSeamless | dw::kFlagRangeOk |
                                   (resume ? dw::kFlagResume : 0u);
    ws->in_tick = 3600;
    ws->out_tick = 5200;
    ws->resume_tick = resume ? 7424 : 0;
    ws->range_ticks = 1600;
    for (unsigned i = 0; i < dw::kKeyActions; ++i)
        ws->keys[i] = dw::kDefaultKeys[i];
    struct Row {
        std::uint32_t tick;
        std::uint8_t color;
        const char* label;
    };
    static const Row rows[]{{3800, 3, "Push mid"},
                            {6000, 2, "Ult combo"},
                            {7100, 0, "Teamfight"},
                            {8600, 3, "Reset"}};
    for (const Row& row : rows) {
        auto& m = ws->markers[ws->marker_count++];
        m.tick = row.tick;
        m.color = row.color;
        dw::fit_label(row.label, m.label);
    }
    return ws;
}

static void studio_ui_regressions(const char* output, ImVec2 size = ImVec2(1920, 1080),
                                  float dpi = 1.0f, const char* tag = "1080p") {
    namespace ss = dolly::scene_sandbox;
    namespace sr = dolly::scene_sandbox_runtime;
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_actions = observed_actions;
    auto saved_stub = std::make_unique<dolly::SceneSandboxConfig>(dolly::scene_sandbox_stub);
    const auto saved_info = sr::rig_info_stub;
    const auto saved_poses = dolly::rig_pose_stub;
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
    panel.load_panel_fonts(dpi);
    if (dpi != 1.0f)
        ImGui::GetStyle().ScaleAllSizes(dpi);
    io.Fonts->Build();
    const float s = dolly::rail_layout_scale(io.DisplaySize);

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

    // A crate, Haze, a crate in her right hand and a spot light.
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
    {
        auto poses = std::make_shared<dolly::rig::PoseConfig>(*dolly::rig_pose_stub);
        dolly::rig::PoseEntry entry;
        entry.uid = held.uid;
        entry.pose.attach.parent = hero.uid;
        entry.pose.attach.point = dolly::rig::AttachPoint::HandR;
        poses->entries.push_back(std::move(entry));
        dolly::rig_pose_stub = poses;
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
    const auto empty = [](ImVec4 r) { return r.z <= r.x || r.w <= r.y; };
    const auto overlap = [](ImVec4 a, ImVec4 b) {
        return std::min(a.z, b.z) > std::max(a.x, b.x) + .5f &&
               std::min(a.w, b.w) > std::max(a.y, b.y) + .5f;
    };
    if (output) {
        D3D_FEATURE_LEVEL level{};
        require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
                                            0, D3D11_SDK_VERSION, &device, &level, &context)),
                "Studio capture WARP device failed");
        require(ImGui_ImplDX11_Init(device, context), "Studio capture renderer failed");
        ImGui_ImplDX11_NewFrame();
        background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(device));
        require(background != 0, "Studio capture background missing");
        dolly::sandbox_catalog::textures::attach(device);
        desc.Width = static_cast<UINT>(size.x);
        desc.Height = static_cast<UINT>(size.y);
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)) &&
                    SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
                "Studio capture target failed");
        std::error_code error;
        std::filesystem::create_directories(output, error);
    }
    auto capture = [&](const char* name) {
        frame();
        if (!device)
            return;
        frame();
        // A mid-grey stage so the glass, edges and dim read like in game.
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
                "Studio capture readback failed");
        context->CopyResource(readback, target);
        D3D11_MAPPED_SUBRESOURCE pixels{};
        require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &pixels)),
                "Studio capture map failed");
        const auto path =
            std::filesystem::path(output) / (std::string(name) + "_" + tag + ".ppm");
        std::ofstream file(path, std::ios::binary);
        file << "P6\n" << desc.Width << " " << desc.Height << "\n255\n";
        for (unsigned y = 0; y < desc.Height; ++y)
            for (unsigned x = 0; x < desc.Width; ++x)
                file.write(static_cast<const char*>(pixels.pData) + y * pixels.RowPitch + x * 4,
                           3);
        context->Unmap(readback, 0);
        readback->Release();
        std::printf("Studio capture: %s\n", path.u8string().c_str());
    };
    auto select = [&](unsigned index) {
        sb.selected = index;
        ++sb.sequence;
        settle(30);
    };
    // The cards never leave the screen, never overlap each other and never
    // run under the dock or the strip.
    auto layout_clean = [&](const char* what) {
        auto* dock = find("##lite-timeline");
        require(dock != nullptr, "Studio: the bottom dock is missing");
        const ImVec4 dock_rect(dock->Pos.x, dock->Pos.y, dock->Pos.x + dock->Size.x,
                               dock->Pos.y + dock->Size.y);
        for (unsigned a = 0; a < 5; ++a) {
            const ImVec4 ra = panel.studio_rect(a);
            if (empty(ra))
                continue;
            if (ra.x < -.5f || ra.y < -.5f || ra.z > io.DisplaySize.x + .5f ||
                ra.w > io.DisplaySize.y + .5f) {
                std::fprintf(stderr, "%s: card %u = %.1f %.1f %.1f %.1f\n", what, a, ra.x, ra.y,
                             ra.z, ra.w);
                require(false, "Studio: a card leaves the screen");
            }
            if (overlap(ra, dock_rect)) {
                std::fprintf(stderr, "%s: card %u overlaps the dock\n", what, a);
                require(false, "Studio: a card runs under the dock");
            }
            for (unsigned b = a + 1; b < 5; ++b) {
                const ImVec4 rb = panel.studio_rect(b);
                if (!empty(rb) && overlap(ra, rb)) {
                    std::fprintf(stderr, "%s: cards %u and %u overlap\n", what, a, b);
                    require(false, "Studio: two cards overlap");
                }
            }
        }
    };
    settle(30);

    // 1. A prop: the inspector hugs Kara's inspector (no dead space), the
    //    Outliner hugs its four rows, the strip sits flush on the dock.
    require(panel.studio_layout_active(snapshot), "Studio: the layout did not activate");
    require(find("##rail-tab0") == nullptr, "Studio: a top rail tab leaked into the open sky");
    {
        const ImVec4 insp = panel.studio_rect(2), out = panel.studio_rect(1),
                     lib = panel.studio_rect(0), strip = panel.studio_rect(3);
        auto* dock = find("##lite-timeline");
        require(dock != nullptr && !empty(insp) && !empty(out) && !empty(lib) && !empty(strip),
                "Studio: a card is missing with a prop selected");
        const float room = dock->Pos.y - 10 * s - insp.y;
        if (insp.w - insp.y > room * .75f) {
            std::fprintf(stderr, "inspector %.1f tall of %.1f\n", insp.w - insp.y, room);
            require(false, "Studio: the prop inspector does not hug its content");
        }
        require(insp.z - insp.x >= (378 + 28) * s - 1,
                "Studio: the inspector is narrower than Kara's column");
        require(out.w - out.y < room * .5f, "Studio: the Outliner does not hug its rows");
        require(lib.w - lib.y <= 40 * s + 1, "Studio: the closed Library is not a 40 px header");
        require(std::abs(strip.w - dock->Pos.y) <= 1.0f,
                "Studio: the tool strip is not docked on the dock's top edge");
        require(strip.x >= dock->Pos.x && strip.z <= dock->Pos.x + dock->Size.x,
                "Studio: the tool strip is wider than the dock");
        ImGuiWindow* insp_child = find("##studio-insp-scroll");
        require(insp_child == nullptr || !insp_child->ScrollbarY,
                "Studio: a fitting inspector still scrolls");
    }
    layout_clean("prop");
    capture("studio_prop_selected");

    // 2. The Library shelf: Kara's 378 px column fits with both paddings, the
    //    shelf hugs it and the Outliner keeps its place below.
    panel.set_studio_library_open(true);
    settle(40);
    {
        const ImVec4 lib = panel.studio_rect(0), out = panel.studio_rect(1);
        require(!empty(lib) && !empty(out), "Studio: the Library or the Outliner is missing");
        require(lib.z - lib.x >= (378 + 28) * s - 1,
                "Studio: the Library is narrower than Kara's asset browser");
        require(lib.w <= out.y + .5f, "Studio: the Library overlaps the Outliner");
        ImGuiWindow* lib_child = find("##studio-lib-scroll");
        require(lib_child == nullptr || !lib_child->ScrollbarY,
                "Studio: a fitting Library still scrolls");
        auto* grid = find("##sandbox-grid");
        if (grid)
            require(grid->Pos.x >= lib.x + 13 * s && grid->Pos.x + grid->Size.x <= lib.z - 13 * s,
                    "Studio: the asset grid is clipped by the Library card");
    }
    layout_clean("library");
    capture("studio_library_open");

    // 3. A hero: Object | Rig, the Rig tab embeds Kara's Rig drawer.
    select(1);
    capture("studio_hero_object");
    panel.set_studio_right_tab(1);
    settle(40);
    require(panel.studio_rig_mode(), "Studio: the Rig tab did not open");
    layout_clean("rig");
    capture("studio_hero_rig");
    panel.set_studio_right_tab(0);
    panel.set_studio_library_open(false);

    // 4. A light.
    select(3);
    layout_clean("light");
    capture("studio_light_selected");

    // 5. Kara's drawers open upward from the strip, stay compact (<= 400 px),
    //    and hold one fixed height across their handle-bar sub-tabs.
    select(0);
    // A live stage's Export is one card with no sub-tabs.
    static constexpr int kSubCounts[7]{3, 0, 0, 3, 0, 0, 3};
    publish_test_post_fx(::post_fx::Settings{});
    for (int tab : {0, 3, 6, 4}) {
        panel.set_studio_drawer_tab(tab);
        panel.set_studio_deck_page(tab, 0);
        settle(30);
        const ImVec4 drawer = panel.studio_rect(4), strip = panel.studio_rect(3);
        const float h0 = drawer.w - drawer.y;
        require(!empty(drawer), "Studio: an upward drawer did not open");
        require(drawer.w <= strip.y + .5f, "Studio: an upward drawer covers the tool strip");
        require(drawer.y >= 0, "Studio: an upward drawer leaves the screen");
        require(h0 <= 401.0f * s, "Studio: an upward drawer rose past the 400 px deck cap");
        const char* names[]{"camera", "", "", "look", "export", "", "weather"};
        capture((std::string("studio_drawer_") + names[tab]).c_str());
        for (int sub = 1; sub < kSubCounts[tab]; ++sub) {
            panel.set_studio_deck_page(tab, sub);
            settle(8);
            const ImVec4 page_rect = panel.studio_rect(4);
            require(!empty(page_rect), "Studio: tabbed drawer page failed to render");
            require(std::abs((page_rect.w - page_rect.y) - h0) <= 1.5f,
                    "Studio: switching sub-tabs moved the handle bar height");
            require(page_rect.w <= strip.y + .5f && page_rect.y >= 0,
                    "Studio: tabbed drawer page left valid bounds");
        }
        panel.set_studio_deck_page(tab, 0);
    }
    panel.set_studio_drawer_tab(-1);
    settle(4);

    // 5a. Stage Export: one unified two-column card. No Capture | Camera &
    //     Layers sub-tabs, no scroll lane in its default state, and the open
    //     disclosures plus every layer still stay under the 400 px cap.
    {
        const auto saved_stage = snapshot;
        auto drawer_window = [&] { return find("##studio-up-drawer"); };
        panel.set_export_files_open(false);
        panel.set_studio_deck_page(4, 0);
        panel.set_studio_drawer_tab(4);
        settle(30);
        const ImVec4 card = panel.studio_rect(4);
        require(!empty(card), "Studio: the Stage Export card did not open");
        require(card.w - card.y <= 401.0f * s, "Studio: the Stage Export card rose past 400 px");
        require(card.z - card.x <= (836.0f + 62.0f) * s + 1.0f,
                "Studio: the default Stage Export card needed a scroll lane");
        auto* scroller = find("##studio-up-scroll4");
        require(scroller == nullptr || (!scroller->ScrollbarY && scroller->ScrollMax.y <= 1.5f),
                "Studio: the default Stage Export card scrolls");
        if (auto* window = drawer_window()) {
            ctx->NavNextActivateId = window->GetID("Camera & Layers##studio-sub");
            settle(4);
        }
        require(panel.studio_deck_page(4) == 0,
                "Studio: the Stage Export card still offers Capture | Camera & Layers sub-tabs");
        capture("studio_stage_export_default");
        snapshot.video_depth = snapshot.video_layer_world = true;
        snapshot.video_clean_world_plate = snapshot.video_layer_sky = true;
        panel.set_export_files_open(true);
        settle(30);
        const ImVec4 open = panel.studio_rect(4);
        require(!empty(open) && open.w - open.y <= 401.0f * s,
                "Studio: the expanded Stage Export card rose past 400 px");
        require(open.w <= panel.studio_rect(3).y + .5f && open.y >= 0,
                "Studio: the expanded Stage Export card left valid bounds");
        capture("studio_stage_export_expanded");
        snapshot = saved_stage;
        panel.set_export_files_open(false);
        panel.set_studio_drawer_tab(-1);
        settle(4);
    }

    // 5b. Replay Export with an F9 / POV clip: Source pills and Replay duration
    //     live once under Camera & Layers without duplicating onto Capture, and
    //     both pages keep the deck height under the 400 px cap with no scroll lane.
    {
        const auto saved_stage = snapshot;
        snapshot.stage = false;
        snapshot.video_pov = false;
        panel.set_studio_drawer_tab(4);
        panel.set_studio_deck_page(4, 0);
        settle(30);
        const ImVec4 base = panel.studio_rect(4);
        require(!empty(base), "Studio: the replay Export drawer did not open");
        snapshot.video_pov = true;
        snapshot.pov_duration = 30;
        for (int sub : {0, 1}) {
            panel.set_studio_deck_page(4, sub);
            settle(30);
            const ImVec4 page = panel.studio_rect(4);
            require(!empty(page), "Studio: an F9 / POV Export page did not render");
            require(page.w - page.y <= 401.0f * s,
                    "Studio: the F9 / POV Export page rose past the 400 px deck cap");
            require(std::abs((page.w - page.y) - (base.w - base.y)) <= 1.5f,
                    "Studio: the F9 / POV Export page changed the deck height");
            require(std::abs((page.z - page.x) - (base.z - base.x)) <= .5f,
                    "Studio: the F9 / POV Export page needed a scroll lane");
            capture(sub ? "studio_drawer_export_layers_f9_pov" : "studio_drawer_export_capture_f9_pov");
        }
        snapshot = saved_stage;
        panel.set_studio_deck_page(4, 0);
        panel.set_studio_drawer_tab(-1);
        settle(4);
    }

    // 5c. Look > Post-FX: the calm default (every effect one row, off) fits the
    //     294 px Look deck with no scroll lane; turning effects on reveals their
    //     sliders and the disclosures open without leaving the 400 px cap.
    {
        const auto saved_stage = snapshot;
        snapshot.video_layer_world = snapshot.video_layer_players = false;
        snapshot.video_layer_effects = snapshot.video_layer_sky = snapshot.video_depth = false;
        publish_test_post_fx(::post_fx::Settings{});
        panel.set_post_fx_open(false, false);
        panel.set_studio_drawer_tab(3);
        panel.set_studio_deck_page(3, 0);
        settle(30);
        const ImVec4 look = panel.studio_rect(4);
        panel.set_studio_deck_page(3, 2);
        settle(30);
        const ImVec4 page = panel.studio_rect(4);
        require(!empty(page), "Studio: the Look Post-FX page did not render");
        require(std::abs((page.w - page.y) - (look.w - look.y)) <= 1.5f,
                "Studio: the Post-FX page moved the Look handle bar height");
        auto* scroller = find("##studio-up-scroll3");
        require(scroller == nullptr || (!scroller->ScrollbarY && scroller->ScrollMax.y <= 1.5f),
                "Studio: the default Post-FX page scrolls");
        capture("studio_look_post_fx_default");
        publish_test_post_fx(test_post_fx_active());
        panel.set_post_fx_open(true, true);
        settle(30);
        const ImVec4 active = panel.studio_rect(4);
        require(!empty(active) && active.w - active.y <= 401.0f * s,
                "Studio: the active Post-FX page rose past the 400 px cap");
        require(active.w <= panel.studio_rect(3).y + .5f && active.y >= 0,
                "Studio: the active Post-FX page left valid bounds");
        capture("studio_look_post_fx_active");
        publish_test_post_fx(::post_fx::Settings{});
        panel.set_post_fx_open(false, false);
        panel.set_studio_deck_page(3, 0);
        panel.set_studio_drawer_tab(-1);
        snapshot = saved_stage;
        settle(4);
    }

    // 6. A dragged dock takes its strip along.
    {
        auto* dock = find("##lite-timeline");
        require(dock != nullptr, "Studio: the dock is missing before the drag");
        const ImVec4 before = panel.studio_rect(3);
        const ImVec2 grab(dock->Pos.x + dock->Size.x - 6 * s, dock->Pos.y + dock->Size.y - 4 * s);
        io.AddMousePosEvent(grab.x, grab.y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMousePosEvent(grab.x - 60, grab.y - 90);
        frame();
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        io.AddMousePosEvent(-100, -100);
        settle(4);
        dock = find("##lite-timeline");
        const ImVec4 after = panel.studio_rect(3);
        if (std::abs(panel.rail_bar_offset().y) > 1.0f) {
            require(std::abs(after.w - dock->Pos.y) <= 1.0f && after.y < before.y,
                    "Studio: the tool strip did not follow the dragged dock");
            capture("studio_dock_dragged");
        }
        // Double-click docks it again.
        io.AddMousePosEvent(dock->Pos.x + dock->Size.x - 6 * s, dock->Pos.y + dock->Size.y - 4 * s);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        io.AddMousePosEvent(-100, -100);
        settle(4);
    }

    // 7. Whisper Bar, with a drawer above it.
    panel.set_studio_whisper(true);
    settle(20);
    {
        auto* bar = find("##lite-timeline");
        require(bar != nullptr && bar->Size.y <= 44 * s, "Studio: the Whisper Bar is not compact");
        require(empty(panel.studio_rect(3)), "Studio: the tool strip stays over the Whisper Bar");
    }
    layout_clean("whisper");
    capture("studio_whisper");
    panel.set_studio_whisper(false);
    settle(10);

    // 8. Quick Search.
    panel.set_studio_palette_open(true);
    settle(6);
    {
        const ImVec4 card = panel.studio_rect(5);
        require(find("##studio-palette") != nullptr && !empty(card),
                "Studio: Quick Search did not open");
        require(card.x >= 0 && card.y >= 0 && card.z <= io.DisplaySize.x &&
                    card.w <= io.DisplaySize.y,
                "Studio: Quick Search leaves the screen");
    }
    capture("studio_quick_search");
    panel.set_studio_palette_open(false);
    settle(2);

    // 9. Nothing selected: the right edge is empty.
    sb.selected = ss::kAllSelected;
    ++sb.sequence;
    settle(20);
    require(find("##studio-inspector") == nullptr && empty(panel.studio_rect(2)),
            "Studio: the right edge is not empty without a selection");
    capture("studio_nothing_selected");

    // 10. Escape handoff & Classic <-> Studio state hygiene.
    panel.set_studio_palette_open(true);
    settle(2);
    require(panel.rail_drawers_open(), "Studio: rail_drawers_open ignores Quick Search");
    panel.escape_rail_drawers();
    settle(2);
    require(!panel.studio_palette_open(), "Studio: escape_rail_drawers did not close Quick Search");

    // 10b. Stage FX filter card: plain V toggles it, Quick Search opens it, Escape
    //      closes it; a Viewer, playback and a recording keep it read-only.
    {
        dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(true));
        const auto press_key = [&](ImGuiKey key) {
            io.AddKeyEvent(key, true);
            frame();
            io.AddKeyEvent(key, false);
            frame();
        };
        observed_actions.clear();
        press_key(ImGuiKey_V);
        settle(2);
        require(panel.studio_fx_filter_open() && find("##studio-fx-filter") != nullptr,
                "Studio FX filter: V did not open the card");
        require(observed_actions.empty(), "Studio FX filter: opening the card sent an action");
        const ImVec4 card = panel.studio_rect(5);
        const ImVec4 well = panel.fx_filter_well_rect(true);
        require(!empty(card) && card.x >= 0 && card.y >= 0 && card.z <= io.DisplaySize.x &&
                    card.w <= io.DisplaySize.y,
                "Studio FX filter: the card leaves the screen");
        require(!empty(well) && well.x >= card.x && well.z <= card.z && well.w <= card.w,
                "Studio FX filter: the list well is outside the card");
        require(panel.rail_drawers_open() && panel.rail_other_drawer_open(),
                "Studio FX filter: the card does not count as an open drawer");
        // The same widget: mute a cue by its resource id.
        const auto click = [&](ImVec2 at) {
            io.AddMousePosEvent(at.x, at.y);
            frame();
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            frame();
            io.AddMousePosEvent(-100, -100);
            frame();
        };
        const auto sent = [&](dolly::EditorAction action) -> const ObservedAction* {
            for (const auto& event : observed_actions)
                if (event.action == action)
                    return &event;
            return nullptr;
        };
        observed_actions.clear();
        click(fx_filter_row_control(well, s, 0, true, false));
        const auto* mute = sent(dolly::EditorAction::SetFxHidden);
        require(mute && mute->value == 0 && mute->pose[0] == 1 &&
                    mute->pose[1] == double(0x185c1aceu) && mute->pose[2] == double(0x5755985au),
                "Studio FX filter: the eye did not mute the first cue");
        // A Viewer browses but never changes the filter.
        {
            auto viewer = std::make_shared<dolly::CollabSnapshot>();
            viewer->sequence = 2;
            viewer->state = dolly::kCollabConnected;
            viewer->local_peer_id = 100;
            viewer->local_role = dolly::kCollabRoleViewer;
            require(viewer->view_only(), "Studio FX filter: the Viewer fixture is not view-only");
            dolly::editor_set_collab_snapshot_for_test(viewer);
        }
        frame();
        observed_actions.clear();
        click(fx_filter_row_control(well, s, 0, true, false));
        click(fx_filter_row_control(well, s, 1, false, false));
        require(!sent(dolly::EditorAction::SetFxHidden) && !sent(dolly::EditorAction::SetFxSolo),
                "Studio FX filter: a Viewer changed the filter");
        dolly::editor_set_collab_snapshot_for_test(nullptr);
        // Playback keeps it inert too.
        snapshot.playing = true;
        frame();
        observed_actions.clear();
        click(fx_filter_row_control(well, s, 1, false, false));
        require(!sent(dolly::EditorAction::SetFxSolo),
                "Studio FX filter: Solo fired during playback");
        snapshot.playing = false;
        frame();
        // V again closes it; Escape closes it too.
        press_key(ImGuiKey_V);
        settle(2);
        require(!panel.studio_fx_filter_open() && find("##studio-fx-filter") == nullptr,
                "Studio FX filter: V did not close the card");
        panel.set_studio_fx_filter_open(true);
        settle(2);
        panel.escape_rail_drawers();
        settle(2);
        require(!panel.studio_fx_filter_open(), "Studio FX filter: Escape did not close the card");
        // Quick Search: K, "fx filter", Enter.
        press_key(ImGuiKey_K);
        settle(2);
        require(panel.studio_palette_open(), "Studio FX filter: K did not open Quick Search");
        io.AddInputCharactersUTF8("fx filter");
        settle(2);
        press_key(ImGuiKey_Enter);
        settle(2);
        require(panel.studio_fx_filter_open() && !panel.studio_palette_open(),
                "Studio FX filter: Quick Search did not open the card");
        // Quick Search's Hide all particles entry sends SetFxHideAll 1.
        panel.escape_rail_drawers();
        settle(2);
        press_key(ImGuiKey_K);
        settle(2);
        io.AddInputCharactersUTF8("hide all particles");
        settle(2);
        observed_actions.clear();
        press_key(ImGuiKey_Enter);
        settle(2);
        const auto* hide = sent(dolly::EditorAction::SetFxHideAll);
        require(hide && hide->value == 1,
                "Studio FX filter: Quick Search Hide all particles did not send 1");
        // Settings or Collab replace the card.
        panel.set_studio_fx_filter_open(true);
        panel.set_studio_collab_open(true);
        require(!panel.studio_fx_filter_open(), "Studio FX filter: Collab did not close the card");
        panel.set_studio_collab_open(false);
        settle(2);
        dolly::editor_set_fx_filter_snapshot_for_test(nullptr);
    }

    // Switching Classic (with open Camera or Rig drawer) -> Studio clears stale classic drawers.
    panel.set_studio_layout(false);
    settle(2);
    panel.open_rail_rig_drawer();
    require(panel.rail_rig_drawer_open(), "Classic: open_rail_rig_drawer did not open tab 7");
    panel.set_studio_layout(true);
    settle(2);
    require(!panel.rail_rig_drawer_open() && !panel.rail_other_drawer_open(),
            "Studio: Classic -> Studio left a stale classic drawer open");

    // 2-level Outliner hierarchy (grandchild attached to child attached to hero) stays visible.
    {
        auto& g = sb.items[4];
        g = sb.items[2];
        g.uid = 105;
        std::snprintf(g.name, sizeof(g.name), "Nested Crate");
        sb.count = 5;
        ++sb.sequence;
        auto poses = std::make_shared<dolly::rig::PoseConfig>(*dolly::rig_pose_stub);
        dolly::rig::PoseEntry g_attach{};
        g_attach.uid = 105;
        g_attach.pose.attach.parent = held.uid;
        g_attach.pose.attach.point = dolly::rig::AttachPoint::Pelvis;
        poses->entries.push_back(std::move(g_attach));
        dolly::rig_pose_stub = poses;
        panel.set_studio_outliner_open(true);
        panel.set_studio_library_open(false);
        settle(12);
        const ImVec4 out_after = panel.studio_rect(1);
        require(!empty(out_after) && out_after.w - out_after.y >= 200 * s,
                "Studio: 2-level Outliner hierarchy did not grow to show nested child");
    }

    // Look > Scene & FX Exposure pin: a drag / scrub persists its draft across
    // frames, so the release sends the dragged value and never the frame-local
    // 1.0 Auto placeholder.
    {
        panel.set_studio_drawer_tab(3);
        panel.set_studio_deck_page(3, 1);
        snapshot.scene_appearance_flags = 0; // Auto: the slider rests at 1.0
        snapshot.exposure_pin = 0.0;
        settle(12);
        const ImVec4 box = panel.exposure_pin_rect();
        require(box.z > box.x && box.w > box.y, "Studio: Exposure pin slider was not drawn");
        if (box.w <= io.DisplaySize.y && box.y >= 0) {
            const auto exposure_sends = [&] {
                std::size_t count = 0;
                for (const auto& a : observed_actions)
                    count += a.action == dolly::EditorAction::SetExposurePin;
                return count;
            };
            const std::size_t before = exposure_sends();
            const ImVec2 grab((box.x + box.z) * 0.5f, (box.y + box.w) * 0.5f);
            io.AddMousePosEvent(grab.x, grab.y);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            for (int step = 1; step <= 8; ++step) {
                io.AddMousePosEvent(grab.x + 10.0f * step, grab.y);
                frame();
            }
            io.AddMouseButtonEvent(0, false);
            frame();
            io.AddMousePosEvent(-100, -100);
            settle(2);
            require(exposure_sends() == before + 1,
                    "Studio: releasing the Exposure pin slider did not send once");
            double sent = -1.0;
            for (const auto& a : observed_actions)
                if (a.action == dolly::EditorAction::SetExposurePin)
                    sent = a.value;
            require(sent > 1.0 + 1e-3 && sent <= 4.0,
                    "Studio: Exposure pin release sent the reset 1.0 instead of the dragged value");
            std::printf("Unified Studio %s: Exposure pin drag released %.2fx.\n", tag, sent);
        }
        panel.set_studio_drawer_tab(-1);
        settle(4);
    }

    // 10. Real Unified Studio Stage proof captures for all overnight wired features
    //     (upper mini-bar over Anim dock, Library -> Lights -> Fog volume, Right Inspector
    //     for Fog Volume, Constraints & Hand-Off, Rig Hero Take & Ragdoll Settle, and
    //     upward Camera -> Guides -> Camera Rig).
    if (std::strcmp(tag, "1080p") == 0) {
        const auto saved_cons = dolly::stage_constraints_stub;
        const auto saved_sb_local = dolly::scene_sandbox_stub;
        auto activate_in = [&](const char* win_part, const char* label) {
            auto* w = find(win_part);
            if (!w)
                return std::vector<ObservedAction>{};
            const std::size_t before = observed_actions.size();
            ctx->NavNextActivateId = w->GetID(label);
            frame();
            frame();
            return std::vector<ObservedAction>(observed_actions.begin() + std::ptrdiff_t(before),
                                               observed_actions.end());
        };
        auto find_act = [](const std::vector<ObservedAction>& acts,
                           dolly::EditorAction kind) -> const ObservedAction* {
            for (const auto& a : acts)
                if (a.action == kind)
                    return &a;
            return nullptr;
        };

        // Add an Alley Fog volume + one active Parent constraint (Crate -> Haze Hand R).
        auto ext = sb;
        dolly::SceneSandboxItem fog_item{};
        fog_item.uid = 109;
        fog_item.library_index = ss::kFogVolumeIndex;
        fog_item.light_type = ss::kWireOmni;
        fog_item.flags = ss::kRowVisible | ss::kRowFogVolume;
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
        const unsigned fog_idx = ext.count;
        if (fog_idx < ss::kMaxItems) {
            ext.items[fog_idx] = fog_item;
            ext.count = fog_idx + 1;
            ext.sequence += 2;
        }
        sb = ext;
        auto cons_cfg = std::make_shared<dolly::stage_constraints::Config>();
        cons_cfg->sequence = 2;
        cons_cfg->constraint_count = 1;
        auto& c0 = cons_cfg->constraints[0];
        c0.id = 1;
        c0.slave_uid = sb.items[0].uid;
        c0.target_uid = sb.items[1].uid;
        c0.kind = dolly::stage_constraints::Kind::Parent;
        c0.target_anchor = dolly::stage_constraints::Anchor::HandR;
        c0.maintain_offset = true;
        c0.muted = false;
        c0.influence = 1.0f;
        dolly::stage_constraints_stub = cons_cfg;
        panel.set_studio_outliner_open(true);
        panel.set_studio_drawer_tab(-1);
        settle(12);

        // 10a. Unified Studio + Library -> Lights (Fog volume tile) + Outliner (Alley Fog | Fog)
        panel.set_studio_library_open(true);
        select(int(fog_idx));
        settle(20);
        activate_in("##studio-lib-scroll", "Lights##sandbox-source");
        settle(24);
        capture("studio_overnight_fog");

        // 10b. Unified Studio Right Inspector -> Crate Constraints & 1-Click Prop Hand-Off
        panel.set_studio_library_open(false);
        select(0);
        settle(20);
        activate_in("##studio-insp-scroll", "Constraints");
        settle(24);
        if (auto* sc = find("##studio-insp-scroll")) {
            sc->Scroll.y = sc->ScrollMax.y;
            settle(4);
        }
        capture("studio_overnight_constraints");
        {
            const auto acts = activate_in("##studio-insp-scroll", "Hand off here##con-handoff");
            const auto* ho = find_act(acts, dolly::EditorAction::SceneStageConstraint);
            require(ho && ho->pose[0] == double(dolly::kConstraintOpHandoff),
                    "Studio: Hand off here did not send SceneStageConstraint (248)");
        }
        activate_in("##studio-insp-scroll", "Constraints");
        settle(4);

        // 10c. Unified Studio Right Inspector -> Haze Rig tab -> Hero Take & Ragdoll Settle
        select(1);
        panel.set_studio_right_tab(1);
        settle(24);
        activate_in("##studio-insp-scroll", "Ragdoll settle");
        settle(12);
        activate_in("##studio-insp-scroll", "Fwd##ragdoll-pre-1");
        settle(24);
        if (auto* sc = find("##studio-insp-scroll")) {
            sc->Scroll.y = sc->ScrollMax.y;
            settle(4);
        }
        capture("studio_overnight_rig_take_ragdoll");
        {
            const auto rag_acts =
                activate_in("##studio-insp-scroll", "Settle pose at playhead##ragdoll-go");
            const auto* rag = find_act(rag_acts, dolly::EditorAction::SceneRagdollSettle);
            require(rag && rag->pose[0] == 1.0,
                    "Studio: Settle pose at playhead did not send SceneRagdollSettle (250)");
            const auto take_acts =
                activate_in("##studio-insp-scroll", "Record live take##rig-hero-take-start");
            const auto* tk = find_act(take_acts, dolly::EditorAction::SceneHeroTake);
            require(tk && tk->pose[0] == double(dolly::kHeroTakeOpStart),
                    "Studio: Record live take did not send SceneHeroTake (249)");
        }
        snapshot.hero_take_recording = true;
        settle(8);
        if (auto* sc = find("##studio-insp-scroll")) {
            sc->Scroll.y = sc->ScrollMax.y;
            settle(4);
        }
        capture("studio_overnight_rig_take_active");
        snapshot.hero_take_recording = false;
        activate_in("##studio-insp-scroll", "Ragdoll settle");
        panel.set_studio_right_tab(0);
        settle(8);

        // 10c2. Unified Studio mini-bar -> Bone tool (Stage Bone Camera 2-column drawer
        //       + Append bone camera action + inline Stage Bone Picker popover).
        select(-1);
        panel.set_studio_drawer_tab(2);
        settle(24);
        capture("studio_stage_bone_camera");
        {
            const auto acts =
                activate_in("##studio-up-scroll2--1", "Append bone camera##stage-bone-cam-append");
            const auto* app_act = find_act(acts, dolly::EditorAction::ApplyCameraRig);
            require(app_act && (app_act->pose[0] == 10.0 || app_act->pose[0] == 11.0),
                    "Studio: Append bone camera did not send ApplyCameraRig op 10/11");
        }
        panel.set_studio_drawer_tab(-1);
        settle(8);

        // 10d. Unified Studio mini-bar -> Camera upward drawer -> Guides -> Camera rig
        select(-1);
        panel.set_studio_drawer_tab(0);
        panel.set_studio_deck_page(0, 1);
        settle(24);
        activate_in("##studio-up-scroll0-1", "Camera rig");
        settle(12);
        activate_in("##studio-up-scroll0-1", "Orbit##cam-rig-3");
        settle(12);
        if (auto* sc = find("##studio-up-scroll0-1")) {
            sc->Scroll.y = sc->ScrollMax.y;
            settle(4);
        }
        capture("studio_overnight_camera_rig");
        {
            const auto rig_acts =
                activate_in("##studio-up-scroll0-1", "Build camera path##cam-rig-build");
            const auto* rig = find_act(rig_acts, dolly::EditorAction::ApplyCameraRig);
            require(rig && rig->pose[0] == 3.0 && rig->pose[2] == 4.0,
                    "Studio: Camera -> Guides -> Build camera path did not send ApplyCameraRig (247)");
        }
        activate_in("##studio-up-scroll0-1", "Off##cam-rig-0");
        activate_in("##studio-up-scroll0-1", "Camera rig");
        panel.set_studio_drawer_tab(-1);
        panel.set_studio_deck_page(0, 0);

        // 10e. Wave 2 Studio UI regressions & captures:
        //      (i)  Camera -> Guides: Focus peaking & Zebras (L3-04), Camera guard & clip
        //           (XG-L3-04, XG-L1-01, XG-L1-02), Modifier stack (XG-L3-01), Cut attach (L1-08)
        //      (ii) Look -> Post-FX: God rays (L3-16) & ReShade Shader curves (XG-L3-03)
        //      (iii) Rig -> Pose -> Poses popup: Partial-mask pills (L2-09)
        {
            const auto saved_w2p = dolly::wave2_post_fx_stub;
            const auto saved_w2c = dolly::wave2_camera_stub;
            const auto saved_w2s = dolly::wave2_shader_curves_stub;
            const auto saved_w2a = dolly::wave2_cut_attach_stub;

            auto w2p = std::make_shared<wave2::PostFxExt>();
            w2p->flags = wave2::kPfx2GodRays | wave2::kPfx2FocusPeaking | wave2::kPfx2Zebras;
            w2p->peaking_color = 0;
            w2p->god_rays_intensity = 0.85f;
            w2p->god_rays_decay = 0.94f;
            w2p->god_rays_tint = 0.30f;
            w2p->focus_distance = 320.0f;
            w2p->zebra_threshold = 0.92f;
            dolly::wave2_post_fx_stub = w2p;

            auto w2c = std::make_shared<wave2::CameraExt>();
            w2c->flags = wave2::kCam2CollisionGuard | wave2::kCam2ClipOverride |
                         wave2::kCam2SplineDrag;
            w2c->collision_cushion = 20.0f;
            w2c->floor_clearance = 14.0f;
            w2c->near_clip = 4.0f;
            w2c->far_clip = 24000.0f;
            w2c->mod_count = 3;
            w2c->mods[0] = {wave2::kModSpringDrag, true, 0.55f, 0.35f, 0.0f, 0.0f, 0.0f, 1u};
            w2c->mods[1] = {wave2::kModHandheld, true, 0.40f, 1.5f, 1.0f, 0.0f, 0.0f, 2u};
            w2c->mods[2] = {wave2::kModHorizonLock, true, 0.85f, 0.0f, 0.0f, 0.0f, 0.0f, 3u};
            dolly::wave2_camera_stub = w2c;

            auto w2s = std::make_shared<wave2::ShaderCurvesWire>();
            w2s->count = 2;
            std::snprintf(w2s->curves[0].uniform_name, sizeof(w2s->curves[0].uniform_name),
                          "Exposure");
            w2s->curves[0].component_mask = 1;
            w2s->curves[0].base_value = 0.55f;
            w2s->curves[0].key_count = 2;
            w2s->curves[0].key_times[0] = 0.0f;
            w2s->curves[0].key_values[0] = 0.35f;
            w2s->curves[0].key_times[1] = 3.0f;
            w2s->curves[0].key_values[1] = 0.80f;
            std::snprintf(w2s->curves[1].uniform_name, sizeof(w2s->curves[1].uniform_name),
                          "BloomIntensity");
            w2s->curves[1].component_mask = 1;
            w2s->curves[1].base_value = 0.42f;
            w2s->curves[1].key_count = 2;
            w2s->curves[1].key_times[0] = 0.0f;
            w2s->curves[1].key_values[0] = 0.20f;
            w2s->curves[1].key_times[1] = 3.0f;
            w2s->curves[1].key_values[1] = 0.65f;
            dolly::wave2_shader_curves_stub = w2s;

            auto w2a = std::make_shared<wave2::CutAttachBlockWire>();
            w2a->attach_mask = 1u;
            w2a->slots[0].target_handle = sb.items[1].uid;
            w2a->slots[0].role_id = 1u;
            w2a->slots[0].point = 2u;
            w2a->slots[0].offsets[0] = -80.0f;
            w2a->slots[0].offsets[2] = 18.0f;
            w2a->slots[0].fov = 90.0f;
            dolly::wave2_cut_attach_stub = w2a;

            // (i) Camera -> Guides with Wave 2 disclosures expanded
            select(-1);
            panel.set_studio_drawer_tab(0);
            panel.set_studio_deck_page(0, 1);
            settle(20);
            activate_in("##studio-up-scroll0-1", "Camera guard & clip##cam-guard-disc");
            settle(20);
            if (auto* sc = find("##studio-up-scroll0-1")) {
                sc->Scroll.y = sc->ScrollMax.y;
                settle(4);
            }
            capture("studio_wave2_camera_guard_top");
            activate_in("##studio-up-scroll0-1", "Modifier stack##cam-mods-disc");
            settle(20);
            if (auto* sc = find("##studio-up-scroll0-1")) {
                sc->Scroll.y = sc->ScrollMax.y;
                settle(4);
            }
            capture("studio_wave2_camera_guard_mods");
            {
                const auto acts = activate_in("##studio-up-scroll0-1", "Zebras##vf-zebra");
                const auto* pfx_act = find_act(acts, dolly::EditorAction::SetWave2PostFx);
                require(pfx_act && pfx_act->value == 3.0,
                        "Studio Wave 2: Zebras checkbox did not send SetWave2PostFx (251)");
            }
            activate_in("##studio-up-scroll0-1", "Camera guard & clip##cam-guard-disc");
            activate_in("##studio-up-scroll0-1", "Modifier stack##cam-mods-disc");
            panel.set_studio_drawer_tab(-1);
            panel.set_studio_deck_page(0, 0);
            settle(8);

            // (ii) Look -> Post-FX (subpage 2, clean & balanced) and Look -> Shaders (subpage 3, inline catalog + keyframing)
            const auto saved_cat = dolly::reshade_uniform_catalog();
            const double saved_ph = snapshot.playhead;
            const double saved_dur = snapshot.duration;
            {
                static constexpr struct {
                    const char* u;
                    const char* e;
                    float v;
                } kSampleUniforms[]{
                    {"Exposure", "ColorGrading.fx", 0.55f},
                    {"Contrast", "ColorGrading.fx", 1.12f},
                    {"Saturation", "ColorGrading.fx", 1.08f},
                    {"Temperature", "ColorGrading.fx", 0.15f},
                    {"BloomIntensity", "qUINT_bloom.fx", 0.42f},
                    {"BloomThreshold", "qUINT_bloom.fx", 0.78f},
                    {"BloomCurve", "qUINT_bloom.fx", 1.50f},
                    {"FocalLength", "CinematicDOF.fx", 50.0f},
                    {"ApertureFNumber", "CinematicDOF.fx", 2.80f},
                    {"NearBlurCurve", "CinematicDOF.fx", 1.25f},
                    {"HDR_Exposure", "MagicHDR.fx", 0.60f},
                    {"HDR_BloomAmount", "MagicHDR.fx", 0.30f},
                    {"TintStrength", "Tint.fx", 0.22f},
                    {"TintSepia", "Tint.fx", 0.18f},
                };
                std::vector<dolly::ReShadeUniformInfo> sample_cat;
                for (const auto& su : kSampleUniforms) {
                    dolly::ReShadeUniformInfo info{};
                    std::snprintf(info.uniform_name, sizeof(info.uniform_name), "%s", su.u);
                    std::snprintf(info.effect_name, sizeof(info.effect_name), "%s", su.e);
                    info.current_value = su.v;
                    info.components = 1;
                    sample_cat.push_back(info);
                }
                dolly::reshade_set_uniform_catalog_for_test(std::move(sample_cat));
            }
            // Populate realistic multi-key curves: Exposure has keys at 0.0 s and 4.0 s (between keys at 1.5 s);
            // BloomIntensity has keys at 1.5 s and 5.0 s (directly ON key at 1.5 s).
            snapshot.playhead = 1.50;
            snapshot.duration = 6.0;
            {
                auto sc_ptr = std::make_shared<::wave2::ShaderCurvesWire>();
                auto& sc_demo = *sc_ptr;
                sc_demo.count = 2;
                std::snprintf(sc_demo.curves[0].uniform_name, sizeof(sc_demo.curves[0].uniform_name),
                              "%s", "Exposure");
                sc_demo.curves[0].key_count = 2;
                sc_demo.curves[0].base_value = 0.55f;
                sc_demo.curves[0].key_times[0] = 0.0f;
                sc_demo.curves[0].key_values[0] = 0.20f;
                sc_demo.curves[0].key_times[1] = 4.0f;
                sc_demo.curves[0].key_values[1] = 1.00f;

                std::snprintf(sc_demo.curves[1].uniform_name, sizeof(sc_demo.curves[1].uniform_name),
                              "%s", "BloomIntensity");
                sc_demo.curves[1].key_count = 2;
                sc_demo.curves[1].base_value = 0.42f;
                sc_demo.curves[1].key_times[0] = 1.5f;
                sc_demo.curves[1].key_values[0] = 0.42f;
                sc_demo.curves[1].key_times[1] = 5.0f;
                sc_demo.curves[1].key_values[1] = 0.95f;
                dolly::wave2_shader_curves_stub = sc_ptr;
            }
            panel.set_studio_drawer_tab(3);
            panel.set_studio_deck_page(3, 2);
            settle(20);
            capture("studio_wave2_postfx_godrays_shcurves");
            {
                const auto acts = activate_in("##studio-up-scroll3-2", "God rays##pfx-god-rays");
                const auto* gr_act = find_act(acts, dolly::EditorAction::SetWave2PostFx);
                require(gr_act && gr_act->value == 0.0,
                        "Studio Wave 2: God rays checkbox did not send SetWave2PostFx (251)");
            }

            // Switch to Look -> Shaders (sub-tab 3): inline 2-column catalog + keyframed curves (ZERO popup).
            panel.set_studio_deck_page(3, 3);
            settle(20);
            require(find("##shc-uniform-picker") == nullptr,
                    "Studio Wave 2: legacy floating ReShade popup must not exist");
            capture("studio_wave2_shader_curves_packed");

            // Interactive keyframing UX checks:
            // 1. Clicking an unpinned discovered uniform ("ApertureFNumber", row 8) packs exact name via op 4.
            {
                const auto acts = activate_in("##shc-inline-catalog", "##shc-cat-row-8");
                const auto* pin = find_act(acts, dolly::EditorAction::SetShaderCurve);
                require(pin && std::fabs(pin->pose[0] - 4.0) < 0.01 &&
                            std::fabs(pin->value - 2.80) < 0.05,
                        "Studio Wave 2: inline catalog click did not send op 4 pin with live value");
                std::string decoded;
                for (int sl = 0; sl < 6; ++sl) {
                    const auto chunk = std::uint64_t(std::llround(pin->pose[1 + sl]));
                    bool stop = false;
                    for (int b = 0; b < 5; ++b) {
                        const char ch = char((chunk >> (b * 8)) & 0xFFu);
                        if (!ch) {
                            stop = true;
                            break;
                        }
                        decoded.push_back(ch);
                    }
                    if (stop)
                        break;
                }
                require(decoded == "ApertureFNumber",
                        "Studio Wave 2: op 4 packed uniform name mismatch");
            }
            // 2. Clicking hollow diamond on Exposure (playhead 1.5 s is between keys 0.0 s & 4.0 s) ADDS key (op 1).
            {
                const auto acts = activate_in("##studio-up-scroll3-3", "##shc-key-0");
                const auto* ka = find_act(acts, dolly::EditorAction::SetShaderCurve);
                require(ka && std::fabs(ka->pose[0] - 1.0) < 0.01 &&
                            std::fabs(ka->value - 0.0) < 0.01 && std::fabs(ka->pose[1] - 1.50) < 0.02,
                        "Studio Wave 2: hollow key diamond did not add key (op 1) at current playhead");
            }
            // 3. Clicking filled diamond on BloomIntensity (playhead 1.5 s IS on key 1.5 s) REMOVES ONLY that key (op 3).
            {
                const auto acts = activate_in("##studio-up-scroll3-3", "##shc-key-1");
                const auto* kd = find_act(acts, dolly::EditorAction::SetShaderCurve);
                require(kd && std::fabs(kd->pose[0] - 3.0) < 0.01 &&
                            std::fabs(kd->value - 1.0) < 0.01 && std::fabs(kd->pose[1] - 1.50) < 0.02,
                        "Studio Wave 2: filled key diamond did not delete single key (op 3)");
            }
            // 4. Prev key / Next key Kara buttons jump to 0.0 s and 4.0 s via SeekShot.
            {
                const auto acts_prev = activate_in("##studio-up-scroll3-3", "Prev key##shc-prev-key");
                const auto* sp = find_act(acts_prev, dolly::EditorAction::SeekShot);
                require(sp && std::fabs(sp->value - 0.0) < 0.02,
                        "Studio Wave 2: Prev key button did not SeekShot to 0.0 s");
                const auto acts_next = activate_in("##studio-up-scroll3-3", "Next key##shc-next-key");
                const auto* sn = find_act(acts_next, dolly::EditorAction::SeekShot);
                require(sn && std::fabs(sn->value - 4.0) < 0.02,
                        "Studio Wave 2: Next key button did not SeekShot to 4.0 s");
            }
            // 5. Clicking quiet x unpins BloomIntensity (op 2).
            {
                const auto acts = activate_in("##studio-up-scroll3-3", "##shc-del-1");
                const auto* del = find_act(acts, dolly::EditorAction::SetShaderCurve);
                require(del && std::fabs(del->pose[0] - 2.0) < 0.01 &&
                            std::fabs(del->value - 1.0) < 0.01,
                        "Studio Wave 2: unpin x button did not send op 2");
            }

            snapshot.playhead = saved_ph;
            snapshot.duration = saved_dur;
            dolly::reshade_set_uniform_catalog_for_test(saved_cat);
            panel.set_studio_drawer_tab(-1);
            panel.set_studio_deck_page(3, 0);
            settle(8);

            // (iii) Rig -> Pose -> Poses popup with L2-09 partial-mask pills
            select(1);
            panel.set_studio_right_tab(1);
            settle(16);
            activate_in("##studio-insp-scroll", "Poses##rig-pose-library");
            settle(16);
            activate_in("##rig-pose-library-popup", "Upper##rig-pose-mask-1");
            settle(12);
            capture("studio_wave2_pose_library_v2");
            // Close popup via Escape so no popup lingers.
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            frame();
            panel.set_studio_right_tab(0);
            select(-1);
            settle(8);

            // (iv) Unified Studio: Rig -> Clips (inline & embedded browser) + Anim Dock (Move: Linear)
            {
                const auto saved_cat = sr::clip_catalog_stub;
                const auto saved_tl = dolly::anim_timeline_stub;
                const auto saved_clk = sr::anim_clock_stub;
                const auto saved_status = sr::clip_status_stub;
                const bool saved_status_live = sr::clip_status_live;
                const auto saved_m_id = sr::clip_motion_stub_id;
                const auto saved_m_val = sr::clip_motion_stub_val;
                const auto saved_static_id = sr::clip_static_id;
                const auto saved_poses_local = dolly::rig_pose_stub;

                auto cat = std::make_shared<sr::ClipCatalog>();
                cat->model = sb.items[1].model;
                cat->ready = true;
                auto add_clip = [&](std::uint32_t id, const char* name, const char* path,
                                    std::uint8_t category, float dur, std::uint32_t frames,
                                    bool loop) {
                    sr::ClipRow r;
                    r.id = id;
                    r.name = name;
                    r.path = path;
                    r.owner = "";
                    r.own = true;
                    r.category = category;
                    r.duration = dur;
                    r.frames = frames;
                    r.looping = loop;
                    r.haystack = path;
                    cat->rows.push_back(std::move(r));
                };
                add_clip(0x2001, "Weapon Run N", "models/heroes_staging/haze/clips/weapon_run_n.vnmclip_c", 2, 0.70f, 22, true);
                add_clip(0x2002, "Out Of Combat Run N", "models/heroes_staging/haze/clips/out_of_combat_run_n.vnmclip_c", 2, 0.73f, 23, true);
                add_clip(0x2003, "Slide Loop", "models/heroes_staging/haze/clips/slide_loop.vnmclip_c", 2, 0.80f, 25, true);
                add_clip(0x2004, "Weapon Stand Idle", "models/heroes_staging/haze/clips/weapon_stand_idle.vnmclip_c", 1, 2.40f, 73, true);
                add_clip(0x2005, "Melee Light A", "models/heroes_staging/haze/clips/melee_light_a.vnmclip_c", 4, 0.83f, 26, false);
                add_clip(0x2006, "Hideout Wave", "models/heroes_staging/haze/clips/hideout_wave.vnmclip_c", 6, 2.50f, 76, false);
                cat->own_count = std::uint32_t(cat->rows.size());
                sr::clip_catalog_stub = cat;
                sr::clip_motion_stub_id = 0x2001;
                sr::clip_motion_stub_val = {2, 182.0f, true};
                sr::clip_static_id = 0x2004;

                auto tl = std::make_shared<dolly::anim::Timeline>();
                tl->sequence = 12;
                tl->duration = 4.0f;
                tl->loop = true;
                tl->playhead = 0.45f;
                dolly::anim::Strip st1;
                st1.uid = sb.items[1].uid;
                st1.clip_id = 0x2001;
                st1.start = 0.0f;
                st1.length = 1.60f;
                st1.loop = true;
                st1.in_place = false;
                dolly::anim::Strip st2;
                st2.uid = sb.items[1].uid;
                st2.clip_id = 0x2005;
                st2.start = 1.45f;
                st2.length = 1.10f;
                st2.loop = false;
                st2.in_place = true;
                dolly::anim::Strip st3;
                st3.uid = sb.items[1].uid;
                st3.clip_id = 0x2004;
                st3.start = 2.40f;
                st3.length = 1.40f;
                st3.loop = true;
                st3.in_place = true;
                tl->strips = {st1, st2, st3};
                dolly::anim::MoveKey mk0;
                mk0.uid = sb.items[0].uid;
                mk0.time = 0.0f;
                mk0.easing = dolly::anim::Easing::Linear;
                dolly::anim::MoveKey mk1 = mk0;
                mk1.time = 2.2f;
                mk1.position[0] = 280.0f;
                tl->moves = {mk0, mk1};
                dolly::anim_timeline_stub = tl;
                sr::anim_clock_stub = {};
                sr::anim_clock_stub.active = true;
                sr::anim_clock_stub.running = false;
                sr::anim_clock_stub.duration = 4.0f;
                sr::anim_clock_stub.time = 0.45f;
                sr::anim_clock_stub.loop = true;

                auto poses = std::make_shared<dolly::rig::PoseConfig>();
                if (saved_poses_local)
                    *poses = *saved_poses_local;
                poses->sequence += 10;
                if (poses->entries.empty())
                    poses->entries.emplace_back();
                poses->entries[0].uid = sb.items[1].uid;
                auto& pc = poses->entries[0].pose.clip;
                pc.id = 0x2001;
                pc.time = 0.25f;
                pc.speed = 1.0f;
                pc.loop = true;
                pc.in_place = false;
                pc.paused = false;
                dolly::rig_pose_stub = poses;

                sr::clip_status_stub = {};
                sr::clip_status_stub.uid = sb.items[1].uid;
                sr::clip_status_stub.clip_id = 0x2001;
                sr::clip_status_stub.time = 0.25f;
                sr::clip_status_stub.duration = 0.70f;
                sr::clip_status_stub.frames = 22;
                sr::clip_status_stub.matched = 83;
                sr::clip_status_live = true;

                // Open Anim dock in Unified Studio + select Hero -> Rig -> Clips inline tab.
                activate_in("##lite-timeline", "Anim");
                select(1);
                panel.set_studio_right_tab(1);
                settle(16);
                activate_in("##studio-inspector", "Clips##sandbox-rig-page-clips");
                settle(16);
                capture("studio_tied_motion_inline");

                // Open embedded Browse clips inside the Right Rig card (NO floating popout).
                activate_in("##studio-insp-scroll", "Browse clips##sandbox-clip-browse");
                settle(16);
                // Hover row 0 (Weapon Run N) -> Tie motion auto-ON + Foot-plant · 182 u/s.
                if (auto* clist = find("##studio-clip-list")) {
                    const float row_h = 26.0f * s;
                    io.AddMousePosEvent(clist->Pos.x + 80.0f * s, clist->Pos.y + 4.0f * s + 0.5f * row_h);
                    settle(16);
                    capture("studio_tied_motion_browser_on");
                    // Hover row 3 (Weapon Stand Idle) -> Tie motion auto-OFF.
                    io.AddMousePosEvent(clist->Pos.x + 80.0f * s, clist->Pos.y + 4.0f * s + 3.5f * row_h);
                    settle(16);
                    capture("studio_tied_motion_browser_off");
                }

                // Close embedded clip browser, return to Replay dock & clean state.
                io.AddKeyEvent(ImGuiKey_Escape, true);
                frame();
                io.AddKeyEvent(ImGuiKey_Escape, false);
                frame();
                activate_in("##lite-timeline", "Replay");
                panel.set_studio_right_tab(0);
                select(-1);
                sr::clip_catalog_stub = saved_cat;
                dolly::anim_timeline_stub = saved_tl;
                sr::anim_clock_stub = saved_clk;
                sr::clip_status_stub = saved_status;
                sr::clip_status_live = saved_status_live;
                sr::clip_motion_stub_id = saved_m_id;
                sr::clip_motion_stub_val = saved_m_val;
                sr::clip_static_id = saved_static_id;
                dolly::rig_pose_stub = saved_poses_local;
                settle(10);
            }

            dolly::wave2_post_fx_stub = saved_w2p;
            dolly::wave2_camera_stub = saved_w2c;
            dolly::wave2_shader_curves_stub = saved_w2s;
            dolly::wave2_cut_attach_stub = saved_w2a;
        }
        dolly::stage_constraints_stub = saved_cons;
        sb = saved_sb_local;
        settle(8);
    }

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
    std::printf("Unified Studio %s: cards hug their content, the Library keeps Kara's column, the "
                "strip rides the dock, upward drawers, Whisper Bar and Quick Search passed.\n",
                tag);
}

// Replay's classic rail: the FX pill (tab 8) sits between Look and Export and
// owns Ambient particles, Stage FX and Clear stuck effects; Look no longer
// repeats them, and Look with Post-processing open (LUT + Halation + Panini +
// Grain) stops above the bottom dock, the default transport and the Anim dock.
static void replay_fx_rail_regressions() {
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_actions = observed_actions;
    const auto empty = [](ImVec4 r) { return r.z <= r.x || r.w <= r.y; };
    for (const auto size :
         {ImVec2(1280, 720), ImVec2(1920, 1080), ImVec2(2560, 1440), ImVec2(3840, 2160)}) {
        auto* ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(ctx);
        auto& io = ImGui::GetIO();
        io.DisplaySize = size;
        io.DeltaTime = 1.f / 60;
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        {
            dolly::OverlayPanel panel;
            panel.set_studio_layout(false);
            panel.style_panel();
            panel.load_panel_fonts(1.5f);
            io.Fonts->Build();
            const float s = dolly::rail_layout_scale(io.DisplaySize);
            snapshot = {};
            snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused =
                snapshot.manual_active = true;
            snapshot.owner = dolly::EditorOwner::Panel;
            snapshot.camera_count = 2;
            snapshot.selected_camera = 0;
            snapshot.horizontal_fov = 90;
            snapshot.duration = 3;
            snapshot.dof_available = snapshot.citadel_dof_available = true;
            snapshot.debug_view_available = true;
            snapshot.confetti_preset = 0;
            snapshot.confetti_spawn_height = 600;
            snapshot.confetti_intensity = 1;
            auto frame = [&] {
                ImGui::NewFrame();
                panel.draw_rail(snapshot);
                ImGui::Render();
            };
            auto settle = [&] {
                for (int n = 0; n < 55; ++n)
                    frame();
            };
            auto find = [&](const char* name) -> ImGuiWindow* {
                for (auto* w : ctx->Windows)
                    if (w->Active && std::strcmp(w->Name, name) == 0)
                        return w;
                return nullptr;
            };
            auto activate_tab = [&](unsigned tab) {
                panel.close_rail_drawers();
                settle();
                char name[32];
                std::snprintf(name, sizeof(name), "##rail-tab%u", tab);
                auto* button = find(name);
                require(button != nullptr, "Replay FX: a rail tab is missing");
                ctx->NavNextActivateId = button->GetID("##rail-button");
                frame();
                settle();
            };
            frame();
            settle();
            // 1. FX sits between Look and Export as one more 65 px pill.
            const ImVec4 look = panel.rail_tab_rect(3), fx = panel.rail_tab_rect(8),
                         export_pill = panel.rail_tab_rect(4);
            require(!empty(look) && !empty(fx) && !empty(export_pill),
                    "Replay FX: the Look, FX or Export pill did not draw");
            require(look.z < fx.x && fx.z < export_pill.x,
                    "Replay FX: the FX pill does not sit between Look and Export");
            require(std::abs((fx.z - fx.x) - 65 * s) <= 1.5f,
                    "Replay FX: the closed FX pill is not 65 px wide");
            require(empty(panel.ambient_particles_rect()),
                    "Replay FX: Ambient particles drew with every drawer closed");
            // 2. FX opens the 897 px two-column card: the Live FX filter in a
            //    506 px left column, Ambient particles on the right.
            dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(false));
            observed_actions.clear();
            activate_tab(8);
            require(panel.rail_drawers_open() && panel.rail_other_drawer_open(),
                    "Replay FX: the FX drawer did not open as a top drawer");
            require(observed_actions.empty(), "Replay FX: opening FX emitted an editor action");
            auto* fx_card = find("##rail-tab8");
            require(fx_card && std::abs(fx_card->Size.x - 897 * s) < 1,
                    "Replay FX: the FX drawer is not the 897 px card");
            const ImVec4 particles = panel.ambient_particles_rect();
            require(!empty(particles) && particles.x >= fx_card->Pos.x &&
                        particles.z <= fx_card->Pos.x + fx_card->Size.x &&
                        particles.w <= fx_card->Pos.y + fx_card->Size.y,
                    "Replay FX: Ambient particles did not draw inside the FX drawer");
            const ImVec4 well = panel.fx_filter_well_rect(false);
            require(!empty(well) && std::abs(well.x - (fx_card->Pos.x + 31 * s)) <= 1.5f &&
                        std::abs((well.z - well.x) - 506 * s) <= 1.5f &&
                        std::abs((well.w - well.y) - (6 * 40 + 8) * s) <= 1.5f,
                    "Replay FX: the filter list is not the 506 px, six-row well");
            require(well.z + 30 * s <= particles.x + 1.5f,
                    "Replay FX: Ambient particles is not the right column");
            ctx->NavNextActivateId = fx_card->GetID("Enable particles");
            frame();
            bool enabled = false;
            for (const auto& event : observed_actions)
                enabled |= event.action == dolly::EditorAction::SetConfettiEnabled &&
                           event.value == 1;
            require(enabled, "Replay FX: Enable particles did not send SetConfettiEnabled 1");
            // Hide all, Reset filters, a row's mute and Solo.
            const auto sent = [&](dolly::EditorAction action) -> const ObservedAction* {
                for (const auto& event : observed_actions)
                    if (event.action == action)
                        return &event;
                return nullptr;
            };
            observed_actions.clear();
            ctx->NavNextActivateId = fx_card->GetID("Hide all particles##fx-hide-all");
            frame();
            const auto* hide = sent(dolly::EditorAction::SetFxHideAll);
            require(hide && hide->value == 1, "Replay FX: Hide all particles did not send 1");
            observed_actions.clear();
            ctx->NavNextActivateId = fx_card->GetID("Reset filters##fx-reset");
            frame();
            const auto* reset = sent(dolly::EditorAction::ResetFxFilter);
            require(reset && reset->value == 0, "Replay FX: Reset filters did not send 0");
            const auto click = [&](ImVec2 at) {
                io.AddMousePosEvent(at.x, at.y);
                frame();
                frame();
                io.AddMouseButtonEvent(0, true);
                frame();
                io.AddMouseButtonEvent(0, false);
                frame();
                io.AddMousePosEvent(-100, -100);
                frame();
            };
            observed_actions.clear();
            click(fx_filter_row_control(well, s, 0, true, true));
            const auto* mute = sent(dolly::EditorAction::SetFxHidden);
            require(mute && mute->value == 0 && mute->pose[0] == 1 &&
                        mute->pose[1] == double(0x7c3b43ddu) &&
                        mute->pose[2] == double(0x8db03fa9u),
                    "Replay FX: the eye did not mute row 0 by its resource id");
            observed_actions.clear();
            click(fx_filter_row_control(well, s, 1, false, true));
            const auto* solo = sent(dolly::EditorAction::SetFxSolo);
            require(solo && solo->value == 1 && solo->pose[0] == double(0x619c1c2eu) &&
                        solo->pose[1] == double(0x2b6ecfacu),
                    "Replay FX: Solo did not send row 1's resource id");
            // Hide all on: the button reads Show all particles (Primary) and sends 0.
            dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(false, true));
            frame();
            observed_actions.clear();
            ctx->NavNextActivateId = fx_card->GetID("Show all particles##fx-hide-all");
            frame();
            hide = sent(dolly::EditorAction::SetFxHideAll);
            require(hide && hide->value == 0, "Replay FX: Show all particles did not send 0");
            // Playback keeps the filter inert.
            snapshot.playing = true;
            frame();
            observed_actions.clear();
            ctx->NavNextActivateId = fx_card->GetID("Show all particles##fx-hide-all");
            frame();
            click(fx_filter_row_control(well, s, 0, true, true));
            require(!sent(dolly::EditorAction::SetFxHideAll) &&
                        !sent(dolly::EditorAction::SetFxHidden),
                    "Replay FX: the filter changed during playback");
            snapshot.playing = false;
            dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(false));
            frame();
            // 3. Look no longer repeats Ambient particles or Stage FX, and holds
            //    Clear stuck effects under Scene appearance (with Debug view on
            //    the left under Citadel DOF).
            activate_tab(3);
            require(empty(panel.ambient_particles_rect()),
                    "Replay FX: Look still draws Ambient particles");
            auto* look_card = find("##rail-tab3");
            require(look_card != nullptr, "Replay FX: Look card did not open");
            observed_actions.clear();
            ctx->NavNextActivateId = look_card->GetID("Clear stuck effects");
            frame();
            bool cleared = false;
            for (const auto& event : observed_actions)
                cleared |= event.action == dolly::EditorAction::DestroyRagdolls;
            require(cleared, "Replay Look: Clear stuck effects did not send DestroyRagdolls");
            // Playback keeps Clear stuck effects inert.
            observed_actions.clear();
            snapshot.playing = true;
            frame();
            ctx->NavNextActivateId = look_card->GetID("Clear stuck effects");
            frame();
            for (const auto& event : observed_actions)
                require(event.action != dolly::EditorAction::DestroyRagdolls,
                        "Replay Look: Clear stuck effects fired during playback");
            snapshot.playing = false;
            // 4. Look with Post-processing open and active stops 12 px above
            //    the bottom dock: the default transport and the Anim dock.
            publish_test_post_fx(test_post_fx_active());
            panel.set_post_fx_open(true, false);
            for (const unsigned mode : {0u, 3u}) {
                panel.set_dock_mode(mode);
                activate_tab(3);
                auto* card = find("##rail-tab3");
                auto* bar = find("##lite-timeline");
                require(card && bar, "Replay FX: Look or the bottom dock did not draw");
                require(card->Pos.y + card->Size.y <= bar->Pos.y - 12 * s + 1,
                        mode ? "Replay FX: Look + Post-processing overlaps the Anim dock"
                             : "Replay FX: Look + Post-processing overlaps the transport");
                const ImVec4 rect = panel.rail_drawer_rect(3);
                require(rect.w <= bar->Pos.y, "Replay FX: Look's rect reaches the bottom dock");
                activate_tab(8);
                auto* fx_open = find("##rail-tab8");
                require(fx_open && fx_open->Pos.y + fx_open->Size.y <= bar->Pos.y - 12 * s + 1,
                        "Replay FX: the FX drawer overlaps the bottom dock");
            }
            panel.set_dock_mode(0);
            panel.set_post_fx_open(false, false);
            publish_test_post_fx(::post_fx::Settings{});
        }
        ImGui::DestroyContext(ctx);
    }
    ImGui::SetCurrentContext(previous);
    dolly::editor_set_fx_filter_snapshot_for_test(nullptr);
    snapshot = saved_snapshot;
    observed_actions = saved_actions;
    std::printf("Replay FX: the FX pill between Look and Export, its 897 px drawer (Live FX "
                "filter well, Hide all, Reset filters, mute and Solo by resource id, playback "
                "guard; Ambient particles on the right), Look without particles and Look + "
                "Post-processing clear of the transport and the Anim dock passed.\n");
}

// B-12 replay loop region on the real Kara transport at 1920x1080: no pill
// overlaps Pause after capture, Speed, FOV or another pill (Replay and
// Campaths, with and without the Resume chip), every label fits its pill with
// 8 px a side, both bracket hit rects exist and are disjoint, and an
// unavailable block (Stage, no replay) draws nothing.
static void replay_loop_rail_regressions() {
    namespace dw = ::demo_workspace_wire;
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_actions = observed_actions;
    const auto empty = [](ImVec4 r) { return r.z <= r.x || r.w <= r.y; };
    const auto overlap = [](ImVec4 a, ImVec4 b) {
        return a.x < b.z - .5f && b.x < a.z - .5f && a.y < b.w - .5f && b.y < a.w - .5f;
    };
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    io.DeltaTime = 1.f / 60;
    io.IniFilename = nullptr;
    {
        dolly::OverlayPanel panel;
        panel.set_studio_layout(false);
        panel.style_panel();
        panel.load_panel_fonts(1.0f);
        io.Fonts->Build();
        snapshot = {};
        snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused =
            snapshot.manual_active = true;
        snapshot.owner = dolly::EditorOwner::Panel;
        snapshot.camera_count = 2;
        snapshot.horizontal_fov = 90;
        snapshot.duration = 30;
        snapshot.tick = 4400;
        auto frame = [&] {
            ImGui::NewFrame();
            panel.draw_rail(snapshot);
            ImGui::Render();
        };
        auto settle = [&](int n) {
            for (int i = 0; i < n; ++i)
                frame();
        };
        // Label widths in design px (the kit measures inside a frame).
        auto text_width = [&](const char* label) {
            float w = 0;
            dolly::rail_kit::Context kit;
            ImGui::NewFrame();
            {
                dolly::rail_kit::Scope scope(kit);
                dolly::rail_kit::SetScale(1.0f);
                w = dolly::rail_kit::TextWidth(label);
            }
            ImGui::Render();
            return w;
        };
        using P = dolly::OverlayPanel;
        for (const unsigned mode : {0u, 1u})
            for (const bool resume : {false, true}) {
                dolly::editor_set_demo_workspace_snapshot_for_test(test_demo_workspace(resume));
                panel.set_dock_mode(mode);
                panel.set_timeline_view_for_test(mode ? 0.f : 2400.f, mode ? 30.f : 9600.f);
                observed_actions.clear();
                settle(6);
                const char* where = mode ? "Campaths" : "Replay";
                char what[160];
                require(observed_actions.empty(), "Loop bar: drawing sent an editor action");
                require(panel.replay_loop_items() > 0, "Loop bar: nothing drew");
                const ImVec4 fixed[]{panel.replay_loop_rect(P::kLoopPauseAfterCapture),
                                     panel.replay_loop_rect(P::kLoopSpeed),
                                     panel.replay_loop_rect(P::kLoopFov)};
                for (const ImVec4& r : fixed)
                    require(!empty(r), "Loop bar: Pause after capture, Speed or FOV is missing");
                std::vector<std::pair<unsigned, const char*>> pills{
                    {P::kLoopInPill, "In"},       {P::kLoopOutPill, "Out"},
                    {P::kLoopTogglePill, "Loop"}, {P::kLoopClearPill, "Clear"},
                    {P::kLoopMarkPill, "+ Mark"}, {P::kLoopPrevPill, nullptr},
                    {P::kLoopNextPill, nullptr}};
                if (resume) {
                    pills.push_back({P::kLoopResumePill, mode ? nullptr : "Resume 01:56"});
                    if (!mode)
                        pills.push_back({P::kLoopResumeClose, nullptr});
                } else {
                    pills.push_back({P::kLoopReadout, nullptr});
                }
                for (std::size_t i = 0; i < pills.size(); ++i) {
                    const ImVec4 r = panel.replay_loop_rect(pills[i].first);
                    std::snprintf(what, sizeof(what), "Loop bar (%s): pill %u is missing", where,
                                  pills[i].first);
                    require(!empty(r), what);
                    for (const ImVec4& f : fixed) {
                        std::snprintf(what, sizeof(what),
                                      "Loop bar (%s%s): pill %u overlaps Pause after capture, "
                                      "Speed or FOV",
                                      where, resume ? ", Resume" : "", pills[i].first);
                        require(!overlap(r, f) && r.z <= panel.replay_loop_rect(
                                                              P::kLoopPauseAfterCapture).x - 11,
                                what);
                    }
                    for (std::size_t j = 0; j < i; ++j) {
                        std::snprintf(what, sizeof(what), "Loop bar (%s): pills %u and %u overlap",
                                      where, pills[i].first, pills[j].first);
                        require(!overlap(r, panel.replay_loop_rect(pills[j].first)), what);
                    }
                    if (pills[i].second) {
                        const float w = r.z - r.x;
                        std::snprintf(what, sizeof(what),
                                      "Loop bar (%s): \"%s\" (%.1f px) does not fit its %.0f px pill",
                                      where, pills[i].second, text_width(pills[i].second), w);
                        require(text_width(pills[i].second) + 16 <= w + .5f, what);
                    }
                }
                // Campaths keeps Seek here and the camera chevrons before the pills.
                if (mode)
                    require(panel.replay_loop_rect(P::kLoopInPill).x >= 279 - .5f,
                            "Loop bar (Campaths): the pills did not shift +93");
                // The bracket handles: both hit rects on Replay and anchored
                // Campaths (any on-view handles are disjoint and full ruler height).
                const ImVec4 in = panel.replay_loop_rect(P::kLoopInHandle);
                const ImVec4 out = panel.replay_loop_rect(P::kLoopOutHandle);
                if (mode) {
                    require(!empty(in) || !empty(out),
                            "Loop bar (Campaths): anchored bracket handles are missing");
                    if (!empty(in) && !empty(out))
                        require(in.z <= out.x + .01f && std::abs((in.w - in.y) - 20) < .5f,
                                "Loop bar (Campaths): bracket hit rects overlap");
                } else {
                    require(!empty(in) && !empty(out) && in.z <= out.x + .01f &&
                                std::abs((in.w - in.y) - 20) < .5f,
                            "Loop bar (Replay): the bracket hit rects are missing or overlap");
                }
            }
        // Dragging Out commits one SetLoopRange on release; Esc cancels.
        {
            dolly::editor_set_demo_workspace_snapshot_for_test(test_demo_workspace(false));
            panel.set_dock_mode(0);
            panel.set_timeline_view_for_test(2400.f, 9600.f);
            settle(4);
            const ImVec4 out = panel.replay_loop_rect(P::kLoopOutHandle);
            const ImVec2 at((out.x + out.z) * .5f, (out.y + out.w) * .5f);
            observed_actions.clear();
            io.AddMousePosEvent(at.x, at.y);
            frame();
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMousePosEvent(at.x + 40, at.y);
            frame();
            frame();
            require(observed_actions.empty(), "Loop drag: sent before the release");
            io.AddMouseButtonEvent(0, false);
            frame();
            frame();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SetLoopRange &&
                        observed_actions[0].pose[0] == 3600 && observed_actions[0].pose[1] > 5200,
                    "Loop drag: Out did not commit one SetLoopRange");
            observed_actions.clear();
            io.AddMousePosEvent(at.x, at.y);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMousePosEvent(at.x - 30, at.y);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            io.AddMouseButtonEvent(0, false);
            frame();
            frame();
            require(observed_actions.empty(), "Loop drag: Escape did not cancel the drag");
            io.AddMousePosEvent(-100, -100);
            settle(2);
            // Dragging In on anchored Campaths converts shot seconds back to replay ticks.
            panel.set_dock_mode(1);
            panel.set_timeline_view_for_test(0.f, 32.f);
            settle(4);
            const ImVec4 cin = panel.replay_loop_rect(P::kLoopInHandle);
            require(!empty(cin), "Loop drag (Campaths): In handle is missing");
            const ImVec2 cat((cin.x + cin.z) * .5f, (cin.y + cin.w) * .5f);
            observed_actions.clear();
            io.AddMousePosEvent(cat.x, cat.y);
            frame();
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMousePosEvent(cat.x + 30, cat.y);
            frame();
            frame();
            io.AddMouseButtonEvent(0, false);
            frame();
            frame();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SetLoopRange &&
                        observed_actions[0].pose[0] > 3600 && observed_actions[0].pose[1] == 5200,
                    "Loop drag (Campaths): In did not commit SetLoopRange in replay ticks");
            io.AddMousePosEvent(-100, -100);
            settle(2);
        }
        // Unavailable (flags 0), no block, and a Stage: zero loop items.
        for (int variant = 0; variant < 3; ++variant) {
            dolly::editor_set_demo_workspace_snapshot_for_test(
                variant == 0 ? test_demo_workspace(false, 0u)
                : variant == 1 ? nullptr
                               : test_demo_workspace(false));
            snapshot.stage = variant == 2;
            panel.set_dock_mode(variant == 2 ? 3u : 0u);
            settle(4);
            require(panel.replay_loop_items() == 0 &&
                        empty(panel.replay_loop_rect(P::kLoopInPill)) &&
                        empty(panel.replay_loop_rect(P::kLoopInHandle)),
                    "Loop bar: an unavailable workspace drew loop items");
        }
        snapshot.stage = false;
        panel.set_dock_mode(0);
    }
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
    dolly::editor_set_demo_workspace_snapshot_for_test(nullptr);
    snapshot = saved_snapshot;
    observed_actions = saved_actions;
    std::printf("Replay loop: the In / Out / Loop / Clear / + Mark pills and readout clear of "
                "Pause after capture, Speed and FOV on Replay and Campaths (with and without "
                "Resume), labels fit, disjoint bracket handles, one SetLoopRange per drag and "
                "nothing drawn without a workspace passed.\n");
}

// Pure Shift + Scroll Dolly Zoom helpers (run by --rail-check and the Wave1 previews).
static void shift_scroll_dolly_zoom_checks() {
    // Shift + Scroll flight Dolly Zoom: the subject distance projects the
    //     center depth hit, else the selection, onto the forward axis, clamps
    //     to 20..20000 and otherwise falls back to the drawer distance.
    {
        const dolly::CameraPose p{100.0, 200.0, 50.0, 0.0, 0.0, 0.0, 1.0}; // looks down +X
        const double hit[3]{600.0, 260.0, 10.0};
        const double picked[3]{350.0, 150.0, 50.0};
        const double behind[3]{40.0, 200.0, 50.0};
        const double near_point[3]{110.0, 200.0, 50.0};
        const double far_point[3]{90000.0, 200.0, 50.0};
        using dolly::dolly_zoom_focus_distance;
        // Only a sample answering this flight's own center request counts: a
        // fresh-looking sample a placement drag's pointer probe left (serial 41,
        // before the flight's first center request 42) is ignored, as is one
        // with no request yet, a stale one, or an invalid one.
        using dolly::dolly_zoom_probe_fresh;
        require(!dolly_zoom_probe_fresh(true, 41, 42, 43),
                "Shift + Scroll: a stale non-center probe was hijacked");
        require(!dolly_zoom_probe_fresh(true, 41, 0, 41),
                "Shift + Scroll: a probe was used before any center request");
        require(!dolly_zoom_probe_fresh(false, 43, 42, 43),
                "Shift + Scroll: an invalid center sample was used");
        require(!dolly_zoom_probe_fresh(true, 42, 42, 46),
                "Shift + Scroll: a center sample more than 3 requests old was used");
        require(dolly_zoom_probe_fresh(true, 42, 42, 42) &&
                    dolly_zoom_probe_fresh(true, 44, 42, 46),
                "Shift + Scroll: a freshly landed center sample was refused");
        // A center sample landing after a fallback lock re-projects the
        // subject once onto the forward axis; a hit behind or too near does not.
        {
            double tracked = 300.0;
            require(dolly::dolly_zoom_refine(p, hit, tracked) && std::abs(tracked - 500.0) < 1e-9,
                    "Shift + Scroll: a late center sample did not re-project the subject");
            tracked = 300.0;
            require(!dolly::dolly_zoom_refine(p, behind, tracked) &&
                        !dolly::dolly_zoom_refine(p, near_point, tracked) &&
                        !dolly::dolly_zoom_refine(p, nullptr, tracked) && tracked == 300.0,
                    "Shift + Scroll: an unusable late sample moved the subject");
        }
        require(std::abs(dolly_zoom_focus_distance(p, hit, picked, 300.0) - 500.0) < 1e-9,
                "Shift + Scroll: the center depth hit did not set the Dolly Zoom distance");
        require(std::abs(dolly_zoom_focus_distance(p, nullptr, picked, 300.0) - 250.0) < 1e-9,
                "Shift + Scroll: the selection did not set the Dolly Zoom distance");
        require(std::abs(dolly_zoom_focus_distance(p, behind, picked, 300.0) - 250.0) < 1e-9,
                "Shift + Scroll: a hit behind the camera was used");
        require(std::abs(dolly_zoom_focus_distance(p, near_point, nullptr, 300.0) - 300.0) < 1e-9,
                "Shift + Scroll: a subject nearer than 20 u was used");
        require(std::abs(dolly_zoom_focus_distance(p, nullptr, nullptr, 300.0) - 300.0) < 1e-9 &&
                    std::abs(dolly_zoom_focus_distance(p, nullptr, nullptr, 5.0) - 20.0) < 1e-9,
                "Shift + Scroll: the fallback distance was not used / clamped");
        require(std::abs(dolly_zoom_focus_distance(p, far_point, nullptr, 300.0) - 20000.0) < 1e-9,
                "Shift + Scroll: a far subject was not clamped to 20000");
        const dolly::CameraPose down{0.0, 0.0, 500.0, 90.0, 0.0, 0.0, 1.0}; // looks straight down
        const double ground[3]{0.0, 0.0, 100.0};
        require(std::abs(dolly_zoom_focus_distance(down, ground, nullptr, 300.0) - 400.0) < 1e-6,
                "Shift + Scroll: pitch did not follow Source's down-positive convention");
        double z = 0, d = 0;
        require(dolly::dolly_zoom_plan(1.0, .9, 500.0, z, d) && std::abs(z - .9) < 1e-12 &&
                    std::abs(d * z - 500.0) < 1e-9 && !dolly::dolly_zoom_plan(1.0, 1.0, 500.0, z, d),
                "Shift + Scroll: dolly_zoom_plan broke the Vertigo invariant");
    }
    std::printf("Shift + Scroll Dolly Zoom: focus distance (depth, selection, fallback, clamps) and Vertigo plan passed.\n");
}

static void wave1_ui_previews(const char* output) {
    // 1. Unit-verify B-04 Live Dolly Zoom invariant: d * pose[6] == const and round-trip inverse.
    {
        dolly::CameraPose p{100.0, 200.0, 50.0, 0.0, 0.0, 0.0, 1.0};
        double dist = 400.0;
        const double inv0 = dist * p[6];
        dolly::editor_apply_dolly_zoom_step(p, 0.5, dist); // zoom in 2x (narrower FOV -> move back)
        require(std::abs(dist - 800.0) < 1e-6 && std::abs(p[6] - 0.5) < 1e-6 &&
                    std::abs(p[0] - (-300.0)) < 1e-6 && std::abs(dist * p[6] - inv0) < 1e-6,
                "Wave1 B-04: Dolly Zoom zoom-in violated d * pose[6] == const");
        dolly::editor_apply_dolly_zoom_step(p, 2.0, dist); // zoom back out -> exact original pose
        require(std::abs(dist - 400.0) < 1e-6 && std::abs(p[6] - 1.0) < 1e-6 &&
                    std::abs(p[0] - 100.0) < 1e-6,
                "Wave1 B-04: Dolly Zoom did not invert cleanly");
    }
    // 1b. Shift + Scroll flight Dolly Zoom focus and plan.
    shift_scroll_dolly_zoom_checks();
    // 2. Unit-verify B-07 Soft-vs-Hard slider overshoot on ReadoutScrubStep.
    {
        dolly::scrub::FieldScrub sc{};
        auto opts = dolly::rail_fields::Opts().Hard(0.0f, 10000.0f);
        const float out = dolly::rail_fields::ReadoutScrubStep(
            sc, 2500.0f, 400.0f, 1.0f, 1.0f, 2500.0f, "%.0f", opts, dolly::scrub::Mods{});
        require(out > 2500.0f && out <= 10000.0f,
                "Wave1 B-07: Hard() overshoot did not allow readout beyond soft vmax");
    }
    if (!output)
        return;

    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_grid = dolly::editor_framing_grid_flags();
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    const ImVec2 size(1920, 1080);
    io.DisplaySize = size;
    io.DeltaTime = 1.f / 60;
    io.IniFilename = nullptr;
    dolly::OverlayPanel panel;
    panel.set_studio_layout(true);
    panel.set_studio_outliner_open(false);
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
    snapshot.view_width = 1920;
    snapshot.view_height = 1080;
    snapshot.scene_appearance_flags = 16 | 32 | 64; // No pop-in + Lock AE + Exposure pin
    snapshot.exposure_pin = 1.45;
    snapshot.video_layer_world = true;
    snapshot.video_clean_world_plate = true;
    snapshot.video_layer_sky = true;
    std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Stage ready.");

    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    ID3D11Texture2D* target = nullptr;
    ID3D11RenderTargetView* view = nullptr;
    D3D_FEATURE_LEVEL level{};
    require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, &level, &context)),
            "Wave1 preview WARP device failed");
    require(ImGui_ImplDX11_Init(device, context), "Wave1 preview ImGui DX11 init failed");
    ImGui_ImplDX11_NewFrame();
    ImTextureID background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(device));
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 1920;
    desc.Height = 1080;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)) &&
                SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
            "Wave1 preview RT failed");
    std::error_code ec;
    std::filesystem::create_directories(output, ec);

    auto render_and_save = [&](const char* name, bool draw_guides) {
        for (int f = 0; f < 10; ++f) {
            ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            if (draw_guides)
                panel.draw_framing_grid(snapshot);
            panel.draw_rail(snapshot, background);
            ImGui::Render();
        }
        const float clear[] = {.24f, .27f, .31f, 1.f};
        context->ClearRenderTargetView(view, clear);
        context->OMSetRenderTargets(1, &view, nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        D3D11_TEXTURE2D_DESC staging = desc;
        staging.BindFlags = 0;
        staging.Usage = D3D11_USAGE_STAGING;
        staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* readback = nullptr;
        require(SUCCEEDED(device->CreateTexture2D(&staging, nullptr, &readback)), "Wave1 readback");
        context->CopyResource(readback, target);
        D3D11_MAPPED_SUBRESOURCE pixels{};
        require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &pixels)), "Wave1 map");
        const auto path = std::filesystem::path(output) / (std::string(name) + ".ppm");
        std::ofstream file(path, std::ios::binary);
        file << "P6\n1920 1080\n255\n";
        for (unsigned y = 0; y < 1080; ++y)
            for (unsigned x = 0; x < 1920; ++x)
                file.write(static_cast<const char*>(pixels.pData) + y * pixels.RowPitch + x * 4, 3);
        context->Unmap(readback, 0);
        readback->Release();
        std::printf("Wave1 preview: %s\n", path.u8string().c_str());
    };

    // 1. Look -> Scene & FX (B-02 Exposure Lock & Exposure Pin)
    panel.set_studio_drawer_tab(3);
    panel.set_studio_deck_page(3, 1);
    render_and_save("wave1_look_scene_fx", false);

    // 2. Stage Export: one unified card (B-03 Clean World Plate & Sky layer).
    panel.set_studio_drawer_tab(4);
    panel.set_studio_deck_page(4, 0);
    render_and_save("wave1_export_layers", false);

    // 2b. Stage Export previews: the calm default (no layers, disclosures
    //     closed) and the expanded card (Depth, World + Clean plate, Sky, and
    //     Camera & audio files open).
    {
        const auto saved_layers = snapshot;
        snapshot.video_depth = snapshot.video_depth_exr = false;
        snapshot.video_layer_world = snapshot.video_clean_world_plate = false;
        snapshot.video_layer_players = snapshot.video_layer_effects = false;
        snapshot.video_layer_sky = false;
        panel.set_export_files_open(false);
        render_and_save("stage_export_default", false);
        snapshot.video_depth = true;
        snapshot.video_layer_world = snapshot.video_clean_world_plate = true;
        snapshot.video_layer_sky = true;
        panel.set_export_files_open(true);
        render_and_save("stage_export_expanded", false);
        panel.set_export_files_open(false);
        snapshot = saved_layers;
    }

    // 2c. B-18 Stage Export Motion blur row: active (Fixed-step, 8x at 180 degrees)
    //     and inert (the Players layer on: Off, disabled, with its reason).
    {
        const auto saved_blur = snapshot;
        snapshot.video_depth = snapshot.video_depth_exr = false;
        snapshot.video_layer_world = snapshot.video_clean_world_plate = false;
        snapshot.video_layer_players = snapshot.video_layer_effects = false;
        snapshot.video_layer_sky = false;
        snapshot.video_fixed_step = true;
        snapshot.video_fps = 60;
        snapshot.video_speed = 1;
        snapshot.video_shutter_samples = 8;
        snapshot.video_shutter_angle = 180;
        panel.set_export_files_open(false);
        panel.set_studio_drawer_tab(4);
        panel.set_studio_deck_page(4, 0);
        render_and_save("b18_real_kara_export_motion_blur", false);
        snapshot.video_layer_players = true;
        render_and_save("b18_real_kara_export_motion_blur_disabled", false);
        snapshot = saved_blur;
    }

    // 3. Camera -> Fly (B-04 Live Dolly Zoom toggle + Subject distance + Vertigo zoom slider)
    dolly::editor_set_dolly_zoom(true, 300.0);
    panel.set_studio_drawer_tab(0);
    panel.set_studio_deck_page(0, 2);
    render_and_save("wave1_camera_fly_vertigo", false);
    dolly::editor_set_dolly_zoom(false, 300.0);

    // 4. Camera -> Guides with 9:16 TikTok / Reels / Shorts social safe overlays (B-07)
    panel.set_studio_drawer_tab(0);
    panel.set_studio_deck_page(0, 1);
    const std::uint32_t tiktok =
        dolly::cinema::encode_framing_flags(dolly::cinema::FramingGuide{dolly::cinema::kGuideThirds, 5, 75, 1});
    const std::uint32_t reels =
        dolly::cinema::encode_framing_flags(dolly::cinema::FramingGuide{dolly::cinema::kGuideThirds, 5, 75, 2});
    const std::uint32_t shorts =
        dolly::cinema::encode_framing_flags(dolly::cinema::FramingGuide{dolly::cinema::kGuideThirds, 5, 75, 3});
    dolly::framing_grid_flags_stub = tiktok;
    render_and_save("wave1_camera_guides_tiktok", true);
    dolly::framing_grid_flags_stub = reels;
    render_and_save("wave1_camera_guides_reels", true);
    dolly::framing_grid_flags_stub = shorts;
    render_and_save("wave1_camera_guides_shorts", true);
    dolly::framing_grid_flags_stub = saved_grid;

    // 4b. B-14 Look > Post-FX: the calm default and LUT + Halation + Panini + Grain.
    {
        const auto saved_look = snapshot;
        snapshot.video_layer_world = snapshot.video_clean_world_plate = false;
        snapshot.video_layer_sky = snapshot.video_depth = false;
        publish_test_post_fx(::post_fx::Settings{});
        panel.set_post_fx_open(false, false);
        panel.set_studio_drawer_tab(3);
        panel.set_studio_deck_page(3, 2);
        render_and_save("b14_real_kara_stage_postfx_default", false);
        publish_test_post_fx(test_post_fx_active());
        render_and_save("b14_real_kara_stage_postfx_active", false);
        snapshot = saved_look;
        panel.set_studio_deck_page(3, 0);
    }

    // 4c. B-11 Stage FX filter card (V) over the live stage: placed cues, one muted.
    {
        dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(true));
        panel.set_studio_drawer_tab(-1);
        panel.set_studio_fx_filter_open(true);
        render_and_save("b11_real_kara_stage_fx_popout", false);
        panel.set_studio_fx_filter_open(false);
    }

    // 5. Real Replay UI (classic top-left dropdowns, studio layout OFF):
    //    Export with F9 / POV clip vs Camera path, plus Camera dropdown.
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    panel.set_studio_layout(false);
    snapshot.stage = false;
    snapshot.video_pov = true;
    snapshot.pov_duration = 30;
    snapshot.video_layer_world = snapshot.video_clean_world_plate = snapshot.video_layer_sky = false;
    std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Replay paused.");
    auto step_replay = [&](int count) {
        for (int f = 0; f < count; ++f) {
            ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            panel.draw_rail(snapshot, background);
            ImGui::Render();
        }
    };
    auto open_replay_tab = [&](unsigned tab) {
        panel.close_rail_drawers();
        step_replay(4);
        char win_name[32];
        std::snprintf(win_name, sizeof(win_name), "##rail-tab%u", tab);
        if (auto* w = ImGui::FindWindowByName(win_name)) {
            ctx->NavNextActivateId = w->GetID("##rail-button");
            step_replay(40);
        }
    };
    open_replay_tab(4);
    render_and_save("replay_export_f9_pov", false);
    snapshot.video_pov = false;
    step_replay(20);
    render_and_save("replay_export_camera_path", false);
    open_replay_tab(0);
    render_and_save("replay_camera_dropdown", false);
    // B-14: Replay Look with its Post-processing section open (one column).
    publish_test_post_fx(test_post_fx_active());
    panel.set_post_fx_open(true, false);
    open_replay_tab(3);
    render_and_save("b14_real_kara_replay_look_postfx", false);
    panel.set_post_fx_open(false, false);
    publish_test_post_fx(::post_fx::Settings{});
    // The FX pill (between Look and Export) open: Ambient particles, Stage FX
    // and Clear stuck effects.
    snapshot.confetti_enabled = true;
    dolly::editor_set_fx_filter_snapshot_for_test(nullptr);
    open_replay_tab(8);
    render_and_save("b14_real_kara_replay_fx_pill", false);
    // B-11: the 897 px FX drawer with the Live FX filter around a teamfight.
    dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(false));
    open_replay_tab(8);
    render_and_save("b11_real_kara_replay_fx_drawer", false);
    dolly::editor_set_fx_filter_snapshot_for_test(nullptr);
    snapshot.confetti_enabled = false;

    // B-12: the replay loop region on the real Kara transport. In / Out around
    // two kills, loop on (seamless), four bookmarks in three colours (one in
    // the region, one on the kill at 6000); then the Resume chip; then the
    // Campaths timeline with the shifted pills and the read-only span.
    {
        const auto saved_loop = snapshot;
        panel.close_rail_drawers();
        snapshot.tick = 4400;
        snapshot.duration = 30;
        dolly::editor_set_demo_workspace_snapshot_for_test(test_demo_workspace(false));
        panel.set_dock_mode(0);
        panel.set_timeline_view_for_test(2400.f, 9600.f);
        step_replay(6);
        render_and_save("b12_real_kara_replay_loop_bar", false);
        dolly::editor_set_demo_workspace_snapshot_for_test(test_demo_workspace(true));
        step_replay(4);
        render_and_save("b12_real_kara_replay_loop_resume", false);
        dolly::editor_set_demo_workspace_snapshot_for_test(test_demo_workspace(false));
        panel.set_dock_mode(1);
        panel.set_timeline_view_for_test(0.f, 30.f);
        step_replay(6);
        render_and_save("b12_real_kara_campaths_loop_bar", false);
        panel.set_dock_mode(0);
        dolly::editor_set_demo_workspace_snapshot_for_test(nullptr);
        snapshot = saved_loop;
    }

    ImGui_ImplDX11_Shutdown();
    view->Release();
    target->Release();
    context->Release();
    device->Release();
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
    snapshot = saved_snapshot;
}
