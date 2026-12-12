// DX11 thumbnail cache for the Scene sandbox asset browser.
//
// The desktop renders 96x96 RGBA PNGs lazily into the sandbox cache. The drawer
// only ever asks for the tiles it is drawing, so this unit:
//   * decodes an existing PNG into an immutable texture + SRV (WIC, the same
//     decoder the rail background uses),
//   * keeps at most 128 SRVs in an LRU and releases the rest,
//   * re-checks a missing file at a bounded rate so a thumbnail generated on a
//     later frame pops in without a hitch,
//   * dedupes the request action so the editor is asked once, not every frame.
// The overlay's device lifetime owns every reference; release_device_resources()
// runs from the DX11 teardown path so a device reset leaves nothing behind.
#include "dolly_sandbox_catalog.hpp"

#ifdef _WIN32
#include <windows.h>
#include <d3d11.h>
#include <wincodec.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace dolly::sandbox_catalog::textures {
namespace {

constexpr std::size_t kMaxPending = 512;
constexpr double kCheckSeconds = 1.5;
constexpr double kRequestSeconds = 3.0;

struct Entry {
    ID3D11ShaderResourceView* view = nullptr;
    std::uint64_t used = 0;
};

struct Pending {
    double next_check = 0;
    double next_request = 0;
};

ID3D11Device* device = nullptr;
std::unordered_map<std::string, Entry> loaded;
std::unordered_map<std::string, Pending> pending;
std::vector<ID3D11ShaderResourceView*> retired;
std::uint64_t clock_counter = 0;
Stats counters;
std::uint64_t last_refresh_stamp = 0;
bool refresh_initialized = false;
double next_refresh_check = 0;

double now_seconds() noexcept {
    return double(GetTickCount64()) / 1000.0;
}

std::wstring wide(std::string_view text) {
    if (text.empty())
        return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                           int(text.size()), nullptr, 0);
    if (length <= 0)
        return {};
    std::wstring result(std::size_t(length), L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()),
                             result.data(), length))
        return {};
    return result;
}

std::wstring join(std::string_view cache_dir, std::string_view relpath) {
    std::wstring base = wide(cache_dir);
    if (base.size() >= 2 && (base.back() == L'\\' || base.back() == L'/'))
        base.pop_back();
    const std::wstring relative = wide(relpath);
    if (base.empty() || relative.empty())
        return {};
    base.push_back(L'\\');
    base += relative;
    return base;
}

void flush_retired() noexcept {
    for (ID3D11ShaderResourceView* view : retired)
        if (view)
            view->Release();
    retired.clear();
}

void check_refresh_stamp(std::string_view cache_dir, double now) noexcept {
    if (now < next_refresh_check || cache_dir.empty())
        return;
    next_refresh_check = now + kCheckSeconds;
    // Any SRVs retired on a previous tick are now guaranteed unused by ImGui's draw list.
    flush_retired();
    const std::wstring stamp_path = join(cache_dir, "thumbs\\.thumb_refresh");
    if (stamp_path.empty())
        return;
    std::uint64_t stamp = 0;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (GetFileAttributesExW(stamp_path.c_str(), GetFileExInfoStandard, &data)) {
        stamp = (std::uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32) |
                std::uint64_t(data.ftLastWriteTime.dwLowDateTime);
    }
    if (!refresh_initialized) {
        last_refresh_stamp = stamp;
        refresh_initialized = true;
        return;
    }
    if (stamp == 0 || stamp == last_refresh_stamp)
        return;
    last_refresh_stamp = stamp;
    // Defer releasing evicted 3D model tiles (never light tiles or 2D portraits)
    // until a later tick so any SRV already recorded into this frame's ImDrawList
    // stays valid until DX11 finishes presenting it.
    for (auto it = loaded.begin(); it != loaded.end();) {
        const std::string& id = it->first;
        const std::size_t sep = id.find('|');
        const std::string_view rel =
            sep != std::string::npos ? std::string_view(id).substr(sep + 1) : std::string_view(id);
        const bool is_light = rel.find("lights\\") != std::string_view::npos ||
                              rel.find("lights/") != std::string_view::npos;
        const bool is_portrait = rel.find("portraits\\") != std::string_view::npos ||
                                 rel.find("portraits/") != std::string_view::npos;
        const bool is_particle = rel.find("particles\\") != std::string_view::npos ||
                                 rel.find("particles/") != std::string_view::npos;
        if (!is_light && !is_portrait && !is_particle) {
            if (it->second.view)
                retired.push_back(it->second.view);
            it = loaded.erase(it);
        } else {
            ++it;
        }
    }
    pending.clear();
}

