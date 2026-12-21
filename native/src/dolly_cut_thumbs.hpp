#pragma once
#include <cstddef>
#include <cstdint>
#include "imgui.h"

namespace dolly::cut_thumbs {

inline constexpr unsigned kSlots = 16;
inline constexpr unsigned kWidth = 112, kHeight = 64;
inline constexpr int kCaptureDelayFrames = 6;

std::uint64_t key_of(std::uint32_t cam_id, double start) noexcept;
void request(std::uint64_t key, int delay = kCaptureDelayFrames) noexcept;
ImTextureID lookup(std::uint64_t key) noexcept;
bool due(std::uint64_t& key) noexcept;
void* store(std::uint64_t key, void* texture) noexcept;
void take_all(void* (&out)[kSlots]) noexcept;
unsigned cached() noexcept;
bool pending() noexcept;

}
