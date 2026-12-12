#include "dolly_fog_volume.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace dolly::fog {

namespace {

float smoothstep(float edge0, float edge1, float x) noexcept {
    if (edge1 <= edge0)
        return x >= edge1 ? 1.0f : 0.0f;
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

bool ascii_iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

} // namespace

float evaluate_sdf_density(const FogVolume& volume, const float p[3]) noexcept {
    if (!p || volume.active_weight <= 0.001f || volume.density <= 0.0f)
        return 0.0f;
    const float hx = std::max(volume.half_extents[0], 1.0f);
    const float hy = std::max(volume.half_extents[1], 1.0f);
    const float hz = std::max(volume.half_extents[2], 1.0f);
    const float rx = p[0] - volume.center[0];
    const float ry = p[1] - volume.center[1];
    const float rz = p[2] - volume.center[2];

    const float lx = rx * volume.axis_x[0] + ry * volume.axis_x[1] + rz * volume.axis_x[2];
    const float ly = rx * volume.axis_y[0] + ry * volume.axis_y[1] + rz * volume.axis_y[2];
    const float lz = rx * volume.axis_z[0] + ry * volume.axis_z[1] + rz * volume.axis_z[2];

    const float min_ext = std::min(hx, std::min(hy, hz));
    float signed_dist = 0.0f;
    if (volume.shape == Shape::Sphere) {
        const float nx = lx / hx;
        const float ny = ly / hy;
        const float nz = lz / hz;
        signed_dist = (std::sqrt(nx * nx + ny * ny + nz * nz) - 1.0f) * min_ext;
    } else {
        const float qx = std::abs(lx) - hx;
        const float qy = std::abs(ly) - hy;
        const float qz = std::abs(lz) - hz;
        const float ox = std::max(qx, 0.0f);
        const float oy = std::max(qy, 0.0f);
        const float oz = std::max(qz, 0.0f);
        const float out_d = std::sqrt(ox * ox + oy * oy + oz * oz);
        const float in_d = std::min(std::max(qx, std::max(qy, qz)), 0.0f);
        signed_dist = out_d + in_d;
    }

    if (signed_dist >= 0.0f)
        return 0.0f;

    const float feather = std::max(std::clamp(volume.edge_falloff, 0.0f, 1.0f) * min_ext, 1e-3f);
    const float edge_weight = smoothstep(0.0f, feather, -signed_dist);

    const float hf = std::clamp(volume.height_falloff, 0.0f, 1.0f);
    const float h_norm = std::clamp((lz + hz) / (2.0f * hz), 0.0f, 1.0f);
    const float height_weight = hf > 0.0f ? std::exp(-hf * 4.0f * h_norm) : 1.0f;

    return volume.density * volume.active_weight * edge_weight * height_weight;
}

BackendSelection select_backend(std::string_view client_sha256,
                                std::string_view scenesystem_sha256,
                                bool runtime_native_ready,
                                bool force_fallback,
                                const NativeFogVolumeBuildPin* pin) noexcept {
    BackendSelection out{};
    if (force_fallback) {
        out.backend = Backend::Dx11SdfFallback;
        out.reason = "fallback_forced";
        return out;
    }
    if (!pin || client_sha256.empty() || !ascii_iequals(client_sha256, pin->client_sha256)) {
        out.backend = Backend::Dx11SdfFallback;
        out.reason = "build_not_pinned";
        return out;
    }
    if (!scenesystem_sha256.empty() &&
        !ascii_iequals(scenesystem_sha256, pin->scenesystem_sha256)) {
        out.backend = Backend::Dx11SdfFallback;
        out.reason = "build_not_pinned";
        return out;
    }
    out.build = pin->build;
    if (!pin->live_verified) {
        out.backend = Backend::Dx11SdfFallback;
        out.reason = "unverified_build";
        return out;
    }
    if (!runtime_native_ready) {
        out.backend = Backend::Dx11SdfFallback;
        out.reason = "native_unavailable";
        return out;
    }
    out.backend = Backend::NativeEnvVolumetricFog;
    out.reason = "verified_native";
    return out;
}

} // namespace dolly::fog
