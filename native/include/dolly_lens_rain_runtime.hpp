#pragma once

#include <cstdint>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;

namespace lens_rain {
struct Controls;
}

namespace dolly::lens_rain_runtime {

void poll_editor_block(const unsigned char* memory) noexcept;

void publish_view(double replay_time, bool seeking, const float position[3], const float angles[3],
                  double shot_phase, const float* velocity = nullptr,
                  const float* angular_velocity = nullptr) noexcept;

// Any thread: the shot's Wet ground (0..1) from the lens rain block's ABI 2 extras,
// 0 when unpublished or off. The weather's env pass reads it every frame.
float wet_ground() noexcept;

bool wants_render() noexcept;

void render(ID3D11Device* device, ID3D11DeviceContext* context,
            ID3D11RenderTargetView* target, bool is_pip_capture = false) noexcept;

std::uint32_t settings_generation() noexcept;

bool panel_settings(lens_rain::Controls& out) noexcept;

void release() noexcept;

}
