#pragma once
// Standalone game-free interactive preview of Kara's overlay (DollyOverlayPreview.exe).
// Runs the exact production OverlayPanel::draw_rail / draw_sandbox_scene / transport
// code inside a normal resizable Win32 + DX11 window (hardware DX11 with automatic
// WARP fallback) using rich synthetic Replay + Stage + 0.8.24-beta Anim Audio data.
#include "../vendor/imgui/backends/imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace preview_app {
static IDXGISwapChain* g_swap = nullptr;
static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static UINT g_resize_w = 0, g_resize_h = 0;

static void cleanup_rtv() {
    if (g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
}
static void create_rtv() {
    ID3D11Texture2D* back = nullptr;
    if (g_swap && SUCCEEDED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back))) && back) {
        g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
        back->Release();
    }
}
static LRESULT CALLBACK preview_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp))
        return true;
    switch (msg) {
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            g_resize_w = LOWORD(lp);
            g_resize_h = HIWORD(lp);
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_KEYMENU)
            return 0;
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace preview_app

static void populate_kara_sample_data(bool stage_mode) {
    namespace ss = dolly::scene_sandbox;
    namespace sr = dolly::scene_sandbox_runtime;
    namespace an = dolly::anim;

    snapshot = {};
    snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused = true;
    snapshot.manual_active = snapshot.attach_available = snapshot.follow_available = true;
    snapshot.dof_available = snapshot.citadel_dof_available = true;
    snapshot.stage = stage_mode;
    snapshot.owner = dolly::EditorOwner::Panel;
    snapshot.camera_count = 3;
    snapshot.selected_camera = 0;
    snapshot.horizontal_fov = 90;
    snapshot.duration = 6;
    snapshot.tick = 42180;
    snapshot.speed = 400;
    snapshot.playback_speed = 1.0;
    snapshot.playback_rate = 60;
    snapshot.video_fps = 60;
    snapshot.video_bitrate_mbps = 20;
    std::snprintf(snapshot.shot_name, sizeof(snapshot.shot_name), "Midtown Preview Shot");
    std::snprintf(snapshot.message, sizeof(snapshot.message),
                  stage_mode ? "Stage ready (preview)." : "Replay ready (preview).");

    auto& sb = dolly::scene_sandbox_stub;
    std::memset(&sb, 0, sizeof(sb));
    // Write a tiny sample vpk_sounds.idx (DLYVSIDX v2) into a temp preview cache dir so
    // + Library -> Audio showcases the 0.8.24-beta Character > Partner > Convo browser,
    // offline VO transcripts, and SFX catalog with zero Deadlock installation needed.
    {
        std::error_code ec;
        const auto cache_dir = std::filesystem::temp_directory_path(ec) / "dolly_kara_preview_cache";
        std::filesystem::create_directories(cache_dir, ec);
        const auto idx_path = cache_dir / "vpk_sounds.idx";
        std::ofstream out(idx_path, std::ios::binary | std::ios::trunc);
        if (out) {
            out << "DLYVSIDX\t2\tpreview\n"
                << "101\tVoicelines\thaze\tHaze\thaze_seven_convo01\t1\tHaze -> Seven (1)\tsounds/vo/haze/haze_match_start_haze_seven_convo01_01.vsnd\tYou draw too much attention, Seven. Try keeping the lightning in check.\n"
                << "102\tVoicelines\tseven\tSeven\thaze_seven_convo01\t2\tSeven -> Haze (2)\tsounds/vo/seven/seven_match_start_haze_seven_convo01_02.vsnd\tSubtlety is for people who can be stopped. Stay out of the arc.\n"
                << "103\tVoicelines\thaze\tHaze\thaze_seven_convo01\t3\tHaze -> Seven (3)\tsounds/vo/haze/haze_match_start_haze_seven_convo01_03.vsnd\tNoted. I'll clean up whatever you miss.\n"
                << "104\tVoicelines\thaze\tHaze\thaze_abrams_convo01\t1\tHaze -> Abrams (1)\tsounds/vo/haze/haze_match_start_haze_abrams_convo01_01.vsnd\tStill carrying that tome around Midtown, Detective?\n"
                << "105\tVoicelines\tabrams\tAbrams\thaze_abrams_convo01\t2\tAbrams -> Haze (2)\tsounds/vo/abrams/abrams_match_start_haze_abrams_convo01_02.vsnd\tIt's saved my neck twice today. Watch the flank.\n"
                << "106\tVoicelines\tivy\tIvy\tivy_kelvin_convo01\t1\tIvy -> Kelvin (1)\tsounds/vo/ivy/ivy_match_start_ivy_kelvin_convo01_01.vsnd\tReady to freeze the lane, Kelvin? I've got the rooftops!\n"
                << "107\tVoicelines\tkelvin\tKelvin\tivy_kelvin_convo01\t2\tKelvin -> Ivy (2)\tsounds/vo/kelvin/kelvin_match_start_ivy_kelvin_convo01_02.vsnd\tAlways ready, my friend. Lead the way!\n"
                << "108\tVoicelines\tlash\tLash\tlash_bebop_convo01\t1\tLash -> Bebop (1)\tsounds/vo/lash/lash_match_start_lash_bebop_convo01_01.vsnd\tTry not to embarrass yourself out there, scrap heap.\n"
                << "109\tVoicelines\tbebop\tBebop\tlash_bebop_convo01\t2\tBebop -> Lash (2)\tsounds/vo/bebop/bebop_match_start_lash_bebop_convo01_02.vsnd\tKeep talking, mate. My uppercut's got your name on it.\n"
                << "201\tAbilities\thaze\tHaze\t\t0\tsmoke_bomb_cast\tsounds/abilities/haze/smoke_bomb_cast.vsnd\t\n"
                << "202\tAbilities\thaze\tHaze\t\t0\tbullet_dance_loop\tsounds/abilities/haze/bullet_dance_loop.vsnd\t\n"
                << "203\tAbilities\tseven\tSeven\t\t0\tstorm_cloud_activate\tsounds/abilities/seven/storm_cloud_activate.vsnd\t\n"
                << "204\tAbilities\tkelvin\tKelvin\t\t0\tice_beam_channel\tsounds/abilities/kelvin/ice_beam_channel.vsnd\t\n"
                << "301\tWeapons\thaze\tHaze\t\t0\thaze_smg_burst\tsounds/weapons/haze/haze_smg_burst.vsnd\t\n"
                << "302\tWeapons\tabrams\tAbrams\t\t0\tabrams_shotgun_fire\tsounds/weapons/abrams/abrams_shotgun_fire.vsnd\t\n";
        }
        const std::string dir_utf8 = cache_dir.u8string();
        std::snprintf(sb.cache_dir.data(), sb.cache_dir.size(), "%s", dir_utf8.c_str());
    }
    sb.sequence = 12;
    sb.flags = ss::kHeaderActive;
    sb.count = 2;
    sb.selected = 0;
    auto& crate = sb.items[0];
    crate.uid = 101;
    crate.flags = ss::kRowVisible | ss::kRowShadows;
    crate.library_index = ss::kStockPropIndex;
    crate.position[0] = 180.f;
    crate.position[1] = -140.f;
    crate.position[2] = 24.f;
    crate.scale = 1.0f;
    std::snprintf(crate.name, sizeof(crate.name), "Citi Crate 01");
    std::snprintf(crate.model, sizeof(crate.model), "models/props_street/citi_crate_01.vmdl");
    std::snprintf(crate.wire_model, sizeof(crate.wire_model),
                  "models/props_street/citi_crate_01.vmdl_c");
    auto& hero = sb.items[1];
    hero = crate;
    hero.uid = 102;
    hero.flags |= ss::kRowRig;
    hero.position[0] = 260.f;
    hero.position[1] = -30.f;
    hero.position[2] = 0.f;
    hero.angles[1] = 180.f;
    std::snprintf(hero.name, sizeof(hero.name), "Haze");
    std::snprintf(hero.model, sizeof(hero.model), "models/heroes_staging/haze/haze.vmdl");
    std::snprintf(hero.wire_model, sizeof(hero.wire_model),
                  "models/heroes_staging/haze/haze.vmdl_c");
    install_haze_rig(hero);

    // Sample clips & Anim timeline strips.
    {
        auto catalog = std::make_shared<sr::ClipCatalog>();
        catalog->model = hero.model;
        catalog->ready = true;
        sr::ClipRow run{}, melee{};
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
    timeline->duration = 6.0f;
    timeline->loop = true;
    an::Strip run{};
    run.uid = hero.uid;
    run.clip_id = 0x1001;
    run.start = 0.0f;
    run.length = 1.6f;
    an::Strip melee = run;
    melee.clip_id = 0x1002;
    melee.start = 1.45f;
    melee.length = 1.8f;
    melee.loop = false;
    timeline->strips = {run, melee};
    dolly::anim_timeline_stub = timeline;
    sr::anim_clock_stub = {};
    sr::anim_clock_stub.active = true;
    sr::anim_clock_stub.running = false;
    sr::anim_clock_stub.duration = 6.0f;
    sr::anim_clock_stub.loop = true;

    // Sample Live FX filter cues so Stage FX drawer has realistic rows.
    dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(stage_mode));

    // Sample 0.8.24-beta Anim Multi-Bus Audio (Music + Voice + SFX + Face) so Kara
    // can inspect the brand-new timeline audio lanes while polishing timeline UI.
    auto aud = std::make_shared<dolly::EditorAnimAudioConfig>();
    std::memset(aud.get(), 0, sizeof(*aud));
    std::memcpy(aud->magic, "DLYAUD01", 8);
    aud->sequence = 2;
    aud->abi = 1;
    aud->flags = dolly::kAnimAudioHasAudio | dolly::kAnimAudioHasFaceBar |
                 dolly::kAnimAudioIncludeExport;
    aud->duration_s = 6.0f;
    aud->bpm = 120.0f;
    aud->peak_count = 180;
    aud->face_peak_count = 90;
    std::snprintf(aud->name, sizeof(aud->name), "midtown_score.wav");
    // Deterministic pseudo-random organic audio peak generator (real beat/speech/SFX texture
    // instead of smooth sine lobes).
    auto hash01 = [](unsigned n) -> float {
        n = (n ^ 61u) ^ (n >> 16);
        n *= 9u;
        n = n ^ (n >> 4);
        n *= 0x27d4eb2du;
        n = n ^ (n >> 15);
        return float(n & 0xFFFFu) / 65535.0f;
    };
    for (std::uint16_t i = 0; i < aud->peak_count; ++i) {
        const float t_s = (float(i) / float(aud->peak_count)) * aud->duration_s;
        const float beat_phase = std::fmod(t_s * 2.0f, 1.0f); // 120 BPM
        const float kick = std::exp(-beat_phase * 7.5f) * 0.55f;
        const float snare_phase = std::fmod(t_s * 1.0f + 0.5f, 1.0f);
        const float snare = std::exp(-snare_phase * 11.0f) * 0.45f;
        const float body = 0.24f + 0.34f * hash01(i * 17u + 3u) + 0.16f * hash01(i * 31u + 9u);
        const float phrase = 0.72f + 0.28f * std::sin(t_s * 1.15f);
        const float v = std::clamp((body + kick + snare) * phrase, 0.08f, 0.96f);
        aud->peaks[i] = std::uint8_t(v * 250.f);
    }
    // Speech-aligned Face jaw envelope directly under Voice clip (0.85 s .. 2.75 s).
    for (std::uint16_t i = 0; i < aud->face_peak_count; ++i) {
        const float t_s = (float(i) / float(aud->face_peak_count)) * aud->duration_s;
        float v = 0.03f;
        if (t_s >= 0.88f && t_s <= 2.68f) {
            const float u = (t_s - 0.88f) / 1.80f;
            // 4 spoken syllable bursts ("Stay | in the | sha- | dows")
            const float syl = std::max({
                std::exp(-std::pow((u - 0.14f) / 0.09f, 2.0f)) * 0.90f,
                std::exp(-std::pow((u - 0.38f) / 0.10f, 2.0f)) * 0.72f,
                std::exp(-std::pow((u - 0.64f) / 0.11f, 2.0f)) * 0.95f,
                std::exp(-std::pow((u - 0.86f) / 0.09f, 2.0f)) * 0.68f,
            });
            v = std::clamp(syl * (0.75f + 0.25f * hash01(i * 13u + 5u)), 0.04f, 0.95f);
        }
        aud->face_peaks[i] = std::uint8_t(v * 235.f);
    }
    dolly::anim_audio_stub = aud;

    auto bus = std::make_shared<dolly::EditorAnimBusConfig>();
    std::memset(bus.get(), 0, sizeof(*bus));
    std::memcpy(bus->magic, "DLYBUS01", 8);
    bus->sequence = 2;
    bus->abi = 1;
    bus->flags = dolly::kAnimBusAutoDuck | dolly::kAnimBusExportStems;
    bus->duck_amount_db = -8.0f;
    bus->clip_count = 2;
    auto& voice = bus->clips[0];
    voice.bus = 0; // Voice
    voice.clip_id = 1;
    voice.start_s = 0.85f;
    voice.duration_s = 1.9f;
    std::snprintf(voice.label, sizeof(voice.label), "Haze: Stay in the shadows");
    for (std::size_t i = 0; i < dolly::kAnimBusPeaks; ++i) {
        const float u = float(i) / float(dolly::kAnimBusPeaks - 1);
        const float syl = std::max({
            std::exp(-std::pow((u - 0.14f) / 0.09f, 2.0f)) * 0.95f,
            std::exp(-std::pow((u - 0.38f) / 0.10f, 2.0f)) * 0.78f,
            std::exp(-std::pow((u - 0.64f) / 0.11f, 2.0f)) * 0.98f,
            std::exp(-std::pow((u - 0.86f) / 0.09f, 2.0f)) * 0.72f,
        });
        const float tex = 0.45f + 0.55f * hash01(unsigned(i) * 23u + 7u);
        const float v = std::clamp(0.06f + syl * tex, 0.05f, 0.96f);
        voice.peaks[i] = std::uint8_t(v * 245.f);
    }
    auto& sfx = bus->clips[1];
    sfx.bus = 1; // SFX
    sfx.clip_id = 2;
    sfx.start_s = 1.55f;
    sfx.duration_s = 0.95f;
    std::snprintf(sfx.label, sizeof(sfx.label), "smoke_bomb_cast");
    for (std::size_t i = 0; i < dolly::kAnimBusPeaks; ++i) {
        const float u = float(i) / float(dolly::kAnimBusPeaks - 1);
        // Pop impact + dense smoke burst + airy swoosh tail (stays textured across the clip)
        const float pop = std::exp(-std::pow((u - 0.06f) / 0.06f, 2.0f)) * 0.95f;
        const float burst = std::exp(-std::pow((u - 0.36f) / 0.24f, 2.0f)) * 0.72f;
        const float hiss = (1.0f - u * 0.75f) * (0.28f + 0.48f * hash01(unsigned(i) * 41u + 11u));
        const float v = std::clamp(std::max(pop, burst * (0.6f + 0.4f * hash01(unsigned(i) * 19u)) + hiss * 0.5f),
                                   0.10f, 0.96f);
        sfx.peaks[i] = std::uint8_t(v * 245.f);
    }
    dolly::anim_bus_stub = bus;
}

