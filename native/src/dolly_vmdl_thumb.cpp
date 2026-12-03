#include "dolly_vmdl_thumb.hpp"
#include "dolly_vtex_decode.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace dolly::vmdl {
namespace {

constexpr std::size_t kMaxResourceBytes = 96u * 1024u * 1024u;
constexpr std::size_t kMaxDecodedBufferBytes = 64u * 1024u * 1024u;
constexpr std::uint32_t kMaxVertices = 2'000'000u;
constexpr std::uint32_t kMaxIndices = 6'000'000u;
constexpr std::uint32_t kMaxTriangles = 90'000u;
constexpr std::uint32_t kTriangleBudget = 20'000u;
constexpr std::uint32_t kMaxBlocks = 512u;
constexpr std::uint32_t kMaxKv3Nodes = 200'000u;
constexpr std::uint32_t kMaxDepth = 40u;

constexpr std::uint32_t kTag(char a, char b, char c, char d) {
    return static_cast<std::uint32_t>(static_cast<std::uint8_t>(a))
           | (static_cast<std::uint32_t>(static_cast<std::uint8_t>(b)) << 8)
           | (static_cast<std::uint32_t>(static_cast<std::uint8_t>(c)) << 16)
           | (static_cast<std::uint32_t>(static_cast<std::uint8_t>(d)) << 24);
}

bool iequals(std::string_view text, std::string_view other) {
    if (text.size() != other.size()) {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        char a = text[i];
        char b = other[i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

bool icontains(std::string_view text, std::string_view needle) {
    if (needle.empty() || needle.size() > text.size()) {
        return false;
    }
    for (std::size_t i = 0; i + needle.size() <= text.size(); ++i) {
        if (iequals(text.substr(i, needle.size()), needle)) {
            return true;
        }
    }
    return false;
}

// Only skip truly non-visible editor/collision/tool proxy materials; keep glass,
// windows, crystals, foliage and FX cards so vehicle cabins, lanterns, gold
// crates and foliage keep their full silhouette in the neutral clay preview.
bool helper_material(std::string_view name) {
    return icontains(name, "nodraw") || icontains(name, "editor_transparent")
           || icontains(name, "toolsclip") || icontains(name, "toolsplayerclip")
           || icontains(name, "toolsskybox") || icontains(name, "toolstrigger")
           || icontains(name, "shadow_proxy") || icontains(name, "occluder")
           || icontains(name, "collision");
}

// Fixed little-endian accessors over a bounds-checked window.
struct Span {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    std::size_t pos = 0;

    bool take(std::size_t count, const std::uint8_t*& out) noexcept {
        if (count > size - pos) {
            return false;
        }
        out = data + pos;
        pos += count;
        return true;
    }
    bool skip(std::size_t count) noexcept {
        if (count > size - pos) {
            return false;
        }
        pos += count;
        return true;
    }
    bool align(std::size_t alignment) noexcept {
        if (alignment == 0) {
            return false;
        }
        std::size_t aligned = (pos + alignment - 1) & ~(alignment - 1);
        if (aligned < pos || aligned > size) {
            return false;
        }
        pos = aligned;
        return true;
    }
    bool remaining(std::size_t count) const noexcept { return count <= size - pos; }

    bool u8(std::uint8_t& value) noexcept {
        const std::uint8_t* p = nullptr;
        if (!take(1, p)) {
            return false;
        }
        value = *p;
        return true;
    }
    bool u16(std::uint16_t& value) noexcept {
        const std::uint8_t* p = nullptr;
        if (!take(2, p)) {
            return false;
        }
        value = static_cast<std::uint16_t>(p[0] | (p[1] << 8));
        return true;
    }
    bool u32(std::uint32_t& value) noexcept {
        const std::uint8_t* p = nullptr;
        if (!take(4, p)) {
            return false;
        }
        value = static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8)
                | (static_cast<std::uint32_t>(p[2]) << 16)
                | (static_cast<std::uint32_t>(p[3]) << 24);
        return true;
    }
    bool i32(std::int32_t& value) noexcept {
        std::uint32_t raw = 0;
        if (!u32(raw)) {
            return false;
        }
        value = static_cast<std::int32_t>(raw);
        return true;
    }
    bool u64(std::uint64_t& value) noexcept {
        std::uint32_t low = 0;
        std::uint32_t high = 0;
        if (!u32(low) || !u32(high)) {
            return false;
        }
        value = static_cast<std::uint64_t>(low) | (static_cast<std::uint64_t>(high) << 32);
        return true;
    }
};

std::uint32_t read_u32_at(const std::uint8_t* data, std::size_t size,
                          std::size_t offset) noexcept {
    if (offset > size || size - offset < 4) {
        return 0;
    }
    return static_cast<std::uint32_t>(data[offset])
           | (static_cast<std::uint32_t>(data[offset + 1]) << 8)
           | (static_cast<std::uint32_t>(data[offset + 2]) << 16)
           | (static_cast<std::uint32_t>(data[offset + 3]) << 24);
}

std::uint16_t read_u16_at(const std::uint8_t* data, std::size_t size,
                          std::size_t offset) noexcept {
    if (offset > size || size - offset < 2) {
        return 0;
    }
    return static_cast<std::uint16_t>(data[offset] | (data[offset + 1] << 8));
}

bool finite3(float x, float y, float z) noexcept {
    return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
}

// ---------------------------------------------------------------------------
// Standard LZ4 block codec (no frame header).
// ---------------------------------------------------------------------------

bool lz4_decompress_impl(const std::uint8_t* source, std::size_t source_size,
                         std::uint8_t* destination,
                         std::size_t destination_size) noexcept {
    std::size_t ip = 0;
    std::size_t op = 0;
    while (ip < source_size) {
        const std::uint8_t token = source[ip++];
        std::size_t literals = token >> 4;
        if (literals == 15) {
            std::uint8_t extra = 0;
            do {
                if (ip >= source_size) {
                    return false;
                }
                extra = source[ip++];
                if (literals > std::numeric_limits<std::size_t>::max() - extra) {
                    return false;
                }
                literals += extra;
            } while (extra == 255);
        }
        if (literals > source_size - ip || literals > destination_size - op) {
            return false;
        }
        if (literals > 0) {
            std::memcpy(destination + op, source + ip, literals);
            ip += literals;
            op += literals;
        }
        if (ip == source_size) {
            break;
        }
        if (source_size - ip < 2) {
            return false;
        }
        const std::size_t offset = static_cast<std::size_t>(source[ip])
                                   | (static_cast<std::size_t>(source[ip + 1]) << 8);
        ip += 2;
        if (offset == 0 || offset > op) {
            return false;
        }
        std::size_t match = token & 0x0F;
        if (match == 15) {
            std::uint8_t extra = 0;
            do {
                if (ip >= source_size) {
                    return false;
                }
                extra = source[ip++];
                if (match > std::numeric_limits<std::size_t>::max() - extra) {
                    return false;
                }
                match += extra;
            } while (extra == 255);
        }
        if (match > std::numeric_limits<std::size_t>::max() - 4) {
            return false;
        }
        match += 4;
        if (match > destination_size - op) {
            return false;
        }
        for (std::size_t i = 0; i < match; ++i) {
            destination[op + i] = destination[op - offset + i];
        }
        op += match;
    }
    return op == destination_size;
}

// ---------------------------------------------------------------------------
// MeshOptimizer vertex/index codecs, versions 0 and 1.
// ---------------------------------------------------------------------------

constexpr std::uint32_t kVertexBlockBytes = 8192;
constexpr std::uint32_t kVertexBlockMax = 256;
constexpr std::uint32_t kByteGroup = 16;

std::uint8_t unzigzag8(std::uint8_t value) noexcept {
    return static_cast<std::uint8_t>((0u - (value & 1u)) ^ (value >> 1));
}
std::uint16_t unzigzag16(std::uint16_t value) noexcept {
    return static_cast<std::uint16_t>((0u - (value & 1u)) ^ (value >> 1));
}
std::uint32_t rotate_left(std::uint32_t value, int rotation) noexcept {
    return (value << rotation) | (value >> ((32 - rotation) & 31));
}

std::uint8_t reverse_byte(std::uint8_t value) noexcept {
    value = static_cast<std::uint8_t>((value & 0xF0) >> 4 | (value & 0x0F) << 4);
    value = static_cast<std::uint8_t>((value & 0xCC) >> 2 | (value & 0x33) << 2);
    value = static_cast<std::uint8_t>((value & 0xAA) >> 1 | (value & 0x55) << 1);
    return value;
}

bool decode_byte_group(const std::uint8_t*& pointer, const std::uint8_t* end,
                       std::uint8_t* output, int bits) noexcept {
    if (bits == 0) {
        std::memset(output, 0, kByteGroup);
        return true;
    }
    if (bits == 8) {
        if (end - pointer < static_cast<std::ptrdiff_t>(kByteGroup)) {
            return false;
        }
        std::memcpy(output, pointer, kByteGroup);
        pointer += kByteGroup;
        return true;
    }
    const int groups = bits == 1 ? 2 : (bits == 2 ? 4 : 8);
    const int values_per_byte = static_cast<int>(kByteGroup) / groups;
    if (end - pointer < groups) {
        return false;
    }
    const std::uint8_t* headers = pointer;
    std::size_t extra = 0;
    const std::size_t available = static_cast<std::size_t>(end - pointer)
                                  - static_cast<std::size_t>(groups);
    for (int group = 0; group < groups; ++group) {
        std::uint8_t byte = headers[group];
        if (bits == 1) {
            byte = reverse_byte(byte);
        }
        for (int index = 0; index < values_per_byte; ++index) {
            const std::uint8_t encoded =
                static_cast<std::uint8_t>((byte >> (8 - bits)) & ((1u << bits) - 1u));
            byte = static_cast<std::uint8_t>(byte << bits);
            std::uint8_t value = encoded;
            if (encoded == static_cast<std::uint8_t>((1u << bits) - 1u)) {
                if (extra >= available) {
                    return false;
                }
                value = pointer[static_cast<std::size_t>(groups) + extra];
                ++extra;
            }
            output[group * values_per_byte + index] = value;
        }
    }
    pointer += static_cast<std::size_t>(groups) + extra;
    return true;
}

bool decode_bytes(const std::uint8_t*& pointer, const std::uint8_t* end,
                  std::uint8_t* output, std::size_t length,
                  const int* bits, std::size_t bits_count) noexcept {
    if (length % kByteGroup != 0) {
        return false;
    }
    const std::size_t groups = length / kByteGroup;
    const std::size_t header_size = (groups + 3) / 4;
    if (static_cast<std::size_t>(end - pointer) < header_size) {
        return false;
    }
    const std::uint8_t* header = pointer;
    pointer += header_size;
    for (std::size_t offset = 0; offset < length; offset += kByteGroup) {
        if (end - pointer < 24) {
            return false;
        }
        const std::size_t group = offset / kByteGroup;
        const int bitsk = (header[group / 4] >> ((group % 4) * 2)) & 3;
        if (static_cast<std::size_t>(bitsk) >= bits_count) {
            return false;
        }
        if (!decode_byte_group(pointer, end, output + offset, bits[bitsk])) {
            return false;
        }
    }
    return true;
}

bool decode_vertex_block(const std::uint8_t*& pointer, const std::uint8_t* end,
                         std::uint8_t* output, std::uint32_t vertex_count,
                         std::uint32_t vertex_size, std::uint8_t* last_vertex,
                         const std::uint8_t* channels, int version,
                         std::uint64_t needed_mask) noexcept {
    if (vertex_count == 0 || vertex_count > kVertexBlockMax || vertex_size == 0
        || vertex_size > 256 || (vertex_size % 4) != 0) {
        return false;
    }
    const std::uint32_t aligned = (vertex_count + kByteGroup - 1) & ~(kByteGroup - 1);
    const std::uint32_t control_size = version == 0 ? 0 : vertex_size / 4;
    if (static_cast<std::size_t>(end - pointer) < control_size) {
        return false;
    }
    const std::uint8_t* control = pointer;
    pointer += control_size;

    std::uint8_t buffer[kVertexBlockMax * 4];
    static const int bits_v0[4] = {0, 2, 4, 8};
    static const int bits_v1[5] = {0, 1, 2, 4, 8};

    for (std::uint32_t k = 0; k < vertex_size; k += 4) {
        const std::uint8_t ctrl_byte = version == 0 ? 0 : control[k / 4];
        for (std::uint32_t j = 0; j < 4; ++j) {
            const int ctrl = (ctrl_byte >> (j * 2)) & 3;
            std::uint8_t* lane = buffer + static_cast<std::size_t>(j) * aligned;
            if (ctrl == 3) {
                if (static_cast<std::size_t>(end - pointer) < vertex_count) {
                    return false;
                }
                std::memcpy(lane, pointer, vertex_count);
                pointer += vertex_count;
            } else if (ctrl == 2) {
                std::memset(lane, 0, vertex_count);
            } else {
                const int* table = bits_v1;
                std::size_t table_count = 5;
                if (version == 0) {
                    table = bits_v0;
                    table_count = 4;
                } else {
                    table += ctrl;
                    table_count -= static_cast<std::size_t>(ctrl);
                }
                if (!decode_bytes(pointer, end, lane, aligned, table, table_count)) {
                    return false;
                }
            }
        }

        if ((needed_mask & (1ull << (k / 4))) == 0) {
            continue;
        }

        const int channel = version == 0 ? 0 : channels[k / 4];
        const int size = 1 << (channel & 3);
        const int rotation = (32 - (channel >> 4)) & 31;
        if (size == 1) {
            std::uint32_t p0 = last_vertex[k];
            std::uint32_t p1 = last_vertex[k + 1];
            std::uint32_t p2 = last_vertex[k + 2];
            std::uint32_t p3 = last_vertex[k + 3];
            for (std::uint32_t i = 0; i < vertex_count; ++i) {
                const std::uint32_t v0 =
                    static_cast<std::uint32_t>(unzigzag8(buffer[i])) + p0;
                const std::uint32_t v1 =
                    static_cast<std::uint32_t>(unzigzag8(buffer[aligned + i]))
                    + p1;
                const std::uint32_t v2 =
                    static_cast<std::uint32_t>(unzigzag8(buffer[2u * aligned + i]))
                    + p2;
                const std::uint32_t v3 =
                    static_cast<std::uint32_t>(unzigzag8(buffer[3u * aligned + i]))
                    + p3;
                const std::uint32_t packed = (v0 & 0xFF) | ((v1 & 0xFF) << 8)
                                             | ((v2 & 0xFF) << 16)
                                             | ((v3 & 0xFF) << 24);
                std::memcpy(output + static_cast<std::size_t>(i) * vertex_size + k,
                            &packed, sizeof(packed));
                p0 = v0;
                p1 = v1;
                p2 = v2;
                p3 = v3;
            }
        } else if (size == 2) {
            std::uint32_t p0 =
                static_cast<std::uint32_t>(last_vertex[k])
                | (static_cast<std::uint32_t>(last_vertex[k + 1]) << 8);
            std::uint32_t p1 =
                static_cast<std::uint32_t>(last_vertex[k + 2])
                | (static_cast<std::uint32_t>(last_vertex[k + 3]) << 8);
            for (std::uint32_t i = 0; i < vertex_count; ++i) {
                const std::uint16_t raw0 = static_cast<std::uint16_t>(
                    buffer[i] | (buffer[aligned + i] << 8));
                const std::uint16_t raw1 = static_cast<std::uint16_t>(
                    buffer[2u * aligned + i]
                    | (buffer[3u * aligned + i] << 8));
                const std::uint32_t v0 =
                    static_cast<std::uint32_t>(unzigzag16(raw0)) + p0;
                const std::uint32_t v1 =
                    static_cast<std::uint32_t>(unzigzag16(raw1)) + p1;
                const std::uint32_t packed = (v0 & 0xFFFF) | ((v1 & 0xFFFF) << 16);
                std::memcpy(output + static_cast<std::size_t>(i) * vertex_size + k,
                            &packed, sizeof(packed));
                p0 = v0;
                p1 = v1;
            }
        } else {
            std::uint32_t p = static_cast<std::uint32_t>(last_vertex[k])
                              | (static_cast<std::uint32_t>(last_vertex[k + 1]) << 8)
                              | (static_cast<std::uint32_t>(last_vertex[k + 2]) << 16)
                              | (static_cast<std::uint32_t>(last_vertex[k + 3]) << 24);
            for (std::uint32_t i = 0; i < vertex_count; ++i) {
                const std::uint32_t raw =
                    static_cast<std::uint32_t>(buffer[i])
                    | (static_cast<std::uint32_t>(buffer[aligned + i]) << 8)
                    | (static_cast<std::uint32_t>(buffer[2u * aligned + i]) << 16)
                    | (static_cast<std::uint32_t>(buffer[3u * aligned + i]) << 24);
                const std::uint32_t v = rotate_left(raw, rotation) ^ p;
                std::memcpy(output + static_cast<std::size_t>(i) * vertex_size + k,
                            &v, sizeof(v));
                p = v;
            }
        }
        if (vertex_count > 0) {
            std::memcpy(last_vertex + k,
                        output + static_cast<std::size_t>(vertex_count - 1) * vertex_size
                            + k,
                        4);
        }
    }
    return true;
}

bool meshopt_vertex_impl(const std::uint8_t* source, std::size_t source_size,
                         std::uint32_t vertex_count, std::uint32_t vertex_size,
                         std::uint8_t* destination,
                         std::size_t destination_size,
                         std::uint64_t needed_mask) noexcept {
    if (source == nullptr || destination == nullptr || vertex_count == 0
        || vertex_count > kMaxVertices || vertex_size == 0 || vertex_size > 256
        || (vertex_size % 4) != 0) {
        return false;
    }
    const std::size_t needed = static_cast<std::size_t>(vertex_count) * vertex_size;
    if (needed > kMaxDecodedBufferBytes || destination_size < needed || source_size < 1) {
        return false;
    }
    if ((source[0] & 0xF0) != 0xA0) {
        return false;
    }
    const int version = source[0] & 0x0F;
    if (version > 1) {
        return false;
    }
    const std::uint32_t tail = vertex_size + (version == 0 ? 0 : vertex_size / 4);
    const std::uint32_t tail_pad =
        tail < (version == 0 ? 32u : 24u) ? (version == 0 ? 32u : 24u) : tail;
    if (source_size < 1 + tail_pad) {
        return false;
    }
    const std::uint8_t* end = source + source_size;
    const std::uint8_t* pointer = source + 1;
    std::uint8_t last_vertex[256] = {};
    std::memcpy(last_vertex, end - tail, vertex_size);
    const std::uint8_t* channels = version == 0 ? nullptr : end - tail + vertex_size;

    const std::uint32_t block_size =
        std::min<std::uint32_t>(kVertexBlockMax,
                                (kVertexBlockBytes / vertex_size) & ~(kByteGroup - 1));
    std::uint32_t offset = 0;
    while (offset < vertex_count) {
        const std::uint32_t count = std::min(block_size, vertex_count - offset);
        if (!decode_vertex_block(pointer, end,
                                 destination + static_cast<std::size_t>(offset) * vertex_size,
                                 count, vertex_size, last_vertex, channels, version,
                                 needed_mask)) {
            return false;
        }
        offset += count;
    }
    return static_cast<std::size_t>(end - pointer) == tail_pad;
}

// ---------------------------------------------------------------------------
// MeshOptimizer index codec.
// ---------------------------------------------------------------------------

void push_edge(std::array<std::pair<std::uint32_t, std::uint32_t>, 16>& fifo,
               int& offset, std::uint32_t a, std::uint32_t b) noexcept {
    fifo[static_cast<std::size_t>(offset)] = {a, b};
    offset = (offset + 1) & 15;
}

void push_vertex(std::array<std::uint32_t, 16>& fifo, int& offset,
                 std::uint32_t value, bool condition = true) noexcept {
    fifo[static_cast<std::size_t>(offset)] = value;
    offset = (offset + (condition ? 1 : 0)) & 15;
}

bool decode_vbyte(const std::uint8_t* data, std::size_t size,
                  std::size_t& position, std::uint32_t& value) noexcept {
    if (position >= size) {
        return false;
    }
    std::uint32_t lead = data[position++];
    if (lead < 128) {
        value = lead;
        return true;
    }
    std::uint32_t result = lead & 127u;
    int shift = 7;
    for (int i = 0; i < 4; ++i) {
        if (position >= size) {
            return false;
        }
        const std::uint32_t group = data[position++];
        result |= (group & 127u) << shift;
        shift += 7;
        if (group < 128) {
            break;
        }
    }
    value = result;
    return true;
}

bool decode_index_value(const std::uint8_t* data, std::size_t size,
                        std::size_t& position, std::uint32_t last,
                        std::uint32_t& value) noexcept {
    std::uint32_t raw = 0;
    if (!decode_vbyte(data, size, position, raw)) {
        return false;
    }
    const std::uint32_t delta = (raw >> 1) ^ (0u - (raw & 1u));
    value = last + delta;
    return true;
}

bool meshopt_index_impl(const std::uint8_t* source, std::size_t source_size,
                        std::uint32_t index_count, std::uint32_t index_size,
                        std::uint32_t* destination,
                        std::size_t destination_count) noexcept {
    if (source == nullptr || destination == nullptr || index_count == 0
        || index_count > kMaxIndices || (index_count % 3) != 0
        || (index_size != 2 && index_size != 4)
        || destination_count < index_count) {
        return false;
    }
    const std::size_t data_offset = 1 + index_count / 3;
    if (source_size < data_offset + 16) {
        return false;
    }
    if ((source[0] & 0xF0) != 0xE0) {
        return false;
    }
    const int version = source[0] & 0x0F;
    if (version > 1) {
        return false;
    }

    std::array<std::pair<std::uint32_t, std::uint32_t>, 16> edges{};
    std::array<std::uint32_t, 16> vertices{};
    int edge_offset = 0;
    int vertex_offset = 0;
    std::uint32_t next = 0;
    std::uint32_t last = 0;
    const std::uint32_t fecmax = version >= 1 ? 13u : 15u;

    const std::uint8_t* code = source + 1;
    const std::uint8_t* body = source + data_offset;
    const std::size_t body_size = source_size - data_offset;
    std::size_t position = 0;
    const std::size_t safe_end = body_size - 16;
    const std::uint8_t* codeaux_table = body + safe_end;
    std::size_t output = 0;

    for (std::size_t triangle = 0; triangle < index_count / 3; ++triangle) {
        const std::uint8_t code_tri = code[triangle];
        std::uint32_t a = 0;
        std::uint32_t b = 0;
        std::uint32_t c = 0;
        if (code_tri < 0xF0) {
            const std::uint32_t fe = code_tri >> 4;
            a = edges[static_cast<std::size_t>((edge_offset - 1 - static_cast<int>(fe)) & 15)].first;
            b = edges[static_cast<std::size_t>((edge_offset - 1 - static_cast<int>(fe)) & 15)].second;
            const std::uint32_t fec = code_tri & 15;
            if (fec < fecmax) {
                c = fec == 0
                        ? next
                        : vertices[static_cast<std::size_t>(
                              (vertex_offset - 1 - static_cast<int>(fec)) & 15)];
                const bool zero = fec == 0;
                next += zero ? 1u : 0u;
                push_vertex(vertices, vertex_offset, c, zero);
            } else {
                if (position > safe_end) {
                    return false;
                }
                if (fec != 15) {
                    c = last + (fec * 2 - 27);
                    last = c;
                } else if (!decode_index_value(body, safe_end, position, last, c)) {
                    return false;
                }
                last = c;
                push_vertex(vertices, vertex_offset, c);
            }
            push_edge(edges, edge_offset, c, b);
            push_edge(edges, edge_offset, a, c);
        } else if (code_tri < 0xFE) {
            const std::uint8_t codeaux = codeaux_table[code_tri & 15];
            const std::uint32_t feb = codeaux >> 4;
            const std::uint32_t fec = codeaux & 15;
            a = next++;
            const std::uint32_t bf =
                vertices[static_cast<std::size_t>((vertex_offset - static_cast<int>(feb)) & 15)];
            b = feb == 0 ? next : bf;
            const bool feb0 = feb == 0;
            next += feb0 ? 1u : 0u;
            const std::uint32_t cf =
                vertices[static_cast<std::size_t>((vertex_offset - static_cast<int>(fec)) & 15)];
            c = fec == 0 ? next : cf;
            const bool fec0 = fec == 0;
            next += fec0 ? 1u : 0u;
            push_vertex(vertices, vertex_offset, a);
            push_vertex(vertices, vertex_offset, b, feb0);
            push_vertex(vertices, vertex_offset, c, fec0);
            push_edge(edges, edge_offset, b, a);
            push_edge(edges, edge_offset, c, b);
            push_edge(edges, edge_offset, a, c);
        } else {
            if (position >= safe_end) {
                return false;
            }
            const std::uint8_t codeaux = body[position++];
            const std::uint32_t fea = code_tri == 0xFE ? 0u : 15u;
            const std::uint32_t feb = codeaux >> 4;
            const std::uint32_t fec = codeaux & 15;
            if (codeaux == 0) {
                next = 0;
            }
            a = fea == 0 ? next++ : 0u;
            b = feb == 0
                    ? next++
                    : vertices[static_cast<std::size_t>(
                          (vertex_offset - static_cast<int>(feb)) & 15)];
            c = fec == 0
                    ? next++
                    : vertices[static_cast<std::size_t>(
                          (vertex_offset - static_cast<int>(fec)) & 15)];
            if (fea == 15) {
                if (!decode_index_value(body, safe_end, position, last, a)) {
                    return false;
                }
                last = a;
            }
            if (feb == 15) {
                if (!decode_index_value(body, safe_end, position, last, b)) {
                    return false;
                }
                last = b;
            }
            if (fec == 15) {
                if (!decode_index_value(body, safe_end, position, last, c)) {
                    return false;
                }
                last = c;
            }
            push_vertex(vertices, vertex_offset, a);
            push_vertex(vertices, vertex_offset, b, feb == 0 || feb == 15);
            push_vertex(vertices, vertex_offset, c, fec == 0 || fec == 15);
            push_edge(edges, edge_offset, b, a);
            push_edge(edges, edge_offset, c, b);
            push_edge(edges, edge_offset, a, c);
        }
        if (output + 3 > destination_count) {
            return false;
        }
        destination[output++] = a;
        destination[output++] = b;
        destination[output++] = c;
    }
    if (position != safe_end) {
        return false;
    }
    return output == index_count;
}

// ---------------------------------------------------------------------------
// Binary KV3 (versions 4 and 5) and a small value tree.
// ---------------------------------------------------------------------------

struct Kv3Value {
    enum class Type : std::uint8_t {
        Null,
        Bool,
        Int,
        UInt,
        Double,
        String,
        Blob,
        Array,
        Object,
    };

    Type type = Type::Null;
    bool boolean = false;
    std::int64_t integer = 0;
    double number = 0.0;
    std::string_view string;
    std::vector<Kv3Value> items;
    std::vector<std::string_view> keys;
    std::vector<Kv3Value> values;

    const Kv3Value* member(std::string_view name) const noexcept {
        if (type != Type::Object) {
            return nullptr;
        }
        for (std::size_t i = 0; i < keys.size() && i < values.size(); ++i) {
            if (keys[i] == name) {
                return &values[i];
            }
        }
        return nullptr;
    }
    bool as_number(double& out) const noexcept {
        switch (type) {
            case Type::Bool:
                out = boolean ? 1.0 : 0.0;
                return true;
            case Type::Int:
            case Type::UInt:
                out = static_cast<double>(integer);
                return true;
            case Type::Double:
                out = number;
                return true;
            default:
                return false;
        }
    }
    bool as_int(std::int64_t& out) const noexcept {
        double value = 0.0;
        if (!as_number(value)) {
            return false;
        }
        if (!std::isfinite(value) || value < static_cast<double>(std::numeric_limits<std::int32_t>::min())
            || value > static_cast<double>(std::numeric_limits<std::int32_t>::max())) {
            return false;
        }
        out = static_cast<std::int64_t>(value);
        return true;
    }
    bool as_bool(bool& out) const noexcept {
        if (type == Type::Bool) {
            out = boolean;
            return true;
        }
        std::int64_t value = 0;
        if (!as_int(value)) {
            return false;
        }
        out = value != 0;
        return true;
    }
};

struct Lane {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    std::size_t pos = 0;

    bool take(std::size_t count, const std::uint8_t*& out) noexcept {
        if (count > size - pos) {
            return false;
        }
        out = data + pos;
        pos += count;
        return true;
    }
    bool align(std::size_t alignment) noexcept {
        const std::size_t aligned = (pos + alignment - 1) & ~(alignment - 1);
        if (aligned < pos || aligned > size) {
            return false;
        }
        pos = aligned;
        return true;
    }
};

using Lanes = std::array<Lane, 4>;

bool lane_u8(Lane& lane, std::uint8_t& value) noexcept {
    const std::uint8_t* p = nullptr;
    if (!lane.take(1, p)) {
        return false;
    }
    value = *p;
    return true;
}
bool lane_u16(Lane& lane, std::uint16_t& value) noexcept {
    const std::uint8_t* p = nullptr;
    if (!lane.take(2, p)) {
        return false;
    }
    value = static_cast<std::uint16_t>(p[0] | (p[1] << 8));
    return true;
}
bool lane_u32(Lane& lane, std::uint32_t& value) noexcept {
    const std::uint8_t* p = nullptr;
    if (!lane.take(4, p)) {
        return false;
    }
    value = static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8)
            | (static_cast<std::uint32_t>(p[2]) << 16)
            | (static_cast<std::uint32_t>(p[3]) << 24);
    return true;
}
bool lane_u64(Lane& lane, std::uint64_t& value) noexcept {
    std::uint32_t low = 0;
    std::uint32_t high = 0;
    if (!lane_u32(lane, low) || !lane_u32(lane, high)) {
        return false;
    }
    value = static_cast<std::uint64_t>(low) | (static_cast<std::uint64_t>(high) << 32);
    return true;
}

class Kv3Parser {
public:
    bool parse(const std::uint8_t* data, std::size_t size) noexcept {
        if (data == nullptr || size < 32 || size > kMaxResourceBytes) {
            return false;
        }
        const std::uint32_t magic = read_u32_at(data, size, 0);
        if ((magic & 0xFFFFFF00u) != 0x4B563300u) {
            return false;
        }
        version_ = static_cast<int>(magic & 0xFF);
        if (version_ != 4 && version_ != 5) {
            return false;
        }
        Span span{data, size, 20};  // magic + 16-byte format GUID
        std::uint32_t method = 0;
        if (!span.u32(method) || (method != 0 && method != 1)) {
            return false;
        }
        std::uint16_t dictionary = 0;
        std::uint16_t frame_size = 0;
        if (!span.u16(dictionary) || !span.u16(frame_size) || dictionary != 0) {
            return false;
        }
        if (method == 1 && frame_size != 16384) {
            return false;
        }
        std::int32_t count1 = 0;
        std::int32_t count4 = 0;
        std::int32_t count8 = 0;
        std::int32_t count_types = 0;
        std::uint16_t count_objects = 0;
        std::uint16_t count_arrays = 0;
        std::int32_t size_total = 0;
        std::int32_t size_compressed_total = 0;
        std::int32_t count_blocks = 0;
        std::int32_t size_blobs = 0;
        if (!span.i32(count1) || !span.i32(count4) || !span.i32(count8)
            || !span.i32(count_types) || !span.u16(count_objects)
            || !span.u16(count_arrays) || !span.i32(size_total)
            || !span.i32(size_compressed_total) || !span.i32(count_blocks)
            || !span.i32(size_blobs)) {
            return false;
        }
        std::int32_t count2 = 0;
        std::int32_t size_block_sizes = 0;
        if (!span.i32(count2) || !span.i32(size_block_sizes)) {
            return false;
        }
        if (count1 < 0 || count2 < 0 || count4 < 0 || count8 < 0 || count_types < 0
            || size_total < 0 || size_total > static_cast<std::int32_t>(kMaxDecodedBufferBytes)
            || size_compressed_total < 0 || count_blocks < 0 || count_blocks > 4096
            || size_blobs < 0 || size_block_sizes < 0) {
            return false;
        }
        if (static_cast<std::uint64_t>(count1) + static_cast<std::uint64_t>(count2) * 2
                + static_cast<std::uint64_t>(count4) * 4
                + static_cast<std::uint64_t>(count8) * 8
            > kMaxDecodedBufferBytes) {
            return false;
        }

        std::int32_t unc1 = size_total;
        std::int32_t comp1 = size_compressed_total;
        std::int32_t unc2 = 0;
        std::int32_t comp2 = 0;
        std::int32_t count1b2 = 0;
        std::int32_t count2b2 = 0;
        std::int32_t count4b2 = 0;
        std::int32_t count8b2 = 0;
        std::int32_t count_objects_b2 = 0;
        if (version_ == 5) {
            std::int32_t ignored = 0;
            if (!span.i32(unc1) || !span.i32(comp1) || !span.i32(unc2)
                || !span.i32(comp2) || !span.i32(count1b2) || !span.i32(count2b2)
                || !span.i32(count4b2) || !span.i32(count8b2) || !span.i32(ignored)
                || !span.i32(count_objects_b2) || !span.i32(ignored)
                || !span.i32(ignored)) {
                return false;
            }
            if (unc1 < 0 || unc2 < 0 || comp1 < 0 || comp2 < 0 || count1b2 < 0
                || count2b2 < 0 || count4b2 < 0 || count8b2 < 0
                || count_objects_b2 < 0) {
                return false;
            }
            if (static_cast<std::uint64_t>(unc1) + static_cast<std::uint64_t>(unc2)
                > kMaxDecodedBufferBytes) {
                return false;
            }
            if (static_cast<std::uint64_t>(count1b2)
                    + static_cast<std::uint64_t>(count2b2) * 2
                    + static_cast<std::uint64_t>(count4b2) * 4
                    + static_cast<std::uint64_t>(count8b2) * 8
                > kMaxDecodedBufferBytes) {
                return false;
            }
        }

        const std::int64_t encoded1 = method == 0 ? unc1 : comp1;
        const std::int64_t encoded2 = method == 0 ? unc2 : comp2;
        if (encoded1 < 0 || encoded2 < 0
            || static_cast<std::uint64_t>(encoded1) + static_cast<std::uint64_t>(encoded2)
                   > static_cast<std::uint64_t>(size - span.pos)) {
            return false;
        }
        const std::uint8_t* payload = data + span.pos;
        buffer1_.assign(static_cast<std::size_t>(unc1), 0);
        buffer2_.assign(static_cast<std::size_t>(unc2), 0);
        if (method == 0) {
            if (unc1 > 0) {
                std::memcpy(buffer1_.data(), payload, static_cast<std::size_t>(unc1));
            }
            if (unc2 > 0) {
                std::memcpy(buffer2_.data(), payload + unc1,
                            static_cast<std::size_t>(unc2));
            }
        } else {
            if (unc1 > 0
                && !lz4_decompress_impl(payload, static_cast<std::size_t>(comp1),
                                        buffer1_.data(),
                                        static_cast<std::size_t>(unc1))) {
                return false;
            }
            if (unc2 > 0
                && !lz4_decompress_impl(payload + comp1,
                                        static_cast<std::size_t>(comp2),
                                        buffer2_.data(),
                                        static_cast<std::size_t>(unc2))) {
                return false;
            }
        }

        if (version_ == 4) {
            if (!build_v4_lanes(count1, count2, count4, count8, count_types,
                                count_blocks, buffer1_.data(), buffer1_.size())) {
                return false;
            }
        } else {
            if (!build_v5_lanes(count1, count2, count4, count8, count_types,
                                count_blocks, count1b2, count2b2, count4b2,
                                count8b2, count_objects_b2, buffer1_.data(),
                                buffer1_.size(), buffer2_.data(), buffer2_.size())) {
                return false;
            }
        }

        std::uint8_t kind = 0;
        if (!next_type(kind)) {
            return false;
        }
        if (lod_only_) {
            return read_lod_root(kind);
        }
        return read_value(kind, 0, main_lanes_, root_);
    }

    bool parse_lod_masks(const std::uint8_t* data, std::size_t size) noexcept {
        lod_only_ = true;
        return parse(data, size);
    }

    const std::vector<std::uint32_t>& lod_masks() const noexcept {
        return lod_masks_;
    }

    const Kv3Value& root() const noexcept { return root_; }

private:
    bool build_v4_lanes(std::int32_t count1, std::int32_t count2,
                        std::int32_t count4, std::int32_t count8,
                        std::int32_t count_types, std::int32_t count_blocks,
                        std::uint8_t* buffer, std::size_t buffer_size) noexcept {
        std::size_t offset = 0;
        auto take = [&](std::size_t bytes, Lane& lane) {
            if (bytes > buffer_size - offset) {
                return false;
            }
            lane = {buffer + offset, bytes, 0};
            offset += bytes;
            return true;
        };
        auto align = [&](std::size_t alignment) {
            const std::size_t aligned = (offset + alignment - 1) & ~(alignment - 1);
            if (aligned < offset || aligned > buffer_size) {
                return false;
            }
            offset = aligned;
            return true;
        };
        if (!take(static_cast<std::size_t>(count1), main_lanes_[0])) {
            return false;
        }
        if (count2 > 0) {
            if (!align(2) || !take(static_cast<std::size_t>(count2) * 2, main_lanes_[1])) {
                return false;
            }
        }
        if (count4 > 0) {
            if (!align(4) || !take(static_cast<std::size_t>(count4) * 4, main_lanes_[2])) {
                return false;
            }
        }
        if (count8 > 0) {
            if (!align(8) || !take(static_cast<std::size_t>(count8) * 8, main_lanes_[3])) {
                return false;
            }
        } else if (!align(8)) {
            return false;
        }
        if (count4 < 1) {
            return false;
        }
        std::int32_t string_count = 0;
        std::memcpy(&string_count, main_lanes_[2].data, sizeof(string_count));
        if (string_count < 0 || string_count > 1'000'000) {
            return false;
        }
        main_lanes_[2].data += 4;
        main_lanes_[2].size -= 4;
        const std::size_t strings_start = offset;
        std::size_t strings_bytes = 0;
        for (std::int32_t i = 0; i < string_count; ++i) {
            const std::size_t available = buffer_size - offset;
            if (available == 0) {
                return false;
            }
            const std::uint8_t* begin = buffer + offset;
            const void* nul = std::memchr(begin, 0, available);
            if (nul == nullptr) {
                return false;
            }
            const std::size_t length =
                static_cast<const std::uint8_t*>(nul) - begin;
            strings_.push_back({static_cast<std::uint32_t>(offset),
                                static_cast<std::uint32_t>(length)});
            offset += length + 1;
            strings_bytes += length + 1;
        }
        if (static_cast<std::size_t>(count_types) < strings_bytes) {
            return false;
        }
        const std::size_t types_length =
            static_cast<std::size_t>(count_types) - strings_bytes;
        if (types_length > buffer_size - offset) {
            return false;
        }
        types_ = {buffer + offset, types_length, 0};
        offset += types_length;
        if (count_blocks == 0) {
            if (buffer_size - offset < 4
                || read_u32_at(buffer, buffer_size, offset) != 0xFFEEDD00u) {
                return false;
            }
            offset += 4;
        }
        (void)strings_start;
        aux_lanes_ = main_lanes_;
        object_lengths_ = main_lanes_[2];
        return true;
    }

    bool build_v5_lanes(std::int32_t count1, std::int32_t count2,
                        std::int32_t count4, std::int32_t count8,
                        std::int32_t count_types, std::int32_t count_blocks,
                        std::int32_t count1b2, std::int32_t count2b2,
                        std::int32_t count4b2, std::int32_t count8b2,
                        std::int32_t count_objects_b2, std::uint8_t* buffer1,
                        std::size_t buffer1_size, std::uint8_t* buffer2,
                        std::size_t buffer2_size) noexcept {
        std::size_t offset = 0;
        auto take = [&](std::uint8_t* buffer, std::size_t size, std::size_t bytes,
                        Lane& lane) {
            if (bytes > size - offset) {
                return false;
            }
            lane = {buffer + offset, bytes, 0};
            offset += bytes;
            return true;
        };
        auto align = [&](std::size_t size, std::size_t alignment) {
            const std::size_t aligned = (offset + alignment - 1) & ~(alignment - 1);
            if (aligned < offset || aligned > size) {
                return false;
            }
            offset = aligned;
            return true;
        };
        if (!take(buffer1, buffer1_size, static_cast<std::size_t>(count1),
                  aux_lanes_[0])) {
            return false;
        }
        if (count2 > 0) {
            if (!align(buffer1_size, 2)
                || !take(buffer1, buffer1_size, static_cast<std::size_t>(count2) * 2,
                         aux_lanes_[1])) {
                return false;
            }
        }
        if (count4 > 0) {
            if (!align(buffer1_size, 4)
                || !take(buffer1, buffer1_size, static_cast<std::size_t>(count4) * 4,
                         aux_lanes_[2])) {
                return false;
            }
        }
        if (count8 > 0) {
            if (!align(buffer1_size, 8)
                || !take(buffer1, buffer1_size, static_cast<std::size_t>(count8) * 8,
                         aux_lanes_[3])) {
                return false;
            }
        }
        if (count4 < 1) {
            return false;
        }
        std::int32_t string_count = 0;
        std::memcpy(&string_count, aux_lanes_[2].data, sizeof(string_count));
        if (string_count < 0 || string_count > 1'000'000) {
            return false;
        }
        aux_lanes_[2].data += 4;
        aux_lanes_[2].size -= 4;
        std::size_t string_offset = 0;
        for (std::int32_t i = 0; i < string_count; ++i) {
            const std::size_t available = aux_lanes_[0].size - string_offset;
            if (available == 0) {
                return false;
            }
            const std::uint8_t* begin = aux_lanes_[0].data + string_offset;
            const void* nul = std::memchr(begin, 0, available);
            if (nul == nullptr) {
                return false;
            }
            const std::size_t length =
                static_cast<const std::uint8_t*>(nul) - begin;
            strings_.push_back(
                {static_cast<std::uint32_t>((begin - buffer1)),
                 static_cast<std::uint32_t>(length)});
            string_offset += length + 1;
        }

        offset = 0;
        if (!take(buffer2, buffer2_size,
                  static_cast<std::size_t>(count_objects_b2) * 4,
                  object_lengths_)) {
            return false;
        }
        if (!take(buffer2, buffer2_size, static_cast<std::size_t>(count1b2),
                  main_lanes_[0])) {
            return false;
        }
        if (count2b2 > 0) {
            if (!align(buffer2_size, 2)
                || !take(buffer2, buffer2_size, static_cast<std::size_t>(count2b2) * 2,
                         main_lanes_[1])) {
                return false;
            }
        }
        if (count4b2 > 0) {
            if (!align(buffer2_size, 4)
                || !take(buffer2, buffer2_size, static_cast<std::size_t>(count4b2) * 4,
                         main_lanes_[2])) {
                return false;
            }
        }
        if (count8b2 > 0) {
            if (!align(buffer2_size, 8)
                || !take(buffer2, buffer2_size, static_cast<std::size_t>(count8b2) * 8,
                         main_lanes_[3])) {
                return false;
            }
        }
        if (static_cast<std::size_t>(count_types) > buffer2_size - offset) {
            return false;
        }
        types_ = {buffer2 + offset, static_cast<std::size_t>(count_types), 0};
        offset += static_cast<std::size_t>(count_types);
        if (count_blocks == 0) {
            if (buffer2_size - offset < 4
                || read_u32_at(buffer2, buffer2_size, offset) != 0xFFEEDD00u) {
                return false;
            }
            offset += 4;
        } else {
            const std::size_t lengths =
                static_cast<std::size_t>(count_blocks) * 4;
            if (lengths > buffer2_size - offset) {
                return false;
            }
            offset += lengths;
            if (buffer2_size - offset < 4
                || read_u32_at(buffer2, buffer2_size, offset) != 0xFFEEDD00u) {
                return false;
            }
            offset += 4;
        }
        return true;
    }

    bool next_type(std::uint8_t& type) noexcept {
        if (types_.pos >= types_.size) {
            return false;
        }
        std::uint8_t raw = types_.data[types_.pos++];
        if (version_ >= 3) {
            if ((raw & 0x80) != 0) {
                if (types_.pos >= types_.size) {
                    return false;
                }
                ++types_.pos;
            }
            if ((raw & 0x40) != 0) {
                if (types_.pos >= types_.size) {
                    return false;
                }
                ++types_.pos;
            }
            raw &= 0x3F;
        } else {
            raw &= 0x7F;
        }
        type = raw;
        return true;
    }

    std::string_view string_value(std::int32_t id) const noexcept {
        if (id < 0 || static_cast<std::size_t>(id) >= strings_.size()) {
            return {};
        }
        const auto& entry = strings_[static_cast<std::size_t>(id)];
        return {reinterpret_cast<const char*>(buffer1_.data() + entry.first),
                entry.second};
    }

    bool read_lod_root(std::uint8_t kind) noexcept {
        if (kind != 9) {
            return false;
        }
        std::uint32_t count = 0;
        if (version_ == 5) {
            if (!lane_u32(object_lengths_, count)) {
                return false;
            }
        } else if (!lane_u32(main_lanes_[2], count)) {
            return false;
        }
        if (count > kMaxKv3Nodes) {
            return false;
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint32_t id = 0;
            if (!lane_u32(main_lanes_[2], id)) {
                return false;
            }
            const std::string_view name =
                string_value(static_cast<std::int32_t>(id));
            std::uint8_t subtype = 0;
            if (!next_type(subtype)) {
                return false;
            }
            if (name == "m_refLODGroupMasks") {
                Kv3Value value;
                if (!read_value(subtype, 1, main_lanes_, value)) {
                    return false;
                }
                if (value.type == Kv3Value::Type::Array) {
                    lod_masks_.reserve(value.items.size());
                    for (const Kv3Value& item : value.items) {
                        std::int64_t number = 0;
                        lod_masks_.push_back(
                            item.as_int(number) && number > 0
                                ? static_cast<std::uint32_t>(number)
                                : 0u);
                    }
                }
            } else if (!skip_value(subtype, 1, main_lanes_)) {
                return false;
            }
        }
        return true;
    }

    bool skip_value(std::uint8_t kind, std::uint32_t depth,
                    Lanes& lane) noexcept {
        if (depth > kMaxDepth || ++node_count_ > kMaxKv3Nodes) {
            return false;
        }
        switch (kind) {
            case 1:
            case 13:
            case 14:
            case 15:
            case 16:
            case 17:
            case 18:
            case 26:
            case 27:
                return true;
            case 2: {
                std::uint8_t value = 0;
                return lane_u8(lane[0], value);
            }
            case 3:
            case 4:
            case 5: {
                std::uint64_t value = 0;
                return lane_u64(lane[3], value);
            }
            case 6: {
                std::uint32_t id = 0;
                return lane_u32(main_lanes_[2], id);
            }
            case 7:
                ++blob_count_;
                return true;
            case 8: {
                std::uint32_t count = 0;
                if (!lane_u32(main_lanes_[2], count) || count > kMaxKv3Nodes) {
                    return false;
                }
                for (std::uint32_t i = 0; i < count; ++i) {
                    std::uint8_t subtype = 0;
                    if (!next_type(subtype)
                        || !skip_value(subtype, depth + 1, main_lanes_)) {
                        return false;
                    }
                }
                return true;
            }
            case 9: {
                std::uint32_t count = 0;
                if (version_ == 5) {
                    if (!lane_u32(object_lengths_, count)) {
                        return false;
                    }
                } else if (!lane_u32(main_lanes_[2], count)) {
                    return false;
                }
                if (count > kMaxKv3Nodes) {
                    return false;
                }
                for (std::uint32_t i = 0; i < count; ++i) {
                    std::uint32_t id = 0;
                    std::uint8_t subtype = 0;
                    if (!lane_u32(main_lanes_[2], id)
                        || !next_type(subtype)
                        || !skip_value(subtype, depth + 1, main_lanes_)) {
                        return false;
                    }
                }
                return true;
            }
            case 10: {
                std::uint32_t count = 0;
                std::uint8_t subtype = 0;
                if (!lane_u32(main_lanes_[2], count) || count > kMaxKv3Nodes
                    || !next_type(subtype)) {
                    return false;
                }
                for (std::uint32_t i = 0; i < count; ++i) {
                    if (!skip_value(subtype, depth + 1, main_lanes_)) {
                        return false;
                    }
                }
                return true;
            }
            case 11:
            case 12:
            case 19: {
                std::uint32_t value = 0;
                return lane_u32(lane[2], value);
            }
            case 20:
            case 21: {
                std::uint16_t value = 0;
                return lane_u16(lane[1], value);
            }
            case 22:
            case 23: {
                std::uint8_t value = 0;
                return lane_u8(lane[0], value);
            }
            case 24:
            case 25: {
                std::uint8_t count = 0;
                std::uint8_t subtype = 0;
                if (!lane_u8(main_lanes_[0], count) || !next_type(subtype)) {
                    return false;
                }
                Lanes& element = kind == 25 ? aux_lanes_ : main_lanes_;
                for (std::uint32_t i = 0; i < count; ++i) {
                    if (!skip_value(subtype, depth + 1, element)) {
                        return false;
                    }
                }
                return true;
            }
            default:
                return false;
        }
    }

    bool read_value(std::uint8_t kind, std::uint32_t depth, Lanes& lane,
                    Kv3Value& out) noexcept {
        if (depth > kMaxDepth || ++node_count_ > kMaxKv3Nodes) {
            return false;
        }
        switch (kind) {
            case 1:  // NULL
                out.type = Kv3Value::Type::Null;
                return true;
            case 2: {  // BOOLEAN
                std::uint8_t value = 0;
                if (!lane_u8(lane[0], value)) {
                    return false;
                }
                out.type = Kv3Value::Type::Bool;
                out.boolean = value != 0;
                return true;
            }
            case 3: {  // INT64
                std::uint64_t value = 0;
                if (!lane_u64(lane[3], value)) {
                    return false;
                }
                out.type = Kv3Value::Type::Int;
                out.integer = static_cast<std::int64_t>(value);
                return true;
            }
            case 4: {  // UINT64
                std::uint64_t value = 0;
                if (!lane_u64(lane[3], value)) {
                    return false;
                }
                out.type = Kv3Value::Type::UInt;
                out.integer = static_cast<std::int64_t>(value);
                return true;
            }
            case 5: {  // DOUBLE
                std::uint64_t bits = 0;
                if (!lane_u64(lane[3], bits)) {
                    return false;
                }
                double value = 0.0;
                std::memcpy(&value, &bits, sizeof(value));
                out.type = Kv3Value::Type::Double;
                out.number = value;
                return true;
            }
            case 6: {  // STRING
                std::uint32_t id = 0;
                if (!lane_u32(main_lanes_[2], id)) {
                    return false;
                }
                out.type = Kv3Value::Type::String;
                out.string = string_value(static_cast<std::int32_t>(id));
                return true;
            }
            case 7:  // BINARY_BLOB
                out.type = Kv3Value::Type::Blob;
                ++blob_count_;
                return true;
            case 8: {  // ARRAY
                std::uint32_t count = 0;
                if (!lane_u32(main_lanes_[2], count)
                    || count > kMaxKv3Nodes - node_count_) {
                    return false;
                }
                out.type = Kv3Value::Type::Array;
                out.items.clear();
                out.items.reserve(std::min<std::uint32_t>(count, 256u));
                for (std::uint32_t i = 0; i < count; ++i) {
                    std::uint8_t subtype = 0;
                    out.items.emplace_back();
                    if (!next_type(subtype)
                        || !read_value(subtype, depth + 1, main_lanes_,
                                       out.items.back())) {
                        return false;
                    }
                }
                return true;
            }
            case 9: {  // OBJECT
                std::uint32_t count = 0;
                if (version_ == 5) {
                    if (!lane_u32(object_lengths_, count)) {
                        return false;
                    }
                } else if (!lane_u32(main_lanes_[2], count)) {
                    return false;
                }
                if (count > kMaxKv3Nodes - node_count_) {
                    return false;
                }
                out.type = Kv3Value::Type::Object;
                out.keys.clear();
                out.values.clear();
                const std::uint32_t initial = std::min<std::uint32_t>(count, 256u);
                out.keys.reserve(initial);
                out.values.reserve(initial);
                for (std::uint32_t i = 0; i < count; ++i) {
                    std::uint32_t id = 0;
                    if (!lane_u32(main_lanes_[2], id)) {
                        return false;
                    }
                    out.keys.push_back(string_value(static_cast<std::int32_t>(id)));
                    out.values.emplace_back();
                    std::uint8_t subtype = 0;
                    if (!next_type(subtype)
                        || !read_value(subtype, depth + 1, main_lanes_,
                                       out.values.back())) {
                        return false;
                    }
                }
                return true;
            }
            case 10: {  // ARRAY_TYPED
                std::uint32_t count = 0;
                if (!lane_u32(main_lanes_[2], count)
                    || count > kMaxKv3Nodes - node_count_) {
                    return false;
                }
                std::uint8_t subtype = 0;
                if (!next_type(subtype)) {
                    return false;
                }
                out.type = Kv3Value::Type::Array;
                out.items.clear();
                out.items.reserve(std::min<std::uint32_t>(count, 256u));
                for (std::uint32_t i = 0; i < count; ++i) {
                    out.items.emplace_back();
                    if (!read_value(subtype, depth + 1, main_lanes_,
                                    out.items.back())) {
                        return false;
                    }
                }
                return true;
            }
            case 11: {  // INT32
                std::uint32_t value = 0;
                if (!lane_u32(lane[2], value)) {
                    return false;
                }
                out.type = Kv3Value::Type::Int;
                out.integer = static_cast<std::int32_t>(value);
                return true;
            }
            case 12: {  // UINT32
                std::uint32_t value = 0;
                if (!lane_u32(lane[2], value)) {
                    return false;
                }
                out.type = Kv3Value::Type::UInt;
                out.integer = value;
                return true;
            }
            case 13:  // BOOLEAN_TRUE
                out.type = Kv3Value::Type::Bool;
                out.boolean = true;
                return true;
            case 14:  // BOOLEAN_FALSE
                out.type = Kv3Value::Type::Bool;
                out.boolean = false;
                return true;
            case 15:  // INT64_ZERO
                out.type = Kv3Value::Type::Int;
                out.integer = 0;
                return true;
            case 16:  // INT64_ONE
                out.type = Kv3Value::Type::Int;
                out.integer = 1;
                return true;
            case 17:  // DOUBLE_ZERO
                out.type = Kv3Value::Type::Double;
                out.number = 0.0;
                return true;
            case 18:  // DOUBLE_ONE
                out.type = Kv3Value::Type::Double;
                out.number = 1.0;
                return true;
            case 19: {  // FLOAT
                std::uint32_t bits = 0;
                if (!lane_u32(lane[2], bits)) {
                    return false;
                }
                float value = 0.0f;
                std::memcpy(&value, &bits, sizeof(value));
                out.type = Kv3Value::Type::Double;
                out.number = value;
                return true;
            }
            case 20: {  // INT16
                std::uint16_t value = 0;
                if (!lane_u16(lane[1], value)) {
                    return false;
                }
                out.type = Kv3Value::Type::Int;
                out.integer = static_cast<std::int16_t>(value);
                return true;
            }
            case 21: {  // UINT16
                std::uint16_t value = 0;
                if (!lane_u16(lane[1], value)) {
                    return false;
                }
                out.type = Kv3Value::Type::UInt;
                out.integer = value;
                return true;
            }
            case 22: {  // INT8
                std::uint8_t value = 0;
                if (!lane_u8(lane[0], value)) {
                    return false;
                }
                out.type = Kv3Value::Type::Int;
                out.integer = static_cast<std::int8_t>(value);
                return true;
            }
            case 23: {  // UINT8
                std::uint8_t value = 0;
                if (!lane_u8(lane[0], value)) {
                    return false;
                }
                out.type = Kv3Value::Type::UInt;
                out.integer = value;
                return true;
            }
            case 24:  // ARRAY_TYPE_BYTE_LENGTH
            case 25: {  // ARRAY_TYPE_AUXILIARY_BUFFER
                std::uint8_t count = 0;
                if (!lane_u8(main_lanes_[0], count)) {
                    return false;
                }
                std::uint8_t subtype = 0;
                if (!next_type(subtype)) {
                    return false;
                }
                out.type = Kv3Value::Type::Array;
                out.items.resize(count);
                Lanes& element_lanes = kind == 25 ? aux_lanes_ : main_lanes_;
                for (std::uint32_t i = 0; i < count; ++i) {
                    if (!read_value(subtype, depth + 1, element_lanes,
                                    out.items[i])) {
                        return false;
                    }
                }
                return true;
            }
            case 26:  // UINT32_ZERO
                out.type = Kv3Value::Type::UInt;
                out.integer = 0;
                return true;
            case 27:  // UINT32_ONE
                out.type = Kv3Value::Type::UInt;
                out.integer = 1;
                return true;
            default:
                return false;
        }
    }

    int version_ = 0;
    std::vector<std::uint8_t> buffer1_;
    std::vector<std::uint8_t> buffer2_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> strings_;
    Lanes main_lanes_{};
    Lanes aux_lanes_{};
    Span types_{};
    Lane object_lengths_{};
    Kv3Value root_{};
    std::uint32_t node_count_ = 0;
    std::uint32_t blob_count_ = 0;
    bool lod_only_ = false;
    std::vector<std::uint32_t> lod_masks_;
};

// ---------------------------------------------------------------------------
// Half floats, formats and the small model-scene description.
// ---------------------------------------------------------------------------

float half_to_float(std::uint16_t value) noexcept {
    const std::uint32_t sign = (value & 0x8000u) << 16;
    std::uint32_t exponent = (value >> 10) & 0x1Fu;
    std::uint32_t mantissa = value & 0x3FFu;
    std::uint32_t bits = 0;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else {
            exponent = 127 - 15 + 1;
            while ((mantissa & 0x400u) == 0) {
                mantissa <<= 1;
                --exponent;
            }
            mantissa &= 0x3FFu;
            bits = sign | (exponent << 23) | (mantissa << 13);
        }
    } else if (exponent == 0x1F) {
        bits = sign | 0x7F800000u | (mantissa << 13);
    } else {
        bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
    }
    float result = 0.0f;
    std::memcpy(&result, &bits, sizeof(result));
    return result;
}

enum class PositionFormat {
    Unsupported,
    Float3,
    Float4,
    Half4,
    Unorm4,
    Snorm4,
    Float2,
    Half2,
    Unorm2,
    Snorm2,
};

PositionFormat position_format(std::uint32_t format) noexcept {
    switch (format) {
        case 2:
            return PositionFormat::Float4;
        case 6:
            return PositionFormat::Float3;
        case 10:
            return PositionFormat::Half4;
        case 11:
            return PositionFormat::Unorm4;
        case 13:
            return PositionFormat::Snorm4;
        case 16:
            return PositionFormat::Float2;
        case 34:
            return PositionFormat::Half2;
        case 35:
            return PositionFormat::Unorm2;
        case 37:
            return PositionFormat::Snorm2;
        default:
            return PositionFormat::Unsupported;
    }
}

bool is_quantized(PositionFormat format) noexcept {
    return format == PositionFormat::Unorm4 || format == PositionFormat::Snorm4
           || format == PositionFormat::Unorm2 || format == PositionFormat::Snorm2;
}

enum class NormalFormat {
    Unsupported,
    Float3,
    PackedFrame,
    Byte4,
};

NormalFormat normal_format(std::uint32_t format) noexcept {
    switch (format) {
        case 6:
            return NormalFormat::Float3;
        case 42:
            return NormalFormat::PackedFrame;
        case 27:
        case 28:
            return NormalFormat::Byte4;
        default:
            return NormalFormat::Unsupported;
    }
}

struct Bounds {
    float min[3] = {std::numeric_limits<float>::infinity(),
                    std::numeric_limits<float>::infinity(),
                    std::numeric_limits<float>::infinity()};
    float max[3] = {-std::numeric_limits<float>::infinity(),
                    -std::numeric_limits<float>::infinity(),
                    -std::numeric_limits<float>::infinity()};
    bool valid = false;

