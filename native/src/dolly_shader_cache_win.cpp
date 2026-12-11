// Weather-stack shader bytecode cache: embedded DXBC, disk cache, run-time compiler.
// See dolly_shader_cache.hpp.

#include "dolly_shader_cache.hpp"

#include "dolly_zstd_lz4.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

namespace dolly::shaders {
namespace {

using Microsoft::WRL::ComPtr;
using Key = std::array<uint8_t, 32>;

constexpr char kDomainTag[8] = {'D', 'L', 'Y', 'D', 'X', 'B', 'C', '1'};
constexpr char kDiskMagic[8] = {'D', 'L', 'Y', 'S', 'H', 'D', 'R', '1'};
constexpr uint32_t kMinPayload = 32;
constexpr uint32_t kMaxPayload = 2u * 1024u * 1024u;
constexpr size_t kEvictAboveFiles = 256;
constexpr uint64_t kEvictAboveBytes = 32ull * 1024 * 1024;
constexpr size_t kEvictToFiles = 192;
constexpr uint64_t kEvictToBytes = 24ull * 1024 * 1024;

#pragma pack(push, 1)
struct DiskShaderHeader {
    char magic[8];
    uint32_t abi_version;
    uint32_t payload_size;
    uint64_t compiler_ver;
    uint8_t key_sha256[32];
    uint8_t payload_sha256[32];
};
#pragma pack(pop)
static_assert(sizeof(DiskShaderHeader) == 88, "disk shader header layout");

struct Entry {
    std::shared_ptr<const std::vector<uint8_t>> owner; // heap bytes (decoded / disk / compiled)
    const uint8_t* data = nullptr;
    size_t size = 0;
    BytecodeOrigin origin = BytecodeOrigin::None;
};

std::mutex gMutex;
std::condition_variable gDone;
std::map<Key, Entry> gCache;
std::set<Key> gInFlight;
std::atomic<uint64_t> gCompiles{0}, gMemoryHits{0}, gEmbeddedHits{0}, gDiskHits{0},
    gDiskWrites{0}, gDiskRejects{0}, gCreateRetries{0};
std::once_flag gEvictOnce;

bool is_dxbc(const uint8_t* data, size_t size) noexcept {
    return data && size >= kMinPayload && std::memcmp(data, "DXBC", 4) == 0;
}

void set_error(std::string* error, const std::string& text) {
    if (error)
        *error = text;
}

std::string request_name(const ShaderRequest& r) {
    std::string name = r.source_name ? r.source_name : "?";
    name += ":";
    name += r.entry_point ? r.entry_point : "?";
    return name;
}

std::string hex(const uint8_t* bytes, size_t n) {
    static const char digits[] = "0123456789abcdef";
    std::string out(n * 2, '0');
    for (size_t i = 0; i < n; ++i) {
        out[i * 2] = digits[bytes[i] >> 4];
        out[i * 2 + 1] = digits[bytes[i] & 15];
    }
    return out;
}

// ---- hashing ----

class Hasher {
public:
    Hasher() noexcept {
        if (BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
            alg_ = nullptr;
            return;
        }
        if (BCryptCreateHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0) < 0)
            hash_ = nullptr;
    }
    ~Hasher() {
        if (hash_)
            BCryptDestroyHash(hash_);
        if (alg_)
            BCryptCloseAlgorithmProvider(alg_, 0);
    }
    Hasher(const Hasher&) = delete;
    Hasher& operator=(const Hasher&) = delete;
    bool ok() const noexcept { return hash_ != nullptr && good_; }
    void add(const void* data, size_t size) noexcept {
        if (!hash_ || size > 0xFFFFFFFFu) {
            good_ = false;
            return;
        }
        if (size && BCryptHashData(hash_, static_cast<PUCHAR>(const_cast<void*>(data)), ULONG(size),
                                   0) < 0)
            good_ = false;
    }
    // A uint32 little-endian length, then the bytes.
    void field(const void* data, size_t size) noexcept {
        const uint32_t n = static_cast<uint32_t>(size);
        add(&n, sizeof(n));
        add(data, size);
    }
    bool finish(uint8_t out[32]) noexcept {
        return ok() && BCryptFinishHash(hash_, out, 32, 0) >= 0;
    }

private:
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
    bool good_ = true;
};

// ---- the disk cache ----

std::wstring env_var(const wchar_t* name, bool& set) {
    SetLastError(ERROR_SUCCESS);
    wchar_t buffer[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(name, buffer, MAX_PATH);
    if (n == 0) {
        set = GetLastError() != ERROR_ENVVAR_NOT_FOUND;
        return {};
    }
    set = true;
    if (n < MAX_PATH)
        return std::wstring(buffer, n);
    std::wstring wide(n, L'\0');
    const DWORD got = GetEnvironmentVariableW(name, wide.data(), n);
    if (got == 0 || got >= n)
        return {};
    wide.resize(got);
    return wide;
}

bool disk_key(const Key& key, uint64_t compiler, uint8_t out[32]) noexcept {
    Hasher h;
    h.field(key.data(), key.size());
    h.field(&compiler, sizeof(compiler));
    h.field("DISK", 4);
    return h.finish(out);
}

std::filesystem::path disk_path(const Key& key, uint64_t compiler) {
    const auto dir = disk_cache_directory();
    if (dir.empty())
        return {};
    uint8_t name[32];
    if (!disk_key(key, compiler, name))
        return {};
    return dir / (hex(name, 32) + ".dxbc");
}

void reject_disk_entry(const std::filesystem::path& path) noexcept {
    if (path.empty())
        return;
    DeleteFileW(path.c_str());
    ++gDiskRejects;
}

// A valid cached DXBC for `key`, or nothing (a bad file is deleted).
std::shared_ptr<const std::vector<uint8_t>> read_disk(const Key& key, uint64_t compiler) {
    std::shared_ptr<const std::vector<uint8_t>> none;
    const auto path = disk_path(key, compiler);
    if (path.empty())
        return none;
    struct ScopedHandle {
        HANDLE h = INVALID_HANDLE_VALUE;
        ~ScopedHandle() {
            if (h != INVALID_HANDLE_VALUE)
                CloseHandle(h);
        }
    };
    ScopedHandle file{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (file.h == INVALID_HANDLE_VALUE)
        return none;
    LARGE_INTEGER size{};
    std::vector<uint8_t> bytes;
    bool read_ok = GetFileSizeEx(file.h, &size) && size.QuadPart >= LONGLONG(sizeof(DiskShaderHeader)) &&
                   size.QuadPart <= LONGLONG(sizeof(DiskShaderHeader) + kMaxPayload);
    if (read_ok) {
        bytes.resize(size_t(size.QuadPart));
        DWORD got = 0;
        read_ok = ReadFile(file.h, bytes.data(), DWORD(bytes.size()), &got, nullptr) &&
                  got == bytes.size();
    }
    DiskShaderHeader header{};
    if (read_ok)
        std::memcpy(&header, bytes.data(), sizeof(header));
    const uint8_t* payload = read_ok ? bytes.data() + sizeof(DiskShaderHeader) : nullptr;
    uint8_t digest[32]{};
    const bool valid =
        read_ok && std::memcmp(header.magic, kDiskMagic, 8) == 0 &&
        header.abi_version == kShaderCacheAbiVersion && header.payload_size >= kMinPayload &&
        header.payload_size <= kMaxPayload &&
        bytes.size() == sizeof(DiskShaderHeader) + header.payload_size &&
        header.compiler_ver == compiler && std::memcmp(header.key_sha256, key.data(), 32) == 0 &&
        is_dxbc(payload, header.payload_size) && sha256(payload, header.payload_size, digest) &&
        std::memcmp(digest, header.payload_sha256, 32) == 0;
    if (!valid) {
        reject_disk_entry(path);
        return none;
    }
    return std::make_shared<const std::vector<uint8_t>>(payload, payload + header.payload_size);
}

void evict_disk_cache(const std::filesystem::path& dir) noexcept {
    try {
        struct File {
            std::filesystem::path path;
            std::filesystem::file_time_type when;
            uint64_t size;
        };
        std::vector<File> files;
        uint64_t total = 0;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end;
             it.increment(ec)) {
            if (it->path().extension() != L".dxbc")
                continue;
            std::error_code fe;
            const uint64_t size = it->file_size(fe);
            const auto when = it->last_write_time(fe);
            if (fe)
                continue;
            files.push_back({it->path(), when, size});
            total += size;
        }
        if (files.size() <= kEvictAboveFiles && total <= kEvictAboveBytes)
            return;
        std::sort(files.begin(), files.end(),
                  [](const File& a, const File& b) { return a.when < b.when; });
        size_t count = files.size();
        for (const File& f : files) {
            if (count <= kEvictToFiles && total <= kEvictToBytes)
                break;
            if (DeleteFileW(f.path.c_str())) {
                --count;
                total -= std::min(total, f.size);
            }
        }
    } catch (...) {
    }
}

void write_disk(const Key& key, uint64_t compiler, const std::vector<uint8_t>& dxbc) noexcept {
    try {
        if (dxbc.size() < kMinPayload || dxbc.size() > kMaxPayload)
            return;
        const auto path = disk_path(key, compiler);
        if (path.empty())
            return;
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        DiskShaderHeader header{};
        std::memcpy(header.magic, kDiskMagic, 8);
        header.abi_version = kShaderCacheAbiVersion;
        header.payload_size = static_cast<uint32_t>(dxbc.size());
        header.compiler_ver = compiler;
        std::memcpy(header.key_sha256, key.data(), 32);
        if (!sha256(dxbc.data(), dxbc.size(), header.payload_sha256))
            return;
        std::wstring tmp = path.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                           std::to_wstring(GetCurrentThreadId()) + L".tmp";
        HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return;
        DWORD wrote_header = 0, wrote_payload = 0;
        const bool ok =
            WriteFile(file, &header, sizeof(header), &wrote_header, nullptr) &&
            wrote_header == sizeof(header) &&
            WriteFile(file, dxbc.data(), DWORD(dxbc.size()), &wrote_payload, nullptr) &&
            wrote_payload == dxbc.size() && FlushFileBuffers(file);
        CloseHandle(file);
        if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(),
                                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tmp.c_str());
            return;
        }
        ++gDiskWrites;
        std::call_once(gEvictOnce, [&] { evict_disk_cache(path.parent_path()); });
    } catch (...) {
    }
}

