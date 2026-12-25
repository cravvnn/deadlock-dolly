#pragma once
// DX11 GPU Single-UID Rank-6 Cryptomatte accumulator & resolver.
//
// VRAM budget (allocated lazily only during active Cryptomatte capture, 0 B idle):
//   - id_tex:       R32G32_FLOAT (width x height x 8 B = 8 MB @ 1080p, 32 MB @ 4K)
//   - accum_buf:    RWStructuredBuffer<RankEntry> x6 (48 B/px = 99.5 MB @ 1080p, 398 MB @ 4K)
//   - uid_lut_buf:  StructuredBuffer<uint> (65,536 x 4 B = 256 KB)
//   - out_tex[3]:   R32G32B32A32_FLOAT (3 x 33 MB @ 1080p, resolved sequentially per layer)
//   - staging_tex:  1 reusable R32G32B32A32_FLOAT staging texture (33 MB @ 1080p)

#include "dolly_cryptomatte.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;
struct ID3D11RenderTargetView;
struct ID3D11ShaderResourceView;
struct ID3D11UnorderedAccessView;
struct ID3D11Buffer;
struct ID3D11ComputeShader;
struct ID3D11PixelShader;
struct ID3D11DepthStencilState;
struct ID3D11BlendState;
struct ID3D11DepthStencilView;

namespace dolly::crypto_dx11 {

struct DrawStateGuard {
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11RenderTargetView* prev_rtvs[8]{};
    ID3D11UnorderedAccessView* prev_uavs[8]{};
    unsigned uav_start = 8;
    bool has_om_uav = false;
    ID3D11DepthStencilView* prev_dsv = nullptr;
    ID3D11DepthStencilState* prev_ds = nullptr;
    unsigned prev_stencil_ref = 0;
    ID3D11BlendState* prev_blend = nullptr;
    float prev_blend_factor[4]{};
    unsigned prev_sample_mask = 0xFFFFFFFFu;
    ID3D11PixelShader* prev_ps = nullptr;
    ID3D11Buffer* prev_cb = nullptr;
    unsigned prev_cb_first = 0;
    unsigned prev_cb_count = 0;
    unsigned cb_slot = 0;
    bool has_cb1 = false;
    bool active = false;

    DrawStateGuard() = default;
    ~DrawStateGuard() noexcept { restore(); }
    DrawStateGuard(const DrawStateGuard&) = delete;
    DrawStateGuard& operator=(const DrawStateGuard&) = delete;
    void capture_ps_cb(ID3D11DeviceContext* c, unsigned slot) noexcept;
    void restore() noexcept;
};

class Accumulator {
  public:
    Accumulator() = default;
    ~Accumulator() { release(); }
    Accumulator(const Accumulator&) = delete;
    Accumulator& operator=(const Accumulator&) = delete;

    bool prepare(ID3D11Device* device, std::uint32_t width, std::uint32_t height) noexcept;
    void release() noexcept;

    bool ready() const noexcept { return ready_; }
    std::uint32_t width() const noexcept { return width_; }
    std::uint32_t height() const noexcept { return height_; }
    const char* last_error() const noexcept { return error_; }

    // Clear the per-frame Rank-6 accumulator buffer (sub-sample 0).
    bool begin_frame(ID3D11DeviceContext* ctx) noexcept;

    // Clear the per-sample R32G32_FLOAT ID render target before scene draws.
    bool begin_sample(ID3D11DeviceContext* ctx) noexcept;

    // Bind id_tex + read-only matching DepthStencilState + opaque BlendState +
    // patched alpha-test-preserving PS (or solid fallback) for one re-issued draw.
    bool has_cached_ps(ID3D11PixelShader* original_ps, std::uint64_t ps_tag) const noexcept;
    bool bind_draw(ID3D11Device* device,
                   ID3D11DeviceContext* ctx,
                   std::uint32_t uid,
                   float weight,
                   ID3D11PixelShader* original_ps,
                   const void* ps_bytes,
                   std::size_t ps_size,
                   DrawStateGuard& guard,
                   std::uint64_t ps_tag = 0u) noexcept;

    // Deposit the completed R32G32_FLOAT ID sample into the Rank-6 accumulator.
    bool deposit_sample(ID3D11DeviceContext* ctx, float sample_weight = 1.0f) noexcept;

    // Resolve one Cryptomatte layer (Hero/Object/Material) via uid_to_hash LUT
    // and read back the three RGBA32F rank-pair planes into `out`.
    bool resolve_layer(ID3D11DeviceContext* ctx,
                       crypto::LayerKind kind,
                       const std::vector<std::uint32_t>& uid_to_hash,
                       float total_weight,
                       crypto::LayerFrame& out) noexcept;

    ID3D11RenderTargetView* id_rtv() const noexcept { return id_rtv_; }

  private:
    struct CachedPs {
        ID3D11PixelShader* ps = nullptr;
        std::uint64_t tag = 0;
        unsigned cb_slot = 0;
        bool valid = false;
    };

    bool compile_shaders(ID3D11Device* device) noexcept;
    ID3D11PixelShader* resolve_patched_ps(ID3D11Device* device,
                                          ID3D11PixelShader* original_ps,
                                          const void* ps_bytes,
                                          std::size_t ps_size,
                                          std::uint64_t ps_tag,
                                          unsigned& out_cb_slot) noexcept;
    void set_error(const char* msg) noexcept;

    ID3D11Device* device_ = nullptr;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    bool ready_ = false;
    char error_[192]{};

    ID3D11Texture2D* id_tex_ = nullptr;
    ID3D11RenderTargetView* id_rtv_ = nullptr;
    ID3D11ShaderResourceView* id_srv_ = nullptr;

    ID3D11Buffer* accum_buf_ = nullptr;
    ID3D11UnorderedAccessView* accum_uav_ = nullptr;

    ID3D11Buffer* lut_buf_ = nullptr;
    ID3D11ShaderResourceView* lut_srv_ = nullptr;

    ID3D11Buffer* params_cb_ = nullptr;
    ID3D11Buffer* draw_cb_ = nullptr;

    ID3D11Texture2D* out_tex_[crypto::kRankPairs]{};
    ID3D11UnorderedAccessView* out_uav_[crypto::kRankPairs]{};
    ID3D11Texture2D* staging_tex_ = nullptr;

    ID3D11ComputeShader* clear_cs_ = nullptr;
    ID3D11ComputeShader* deposit_cs_ = nullptr;
    ID3D11ComputeShader* resolve_cs_ = nullptr;
    ID3D11PixelShader* solid_ps_ = nullptr;

    ID3D11BlendState* opaque_blend_ = nullptr;
    ID3D11DepthStencilState* ds_greater_eq_ = nullptr;
    ID3D11DepthStencilState* ds_less_eq_ = nullptr;
    ID3D11DepthStencilState* ds_equal_ = nullptr;
    ID3D11DepthStencilState* ds_disabled_ = nullptr;

    static constexpr std::size_t kPsCacheLimit = 512u;
    std::unordered_map<std::uintptr_t, CachedPs> ps_cache_;
};

}  // namespace dolly::crypto_dx11
