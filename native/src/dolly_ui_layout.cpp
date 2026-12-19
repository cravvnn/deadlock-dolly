// Layout preferences belong to presentation, never to the camera project or IPC.
#include "dolly_overlay_panel.hpp"
#include "dolly_overlay.hpp"
#include "dolly_ui_storage.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <functional>
#include <iterator>
#include <utility>
#include <windows.h>

namespace dolly {
void* OverlayPanel::read_layout_open(ImGuiContext*, ImGuiSettingsHandler* handler, const char*) {
    return handler->UserData;
}
void OverlayPanel::read_layout_line(ImGuiContext*, ImGuiSettingsHandler*, void* entry, const char* line) {
    auto& panel = *static_cast<OverlayPanel*>(entry);
    int value = 0;
    if (std::sscanf(line, "ReducedMotion=%d", &value) == 1) panel.reduced_motion_ = value != 0;
    if (std::sscanf(line, "MainTab=%d", &value) == 1 && value >= 0 && value < 5) panel.lite_page_ = value;
    // The timeline tab is session navigation. Legacy TimelineMode entries must
    // not replace Replay on startup, nor reset a tab during a later INI load.
    if (std::sscanf(line, "CurveGroup=%d", &value) == 1 && value >= 0 && value < 4) panel.curve_group_ = value;
    if (std::sscanf(line, "StageMapEventsPaused=%d", &value) == 1 && (value == 0 || value == 1))
        panel.stage_map_events_paused_ = value != 0;
    if (std::sscanf(line, "CurveCompare=%d", &value) == 1 && (value == 0 || value == 1)) panel.curve_compare_ = value != 0;
    if (std::sscanf(line, "CurveLanes=%d", &value) == 1 && value > 0 && value < 8) panel.curve_lanes_ = unsigned(value);
    // Stage Collab presence and Follow smoothness (local UI only).
    if (std::sscanf(line, "CollabCameras=%d", &value) == 1 && (value == 0 || value == 1))
        panel.collab_show_cameras_ = value != 0;
    if (std::sscanf(line, "CollabTags=%d", &value) == 1 && (value == 0 || value == 1))
        panel.collab_show_tags_ = value != 0;
    if (std::sscanf(line, "CollabLocks=%d", &value) == 1 && (value == 0 || value == 1))
        panel.collab_show_locks_ = value != 0;
    if (std::sscanf(line, "CollabFollowMs=%d", &value) == 1 && value >= 20 && value <= 250)
        set_collab_follow_tau(float(value) / 1000.0f);
    int axes[3]{};
    if (std::sscanf(line, "CurveAxes=%d,%d,%d", &axes[0], &axes[1], &axes[2]) == 3 &&
        axes[0] >= 0 && axes[0] <= 2 && axes[1] >= 3 && axes[1] <= 5 && axes[2] == 6)
        std::copy(std::begin(axes), std::end(axes), panel.curve_axes_);
    // Per-mode Kara rail arrangements (Replay top rail and Stage side edges).
    auto parse_list = [](const char* text, std::vector<unsigned>& out) -> bool {
        std::vector<unsigned> parsed;
        const char* p = text;
        while (*p) {
            while (*p == ' ' || *p == ',')
                ++p;
            if (!*p || *p == '\r' || *p == '\n')
                break;
            char* end = nullptr;
            const long v = std::strtol(p, &end, 10);
            if (end == p || v < 0 || v >= long(OverlayPanel::kRailTabs))
                return false;
            parsed.push_back(unsigned(v));
            p = end;
        }
        out = std::move(parsed);
        return true;
    };
    auto valid_partition = [](const std::vector<unsigned>& a, const std::vector<unsigned>& b,
                              std::initializer_list<unsigned> expected) -> bool {
        if (a.size() + b.size() != expected.size())
            return false;
        unsigned seen[OverlayPanel::kRailTabs]{};
        for (unsigned v : a) {
            if (v >= OverlayPanel::kRailTabs || ++seen[v] > 1)
                return false;
        }
        for (unsigned v : b) {
            if (v >= OverlayPanel::kRailTabs || ++seen[v] > 1)
                return false;
        }
        for (unsigned e : expected) {
            if (seen[e] != 1)
                return false;
        }
        return true;
    };
    if (std::strncmp(line, "ReplayLeft=", 11) == 0) {
        std::vector<unsigned> tmp;
        if (parse_list(line + 11, tmp)) {
            panel.rail_replay_left_ = std::move(tmp);
        }
    } else if (std::strncmp(line, "ReplayRight=", 12) == 0) {
        std::vector<unsigned> tmp;
        if (parse_list(line + 12, tmp)) {
            if (valid_partition(panel.rail_replay_left_, tmp, {0, 1, 2, 3, 5, 12, 14, 4})) {
                panel.rail_replay_right_ = std::move(tmp);
            } else if (valid_partition(panel.rail_replay_left_, tmp, {0, 1, 2, 3, 5, 12, 9, 4})) {
                // Migrate legacy Replay layout: swap Settings (9) -> Camera viewport (14).
                auto replace_settings = [](std::vector<unsigned>& vec) {
                    for (unsigned& v : vec)
                        if (v == OverlayPanel::kRailTabSettings)
                            v = OverlayPanel::kRailTabViewport;
                };
                replace_settings(panel.rail_replay_left_);
                replace_settings(tmp);
                panel.rail_replay_right_ = std::move(tmp);
            } else {
                panel.rail_replay_left_ = {0, 1, 2, 3, 5};
                panel.rail_replay_right_ = {12, 14, 4};
            }
        }
    } else if (std::strncmp(line, "StageLeft=", 10) == 0) {
        std::vector<unsigned> tmp;
        if (parse_list(line + 10, tmp)) {
            panel.rail_stage_left_ = std::move(tmp);
        }
    } else if (std::strncmp(line, "StageRight=", 11) == 0) {
        std::vector<unsigned> tmp;
        if (parse_list(line + 11, tmp)) {
            // Current 8-button Stage layout (supports dragging buttons between edges).
            if (valid_partition(panel.rail_stage_left_, tmp, {6, 10, 11, 8, 7, 13, 14, 4})) {
                panel.rail_stage_right_ = std::move(tmp);
            } else if (valid_partition(panel.rail_stage_left_, tmp, {6, 10, 11, 8, 7, 13, 9, 4})) {
                auto replace_settings = [](std::vector<unsigned>& vec) {
                    for (unsigned& v : vec)
                        if (v == OverlayPanel::kRailTabSettings)
                            v = OverlayPanel::kRailTabViewport;
                };
                replace_settings(panel.rail_stage_left_);
                replace_settings(tmp);
                panel.rail_stage_right_ = std::move(tmp);
            } else if (valid_partition(panel.rail_stage_left_, tmp, {6, 10, 11, 7, 13, 9, 4})) {
                // Migrate legacy 7-button Stage saves by inserting FX (8) after Weather (11)
                // and replacing Settings (9) with Camera viewport (14).
                auto migrate = [](std::vector<unsigned>& vec) -> bool {
                    for (unsigned& v : vec)
                        if (v == OverlayPanel::kRailTabSettings)
                            v = OverlayPanel::kRailTabViewport;
                    auto it = std::find(vec.begin(), vec.end(), OverlayPanel::kRailTabWeather);
                    if (it != vec.end()) {
                        vec.insert(it + 1, OverlayPanel::kRailTabFx);
                        return true;
                    }
                    return false;
                };
                if (!migrate(panel.rail_stage_left_) && !migrate(tmp))
                    panel.rail_stage_left_.push_back(OverlayPanel::kRailTabFx);
                panel.rail_stage_right_ = std::move(tmp);
            } else {
                panel.rail_stage_left_ = {6, 10, 11, 8, 7};
                panel.rail_stage_right_ = {13, 14, 4};
            }
        }
    }
}
void OverlayPanel::write_layout(ImGuiContext*, ImGuiSettingsHandler* handler, ImGuiTextBuffer* out) {
    const auto& panel = *static_cast<OverlayPanel*>(handler->UserData);
    out->appendf("[DollyUI][Preferences]\nReducedMotion=%d\n", int(panel.reduced_motion_));
    // Retain a Replay value for older readers without persisting the last tab.
    out->appendf("MainTab=%d\nTimelineMode=0\nCurveGroup=%d\nCurveCompare=%d\nCurveLanes=%u\nCurveAxes=%d,%d,%d\nStageMapEventsPaused=%d\n\n",
                 panel.lite_page_,
                 panel.curve_group_, int(panel.curve_compare_), panel.curve_lanes_,
                 panel.curve_axes_[0], panel.curve_axes_[1], panel.curve_axes_[2],
                 int(panel.stage_map_events_paused_));
    out->appendf("[DollyUI][Collab]\nCollabCameras=%d\nCollabTags=%d\nCollabLocks=%d\nCollabFollowMs=%d\n\n",
                 int(panel.collab_show_cameras_), int(panel.collab_show_tags_),
                 int(panel.collab_show_locks_),
                 int(std::lround(double(collab_follow_tau()) * 1000.0)));
    auto append_list = [&](const char* key, const std::vector<unsigned>& list) {
        out->appendf("%s=", key);
        for (std::size_t i = 0; i < list.size(); ++i)
            out->appendf("%s%u", i ? "," : "", list[i]);
        out->append("\n");
    };
    out->append("[DollyUI][RailLayout]\n");
    append_list("ReplayLeft", panel.rail_replay_left_);
    append_list("ReplayRight", panel.rail_replay_right_);
    append_list("StageLeft", panel.rail_stage_left_);
    append_list("StageRight", panel.rail_stage_right_);
    out->append("\n");
}
void OverlayPanel::initialize_layout() {
    curve_view_ = false;
    anim_view_ = false;
    lite_campath_timeline_ = false;
    auto& io = ImGui::GetIO();
    ImGuiSettingsHandler handler{};
    handler.TypeName = "DollyUI";
    handler.TypeHash = ImHashStr(handler.TypeName);
    handler.UserData = this;
    handler.ReadOpenFn = read_layout_open;
    handler.ReadLineFn = read_layout_line;
    handler.WriteAllFn = write_layout;
    ImGui::AddSettingsHandler(&handler);
    // Keep user data outside the replaceable portable application folder.
    // ImGui must never perform its own truncate-in-place autosave or shutdown save.
    io.IniFilename = nullptr;
    io.IniSavingRate = .5f;
    io.WantSaveIniSettings = false;
    // A re-created device keeps this session's layout when its last save
    // failed: the copy on disk is older than what the user arranged.
    const std::wstring unsaved_file = std::move(layout_unsaved_file_);
    const std::string unsaved = std::move(layout_unsaved_);
    layout_unsaved_file_.clear();
    layout_unsaved_.clear();
    layout_file_.clear();
    layout_last_saved_.clear();
    layout_save_requested_ = false;
    layout_save_failed_ = false;
    layout_save_backoff_ = RetryBackoff{};
    wchar_t configured[32768]{};
    const auto override_length =
        GetEnvironmentVariableW(L"DOLLY_UI_LAYOUT_FILE", configured, DWORD(std::size(configured)));
    if (override_length) {
        if (override_length >= std::size(configured) || !std::wcscmp(configured, L"none"))
            return;
        layout_file_ = configured;
    } else {
        const auto length =
            GetEnvironmentVariableW(L"LOCALAPPDATA", configured, DWORD(std::size(configured)));
        if (!length || length >= std::size(configured))
            return;
        layout_file_ = configured;
        layout_file_ += L"\\DeadlockDolly";
        if (!CreateDirectoryW(layout_file_.c_str(), nullptr) &&
            GetLastError() != ERROR_ALREADY_EXISTS) {
            layout_file_.clear();
            return;
        }
        layout_file_ += L"\\ui-layout.ini";
    }
    if (!unsaved.empty() && unsaved_file == layout_file_) {
        ImGui::LoadIniSettingsFromMemory(unsaved.data(), unsaved.size());
        layout_save_requested_ = true;
        return;
    }
    std::string saved;
    bool recovered = false;
    if (load_ui_layout(layout_file_, saved, &recovered)) {
        ImGui::LoadIniSettingsFromMemory(saved.data(), saved.size());
        if (!recovered)
            layout_last_saved_ = std::move(saved);
        layout_save_requested_ = recovered;
    }
}
void OverlayPanel::save_layout() {
    ImGui::MarkIniSettingsDirty();
    layout_save_requested_ = true;
}
bool OverlayPanel::flush_layout(bool force) noexcept {
    if (!ImGui::GetCurrentContext() || layout_file_.empty())
        return true;
    auto& context = *ImGui::GetCurrentContext();
    auto& io = ImGui::GetIO();
    if (!layout_save_requested_ && !io.WantSaveIniSettings &&
        !(force && context.SettingsDirtyTimer > 0))
        return true;
    // A failed write backs off (1 s doubling to 60 s) since it runs inside
    // Present. ImGui re-flags a changed layout through WantSaveIniSettings;
    // only a payload that differs from the failed one retries any sooner.
    const double now = ImGui::GetTime();
    if (!force && layout_save_backoff_.waiting(now) && !io.WantSaveIniSettings)
        return false;
    // The last applied window geometry and the custom preferences are now in
    // the same completed frame. A failed write remains pending for retry.
    try {
        std::size_t length = 0;
        const char* memory = ImGui::SaveIniSettingsToMemory(&length);
        std::string saved(memory, length);
        const auto key = std::uint64_t(std::hash<std::string>{}(saved));
        if (!force && layout_save_backoff_.waiting(now) && key == layout_save_backoff_.identity) {
            io.WantSaveIniSettings = false;
            return false;
        }
        layout_save_backoff_.identity = key;
        if (saved != layout_last_saved_ && !save_ui_layout(layout_file_, saved)) {
            layout_save_requested_ = true;
            layout_save_failed_ = true;
            layout_save_backoff_.failed(now);
            layout_unsaved_file_ = layout_file_;
            layout_unsaved_ = std::move(saved);
            return false;
        }
        layout_unsaved_file_.clear();
        layout_unsaved_.clear();
        layout_last_saved_ = std::move(saved);
        layout_save_requested_ = false;
        layout_save_failed_ = false;
        io.WantSaveIniSettings = false;
        layout_save_backoff_.clear();
        return true;
    } catch (...) {
        layout_save_requested_ = true;
        layout_save_failed_ = true;
        layout_save_backoff_.failed(now);
        return false;
    }
}
} // namespace dolly