// ---- compiling ----

bool compile(const ShaderRequest& r, std::vector<uint8_t>& out, std::string* error) {
    std::vector<D3D_SHADER_MACRO> macros;
    macros.reserve(r.define_count + 1);
    for (uint32_t i = 0; i < r.define_count; ++i)
        macros.push_back({r.defines[i].name, r.defines[i].value ? r.defines[i].value : ""});
    macros.push_back({nullptr, nullptr});
    ComPtr<ID3DBlob> code, messages, stripped;
    ++gCompiles;
    const HRESULT hr = D3DCompile(r.source_utf8, r.source_bytes, r.source_name, macros.data(),
                                  nullptr, r.entry_point, r.target, r.compile_flags, 0, &code,
                                  &messages);
    if (FAILED(hr) || !code) {
        std::string text = request_name(r) + " compile failed: ";
        text += messages ? std::string(static_cast<const char*>(messages->GetBufferPointer()),
                                       messages->GetBufferSize())
                         : std::string("unknown");
        set_error(error, text);
        return false;
    }
    const UINT strip = D3DCOMPILER_STRIP_REFLECTION_DATA | D3DCOMPILER_STRIP_DEBUG_INFO |
                       D3DCOMPILER_STRIP_PRIVATE_DATA;
    ID3DBlob* use = code.Get();
    if (SUCCEEDED(D3DStripShader(code->GetBufferPointer(), code->GetBufferSize(), strip,
                                 &stripped)) &&
        stripped)
        use = stripped.Get();
    const auto* bytes = static_cast<const uint8_t*>(use->GetBufferPointer());
    out.assign(bytes, bytes + use->GetBufferSize());
    if (!is_dxbc(out.data(), out.size())) {
        set_error(error, request_name(r) + " compiled to something other than DXBC");
        return false;
    }
    return true;
}