    void add(const float point[3]) noexcept {
        for (int i = 0; i < 3; ++i) {
            if (!std::isfinite(point[i])) {
                return;
            }
            min[i] = std::min(min[i], point[i]);
            max[i] = std::max(max[i], point[i]);
        }
        valid = true;
    }
    void merge(const Bounds& other) noexcept {
        if (!other.valid) {
            return;
        }
        for (int i = 0; i < 3; ++i) {
            min[i] = std::min(min[i], other.min[i]);
            max[i] = std::max(max[i], other.max[i]);
        }
        valid = true;
    }
    bool finite() const noexcept {
        return valid && std::isfinite(min[0]) && std::isfinite(min[1])
               && std::isfinite(min[2]) && std::isfinite(max[0])
               && std::isfinite(max[1]) && std::isfinite(max[2]);
    }
};

struct Attribute {
    std::string_view name;
    std::uint32_t format = 0;
    std::uint32_t offset = 0;
    std::int64_t semantic = 0;
};

struct VertexBuffer {
    std::uint32_t count = 0;
    std::uint32_t stride = 0;
    std::vector<Attribute> attributes;
    std::unique_ptr<std::uint8_t[]> data;
    std::size_t data_size = 0;
    std::uint32_t decoded_count = 0;
    PositionFormat position = PositionFormat::Unsupported;
    std::uint32_t position_offset = 0;
    NormalFormat normal = NormalFormat::Unsupported;
    std::uint32_t normal_offset = 0;
    PositionFormat uv = PositionFormat::Unsupported;
    std::uint32_t uv_offset = 0;
    bool meshopt = false;

