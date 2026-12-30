#include "dolly_overlay_panel.hpp"
#include "dolly_overlay.hpp"
#include "dolly_rail_design.hpp"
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
    if (std::sscanf(line, "ReducedMotion=%d", &value) == 1) {
        panel.reduced_motion_ = value != 0;
        panel.layout_loaded_from_ini_ = true;
    }
    if (std::sscanf(line, "SectionSchema=%d", &value) == 1 && value > 0) {
        panel.section_layout_schema_ = value;
        panel.layout_loaded_from_ini_ = true;
    }
    if (std::sscanf(line, "MainTab=%d", &value) == 1 && value >= 0 && value < 5) panel.lite_page_ = value;
    if (std::sscanf(line, "CurveGroup=%d", &value) == 1 && value >= 0 && value < 4) panel.curve_group_ = value;
    if (std::sscanf(line, "StageMapEventsPaused=%d", &value) == 1 && (value == 0 || value == 1))
        panel.stage_map_events_paused_ = value != 0;
    if (std::sscanf(line, "CurveCompare=%d", &value) == 1 && (value == 0 || value == 1)) panel.curve_compare_ = value != 0;
    if (std::sscanf(line, "CurveLanes=%d", &value) == 1 && value > 0 && value < 8) panel.curve_lanes_ = unsigned(value);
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
            panel.layout_loaded_from_ini_ = true;
        }
    } else if (std::strncmp(line, "ReplayRight=", 12) == 0) {
        std::vector<unsigned> tmp;
        if (parse_list(line + 12, tmp)) {
            panel.layout_loaded_from_ini_ = true;
            auto insert_weather_after_look = [](std::vector<unsigned>& left,
                                                std::vector<unsigned>& right) {
                auto add_after = [](std::vector<unsigned>& vec) -> bool {
                    auto it = std::find(vec.begin(), vec.end(), OverlayPanel::kRailTabLook);
                    if (it != vec.end()) {
                        vec.insert(it + 1, OverlayPanel::kRailTabWeather);
                        return true;
                    }
                    return false;
                };
                if (!add_after(left) && !add_after(right))
                    left.push_back(OverlayPanel::kRailTabWeather);
            };
            auto insert_map_after_weather = [](std::vector<unsigned>& left,
                                               std::vector<unsigned>& right) {
                auto add_after = [](std::vector<unsigned>& vec) -> bool {
                    auto it = std::find(vec.begin(), vec.end(), OverlayPanel::kRailTabWeather);
                    if (it != vec.end()) {
                        vec.insert(it + 1, OverlayPanel::kRailTabMap);
                        return true;
                    }
                    return false;
                };
                if (!add_after(left) && !add_after(right))
                    left.push_back(OverlayPanel::kRailTabMap);
            };
            if (valid_partition(panel.rail_replay_left_, tmp, {0, 1, 2, 3, 11, 15, 5, 12, 14, 4})) {
                panel.rail_replay_right_ = std::move(tmp);
            } else if (valid_partition(panel.rail_replay_left_, tmp, {0, 1, 2, 3, 11, 5, 12, 14, 4})) {
                insert_map_after_weather(panel.rail_replay_left_, tmp);
                panel.rail_replay_right_ = std::move(tmp);
            } else if (valid_partition(panel.rail_replay_left_, tmp, {0, 1, 2, 3, 5, 12, 14, 4})) {
                insert_weather_after_look(panel.rail_replay_left_, tmp);
                insert_map_after_weather(panel.rail_replay_left_, tmp);
                panel.rail_replay_right_ = std::move(tmp);
            } else if (valid_partition(panel.rail_replay_left_, tmp, {0, 1, 2, 3, 5, 12, 9, 4})) {
                auto replace_settings = [](std::vector<unsigned>& vec) {
                    for (unsigned& v : vec)
                        if (v == OverlayPanel::kRailTabSettings)
                            v = OverlayPanel::kRailTabViewport;
                };
                replace_settings(panel.rail_replay_left_);
                replace_settings(tmp);
                insert_weather_after_look(panel.rail_replay_left_, tmp);
                insert_map_after_weather(panel.rail_replay_left_, tmp);
                panel.rail_replay_right_ = std::move(tmp);
            } else {
                panel.rail_replay_left_ = {0, 1, 2, 3, 11, 15, 5};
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
            auto insert_map_before_export = [](std::vector<unsigned>& right,
                                               std::vector<unsigned>& left) {
                auto add_before = [](std::vector<unsigned>& vec) -> bool {
                    auto it = std::find(vec.begin(), vec.end(), OverlayPanel::kRailTabExport);
                    if (it != vec.end()) {
                        vec.insert(it, OverlayPanel::kRailTabMap);
                        return true;
                    }
                    return false;
                };
                if (!add_before(right) && !add_before(left))
                    right.push_back(OverlayPanel::kRailTabMap);
            };
            if (valid_partition(panel.rail_stage_left_, tmp, {6, 10, 11, 8, 7, 13, 14, 15, 4})) {
                panel.rail_stage_right_ = std::move(tmp);
            } else if (valid_partition(panel.rail_stage_left_, tmp, {6, 10, 11, 8, 7, 13, 14, 4})) {
                insert_map_before_export(tmp, panel.rail_stage_left_);
                panel.rail_stage_right_ = std::move(tmp);
            } else if (valid_partition(panel.rail_stage_left_, tmp, {6, 10, 11, 8, 7, 13, 9, 4})) {
                auto replace_settings = [](std::vector<unsigned>& vec) {
                    for (unsigned& v : vec)
                        if (v == OverlayPanel::kRailTabSettings)
                            v = OverlayPanel::kRailTabViewport;
                };
                replace_settings(panel.rail_stage_left_);
                replace_settings(tmp);
                insert_map_before_export(tmp, panel.rail_stage_left_);
                panel.rail_stage_right_ = std::move(tmp);
            } else if (valid_partition(panel.rail_stage_left_, tmp, {6, 10, 11, 7, 13, 9, 4})) {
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
                insert_map_before_export(tmp, panel.rail_stage_left_);
                panel.rail_stage_right_ = std::move(tmp);
            } else {
                panel.rail_stage_left_ = {6, 10, 11, 8, 7};
                panel.rail_stage_right_ = {13, 14, 15, 4};
            }
        }
    }
    auto read_section_line = [&](const char* prefix, int mode) -> bool {
        const std::size_t plen = std::strlen(prefix);
        if (std::strncmp(line, prefix, plen) != 0)
            return false;
        const char* rest = line + plen;
        auto ensure_sec = [&]() -> RailDesignState::SectionLayout& {
            if (!panel.rail_design_)
                panel.rail_design_ = std::make_shared<RailDesignState>();
            auto& sec = panel.rail_design_->sections_for(mode);
            sec.ensure_init(panel.section_layout_schema_ < 2);
            panel.layout_loaded_from_ini_ = true;
            return sec;
        };
        if (std::strncmp(rest, "Dock=", 5) == 0) {
            char id[48]{};
            int tab = 0, col = 0, ord = 0;
            if (std::sscanf(rest + 5, "%47[^=]=%d,%d,%d", id, &tab, &col, &ord) == 4 &&
                tab >= 0 && RailDesignState::is_customizable_tab(unsigned(tab), mode) &&
                (col == 0 || col == 1) && ord >= 0 && ord < 64) {
                const int idx = RailDesignState::find_section_by_id(id);
                if (RailDesignState::section_in_mode(idx, mode)) {
                    auto& sec = ensure_sec();
                    const int max_cols = RailDesignState::tab_max_cols(unsigned(tab), mode);
                    sec.dock[idx] = {std::uint8_t(tab), std::uint8_t(std::clamp(col, 0, max_cols - 1)),
                                     ord};
                    sec.dirty_measure = true;
                }
            }
            return true;
        }
        if (std::strncmp(rest, "Float=", 6) == 0) {
            char id[48]{};
            float fx = 0.f, fy = 0.f;
            int fz = 1;
            if (std::sscanf(rest + 6, "%47[^=]=%f,%f,%d", id, &fx, &fy, &fz) >= 3) {
                const int idx = RailDesignState::find_section_by_id(id);
                if (RailDesignState::section_in_mode(idx, mode)) {
                    auto& sec = ensure_sec();
                    auto& f = sec.floated[idx];
                    f.active = true;
                    f.x = fx;
                    f.y = fy;
                    f.z = std::max(1, fz);
                    sec.next_z = std::max(sec.next_z, f.z + 1);
                    sec.dirty_measure = true;
                }
            }
            return true;
        }
        if (std::strncmp(rest, "Collapsed=", 10) == 0) {
            char id[48]{};
            int c = 0;
            if (std::sscanf(rest + 10, "%47[^=]=%d", id, &c) == 2 && (c == 0 || c == 1)) {
                const int idx = RailDesignState::find_section_by_id(id);
                if (RailDesignState::section_in_mode(idx, mode)) {
                    auto& sec = ensure_sec();
                    sec.collapsed[idx] = (c != 0);
                    sec.dirty_measure = true;
                }
            }
            return true;
        }
        if (std::strncmp(rest, "Hidden=", 7) == 0) {
            char id[48]{};
            int h = 0;
            if (std::sscanf(rest + 7, "%47[^=]=%d", id, &h) == 2 && (h == 0 || h == 1)) {
                const int idx = RailDesignState::find_section_by_id(id);
                if (RailDesignState::section_in_mode(idx, mode)) {
                    auto& sec = ensure_sec();
                    sec.hidden[idx] = (h != 0);
                    sec.dirty_measure = true;
                }
            }
            return true;
        }
        return false;
    };
    if (read_section_line("Section", 0)) {
        return;
    }
    if (read_section_line("StageSection", 1)) {
        return;
    }
}
void OverlayPanel::write_layout(ImGuiContext*, ImGuiSettingsHandler* handler, ImGuiTextBuffer* out) {
    const auto& panel = *static_cast<OverlayPanel*>(handler->UserData);
    out->appendf("[DollyUI][Preferences]\nReducedMotion=%d\n", int(panel.reduced_motion_));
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
    if (panel.rail_design_) {
        auto write_section_block = [&](const char* header, const char* prefix, int mode) {
            const auto& sec = panel.rail_design_->sections_for(mode);
            if (!sec.initialized) {
                if (mode == 0) {
                    out->append(header);
                    out->append("SectionSchema=2\n\n");
                }
                return;
            }
            out->append(header);
            if (mode == 0)
                out->append("SectionSchema=2\n");
            for (std::size_t i = 0; i < RailDesignState::kKaraSectionCount; ++i) {
                if (!RailDesignState::section_in_mode(int(i), mode))
                    continue;
                const auto& meta = RailDesignState::kSectionMeta[i];
                const auto h_tab = RailDesignState::home_tab_for(int(i), mode);
                const auto h_col = RailDesignState::home_col_for(int(i), mode);
                const int h_ord = RailDesignState::home_order_for(int(i), mode);
                if (sec.dock[i].tab != h_tab || sec.dock[i].col != h_col ||
                    sec.dock[i].order != h_ord) {
                    out->appendf("%sDock=%s=%u,%u,%d\n", prefix, meta.id, unsigned(sec.dock[i].tab),
                                 unsigned(sec.dock[i].col), sec.dock[i].order);
                }
                if (sec.floated[i].active) {
                    out->appendf("%sFloat=%s=%.1f,%.1f,%d\n", prefix, meta.id, sec.floated[i].x,
                                 sec.floated[i].y, sec.floated[i].z);
                }
                if (sec.collapsed[i] != meta.default_collapsed) {
                    out->appendf("%sCollapsed=%s=%d\n", prefix, meta.id, int(sec.collapsed[i]));
                }
                if (sec.hidden[i]) {
                    out->appendf("%sHidden=%s=1\n", prefix, meta.id);
                }
            }
            out->append("\n");
        };
        write_section_block("[DollyUI][SectionLayout]\n", "Section", 0);
        write_section_block("[DollyUI][StageSectionLayout]\n", "StageSection", 1);
    } else {
        out->append("[DollyUI][SectionLayout]\nSectionSchema=2\n\n");
    }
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
    io.IniFilename = nullptr;
    io.IniSavingRate = .5f;
    io.WantSaveIniSettings = false;
    const std::wstring unsaved_file = std::move(layout_unsaved_file_);
    const std::string unsaved = std::move(layout_unsaved_);
    layout_unsaved_file_.clear();
    layout_unsaved_.clear();
    layout_file_.clear();
    layout_last_saved_.clear();
    layout_save_requested_ = false;
    layout_save_failed_ = false;
    layout_save_backoff_ = RetryBackoff{};
    layout_loaded_from_ini_ = false;
    section_layout_schema_ = 0;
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
    auto finalize_migrated_sections = [&]() {
        if (layout_loaded_from_ini_ && section_layout_schema_ < 2) {
            if (!rail_design_)
                rail_design_ = std::make_shared<RailDesignState>();
            rail_design_->sections.ensure_init(true);
            rail_design_->stage_sections.ensure_init(true);
            section_layout_schema_ = 2;
            layout_save_requested_ = true;
        }
    };
    if (!unsaved.empty() && unsaved_file == layout_file_) {
        ImGui::LoadIniSettingsFromMemory(unsaved.data(), unsaved.size());
        finalize_migrated_sections();
        layout_save_requested_ = true;
        return;
    }
    std::string saved;
    bool recovered = false;
    if (load_ui_layout(layout_file_, saved, &recovered)) {
        ImGui::LoadIniSettingsFromMemory(saved.data(), saved.size());
        finalize_migrated_sections();
        if (!recovered)
            layout_last_saved_ = std::move(saved);
        if (recovered)
            layout_save_requested_ = true;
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
    const double now = ImGui::GetTime();
    if (!force && layout_save_backoff_.waiting(now) && !io.WantSaveIniSettings)
        return false;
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
}