bool resolve_source(const ShaderRequest& in, ShaderRequest& r, uint8_t digest[32]) noexcept {
    r = in;
    if (!r.source_utf8 || !r.entry_point || !r.target || (r.define_count && !r.defines))
        return false;
    if (!r.source_sha256) {
        if (!sha256(r.source_utf8, r.source_bytes, digest))
            return false;
        r.source_sha256 = digest;
    }
    return true;
}

// Fills `entry` for `key` from the embedded table or the disk, or by compiling.
bool load_entry(const ShaderRequest& r, const Key& key, bool fresh, Entry& entry,
                std::string* error) {
    if (!fresh) {
        if (const EmbeddedBlob* blob = find_embedded(key.data())) {
            if (!blob->packed && is_dxbc(blob->data, blob->size)) {
                entry = {nullptr, blob->data, blob->size, BytecodeOrigin::Embedded};
                ++gEmbeddedHits;
                return true;
            }
            if (blob->packed) {
                auto bytes = std::make_shared<std::vector<uint8_t>>(blob->size);
                size_t written = 0;
                if (dolly::map_grid::detail::lz4_decompress_block(
                        blob->data, blob->stored_size, bytes->data(), bytes->size(), nullptr, 0,
                        written) &&
                    written == blob->size && is_dxbc(bytes->data(), bytes->size())) {
                    entry = {bytes, bytes->data(), bytes->size(), BytecodeOrigin::Embedded};
                    ++gEmbeddedHits;
                    return true;
                }
            }
            // A damaged embedded blob falls through to the disk cache and the compiler.
        }
        if (auto bytes = read_disk(key, compiler_version())) {
            entry = {bytes, bytes->data(), bytes->size(), BytecodeOrigin::DiskCache};
            ++gDiskHits;
            return true;
        }
    }
    auto bytes = std::make_shared<std::vector<uint8_t>>();
    if (!compile(r, *bytes, error))
        return false;
    write_disk(key, compiler_version(), *bytes);
    entry = {bytes, bytes->data(), bytes->size(), BytecodeOrigin::RuntimeCompiled};
    return true;
}