    static std::uint32_t format_byte_width(PositionFormat fmt) noexcept {
        switch (fmt) {
            case PositionFormat::Float3:
                return 12;
            case PositionFormat::Float4:
                return 16;
            case PositionFormat::Half4:
            case PositionFormat::Unorm4:
            case PositionFormat::Snorm4:
            case PositionFormat::Float2:
                return 8;
            case PositionFormat::Half2:
            case PositionFormat::Unorm2:
            case PositionFormat::Snorm2:
                return 4;
            default:
                return 0;
        }
    }

    bool finish_layout() noexcept {
        position = PositionFormat::Unsupported;
        normal = NormalFormat::Unsupported;
        uv = PositionFormat::Unsupported;
        for (const Attribute& attribute : attributes) {
            if (attribute.semantic != 0) {
                continue;
            }
            if (iequals(attribute.name, "POSITION")) {
                position = position_format(attribute.format);
                position_offset = attribute.offset;
            } else if (iequals(attribute.name, "NORMAL")) {
                normal = normal_format(attribute.format);
                normal_offset = attribute.offset;
            } else if (iequals(attribute.name, "TEXCOORD")) {
                uv = position_format(attribute.format);
                uv_offset = attribute.offset;
            }
        }
        const std::uint32_t width = format_byte_width(position);
        if (width == 0) {
            return false;
        }
        if (position_offset > stride || width > stride - position_offset) {
            return false;
        }
        if (normal != NormalFormat::Unsupported) {
            const std::uint32_t normal_width =
                normal == NormalFormat::Float3 ? 12u : 4u;
            if (normal_offset > stride || normal_width > stride - normal_offset) {
                normal = NormalFormat::Unsupported;
            }
        }
        if (uv != PositionFormat::Unsupported) {
            const std::uint32_t uv_width = format_byte_width(uv);
            if (uv_width == 0 || uv_offset > stride || uv_width > stride - uv_offset) {
                uv = PositionFormat::Unsupported;
            }
        }
        return true;
    }
};

std::uint64_t needed_vertex_mask(const VertexBuffer& buffer) noexcept {
    std::uint64_t mask = 0;
    auto add = [&](std::uint32_t offset, std::uint32_t width) {
        if (width == 0 || offset >= buffer.stride) {
            return;
        }
        const std::uint32_t end = std::min(buffer.stride, offset + width);
        for (std::uint32_t byte = offset & ~3u; byte < end; byte += 4) {
            mask |= 1ull << (byte / 4);
        }
    };
    add(buffer.position_offset, VertexBuffer::format_byte_width(buffer.position));
    if (buffer.uv != PositionFormat::Unsupported) {
        add(buffer.uv_offset, VertexBuffer::format_byte_width(buffer.uv));
    }
    if (mask == 0) {
        const std::uint32_t groups = buffer.stride / 4;
        mask = groups >= 64 ? ~0ull : ((1ull << groups) - 1ull);
    }
    return mask;
}

struct VertexDecodeJob {
    const std::uint8_t* source = nullptr;
    std::size_t source_size = 0;
    std::uint32_t count = 0;
    std::uint32_t stride = 0;
    std::uint64_t mask = 0;
    std::uint8_t* destination = nullptr;
    std::size_t destination_size = 0;
    std::size_t owner = 0;
    bool okay = false;
};

struct IndexBuffer {
    std::uint32_t count = 0;
    std::uint32_t size = 0;
    std::vector<std::uint32_t> values;
    bool meshopt = false;
};

struct DrawCall {
    std::uint32_t base_vertex = 0;
    std::uint32_t vertex_count = 0;
    std::uint32_t start_index = 0;
    std::uint32_t index_count = 0;
    std::uint32_t vertex_buffer = 0;
    std::uint32_t index_buffer = 0;
    std::string material;
    bool transparent = false;
};

struct MeshData {
    std::vector<VertexBuffer> vertex_buffers;
    std::vector<IndexBuffer> index_buffers;
    std::vector<DrawCall> draw_calls;
    std::vector<DrawCall> unfiltered_draw_calls;
    Bounds bounds;
    int level = 0;
};

struct Block {
    std::uint32_t tag = 0;
    std::size_t offset = 0;
    std::size_t size = 0;
};

bool parse_resource(const std::uint8_t* data, std::size_t size,
                    std::vector<Block>& blocks) noexcept {
    if (data == nullptr || size < 16 || size > kMaxResourceBytes) {
        return false;
    }
    const std::uint32_t file_size = read_u32_at(data, size, 0);
    const std::uint16_t header_version = read_u16_at(data, size, 4);
    const std::uint16_t version = read_u16_at(data, size, 6);
    if (file_size < 16 || file_size > size || header_version != 12) {
        return false;
    }
    const std::uint32_t block_offset = read_u32_at(data, size, 8);
    const std::uint32_t block_count = read_u32_at(data, size, 12);
    if (block_offset < 8 || block_count > kMaxBlocks) {
        return false;
    }
    const std::size_t directory = 8 + static_cast<std::size_t>(block_offset);
    if (directory < 8 || directory > file_size
        || static_cast<std::size_t>(block_count) * 12
               > static_cast<std::size_t>(file_size) - directory) {
        return false;
    }
    (void)version;
    blocks.clear();
    blocks.reserve(block_count);
    for (std::uint32_t i = 0; i < block_count; ++i) {
        const std::size_t entry = directory + static_cast<std::size_t>(i) * 12;
        const std::uint32_t tag = read_u32_at(data, file_size, entry);
        const std::uint32_t relative = read_u32_at(data, file_size, entry + 4);
        const std::uint32_t block_size = read_u32_at(data, file_size, entry + 8);
        const std::size_t absolute =
            entry + 4 + static_cast<std::size_t>(relative);
        if (absolute < entry + 4 || absolute > file_size
            || static_cast<std::size_t>(block_size)
                   > static_cast<std::size_t>(file_size) - absolute) {
            return false;
        }
        blocks.push_back({tag, absolute, block_size});
    }
    return true;
}

const Block* find_block(const std::vector<Block>& blocks, std::uint32_t tag,
                        std::size_t index = 0) noexcept {
    for (const Block& block : blocks) {
        if (block.tag == tag) {
            if (index == 0) {
                return &block;
            }
            --index;
        }
    }
    return nullptr;
}

bool decode_kv3_block(const std::uint8_t* data, std::size_t size,
                      const Block& block, Kv3Parser& parser) noexcept {
    if (block.offset > size || block.size > size - block.offset) {
        return false;
    }
    return parser.parse(data + block.offset, block.size);
}

bool kv_number(const Kv3Value* value, double& out) noexcept {
    return value != nullptr && value->as_number(out);
}

bool kv_int(const Kv3Value* value, std::int64_t& out) noexcept {
    return value != nullptr && value->as_int(out);
}

bool kv_bool(const Kv3Value* value, bool& out) noexcept {
    return value != nullptr && value->as_bool(out);
}

std::string_view kv_string(const Kv3Value* value) noexcept {
    if (value == nullptr || value->type != Kv3Value::Type::String) {
        return {};
    }
    return value->string;
}

const Kv3Value* kv_member(const Kv3Value& object, std::string_view name) noexcept {
    return object.member(name);
}

const Kv3Value* kv_first_member(const Kv3Value& object,
                                std::initializer_list<std::string_view> names) noexcept {
    for (std::string_view name : names) {
        if (const Kv3Value* value = object.member(name)) {
            return value;
        }
    }
    return nullptr;
}

bool read_bounds(const Kv3Value& mesh_kv, Bounds& bounds) noexcept {
    const Kv3Value* scene_objects = kv_member(mesh_kv, "m_sceneObjects");
    if (scene_objects == nullptr || scene_objects->type != Kv3Value::Type::Array) {
        return false;
    }
    for (const Kv3Value& scene : scene_objects->items) {
        const Kv3Value* low = kv_member(scene, "m_vMinBounds");
        const Kv3Value* high = kv_member(scene, "m_vMaxBounds");
        if (low == nullptr || high == nullptr
            || low->type != Kv3Value::Type::Array
            || high->type != Kv3Value::Type::Array
            || low->items.size() < 3 || high->items.size() < 3) {
            continue;
        }
        double values[6] = {};
        bool okay = true;
        for (int i = 0; i < 3 && okay; ++i) {
            okay = kv_number(&low->items[static_cast<std::size_t>(i)], values[i])
                   && kv_number(&high->items[static_cast<std::size_t>(i)],
                                values[i + 3]);
        }
        if (!okay) {
            continue;
        }
        Bounds local;
        float min_point[3] = {static_cast<float>(values[0]),
                              static_cast<float>(values[1]),
                              static_cast<float>(values[2])};
        float max_point[3] = {static_cast<float>(values[3]),
                              static_cast<float>(values[4]),
                              static_cast<float>(values[5])};
        local.add(min_point);
        local.add(max_point);
        if (local.finite()) {
            bounds.merge(local);
        }
    }
    return bounds.valid;
}

bool read_draw_calls(const Kv3Value& mesh_kv, MeshData& mesh) noexcept {
    const Kv3Value* scene_objects = kv_member(mesh_kv, "m_sceneObjects");
    if (scene_objects == nullptr || scene_objects->type != Kv3Value::Type::Array) {
        return false;
    }
    for (const Kv3Value& scene : scene_objects->items) {
        const Kv3Value* draw_calls = kv_member(scene, "m_drawCalls");
        if (draw_calls == nullptr || draw_calls->type != Kv3Value::Type::Array) {
            continue;
        }
        for (const Kv3Value& call : draw_calls->items) {
            const Kv3Value* primitive = kv_member(call, "m_nPrimitiveType");
            if (primitive != nullptr) {
                std::string_view name = kv_string(primitive);
                if (!name.empty() && !icontains(name, "TRIANGLES")) {
                    continue;
                }
            }
            std::int64_t base = 0;
            std::int64_t start = 0;
            std::int64_t count = 0;
            std::int64_t vertices = 0;
            if (!kv_int(kv_member(call, "m_nBaseVertex"), base)
                || !kv_int(kv_member(call, "m_nStartIndex"), start)
                || !kv_int(kv_member(call, "m_nIndexCount"), count)
                || !kv_int(kv_member(call, "m_nVertexCount"), vertices)
                || base < 0 || start < 0 || count < 0 || vertices < 0) {
                continue;
            }
            if (count == 0 || (count % 3) != 0) {
                continue;
            }
            DrawCall draw;
            draw.base_vertex = static_cast<std::uint32_t>(base);
            draw.vertex_count = static_cast<std::uint32_t>(
                std::min<std::int64_t>(vertices, std::numeric_limits<std::uint32_t>::max()));
            draw.start_index = static_cast<std::uint32_t>(start);
            draw.index_count = static_cast<std::uint32_t>(count);
            const Kv3Value* vertex_buffers = kv_member(call, "m_vertexBuffers");
            if (vertex_buffers != nullptr
                && vertex_buffers->type == Kv3Value::Type::Array
                && !vertex_buffers->items.empty()) {
                std::int64_t buffer = 0;
                if (kv_int(kv_member(vertex_buffers->items[0], "m_hBuffer"), buffer)
                    && buffer >= 0) {
                    draw.vertex_buffer = static_cast<std::uint32_t>(buffer);
                }
            }
            const Kv3Value* index_buffer = kv_member(call, "m_indexBuffer");
            if (index_buffer != nullptr) {
                std::int64_t buffer = 0;
                if (kv_int(kv_member(*index_buffer, "m_hBuffer"), buffer)
                    && buffer >= 0) {
                    draw.index_buffer = static_cast<std::uint32_t>(buffer);
                }
            }
            draw.material = kv_string(kv_member(call, "m_material"));
            if (draw.material.empty()) {
                draw.material = kv_string(kv_member(call, "m_pMaterial"));
            }
            double alpha = 1.0;
            if (kv_number(kv_member(call, "m_flAlpha"), alpha) && alpha < 0.05) {
                draw.transparent = true;
            }
            draw.transparent = draw.transparent
                               || helper_material(draw.material);
            mesh.draw_calls.push_back(draw);
        }
    }
    return !mesh.draw_calls.empty();
}

bool read_vertex_buffer_from_mbuf(const std::uint8_t* data, std::size_t size,
                                  const Block& mbuf, std::size_t header_offset,
                                  VertexBuffer& out,
                                  std::vector<VertexDecodeJob>& jobs,
                                  std::size_t owner) noexcept {
    if (mbuf.offset > size || mbuf.size > size - mbuf.offset) {
        return false;
    }
    const std::size_t base = mbuf.offset;
    if (header_offset > mbuf.size || mbuf.size - header_offset < 24) {
        return false;
    }
    const std::size_t header = base + header_offset;
    const std::uint32_t count = read_u32_at(data, size, header);
    const std::uint32_t raw_size = read_u32_at(data, size, header + 4);
    const std::uint32_t stride = raw_size & 0x03FFFFFFu;
    const bool meshopt = (raw_size & 0x04000000u) == 0;
    const bool zstd = (raw_size & 0x08000000u) != 0;
    if (count == 0 || count > kMaxVertices || stride < 4 || stride > 256
        || (stride % 4) != 0) {
        return false;
    }
    const std::size_t attribute_reference = header + 8;
    const std::uint32_t attribute_offset =
        read_u32_at(data, size, attribute_reference);
    const std::uint32_t attribute_count =
        read_u32_at(data, size, attribute_reference + 4);
    const std::size_t data_reference = header + 16;
    const std::uint32_t data_offset = read_u32_at(data, size, data_reference);
    const std::int32_t data_size =
        static_cast<std::int32_t>(read_u32_at(data, size, data_reference + 4));
    if (attribute_count > 32 || data_size < 0) {
        return false;
    }
    const std::size_t attribute_start =
        attribute_reference + static_cast<std::size_t>(attribute_offset);
    if (attribute_start < attribute_reference || attribute_start > size
        || static_cast<std::size_t>(attribute_count) * 56 > size - attribute_start) {
        return false;
    }
    const std::size_t payload = data_reference + static_cast<std::size_t>(data_offset);
    if (payload < data_reference || payload > size
        || static_cast<std::size_t>(data_size) > size - payload) {
        return false;
    }
    out = {};
    out.count = count;
    out.stride = stride;
    out.meshopt = meshopt;
    for (std::uint32_t i = 0; i < attribute_count; ++i) {
        const std::size_t entry = attribute_start + static_cast<std::size_t>(i) * 56;
        const char* name = reinterpret_cast<const char*>(data + entry);
        std::size_t length = 0;
        while (length < 32 && name[length] != '\0') {
            ++length;
        }
        const std::uint32_t format = read_u32_at(data, size, entry + 36);
        const std::uint32_t offset = read_u32_at(data, size, entry + 40);
        const std::int32_t semantic =
            static_cast<std::int32_t>(read_u32_at(data, size, entry + 32));
        Attribute attribute;
        attribute.name = {name, length};
        attribute.format = format;
        attribute.offset = offset;
        attribute.semantic = semantic;
        out.attributes.push_back(attribute);
    }
    const std::size_t expected = static_cast<std::size_t>(count) * stride;
    if (expected > kMaxDecodedBufferBytes) {
        return false;
    }
    if (!out.finish_layout()) {
        return false;
    }
    if (static_cast<std::size_t>(data_size) >= expected) {
        out.data.reset(new (std::nothrow) std::uint8_t[expected]);
        if (!out.data) {
            return false;
        }
        out.data_size = expected;
        out.decoded_count = count;
        std::memcpy(out.data.get(), data + payload, expected);
    } else {
        if (zstd) {
            return false;  // Dolly carries no zstd decoder; fail closed.
        }
        out.data.reset(new (std::nothrow) std::uint8_t[expected]);
        if (!out.data) {
            return false;
        }
        out.data_size = expected;
        jobs.push_back({data + payload, static_cast<std::size_t>(data_size), count,
                        stride, needed_vertex_mask(out), out.data.get(),
                        out.data_size, owner, false});
    }
    return true;
}

bool read_index_buffer_from_mbuf(const std::uint8_t* data, std::size_t size,
                                 const Block& mbuf, std::size_t header_offset,
                                 IndexBuffer& out) noexcept {
    if (mbuf.offset > size || mbuf.size > size - mbuf.offset) {
        return false;
    }
    if (header_offset > mbuf.size || mbuf.size - header_offset < 24) {
        return false;
    }
    const std::size_t header = mbuf.offset + header_offset;
    const std::uint32_t count = read_u32_at(data, size, header);
    const std::uint32_t raw_size = read_u32_at(data, size, header + 4);
    const std::uint32_t element_size = raw_size & 0x03FFFFFFu;
    const bool meshopt = (raw_size & 0x04000000u) == 0;
    const bool zstd = (raw_size & 0x08000000u) != 0;
    if (count == 0 || count > kMaxIndices || (count % 3) != 0
        || (element_size != 2 && element_size != 4)) {
        return false;
    }
    const std::size_t data_reference = header + 16;
    const std::uint32_t data_offset = read_u32_at(data, size, data_reference);
    const std::int32_t data_size =
        static_cast<std::int32_t>(read_u32_at(data, size, data_reference + 4));
    if (data_size < 0) {
        return false;
    }
    const std::size_t payload = data_reference + static_cast<std::size_t>(data_offset);
    if (payload < data_reference || payload > size
        || static_cast<std::size_t>(data_size) > size - payload) {
        return false;
    }
    out = {};
    out.count = count;
    out.size = element_size;
    out.meshopt = meshopt;
    out.values.assign(count, 0);
    const std::size_t expected = static_cast<std::size_t>(count) * element_size;
    if (static_cast<std::size_t>(data_size) >= expected) {
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::size_t at = payload + static_cast<std::size_t>(i) * element_size;
            out.values[i] = element_size == 2
                                ? read_u16_at(data, size, at)
                                : read_u32_at(data, size, at);
        }
        return true;
    }
    if (zstd) {
        return false;
    }
    return detail::meshopt_decode_index(data + payload,
                                        static_cast<std::size_t>(data_size), count,
                                        element_size, out.values.data(),
                                        out.values.size());
}

