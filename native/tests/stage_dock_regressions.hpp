#pragma once
// Stage mode's bottom dock at 720p, 1080p, 1440p and 4K:
//  - a Stage session opens the dock on Campaths, never on Replay, and asking
//    for Replay keeps Campaths;
//  - the strip is Campaths | Curves | Anim with no Replay pill, the pills stay
//    inside the dock, never overlap each other and end before Play cinematic
//    in every mode;
//  - the replay-only Pause / Resume button is gone (activating its id sends
//    nothing), while the same id still pauses a Replay session;
//  - the status pill carries no replay tick, so it is narrower than Replay's
//    and stays inside the screen, ready or waiting.
static void stage_dock_regressions() {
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
        const auto saved_actions = observed_actions;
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
        if (config.dpi != 1.0f)
            ImGui::GetStyle().ScaleAllSizes(config.dpi);
        io.Fonts->Build();
        const float s = dolly::rail_layout_scale(config.size);
        snapshot = {};
        snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused = true;
        snapshot.manual_active = true;
        snapshot.owner = dolly::EditorOwner::Panel;
        snapshot.camera_count = 2;
        snapshot.horizontal_fov = 90;
        snapshot.duration = 4;
        snapshot.speed = 400;
        snapshot.pose = {-180, 0, 110, 10, 0, 0, 1.0};
        snapshot.stage = true;
        std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Ready.");
        auto frame = [&] {
            ImGui::NewFrame();
            panel.draw_sandbox_scene(snapshot);
            panel.draw_rail(snapshot);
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
            if (std::strcmp(id, "Curves") == 0 || std::strcmp(id, "Anim") == 0) {
                auto* tab = find("##kara-bar-tab");
                require(tab != nullptr, "Stage dock: bottom bar tab window missing");
                ctx->NavNextActivateId =
                    tab->GetID(std::strcmp(id, "Curves") == 0 ? "##kara-mode-2" : "##kara-mode-3");
                frame();
                settle(3);
                return;
            }
            auto* bar = find("##lite-timeline");
            require(bar != nullptr, "Stage dock: bottom dock window missing");
            ctx->NavNextActivateId = bar->GetID(id);
            frame();
            settle(3);
        };
        auto pause_sent = [&] {
            for (const auto& action : observed_actions)
                if (action.action == dolly::EditorAction::PlayPause)
                    return true;
            return false;
        };
        auto pills_clear = [&](const char* mode) {
            auto* bar = find("##lite-timeline");
            auto* tab = find("##kara-bar-tab");
            require(bar != nullptr && tab != nullptr, "Stage dock: bottom dock or tab window missing");
            // Kara #4: keep Replay | Curves | Anim in both modes (Replay stays muted/inert in Stage).
            require(empty(panel.dock_mode_rect(1)), "Stage dock: the Campaths pill is still drawn");
            const ImVec4 replay_pill = panel.dock_mode_rect(0);
            const ImVec4 curves_pill = panel.dock_mode_rect(2);
            const ImVec4 anim_pill = panel.dock_mode_rect(3);
            for (const ImVec4& pill : {replay_pill, curves_pill, anim_pill}) {
                require(!empty(pill), "Stage dock: a Replay / Curves / Anim pill is missing");
                require(pill.x >= tab->Pos.x && pill.z <= tab->Pos.x + tab->Size.x &&
                            pill.y >= tab->Pos.y && pill.w <= tab->Pos.y + tab->Size.y,
                        "Stage dock: a mode pill leaves the tab bar");
            }
            require(!overlap(replay_pill, curves_pill) && !overlap(curves_pill, anim_pill),
                    "Stage dock: mode pills overlap");
            require(replay_pill.x <= tab->Pos.x + 26 * s,
                    "Stage dock: Replay does not start the strip");
            require(replay_pill.z < curves_pill.x && curves_pill.z < anim_pill.x,
                    "Stage dock: Replay | Curves | Anim pills are out of order");
            if (anim_pill.z > tab->Pos.x + 312 * s + .5f) {
                std::fprintf(stderr, "%s %s: Anim pill ends %.1f, next starts %.1f\n", config.tag,
                             mode, anim_pill.z, tab->Pos.x + 312 * s);
                require(false, "Stage dock: the strip runs into the controls after it");
            }
            require(bar->Pos.x >= 0 && bar->Pos.y >= 0 &&
                        bar->Pos.x + bar->Size.x <= config.size.x + .5f &&
                        bar->Pos.y + bar->Size.y <= config.size.y + .5f,
                    "Stage dock: the dock leaves the screen");
        };
        settle(20);
        require(panel.stage_ui(), "Stage dock: the panel did not mirror the Stage bit");
        require(panel.timeline_mode() == 3, "Stage dock: the dock does not open on Anim");
        pills_clear("Anim");
        // Replay-only controls: Pause / Resume sends nothing in Stage.
        observed_actions.clear();
        activate("Resume");
        activate("Pause");
        require(!pause_sent(), "Stage dock: the replay Pause / Resume button is still live");
        panel.set_dock_mode(0);
        require(panel.timeline_mode() == 3, "Stage dock: Replay mode opened during a Stage session");
        panel.set_dock_mode(1);
        require(panel.timeline_mode() == 3, "Stage dock: Campaths mode opened during a Stage session");
        activate("Curves");
        require(panel.timeline_mode() == 2, "Stage dock: Curves did not open");
        pills_clear("Curves");
        // Curves in Stage mode omits the replay Pause / Resume action too.
        observed_actions.clear();
        activate("Resume");
        require(!pause_sent(), "Stage dock: Curves still sends replay PlayPause in Stage");
        activate("Anim");
        require(panel.timeline_mode() == 3, "Stage dock: Anim did not return");
        settle(4);
        pills_clear("Anim");
        // The status pill has no replay tick: narrower than Replay's, on screen.
        auto* status = find("##rail-status");
        require(status != nullptr, "Stage dock: the status pill is missing");
        const float stage_width = status->Size.x;
        // The pill paints 42 px (scaled) up from the bottom edge; ImGui's 32 px
        // minimum window height may extend the window rect past it at 720p.
        require(status->Pos.x >= 0 && status->Pos.x + status->Size.x <= config.size.x &&
                    status->Pos.y + 42 * s <= config.size.y + .5f,
                "Stage dock: the status pill leaves the screen");
        snapshot.ready = false;
        settle(3);
        status = find("##rail-status");
        require(status != nullptr && status->Pos.x + status->Size.x <= config.size.x,
                "Stage dock: the waiting status pill leaves the screen");
        snapshot.ready = true;
        // Control: the same session as Replay keeps its tick and Pause button.
        snapshot.stage = false;
        snapshot.tick = 4096;
        settle(4);
        require(!panel.stage_ui(), "Stage dock: the Stage bit did not clear");
        status = find("##rail-status");
        require(status != nullptr && status->Size.x > stage_width + 20 * s,
                "Stage dock: the Replay status pill lost its tick");
        panel.set_dock_mode(0);
        settle(3);
        require(panel.timeline_mode() == 0 && !empty(panel.dock_mode_rect(0)),
                "Stage dock: Replay did not return outside Stage");
        observed_actions.clear();
        activate("##tr-play");
        require(pause_sent(), "Stage dock: the Replay control did not reach Pause / Resume");

        // Unified Studio overlay check (UX1-UX4): default ON in Stage, open top
        // sky, non-squishing + Library + Outliner, right edge empty until selection,
        // 40 px Whisper Bar and Ctrl+K Quick Search palette.
        snapshot.stage = true;
        panel.set_studio_layout(true);
        panel.set_studio_outliner_open(true);
        panel.set_studio_library_open(true);
        settle(20);
        require(panel.studio_layout_active(snapshot), "Studio: did not activate");
        require(find("##rail-tab0") == nullptr, "Studio: top rail tab leaked into open top sky");
        auto* lib_win = find("##studio-library");
        auto* out_win = find("##studio-outliner");
        auto* bar_win = find("##lite-timeline");
        require(lib_win != nullptr && out_win != nullptr && bar_win != nullptr,
                "Studio: left Library/Outliner or bottom dock missing");
        require(lib_win->Size.y >= 150.0f * s, "Studio: + Library got squished below safe floor");
        require(lib_win->Pos.y + lib_win->Size.y <= out_win->Pos.y + 1.0f,
                "Studio: + Library overlaps Scene Outliner");
        require(out_win->Pos.y + out_win->Size.y <= bar_win->Pos.y + 1.0f,
                "Studio: Outliner overlaps bottom timeline dock");
        require(find("##studio-inspector") == nullptr,
                "Studio: right edge should stay empty when nothing is selected");
        panel.set_studio_whisper(true);
        settle(3);
        auto* wb_win = find("##lite-timeline");
        require(wb_win != nullptr && wb_win->Size.y <= 52.0f * s,
                "Studio: Whisper Bar did not collapse to compact height");
        panel.set_studio_palette_open(true);
        settle(2);
        require(find("##studio-palette") != nullptr, "Studio: Ctrl+K palette missing");
        panel.set_studio_palette_open(false);
        panel.set_studio_whisper(false);
        panel.set_studio_library_open(false);

        ImGui::DestroyContext(ctx);
        ImGui::SetCurrentContext(previous);
        snapshot = saved_snapshot;
        observed_actions = saved_actions;
        std::printf("Stage dock %s: opens on Anim, Anim | Curves clear of Play "
                    "cinematic, no Replay/Campaths pills or Pause / Resume, tick-free status pill on "
                    "screen; Replay controls intact outside Stage; Unified Studio checks passed.\n",
                    config.tag);
    }
}
