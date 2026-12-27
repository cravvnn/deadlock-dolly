#include "dolly_overlay_assets.hpp"
#include <windows.h>
#include <d3d11.h>
#include <wincodec.h>
#include <vector>
#include <bcrypt.h>
#include <fstream>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <cstdint>

namespace dolly {
namespace {
float em_height(const void* memory, std::size_t length) {
    const auto* p = static_cast<const unsigned char*>(memory);
    const auto u16 = [&](std::size_t at) { return (unsigned(p[at]) << 8) | p[at + 1]; };
    const auto u32 = [&](std::size_t at) { return (std::uint32_t(u16(at)) << 16) | u16(at + 2); };
    if (length < 12)
        return 1;
    const auto count = u16(4);
    if (count > 64 || 12 + count * 16 > length)
        return 1;
    int asc = 0, desc = 0;
    unsigned upm = 0;
    for (unsigned i = 0; i < count; ++i) {
        const auto rec = 12 + i * 16, offset = u32(rec + 8);
        if (offset > length)
            continue;
        if (!memcmp(p + rec, "head", 4) && length - offset >= 20)
            upm = u16(offset + 18);
        if (!memcmp(p + rec, "hhea", 4) && length - offset >= 10) {
            asc = std::int16_t(u16(offset + 4));
            desc = std::int16_t(u16(offset + 6));
        }
    }
    const float ratio = upm ? float(asc - desc) / upm : 1;
    return ratio > .5f && ratio < 3 ? ratio : 1;
}
const void* resource(unsigned id, DWORD& size) {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&load_rail_font), &module))
        return nullptr;
    const auto info = FindResourceW(module, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
    if (!info)
        return nullptr;
    size = SizeofResource(module, info);
    return LockResource(LoadResource(module, info));
}
}
ImFont* load_rail_font(float size, bool heading, float* exact_px_out) {
    DWORD length = 0;
    const void* data = resource(heading ? 102 : 101, length);
    if (!data || !length)
        return nullptr;
    const float target = size * em_height(data, length);
    if (exact_px_out)
        *exact_px_out = target;
    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    config.OversampleH = config.OversampleV = 2;
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(const_cast<void*>(data), int(length), target,
                                                      &config);
}
ImFont* load_rail_medium(float size, float* exact_px_out) {
    DWORD length = 0;
    const void* data = resource(104, length);
    if (!data || !length)
        return load_rail_font(size, false, exact_px_out);
    const float target = size * em_height(data, length);
    if (exact_px_out)
        *exact_px_out = target;
    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    config.OversampleH = config.OversampleV = 2;
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(const_cast<void*>(data), int(length), target,
                                                      &config);
}
ImFont* load_rail_title(float size, float* exact_px_out) {
    static std::vector<unsigned char> cached;
    static bool checked = false;
    if (!checked) {
        checked = true;
        constexpr char expected[] =
            "93ab96ee6775596bb196797fbe4bd2f86c7cf0264c11230be63d51cd9e223c34";
        wchar_t local[MAX_PATH]{};
        const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
        if (length && length < MAX_PATH) {
            std::wstring path = std::wstring(local) + L"\\DeadlockDolly\\ui-fonts-v1\\";
            for (char c : std::string(expected))
                path += wchar_t(c);
            path += L".ttf";
            std::ifstream file(path, std::ios::binary | std::ios::ate);
            if (file && file.tellg() == 155484) {
                std::vector<unsigned char> bytes(155484);
                file.seekg(0);
                file.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
                BCRYPT_ALG_HANDLE alg = nullptr;
                unsigned char digest[32]{};
                bool valid = false;
                if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0) {
                    valid = BCryptHash(alg, nullptr, 0, bytes.data(), ULONG(bytes.size()), digest,
                                       32) >= 0;
                    BCryptCloseAlgorithmProvider(alg, 0);
                }
                constexpr char hex[] = "0123456789abcdef";
                for (unsigned i = 0; valid && i < 32; ++i)
                    valid = hex[digest[i] >> 4] == expected[i * 2] &&
                            hex[digest[i] & 15] == expected[i * 2 + 1];
                if (valid)
                    cached = std::move(bytes);
            }
        }
    }
    if (cached.empty())
        return load_rail_font(size, true, exact_px_out);
    const float target = size * em_height(cached.data(), cached.size());
    if (exact_px_out)
        *exact_px_out = target;
    void* owned = IM_ALLOC(cached.size());
    memcpy(owned, cached.data(), cached.size());
    ImFontConfig config;
    config.OversampleH = config.OversampleV = 2;
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(owned, int(cached.size()), target, &config);
}
namespace {
ID3D11ShaderResourceView* load_resource_texture(ID3D11Device* device,
                                                unsigned resource_id) noexcept {
    DWORD length = 0;
    const void* data = resource(resource_id, length);
    if (!device || !data || !length)
        return nullptr;
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    ID3D11Texture2D* texture = nullptr;
    ID3D11ShaderResourceView* result = nullptr;
    try {
        HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&factory));
        if (SUCCEEDED(hr))
            hr = factory->CreateStream(&stream);
        if (SUCCEEDED(hr))
            hr = stream->InitializeFromMemory(const_cast<BYTE*>(static_cast<const BYTE*>(data)),
                                              length);
        if (SUCCEEDED(hr))
            hr = factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad,
                                                  &decoder);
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
        if (SUCCEEDED(hr) && width && height && width <= 4096 && height <= 4096) {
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
                hr = device->CreateTexture2D(&desc, &initial, &texture);
            if (SUCCEEDED(hr))
                device->CreateShaderResourceView(texture, nullptr, &result);
        }
    } catch (...) { /* Decoration failure leaves fully functional controls. */
    }
    if (texture)
        texture->Release();
    if (converter)
        converter->Release();
    if (frame)
        frame->Release();
    if (decoder)
        decoder->Release();
    if (stream)
        stream->Release();
    if (factory)
        factory->Release();
    if (SUCCEEDED(apartment))
        CoUninitialize();
    return result;
}
}
ID3D11ShaderResourceView* load_rail_background(ID3D11Device* device) noexcept {
    return load_resource_texture(device, 103);
}
ID3D11ShaderResourceView* load_help_card_emblem(ID3D11Device* device) noexcept {
    return load_resource_texture(device, 105);
}
ID3D11ShaderResourceView* load_help_card_backdrop(ID3D11Device* device) noexcept {
    return load_resource_texture(device, 106);
}
namespace {
using Bytes = std::vector<std::uint8_t>;
unsigned rd_u16_le(const Bytes& b, std::size_t p) {
    if (p > b.size() || b.size() - p < 2)
        return 0;
    return unsigned(b[p]) | (unsigned(b[p + 1]) << 8);
}
std::uint32_t rd_u32_le(const Bytes& b, std::size_t p) {
    return rd_u16_le(b, p) | (std::uint32_t(rd_u16_le(b, p + 2)) << 16);
}
bool read_vpk_span(const std::filesystem::path& path, std::uint64_t offset, std::size_t size,
                   Bytes& out) {
    if (size > 16u * 1024u * 1024u)
        return false;
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return false;
    file.seekg(0, std::ios::end);
    const auto end = file.tellg();
    if (end < 0 || offset > std::uint64_t(end) || size > std::uint64_t(end) - offset)
        return false;
    out.resize(size);
    if (!size)
        return true;
    file.seekg(std::streamoff(offset));
    return bool(file.read(reinterpret_cast<char*>(out.data()), std::streamsize(size)));
}
bool read_vpk_cstr(const Bytes& b, std::size_t& p, std::string& out) {
    const auto start = p;
    while (p < b.size() && b[p] && p - start < 512)
        ++p;
    if (p >= b.size() || b[p])
        return false;
    out.assign(reinterpret_cast<const char*>(b.data() + start), p - start);
    ++p;
    return true;
}
ID3D11ShaderResourceView* upload_srv_2d(ID3D11Device* device, unsigned w, unsigned h,
                                        DXGI_FORMAT format, const void* pixels) noexcept {
    if (!device || !w || !h || w > 2048 || h > 2048 || !pixels)
        return nullptr;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{pixels, w * 4, 0};
    ID3D11Texture2D* tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    if (SUCCEEDED(device->CreateTexture2D(&desc, &init, &tex))) {
        device->CreateShaderResourceView(tex, nullptr, &srv);
        tex->Release();
    }
    return srv;
}
ID3D11ShaderResourceView* decode_vtex_srv(ID3D11Device* device, const Bytes& b) noexcept {
    if (!device || b.size() < 64)
        return nullptr;
    const std::size_t payload = rd_u32_le(b, 0);
    if (rd_u16_le(b, 4) != 12 || rd_u16_le(b, 6) != 1 || payload > b.size())
        return nullptr;
    const std::size_t table = 8ull + rd_u32_le(b, 8);
    const std::size_t count = rd_u32_le(b, 12);
    if (count > 64 || table > payload || count * 12 > payload - table)
        return nullptr;
    for (std::size_t i = 0; i < count; ++i) {
        const auto row = table + i * 12;
        if (rd_u32_le(b, row) != 0x41544144u)
            continue;
        const std::size_t data = row + 4ull + rd_u32_le(b, row + 4);
        const std::size_t size = rd_u32_le(b, row + 8);
        if (data > payload || size > payload - data || size < 40 || rd_u16_le(b, data) != 1)
            return nullptr;
        const unsigned w = rd_u16_le(b, data + 20);
        const unsigned h = rd_u16_le(b, data + 22);
        const unsigned depth = rd_u16_le(b, data + 24);
        const unsigned fmt = b[data + 26];
        const unsigned mips = b[data + 27];
        if (!w || !h || w > 2048 || h > 2048 || depth != 1 || !mips)
            return nullptr;
        if (fmt == 28 || fmt == 17) {
            const std::size_t bytes = std::size_t(w) * h * 4;
            if (b.size() - payload < bytes)
                return nullptr;
            const std::size_t start = b.size() - bytes;
            return upload_srv_2d(device, w, h,
                                 fmt == 28 ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM,
                                 b.data() + start);
        }
        if (fmt == 16 && b.size() - payload >= 8 && b.size() - payload <= 4u * 1024u * 1024u &&
            std::memcmp(b.data() + payload, "\x89PNG\r\n\x1a\n", 8) == 0) {
            const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            IWICImagingFactory* factory = nullptr;
            IWICStream* stream = nullptr;
            IWICBitmapDecoder* decoder = nullptr;
            IWICBitmapFrameDecode* frame = nullptr;
            IWICFormatConverter* converter = nullptr;
            ID3D11ShaderResourceView* result = nullptr;
            HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                          IID_PPV_ARGS(&factory));
            if (SUCCEEDED(hr))
                hr = factory->CreateStream(&stream);
            if (SUCCEEDED(hr))
                hr = stream->InitializeFromMemory(const_cast<BYTE*>(b.data() + payload),
                                                  DWORD(b.size() - payload));
            if (SUCCEEDED(hr))
                hr = factory->CreateDecoderFromStream(stream, nullptr,
                                                      WICDecodeMetadataCacheOnDemand, &decoder);
            if (SUCCEEDED(hr))
                hr = decoder->GetFrame(0, &frame);
            if (SUCCEEDED(hr))
                hr = factory->CreateFormatConverter(&converter);
            if (SUCCEEDED(hr))
                hr = converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA,
                                           WICBitmapDitherTypeNone, nullptr, 0,
                                           WICBitmapPaletteTypeCustom);
            UINT pw = 0, ph = 0;
            if (SUCCEEDED(hr))
                hr = converter->GetSize(&pw, &ph);
            if (SUCCEEDED(hr) && pw == w && ph == h) {
                Bytes rgba(std::size_t(w) * h * 4);
                if (SUCCEEDED(converter->CopyPixels(nullptr, w * 4, UINT(rgba.size()), rgba.data())))
                    result = upload_srv_2d(device, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, rgba.data());
            }
            if (converter) converter->Release();
            if (frame) frame->Release();
            if (decoder) decoder->Release();
            if (stream) stream->Release();
            if (factory) factory->Release();
            if (SUCCEEDED(apartment))
                CoUninitialize();
            return result;
        }
        return nullptr;
    }
    return nullptr;
}
std::filesystem::path default_game_vpk() noexcept {
    try {
        wchar_t buf[MAX_PATH]{};
        const DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
        if (!len || len >= MAX_PATH)
            return {};
        const auto exe = std::filesystem::path(buf);
        const auto vpk = exe.parent_path().parent_path().parent_path() / L"citadel" / L"pak01_dir.vpk";
        std::error_code ec;
        return std::filesystem::is_regular_file(vpk, ec) ? vpk : std::filesystem::path{};
    } catch (...) {
        return {};
    }
}
}
void load_shader_notice_art(ID3D11Device* device, ID3D11ShaderResourceView** icon_out,
                            ID3D11ShaderResourceView** chalk_out,
                            const std::filesystem::path& vpk_override) noexcept {
    if (icon_out)
        *icon_out = nullptr;
    if (chalk_out)
        *chalk_out = nullptr;
    if (!device || (!icon_out && !chalk_out))
        return;
    try {
        std::error_code ec;
        const std::filesystem::path vpk = !vpk_override.empty() ? vpk_override : default_game_vpk();
        if (vpk.empty() || !std::filesystem::is_regular_file(vpk, ec))
            return;
        Bytes header;
        if (!read_vpk_span(vpk, 0, 28, header))
            return;
        const auto sig = rd_u32_le(header, 0);
        const auto ver = rd_u32_le(header, 4);
        const auto tree_size = rd_u32_le(header, 8);
        if (sig != 0x55aa1234u || (ver != 1 && ver != 2) || !tree_size)
            return;
        const unsigned header_size = ver == 2 ? 28u : 12u;
        Bytes tree;
        if (!read_vpk_span(vpk, header_size, tree_size, tree))
            return;
        bool need_icon = icon_out != nullptr;
        bool need_chalk = chalk_out != nullptr;
        std::size_t p = 0;
        std::string ext, folder, name;
        while ((need_icon || need_chalk) && read_vpk_cstr(tree, p, ext) && !ext.empty()) {
            while ((need_icon || need_chalk) && read_vpk_cstr(tree, p, folder) && !folder.empty()) {
                while ((need_icon || need_chalk) && read_vpk_cstr(tree, p, name) && !name.empty()) {
                    if (p + 18 > tree.size())
                        return;
                    const auto preload = rd_u16_le(tree, p + 4);
                    const auto archive = rd_u16_le(tree, p + 6);
                    const auto offset = rd_u32_le(tree, p + 8);
                    const auto length = rd_u32_le(tree, p + 12);
                    const auto term = rd_u16_le(tree, p + 16);
                    p += 18;
                    if (term != 0xffffu || preload > tree.size() - p)
                        return;
                    ID3D11ShaderResourceView** target = nullptr;
                    if (ext == "vtex_c") {
                        if (need_icon && folder == "panorama/images/hud/abilities/familiar" &&
                            name == "familiar_helpers_psd") {
                            target = icon_out;
                            need_icon = false;
                        } else if (need_chalk && folder == "panorama/images/hideout" &&
                                   name == "chalk_doodle07_psd") {
                            target = chalk_out;
                            need_chalk = false;
                        }
                    }
                    if (target && length <= 8u * 1024u * 1024u &&
                        (archive <= 999 || archive == 0x7fffu)) {
                        std::filesystem::path src = vpk;
                        std::uint64_t start = offset;
                        if (archive == 0x7fffu) {
                            start += header_size + tree.size();
                        } else {
                            char suffix[24]{};
                            std::snprintf(suffix, sizeof(suffix), "pak01_%03u.vpk", archive);
                            src = vpk.parent_path() / suffix;
                        }
                        Bytes resource(tree.begin() + p, tree.begin() + p + preload);
                        Bytes tail;
                        if (read_vpk_span(src, start, length, tail)) {
                            resource.insert(resource.end(), tail.begin(), tail.end());
                            *target = decode_vtex_srv(device, resource);
                        }
                    }
                    p += preload;
                }
            }
        }
    } catch (...) {
    }
}
}
