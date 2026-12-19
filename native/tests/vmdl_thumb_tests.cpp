// Self-contained .vmdl_c thumbnail renderer tests: LZ4 and MeshOptimizer
// decoders against pinned fixtures, a synthetic MBUF cube/pyramid, malformed
// and fuzzed buffers and the exported C ABI. No game file is required.
#include "dolly_vmdl_thumb.hpp"
#include "dolly_vtex_decode.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool value, const char* message) {
    if (!value) {
        throw std::runtime_error(message);
    }
}

std::uint32_t tag(char a, char b, char c, char d) {
    return static_cast<std::uint32_t>(static_cast<std::uint8_t>(a))
           | (static_cast<std::uint32_t>(static_cast<std::uint8_t>(b)) << 8)
           | (static_cast<std::uint32_t>(static_cast<std::uint8_t>(c)) << 16)
           | (static_cast<std::uint32_t>(static_cast<std::uint8_t>(d)) << 24);
}

void put_u16(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xFF);
    bytes[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}

void put_u32(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xFF);
    bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    bytes[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    bytes[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
}

std::uint32_t get_u32(const std::vector<std::uint8_t>& bytes,
                      std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset])
           | (static_cast<std::uint32_t>(bytes[offset + 1]) << 8)
           | (static_cast<std::uint32_t>(bytes[offset + 2]) << 16)
           | (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

std::vector<std::uint8_t> from_hex(const char* text) {
    std::vector<std::uint8_t> bytes;
    int high = -1;
    for (const char* cursor = text; *cursor != '\0'; ++cursor) {
        char c = *cursor;
        int value = -1;
        if (c >= '0' && c <= '9') {
            value = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            value = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            value = c - 'A' + 10;
        } else {
            continue;
        }
        if (high < 0) {
            high = value;
        } else {
            bytes.push_back(static_cast<std::uint8_t>((high << 4) | value));
            high = -1;
        }
    }
    return bytes;
}

struct Vertex {
    float position[3];
    float normal[3];
};

std::vector<std::uint8_t> build_mbuf(const std::vector<Vertex>& vertices,
                                     const std::vector<std::uint16_t>& indices) {
    require(!vertices.empty() && !indices.empty(), "empty synthetic mesh");
    const std::size_t stride = 24;
    const std::size_t vertex_data = vertices.size() * stride;
    const std::size_t index_data = indices.size() * 2;
    const std::size_t vertex_header = 16;
    const std::size_t index_header = 160 + vertex_data;
    const std::size_t total = index_header + 24 + index_data;
    std::vector<std::uint8_t> bytes(total, 0);

    // MBUF header: vb_off, vb_cnt, ib_off (relative to block + 8), ib_cnt.
    put_u32(bytes, 0, 16);
    put_u32(bytes, 4, 1);
    put_u32(bytes, 8, static_cast<std::uint32_t>(index_header - 8));
    put_u32(bytes, 12, 1);

    // Vertex buffer header.
    put_u32(bytes, vertex_header + 0, static_cast<std::uint32_t>(vertices.size()));
    put_u32(bytes, vertex_header + 4, 24u | 0x04000000u);  // uncompressed
    put_u32(bytes, vertex_header + 8, 24);                 // attributes at refA + 24
    put_u32(bytes, vertex_header + 12, 2);
    put_u32(bytes, vertex_header + 16, 128);  // data at refB + 128
    put_u32(bytes, vertex_header + 20, static_cast<std::uint32_t>(vertex_data));

    auto write_attribute = [&](std::size_t offset, const char* name, std::uint32_t format,
                               std::uint32_t field_offset) {
        std::memset(bytes.data() + offset, 0, 56);
        std::memcpy(bytes.data() + offset, name, std::strlen(name));
        put_u32(bytes, offset + 32, 0);  // semantic index
        put_u32(bytes, offset + 36, format);
        put_u32(bytes, offset + 40, field_offset);
        put_u32(bytes, offset + 44, 0);
        put_u32(bytes, offset + 48, 0);
        put_u32(bytes, offset + 52, 0);
    };
    write_attribute(48, "POSITION", 6, 0);
    write_attribute(104, "NORMAL", 6, 12);

    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const std::size_t at = 160 + i * stride;
        std::memcpy(bytes.data() + at, vertices[i].position, sizeof(float) * 3);
        std::memcpy(bytes.data() + at + 12, vertices[i].normal, sizeof(float) * 3);
    }

    // Index buffer header and data.
    put_u32(bytes, index_header + 0, static_cast<std::uint32_t>(indices.size()));
    put_u32(bytes, index_header + 4, 2u | 0x04000000u);
    put_u32(bytes, index_header + 8, 24);
    put_u32(bytes, index_header + 12, 0);
    put_u32(bytes, index_header + 16, 8);
    put_u32(bytes, index_header + 20, static_cast<std::uint32_t>(index_data));
    for (std::size_t i = 0; i < indices.size(); ++i) {
        put_u16(bytes, index_header + 24 + i * 2, indices[i]);
    }
    return bytes;
}

