#include "dolly_exr_writer.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace dolly::exr;

namespace {

int fail(const char* msg) {
    std::cerr << "FAIL: " << msg << "\n";
    return 1;
}

bool near_f(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps;
}

int test_rgba16f_hdr_zip16_and_piz(const fs::path& dir) {
    constexpr std::uint32_t W = 64;
    constexpr std::uint32_t H = 48;
    std::vector<std::uint16_t> rgba(W * H * 4);
    for (std::uint32_t y = 0; y < H; ++y) {
        for (std::uint32_t x = 0; x < W; ++x) {
            const std::size_t idx = (static_cast<std::size_t>(y) * W + x) * 4;
            // Deliberately include >1.0 scene-linear radiance values (HDR highlights).
            const float r = (x == 5 && y == 7) ? 14.5f : (static_cast<float>(x) / 16.0f);
            const float g = (x == 5 && y == 7) ? 2.25f : (static_cast<float>(y) / 16.0f);
            const float b = (x == 5 && y == 7) ? 0.05f : 0.25f;
            const float a = 0.75f;
            rgba[idx + 0] = float_to_half(r);
            rgba[idx + 1] = float_to_half(g);
            rgba[idx + 2] = float_to_half(b);
            rgba[idx + 3] = float_to_half(a);
        }
    }

    const fs::path zip_path = dir / "hdr_zip16.exr";
    const fs::path raw_path = dir / "hdr_none.exr";
    const fs::path piz_path = dir / "hdr_piz.exr";
    std::string err;

    const std::vector<std::pair<std::string, std::string>> str_attrs = {
        {"dollyColorSpace", "lin_rec709"},
        {"dollyTapPoint", "post_taa_pre_tonemap"},
    };
    const std::vector<std::pair<std::string, float>> flt_attrs = {
        {"dollyExposureScale", 1.25f},
    };

    if (!write_rgba16f_exr(zip_path.u8string(), W, H, rgba.data(), W * 8u, true,
                           Compression::Zip, str_attrs, flt_attrs, &err)) {
        std::cerr << err << "\n";
        return fail("write_rgba16f_exr ZIP16 failed");
    }
    if (!write_rgba16f_exr(raw_path.u8string(), W, H, rgba.data(), W * 8u, true,
                           Compression::None, str_attrs, flt_attrs, &err)) {
        std::cerr << err << "\n";
        return fail("write_rgba16f_exr NONE failed");
    }
    if (!write_rgba16f_exr(piz_path.u8string(), W, H, rgba.data(), W * 8u, true,
                           Compression::Piz, str_attrs, flt_attrs, &err)) {
        std::cerr << err << "\n";
        return fail("write_rgba16f_exr PIZ failed");
    }

    if (fs::file_size(zip_path) >= fs::file_size(raw_path)) {
        return fail("ZIP16 file was not smaller than uncompressed EXR");
    }

    for (const auto& path : {zip_path, piz_path}) {
        ReadPart part;
        if (!read_exr_part(path.u8string(), 0, part, &err)) {
            std::cerr << err << "\n";
            return fail("read_exr_part failed");
        }
        if (part.width != W || part.height != H || part.tiled) {
            return fail("unexpected dimensions or tiled flag");
        }
        if (!part.has_chromaticities || !near_f(part.chromaticities.red_x, 0.64f) ||
            !near_f(part.chromaticities.white_x, 0.3127f)) {
            return fail("missing or wrong Rec.709 chromaticities");
        }
        std::string cs;
        float exp_scale = 0.0f;
        if (!part.find_string_attr("dollyColorSpace", cs) || cs != "lin_rec709") {
            return fail("missing dollyColorSpace attribute");
        }
        if (!part.find_float_attr("dollyExposureScale", exp_scale) || !near_f(exp_scale, 1.25f)) {
            return fail("missing dollyExposureScale attribute");
        }
        const auto* ch_r = part.find_channel("R");
        const auto* ch_g = part.find_channel("G");
        const auto* ch_b = part.find_channel("B");
        const auto* ch_a = part.find_channel("A");
        if (!ch_r || !ch_g || !ch_b || !ch_a) {
            return fail("missing RGBA channels");
        }
        const std::size_t p_idx = 7u * W + 5u;
        if (ch_r->half_pixels[p_idx] != float_to_half(14.5f) ||
            ch_g->half_pixels[p_idx] != float_to_half(2.25f) ||
            ch_b->half_pixels[p_idx] != float_to_half(0.05f) ||
            ch_a->half_pixels[p_idx] != float_to_half(0.75f)) {
            return fail("HDR highlight >1.0 did not round-trip bit-exact");
        }
    }
    return 0;
}

int test_multipart_aovs(const fs::path& dir) {
    constexpr std::uint32_t W = 32;
    constexpr std::uint32_t H = 20;
    std::vector<std::uint16_t> beauty(W * H * 4, float_to_half(3.5f));
    std::vector<float> depth(W * H, 420.5f);
    std::vector<std::uint16_t> normals(W * H * 3);
    for (std::size_t i = 0; i < W * H; ++i) {
        normals[i * 3 + 0] = float_to_half(0.0f);
        normals[i * 3 + 1] = float_to_half(-0.5f);
        normals[i * 3 + 2] = float_to_half(0.866f);
    }

    PartSpec p_beauty;
    p_beauty.name = "beauty";
    p_beauty.width = W;
    p_beauty.height = H;
    p_beauty.compression = Compression::Zip;
    const auto* b_bytes = reinterpret_cast<const std::uint8_t*>(beauty.data());
    p_beauty.channels = {
        {"B", PixelType::Half, b_bytes + 4, 8, W * 8u, false},
        {"G", PixelType::Half, b_bytes + 2, 8, W * 8u, false},
        {"R", PixelType::Half, b_bytes + 0, 8, W * 8u, false},
    };
    p_beauty.string_attrs = {{"dollyColorSpace", "lin_rec709"}};

    PartSpec p_depth;
    p_depth.name = "depth";
    p_depth.width = W;
    p_depth.height = H;
    p_depth.compression = Compression::Zip;
    p_depth.write_rec709_chromaticities = false;
    p_depth.channels = {
        {"Z", PixelType::Float, depth.data(), 4, W * 4u, true},
    };

    PartSpec p_normal;
    p_normal.name = "normal";
    p_normal.width = W;
    p_normal.height = H;
    p_normal.compression = Compression::Zip;
    p_normal.write_rec709_chromaticities = false;
    const auto* n_bytes = reinterpret_cast<const std::uint8_t*>(normals.data());
    p_normal.channels = {
        {"X", PixelType::Half, n_bytes + 0, 6, W * 6u, true},
        {"Y", PixelType::Half, n_bytes + 2, 6, W * 6u, true},
        {"Z", PixelType::Half, n_bytes + 4, 6, W * 6u, true},
    };

    const fs::path mp_path = dir / "multipart_aov.exr";
    std::string err;
    if (!write_exr_file(mp_path.u8string(), {p_beauty, p_depth, p_normal}, &err)) {
        std::cerr << err << "\n";
        return fail("multi-part write_exr_file failed");
    }

    int count = 0;
    if (!query_exr_part_count(mp_path.u8string(), count, &err) || count != 3) {
        return fail("expected 3 parts in multi-part EXR");
    }

    ReadPart r0, r1, r2;
    if (!read_exr_part(mp_path.u8string(), 0, r0, &err) ||
        !read_exr_part(mp_path.u8string(), 1, r1, &err) ||
        !read_exr_part(mp_path.u8string(), 2, r2, &err)) {
        std::cerr << err << "\n";
        return fail("failed reading multi-part EXR parts");
    }
    if (r0.name != "beauty" || r1.name != "depth" || r2.name != "normal") {
        return fail("part names mismatch");
    }
    const auto* z = r1.find_channel("Z");
    if (!z || !near_f(z->float_pixels[17], 420.5f)) {
        return fail("depth Z channel mismatch");
    }
    const auto* ny = r2.find_channel("Y");
    if (!ny || ny->half_pixels[11] != float_to_half(-0.5f)) {
        return fail("normal Y channel mismatch");
    }
    return 0;
}

int test_tiled_streaming_exr(const fs::path& dir) {
    // Non-multiple dimensions (130x90 with 64x64 tiles) to verify clipped edge tiles.
    constexpr std::uint32_t W = 130;
    constexpr std::uint32_t H = 90;
    constexpr std::uint32_t TW = 64;
    constexpr std::uint32_t TH = 64;

    const fs::path tiled_path = dir / "tiled_stream.exr";
    TiledExrWriter writer;
    std::string err;
    if (!writer.open(tiled_path.u8string(), W, H, TW, TH, Compression::Zip,
                     {{"B", PixelType::Half, false},
                      {"G", PixelType::Half, false},
                      {"R", PixelType::Half, false}},
                     {{"dollyColorSpace", "lin_rec709"}},
                     {{"dollyExposureScale", 1.0f}},
                     true, &err)) {
        std::cerr << err << "\n";
        return fail("TiledExrWriter::open failed");
    }
    if (writer.tile_count_x() != 3 || writer.tile_count_y() != 2) {
        return fail("unexpected tile counts for 130x90 / 64x64");
    }

    for (std::uint32_t ty = 0; ty < writer.tile_count_y(); ++ty) {
        for (std::uint32_t tx = 0; tx < writer.tile_count_x(); ++tx) {
            const std::uint32_t x0 = tx * TW;
            const std::uint32_t y0 = ty * TH;
            const std::uint32_t cw = std::min(TW, W - x0);
            const std::uint32_t ch = std::min(TH, H - y0);
            std::vector<std::uint16_t> buf(static_cast<std::size_t>(cw) * ch * 3u);
            for (std::uint32_t ly = 0; ly < ch; ++ly) {
                for (std::uint32_t lx = 0; lx < cw; ++lx) {
                    const std::size_t idx = (static_cast<std::size_t>(ly) * cw + lx) * 3;
                    buf[idx + 0] = float_to_half(static_cast<float>(x0 + lx) * 0.25f);
                    buf[idx + 1] = float_to_half(static_cast<float>(y0 + ly) * 0.5f);
                    buf[idx + 2] = float_to_half(8.0f);
                }
            }
            const auto* bytes = reinterpret_cast<const std::uint8_t*>(buf.data());
            const std::size_t stride = static_cast<std::size_t>(cw) * 6u;
            if (!writer.write_tile(tx, ty,
                                   {{"R", PixelType::Half, bytes + 0, 6, stride, false},
                                    {"G", PixelType::Half, bytes + 2, 6, stride, false},
                                    {"B", PixelType::Half, bytes + 4, 6, stride, false}},
                                   &err)) {
                std::cerr << err << "\n";
                return fail("TiledExrWriter::write_tile failed");
            }
        }
    }
    if (!writer.finish(&err)) {
        std::cerr << err << "\n";
        return fail("TiledExrWriter::finish failed");
    }

    ReadPart part;
    if (!read_exr_part(tiled_path.u8string(), 0, part, &err)) {
        std::cerr << err << "\n";
        return fail("read_exr_part tiled failed");
    }
    if (!part.tiled || part.width != W || part.height != H) {
        return fail("tiled metadata mismatch");
    }
    const auto* r = part.find_channel("R");
    const auto* g = part.find_channel("G");
    const auto* b = part.find_channel("B");
    if (!r || !g || !b) return fail("missing tiled RGB channels");
    // Check bottom-right corner inside the clipped (2x26) corner tile.
    const std::size_t corner = (H - 1u) * W + (W - 1u);
    if (r->half_pixels[corner] != float_to_half(static_cast<float>(W - 1u) * 0.25f) ||
        g->half_pixels[corner] != float_to_half(static_cast<float>(H - 1u) * 0.5f) ||
        b->half_pixels[corner] != float_to_half(8.0f)) {
        return fail("clipped corner tile pixel mismatch");
    }
    return 0;
}

int test_fail_closed_invalid_inputs(const fs::path& dir) {
    std::string err;
    if (write_exr_file((dir / "empty.exr").u8string(), {}, &err)) {
        return fail("empty parts should fail");
    }
    if (fs::exists(dir / "empty.exr")) {
        return fail("failed write left file behind");
    }
    return 0;
}

}  // namespace

int main() {
    const fs::path dir = fs::temp_directory_path() / "dolly_exr_multichannel_tests";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    if (test_rgba16f_hdr_zip16_and_piz(dir) != 0) return 1;
    if (test_multipart_aovs(dir) != 0) return 1;
    if (test_tiled_streaming_exr(dir) != 0) return 1;
    if (test_fail_closed_invalid_inputs(dir) != 0) return 1;

    fs::remove_all(dir, ec);
    std::cout << "native_exr_multichannel_tests: OK\n";
    return 0;
}
