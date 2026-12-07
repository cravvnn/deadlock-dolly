#pragma once
#include "imgui.h"
struct ID3D11Device;
struct ID3D11ShaderResourceView;
namespace dolly {
ImFont* load_rail_font(float size, bool heading = false);
ImFont* load_rail_medium(float size);
ImFont* load_rail_title(float size);
ID3D11ShaderResourceView* load_rail_background(ID3D11Device* device) noexcept;
// Kara's help card art: the Deadlock compass wheel (watermark emblem) and the dark
// navy diagonal halftone backdrop. Null when the device or resource is missing.
ID3D11ShaderResourceView* load_help_card_emblem(ID3D11Device* device) noexcept;
ID3D11ShaderResourceView* load_help_card_backdrop(ID3D11Device* device) noexcept;
}