bool acquire(const ShaderRequest& in, Bytecode& out, bool fresh, std::string* error) {
    out = {};
    ShaderRequest r;
    uint8_t digest[32];
    Key key{};
    if (!resolve_source(in, r, digest) || !compute_key(r, key.data())) {
        set_error(error, request_name(in) + ": invalid shader request");
        return false;
    }
    {
        std::unique_lock<std::mutex> lock(gMutex);
        gDone.wait(lock, [&] { return gInFlight.count(key) == 0; });
        if (!fresh) {
            const auto it = gCache.find(key);
            if (it != gCache.end()) {
                ++gMemoryHits;
                out = {it->second.data, it->second.size, it->second.origin, it->second.owner};
                return true;
            }
        }
        gInFlight.insert(key);
    }
    Entry entry;
    std::string why;
    bool ok = false;
    try {
        ok = load_entry(r, key, fresh, entry, &why);
    } catch (...) {
        why = request_name(r) + ": out of memory";
    }
    {
        std::lock_guard<std::mutex> lock(gMutex);
        if (ok)
            gCache[key] = entry;
        gInFlight.erase(key);
    }
    gDone.notify_all();
    if (!ok) {
        set_error(error, why);
        return false;
    }
    out = {entry.data, entry.size, entry.origin, entry.owner};
    return true;
}

template <typename Shader, typename Create>
bool create_with_retry(const ShaderRequest& request, Shader** out, std::string* error,
                       const char* kind, Create create) noexcept {
    if (!out) {
        set_error(error, "no output shader");
        return false;
    }
    *out = nullptr;
    try {
        Bytecode bc;
        if (!acquire(request, bc, false, error))
            return false;
        if (SUCCEEDED(create(bc.data, bc.size, out)))
            return true;
        if (bc.origin == BytecodeOrigin::RuntimeCompiled) {
            set_error(error, std::string(kind) + " creation failed for " + request_name(request));
            return false;
        }
        // The device refused cached or embedded bytecode: drop a disk copy and compile afresh.
        ++gCreateRetries;
        if (bc.origin == BytecodeOrigin::DiskCache) {
            ShaderRequest r;
            uint8_t digest[32];
            Key key{};
            if (resolve_source(request, r, digest) && compute_key(r, key.data()))
                reject_disk_entry(disk_path(key, compiler_version()));
        }
        Bytecode again;
        if (!acquire(request, again, true, error))
            return false;
        if (SUCCEEDED(create(again.data, again.size, out)))
            return true;
        set_error(error, std::string(kind) + " creation failed for " + request_name(request));
        return false;
    } catch (...) {
        set_error(error, std::string(kind) + " creation failed: out of memory");
        return false;
    }
}

} // namespace

