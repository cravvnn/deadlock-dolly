#pragma once

#include <cstddef>
#include <string>

namespace dolly {
constexpr std::size_t kUiLayoutMaxFileBytes = 1024 * 1024;

bool load_ui_layout(const std::wstring& path, std::string& payload,
                    bool* recovered = nullptr);

bool save_ui_layout(const std::wstring& path, const std::string& payload);
}
