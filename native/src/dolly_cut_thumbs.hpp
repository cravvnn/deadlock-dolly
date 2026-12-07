#pragma once
// Camera cut thumbnails for the Anim dock's expanded Cuts lane.
//
// The dock asks for a thumbnail only when a cut is clicked, jumped to or
// added while the lane is expanded; the DX11 layer fulfils the request a few
// frames later (once the game shows that camera) by copying the backbuffer,
// box-filtering it to 112 x 64 and keeping it as a small immutable texture.
// At most 16 thumbnails live at once (least recently used evicted); nothing
// runs per frame while no request is pending. The cache holds opaque texture
// handles (ID3D11ShaderResourceView* on Windows) that the DX11 layer creates
// and releases on device loss and resize.
#include <cstddef>
#include <cstdint>
#include "imgui.h"

namespace dolly::cut_thumbs {

inline constexpr unsigned kSlots = 16;
inline constexpr unsigned kWidth = 112, kHeight = 64;
inline constexpr int kCaptureDelayFrames = 6;

// A stable key for a cut: its camera and its start (centiseconds).
std::uint64_t key_of(std::uint32_t cam_id, double start) noexcept;
// Overlay (dock): capture the game view as `key`'s thumbnail after `delay`
// frames. A newer request replaces an older pending one.
void request(std::uint64_t key, int delay = kCaptureDelayFrames) noexcept;
// The cached thumbnail of `key` (0 when none); marks it recently used.
ImTextureID lookup(std::uint64_t key) noexcept;
// DX11 layer, once per drawn frame before the overlay paints: true when the
// pending request is due now (its key in `key`; the request is consumed).
bool due(std::uint64_t& key) noexcept;
// Keep `texture` for `key`. Returns the handle the caller must now release
// (the replaced or least recently used one), or null.
void* store(std::uint64_t key, void* texture) noexcept;
// Empty the cache (device loss, resize, teardown): the handles are written to
// `out` (kSlots entries, null where empty) for the caller to release; any
// pending request is dropped.
void take_all(void* (&out)[kSlots]) noexcept;
// How many thumbnails are cached and whether a request is pending (tests).
unsigned cached() noexcept;
bool pending() noexcept;

}  // namespace dolly::cut_thumbs