bool read_vertex_buffer_from_blocks(const std::uint8_t* data, std::size_t size,
                                    const std::vector<Block>& blocks,
                                    const Kv3Value& description,
                                    VertexBuffer& out,
                                    std::vector<VertexDecodeJob>& jobs,
                                    std::size_t owner) noexcept {
    std::int64_t block_index = -1;
    std::int64_t count = 0;
    std::int64_t stride = 0;
    if (!kv_int(kv_member(description, "m_nBlockIndex"), block_index)
        || !kv_int(kv_member(description, "m_nElementCount"), count)
        || !kv_int(kv_member(description, "m_nElementSizeInBytes"), stride)
        || block_index < 0 || static_cast<std::size_t>(block_index) >= blocks.size()
        || count <= 0 || count > kMaxVertices || stride < 4 || stride > 256
        || (stride % 4) != 0) {
        return false;
    }
    bool meshopt = false;
    bool zstd = false;
    kv_bool(kv_member(description, "m_bMeshoptCompressed"), meshopt);
    kv_bool(kv_member(description, "m_bCompressedZSTD"), zstd);
    if (zstd) {
        return false;
    }
    const Block& block = blocks[static_cast<std::size_t>(block_index)];
    if (block.offset > size || block.size > size - block.offset) {
        return false;
    }
    out = {};
    out.count = static_cast<std::uint32_t>(count);
    out.stride = static_cast<std::uint32_t>(stride);
    out.meshopt = meshopt;
    const Kv3Value* fields = kv_member(description, "m_inputLayoutFields");
    if (fields != nullptr && fields->type == Kv3Value::Type::Array) {
        for (const Kv3Value& field : fields->items) {
            std::string_view name = kv_string(kv_member(field, "m_pSemanticName"));
            std::int64_t format = 0;
            std::int64_t offset = 0;
            std::int64_t semantic = 0;
            if (name.empty()
                || !kv_int(kv_member(field, "m_Format"), format)
                || !kv_int(kv_member(field, "m_nOffset"), offset)
                || format < 0 || offset < 0
                || offset > static_cast<std::int64_t>(stride)) {
                continue;
            }
            kv_int(kv_member(field, "m_nSemanticIndex"), semantic);
            Attribute attribute;
            attribute.name = name;
            attribute.format = static_cast<std::uint32_t>(format);
            attribute.offset = static_cast<std::uint32_t>(offset);
            attribute.semantic = semantic;
            out.attributes.push_back(attribute);
        }
    }
    const std::size_t expected =
        static_cast<std::size_t>(out.count) * out.stride;
    if (expected > kMaxDecodedBufferBytes) {
        return false;
    }
    if (!out.finish_layout()) {
        return false;
    }
    if (!meshopt) {
        if (block.size < expected) {
            return false;
        }
        out.data.reset(new (std::nothrow) std::uint8_t[expected]);
        if (!out.data) {
            return false;
        }
        out.data_size = expected;
        out.decoded_count = out.count;
        std::memcpy(out.data.get(), data + block.offset, expected);
    } else {
        out.data.reset(new (std::nothrow) std::uint8_t[expected]);
        if (!out.data) {
            return false;
        }
        out.data_size = expected;
        jobs.push_back({data + block.offset, block.size, out.count, out.stride,
                        needed_vertex_mask(out), out.data.get(), out.data_size,
                        owner, false});
    }
    return true;
}

