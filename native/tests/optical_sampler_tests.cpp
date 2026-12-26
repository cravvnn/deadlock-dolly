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

    // 6. Verify Deadlock Source 2 exact camera-relative PerViewConstantBuffer_t layout:
    //    slot0 = transpose(P * V_rot^T) (camera-relative!), slot64 = transpose(inv(P * V^T)),
    //    non-zero camera position & rotation matching live Build 6960 capture.
    unsigned char s2_cbv[640]{};
    const double cam_pos[3] = {-1241.03125, -6501.90625, 1707.25};
    const double V_s2[16] = {
        0.999985, 0.001552, -0.005229, 0.0,
        -0.005454, 0.284534, -0.958650, 0.0,
        0.0, 0.958665, 0.284538, 0.0,
        1205.550659, 215.259460, -6725.321289, 1.0,
    };
    const double V_rot[16] = {
        V_s2[0], V_s2[1], V_s2[2], 0.0,
        V_s2[4], V_s2[5], V_s2[6], 0.0,
        V_s2[8], V_s2[9], V_s2[10], 0.0,
        0.0, 0.0, 0.0, 1.0,
    };
    const double P_s2[16] = {
        0.75, 0.0, 0.0, 0.0,
        0.0, 1.333334, 0.0, 0.0,
        0.0, 0.0, 0.0, 7.0,
        0.0, 0.0, -1.0, 0.0,
    };
    // Build column-major slot0 = transpose(P_s2 * V_rot^T)
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double s = 0.0;
            for (int k = 0; k < 4; ++k)
                s += P_s2[r * 4 + k] * V_rot[c * 4 + k];
            store_f(s2_cbv, (c * 4 + r) * 4u, static_cast<float>(s));
        }
    }
    for (int i = 0; i < 16; ++i) {
        store_f(s2_cbv, 128u + i * 4u, static_cast<float>(V_s2[i]));
        store_f(s2_cbv, 192u + i * 4u, static_cast<float>(P_s2[i]));
    }
    store_f(s2_cbv, 328, 1280.0f);
    store_f(s2_cbv, 332, 720.0f);
    store_f(s2_cbv, 336, 1.0f / 1280.0f);
    store_f(s2_cbv, 340, 1.0f / 720.0f);
    store_f(s2_cbv, 416, static_cast<float>(cam_pos[0]));
    store_f(s2_cbv, 420, static_cast<float>(cam_pos[1]));
    store_f(s2_cbv, 424, static_cast<float>(cam_pos[2]));

    // 6a. Tiled 3x3 top-left tile (S=3, O=(+2, -2)): world point at (-2/3, +2/3) NDC in original
    //     view must project to (0, 0) NDC through patched camera-relative slot0!
    optical_still_wire::Config s2_tile{};
    s2_tile.mode = optical_still_wire::kModeTiledStill;
    s2_tile.flags = optical_still_wire::kFlagActive | optical_still_wire::kFlagTiled |
                    optical_still_wire::kFlagPreserveShear;
    s2_tile.proj_scale[0] = 3.0f;
    s2_tile.proj_scale[1] = 3.0f;
    s2_tile.proj_offset[0] = 2.0f;
    s2_tile.proj_offset[1] = -2.0f;
    publish_config(s2_tile);
    unsigned char s2_tiled_cbv[640]{};
    std::memcpy(s2_tiled_cbv, s2_cbv, sizeof(s2_cbv));
    if (!patch_per_view_cbv(s2_tiled_cbv, sizeof(s2_tiled_cbv), active_frame_params()))
        return fail("patch_per_view_cbv rejected Source 2 camera-relative CBV");
    // Construct view-space point at (-2/3, +2/3) NDC, depth d=100 -> x_v=(-2/3)*100/0.75, y_v=(+2/3)*100/1.333334, z_v=-100
    const double d = 100.0;
    const double p_view[3] = {(-2.0 / 3.0) * d / P_s2[0], (+2.0 / 3.0) * d / P_s2[5], -d};
    double p_rel[3]{};
    for (int i = 0; i < 3; ++i)
        p_rel[i] = V_rot[i * 4 + 0] * p_view[0] + V_rot[i * 4 + 1] * p_view[1] +
                   V_rot[i * 4 + 2] * p_view[2];
    // HLSL: clip = mul(float4(p_rel, 1), slot0_cm)
    double clip[4]{};
    for (int col = 0; col < 4; ++col) {
        clip[col] = p_rel[0] * load_f(s2_tiled_cbv, (0 * 4 + col) * 4u) +
                    p_rel[1] * load_f(s2_tiled_cbv, (1 * 4 + col) * 4u) +
                    p_rel[2] * load_f(s2_tiled_cbv, (2 * 4 + col) * 4u) +
                    1.0 * load_f(s2_tiled_cbv, (3 * 4 + col) * 4u);
    }
    if (std::abs(clip[0] / clip[3]) > 1e-4 || std::abs(clip[1] / clip[3]) > 1e-4)
        return fail("Source 2 camera-relative tiled projection did not center tile point at (0,0)");

    // 6b. True-lens optical DOF focal plane lock: even with mismatched nominal FOV (90 vs 106.26),
    //     live P[0][0] shear keeps point at z_v = -focus stationary to < 1e-4 NDC!
    optical_still_wire::Config s2_opt{};
    s2_opt.mode = optical_still_wire::kModeStillOpticalHdr;
    s2_opt.flags = optical_still_wire::kFlagActive | optical_still_wire::kFlagOpticalDof |
                   optical_still_wire::kFlagPreserveShear;
    s2_opt.optical_samples = 16;
    s2_opt.sharp_index = 8;
    s2_opt.use_manual_uv = true;
    s2_opt.manual_aperture_uv[0] = 1.0f;
    s2_opt.manual_aperture_uv[1] = 0.5f;
    s2_opt.aperture_fstop = 1.4f;
    s2_opt.focal_length_mm = 85.0f;
    s2_opt.focus_distance = 120.0f;
    publish_config(s2_opt);
    const ActiveFrameParams opt_p = active_frame_params();
    unsigned char s2_opt_cbv[640]{};
    std::memcpy(s2_opt_cbv, s2_cbv, sizeof(s2_cbv));
    if (!patch_per_view_cbv(s2_opt_cbv, sizeof(s2_opt_cbv), opt_p))
        return fail("patch_per_view_cbv rejected Source 2 optical DOF CBV");
    // Shifted view-space position of focal-plane point straight ahead: [-dx, -dy, -focus]
    const double fp_view[3] = {-double(opt_p.origin_right_shift), -double(opt_p.origin_up_shift),
                               -double(opt_p.focus_distance)};
    double fp_rel[3]{};
    for (int i = 0; i < 3; ++i)
        fp_rel[i] = V_rot[i * 4 + 0] * fp_view[0] + V_rot[i * 4 + 1] * fp_view[1] +
                    V_rot[i * 4 + 2] * fp_view[2];
    double fp_clip[4]{};
    for (int col = 0; col < 4; ++col) {
        fp_clip[col] = fp_rel[0] * load_f(s2_opt_cbv, (0 * 4 + col) * 4u) +
                       fp_rel[1] * load_f(s2_opt_cbv, (1 * 4 + col) * 4u) +
                       fp_rel[2] * load_f(s2_opt_cbv, (2 * 4 + col) * 4u) +
                       1.0 * load_f(s2_opt_cbv, (3 * 4 + col) * 4u);
    }
    if (std::abs(fp_clip[0] / fp_clip[3]) > 1e-4 || std::abs(fp_clip[1] / fp_clip[3]) > 1e-4)
        return fail("Source 2 optical DOF focal plane drifted under live P[0][0] shear");

    // 6c. Fail-closed: corrupt slot0 -> patch_per_view_cbv MUST return false and NOT touch P!
    unsigned char bad_cbv[640]{};
    std::memcpy(bad_cbv, s2_cbv, sizeof(s2_cbv));
    store_f(bad_cbv, 0u, 99.0f);
    if (patch_per_view_cbv(bad_cbv, sizeof(bad_cbv), opt_p))
        return fail("patch_per_view_cbv accepted corrupted slot0 instead of failing closed");
    if (std::abs(load_f(bad_cbv, 192u) - 0.75f) > 1e-6f)
        return fail("patch_per_view_cbv mutated P after rejecting slot0");
    clear_config();

    std::cout << "optical_sampler_tests OK\n";
    return 0;
}