std::vector<std::uint8_t> build_resource(
    const std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>>& blocks) {
    require(!blocks.empty() && blocks.size() <= 16, "bad synthetic resource");
    const std::size_t header = 16 + blocks.size() * 12;
    std::vector<std::uint8_t> bytes(header + 8, 0);
    std::size_t cursor = header + 8;
    for (std::size_t index = 0; index < blocks.size(); ++index) {
        cursor = (cursor + 15) & ~static_cast<std::size_t>(15);
        const std::size_t start = cursor;
        const std::size_t at = 16 + index * 12;
        put_u32(bytes, at, blocks[index].first);
        put_u32(bytes, at + 4,
                static_cast<std::uint32_t>(start - (at + 4)));
        put_u32(bytes, at + 8,
                static_cast<std::uint32_t>(blocks[index].second.size()));
        bytes.resize(start + blocks[index].second.size());
        std::memcpy(bytes.data() + start, blocks[index].second.data(),
                    blocks[index].second.size());
        cursor += blocks[index].second.size();
    }
    put_u32(bytes, 0, static_cast<std::uint32_t>(bytes.size()));
    put_u16(bytes, 4, 12);
    put_u16(bytes, 6, 1);
    put_u32(bytes, 8, 8);
    put_u32(bytes, 12, static_cast<std::uint32_t>(blocks.size()));
    return bytes;
}

std::vector<std::uint8_t> cube_mbuf() {
    const float positions[6][4][3] = {
        {{-1, -1, 2}, {1, -1, 2}, {1, 1, 2}, {-1, 1, 2}},       // top
        {{-1, -1, 0}, {-1, 1, 0}, {1, 1, 0}, {1, -1, 0}},       // bottom
        {{-1, -1, 0}, {1, -1, 0}, {1, -1, 2}, {-1, -1, 2}},     // front
        {{1, -1, 0}, {1, 1, 0}, {1, 1, 2}, {1, -1, 2}},         // right
        {{1, 1, 0}, {-1, 1, 0}, {-1, 1, 2}, {1, 1, 2}},         // back
        {{-1, 1, 0}, {-1, -1, 0}, {-1, -1, 2}, {-1, 1, 2}},     // left
    };
    const float normals[6][3] = {{0, 0, 1},  {0, 0, -1}, {0, -1, 0},
                                 {1, 0, 0},  {0, 1, 0},  {-1, 0, 0}};
    std::vector<Vertex> vertices;
    std::vector<std::uint16_t> indices;
    for (int face = 0; face < 6; ++face) {
        const std::uint16_t base = static_cast<std::uint16_t>(vertices.size());
        for (int corner = 0; corner < 4; ++corner) {
            Vertex vertex{};
            std::memcpy(vertex.position, positions[face][corner], sizeof(float) * 3);
            std::memcpy(vertex.normal, normals[face], sizeof(float) * 3);
            vertices.push_back(vertex);
        }
        indices.push_back(base);
        indices.push_back(static_cast<std::uint16_t>(base + 1));
        indices.push_back(static_cast<std::uint16_t>(base + 2));
        indices.push_back(base);
        indices.push_back(static_cast<std::uint16_t>(base + 2));
        indices.push_back(static_cast<std::uint16_t>(base + 3));
    }
    return build_mbuf(vertices, indices);
}