bool sha256(const void* data, size_t size, uint8_t out[32]) noexcept {
    Hasher h;
    h.add(data, size);
    return h.finish(out);
}

bool compute_key(const ShaderRequest& request, uint8_t out[32], uint32_t abi) noexcept {
    try {
        if (!request.entry_point || !request.target || (request.define_count && !request.defines))
            return false;
        uint8_t digest[32];
        const uint8_t* source = request.source_sha256;
        if (!source) {
            if (!request.source_utf8 || !sha256(request.source_utf8, request.source_bytes, digest))
                return false;
            source = digest;
        }
        std::vector<std::pair<std::string, std::string>> defines;
        defines.reserve(request.define_count);
        for (uint32_t i = 0; i < request.define_count; ++i) {
            if (!request.defines[i].name)
                return false;
            defines.emplace_back(request.defines[i].name,
                                 request.defines[i].value ? request.defines[i].value : "");
        }
        std::sort(defines.begin(), defines.end());
        Hasher h;
        h.field(kDomainTag, sizeof(kDomainTag));
        h.field(&abi, sizeof(abi));
        h.field(source, 32);
        h.field(request.entry_point, std::strlen(request.entry_point));
        h.field(request.target, std::strlen(request.target));
        const uint32_t count = static_cast<uint32_t>(defines.size());
        h.field(&count, sizeof(count));
        for (const auto& d : defines) {
            h.field(d.first.data(), d.first.size());
            h.field(d.second.data(), d.second.size());
        }
        h.field(&request.compile_flags, sizeof(request.compile_flags));
        return h.finish(out);
    } catch (...) {
        return false;
    }
}

ShaderRequest make_request(Source source, const char* entry_point, const char* target,
                           uint32_t compile_flags, const ShaderMacro* defines,
                           uint32_t define_count) noexcept {
    const HlslSource& s = hlsl_source(source);
    ShaderRequest r;
    r.source_name = s.name;
    r.source_utf8 = s.text;
    r.source_bytes = s.size;
    r.source_sha256 = s.sha256;
    r.entry_point = entry_point;
    r.target = target;
    r.defines = defines;
    r.define_count = define_count;
    r.compile_flags = compile_flags;
    return r;
}

bool acquire_shader_bytecode(const ShaderRequest& request, Bytecode& out,
                             std::string* error) noexcept {
    try {
        return acquire(request, out, false, error);
    } catch (...) {
        set_error(error, "shader cache: out of memory");
        return false;
    }
}

bool create_vertex_shader(ID3D11Device* device, const ShaderRequest& request,
                          ID3D11VertexShader** out, std::string* error) noexcept {
    if (!device) {
        set_error(error, "null D3D11 device");
        return false;
    }
    return create_with_retry(request, out, error, "vertex shader",
                             [&](const void* data, size_t size, ID3D11VertexShader** shader) {
                                 return device->CreateVertexShader(data, size, nullptr, shader);
                             });
}

bool create_pixel_shader(ID3D11Device* device, const ShaderRequest& request,
                         ID3D11PixelShader** out, std::string* error) noexcept {
    if (!device) {
        set_error(error, "null D3D11 device");
        return false;
    }
    return create_with_retry(request, out, error, "pixel shader",
                             [&](const void* data, size_t size, ID3D11PixelShader** shader) {
                                 return device->CreatePixelShader(data, size, nullptr, shader);
                             });
}

bool create_compute_shader(ID3D11Device* device, const ShaderRequest& request,
                           ID3D11ComputeShader** out, std::string* error) noexcept {
    if (!device) {
        set_error(error, "null D3D11 device");
        return false;
    }
    return create_with_retry(request, out, error, "compute shader",
                             [&](const void* data, size_t size, ID3D11ComputeShader** shader) {
                                 return device->CreateComputeShader(data, size, nullptr, shader);
                             });
}

