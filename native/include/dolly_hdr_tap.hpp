#pragma once
// Pre-tonemap two-point DX11 scene-linear HDR capture (Tap A pre-post, Tap B
// post-TAA pre-tonemap) using public ID3D11DeviceContext vtable hooks only
// (zero game DLL RVA pins). Verified by native/src/HdrTapLifecycle.tla.

#include <cstdint>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11DepthStencilView;

namespace dolly::hdr_tap {

// Lightweight OMSetRenderTargets observer dispatched from hdr_tap's existing
// slots 33/34 MinHook detours (avoids duplicate MinHook on OMSetRenderTargets).
using OmObserver = void (*)(ID3D11DeviceContext* ctx,
                            unsigned num_views,
                            ID3D11RenderTargetView* const* rtvs,
                            ID3D11DepthStencilView* dsv) noexcept;
void set_om_observer(OmObserver observer) noexcept;

enum class TapPoint : std::uint32_t {
    None = 0,
    TapA = 1,  // Pre-post scene-linear RGBA16F (before TAA/upscaling/bloom/tonemap)
    TapB = 2,  // Post-TAA pre-tonemap RGBA16F (before bloom/tonemap)
};

struct ProofStats {
    float max_luminance = 0.0f;
    float fraction_gt_one = 0.0f;
    bool has_non_finite = false;
    bool proven_hdr = false;
};

struct CapturedFrame {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t format = 0;  // DXGI_FORMAT (10 = R16G16B16A16_FLOAT)
    TapPoint tap_point = TapPoint::None;
    ProofStats proof{};
    std::vector<std::uint16_t> rgba16f;  // Tightly packed width * height * 4 binary16 values.
};

struct StatusSnapshot {
    std::uint32_t tap_state = 0;  // dolly::aov::kTapState*
    std::uint32_t tap_width = 0;
    std::uint32_t tap_height = 0;
    std::uint32_t tap_format = 0;
    std::uint32_t tap_point = 0;
    bool proven_hdr = false;
    bool has_non_finite = false;
    bool hooks_installed = false;
    std::uint64_t tap_a_count = 0;
    std::uint64_t tap_b_count = 0;
    std::uint64_t scene_color_draws = 0;
    float max_luminance = 0.0f;
    float fraction_gt_one = 0.0f;
    char message[192]{};
};

// Install public DX11 vtable hooks (PSSetShaderResources, OMSetRenderTargets,
// OMSetRenderTargetsAndUnorderedAccessViews, CSSetShaderResources,
// CSSetUnorderedAccessViews) on the immediate context. Idempotent.
bool install_hooks(ID3D11Device* device, ID3D11DeviceContext* immediate) noexcept;

// Fast-path relaxed atomic check (~1 ns when unarmed).
bool is_armed() noexcept;

// Arming controls: recording session arming vs standalone diagnostic probe.
void set_recording_armed(bool armed) noexcept;
void set_probe_armed(bool armed, std::uint32_t tap_mode = 0, bool require_hdr_proof = true) noexcept;
bool probe_armed() noexcept;
std::uint32_t probe_tap_mode() noexcept;
bool probe_require_hdr_proof() noexcept;

// Called from dolly_depth_hooks_win.cpp (decoupled from gWhiteTarget!) on draw
// and BEFORE ClearRenderTargetView.
void observe_scene_draw(ID3D11DeviceContext* context) noexcept;
void observe_clear_rt(ID3D11DeviceContext* context, ID3D11RenderTargetView* view) noexcept;

// Consume the current frame's captured pre-tonemap HDR tap at Present boundary.
// Always resets per-frame latches. Returns false (fail-closed) if no valid
// pre-tonemap RGBA16F tap occurred or if require_hdr_proof fails.
bool consume_frame(ID3D11Device* device,
                   ID3D11DeviceContext* immediate,
                   std::uint32_t tap_mode,
                   bool require_hdr_proof,
                   CapturedFrame& out) noexcept;

// Release ALL held COM texture references synchronously before ResizeBuffers,
// DeviceRemoved, or shutdown (NoDanglingTextureRef invariant).
void begin_resize() noexcept;
void end_resize() noexcept;
void reset_resources() noexcept;

// Thread-safe snapshot for MediaAovStatus (DLYAOS01).
StatusSnapshot status() noexcept;

// Pure CPU helper exposed for unit testing of half-float HDR radiance proof.
ProofStats analyze_rgba16f_proof(const std::uint16_t* rgba16f,
                                 std::uint32_t width,
                                 std::uint32_t height,
                                 bool session_already_proven) noexcept;

}  // namespace dolly::hdr_tap
