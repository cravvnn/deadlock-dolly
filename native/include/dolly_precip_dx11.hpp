#pragma once

#include "dolly_env_render_dx11.hpp"
#include "dolly_wind_fluid_dx11.hpp"

#include <cstdint>
#include <memory>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11ShaderResourceView;
struct ID3D11RenderTargetView;

namespace dolly::env {

enum class PrecipitationKind : uint32_t { None = 0, Snow = 1, Rain = 2, Sand = 3, Ash = 4 };

inline constexpr uint32_t kMaxPrecipitationFlakes = 131072;
inline constexpr uint32_t kPrecipitationLooks = 4;
inline constexpr uint32_t kShippedPrecipitationLook = 3;
inline constexpr uint32_t kMaxPrecipitationFlakesStyled = 262144;

struct PrecipitationParams {
    PrecipitationKind kind = PrecipitationKind::None;
    float rate = 0.0f;
    float size_scale = 1.0f;
    double time = 0.0;
    float wind_xy[2] = {0.0f, 0.0f};
    float height_ceiling = 180.0f;
    float sun_dir[3] = {0.52f, 0.30f, 0.80f};
    float sun_color[3] = {1.05f, 0.92f, 0.72f};
    float ambient_color[3] = {0.32f, 0.34f, 0.42f};
    uint32_t seed = 0x2545F491u;
    uint32_t look = kShippedPrecipitationLook;
    bool high_quality = false;
    float focus_distance = 0.0f;
    float dof_strength = 0.0f;
};

uint32_t precipitation_flake_count(const PrecipitationParams& params) noexcept;

class PrecipitationRendererDX11 {
public:
    PrecipitationRendererDX11();
    ~PrecipitationRendererDX11();
    PrecipitationRendererDX11(const PrecipitationRendererDX11&) = delete;
    PrecipitationRendererDX11& operator=(const PrecipitationRendererDX11&) = delete;

    bool initialize(ID3D11Device* device, std::string* out_error = nullptr);
    void shutdown();

    static void precompile() noexcept;

    bool render(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* scene_depth_srv,
                ID3D11RenderTargetView* out_rtv, const EnvCamera& camera,
                const PrecipitationParams& params, const WindFluidSolverDX11& fluid,
                ID3D11ShaderResourceView* scene_color_srv = nullptr);

    bool ready() const noexcept;

private:
    bool ensure_look(uint32_t look, std::string* out_error);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