void precompile_batch(const ShaderRequest* requests, size_t count) noexcept {
    if (!requests || count == 0)
        return;
    try {
        // Requests already in the process cache, or embedded and stored raw, need nothing.
        // The rest (packed embedded blobs to unpack, disk entries, compiles) go to workers.
        std::vector<ShaderRequest> pending;
        std::set<Key> seen;
        for (size_t i = 0; i < count; ++i) {
            ShaderRequest r;
            uint8_t digest[32];
            Key key{};
            if (!resolve_source(requests[i], r, digest) || !compute_key(r, key.data()))
                continue;
            if (!seen.insert(key).second)
                continue;
            {
                std::lock_guard<std::mutex> lock(gMutex);
                if (gCache.count(key))
                    continue;
            }
            pending.push_back(requests[i]);
        }
        if (pending.empty())
            return;
        // Unpacking an embedded blob takes well under a millisecond: do those here.
        std::vector<ShaderRequest> heavy;
        for (const ShaderRequest& r : pending) {
            Key key{};
            ShaderRequest resolved;
            uint8_t digest[32];
            if (resolve_source(r, resolved, digest) && compute_key(resolved, key.data()) &&
                find_embedded(key.data())) {
                Bytecode ignored;
                acquire(r, ignored, false, nullptr);
            } else {
                heavy.push_back(r);
            }
        }
        if (heavy.empty())
            return;
        const unsigned hw = std::max(2u, std::min(std::thread::hardware_concurrency(), 6u));
        const size_t workers = std::min<size_t>(heavy.size(), hw);
        std::atomic<size_t> cursor{0};
        const auto work = [&] {
            for (size_t i = cursor++; i < heavy.size(); i = cursor++) {
                Bytecode ignored;
                acquire_shader_bytecode(heavy[i], ignored, nullptr);
            }
        };
        std::vector<std::thread> threads;
        threads.reserve(workers > 0 ? workers - 1 : 0);
        for (size_t i = 1; i < workers; ++i) {
            try {
                threads.emplace_back(work);
            } catch (...) {
                break;
            }
        }
        work();
        for (auto& t : threads)
            t.join();
    } catch (...) {
    }
}

std::filesystem::path disk_cache_directory() {
    try {
        bool set = false;
        const std::wstring override_dir = env_var(L"DOLLY_SHADER_CACHE_DIR", set);
        if (set)
            return override_dir.empty() ? std::filesystem::path() : std::filesystem::path(override_dir);
        const std::wstring local = env_var(L"LOCALAPPDATA", set);
        if (local.empty())
            return {};
        return std::filesystem::path(local) / L"DeadlockDolly" / L"cache" / L"shaders";
    } catch (...) {
        return {};
    }
}

uint64_t compiler_version() noexcept {
    static const uint64_t version = []() -> uint64_t {
        HMODULE module = GetModuleHandleW(L"d3dcompiler_47.dll");
        if (!module)
            return 0;
        // RT_VERSION is 16 (the narrow macro does not convert to LPCWSTR).
        HRSRC info = FindResourceW(module, MAKEINTRESOURCEW(VS_VERSION_INFO), MAKEINTRESOURCEW(16));
        if (!info)
            return 0;
        HGLOBAL loaded = LoadResource(module, info);
        const auto* bytes = loaded ? static_cast<const uint8_t*>(LockResource(loaded)) : nullptr;
        const DWORD size = SizeofResource(module, info);
        if (!bytes || size < sizeof(VS_FIXEDFILEINFO))
            return 0;
        for (DWORD at = 0; at + sizeof(VS_FIXEDFILEINFO) <= size; at += 4) {
            VS_FIXEDFILEINFO fixed{};
            std::memcpy(&fixed, bytes + at, sizeof(fixed));
            if (fixed.dwSignature == 0xFEEF04BDu)
                return (uint64_t(fixed.dwFileVersionMS) << 32) | fixed.dwFileVersionLS;
        }
        return 0;
    }();
    return version;
}

CacheStats cache_stats() noexcept {
    CacheStats s;
    s.compiles = gCompiles.load();
    s.memory_hits = gMemoryHits.load();
    s.embedded_hits = gEmbeddedHits.load();
    s.disk_hits = gDiskHits.load();
    s.disk_writes = gDiskWrites.load();
    s.disk_rejects = gDiskRejects.load();
    s.create_retries = gCreateRetries.load();
    return s;
}

void clear_process_cache() noexcept {
    std::unique_lock<std::mutex> lock(gMutex);
    gDone.wait(lock, [] { return gInFlight.empty(); });
    gCache.clear();
}

} // namespace dolly::shaders