bool read_index_buffer_from_blocks(const std::uint8_t* data, std::size_t size,
                                   const std::vector<Block>& blocks,
                                   const Kv3Value& description,
                                   IndexBuffer& out) noexcept {
    std::int64_t block_index = -1;
    std::int64_t count = 0;
    std::int64_t element_size = 0;
    if (!kv_int(kv_member(description, "m_nBlockIndex"), block_index)
        || !kv_int(kv_member(description, "m_nElementCount"), count)
        || !kv_int(kv_member(description, "m_nElementSizeInBytes"), element_size)
        || block_index < 0 || static_cast<std::size_t>(block_index) >= blocks.size()
        || count <= 0 || count > kMaxIndices || (count % 3) != 0
        || (element_size != 2 && element_size != 4)) {
        return false;
    }
    bool meshopt = false;
    bool zstd = false;
    kv_bool(kv_member(description, "m_bMeshoptCompressed"), meshopt);
    kv_bool(kv_member(description, "m_bCompressedZSTD"), zstd);
    if (zstd) {
        return false;
    }
    const Block& block = blocks[static_cast<std::size_t>(block_index)];
    if (block.offset > size || block.size > size - block.offset) {
        return false;
    }
    out = {};
    out.count = static_cast<std::uint32_t>(count);
    out.size = static_cast<std::uint32_t>(element_size);
    out.meshopt = meshopt;
    out.values.assign(out.count, 0);
    const std::size_t expected =
        static_cast<std::size_t>(out.count) * out.size;
    if (!meshopt) {
        if (block.size < expected) {
            return false;
        }
        for (std::uint32_t i = 0; i < out.count; ++i) {
            const std::size_t at =
                block.offset + static_cast<std::size_t>(i) * out.size;
            out.values[i] = out.size == 2 ? read_u16_at(data, size, at)
                                          : read_u32_at(data, size, at);
        }
        return true;
    }
    return detail::meshopt_decode_index(
        data + block.offset, block.size, out.count, out.size, out.values.data(),
        out.values.size());
}

std::int64_t mesh_index(const Kv3Value& entry) noexcept {
    std::int64_t value = 0;
    if (kv_int(kv_member(entry, "mesh_index"), value)
        || kv_int(kv_member(entry, "m_nMeshIndex"), value)) {
        return value;
    }
    return -1;
}

const Kv3Value* embedded_meshes(const Kv3Value& ctrl) noexcept {
    const Kv3Value* value = kv_member(ctrl, "embedded_meshes");
    return value != nullptr && value->type == Kv3Value::Type::Array ? value : nullptr;
}

bool append_mbuf_mesh(const std::uint8_t* data, std::size_t size,
                      const Block& mbuf, MeshData& mesh,
                      std::vector<VertexDecodeJob>& jobs) noexcept {
    if (mbuf.offset > size || mbuf.size < 16
        || mbuf.size > size - mbuf.offset) {
        return false;
    }
    const std::uint32_t vertex_offset = read_u32_at(data, size, mbuf.offset);
    const std::uint32_t vertex_count = read_u32_at(data, size, mbuf.offset + 4);
    const std::uint32_t index_offset = read_u32_at(data, size, mbuf.offset + 8);
    const std::uint32_t index_count = read_u32_at(data, size, mbuf.offset + 12);
    if (vertex_count > 64 || index_count > 64 || vertex_offset > mbuf.size
        || index_offset > mbuf.size) {
        return false;
    }
    std::size_t valid_vertices = 0;
    std::size_t valid_indices = 0;
    for (std::uint32_t i = 0; i < vertex_count; ++i) {
        const std::size_t header =
            static_cast<std::size_t>(vertex_offset) + static_cast<std::size_t>(i) * 24;
        VertexBuffer buffer;
        if (header <= mbuf.size && mbuf.size - header >= 24
            && read_vertex_buffer_from_mbuf(data, size, mbuf, header, buffer, jobs,
                                            mesh.vertex_buffers.size())) {
            ++valid_vertices;
        }
        mesh.vertex_buffers.push_back(std::move(buffer));
    }
    for (std::uint32_t i = 0; i < index_count; ++i) {
        const std::size_t header =
            8 + static_cast<std::size_t>(index_offset) + static_cast<std::size_t>(i) * 24;
        IndexBuffer buffer;
        if (header <= mbuf.size && mbuf.size - header >= 24
            && read_index_buffer_from_mbuf(data, size, mbuf, header, buffer)) {
            ++valid_indices;
        }
        mesh.index_buffers.push_back(std::move(buffer));
    }
    if (valid_vertices == 0 || valid_indices == 0) {
        return false;
    }
    return true;
}

bool run_vertex_jobs(std::vector<VertexDecodeJob>& jobs) noexcept;

std::uint64_t entry_triangle_count(const Kv3Value& entry,
                                   const std::vector<Block>& blocks,
                                   const std::uint8_t* data,
                                   std::size_t size) noexcept {
    const Kv3Value* indices = kv_member(entry, "m_indexBuffers");
    if (indices != nullptr && indices->type == Kv3Value::Type::Array
        && !indices->items.empty()) {
        std::uint64_t total = 0;
        for (const Kv3Value& description : indices->items) {
            std::int64_t count = 0;
            if (kv_int(kv_member(description, "m_nElementCount"), count)
                && count > 0 && count <= static_cast<std::int64_t>(kMaxIndices)) {
                total += static_cast<std::uint64_t>(count);
            }
        }
        return total / 3;
    }
    std::int64_t vbib_block = -1;
    if (const Kv3Value* value = kv_member(entry, "vbib_block")) {
        kv_int(value, vbib_block);
    }
    if (vbib_block < 0 || static_cast<std::size_t>(vbib_block) >= blocks.size()) {
        return 0;
    }
    const Block& mbuf = blocks[static_cast<std::size_t>(vbib_block)];
    if (mbuf.offset > size || mbuf.size < 16
        || mbuf.size > size - mbuf.offset) {
        return 0;
    }
    const std::uint32_t index_offset =
        read_u32_at(data, size, mbuf.offset + 8);
    const std::uint32_t index_count =
        read_u32_at(data, size, mbuf.offset + 12);
    if (index_count > 64 || index_offset > mbuf.size) {
        return 0;
    }
    std::uint64_t total = 0;
    for (std::uint32_t i = 0; i < index_count; ++i) {
        const std::size_t header =
            8 + static_cast<std::size_t>(index_offset) + static_cast<std::size_t>(i) * 24;
        if (header > mbuf.size || mbuf.size - header < 4) {
            break;
        }
        const std::uint32_t count =
            read_u32_at(data, size, mbuf.offset + header);
        if (count <= kMaxIndices) {
            total += count;
        }
    }
    return total / 3;
}

bool build_mesh_data(const std::uint8_t* data, std::size_t size,
                     const std::vector<Block>& blocks,
                     const Kv3Value& ctrl,
                     const std::vector<std::uint32_t>& lod_masks,
                     MeshData& mesh) noexcept {
    std::vector<VertexDecodeJob> jobs;
    const Kv3Value* entries = embedded_meshes(ctrl);
    if (entries == nullptr) {
        if (const Block* mbuf = find_block(blocks, kTag('M', 'B', 'U', 'F'))) {
            if (append_mbuf_mesh(data, size, *mbuf, mesh, jobs)
                && run_vertex_jobs(jobs)) {
                for (const VertexDecodeJob& job : jobs) {
                    if (job.owner < mesh.vertex_buffers.size()) {
                        mesh.vertex_buffers[job.owner].decoded_count = job.count;
                    }
                }
                if (mesh.draw_calls.empty()) {
                    const std::size_t nv = mesh.vertex_buffers.size();
                    const std::size_t ni = mesh.index_buffers.size();
                    for (std::size_t i = 0; i < ni; ++i) {
                        if (mesh.index_buffers[i].count == 0) {
                            continue;
                        }
                        const std::size_t vb = (nv == ni) ? i : 0;
                        if (vb >= nv || mesh.vertex_buffers[vb].count == 0) {
                            continue;
                        }
                        DrawCall draw;
                        draw.vertex_buffer = static_cast<std::uint32_t>(vb);
                        draw.index_buffer = static_cast<std::uint32_t>(i);
                        draw.index_count = mesh.index_buffers[i].count;
                        draw.vertex_count = mesh.vertex_buffers[vb].count;
                        mesh.draw_calls.push_back(draw);
                    }
                }
                mesh.unfiltered_draw_calls = mesh.draw_calls;
                return !mesh.draw_calls.empty();
            }
        }
        return false;
    }

    std::int64_t lowest = std::numeric_limits<std::int64_t>::max();
    std::uint64_t lod_triangles[4] = {0, 0, 0, 0};
    bool has_masks = false;
    for (const Kv3Value& entry : entries->items) {
        const std::int64_t index = mesh_index(entry);
        if (index >= 0) {
            lowest = std::min(lowest, index);
        }
        std::uint32_t mask = 1;
        if (index >= 0 && static_cast<std::size_t>(index) < lod_masks.size()) {
            mask = lod_masks[static_cast<std::size_t>(index)];
        }
        if (mask != 0) {
            has_masks = true;
        }
        const std::uint64_t triangles =
            entry_triangle_count(entry, blocks, data, size);
        for (int level = 0; level < 4; ++level) {
            if ((mask & (1u << level)) != 0) {
                lod_triangles[level] += triangles;
            }
        }
    }

    int chosen_level = 0;
    if (has_masks && lod_triangles[0] > kTriangleBudget) {
        bool found = false;
        for (int level = 1; level < 4; ++level) {
            if (lod_triangles[level] > 0
                && lod_triangles[level] <= kTriangleBudget) {
                chosen_level = level;
                found = true;
                break;
            }
        }
        if (!found) {
            std::uint64_t best = std::numeric_limits<std::uint64_t>::max();
            for (int level = 0; level < 4; ++level) {
                if (lod_triangles[level] > 0 && lod_triangles[level] < best) {
                    best = lod_triangles[level];
                    chosen_level = level;
                }
            }
        }
    }

    std::vector<const Kv3Value*> selected;
    mesh.level = chosen_level;
    for (const Kv3Value& entry : entries->items) {
        const std::int64_t index = mesh_index(entry);
        if (index < 0) {
            continue;
        }
        bool include = false;
        if (has_masks) {
            include = static_cast<std::size_t>(index) < lod_masks.size()
                      && (lod_masks[static_cast<std::size_t>(index)]
                          & (1u << chosen_level)) != 0;
        } else {
            include = index == lowest;
        }
        if (include) {
            selected.push_back(&entry);
        }
    }
    if (selected.empty()) {
        for (const Kv3Value& entry : entries->items) {
            selected.push_back(&entry);
        }
    }

    for (const Kv3Value* entry : selected) {
        const std::size_t draw_base = mesh.draw_calls.size();
        const std::size_t unfiltered_base = mesh.unfiltered_draw_calls.size();
        const std::size_t vertex_base = mesh.vertex_buffers.size();
        const std::size_t index_base = mesh.index_buffers.size();
        const Kv3Value* data_block_value = kv_first_member(
            *entry, {"m_nDataBlock", "data_block"});
        std::int64_t data_block = -1;
        if (data_block_value != nullptr) {
            kv_int(data_block_value, data_block);
        }
        const Kv3Value* mesh_kv = nullptr;
        Kv3Parser mesh_parser;
        if (data_block >= 0
            && static_cast<std::size_t>(data_block) < blocks.size()
            && decode_kv3_block(data, size,
                                blocks[static_cast<std::size_t>(data_block)],
                                mesh_parser)) {
            mesh_kv = &mesh_parser.root();
            Bounds bounds;
            if (read_bounds(*mesh_kv, bounds)) {
                mesh.bounds.merge(bounds);
            }
            read_draw_calls(*mesh_kv, mesh);
            if (mesh.draw_calls.size() > draw_base) {
                const auto first = mesh.draw_calls.begin()
                                   + static_cast<std::ptrdiff_t>(draw_base);
                mesh.unfiltered_draw_calls.insert(
                    mesh.unfiltered_draw_calls.end(), first,
                    mesh.draw_calls.end());
                const bool has_solid = std::any_of(
                    first, mesh.draw_calls.end(),
                    [](const DrawCall& call) { return !call.transparent; });
                if (has_solid) {
                    mesh.draw_calls.erase(
                        std::remove_if(first, mesh.draw_calls.end(),
                                       [](const DrawCall& call) {
                                           return call.transparent;
                                       }),
                        mesh.draw_calls.end());
                }
            }
        }

        const Kv3Value* vertex_descriptions = kv_member(*entry, "m_vertexBuffers");
        const Kv3Value* index_descriptions = kv_member(*entry, "m_indexBuffers");
        if (vertex_descriptions != nullptr
            && vertex_descriptions->type == Kv3Value::Type::Array
            && !vertex_descriptions->items.empty()) {
            for (const Kv3Value& description : vertex_descriptions->items) {
                VertexBuffer buffer;
                read_vertex_buffer_from_blocks(
                    data, size, blocks, description, buffer, jobs,
                    mesh.vertex_buffers.size());
                mesh.vertex_buffers.push_back(std::move(buffer));
            }
            if (index_descriptions != nullptr
                && index_descriptions->type == Kv3Value::Type::Array) {
                for (const Kv3Value& description : index_descriptions->items) {
                    IndexBuffer buffer;
                    read_index_buffer_from_blocks(data, size, blocks,
                                                  description, buffer);
                    mesh.index_buffers.push_back(std::move(buffer));
                }
            }
        } else {
            std::int64_t vbib_block = -1;
            if (const Kv3Value* value = kv_member(*entry, "vbib_block")) {
                kv_int(value, vbib_block);
            }
            if (vbib_block < 0
                || static_cast<std::size_t>(vbib_block) >= blocks.size()) {
                continue;
            }
            append_mbuf_mesh(data, size,
                             blocks[static_cast<std::size_t>(vbib_block)], mesh,
                             jobs);
        }

        const std::size_t new_vertex = mesh.vertex_buffers.size() - vertex_base;
        const std::size_t new_index = mesh.index_buffers.size() - index_base;
        for (std::size_t i = draw_base; i < mesh.draw_calls.size(); ++i) {
            mesh.draw_calls[i].vertex_buffer +=
                static_cast<std::uint32_t>(vertex_base);
            mesh.draw_calls[i].index_buffer +=
                static_cast<std::uint32_t>(index_base);
        }
        for (std::size_t i = unfiltered_base;
             i < mesh.unfiltered_draw_calls.size(); ++i) {
            mesh.unfiltered_draw_calls[i].vertex_buffer +=
                static_cast<std::uint32_t>(vertex_base);
            mesh.unfiltered_draw_calls[i].index_buffer +=
                static_cast<std::uint32_t>(index_base);
        }
        if (mesh.draw_calls.size() == draw_base && new_index > 0
            && new_vertex > 0) {
            for (std::size_t i = 0; i < new_index; ++i) {
                if (mesh.index_buffers[index_base + i].count == 0) {
                    continue;
                }
                const std::size_t vb =
                    vertex_base + (new_vertex == new_index ? i : 0);
                if (mesh.vertex_buffers[vb].count == 0) {
                    continue;
                }
                DrawCall draw;
                draw.vertex_buffer = static_cast<std::uint32_t>(vb);
                draw.index_buffer =
                    static_cast<std::uint32_t>(index_base + i);
                draw.index_count = mesh.index_buffers[index_base + i].count;
                draw.vertex_count = mesh.vertex_buffers[vb].count;
                mesh.draw_calls.push_back(draw);
                mesh.unfiltered_draw_calls.push_back(draw);
            }
        }
    }

    if (!run_vertex_jobs(jobs)) {
        return false;
    }
    for (const VertexDecodeJob& job : jobs) {
        if (job.owner < mesh.vertex_buffers.size()) {
            mesh.vertex_buffers[job.owner].decoded_count = job.count;
        }
    }
    const bool has_valid_vb = std::any_of(
        mesh.vertex_buffers.begin(), mesh.vertex_buffers.end(),
        [](const VertexBuffer& buffer) { return buffer.count > 0 && buffer.data; });
    const bool has_valid_ib = std::any_of(
        mesh.index_buffers.begin(), mesh.index_buffers.end(),
        [](const IndexBuffer& buffer) { return buffer.count > 0 && !buffer.values.empty(); });
    if (!has_valid_vb || !has_valid_ib) {
        return false;
    }
    if (mesh.draw_calls.empty()) {
        for (std::size_t i = 0; i < mesh.index_buffers.size(); ++i) {
            if (mesh.index_buffers[i].count == 0) {
                continue;
            }
            const std::size_t vb =
                (mesh.vertex_buffers.size() == mesh.index_buffers.size()) ? i : 0;
            if (vb < mesh.vertex_buffers.size()
                && mesh.vertex_buffers[vb].count > 0) {
                DrawCall draw;
                draw.vertex_buffer = static_cast<std::uint32_t>(vb);
                draw.index_buffer = static_cast<std::uint32_t>(i);
                draw.index_count = mesh.index_buffers[i].count;
                draw.vertex_count = mesh.vertex_buffers[vb].count;
                mesh.draw_calls.push_back(draw);
                mesh.unfiltered_draw_calls.push_back(draw);
            }
        }
    }
    return !mesh.draw_calls.empty();
}