std::vector<std::uint8_t> pyramid_mbuf() {
    const float positions[5][3] = {
        {0, 0, 2.2f}, {-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}};
    std::vector<Vertex> vertices;
    for (int i = 0; i < 5; ++i) {
        Vertex vertex{};
        std::memcpy(vertex.position, positions[i], sizeof(float) * 3);
        float normal[3] = {positions[i][0], positions[i][1], positions[i][2] - 0.8f};
        const float length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1]
                                       + normal[2] * normal[2]);
        if (length > 1e-6f) {
            for (float& value : normal) {
                value /= length;
            }
        }
        std::memcpy(vertex.normal, normal, sizeof(normal));
        vertices.push_back(vertex);
    }
    const std::vector<std::uint16_t> indices = {0, 1, 2, 0, 2, 3, 0, 3, 4,
                                                0, 4, 1, 1, 3, 2, 1, 4, 3};
    return build_mbuf(vertices, indices);
}

double luminance(const std::uint8_t* pixel) {
    return 0.2126 * pixel[0] + 0.7152 * pixel[1] + 0.0722 * pixel[2];
}

void test_lz4() {
    using dolly::vmdl::detail::lz4_block_decompress;
    const std::vector<std::uint8_t> match = {0x44, 'a', 'b', 'c', 'd', 0x04, 0x00};
    std::vector<std::uint8_t> output(12, 0);
    require(lz4_block_decompress(match.data(), match.size(), output.data(),
                                 output.size()),
            "lz4 match block should decode");
    require(std::string(reinterpret_cast<const char*>(output.data()), output.size())
                == "abcdabcdabcd",
            "lz4 match output");

    const std::vector<std::uint8_t> literals = {0x50, 'h', 'e', 'l', 'l', 'o'};
    std::vector<std::uint8_t> text(5, 0);
    require(lz4_block_decompress(literals.data(), literals.size(), text.data(),
                                 text.size()),
            "lz4 literals should decode");
    require(std::string(reinterpret_cast<const char*>(text.data()), text.size())
                == "hello",
            "lz4 literal output");

    const std::vector<std::uint8_t> bad_offset = {0x40, 'a', 0x00, 0x00};
    std::vector<std::uint8_t> bad(8, 0);
    require(!lz4_block_decompress(bad_offset.data(), bad_offset.size(), bad.data(),
                                  bad.size()),
            "lz4 zero offset must fail");
    const std::vector<std::uint8_t> truncated = {0xF0};
    require(!lz4_block_decompress(truncated.data(), truncated.size(), bad.data(),
                                  bad.size()),
            "truncated lz4 must fail");
}

void test_meshopt_vertex() {
    using dolly::vmdl::detail::meshopt_decode_vertex;
    const auto v0 = from_hex(
        "a00000013c000000ffff013c0000007e7d0000010f000000ffff010f0000007e7d00000103"
        "000000ff01030000007e00"
        "00000000000000000000000000000000000000000000000000000000000000");
    const auto v1 = from_hex(
        "a1fafaea0000ff00007f7e00000000ff00007f7e0000007f000000000000000000000000"
        "000000000000000000010101");
    require(v0.size() == 79 && v1.size() == 48,
            "meshopt vertex fixture length");
    const auto expected = from_hex(
        "0000000000000000000000000000803f0000000000000000000000000000803f000000"
        "0000000000000000000000803f");
    for (const auto* fixture : {&v0, &v1}) {
        std::vector<std::uint8_t> output(48, 0);
        require(meshopt_decode_vertex(fixture->data(), fixture->size(), 4, 12,
                                      output.data(), output.size()),
                "meshopt vertex fixture should decode");
        require(output == expected, "meshopt vertex fixture output");
    }
    std::vector<std::uint8_t> output(48, 0);
    require(!meshopt_decode_vertex(v0.data(), 4, 4, 12, output.data(),
                                   output.size()),
            "truncated meshopt vertex must fail");
    require(!meshopt_decode_vertex(v0.data(), v0.size(), 4, 10, output.data(),
                                   output.size()),
            "unaligned vertex size must fail");
}