std::string key(std::string_view cache_dir, std::string_view relpath) {
    std::string result;
    result.reserve(cache_dir.size() + relpath.size() + 1);
    result.append(cache_dir);
    result.push_back('|');
    result.append(relpath);
    return result;
}

bool exists(const std::wstring& path) noexcept {
    if (path.empty())
        return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

ID3D11ShaderResourceView* decode(ID3D11Device* target, const std::wstring& path) noexcept {
    if (!target || path.empty())
        return nullptr;
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    ID3D11Texture2D* texture = nullptr;
    ID3D11ShaderResourceView* view = nullptr;
    try {
        HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&factory));
        if (SUCCEEDED(hr))
            hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                    WICDecodeMetadataCacheOnLoad, &decoder);
        if (SUCCEEDED(hr))
            hr = decoder->GetFrame(0, &frame);
        if (SUCCEEDED(hr))
            hr = factory->CreateFormatConverter(&converter);
        if (SUCCEEDED(hr))
            hr = converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                       nullptr, 0, WICBitmapPaletteTypeCustom);
        UINT width = 0, height = 0;
        if (SUCCEEDED(hr))
            hr = converter->GetSize(&width, &height);
        // Thumbnails are 96x96; reject anything that is not a sane tile.
        if (SUCCEEDED(hr) && width && height && width <= 512 && height <= 512) {
            std::vector<BYTE> pixels(std::size_t(width) * height * 4);
            hr = converter->CopyPixels(nullptr, width * 4, UINT(pixels.size()), pixels.data());
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = width;
            desc.Height = height;
            desc.MipLevels = desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_IMMUTABLE;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA initial{pixels.data(), width * 4, 0};
            if (SUCCEEDED(hr))
                hr = target->CreateTexture2D(&desc, &initial, &texture);
            if (SUCCEEDED(hr))
                hr = target->CreateShaderResourceView(texture, nullptr, &view);
        }
    } catch (...) { // A dashboard tile must never take the overlay down.
    }
    if (texture)
        texture->Release();
    if (converter)
        converter->Release();
    if (frame)
        frame->Release();
    if (decoder)
        decoder->Release();
    if (factory)
        factory->Release();
    if (SUCCEEDED(apartment))
        CoUninitialize();
    return view;
}

void evict_one() noexcept {
    auto oldest = loaded.end();
    for (auto it = loaded.begin(); it != loaded.end(); ++it)
        if (oldest == loaded.end() || it->second.used < oldest->second.used)
            oldest = it;
    if (oldest == loaded.end())
        return;
    if (oldest->second.view)
        oldest->second.view->Release();
    loaded.erase(oldest);
    ++counters.evictions;
}

void trim_pending() noexcept {
    if (pending.size() < kMaxPending)
        return;
    auto oldest = pending.end();
    for (auto it = pending.begin(); it != pending.end(); ++it)
        if (oldest == pending.end() || it->second.next_check < oldest->second.next_check)
            oldest = it;
    if (oldest != pending.end())
        pending.erase(oldest);
}

} // namespace

void attach(ID3D11Device* target) noexcept {
    if (target == device)
        return;
    release_device_resources();
    device = target;
}

void release_device_resources() noexcept {
    for (auto& item : loaded)
        if (item.second.view)
            item.second.view->Release();
    loaded.clear();
    pending.clear();
    flush_retired();
    device = nullptr;
    clock_counter = 0;
    counters = Stats{};
    last_refresh_stamp = 0;
    refresh_initialized = false;
    next_refresh_check = 0;
}