static int kara_overlay_preview_window() {
    using namespace preview_app;
    SetProcessDPIAware();

    // Persist Kara's preview layout beside the exe so she can test restarts.
    wchar_t exe_path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    std::filesystem::path ini_path = std::filesystem::path(exe_path).parent_path() / L"preview-layout.ini";
    SetEnvironmentVariableW(L"DOLLY_UI_LAYOUT_FILE", ini_path.c_str());

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = preview_wndproc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = L"DollyOverlayPreviewClass";
    RegisterClassExW(&wc);

    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int avail_w = std::max(1024, int(work.right - work.left) - 40);
    const int avail_h = std::max(640, int(work.bottom - work.top) - 40);
    const int win_w = std::min(1680, avail_w);
    const int win_h = std::min(945, avail_h);

    HWND hwnd = CreateWindowW(
        wc.lpszClassName,
        L"Deadlock Dolly - Overlay Preview (Stage/Camera: switch layout | F2: Replay/Stage data | F3: Studio | F4: Reduced Motion | F5: Reset Layout)",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, win_w, win_h, nullptr, nullptr,
        wc.hInstance, nullptr);
    if (!hwnd)
        return 1;

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL fl{};
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd, &g_swap,
        &g_dev, &fl, &g_ctx);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
                                           D3D11_SDK_VERSION, &sd, &g_swap, &g_dev, &fl, &g_ctx);
    }
    if (FAILED(hr)) {
        DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }
    create_rtv();
    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    dolly::OverlayPanel panel;
    panel.set_studio_layout(false);
    panel.style_panel();
    panel.initialize_layout();
    panel.load_panel_fonts(1.0f);
    io.Fonts->Build();

    ImTextureID background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(g_dev));
    bool sample_stage = false;
    bool reduced_motion = false;
    populate_kara_sample_data(sample_stage);

    MSG msg{};
    bool running = true;
    while (running) {
        while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT)
                running = false;
        }
        if (!running)
            break;

        if (g_resize_w != 0 && g_resize_h != 0) {
            cleanup_rtv();
            g_swap->ResizeBuffers(0, g_resize_w, g_resize_h, DXGI_FORMAT_UNKNOWN, 0);
            g_resize_w = g_resize_h = 0;
            create_rtv();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        // Preview-only convenience hotkeys (no extra UI chrome added to Kara's overlay).
        if (!io.WantTextInput) {
            if (ImGui::IsKeyPressed(ImGuiKey_F2)) {
                sample_stage = !sample_stage;
                populate_kara_sample_data(sample_stage);
                panel.set_rail_mode(sample_stage ? 1 : 0, true);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_F3)) {
                panel.set_studio_layout(!panel.studio_layout_active(snapshot));
            }
            if (ImGui::IsKeyPressed(ImGuiKey_F4)) {
                reduced_motion = !reduced_motion;
                const char* ini = reduced_motion ? "[DollyUI][Preferences]\nReducedMotion=1\n"
                                                 : "[DollyUI][Preferences]\nReducedMotion=0\n";
                ImGui::LoadIniSettingsFromMemory(ini);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_F5)) {
                ImGui::LoadIniSettingsFromMemory(
                    "[DollyUI][RailLayout]\n"
                    "ReplayLeft=0,1,2,3,5\n"
                    "ReplayRight=12,9,4\n"
                    "StageLeft=6,10,11,8,7\n"
                    "StageRight=13,9,4\n");
                ImGui::MarkIniSettingsDirty();
                panel.flush_layout(true);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Escape))
                panel.escape_rail_drawers();
        }

        // Subtle atmospheric stage backdrop so #0f1012 cards and borders read cleanly.
        {
            auto* bg = ImGui::GetBackgroundDrawList();
            const ImVec2 sz = io.DisplaySize;
            bg->AddRectFilledMultiColor(ImVec2(0, 0), sz, IM_COL32(20, 24, 32, 255),
                                        IM_COL32(24, 26, 36, 255), IM_COL32(14, 16, 22, 255),
                                        IM_COL32(16, 18, 25, 255));
            const float step = 48.0f * dolly::rail_layout_scale(sz);
            for (float x = step; x < sz.x; x += step)
                bg->AddLine(ImVec2(x, 0), ImVec2(x, sz.y), IM_COL32(255, 255, 255, 8));
            for (float y = step; y < sz.y; y += step)
                bg->AddLine(ImVec2(0, y), ImVec2(sz.x, y), IM_COL32(255, 255, 255, 8));
        }

        panel.draw_sandbox_scene(snapshot);
        panel.draw_rail(snapshot, background);
        panel.flush_layout(false);

        ImGui::Render();
        const float clear[] = {0.07f, 0.08f, 0.11f, 1.0f};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0);
    }

    panel.flush_layout(true);
    if (background)
        reinterpret_cast<ID3D11ShaderResourceView*>(background)->Release();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext(ctx);
    cleanup_rtv();
    if (g_swap)
        g_swap->Release();
    if (g_ctx)
        g_ctx->Release();
    if (g_dev)
        g_dev->Release();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}