void test_meshopt_index() {
    using dolly::vmdl::detail::meshopt_decode_index;
    const auto fixture =
        from_hex("e1f010007687566778a9866589689801690000");
    std::vector<std::uint32_t> indices(6, 0);
    require(meshopt_decode_index(fixture.data(), fixture.size(), 6, 2,
                                 indices.data(), indices.size()),
            "meshopt index fixture should decode");
    const std::vector<std::uint32_t> expected = {0, 1, 2, 2, 1, 3};
    require(indices == expected, "meshopt index fixture output");
    require(!meshopt_decode_index(fixture.data(), 6, 6, 2, indices.data(),
                                  indices.size()),
            "truncated meshopt index must fail");
    require(!meshopt_decode_index(fixture.data(), fixture.size(), 6, 3,
                                  indices.data(), indices.size()),
            "invalid index size must fail");
}

void test_render_cube_and_pyramid() {
    const std::uint32_t size = 96;
    std::vector<std::uint8_t> pixels(size * size * 4, 0);
    const auto cube = build_resource({{tag('M', 'B', 'U', 'F'), cube_mbuf()}});
    dolly::vmdl::RenderStats stats;
    require(dolly::vmdl::render_thumbnail(cube.data(), cube.size(), size, size,
                                          pixels.data(), &stats),
            "synthetic MBUF cube should render");
    require(stats.vertices >= 24 && stats.triangles >= 6,
            "cube render statistics");
    std::size_t opaque = 0;
    double low = 255.0;
    double high = 0.0;
    for (std::uint32_t i = 0; i < size * size; ++i) {
        const std::uint8_t* pixel = pixels.data() + i * 4;
        if (pixel[3] < 128) {
            continue;
        }
        ++opaque;
        const double value = luminance(pixel);
        low = std::min(low, value);
        high = std::max(high, value);
    }
    require(opaque > size * size / 3, "cube should cover a readable area");
    require(high - low > 35.0, "cube shading should be non-uniform");

    const auto pyramid =
        build_resource({{tag('M', 'B', 'U', 'F'), pyramid_mbuf()}});
    std::fill(pixels.begin(), pixels.end(), static_cast<std::uint8_t>(0));
    require(dolly::vmdl::render_thumbnail(pyramid.data(), pyramid.size(), size,
                                          size, pixels.data()),
            "synthetic MBUF pyramid should render");
    opaque = 0;
    for (std::uint32_t i = 0; i < size * size; ++i) {
        if (pixels[i * 4 + 3] >= 128) {
            ++opaque;
        }
    }
    require(opaque > size * size / 5, "pyramid should cover a readable area");

    // The exported C ABI must render the same mesh.
    std::fill(pixels.begin(), pixels.end(), static_cast<std::uint8_t>(0));
    require(dolly_render_vmdl_thumbnail(cube.data(), cube.size(), size, size,
                                        pixels.data())
                == 1,
            "C ABI should render the cube");
}

void test_malformed_and_fuzz() {
    const std::uint32_t size = 32;
    std::vector<std::uint8_t> pixels(size * size * 4, 0);
    const auto cube = build_resource({{tag('M', 'B', 'U', 'F'), cube_mbuf()}});
    for (std::size_t length = 0; length < cube.size(); length += 7) {
        require(dolly::vmdl::render_thumbnail(cube.data(), length, size, size,
                                              pixels.data())
                    == false,
                "truncated resource must fail closed");
    }
    std::uint32_t state = 0x12345678u;
    auto next = [&]() {
        state = state * 1664525u + 1013904223u;
        return state;
    };
    for (int iteration = 0; iteration < 400; ++iteration) {
        std::vector<std::uint8_t> bytes(next() % 4096, 0);
        for (std::uint8_t& value : bytes) {
            value = static_cast<std::uint8_t>(next() >> 24);
        }
        const int result = dolly_render_vmdl_thumbnail(
            bytes.data(), bytes.size(), size, size, pixels.data());
        require(result == 0 || result == 1, "fuzz result must be binary");
    }
    // Mutating a valid resource must stay fail-closed or render, never crash.
    for (int iteration = 0; iteration < 400; ++iteration) {
        auto mutated = cube;
        const std::size_t changes = 1 + next() % 8;
        for (std::size_t change = 0; change < changes; ++change) {
            const std::size_t at = next() % mutated.size();
            mutated[at] = static_cast<std::uint8_t>(next() >> 24);
        }
        const int result = dolly_render_vmdl_thumbnail(
            mutated.data(), mutated.size(), size, size, pixels.data());
        require(result == 0 || result == 1, "mutation result must be binary");
    }
    require(dolly::vmdl::render_thumbnail(cube.data(), cube.size(), 0, size,
                                          pixels.data())
                == false,
            "invalid width must fail");
    require(dolly::vmdl::render_thumbnail(cube.data(), cube.size(), 2048, 96,
                                          pixels.data())
                == false,
            "oversized width must fail");
    require(dolly::vmdl::render_thumbnail(cube.data(), 0, size, size,
                                          pixels.data())
                == false,
            "zero-size resource must fail");
    require(dolly::vmdl::render_thumbnail(nullptr, cube.size(), size, size,
                                          pixels.data())
                == false,
            "null data must fail");
    // Small dimensions (< 20 px) must clamp corner radius cleanly without UB.
    std::vector<std::uint8_t> small_pixels(12 * 12 * 4, 0);
    require(dolly::vmdl::render_thumbnail(cube.data(), cube.size(), 12, 12,
                                          small_pixels.data())
                == true,
            "small 12x12 thumbnail must render cleanly");
}

