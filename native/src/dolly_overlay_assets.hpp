#pragma once
#include "imgui.h"
#include <filesystem>
struct ID3D11Device;
struct ID3D11ShaderResourceView;
namespace dolly {
ImFont* load_rail_font(float size, bool heading = false, float* exact_px_out = nullptr);
ImFont* load_rail_medium(float size, float* exact_px_out = nullptr);
ImFont* load_rail_title(float size, float* exact_px_out = nullptr);
ID3D11ShaderResourceView* load_rail_background(ID3D11Device* device) noexcept;
// Kara's help card art: the Deadlock compass wheel (watermark emblem) and the dark
// navy diagonal halftone backdrop. Null when the device or resource is missing.
ID3D11ShaderResourceView* load_help_card_emblem(ID3D11Device* device) noexcept;
ID3D11ShaderResourceView* load_help_card_backdrop(ID3D11Device* device) noexcept;
// Kara's shader-loading card art decoded lazily from Deadlock's pak01_dir.vpk:
// Rem's helper icon (familiar_helpers_psd.vtex_c) and hideout chalk doodle
// (chalk_doodle07_psd.vtex_c). Either output stays null if the VPK is absent.
void load_shader_notice_art(ID3D11Device* device, ID3D11ShaderResourceView** icon_out,
                            ID3D11ShaderResourceView** chalk_out,
                            const std::filesystem::path& vpk_override = {}) noexcept;
}
