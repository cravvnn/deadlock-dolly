#pragma once
// Weather-stack shader bytecode: embedded DXBC compiled at build time
// (tools/compile_weather_shaders.py), a disk cache of shaders compiled at run time, and the
// run-time compiler behind both.
//
// Every shader is named by a request (source, entry point, target, defines, compile flags)
// whose canonical key is a SHA-256 over those fields. A request is served, in order, from
// the process cache, the embedded table, the disk cache
// (%LOCALAPPDATA%\DeadlockDolly\cache\shaders, or DOLLY_SHADER_CACHE_DIR), and finally
// D3DCompile, whose stripped output is written back to the disk cache atomically.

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

// The weather HLSL sources (native/shaders), in tools/compile_weather_shaders.py SOURCES order.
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
    const char* name; // e.g. "dolly_env_render.hlsl"
    const char* text; // canonical UTF-8 (LF) source, NUL-terminated
    uint32_t size;    // bytes, without the NUL
    const uint8_t* sha256;
};
// The source compiled into this binary (generated at build time).
const HlslSource& hlsl_source(Source source) noexcept;

struct EmbeddedBlob {
    const char* name;   // e.g. "env/EnvCompositePS/8"
    const char* target; // e.g. "ps_5_0"
    uint8_t key_sha256[32];
    const uint8_t* data;  // in .rdata: LZ4 block when `packed`, else the DXBC itself
    uint32_t size;        // DXBC bytes
    uint32_t stored_size; // bytes at `data`
    bool packed;
};
// Lookup by canonical key (binary search). nullptr when the request is not embedded.
const EmbeddedBlob* find_embedded(const uint8_t key_sha256[32]) noexcept;
const EmbeddedBlob* embedded_blobs(size_t* count) noexcept;

struct ShaderMacro {
    const char* name;
    const char* value; // nullptr is ""
};

struct ShaderRequest {
    const char* source_name = nullptr;
    const char* source_utf8 = nullptr;
    size_t source_bytes = 0;
    const uint8_t* source_sha256 = nullptr; // optional; computed when null
    const char* entry_point = nullptr;
    const char* target = nullptr;
    const ShaderMacro* defines = nullptr; // any order; sorted for the key
    uint32_t define_count = 0;
    uint32_t compile_flags = 0;
};

// A request for one of the built-in sources.
ShaderRequest make_request(Source source, const char* entry_point, const char* target,
                           uint32_t compile_flags, const ShaderMacro* defines = nullptr,
                           uint32_t define_count = 0) noexcept;

// D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, and level 3 alone.
constexpr uint32_t kFlagsStrictO3 = (1u << 11) | (1u << 15);
constexpr uint32_t kFlagsO3 = 1u << 15;

enum class BytecodeOrigin : uint8_t { None = 0, Embedded, DiskCache, RuntimeCompiled };

struct Bytecode {
    const void* data = nullptr;
    size_t size = 0;
    BytecodeOrigin origin = BytecodeOrigin::None;
    std::shared_ptr<const std::vector<uint8_t>> owner; // keeps `data` alive
};

bool sha256(const void* data, size_t size, uint8_t out[32]) noexcept;
// The canonical key (SHA-256 over length-prefixed fields: domain tag, `abi`, source digest,
// entry, target, sorted defines, flags). False when the request is malformed.
bool compute_key(const ShaderRequest& request, uint8_t out[32],
                 uint32_t abi = kShaderCacheAbiVersion) noexcept;

// The bytecode for `request` (see the file comment for the order). Thread-safe; a request
// already being compiled on another thread is waited for rather than compiled twice.
bool acquire_shader_bytecode(const ShaderRequest& request, Bytecode& out,
                             std::string* error = nullptr) noexcept;

// Create the shader from acquire_shader_bytecode. When the device rejects bytecode that was
// not just compiled, a disk entry is deleted, the request is compiled afresh and the
// creation retried once.
bool create_vertex_shader(ID3D11Device* device, const ShaderRequest& request,
                          ID3D11VertexShader** out, std::string* error = nullptr) noexcept;
bool create_pixel_shader(ID3D11Device* device, const ShaderRequest& request,
                         ID3D11PixelShader** out, std::string* error = nullptr) noexcept;
bool create_compute_shader(ID3D11Device* device, const ShaderRequest& request,
                           ID3D11ComputeShader** out, std::string* error = nullptr) noexcept;

// Brings every request into the process cache, compiling the ones neither cached nor
// embedded on a few worker threads. Returns at once when all are embedded.
void precompile_batch(const ShaderRequest* requests, size_t count) noexcept;

// The disk cache folder (empty when disk caching is off: DOLLY_SHADER_CACHE_DIR set to "",
// or no LOCALAPPDATA).
std::filesystem::path disk_cache_directory();
// The d3dcompiler_47.dll file version (MS << 32 | LS), 0 when unknown.
uint64_t compiler_version() noexcept;

struct CacheStats {
    uint64_t compiles = 0;      // D3DCompile calls
    uint64_t memory_hits = 0;
    uint64_t embedded_hits = 0;
    uint64_t disk_hits = 0;
    uint64_t disk_writes = 0;
    uint64_t disk_rejects = 0;  // corrupt or stale entries deleted
    uint64_t create_retries = 0;
};
CacheStats cache_stats() noexcept;
// Tests: forget the process cache (embedded and disk entries stay).
void clear_process_cache() noexcept;

} // namespace dolly::shaders
