#include "dolly_depth.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
void close_to(float actual, double expected, const char* message) {
    require(std::abs(actual - expected) <= std::abs(expected) * 1e-6, message);
}
}

int main(int argc, char** argv) {
    try {
        using namespace dolly::depth;
        const Projection captured{{0, -1, 0.1428571492433548, 0}, 0, 1};
        require(captured.valid(), "Captured reverse projection rejected");
        float z = 0;
        require(captured.linearize(1, z), "Near clip conversion failed");
        close_to(z, 7, "Captured near clip differs from 7 game units");
        require(captured.linearize(.001, z), "Distant depth conversion failed");
        close_to(z, 7000, "Distant depth was clipped or normalized");
        require(captured.linearize(0, z) && std::isinf(z) && z > 0,
                "Infinite far plane must remain positive infinity");
        // Finite forward-Z projection with near=2, far=200.
        const Projection forward{{0, -400, -198, 200}, 0, 1};
        require(forward.linearize(0, z), "Forward near clip rejected");
        close_to(z, 2, "Forward near plane incorrect");
        require(forward.linearize(1, z), "Forward far clip rejected");
        close_to(z, 200, "Forward far plane incorrect");
        auto viewport = captured;
        viewport.viewport_min = .25;
        viewport.viewport_max = .75;
        require(viewport.linearize(.5, z), "Viewport depth normalization failed");
        close_to(z, 14, "Viewport depth range ignored");
        require(!viewport.linearize(.2, z), "Out-of-viewport depth accepted");
        require(!captured.linearize(std::nan(""), z), "NaN depth accepted");
        require(!captured.linearize(std::numeric_limits<double>::infinity(), z),
                "Infinite device depth accepted");
        require(!Projection{}.valid(), "Empty calibration accepted");
        require(!Projection{{0, -1, 1, -.5}, 0, 1}.valid(),
                "Projection with an interior pole accepted");
        require(!Projection{{0, 1, 1, 0}, 0, 1}.valid(), "Negative scene distance accepted");
        require(!Projection{{0, -1, 1, 0}, 1, 0}.valid(), "Reversed viewport range accepted");

        std::array<unsigned char, 640> per_view{};
        const auto put = [&per_view](unsigned offset, float value) {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &value, 4);
            for (unsigned i = 0; i < 4; ++i)
                per_view[offset + i] = static_cast<unsigned char>(bits >> (i * 8));
        };
        for (unsigned offset : {128u, 148u, 168u, 188u, 192u, 212u, 372u, 436u})
            put(offset, 1);
        put(236, 7);
        put(248, -1);
        put(260, -1);
        put(264, 1.0f / 7);
        put(328, 17);
        put(332, 3);
        put(336, 1.0f / 17);
        put(340, 1.0f / 3);
        put(376, 7);
        put(380, std::numeric_limits<float>::infinity());
        put(456, -1);
        Projection parsed;
        require(read_per_view_projection(per_view.data(), per_view.size(), 17, 3, parsed),
                "Valid per-view layout rejected");
        require(parsed.view_valid, "Complete calibration did not retain the view");
        require(parsed.view_matrix[0] == 1 && parsed.view_matrix[5] == 1 &&
                    parsed.view_matrix[10] == 1 && parsed.view_matrix[15] == 1,
                "Retained view matrix changed");
        require(parsed.projection_matrix[0] == 1 && parsed.projection_matrix[5] == 1 &&
                    parsed.projection_matrix[11] == 7 && parsed.projection_matrix[14] == -1,
                "Retained projection matrix changed");
        require(parsed.position[0] == 0 && parsed.position[1] == 0 && parsed.position[2] == 0 &&
                    parsed.up[1] == 1 && parsed.forward[2] == -1,
                "Retained camera vectors changed");
        close_to(static_cast<float>(parsed.near_clip), 7, "Retained near clip changed");
        require(std::isinf(parsed.far_clip), "Retained far clip must stay infinite");
        require(!read_per_view_projection(per_view.data(), per_view.size(), 16, 3, parsed),
                "Projection for a different viewport accepted");
        // DepthViewportRect sub-rect calibration and 0.5-texel inward clamp contract.
        {
            const DepthViewportRect full_rect = DepthViewportRect::full(256, 128);
            require(full_rect.valid() && !full_rect.is_subrect(),
                    "Full viewport rect misclassified");
            const DepthViewportRect sub_rect{256, 128, 16, 8, 128, 64};
            require(sub_rect.valid() && sub_rect.is_subrect(),
                    "Sub-rect viewport misclassified");
            require(!DepthViewportRect{256, 128, 200, 0, 100, 64}.valid(),
                    "Out-of-bounds sub-rect accepted");
            for (double uv : {-1.0, 0.0, 0.5, 1.0, 2.0}) {
                std::uint32_t sx = 0, sy = 0;
                sub_rect.sample_texel(uv, uv, sx, sy);
                require(sx >= 16 && sx <= 143 && sy >= 8 && sy <= 71,
                        "sample_texel escaped active sub-rect bounds");
                double su = 0, sv = 0;
                sub_rect.sample_uv(uv, uv, su, sv);
                require(su >= (16.5 / 256.0) - 1e-12 && su <= (143.5 / 256.0) + 1e-12 &&
                            sv >= (8.5 / 128.0) - 1e-12 && sv <= (71.5 / 128.0) + 1e-12,
                        "sample_uv failed 0.5-texel inward clamp");
            }
            auto sub_per_view = per_view;
            const auto put_sub = [&sub_per_view](unsigned offset, float value) {
                std::uint32_t bits = 0;
                std::memcpy(&bits, &value, 4);
                for (unsigned i = 0; i < 4; ++i)
                    sub_per_view[offset + i] = static_cast<unsigned char>(bits >> (i * 8));
            };
            put_sub(320, 16.0f);
            put_sub(324, 8.0f);
            put_sub(328, 128.0f);
            put_sub(332, 64.0f);
            put_sub(336, 1.0f / 128.0f);
            put_sub(340, 1.0f / 64.0f);
            Projection sub_parsed;
            require(read_per_view_projection(sub_per_view.data(), sub_per_view.size(), sub_rect,
                                             sub_parsed),
                    "Valid sub-rect per-view projection rejected");
            require(!read_per_view_projection(sub_per_view.data(), sub_per_view.size(), 256, 128,
                                              sub_parsed),
                    "Sub-rect projection wrongly accepted for full texture");
        }
        const auto saved_per_view = per_view;
        // A rolled, translated camera with temporal clip-X/Y offsets is still
        // non-oblique: Z/W and therefore linear depth do not change. Exercise
        // realistic scene sizes and non-unit homogeneous projection scales.
        const auto jittered_view = [&](unsigned width, unsigned height, float scale, float pixels_x,
                                       float pixels_y) {
            per_view = saved_per_view;
            const float cosine = static_cast<float>(std::cos(37.9796998 * 3.141592653589793 / 180));
            const float sine = static_cast<float>(std::sin(37.9796998 * 3.141592653589793 / 180));
            constexpr float x = 6815.65f, y = -195.05f, z = 1094.457f;
            put(128, cosine);
            put(132, -sine);
            put(144, sine);
            put(148, cosine);
            put(176, -x * cosine - y * sine);
            put(180, x * sine - y * cosine);
            put(184, -z);
            put(416, x);
            put(420, y);
            put(424, z);
            put(432, -sine);
            put(436, cosine);
            put(192, .75f * scale);
            put(212, 1.8f * scale); // Aspect 2.4.
            put(236, 7 * scale);
            put(248, -scale);
            put(260, -1 / scale);
            put(264, 1 / (7 * scale));
            put(328, static_cast<float>(width));
            put(332, static_cast<float>(height));
            put(336, 1.0f / width);
            put(340, 1.0f / height);
            const std::array<float, 2> offsets{2 * pixels_x * scale / width,
                                               2 * pixels_y * scale / height};
            put(200, offsets[0]);
            put(216, offsets[1]);
            return offsets;
        };
        for (const auto size :
             {std::array<unsigned, 2>{2560, 1440}, std::array<unsigned, 2>{1706, 960}}) {
            for (float scale : {.25f, 1.0f, 4.0f}) {
                for (const auto pixels :
                     {std::array<float, 2>{-1, 1}, std::array<float, 2>{.5f, -.5f},
                      std::array<float, 2>{0, 0}}) {
                    const auto offsets =
                        jittered_view(size[0], size[1], scale, pixels[0], pixels[1]);
                    require(read_per_view_projection(per_view.data(), per_view.size(), size[0],
                                                     size[1], parsed),
                            "Bounded temporal projection jitter or rolled view rejected");
                    require(parsed.projection_matrix[2] == offsets[0] &&
                                parsed.projection_matrix[6] == offsets[1],
                            "Temporal projection offsets were discarded or rounded");
                    require(parsed.linearize(.5, z), "Temporal jitter broke linear depth");
                    close_to(z, 14, "Temporal jitter changed linear depth");
                    const auto& p = parsed.projection_matrix;
                    const double view_z = -14, clip_w = p[14] * view_z + p[15];
                    const double before_x = (p[0] * 3 / clip_w + 1) * size[0] / 2;
                    const double after_x = ((p[0] * 3 + p[2] * view_z) / clip_w + 1) * size[0] / 2;
                    const double before_y = (1 - p[5] * -2 / clip_w) * size[1] / 2;
                    const double after_y = (1 - (p[5] * -2 + p[6] * view_z) / clip_w) * size[1] / 2;
                    require(std::abs(after_x - before_x + pixels[0]) < 1e-6 &&
                                std::abs(after_y - before_y - pixels[1]) < 1e-6,
                            "Retained projection does not preserve the sampled pixel offset");
                }
                for (unsigned axis = 0; axis < 2; ++axis) {
                    for (float sign : {-1.0f, 1.0f}) {
                        jittered_view(size[0], size[1], scale, axis == 0 ? sign * 1.01f : 0,
                                      axis == 1 ? sign * 1.01f : 0);
                        require(!read_per_view_projection(per_view.data(), per_view.size(), size[0],
                                                          size[1], parsed),
                                "Projection offset larger than one scene pixel accepted");
                    }
                }
            }
        }
        for (unsigned offset : {196u, 204u, 208u, 220u, 224u, 228u, 240u, 244u}) {
            jittered_view(2560, 1440, 1, .5f, -.5f);
            put(offset, .001f);
            require(!read_per_view_projection(per_view.data(), per_view.size(), 2560, 1440, parsed),
                    "Temporal jitter allowance admitted oblique or cross-axis projection");
        }
        for (unsigned offset : {200u, 216u}) {
            for (float value : {std::numeric_limits<float>::infinity(),
                                std::numeric_limits<float>::quiet_NaN()}) {
                jittered_view(2560, 1440, 1, 0, 0);
                put(offset, value);
                require(
                    !read_per_view_projection(per_view.data(), per_view.size(), 2560, 1440, parsed),
                    "Non-finite temporal projection offset accepted");
            }
        }
        for (unsigned offset : {128u, 140u, 188u, 196u, 200u, 204u, 208u, 216u, 220u, 224u, 236u,
                                264u, 328u, 336u, 376u, 436u, 456u}) {
            per_view = saved_per_view;
            put(offset, 123);
            require(!read_per_view_projection(per_view.data(), per_view.size(), 17, 3, parsed),
                    "Corrupt or unrelated per-view buffer accepted");
        }
        for (unsigned offset : {192u, 212u}) {
            per_view = saved_per_view;
            put(offset, 0);
            require(!read_per_view_projection(per_view.data(), per_view.size(), 17, 3, parsed),
                    "Zero projection scale accepted");
        }
        per_view = saved_per_view;
        put(128, std::numeric_limits<float>::infinity());
        require(!read_per_view_projection(per_view.data(), per_view.size(), 17, 3, parsed),
                "Non-finite view matrix accepted");
        per_view = saved_per_view;

        // D24 little-endian words. Stencil is deliberately nonzero and each
        // row has four poison padding bytes that must never become a pixel.
        const std::array<unsigned char, 24> packed = {255, 255, 255, 2,  0,  0,  128, 255,
                                                      71,  72,  73,  74, 0,  0,  0,   7,
                                                      0,   0,   64,  2,  71, 72, 73,  74};
        std::array<float, 4> decoded{};
        require(convert(packed.data(), packed.size(), 12, 2, 2, Format::d24s8, captured,
                        decoded.data(), decoded.size()),
                "Padded D24 decode failed");
        close_to(decoded[0], 7, "Stencil contaminated depth");
        close_to(decoded[1], 14, "First row order changed");
        require(std::isinf(decoded[2]), "Far plane lost in D24 decode");
        close_to(decoded[3], 28, "Second row padding sampled");
        require(!convert(packed.data(), 19, 12, 2, 2, Format::d24s8, captured, decoded.data(), 4),
                "Short source read accepted");
        require(!convert(packed.data(), packed.size(), 7, 2, 2, Format::d24s8, captured,
                         decoded.data(), 4),
                "Short pitch accepted");
        require(!convert(packed.data(), packed.size(), 12, 2, 2, Format::d24s8, captured,
                         decoded.data(), 3),
                "Short output accepted");
        require(!convert(packed.data(), packed.size(), std::numeric_limits<std::size_t>::max(), 2,
                         2, Format::d24s8, captured, decoded.data(), 4),
                "Overflowing row span accepted");
        const std::array<unsigned char, 8> d32 = {0, 0, 128, 63, 0, 0, 0, 63};
        require(convert(d32.data(), 8, 8, 2, 1, Format::d32_float, captured, decoded.data(), 4),
                "D32 float decode failed");
        close_to(decoded[1], 14, "D32 bits were interpreted as UNORM");
        const std::array<unsigned char, 4> nan32 = {0, 0, 192, 127};
        require(!convert(nan32.data(), 4, 4, 1, 1, Format::d32_float, captured, decoded.data(), 4),
                "NaN D32 sample accepted");

        const std::array<float, 6> master = {
            7, 14, 70000.125f, 1e20f, std::numeric_limits<float>::infinity(), 28};
        std::array<unsigned char, 6> gray{};
        require(preview(master.data(), master.size(), 7, 21, gray.data()), "Preview failed");
        require(gray[0] == 255 && gray[1] == 128 && gray[2] == 0 && gray[4] == 0,
                "Preview range mapping incorrect");
        require(master[2] == 70000.125f && master[3] == 1e20f,
                "Preview altered the lossless master");
        require(!preview(master.data(), master.size(), 21, 7, gray.data()),
                "Invalid preview range accepted");

        namespace fs = std::filesystem;
        const auto tmp_dir = fs::temp_directory_path() / "dolly_depth_exr_zip16_test";
        fs::remove_all(tmp_dir);
        fs::create_directories(tmp_dir);
        const auto exr_path = (tmp_dir / "master.exr").u8string();

        Frame frame{3, 2, 9007199254740993ULL, 123.125, captured};
        require(write_exr(exr_path, frame, master.data(), master.size(), false),
                "ZIP16 EXR write failed");
        require(!write_exr(exr_path, frame, master.data(), master.size(), false),
                "Existing depth EXR overwritten despite allow_overwrite=false");
        int part_count = 0;
        dolly::exr::ReadPart part;
        std::string err;
        require(dolly::exr::query_exr_part_count(exr_path, part_count, &err) && part_count == 1 &&
                    dolly::exr::read_exr_part(exr_path, 0, part, &err),
                "ZIP16 depth EXR read back failed");
        require(part.width == 3 && part.height == 2 &&
                    part.compression == dolly::exr::Compression::Zip && !part.has_chromaticities,
                "Depth EXR must be single-part ZIP16 without chromaticities");
        const auto* zch = part.find_channel("Z");
        require(zch != nullptr && zch->type == dolly::exr::PixelType::Float &&
                    zch->float_pixels.size() == master.size(),
                "Depth is not a 32-bit float Z channel");
        for (std::size_t i = 0; i < master.size(); ++i) {
            std::uint32_t expected_bits = 0, actual_bits = 0;
            std::memcpy(&expected_bits, &master[i], 4);
            std::memcpy(&actual_bits, &zch->float_pixels[i], 4);
            require(actual_bits == expected_bits, "ZIP16 EXR changed a float Z sample");
        }
        std::string sample_attr;
        double replay_attr = 0.0;
        require(part.find_string_attr("dollySample", sample_attr) &&
                    sample_attr == "9007199254740993",
                "Sample ID lost precision");
        require(part.find_double_attr("dollyReplayTime", replay_attr) && replay_attr == 123.125,
                "Replay time metadata missing");

        // Verify meaningful ZIP16 compression on a realistic 256x256 smooth depth + sky frame.
        std::vector<float> smooth(256u * 256u);
        for (unsigned y = 0; y < 256; ++y) {
            for (unsigned x = 0; x < 256; ++x) {
                smooth[y * 256u + x] =
                    y < 64 ? std::numeric_limits<float>::infinity() : (100.0f + float(y) * 4.0f + float(x) * 0.25f);
            }
        }
        Frame big_frame{256, 256, 42, 2.5, captured};
        const auto big_path = (tmp_dir / "smooth_256.exr").u8string();
        require(write_exr(big_path, big_frame, smooth.data(), smooth.size(), false),
                "256x256 ZIP16 EXR write failed");
        const auto compressed_bytes = fs::file_size(tmp_dir / "smooth_256.exr");
        const auto raw_bytes = std::uint64_t(256) * 256 * 4;
        require(compressed_bytes < raw_bytes / 2,
                "ZIP16 depth EXR did not compress realistic depth frame below 50% of raw size");

        const auto bad_path = (tmp_dir / "bad.exr").u8string();
        require(!write_exr(bad_path, frame, master.data(), 5, false) && !fs::exists(tmp_dir / "bad.exr"),
                "Invalid frame wrote a partial EXR");
        require(!write_exr("", frame, master.data(), master.size(), false),
                "Empty path accepted");
        if (argc == 2) {
            require(write_exr(argv[1], frame, master.data(), master.size(), true),
                    "Fixture write failed");
        }
        fs::remove_all(tmp_dir);
        if (argc == 3 && std::string(argv[1]) == "--per-view") {
            std::ifstream capture(argv[2], std::ios::binary);
            const std::vector<char> raw((std::istreambuf_iterator<char>(capture)), {});
            require(read_per_view_projection(raw.data(), raw.size(), 2560, 1440, parsed),
                    "Captured per-view buffer rejected");
            require(parsed.linearize(.5, z), "Captured calibration could not convert depth");
            close_to(z, 14, "Captured calibration changed");
        }
        std::puts("Depth projection, row pitch, preview and float EXR tests passed.");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
