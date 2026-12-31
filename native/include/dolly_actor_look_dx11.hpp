#pragma once
// C8-2: Per-Instance Native Actor Look & In-Game Shader Editor DX11 Pass.
//
// Evaluates Blender-grade stylized & PBR look transformations (Cel NPR +
// silhouette/crease ink outline, Metallic Chrome, Neon Hologram scanlines,
// Matte Clay, Gold Statue, Silhouette, Fresnel Rim, Unlit, and per-hero grade)
// strictly on targeted hero pixels via the live R8_UINT Hero-ID matte, leaving
// all world and non-targeted hero pixels untouched bit-for-bit.

#include "dolly_actor_look_wire.hpp"
#include "dolly_depth_scene.hpp"

#include <cstdint>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11ShaderResourceView;

namespace dolly::actor_look_dx11 {

inline constexpr std::uint32_t kMaxMatteSlots = 64;

// Maps a resolved Hero-ID matte slot (0 = All-Heroes fallback, 1..63 = specific
// R8_UINT matte slot) to its actor look row. Specific slot overrides win over
// slot 0 fallback; slot 0 in the matte texture (world) is never modified.
struct ResolvedSlot {
    std::uint32_t slot = 0;
    actor_look_wire::Row row{};
};

void update_config(const actor_look_wire::Config& config) noexcept;
void clear() noexcept;

bool wants_render() noexcept;
std::uint32_t active_count() noexcept;

// Live runtime pass using player_capture::hero_matte_srv() + slot lookup and
// depth/view calibration from `frame`.
bool render(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target,
            const depth::SceneFrame* frame, float time_seconds = 0.0f) noexcept;

// Direct test/offline entry point accepting explicit SRVs, matrices, and
// pre-resolved hero matte slots (for DX11 WARP CTests).
bool render_explicit(ID3D11Device* device, ID3D11DeviceContext* ctx,
                     ID3D11RenderTargetView* target, ID3D11ShaderResourceView* hero_matte_srv,
                     ID3D11ShaderResourceView* depth_srv, std::uint32_t width,
                     std::uint32_t height, const float inv_view_proj[16], const float cam_pos[3],
                     const ResolvedSlot* slots, std::uint32_t slot_count,
                     float time_seconds = 0.0f) noexcept;

void release_gpu() noexcept;

}  // namespace dolly::actor_look_dx11
