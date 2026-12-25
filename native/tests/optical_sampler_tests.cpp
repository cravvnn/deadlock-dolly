#include "dolly_depth.hpp"
#include "dolly_optical_sampler.hpp"

#include <cmath>
#include <cstring>
#include <iostream>

namespace {

int fail(const char* msg) {
    std::cerr << "FAIL: " << msg << "\n";
    return 1;
}

void store_f(unsigned char* p, std::size_t off, float v) {
    std::memcpy(p + off, &v, sizeof(v));
}

float load_f(const unsigned char* p, std::size_t off) {
    float v = 0.0f;
    std::memcpy(&v, p + off, sizeof(v));
    return v;
}

}  // namespace

int main() {
    using namespace optical_sampler;

    // 1. Verify Halton (2, 3) low-discrepancy sub-pixel offsets.
    const float h1 = halton(1, 2);
    const float h2 = halton(2, 2);
    const float h3 = halton(1, 3);
    if (std::abs(h1 - 0.5f) > 1e-6f || std::abs(h2 - 0.25f) > 1e-6f ||
        std::abs(h3 - (1.0f / 3.0f)) > 1e-5f)
        return fail("Halton sequence values incorrect");

    // 2. Verify sharp sub-frame has zero aperture & zero jitter offset.
    optical_still_wire::Config cfg{};
    cfg.mode = optical_still_wire::kModeStillOpticalHdr;
    cfg.flags = optical_still_wire::kFlagActive | optical_still_wire::kFlagOpticalDof |
                optical_still_wire::kFlagSsaaHalton | optical_still_wire::kFlagPreserveShear;
    cfg.optical_samples = 16;
    cfg.ssaa_samples = 4;
    cfg.sharp_index = 8;
    cfg.aperture_fstop = 1.8f;
    cfg.focal_length_mm = 50.0f;
    cfg.focus_distance = 200.0f;
    cfg.blades = 9;
    const Sample3D sharp = evaluate_sample(cfg, 8);
    if (!sharp.is_sharp || sharp.u != 0.0f || sharp.v != 0.0f || sharp.jx != 0.0f ||
        sharp.jy != 0.0f)
        return fail("sharp sub-frame must have zero aperture and jitter offset");

    // 3. Verify non-sharp Owen-Sobol polygon samples remain inside unit disk and non-zero.
    int nonzero = 0;
    for (std::uint32_t k = 0; k < 16; ++k) {
        if (k == 8)
            continue;
        const Sample3D s = evaluate_sample(cfg, k);
        const float r2 = s.u * s.u + s.v * s.v;
        if (r2 > 1.01f)
            return fail("aperture sample outside unit iris");
        if (r2 > 1e-4f)
            ++nonzero;
    }
    if (nonzero < 12)
        return fail("expected well-distributed non-zero aperture samples");

    // 4. Verify tile frustum transform math (2x2 zero-apron tile (0,0) -> S=2, O=+1/-1).
    const FrustumTransform ft = compute_tile_frustum(3840.0f, 2160.0f, 0.0f, 0.0f, 1920.0f,
                                                     1080.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    if (std::abs(ft.scale_x - 2.0f) > 1e-4f || std::abs(ft.scale_y - 2.0f) > 1e-4f ||
        std::abs(ft.offset_x - 1.0f) > 1e-4f || std::abs(ft.offset_y + 1.0f) > 1e-4f)
        return fail("2x2 top-left tile frustum transform mismatch");

    // 5. Verify PerViewConstantBuffer_t shadow patcher updates P, viewProj = mul(P', transpose(V)),
    //    and respects dynamic P[3][2] = -1 sign so focal plane z = F stays stationary to 0.0 px!
    unsigned char cbv[512]{};
    // Identity V (camera at origin looking down -Z, right=+X, up=+Y)
    const float V[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };
    // Reversed-Z right-handed perspective P (fov_x = 90 deg -> tan_x = 1, aspect = 16/9 -> P[0][0]=1, P[1][1]=16/9, P[3][2]=-1)
    const float near_z = 7.0f;
    const float P[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 16.0f / 9.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 0.0f, near_z,
        0.0f, 0.0f, -1.0f, 0.0f,
    };
    for (int i = 0; i < 16; ++i) {
        store_f(cbv, 128u + i * 4u, V[i]);
        store_f(cbv, 192u + i * 4u, P[i]);
        // Original viewProj = mul(P, transpose(V)) == P since V=I.
        store_f(cbv, i * 4u, P[i]);
    }
    // Inverse-z row [0, -1, 1/near, 0] -> checks with P z-row [0, near, -1, 0]
    store_f(cbv, 256, 0.0f);
    store_f(cbv, 260, -1.0f);
    store_f(cbv, 264, 1.0f / near_z);
    store_f(cbv, 268, 0.0f);
    store_f(cbv, 320, 0.0f);
    store_f(cbv, 324, 0.0f);
    store_f(cbv, 328, 1280.0f);
    store_f(cbv, 332, 720.0f);
    store_f(cbv, 336, 1.0f / 1280.0f);
    store_f(cbv, 340, 1.0f / 720.0f);
    store_f(cbv, 368, 0.0f);
    store_f(cbv, 372, 1.0f);
    store_f(cbv, 376, near_z);
    store_f(cbv, 380, INFINITY);
    store_f(cbv, 432, 0.0f);
    store_f(cbv, 436, 1.0f);
    store_f(cbv, 440, 0.0f);
    store_f(cbv, 448, 0.0f);
    store_f(cbv, 452, 0.0f);
    store_f(cbv, 456, -1.0f);

    // Build tiled frame params (2x2 top-left tile: S=2, O=(+1, -1))
    optical_still_wire::Config tile_cfg{};
    tile_cfg.mode = optical_still_wire::kModeTiledStill;
    tile_cfg.flags = optical_still_wire::kFlagActive | optical_still_wire::kFlagTiled |
                     optical_still_wire::kFlagPreserveShear;
    tile_cfg.proj_scale[0] = ft.scale_x;
    tile_cfg.proj_scale[1] = ft.scale_y;
    tile_cfg.proj_offset[0] = ft.offset_x;
    tile_cfg.proj_offset[1] = ft.offset_y;
    tile_cfg.full_size_px[0] = 3840.0f;
    tile_cfg.full_size_px[1] = 2160.0f;

    publish_config(tile_cfg);
    const ActiveFrameParams params = active_frame_params();
    if (!patch_per_view_cbv(cbv, sizeof(cbv), params))
        return fail("patch_per_view_cbv rejected valid PerViewConstantBuffer_t");

    // Verify P'[0][0]=2, P'[0][2]=-1 (because p32=-1, ox=+1 -> p32*ox=-1), viewProj updated too!
    if (std::abs(load_f(cbv, 192) - 2.0f) > 1e-4f ||
        std::abs(load_f(cbv, 200) + 1.0f) > 1e-4f ||
        std::abs(load_f(cbv, 0) - 2.0f) > 1e-4f ||
        std::abs(load_f(cbv, 8) + 1.0f) > 1e-4f)
        return fail("patched P' / viewProj values incorrect");

    // Verify dolly::depth::read_per_view_projection accepts sheared CBV when off_axis_shear_active!
    dolly::depth::Projection proj{};
    if (!dolly::depth::read_per_view_projection(cbv, sizeof(cbv), 1280u, 720u, proj))
        return fail("read_per_view_projection rejected tiled CBV while off_axis_shear_active");

    // Clear config -> read_per_view_projection must now reject the large shear again!
    clear_config();
    if (dolly::depth::read_per_view_projection(cbv, sizeof(cbv), 1280u, 720u, proj))
        return fail("read_per_view_projection accepted large shear after clear_config");

    std::cout << "optical_sampler_tests OK\n";
    return 0;
}
