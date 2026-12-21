#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

struct ID3D11Device;
struct ID3D11VertexShader;
struct ID3D11PixelShader;
struct ID3D11ComputeShader;

namespace dolly::shaders {

// Bumped on any change to the key, the disk format or how a blob is produced. Must match
// ABI_VERSION in tools/compile_weather_shaders.py.
constexpr uint32_t kShaderCacheAbiVersion = 1;

enum class Source : uint32_t {
    EnvRender = 0,
    WindFluid,
    Precip,
    WeatherView,
    Atmosphere,
    LensRain,
    Count
};

struct HlslSource {
    const char* name;
    const char* text; // canonical UTF-8 (LF) source, NUL-terminated
    uint32_t size;
    const uint8_t* sha256;
};
const HlslSource& hlsl_source(Source source) noexcept;

struct EmbeddedBlob {
    const char* name;
    const char* target;
    uint8_t key_sha256[32];
    const uint8_t* data;
    uint32_t size;
    uint32_t stored_size;
    bool packed;
};
const EmbeddedBlob* find_embedded(const uint8_t key_sha256[32]) noexcept;
const EmbeddedBlob* embedded_blobs(size_t* count) noexcept;

struct ShaderMacro {
    const char* name;
    const char* value;
};

struct ShaderRequest {
    const char* source_name = nullptr;
    const char* source_utf8 = nullptr;
    size_t source_bytes = 0;
    const uint8_t* source_sha256 = nullptr;
    const char* entry_point = nullptr;
    const char* target = nullptr;
    const ShaderMacro* defines = nullptr;
    uint32_t define_count = 0;
    uint32_t compile_flags = 0;
};

ShaderRequest make_request(Source source, const char* entry_point, const char* target,
                           uint32_t compile_flags, const ShaderMacro* defines = nullptr,
                           uint32_t define_count = 0) noexcept;

constexpr uint32_t kFlagsStrictO3 = (1u << 11) | (1u << 15);
constexpr uint32_t kFlagsO3 = 1u << 15;

enum class BytecodeOrigin : uint8_t { None = 0, Embedded, DiskCache, RuntimeCompiled };

struct Bytecode {
    const void* data = nullptr;
    size_t size = 0;
    BytecodeOrigin origin = BytecodeOrigin::None;
    std::shared_ptr<const std::vector<uint8_t>> owner;
};

bool sha256(const void* data, size_t size, uint8_t out[32]) noexcept;
// The canonical key (SHA-256 over length-prefixed fields: domain tag, `abi`, source digest,
// entry, target, sorted defines, flags). False when the request is malformed.
bool compute_key(const ShaderRequest& request, uint8_t out[32],
                 uint32_t abi = kShaderCacheAbiVersion) noexcept;

bool acquire_shader_bytecode(const ShaderRequest& request, Bytecode& out,
                             std::string* error = nullptr) noexcept;

bool create_vertex_shader(ID3D11Device* device, const ShaderRequest& request,
                          ID3D11VertexShader** out, std::string* error = nullptr) noexcept;
bool create_pixel_shader(ID3D11Device* device, const ShaderRequest& request,
                         ID3D11PixelShader** out, std::string* error = nullptr) noexcept;
bool create_compute_shader(ID3D11Device* device, const ShaderRequest& request,
                           ID3D11ComputeShader** out, std::string* error = nullptr) noexcept;

void precompile_batch(const ShaderRequest* requests, size_t count) noexcept;

std::filesystem::path disk_cache_directory();
uint64_t compiler_version() noexcept;

struct CacheStats {
    uint64_t compiles = 0;
    uint64_t memory_hits = 0;
    uint64_t embedded_hits = 0;
    uint64_t disk_hits = 0;
    uint64_t disk_writes = 0;
    uint64_t disk_rejects = 0;
    uint64_t create_retries = 0;
};
CacheStats cache_stats() noexcept;
void clear_process_cache() noexcept;

}