void test_double_sided_and_zero_pixel_rejection() {
    // A single-sided flat sheet in XY (like butterfly wings or foliage cards)
    // must render visibly regardless of winding direction.
    const std::uint32_t size = 64;
    std::vector<std::uint8_t> pixels(size * size * 4, 0);
    const std::vector<Vertex> sheet = {
        {{-10.0f, -10.0f, 0.0f}, {0.0f, 0.0f, -1.0f}},
        {{10.0f, -10.0f, 0.0f}, {0.0f, 0.0f, -1.0f}},
        {{10.0f, 10.0f, 0.0f}, {0.0f, 0.0f, -1.0f}},
        {{-10.0f, 10.0f, 0.0f}, {0.0f, 0.0f, -1.0f}},
    };
    for (const std::vector<std::uint16_t> indices :
         {std::vector<std::uint16_t>{0, 1, 2, 0, 2, 3},
          std::vector<std::uint16_t>{0, 2, 1, 0, 3, 2}}) {
        const auto resource =
            build_resource({{tag('M', 'B', 'U', 'F'), build_mbuf(sheet, indices)}});
        std::fill(pixels.begin(), pixels.end(), static_cast<std::uint8_t>(0));
        require(dolly::vmdl::render_thumbnail(resource.data(), resource.size(),
                                              size, size, pixels.data()),
                "flat single-sided sheet must render visibly for both windings");
        std::size_t lit = 0;
        for (std::uint32_t i = 0; i < size * size; ++i) {
            if (luminance(pixels.data() + i * 4) > 50.0) {
                ++lit;
            }
        }
        require(lit > size * size / 10,
                "flat single-sided sheet should cover a visible foreground area");
    }

    // Degenerate zero-area triangles and NaN vertices must fail closed rather
    // than returning true with a blank background-only tile.
    const std::vector<Vertex> degenerate = {
        {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}},
        {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}},
        {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}},
    };
    const auto degen_res = build_resource(
        {{tag('M', 'B', 'U', 'F'), build_mbuf(degenerate, {0, 1, 2})}});
    require(!dolly::vmdl::render_thumbnail(degen_res.data(), degen_res.size(),
                                           size, size, pixels.data()),
            "zero-area degenerate mesh must fail closed");

    const float nan = std::numeric_limits<float>::quiet_NaN();
    const std::vector<Vertex> nan_verts = {
        {{nan, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}},
        {{1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}},
        {{0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}},
    };
    const auto nan_res = build_resource(
        {{tag('M', 'B', 'U', 'F'), build_mbuf(nan_verts, {0, 1, 2})}});
    require(!dolly::vmdl::render_thumbnail(nan_res.data(), nan_res.size(), size,
                                           size, pixels.data()),
            "NaN vertex mesh must fail closed");
}

