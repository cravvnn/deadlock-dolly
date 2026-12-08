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
    if (std::sscanf(line, "CurveGroup=%d", &value) == 1 && value >= 0 && value < 3) panel.curve_group_ = value;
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
