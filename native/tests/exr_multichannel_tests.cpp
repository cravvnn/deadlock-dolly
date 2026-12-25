#include "dolly_exr_writer.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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

int test_parallel_and_odd_sizes_zip16(const fs::path& dir) {
    // Exercise both small non-16-byte-multiple buffers (tail paths in SSE2 ZIP deconstruct)
    // and multi-chunk parallel encoding (>= 4 chunks, 16 lines/chunk -> H >= 80).
    const std::pair<std::uint32_t, std::uint32_t> dims[] = {
        {1, 1}, {3, 5}, {17, 19}, {129, 97}, {513, 145},
    };
    std::string err;
    for (const auto& [W, H] : dims) {
        std::vector<std::uint16_t> rgba(static_cast<std::size_t>(W) * H * 4u);
        for (std::uint32_t y = 0; y < H; ++y) {
            for (std::uint32_t x = 0; x < W; ++x) {
                const std::size_t i = (static_cast<std::size_t>(y) * W + x) * 4u;
                rgba[i + 0] = static_cast<std::uint16_t>((x * 131u + y * 17u) & 0x7BFFu);
                rgba[i + 1] = static_cast<std::uint16_t>((x * 37u + y * 251u) & 0x7BFFu);
                rgba[i + 2] = static_cast<std::uint16_t>((x ^ (y * 13u)) & 0x7BFFu);
                rgba[i + 3] = float_to_half(1.0f);
            }
        }
        const fs::path p = dir / ("odd_" + std::to_string(W) + "x" + std::to_string(H) + ".exr");
        if (!write_rgba16f_exr(p.u8string(), W, H, rgba.data(), W * 8u, true,
                               Compression::Zip, {}, {}, &err)) {
            std::cerr << err << "\n";
            return fail("odd-size ZIP16 write failed");
        }
        ReadPart part;
        if (!read_exr_part(p.u8string(), 0, part, &err)) {
            std::cerr << err << "\n";
            return fail("odd-size ZIP16 read failed");
        }
        const auto* r = part.find_channel("R");
        const auto* g = part.find_channel("G");
        const auto* b = part.find_channel("B");
        const auto* a = part.find_channel("A");
        if (!r || !g || !b || !a) return fail("odd-size ZIP16 missing channels");
        for (std::size_t px = 0; px < static_cast<std::size_t>(W) * H; ++px) {
            if (r->half_pixels[px] != rgba[px * 4u + 0] ||
                g->half_pixels[px] != rgba[px * 4u + 1] ||
                b->half_pixels[px] != rgba[px * 4u + 2] ||
                a->half_pixels[px] != rgba[px * 4u + 3]) {
                return fail("odd-size ZIP16 pixel mismatch");
            }
        }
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

std::uint64_t fnv1a_file(const fs::path& p, std::uint64_t& out_size) {
    std::ifstream f(p, std::ios::binary);
    std::uint64_t h = 14695981039346656037ULL;
    out_size = 0;
    std::vector<char> buf(65536);
    while (f) {
        f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize n = f.gcount();
        if (n <= 0) break;
        out_size += static_cast<std::uint64_t>(n);
        for (std::streamsize i = 0; i < n; ++i) {
            h ^= static_cast<std::uint8_t>(buf[static_cast<std::size_t>(i)]);
            h *= 1099511628211ULL;
        }
    }
    return h;
}

int run_benchmarks(const fs::path& dir) {
    using Clock = std::chrono::steady_clock;
    auto ms_since = [](Clock::time_point t0) {
        return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    };

    constexpr std::uint32_t W4 = 3840;
    constexpr std::uint32_t H4 = 2160;
    const std::size_t npix4 = static_cast<std::size_t>(W4) * H4;
    std::vector<std::uint16_t> rgba4(npix4 * 4);
    std::vector<float> depth4(npix4);
    std::vector<std::uint16_t> norm4(npix4 * 3);
    for (std::uint32_t y = 0; y < H4; ++y) {
        for (std::uint32_t x = 0; x < W4; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * W4 + x;
            const std::uint32_t hash = (x * 73856093u) ^ (y * 19349663u);
            const float noise = static_cast<float>(hash & 0xFFu) / 255.0f * 0.08f;
            const float r = static_cast<float>(x) / 1024.0f + noise + ((x % 127 == 0) ? 9.5f : 0.0f);
            const float g = static_cast<float>(y) / 1024.0f + noise;
            const float b = 0.25f + noise;
            rgba4[i * 4 + 0] = float_to_half(r);
            rgba4[i * 4 + 1] = float_to_half(g);
            rgba4[i * 4 + 2] = float_to_half(b);
            rgba4[i * 4 + 3] = float_to_half(1.0f);
            depth4[i] = 120.0f + static_cast<float>(x) * 0.125f + static_cast<float>(y) * 0.25f;
            norm4[i * 3 + 0] = float_to_half(0.1f + noise);
            norm4[i * 3 + 1] = float_to_half(-0.5f + noise);
            norm4[i * 3 + 2] = float_to_half(0.86f);
        }
    }

    constexpr std::uint32_t W2 = 1920;
    constexpr std::uint32_t H2 = 1080;
    std::vector<std::uint16_t> rgba2(static_cast<std::size_t>(W2) * H2 * 4);
    for (std::uint32_t y = 0; y < H2; ++y) {
        std::memcpy(rgba2.data() + static_cast<std::size_t>(y) * W2 * 4,
                    rgba4.data() + static_cast<std::size_t>(y) * W4 * 4,
                    static_cast<std::size_t>(W2) * 4 * sizeof(std::uint16_t));
    }

    std::string err;
    const std::vector<std::pair<std::string, std::string>> attrs = {{"dollyColorSpace", "lin_rec709"}};

    // 1) 4K single-part RGBA16F ZIP16
    {
        const fs::path p = dir / "bench_4k_zip16.exr";
        if (!write_rgba16f_exr(p.u8string(), W4, H4, rgba4.data(), W4 * 8u, true,
                               Compression::Zip, attrs, {}, &err))
            return fail(err.c_str());
        double times[3]{};
        for (int k = 0; k < 3; ++k) {
            const auto t0 = Clock::now();
            if (!write_rgba16f_exr(p.u8string(), W4, H4, rgba4.data(), W4 * 8u, true,
                                   Compression::Zip, attrs, {}, &err))
                return fail(err.c_str());
            times[k] = ms_since(t0);
        }
        std::uint64_t sz = 0;
        const std::uint64_t h = fnv1a_file(p, sz);
        std::printf("BENCH exr_4k_single_zip16: ms=[%.2f,%.2f,%.2f] bytes=%llu hash=%016llx\n",
                    times[0], times[1], times[2], static_cast<unsigned long long>(sz),
                    static_cast<unsigned long long>(h));
    }

    // 2) 4K 3-part multi-part AOV (beauty + depth + normal) ZIP16
    {
        PartSpec p_beauty;
        p_beauty.name = "beauty";
        p_beauty.width = W4;
        p_beauty.height = H4;
        p_beauty.compression = Compression::Zip;
        const auto* bb = reinterpret_cast<const std::uint8_t*>(rgba4.data());
        p_beauty.channels = {
            {"A", PixelType::Half, bb + 6, 8, W4 * 8u, false},
            {"B", PixelType::Half, bb + 4, 8, W4 * 8u, false},
            {"G", PixelType::Half, bb + 2, 8, W4 * 8u, false},
            {"R", PixelType::Half, bb + 0, 8, W4 * 8u, false},
        };
        PartSpec p_depth;
        p_depth.name = "depth";
        p_depth.width = W4;
        p_depth.height = H4;
        p_depth.compression = Compression::Zip;
        p_depth.write_rec709_chromaticities = false;
        p_depth.channels = {{"Z", PixelType::Float, depth4.data(), 4, W4 * 4u, true}};

        PartSpec p_norm;
        p_norm.name = "normal";
        p_norm.width = W4;
        p_norm.height = H4;
        p_norm.compression = Compression::Zip;
        p_norm.write_rec709_chromaticities = false;
        const auto* nb = reinterpret_cast<const std::uint8_t*>(norm4.data());
        p_norm.channels = {
            {"X", PixelType::Half, nb + 0, 6, W4 * 6u, true},
            {"Y", PixelType::Half, nb + 2, 6, W4 * 6u, true},
            {"Z", PixelType::Half, nb + 4, 6, W4 * 6u, true},
        };

        const fs::path p = dir / "bench_4k_multipart_zip16.exr";
        const std::vector<PartSpec> parts = {p_beauty, p_depth, p_norm};
        if (!write_exr_file(p.u8string(), parts, &err))
            return fail(err.c_str());
        double times[3]{};
        for (int k = 0; k < 3; ++k) {
            const auto t0 = Clock::now();
            if (!write_exr_file(p.u8string(), parts, &err))
                return fail(err.c_str());
            times[k] = ms_since(t0);
        }
        std::uint64_t sz = 0;
        const std::uint64_t h = fnv1a_file(p, sz);
        std::printf("BENCH exr_4k_multipart_3aov_zip16: ms=[%.2f,%.2f,%.2f] bytes=%llu hash=%016llx\n",
                    times[0], times[1], times[2], static_cast<unsigned long long>(sz),
                    static_cast<unsigned long long>(h));
    }

    // 3) 1080p 10-frame sequence ZIP16 (exercises per-frame publish + compression)
    {
        const auto t0 = Clock::now();
        for (int f = 0; f < 10; ++f) {
            const fs::path p = dir / ("bench_seq_" + std::to_string(f) + ".exr");
            if (!write_rgba16f_exr(p.u8string(), W2, H2, rgba2.data(), W2 * 8u, true,
                                   Compression::Zip, attrs, {}, &err))
                return fail(err.c_str());
        }
        const double ms = ms_since(t0);
        std::printf("BENCH exr_1080p_10frames_zip16: total_ms=%.2f per_frame_ms=%.2f\n",
                    ms, ms / 10.0);
    }

    // 4) 4K single-part RGBA16F PIZ
    {
        const fs::path p = dir / "bench_4k_piz.exr";
        if (!write_rgba16f_exr(p.u8string(), W4, H4, rgba4.data(), W4 * 8u, true,
                               Compression::Piz, attrs, {}, &err))
            return fail(err.c_str());
        double times[3]{};
        for (int k = 0; k < 3; ++k) {
            const auto t0 = Clock::now();
            if (!write_rgba16f_exr(p.u8string(), W4, H4, rgba4.data(), W4 * 8u, true,
                                   Compression::Piz, attrs, {}, &err))
                return fail(err.c_str());
            times[k] = ms_since(t0);
        }
        std::uint64_t sz = 0;
        const std::uint64_t h = fnv1a_file(p, sz);
        std::printf("BENCH exr_4k_single_piz: ms=[%.2f,%.2f,%.2f] bytes=%llu hash=%016llx\n",
                    times[0], times[1], times[2], static_cast<unsigned long long>(sz),
                    static_cast<unsigned long long>(h));
    }

    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const fs::path dir = fs::temp_directory_path() / "dolly_exr_multichannel_tests";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    if (argc > 1 && std::strcmp(argv[1], "--bench") == 0) {
        const int rc = run_benchmarks(dir);
        fs::remove_all(dir, ec);
        return rc;
    }

    if (test_rgba16f_hdr_zip16_and_piz(dir) != 0) return 1;
    if (test_multipart_aovs(dir) != 0) return 1;
    if (test_tiled_streaming_exr(dir) != 0) return 1;
    if (test_parallel_and_odd_sizes_zip16(dir) != 0) return 1;
    if (test_fail_closed_invalid_inputs(dir) != 0) return 1;

    fs::remove_all(dir, ec);
    std::cout << "native_exr_multichannel_tests: OK\n";
    return 0;
}