bool run_vertex_jobs(std::vector<VertexDecodeJob>& jobs) noexcept {
    if (jobs.empty()) {
        return true;
    }
    std::size_t total = 0;
    for (const VertexDecodeJob& job : jobs) {
        total += job.count;
    }
    unsigned threads = 1;
    if (total >= 20'000 && jobs.size() >= 2) {
        const unsigned hardware = std::thread::hardware_concurrency();
        threads = static_cast<unsigned>(std::min<std::size_t>(
            std::max(2u, std::min(4u, hardware == 0 ? 4u : hardware)),
            jobs.size()));
    }
    std::atomic<std::size_t> next{0};
    auto worker = [&jobs, &next]() {
        for (;;) {
            const std::size_t index = next.fetch_add(1);
            if (index >= jobs.size()) {
                return;
            }
            VertexDecodeJob& job = jobs[index];
            job.okay = meshopt_vertex_impl(
                job.source, job.source_size, job.count, job.stride,
                job.destination, job.destination_size, job.mask);
        }
    };
    if (threads <= 1) {
        for (VertexDecodeJob& job : jobs) {
            job.okay = meshopt_vertex_impl(
                job.source, job.source_size, job.count, job.stride,
                job.destination, job.destination_size, job.mask);
        }
    } else {
        std::vector<std::thread> pool;
        try {
            for (unsigned i = 1; i < threads; ++i) {
                pool.emplace_back(worker);
            }
        } catch (...) {
        }
        worker();
        for (std::thread& thread : pool) {
            if (thread.joinable()) {
                thread.join();
            }
        }
    }
    for (const VertexDecodeJob& job : jobs) {
        if (!job.okay) {
            return false;
        }
    }
    return true;
}

void fill_background(std::vector<std::uint8_t>& color, std::uint32_t width,
                     std::uint32_t height) noexcept {
    const std::uint8_t top[3] = {21, 23, 27};
    const std::uint8_t bottom[3] = {15, 16, 18};
    for (std::uint32_t y = 0; y < height; ++y) {
        const float t = static_cast<float>(y) / static_cast<float>(height - 1);
        for (int channel = 0; channel < 3; ++channel) {
            const std::uint8_t value = static_cast<std::uint8_t>(
                static_cast<float>(top[channel])
                + (static_cast<float>(bottom[channel]) - top[channel]) * t);
            std::uint8_t* row = color.data() + static_cast<std::size_t>(y) * width * 3;
            for (std::uint32_t x = 0; x < width; ++x) {
                row[static_cast<std::size_t>(x) * 3 + static_cast<std::size_t>(channel)] =
                    value;
            }
        }
    }
}

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