ID3D11ShaderResourceView* find(std::string_view cache_dir, std::string_view relpath) noexcept {
    if (!device || cache_dir.empty() || relpath.empty())
        return nullptr;
    const double now = now_seconds();
    check_refresh_stamp(cache_dir, now);
    const std::string id = key(cache_dir, relpath);
    const auto known = loaded.find(id);
    if (known != loaded.end()) {
        known->second.used = ++clock_counter;
        return known->second.view;
    }
    auto slot = pending.find(id);
    if (slot == pending.end()) {
        trim_pending();
        slot = pending.emplace(id, Pending{now, 0}).first;
    }
    if (now < slot->second.next_check)
        return nullptr;
    slot->second.next_check = now + kCheckSeconds;
    const std::wstring path = join(cache_dir, relpath);
    if (!exists(path)) {
        ++counters.misses;
        return nullptr;
    }
    ID3D11ShaderResourceView* view = decode(device, path);
    if (!view) {
        ++counters.misses;
        return nullptr;
    }
    if (loaded.size() >= kMaxTextures)
        evict_one();
    loaded[id] = Entry{view, ++clock_counter};
    pending.erase(slot);
    ++counters.loads;
    return view;
}

bool request_missing(std::string_view cache_dir, std::string_view relpath) noexcept {
    if (cache_dir.empty() || relpath.empty())
        return false;
    const std::string id = key(cache_dir, relpath);
    if (loaded.find(id) != loaded.end())
        return false;
    const double now = now_seconds();
    auto slot = pending.find(id);
    if (slot == pending.end()) {
        trim_pending();
        const auto inserted = pending.emplace(id, Pending{now, now + kRequestSeconds});
        slot = inserted.first;
        return true;
    }
    if (now < slot->second.next_request)
        return false;
    slot->second.next_request = now + kRequestSeconds;
    return true;
}

Stats stats() noexcept {
    Stats snapshot = counters;
    snapshot.entries = std::uint32_t(loaded.size());
    return snapshot;
}

} // namespace dolly::sandbox_catalog::textures

namespace dolly::sandbox_catalog::poses {

std::string default_dir() {
    auto read = [](const wchar_t* name) {
        wchar_t value[1024]{};
        const DWORD length = GetEnvironmentVariableW(name, value, DWORD(std::size(value)));
        return length && length < std::size(value) ? std::wstring(value, length)
                                                   : std::wstring();
    };
    std::wstring dir = read(L"DOLLY_POSE_LIBRARY_DIR");
    if (dir.empty()) {
        dir = read(L"LOCALAPPDATA");
        if (dir.empty())
            return {};
        dir += L"\\DeadlockDolly\\pose_library";
    }
    const int bytes =
        WideCharToMultiByte(CP_UTF8, 0, dir.data(), int(dir.size()), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0)
        return {};
    std::string out(std::size_t(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, dir.data(), int(dir.size()), out.data(), bytes, nullptr,
                        nullptr);
    return out;
}

} // namespace dolly::sandbox_catalog::poses

namespace dolly::sandbox_catalog::particles {

std::string default_dir() {
    auto read = [](const wchar_t* name) {
        wchar_t value[1024]{};
        const DWORD length = GetEnvironmentVariableW(name, value, DWORD(std::size(value)));
        return length && length < std::size(value) ? std::wstring(value, length)
                                                   : std::wstring();
    };
    std::wstring dir = read(L"DOLLY_PARTICLE_CATALOG_DIR");
    if (dir.empty()) {
        dir = read(L"LOCALAPPDATA");
        if (dir.empty())
            return {};
        dir += L"\\DeadlockDolly\\cache\\scene_sandbox";
    }
    const int bytes =
        WideCharToMultiByte(CP_UTF8, 0, dir.data(), int(dir.size()), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0)
        return {};
    std::string out(std::size_t(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, dir.data(), int(dir.size()), out.data(), bytes, nullptr,
                        nullptr);
    return out;
}

} // namespace dolly::sandbox_catalog::particles

#endif // _WIN32