void test_vtex_block_decoders_and_card() {
    // BC1 solid red block: RGB565 red = 0xF800, c0 = c1 = 0xF800, all indices 0.
    {
        const std::uint8_t blk[8] = {0x00, 0xF8, 0x00, 0xF8, 0, 0, 0, 0};
        std::uint8_t out[64]{};
        dolly::vtex::detail::decode_bc1_block(blk, out);
        require(out[0] == 255 && out[1] == 0 && out[2] == 0 && out[3] == 255,
                "BC1 solid red block");
    }
    // BC3 solid alpha=128 + green block (RGB565 green = 0x07E0).
    {
        const std::uint8_t blk[16] = {128, 128, 0, 0, 0, 0, 0, 0,
                                      0xE0, 0x07, 0xE0, 0x07, 0, 0, 0, 0};
        std::uint8_t out[64]{};
        dolly::vtex::detail::decode_bc3_block(blk, out);
        require(out[0] == 0 && out[1] == 255 && out[2] == 0 && out[3] == 128,
                "BC3 solid green semi-transparent block");
    }
    // BC7 invalid mode (0x00) fails safe to zeros; mode 6 solid white (all 1s
    // in endpoints + p-bits, all indices 0) decodes to pure white (255,255,255,255).
    {
        const std::uint8_t zero[16]{};
        std::uint8_t out[64];
        std::fill(std::begin(out), std::end(out), std::uint8_t(77));
        dolly::vtex::detail::decode_bc7_block(zero, out);
        require(out[0] == 0 && out[3] == 0, "BC7 reserved mode 0x00 outputs zeros");

        // Mode 6: bit 6 set (0x40), then 56 bits of 7-bit endpoints + 2 p-bits = all 1s.
        std::uint8_t white[16]{};
        white[0] = 0x40;
        for (int b = 7; b < 65; ++b)
            white[b >> 3] |= static_cast<std::uint8_t>(1u << (b & 7));
        dolly::vtex::detail::decode_bc7_block(white, out);
        require(out[0] == 255 && out[1] == 255 && out[2] == 255 && out[3] == 255,
                "BC7 mode 6 solid white block");
    }
    // Synthetic BGRA8888 .vtex_c portrait card (32x48, 1 mip) -> 96x96 rounded card.
    {
        constexpr std::uint32_t w = 32, h = 48;
        std::vector<std::uint8_t> data_blk(40, 0);
        data_blk[0] = 1;  // vtex version 1
        data_blk[20] = static_cast<std::uint8_t>(w & 0xFF);
        data_blk[21] = static_cast<std::uint8_t>(w >> 8);
        data_blk[22] = static_cast<std::uint8_t>(h & 0xFF);
        data_blk[23] = static_cast<std::uint8_t>(h >> 8);
        data_blk[24] = 1;   // depth
        data_blk[26] = 28;  // BGRA8888
        data_blk[27] = 1;   // 1 mip
        std::vector<std::uint8_t> vtex = build_resource({{tag('D', 'A', 'T', 'A'), data_blk}});
        // Append 32x48 BGRA blue-orange gradient payload.
        for (std::uint32_t y = 0; y < h; ++y) {
            for (std::uint32_t x = 0; x < w; ++x) {
                vtex.push_back(40);   // B
                vtex.push_back(120);  // G
                vtex.push_back(230);  // R
                vtex.push_back(255);  // A
            }
        }
        dolly::vtex::DecodedImage decoded;
        require(dolly::vtex::decode_vtex_mip(vtex.data(), vtex.size(), 128, decoded)
                    && decoded.width == w && decoded.height == h
                    && decoded.rgba[0] == 230 && decoded.rgba[1] == 120 && decoded.rgba[2] == 40,
                "BGRA8888 vtex_c decodes to RGBA");
        std::vector<std::uint8_t> card(96 * 96 * 4, 0);
        require(dolly_render_vtex_card(vtex.data(), vtex.size(), 96, 96, card.data()) == 1,
                "C ABI renders portrait card");
        const std::size_t center = (48 * 96 + 48) * 4;
        require(card[center + 0] > 210 && card[center + 1] > 100 && card[center + 2] < 60
                    && card[center + 3] == 255 && card[3] == 255,
                "portrait card keeps orange RGB at center and flat full-bleed opaque corners");
        require(dolly_render_vtex_card(vtex.data(), 32, 96, 96, card.data()) == 0,
                "truncated vtex_c fails closed");
    }
}

}  // namespace

int main() {
    try {
        test_lz4();
        test_meshopt_vertex();
        test_meshopt_index();
        test_render_cube_and_pyramid();
        test_double_sided_and_zero_pixel_rejection();
        test_vtex_block_decoders_and_card();
        test_malformed_and_fuzz();
        std::puts("vmdl thumbnail tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "vmdl thumbnail test failure: %s\n", error.what());
        return 1;
    }
}