Vec3 operator-(const Vec3& a, const Vec3& b) noexcept {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
Vec3 operator+(const Vec3& a, const Vec3& b) noexcept {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
Vec3 operator*(const Vec3& a, float b) noexcept {
    return {a.x * b, a.y * b, a.z * b};
}
float dot(const Vec3& a, const Vec3& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
Vec3 cross(const Vec3& a, const Vec3& b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
Vec3 normalize(const Vec3& v) noexcept {
    const float length = std::sqrt(dot(v, v));
    if (!(length > 1e-8f)) {
        return {0.0f, 0.0f, 0.0f};
    }
    return v * (1.0f / length);
}

struct Camera {
    Vec3 eye;
    Vec3 right;
    Vec3 up;
    Vec3 forward;
    float focal = 1.0f;
    float width = 0.0f;
    float height = 0.0f;

    bool project(const Vec3& point, float& screen_x, float& screen_y,
                 float& inverse_depth) const noexcept {
        const Vec3 relative = point - eye;
        const float depth = dot(relative, forward);
        if (!(depth > 1e-4f) || !std::isfinite(depth)) {
            return false;
        }
        const float x = dot(relative, right);
        const float y = dot(relative, up);
        screen_x = width * 0.5f + focal * x / depth;
        screen_y = height * 0.5f - focal * y / depth;
        inverse_depth = 1.0f / depth;
        return std::isfinite(screen_x) && std::isfinite(screen_y)
               && std::isfinite(inverse_depth);
    }
};

void draw_ground_shadow(std::vector<std::uint8_t>& color, std::uint32_t width,
                        std::uint32_t height, const Camera& camera,
                        const Bounds& bounds) noexcept {
    const Vec3 center{(bounds.min[0] + bounds.max[0]) * 0.5f,
                      (bounds.min[1] + bounds.max[1]) * 0.5f, bounds.min[2]};
    const float rx = std::max(0.001f, (bounds.max[0] - bounds.min[0]) * 0.5f);
    const float ry = std::max(0.001f, (bounds.max[1] - bounds.min[1]) * 0.5f);
    const int segments = 40;
    float min_x = std::numeric_limits<float>::infinity();
    float min_y = std::numeric_limits<float>::infinity();
    float max_x = -std::numeric_limits<float>::infinity();
    float max_y = -std::numeric_limits<float>::infinity();
    bool valid = true;
    for (int i = 0; i < segments; ++i) {
        const float angle = static_cast<float>(i) / segments * 6.2831853f;
        const Vec3 point{center.x + std::cos(angle) * rx,
                         center.y + std::sin(angle) * ry, center.z};
        float sx = 0.0f;
        float sy = 0.0f;
        float depth = 0.0f;
        if (!camera.project(point, sx, sy, depth)) {
            valid = false;
            break;
        }
        min_x = std::min(min_x, sx);
        max_x = std::max(max_x, sx);
        min_y = std::min(min_y, sy);
        max_y = std::max(max_y, sy);
    }
    if (!valid) {
        return;
    }
    const float cx = (min_x + max_x) * 0.5f;
    const float cy = (min_y + max_y) * 0.5f;
    const float radius_x = std::max(1.0f, (max_x - min_x) * 0.5f);
    const float radius_y = std::max(1.0f, (max_y - min_y) * 0.5f);
    const float max_wf = static_cast<float>(width) - 1.0f;
    const float max_hf = static_cast<float>(height) - 1.0f;
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(radius_x)
        || !std::isfinite(radius_y)) {
        return;
    }
    const int start_x = static_cast<int>(
        std::floor(std::clamp(cx - radius_x, 0.0f, max_wf)));
    const int end_x = static_cast<int>(
        std::ceil(std::clamp(cx + radius_x, 0.0f, max_wf)));
    const int start_y = static_cast<int>(
        std::floor(std::clamp(cy - radius_y, 0.0f, max_hf)));
    const int end_y = static_cast<int>(
        std::ceil(std::clamp(cy + radius_y, 0.0f, max_hf)));
    for (int y = start_y; y <= end_y; ++y) {
        for (int x = start_x; x <= end_x; ++x) {
            const float dx = (static_cast<float>(x) + 0.5f - cx) / radius_x;
            const float dy = (static_cast<float>(y) + 0.5f - cy) / radius_y;
            const float distance = std::sqrt(dx * dx + dy * dy);
            const float alpha = std::max(0.0f, 1.0f - distance) * 0.36f;
            if (alpha <= 0.0f) {
                continue;
            }
            std::uint8_t* pixel =
                color.data() + (static_cast<std::size_t>(y) * width + x) * 3;
            for (int channel = 0; channel < 3; ++channel) {
                const float mixed = static_cast<float>(pixel[channel]) * (1.0f - alpha)
                                    + 8.0f * alpha;
                pixel[channel] = static_cast<std::uint8_t>(
                    std::clamp(mixed, 0.0f, 255.0f));
            }
        }
    }
}

void shade_light(const Vec3& normal, const Vec3& view, float height_t,
                 float out_light[3]) noexcept {
    // Camera-facing normal: warm upper-front-left key, cool right-front fill,
    // hemisphere sky/ground ambient and a subtle Kara-blue Fresnel rim.
    constexpr float key_x = 0.549f;
    constexpr float key_y = -0.150f;
    constexpr float key_z = 0.822f;
    constexpr float fill_x = -0.246f;
    constexpr float fill_y = 0.854f;
    constexpr float fill_z = 0.458f;
    const float key = std::max(
        0.0f, normal.x * key_x + normal.y * key_y + normal.z * key_z);
    const float fill = std::max(
        0.0f, normal.x * fill_x + normal.y * fill_y + normal.z * fill_z);
    const float rim_facing =
        1.0f - std::fabs(normal.x * view.x + normal.y * view.y
                         + normal.z * view.z);
    const float rim = rim_facing * rim_facing * 0.26f;
    const float height = std::clamp(height_t, 0.0f, 1.0f);
    const float sky[3] = {0.36f, 0.39f, 0.44f};
    const float ground[3] = {0.20f, 0.21f, 0.24f};
    const float key_color[3] = {1.0f, 0.94f, 0.86f};
    const float fill_color[3] = {0.66f, 0.76f, 0.94f};
    const float rim_color[3] = {0.28f, 0.62f, 1.0f};
    for (int channel = 0; channel < 3; ++channel) {
        const float ambient =
            (ground[channel] + (sky[channel] - ground[channel])
                                   * (normal.z * 0.5f + 0.5f))
            * (0.88f + height * 0.12f);
        out_light[channel] = ambient + key * 0.68f * key_color[channel]
                             + fill * 0.24f * fill_color[channel]
                             + rim * rim_color[channel];
    }
}

void shade(const Vec3& normal, const Vec3& view, float height_t,
           std::uint8_t out[3]) noexcept {
    float light[3] = {};
    shade_light(normal, view, height_t, light);
    const float albedo[3] = {0.82f, 0.82f, 0.80f};
    for (int channel = 0; channel < 3; ++channel) {
        out[channel] = static_cast<std::uint8_t>(
            std::clamp(albedo[channel] * light[channel] * 255.0f, 0.0f, 255.0f));
    }
}

struct Triangle {
    float position[3][3];
    float normal[3][3];
    float uv[3][2];
    std::int16_t tex_index = -1;
};

std::string normalize_mat_key(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (char ch : raw) {
        if (ch == '\\')
            ch = '/';
        else if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch - 'A' + 'a');
        out.push_back(ch);
    }
    if (out.size() > 2 && out.compare(out.size() - 2, 2, "_c") == 0)
        out.resize(out.size() - 2);
    if (out.size() > 5 && out.compare(out.size() - 5, 5, ".vmat") == 0)
        out.resize(out.size() - 5);
    return out;
}

bool sample_uv(const VertexBuffer& buffer, std::uint32_t index,
               float out[2]) noexcept {
    if (!buffer.data || index >= buffer.count
        || buffer.uv == PositionFormat::Unsupported) {
        return false;
    }
    const std::size_t base =
        static_cast<std::size_t>(index) * buffer.stride + buffer.uv_offset;
    if (base >= buffer.data_size) {
        return false;
    }
    const std::uint8_t* source = buffer.data.get() + base;
    const std::size_t remaining = buffer.data_size - base;
    float u = 0.0f, v = 0.0f;
    switch (buffer.uv) {
        case PositionFormat::Float2:
        case PositionFormat::Float3:
        case PositionFormat::Float4:
            if (remaining < 8)
                return false;
            std::memcpy(&u, source, sizeof(float));
            std::memcpy(&v, source + 4, sizeof(float));
            break;
        case PositionFormat::Half2:
        case PositionFormat::Half4:
            if (remaining < 4)
                return false;
            u = half_to_float(read_u16_at(source, 4, 0));
            v = half_to_float(read_u16_at(source, 4, 2));
            break;
        case PositionFormat::Unorm2:
        case PositionFormat::Unorm4:
            if (remaining < 4)
                return false;
            u = static_cast<float>(read_u16_at(source, 4, 0)) / 65535.0f;
            v = static_cast<float>(read_u16_at(source, 4, 2)) / 65535.0f;
            break;
        case PositionFormat::Snorm2:
        case PositionFormat::Snorm4:
            if (remaining < 4)
                return false;
            u = static_cast<float>(static_cast<std::int16_t>(read_u16_at(source, 4, 0))) / 32767.0f;
            v = static_cast<float>(static_cast<std::int16_t>(read_u16_at(source, 4, 2))) / 32767.0f;
            break;
        default:
            return false;
    }
    if (!std::isfinite(u) || !std::isfinite(v))
        return false;
    out[0] = u;
    out[1] = v;
    return true;
}

bool sample_position(const VertexBuffer& buffer, std::uint32_t index,
                     const Bounds& bounds, float out[3]) noexcept {
    if (!buffer.data || index >= buffer.count) {
        return false;
    }
    const std::size_t base =
        static_cast<std::size_t>(index) * buffer.stride + buffer.position_offset;
    if (base >= buffer.data_size) {
        return false;
    }
    const std::uint8_t* source = buffer.data.get() + base;
    const std::size_t remaining = buffer.data_size - base;
    float values[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    switch (buffer.position) {
        case PositionFormat::Float3:
            if (remaining < 12) {
                return false;
            }
            std::memcpy(values, source, sizeof(float) * 3);
            break;
        case PositionFormat::Float4:
            if (remaining < 16) {
                return false;
            }
            std::memcpy(values, source, sizeof(float) * 4);
            break;
        case PositionFormat::Half4:
            if (remaining < 8) {
                return false;
            }
            for (int i = 0; i < 4; ++i) {
                values[i] = half_to_float(read_u16_at(
                    source, 8, static_cast<std::size_t>(i) * 2));
            }
            break;
        case PositionFormat::Unorm4:
        case PositionFormat::Snorm4: {
            if (remaining < 8) {
                return false;
            }
            const bool snorm = buffer.position == PositionFormat::Snorm4;
            for (int i = 0; i < 4; ++i) {
                const std::uint16_t raw = read_u16_at(
                    source, 8, static_cast<std::size_t>(i) * 2);
                values[i] = snorm
                                ? static_cast<float>(static_cast<std::int16_t>(raw))
                                      / 32767.0f
                                : static_cast<float>(raw) / 65535.0f;
            }
            break;
        }
        case PositionFormat::Float2:
            if (remaining < 8) {
                return false;
            }
            std::memcpy(values, source, sizeof(float) * 2);
            break;
        case PositionFormat::Half2:
            if (remaining < 4) {
                return false;
            }
            values[0] = half_to_float(read_u16_at(source, 4, 0));
            values[1] = half_to_float(read_u16_at(source, 4, 2));
            break;
        case PositionFormat::Unorm2:
        case PositionFormat::Snorm2: {
            if (remaining < 4) {
                return false;
            }
            const bool snorm = buffer.position == PositionFormat::Snorm2;
            for (int i = 0; i < 2; ++i) {
                const std::uint16_t raw = read_u16_at(
                    source, 4, static_cast<std::size_t>(i) * 2);
                values[i] = snorm
                                ? static_cast<float>(static_cast<std::int16_t>(raw))
                                      / 32767.0f
                                : static_cast<float>(raw) / 65535.0f;
            }
            break;
        }
        default:
            return false;
    }
    if (!finite3(values[0], values[1], values[2])) {
        return false;
    }
    if (is_quantized(buffer.position) && bounds.finite()) {
        const bool snorm = buffer.position == PositionFormat::Snorm4
                           || buffer.position == PositionFormat::Snorm2;
        for (int i = 0; i < 3; ++i) {
            const float extent = bounds.max[i] - bounds.min[i];
            const float normalized = snorm ? values[i] : values[i] * 2.0f - 1.0f;
            values[i] = bounds.min[i] + (normalized * 0.5f + 0.5f) * extent;
        }
    }
    out[0] = values[0];
    out[1] = values[1];
    out[2] = values[2];
    return finite3(out[0], out[1], out[2]);
}

bool collect_triangles(const MeshData& mesh,
                       const std::vector<DrawCall>& draw_calls,
                       std::vector<Triangle>& triangles,
                       Bounds& bounds,
                       const MaterialTexture* textures = nullptr,
                       std::size_t texture_count = 0,
                       bool* any_textured = nullptr) noexcept {
    triangles.clear();
    bounds = {};
    if (any_textured) {
        *any_textured = false;
    }
    std::uint64_t total = 0;
    for (const DrawCall& draw : draw_calls) {
        if (draw.index_buffer >= mesh.index_buffers.size()
            || draw.vertex_buffer >= mesh.vertex_buffers.size()) {
            continue;
        }
        const VertexBuffer& vertices = mesh.vertex_buffers[draw.vertex_buffer];
        const IndexBuffer& indices = mesh.index_buffers[draw.index_buffer];
        if (!vertices.data || vertices.count == 0
            || draw.start_index > indices.values.size()
            || draw.index_count > indices.values.size() - draw.start_index) {
            continue;
        }
        total += draw.index_count / 3;
    }
    if (total == 0) {
        return false;
    }
    triangles.reserve(static_cast<std::size_t>(
        std::min<std::uint64_t>(total, kMaxTriangles)));

    std::vector<std::string> tex_keys;
    if (textures && texture_count > 0) {
        tex_keys.reserve(texture_count);
        for (std::size_t t = 0; t < texture_count; ++t) {
            tex_keys.push_back(textures[t].material ? normalize_mat_key(textures[t].material)
                                                    : std::string{});
        }
    }
    auto match_texture = [&](std::string_view material) -> std::int16_t {
        if (tex_keys.empty() || material.empty())
            return -1;
        const std::string key = normalize_mat_key(material);
        for (std::size_t t = 0; t < tex_keys.size(); ++t) {
            if (!tex_keys[t].empty() && tex_keys[t] == key) {
                return static_cast<std::int16_t>(t);
            }
        }
        return -1;
    };

    std::vector<std::vector<float>> positions(mesh.vertex_buffers.size());
    std::vector<std::vector<float>> uvs(mesh.vertex_buffers.size());
    std::vector<char> has_uvs(mesh.vertex_buffers.size(), 0);
    std::vector<char> needed(mesh.vertex_buffers.size(), 0);
    for (const DrawCall& draw : draw_calls) {
        if (draw.vertex_buffer < mesh.vertex_buffers.size()) {
            needed[draw.vertex_buffer] = 1;
        }
    }
    for (std::size_t i = 0; i < mesh.vertex_buffers.size(); ++i) {
        if (needed[i] == 0) {
            continue;
        }
        const VertexBuffer& buffer = mesh.vertex_buffers[i];
        if (!buffer.data || buffer.count == 0) {
            continue;
        }
        const std::uint32_t decoded =
            buffer.decoded_count != 0 ? buffer.decoded_count : buffer.count;
        if (decoded > 500'000) {
            return false;
        }
        positions[i].assign(static_cast<std::size_t>(decoded) * 3,
                            std::numeric_limits<float>::quiet_NaN());
        const bool want_uv = !tex_keys.empty() && buffer.uv != PositionFormat::Unsupported;
        if (want_uv) {
            uvs[i].assign(static_cast<std::size_t>(decoded) * 2, 0.0f);
            has_uvs[i] = 1;
        }
        for (std::uint32_t vertex = 0; vertex < decoded; ++vertex) {
            float point[3] = {};
            if (sample_position(buffer, vertex, mesh.bounds, point)) {
                positions[i][static_cast<std::size_t>(vertex) * 3] = point[0];
                positions[i][static_cast<std::size_t>(vertex) * 3 + 1] = point[1];
                positions[i][static_cast<std::size_t>(vertex) * 3 + 2] = point[2];
            }
            if (want_uv) {
                float tc[2] = {};
                if (sample_uv(buffer, vertex, tc)) {
                    uvs[i][static_cast<std::size_t>(vertex) * 2] = tc[0];
                    uvs[i][static_cast<std::size_t>(vertex) * 2 + 1] = tc[1];
                }
            }
        }
    }

    // Distribute kMaxTriangles proportionally across ALL draw calls so dense
    // multi-submesh models keep every part (roof, body, wheels, accents).
    for (const DrawCall& draw : draw_calls) {
        if (draw.index_buffer >= mesh.index_buffers.size()
            || draw.vertex_buffer >= mesh.vertex_buffers.size()) {
            continue;
        }
        const VertexBuffer& vertices = mesh.vertex_buffers[draw.vertex_buffer];
        const IndexBuffer& indices = mesh.index_buffers[draw.index_buffer];
        if (!vertices.data || vertices.count == 0
            || draw.start_index > indices.values.size()
            || draw.index_count > indices.values.size() - draw.start_index) {
            continue;
        }
        const std::uint32_t decoded =
            vertices.decoded_count != 0 ? vertices.decoded_count : vertices.count;
        const std::size_t count = draw.index_count / 3;
        if (count == 0) {
            continue;
        }
        std::int16_t draw_tex = match_texture(draw.material);
        if (draw_tex >= 0 && textures[draw_tex].rgba != nullptr && has_uvs[draw.vertex_buffer] == 0) {
            draw_tex = -1;
        }
        if (draw_tex >= 0 && any_textured) {
            *any_textured = true;
        }
        const std::size_t budget =
            total <= kMaxTriangles
                ? count
                : std::max<std::size_t>(
                      1, static_cast<std::size_t>(
                             (static_cast<std::uint64_t>(count) * kMaxTriangles)
                             / total));
        const std::size_t samples = std::min(count, budget);
        for (std::size_t step = 0; step < samples; ++step) {
            const std::size_t triangle =
                (samples == count)
                    ? step
                    : static_cast<std::size_t>(
                          (static_cast<std::uint64_t>(step) * count) / samples);
            Triangle out{};
            out.tex_index = draw_tex;
            bool okay = true;
            for (int corner = 0; corner < 3 && okay; ++corner) {
                const std::size_t at = draw.start_index + triangle * 3
                                       + static_cast<std::size_t>(corner);
                const std::uint32_t index = indices.values[at];
                const std::uint64_t vertex = static_cast<std::uint64_t>(index)
                                             + draw.base_vertex;
                if (vertex >= decoded) {
                    okay = false;
                    break;
                }
                const float* point =
                    positions[draw.vertex_buffer].data()
                    + static_cast<std::size_t>(vertex) * 3;
                if (!finite3(point[0], point[1], point[2])) {
                    okay = false;
                    break;
                }
                out.position[corner][0] = point[0];
                out.position[corner][1] = point[1];
                out.position[corner][2] = point[2];
                if (has_uvs[draw.vertex_buffer]) {
                    const float* tc =
                        uvs[draw.vertex_buffer].data()
                        + static_cast<std::size_t>(vertex) * 2;
                    out.uv[corner][0] = tc[0];
                    out.uv[corner][1] = tc[1];
                }
            }
            if (!okay) {
                continue;
            }
            const float ax = out.position[1][0] - out.position[0][0];
            const float ay = out.position[1][1] - out.position[0][1];
            const float az = out.position[1][2] - out.position[0][2];
            const float bx = out.position[2][0] - out.position[0][0];
            const float by = out.position[2][1] - out.position[0][1];
            const float bz = out.position[2][2] - out.position[0][2];
            float nx = ay * bz - az * by;
            float ny = az * bx - ax * bz;
            float nz = ax * by - ay * bx;
            const float length = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (!(length > 1e-8f) || !std::isfinite(length)) {
                continue;
            }
            nx /= length;
            ny /= length;
            nz /= length;
            for (int corner = 0; corner < 3; ++corner) {
                out.normal[corner][0] = nx;
                out.normal[corner][1] = ny;
                out.normal[corner][2] = nz;
                bounds.add(out.position[corner]);
            }
            triangles.push_back(out);
        }
    }
    return !triangles.empty() && bounds.finite();
}

struct Projected {
    float x = 0.0f;
    float y = 0.0f;
    float inverse_depth = 0.0f;
};

inline void sample_texture_bilinear(const MaterialTexture& tex, float u, float v,
                                    float out_rgba[4]) noexcept {
    const float wu = u - std::floor(u);
    const float wv = v - std::floor(v);
    const float fx = wu * static_cast<float>(tex.width) - 0.5f;
    const float fy = wv * static_cast<float>(tex.height) - 0.5f;
    const int w = static_cast<int>(tex.width);
    const int h = static_cast<int>(tex.height);
    int x0 = static_cast<int>(std::floor(fx));
    int y0 = static_cast<int>(std::floor(fy));
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    x0 = ((x0 % w) + w) % w;
    y0 = ((y0 % h) + h) % h;
    const int x1 = (x0 + 1) % w;
    const int y1 = (y0 + 1) % h;
    const std::uint8_t* p00 = tex.rgba + (static_cast<std::size_t>(y0) * tex.width + x0) * 4u;
    const std::uint8_t* p10 = tex.rgba + (static_cast<std::size_t>(y0) * tex.width + x1) * 4u;
    const std::uint8_t* p01 = tex.rgba + (static_cast<std::size_t>(y1) * tex.width + x0) * 4u;
    const std::uint8_t* p11 = tex.rgba + (static_cast<std::size_t>(y1) * tex.width + x1) * 4u;
    const float w00 = (1.0f - tx) * (1.0f - ty);
    const float w10 = tx * (1.0f - ty);
    const float w01 = (1.0f - tx) * ty;
    const float w11 = tx * ty;
    for (int ch = 0; ch < 4; ++ch) {
        out_rgba[ch] = (w00 * p00[ch] + w10 * p10[ch] + w01 * p01[ch] + w11 * p11[ch]) * (1.0f / 255.0f);
    }
}

void rasterize(const std::vector<Triangle>& triangles, std::size_t begin,
               std::size_t end, std::uint32_t width, std::uint32_t height,
               const Camera& camera, const Bounds& bounds,
               std::vector<float>& depth,
               std::vector<std::uint8_t>& color,
               const MaterialTexture* textures = nullptr,
               std::size_t texture_count = 0) noexcept {
    const float max_wf = static_cast<float>(width) - 1.0f;
    const float max_hf = static_cast<float>(height) - 1.0f;
    const float z_span = std::max(1e-3f, bounds.max[2] - bounds.min[2]);
    for (std::size_t index = begin; index < end; ++index) {
        const Triangle& triangle = triangles[index];
        Projected projected[3];
        bool visible = true;
        for (int corner = 0; corner < 3; ++corner) {
            const Vec3 point{triangle.position[corner][0],
                             triangle.position[corner][1],
                             triangle.position[corner][2]};
            if (!camera.project(point, projected[corner].x, projected[corner].y,
                                projected[corner].inverse_depth)) {
                visible = false;
                break;
            }
        }
        if (!visible) {
            continue;
        }
        const float area = (projected[1].x - projected[0].x)
                               * (projected[2].y - projected[0].y)
                           - (projected[1].y - projected[0].y)
                                 * (projected[2].x - projected[0].x);
        if (std::fabs(area) < 1e-4f || !std::isfinite(area)) {
            continue;
        }
        const float min_fx =
            std::min({projected[0].x, projected[1].x, projected[2].x});
        const float max_fx =
            std::max({projected[0].x, projected[1].x, projected[2].x});
        const float min_fy =
            std::min({projected[0].y, projected[1].y, projected[2].y});
        const float max_fy =
            std::max({projected[0].y, projected[1].y, projected[2].y});
        if (max_fx < 0.5f || min_fx > max_wf + 0.5f || max_fy < 0.5f
            || min_fy > max_hf + 0.5f) {
            continue;
        }
        const int min_x = static_cast<int>(
            std::ceil(std::clamp(min_fx - 0.5f, 0.0f, max_wf + 1.0f)));
        const int max_x = static_cast<int>(
            std::floor(std::clamp(max_fx - 0.5f, -1.0f, max_wf)));
        const int min_y = static_cast<int>(
            std::ceil(std::clamp(min_fy - 0.5f, 0.0f, max_hf + 1.0f)));
        const int max_y = static_cast<int>(
            std::floor(std::clamp(max_fy - 0.5f, -1.0f, max_hf)));
        if (min_x > max_x || min_y > max_y) {
            continue;
        }
        const float inverse_area = 1.0f / area;
        Vec3 normal{triangle.normal[0][0], triangle.normal[0][1],
                    triangle.normal[0][2]};
        // Orient normal to face the camera (opposite to camera.forward) so
        // double-sided foliage, thin cards and mirrored shells shade cleanly.
        if (dot(normal, camera.forward) > 0.0f) {
            normal = normal * -1.0f;
        }
        const float centroid_z =
            (triangle.position[0][2] + triangle.position[1][2]
             + triangle.position[2][2]) / 3.0f;
        const float height_t = (centroid_z - bounds.min[2]) / z_span;

        const MaterialTexture* tex =
            (textures && triangle.tex_index >= 0
             && static_cast<std::size_t>(triangle.tex_index) < texture_count)
                ? &textures[triangle.tex_index]
                : nullptr;
        const bool has_map = tex && tex->rgba != nullptr && tex->width > 0 && tex->height > 0;
        float light[3] = {};
        std::uint8_t shaded[3] = {};
        if (tex) {
            shade_light(normal, camera.forward, height_t, light);
            // Slightly lift lighting floor for textured albedo so dark metals
            // and wood props remain clearly legible at 96x96.
            for (int c = 0; c < 3; ++c) {
                light[c] = std::min(1.45f, 0.22f + light[c] * 0.96f);
            }
            if (!has_map) {
                for (int c = 0; c < 3; ++c) {
                    shaded[c] = static_cast<std::uint8_t>(
                        std::clamp(0.82f * tex->tint[c] * light[c] * 255.0f, 0.0f, 255.0f));
                }
            }
        } else {
            shade(normal, camera.forward, height_t, shaded);
        }

        const float u0z = triangle.uv[0][0] * projected[0].inverse_depth;
        const float v0z = triangle.uv[0][1] * projected[0].inverse_depth;
        const float u1z = triangle.uv[1][0] * projected[1].inverse_depth;
        const float v1z = triangle.uv[1][1] * projected[1].inverse_depth;
        const float u2z = triangle.uv[2][0] * projected[2].inverse_depth;
        const float v2z = triangle.uv[2][1] * projected[2].inverse_depth;

        for (int y = min_y; y <= max_y; ++y) {
            const float py = static_cast<float>(y) + 0.5f;
            for (int x = min_x; x <= max_x; ++x) {
                const float px = static_cast<float>(x) + 0.5f;
                const float w0 = ((projected[1].x - px) * (projected[2].y - py)
                                  - (projected[1].y - py) * (projected[2].x - px))
                                 * inverse_area;
                const float w1 = ((projected[2].x - px) * (projected[0].y - py)
                                  - (projected[2].y - py) * (projected[0].x - px))
                                 * inverse_area;
                const float w2 = 1.0f - w0 - w1;
                if (w0 < -1e-5f || w1 < -1e-5f || w2 < -1e-5f) {
                    continue;
                }
                const float inv_depth = w0 * projected[0].inverse_depth
                                        + w1 * projected[1].inverse_depth
                                        + w2 * projected[2].inverse_depth;
                const std::size_t pixel =
                    static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x);
                if (inv_depth <= depth[pixel]) {
                    continue;
                }
                if (has_map && inv_depth > 1e-8f) {
                    const float z = 1.0f / inv_depth;
                    const float u = (w0 * u0z + w1 * u1z + w2 * u2z) * z;
                    const float v = (w0 * v0z + w1 * v1z + w2 * v2z) * z;
                    float sample[4] = {};
                    sample_texture_bilinear(*tex, u, v, sample);
                    depth[pixel] = inv_depth;
                    std::uint8_t* output = color.data() + pixel * 3;
                    for (int c = 0; c < 3; ++c) {
                        output[c] = static_cast<std::uint8_t>(
                            std::clamp(sample[c] * tex->tint[c] * light[c] * 255.0f, 0.0f, 255.0f));
                    }
                } else {
                    depth[pixel] = inv_depth;
                    std::uint8_t* output = color.data() + pixel * 3;
                    output[0] = shaded[0];
                    output[1] = shaded[1];
                    output[2] = shaded[2];
                }
            }
        }
    }
}

bool render_mesh(const std::vector<Triangle>& triangles, const Bounds& bounds,
                 std::uint32_t width, std::uint32_t height,
                 std::uint8_t* out_rgba,
                 const MaterialTexture* textures = nullptr,
                 std::size_t texture_count = 0) noexcept {
    if (width < 8 || height < 8 || out_rgba == nullptr || triangles.empty()) {
        return false;
    }
    const std::uint32_t scale =
        (width <= 256 && height <= 256) ? 2u : 1u;
    const std::uint32_t render_width = width * scale;
    const std::uint32_t render_height = height * scale;
    if (render_width > 4096 || render_height > 4096) {
        return false;
    }
    std::vector<std::uint8_t> color(
        static_cast<std::size_t>(render_width) * render_height * 3, 0);
    std::vector<float> depth(
        static_cast<std::size_t>(render_width) * render_height,
        -std::numeric_limits<float>::infinity());
    fill_background(color, render_width, render_height);

    const Vec3 aabb_center{(bounds.min[0] + bounds.max[0]) * 0.5f,
                           (bounds.min[1] + bounds.max[1]) * 0.5f,
                           (bounds.min[2] + bounds.max[2]) * 0.5f};
    const Vec3 extent{(bounds.max[0] - bounds.min[0]) * 0.5f,
                      (bounds.max[1] - bounds.min[1]) * 0.5f,
                      (bounds.max[2] - bounds.min[2]) * 0.5f};
    const float radius = std::max(0.001f, std::sqrt(dot(extent, extent)));
    const float fov = 0.55850536f;  // 32 degrees
    const float tan_half = std::tan(fov * 0.5f);
    const float aspect =
        static_cast<float>(render_width) / static_cast<float>(render_height);
    const float azimuth = 0.6632251f;    // 38 degrees
    const float elevation = 0.4363323f;  // 25 degrees
    const Vec3 view_direction{std::cos(elevation) * std::cos(azimuth),
                              std::cos(elevation) * std::sin(azimuth),
                              std::sin(elevation)};
    const Vec3 forward = view_direction * -1.0f;
    Vec3 right = normalize(cross(forward, {0.0f, 0.0f, 1.0f}));
    if (dot(right, right) < 1e-6f) {
        right = {1.0f, 0.0f, 0.0f};
    }
    const Vec3 up = normalize(cross(right, forward));

    // Frame tightly to the actual rendered triangles' projected silhouette so
    // flat foliage, thin poles, wide vehicles and tall heroes all fill ~80%.
    float min_px = std::numeric_limits<float>::infinity();
    float max_px = -std::numeric_limits<float>::infinity();
    float min_py = std::numeric_limits<float>::infinity();
    float max_py = -std::numeric_limits<float>::infinity();
    for (const Triangle& triangle : triangles) {
        for (int corner = 0; corner < 3; ++corner) {
            const Vec3 rel{triangle.position[corner][0] - aabb_center.x,
                           triangle.position[corner][1] - aabb_center.y,
                           triangle.position[corner][2] - aabb_center.z};
            const float px = dot(rel, right);
            const float py = dot(rel, up);
            min_px = std::min(min_px, px);
            max_px = std::max(max_px, px);
            min_py = std::min(min_py, py);
            max_py = std::max(max_py, py);
        }
    }
    const Vec3 center =
        aabb_center + right * ((min_px + max_px) * 0.5f)
        + up * ((min_py + max_py) * 0.5f);
    constexpr float fill_fraction = 0.80f;
    const float limit_x = std::max(1e-4f, fill_fraction * tan_half * aspect);
    const float limit_y = std::max(1e-4f, fill_fraction * tan_half);
    float distance = radius * 0.25f;
    for (const Triangle& triangle : triangles) {
        for (int corner = 0; corner < 3; ++corner) {
            const Vec3 rel{triangle.position[corner][0] - center.x,
                           triangle.position[corner][1] - center.y,
                           triangle.position[corner][2] - center.z};
            const float px = std::fabs(dot(rel, right));
            const float py = std::fabs(dot(rel, up));
            const float pz = dot(rel, forward);
            const float needed =
                std::max(px / limit_x, py / limit_y) - pz;
            if (std::isfinite(needed)) {
                distance = std::max(distance, needed);
            }
            const float near_guard = -pz + radius * 0.05f;
            if (std::isfinite(near_guard)) {
                distance = std::max(distance, near_guard);
            }
        }
    }
    if (!std::isfinite(distance) || distance < 0.01f) {
        distance = radius / std::sin(fov * 0.5f) * 1.12f;
    }

    Camera camera;
    camera.eye = center + view_direction * distance;
    camera.forward = forward;
    camera.right = right;
    camera.up = up;
    camera.focal = (static_cast<float>(render_height) * 0.5f) / tan_half;
    camera.width = static_cast<float>(render_width);
    camera.height = static_cast<float>(render_height);

    draw_ground_shadow(color, render_width, render_height, camera, bounds);
    const unsigned hardware = std::thread::hardware_concurrency();
    std::size_t parts = 1;
    if (triangles.size() > 20'000 && hardware > 1) {
        parts = std::min<std::size_t>(
            {2, static_cast<std::size_t>(hardware),
             std::max<std::size_t>(2, triangles.size() / 10'000)});
    }
    if (parts <= 1) {
        rasterize(triangles, 0, triangles.size(), render_width, render_height,
                  camera, bounds, depth, color, textures, texture_count);
    } else {
        std::vector<std::vector<std::uint8_t>> part_colors(
            parts - 1, color);
        std::vector<std::vector<float>> part_depths(parts - 1, depth);
        std::vector<std::thread> pool;
        std::vector<std::size_t> started;
        auto render_part = [&](std::size_t part) {
            const std::size_t begin = triangles.size() * part / parts;
            const std::size_t finish = triangles.size() * (part + 1) / parts;
            rasterize(triangles, begin, finish, render_width, render_height,
                      camera, bounds, part_depths[part - 1],
                      part_colors[part - 1], textures, texture_count);
        };
        try {
            for (std::size_t part = 1; part < parts; ++part) {
                pool.emplace_back(render_part, part);
                started.push_back(part);
            }
        } catch (...) {
        }
        const std::size_t begin = 0;
        const std::size_t finish = triangles.size() / parts;
        rasterize(triangles, begin, finish, render_width, render_height, camera,
                  bounds, depth, color, textures, texture_count);
        for (std::thread& thread : pool) {
            if (thread.joinable()) {
                thread.join();
            }
        }
        for (std::size_t part = 1; part < parts; ++part) {
            if (std::find(started.begin(), started.end(), part)
                == started.end()) {
                render_part(part);
            }
            const std::vector<float>& other = part_depths[part - 1];
            const std::vector<std::uint8_t>& other_color =
                part_colors[part - 1];
            for (std::size_t pixel = 0; pixel < depth.size(); ++pixel) {
                if (other[pixel] > depth[pixel]) {
                    depth[pixel] = other[pixel];
                    std::memcpy(color.data() + pixel * 3,
                                other_color.data() + pixel * 3, 3);
                }
            }
        }
    }

    std::size_t foreground_pixels = 0;
    for (float sample : depth) {
        if (sample > -std::numeric_limits<float>::infinity()) {
            ++foreground_pixels;
        }
    }
    if (foreground_pixels == 0) {
        return false;
    }

    const float corner_radius = std::min(
        10.0f, std::min(static_cast<float>(width), static_cast<float>(height))
                   * 0.25f);
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            std::uint32_t total[3] = {0, 0, 0};
            for (std::uint32_t sy = 0; sy < scale; ++sy) {
                for (std::uint32_t sx = 0; sx < scale; ++sx) {
                    const std::size_t pixel =
                        (static_cast<std::size_t>(y) * scale + sy) * render_width
                        + (static_cast<std::size_t>(x) * scale + sx);
                    for (int channel = 0; channel < 3; ++channel) {
                        total[channel] += color[pixel * 3 + channel];
                    }
                }
            }
            const float center_x = std::clamp(
                static_cast<float>(x) + 0.5f, corner_radius,
                static_cast<float>(width) - corner_radius);
            const float center_y = std::clamp(
                static_cast<float>(y) + 0.5f, corner_radius,
                static_cast<float>(height) - corner_radius);
            const float distance_corner =
                std::sqrt((static_cast<float>(x) + 0.5f - center_x)
                              * (static_cast<float>(x) + 0.5f - center_x)
                          + (static_cast<float>(y) + 0.5f - center_y)
                                * (static_cast<float>(y) + 0.5f - center_y));
            const float alpha =
                std::clamp(corner_radius + 0.5f - distance_corner, 0.0f, 1.0f);
            const std::size_t output =
                (static_cast<std::size_t>(y) * width + x) * 4;
            const std::uint32_t samples = scale * scale;
            out_rgba[output] = static_cast<std::uint8_t>(total[0] / samples);
            out_rgba[output + 1] = static_cast<std::uint8_t>(total[1] / samples);
            out_rgba[output + 2] = static_cast<std::uint8_t>(total[2] / samples);
            out_rgba[output + 3] =
                static_cast<std::uint8_t>(alpha * 255.0f + 0.5f);
        }
    }
    return true;
}

}  // namespace

bool render_thumbnail_textured(const std::uint8_t* data, std::size_t size,
                               const MaterialTexture* textures,
                               std::size_t texture_count,
                               std::uint32_t width, std::uint32_t height,
                               std::uint8_t* out_rgba,
                               RenderStats* stats) noexcept {
    if (data == nullptr || size == 0 || out_rgba == nullptr || width < 8
        || height < 8 || width > 1024 || height > 1024) {
        return false;
    }
    if (static_cast<std::uint64_t>(width) * height * 4
        > std::numeric_limits<std::size_t>::max()) {
        return false;
    }
    try {
        std::vector<Block> blocks;
        if (!parse_resource(data, size, blocks)) {
            return false;
        }
        Kv3Parser ctrl_parser;
        const Kv3Value* ctrl_root = nullptr;
        if (const Block* ctrl_block =
                find_block(blocks, kTag('C', 'T', 'R', 'L'))) {
            if (decode_kv3_block(data, size, *ctrl_block, ctrl_parser)) {
                ctrl_root = &ctrl_parser.root();
            }
        }
        Kv3Value empty_ctrl;
        const Kv3Value& ctrl = ctrl_root != nullptr ? *ctrl_root : empty_ctrl;
        Kv3Parser data_parser;
        if (const Block* data_block = find_block(blocks, kTag('D', 'A', 'T', 'A'))) {
            if (data_block->offset <= size
                && data_block->size <= size - data_block->offset) {
                data_parser.parse_lod_masks(data + data_block->offset,
                                            data_block->size);
            }
        }
        MeshData mesh;
        if (!build_mesh_data(data, size, blocks, ctrl, data_parser.lod_masks(),
                             mesh)) {
            return false;
        }
        std::vector<Triangle> triangles;
        Bounds bounds;
        bool any_textured = false;
        bool collected =
            collect_triangles(mesh, mesh.draw_calls, triangles, bounds,
                              textures, texture_count, &any_textured);
        if (!collected && mesh.unfiltered_draw_calls.size() > mesh.draw_calls.size()) {
            collected = collect_triangles(mesh, mesh.unfiltered_draw_calls,
                                          triangles, bounds,
                                          textures, texture_count, &any_textured);
        }
        if (!collected) {
            return false;
        }
        if (!render_mesh(triangles, bounds, width, height, out_rgba,
                         textures, texture_count)) {
            if (mesh.unfiltered_draw_calls.size() > mesh.draw_calls.size()
                && collect_triangles(mesh, mesh.unfiltered_draw_calls,
                                     triangles, bounds,
                                     textures, texture_count, &any_textured)) {
                if (!render_mesh(triangles, bounds, width, height, out_rgba,
                                 textures, texture_count)) {
                    return false;
                }
            } else {
                return false;
            }
        }
        if (stats != nullptr) {
            std::uint64_t vertex_total = 0;
            for (const VertexBuffer& buffer : mesh.vertex_buffers) {
                vertex_total += buffer.count;
            }
            stats->vertices = static_cast<std::uint32_t>(std::min<std::uint64_t>(
                vertex_total, std::numeric_limits<std::uint32_t>::max()));
            stats->triangles = static_cast<std::uint32_t>(triangles.size());
            stats->drawn_triangles = static_cast<std::uint32_t>(triangles.size());
            stats->meshopt = false;
            stats->textured = any_textured;
            for (const VertexBuffer& buffer : mesh.vertex_buffers) {
                stats->meshopt = stats->meshopt || buffer.meshopt;
            }
            for (const IndexBuffer& buffer : mesh.index_buffers) {
                stats->meshopt = stats->meshopt || buffer.meshopt;
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool render_thumbnail(const std::uint8_t* data, std::size_t size,
                      std::uint32_t width, std::uint32_t height,
                      std::uint8_t* out_rgba, RenderStats* stats) noexcept {
    return render_thumbnail_textured(data, size, nullptr, 0, width, height,
                                     out_rgba, stats);
}

std::size_t extract_vmdl_materials(const std::uint8_t* data, std::size_t size,
                                   char* out_buf, std::size_t out_cap) noexcept {
    if (!data || size < 16 || !out_buf || out_cap < 2) {
        return 0;
    }
    out_buf[0] = '\0';
    try {
        std::vector<Block> blocks;
        if (!parse_resource(data, size, blocks)) {
            return 0;
        }
        std::vector<std::string> unique;
        auto push_unique = [&](const std::string& mat) {
            if (mat.empty() || helper_material(mat) || unique.size() >= 16)
                return;
            const std::string key = normalize_mat_key(mat);
            for (const std::string& existing : unique) {
                if (normalize_mat_key(existing) == key)
                    return;
            }
            unique.push_back(mat);
        };
        auto scan_mesh_kv = [&](const Kv3Value& root) {
            MeshData tmp;
            read_draw_calls(root, tmp);
            for (const DrawCall& call : tmp.draw_calls) {
                if (!call.transparent)
                    push_unique(call.material);
            }
            if (unique.empty()) {
                for (const DrawCall& call : tmp.draw_calls)
                    push_unique(call.material);
            }
        };
        if (const Block* ctrl_block = find_block(blocks, kTag('C', 'T', 'R', 'L'))) {
            Kv3Parser ctrl_parser;
            if (decode_kv3_block(data, size, *ctrl_block, ctrl_parser)) {
                const Kv3Value* entries = kv_member(ctrl_parser.root(), "embedded_meshes");
                if (entries && entries->type == Kv3Value::Type::Array) {
                    for (const Kv3Value& entry : entries->items) {
                        std::int64_t data_block = -1;
                        if (const Kv3Value* db = kv_first_member(entry, {"m_nDataBlock", "data_block"})) {
                            kv_int(db, data_block);
                        }
                        if (data_block >= 0 && static_cast<std::size_t>(data_block) < blocks.size()) {
                            Kv3Parser mp;
                            if (decode_kv3_block(data, size, blocks[static_cast<std::size_t>(data_block)], mp)) {
                                scan_mesh_kv(mp.root());
                            }
                        }
                        if (unique.size() >= 16)
                            break;
                    }
                }
            }
        }
        if (unique.empty()) {
            if (const Block* data_block = find_block(blocks, kTag('D', 'A', 'T', 'A'))) {
                Kv3Parser dp;
                if (decode_kv3_block(data, size, *data_block, dp)) {
                    scan_mesh_kv(dp.root());
                }
            }
        }
        std::size_t written = 0;
        for (const std::string& mat : unique) {
            const std::size_t need = mat.size() + (written > 0 ? 1u : 0u);
            if (written + need >= out_cap)
                break;
            if (written > 0)
                out_buf[written++] = '\n';
            std::memcpy(out_buf + written, mat.data(), mat.size());
            written += mat.size();
        }
        out_buf[written] = '\0';
        return written;
    } catch (...) {
        out_buf[0] = '\0';
        return 0;
    }
}

bool extract_vmat_color(const std::uint8_t* vmat_data, std::size_t vmat_size,
                        char* out_path, std::size_t out_cap,
                        float out_tint[3]) noexcept {
    if (out_tint) {
        out_tint[0] = out_tint[1] = out_tint[2] = 1.0f;
    }
    if (out_path && out_cap > 0) {
        out_path[0] = '\0';
    }
    if (!vmat_data || vmat_size < 16) {
        return false;
    }
    try {
        std::vector<Block> blocks;
        if (!parse_resource(vmat_data, vmat_size, blocks)) {
            return false;
        }
        std::string color_path;
        bool has_tint = false;
        if (const Block* data_block = find_block(blocks, kTag('D', 'A', 'T', 'A'))) {
            Kv3Parser dp;
            if (decode_kv3_block(vmat_data, vmat_size, *data_block, dp)) {
                const Kv3Value& root = dp.root();
                if (const Kv3Value* texs = kv_member(root, "m_textureParams")) {
                    if (texs->type == Kv3Value::Type::Array) {
                        std::string fallback;
                        for (const Kv3Value& param : texs->items) {
                            const std::string_view name = kv_string(kv_member(param, "m_name"));
                            const std::string_view val = kv_string(kv_first_member(param, {"m_pValue", "m_value"}));
                            if (name.empty() || val.empty())
                                continue;
                            if (iequals(name, "g_tColor") || iequals(name, "g_tColorA")
                                || iequals(name, "g_tColor0") || iequals(name, "g_tAlbedo")) {
                                color_path = std::string(val);
                                break;
                            }
                            if (fallback.empty()
                                && (icontains(name, "color") || icontains(name, "albedo"))
                                && !icontains(val, "default_color")) {
                                fallback = std::string(val);
                            }
                        }
                        if (color_path.empty() && !fallback.empty()) {
                            color_path = std::move(fallback);
                        }
                    }
                }
                if (out_tint) {
                    if (const Kv3Value* vecs = kv_member(root, "m_vectorParams")) {
                        if (vecs->type == Kv3Value::Type::Array) {
                            for (const Kv3Value& param : vecs->items) {
                                const std::string_view name = kv_string(kv_member(param, "m_name"));
                                if (!iequals(name, "g_vColorTint"))
                                    continue;
                                const Kv3Value* val = kv_first_member(param, {"m_value", "m_vValue"});
                                if (val && val->type == Kv3Value::Type::Array && val->items.size() >= 3) {
                                    double rgb[3]{1.0, 1.0, 1.0};
                                    if (kv_number(&val->items[0], rgb[0])
                                        && kv_number(&val->items[1], rgb[1])
                                        && kv_number(&val->items[2], rgb[2])) {
                                        for (int c = 0; c < 3; ++c) {
                                            out_tint[c] = std::clamp(static_cast<float>(rgb[c]), 0.0f, 2.0f);
                                        }
                                        has_tint = true;
                                    }
                                }
                                break;
                            }
                        }
                    }
                }
            }
        }
        // Fallback: inspect RERL external resource references for a `_color_` / `_albedo_` `.vtex`.
        if (color_path.empty()) {
            if (const Block* rerl = find_block(blocks, kTag('R', 'E', 'R', 'L'))) {
                if (rerl->offset <= vmat_size && rerl->size <= vmat_size - rerl->offset
                    && rerl->size >= 8) {
                    const std::size_t base = rerl->offset;
                    const std::uint32_t arr_rel = read_u32_at(vmat_data, vmat_size, base);
                    const std::uint32_t arr_cnt = read_u32_at(vmat_data, vmat_size, base + 4);
                    const std::size_t arr = base + arr_rel;
                    if (arr_cnt <= 128 && arr <= base + rerl->size
                        && static_cast<std::size_t>(arr_cnt) * 16u <= (base + rerl->size) - arr) {
                        for (std::uint32_t i = 0; i < arr_cnt; ++i) {
                            const std::size_t row = arr + static_cast<std::size_t>(i) * 16u;
                            const std::uint32_t srel = read_u32_at(vmat_data, vmat_size, row + 8);
                            const std::size_t spos = row + 8 + srel;
                            if (spos >= base + rerl->size)
                                continue;
                            const char* s = reinterpret_cast<const char*>(vmat_data + spos);
                            const std::size_t max_len = (base + rerl->size) - spos;
                            const std::size_t len = strnlen(s, std::min<std::size_t>(max_len, 256));
                            const std::string_view sv(s, len);
                            if (icontains(sv, ".vtex")
                                && (icontains(sv, "_color") || icontains(sv, "_albedo")
                                    || icontains(sv, "basecolor"))
                                && !icontains(sv, "default_")) {
                                color_path = std::string(sv);
                                break;
                            }
                        }
                    }
                }
            }
        }
        if (!color_path.empty() && out_path && out_cap > 0) {
            const std::size_t copy_len = std::min(color_path.size(), out_cap - 1);
            std::memcpy(out_path, color_path.data(), copy_len);
            out_path[copy_len] = '\0';
        }
        return !color_path.empty() || has_tint;
    } catch (...) {
        return false;
    }
}

namespace detail {

bool lz4_block_decompress(const std::uint8_t* source, std::size_t source_size,
                          std::uint8_t* destination,
                          std::size_t destination_size) noexcept {
    if (source == nullptr || destination == nullptr) {
        return false;
    }
    return lz4_decompress_impl(source, source_size, destination,
                               destination_size);
}

bool meshopt_decode_vertex(const std::uint8_t* source, std::size_t source_size,
                           std::uint32_t vertex_count, std::uint32_t vertex_size,
                           std::uint8_t* destination,
                           std::size_t destination_size) noexcept {
    const std::uint32_t groups = vertex_size / 4;
    const std::uint64_t mask =
        groups >= 64 ? ~0ull : ((1ull << groups) - 1ull);
    return meshopt_vertex_impl(source, source_size, vertex_count, vertex_size,
                               destination, destination_size, mask);
}

bool meshopt_decode_index(const std::uint8_t* source, std::size_t source_size,
                          std::uint32_t index_count, std::uint32_t index_size,
                          std::uint32_t* destination,
                          std::size_t destination_count) noexcept {
    return meshopt_index_impl(source, source_size, index_count, index_size,
                              destination, destination_count);
}

}  // namespace detail
}  // namespace dolly::vmdl

DOLLY_VMDL_THUMB_EXPORT int dolly_render_vmdl_thumbnail(
    const std::uint8_t* vmdl_data, std::size_t vmdl_size, std::uint32_t width,
    std::uint32_t height, std::uint8_t* out_rgba) noexcept {
    return dolly::vmdl::render_thumbnail(vmdl_data, vmdl_size, width, height,
                                         out_rgba)
               ? 1
               : 0;
}

DOLLY_VMDL_THUMB_EXPORT int dolly_extract_vmdl_materials(
    const std::uint8_t* vmdl_data, std::size_t vmdl_size,
    char* out_buf, std::size_t out_cap) noexcept {
    return static_cast<int>(
        dolly::vmdl::extract_vmdl_materials(vmdl_data, vmdl_size, out_buf, out_cap));
}

DOLLY_VMDL_THUMB_EXPORT int dolly_extract_vmat_color(
    const std::uint8_t* vmat_data, std::size_t vmat_size,
    char* out_path, std::size_t out_cap, float* out_tint_rgb3) noexcept {
    return dolly::vmdl::extract_vmat_color(vmat_data, vmat_size, out_path, out_cap,
                                           out_tint_rgb3)
               ? 1
               : 0;
}

DOLLY_VMDL_THUMB_EXPORT int dolly_decode_vtex_mip(
    const std::uint8_t* vtex_data, std::size_t vtex_size,
    std::uint32_t max_dim, std::uint32_t* out_width, std::uint32_t* out_height,
    std::uint8_t* out_rgba, std::size_t out_cap) noexcept {
    if (!out_width || !out_height || !out_rgba)
        return 0;
    dolly::vtex::DecodedImage img;
    if (!dolly::vtex::decode_vtex_mip(vtex_data, vtex_size, max_dim, img))
        return 0;
    if (img.rgba.size() > out_cap)
        return 0;
    *out_width = img.width;
    *out_height = img.height;
    std::memcpy(out_rgba, img.rgba.data(), img.rgba.size());
    return 1;
}

DOLLY_VMDL_THUMB_EXPORT int dolly_render_vmdl_thumbnail_textured(
    const std::uint8_t* vmdl_data, std::size_t vmdl_size,
    const dolly::vmdl::MaterialTexture* textures, std::size_t texture_count,
    std::uint32_t width, std::uint32_t height, std::uint8_t* out_rgba) noexcept {
    return dolly::vmdl::render_thumbnail_textured(vmdl_data, vmdl_size, textures,
                                                  texture_count, width, height,
                                                  out_rgba)
               ? 1
               : 0;
}

DOLLY_VMDL_THUMB_EXPORT int dolly_render_vtex_card(
    const std::uint8_t* vtex_data, std::size_t vtex_size,
    std::uint32_t width, std::uint32_t height, std::uint8_t* out_rgba) noexcept {
    return dolly::vtex::render_portrait_card(vtex_data, vtex_size, width, height,
                                             out_rgba)
               ? 1
               : 0;
}
