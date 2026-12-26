#include "dolly_custom_mesh_dx11.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d2d1.h>
#ifdef GetGlyphIndices
#undef GetGlyphIndices
#endif
#include <dwrite.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace dolly::custom_mesh_wire {

namespace {
bool finite_f(float v) noexcept { return std::isfinite(v); }

bool has_unsafe_prefix(std::string_view p) noexcept {
    if (p.size() < 2)
        return false;
    const bool s0 = (p[0] == '\\' || p[0] == '/');
    const bool s1 = (p[1] == '\\' || p[1] == '/');
    if (s0 && s1)
        return true;
    if (s0 && p.size() >= 3 && p[1] == '?' && p[2] == '?')
        return true;
    return false;
}
}  // namespace

bool is_safe_mesh_file_path(std::string_view path) noexcept {
    if (path.empty())
        return false;
    for (char ch : path) {
        if (ch == '\0')
            return false;
    }
    std::string_view trimmed = path;
    while (!trimmed.empty() &&
           (trimmed.front() == ' ' || trimmed.front() == '\t' ||
            trimmed.front() == '\r' || trimmed.front() == '\n'))
        trimmed.remove_prefix(1);
    while (!trimmed.empty() &&
           (trimmed.back() == ' ' || trimmed.back() == '\t' ||
            trimmed.back() == '\r' || trimmed.back() == '\n'))
        trimmed.remove_suffix(1);
    if (trimmed.empty() || has_unsafe_prefix(path) || has_unsafe_prefix(trimmed))
        return false;

    std::size_t pos = 0;
    while (pos <= trimmed.size()) {
        std::size_t sep = trimmed.find_first_of("/\\", pos);
        if (sep == std::string_view::npos)
            sep = trimmed.size();
        if (trimmed.substr(pos, sep - pos) == "..")
            return false;
        if (sep == trimmed.size())
            break;
        pos = sep + 1;
    }

    if (trimmed.size() < 4)
        return false;
    const std::string_view ext = trimmed.substr(trimmed.size() - 4);
    auto eq_ci4 = [](std::string_view a, const char b[5]) noexcept {
        for (int i = 0; i < 4; ++i) {
            if (std::tolower(static_cast<unsigned char>(a[i])) != b[i])
                return false;
        }
        return true;
    };
    return eq_ci4(ext, ".glb") || eq_ci4(ext, ".obj");
}

bool decode(const WireBlock& block, Config& out) noexcept {
    const Header& h = block.header;
    if (std::memcmp(h.magic, kMagic, sizeof(kMagic)) != 0 || h.abi != kAbi ||
        (h.sequence & 1u) != 0 || h.count > kMaxSlots ||
        h.reserved[0] != 0 || h.reserved[1] != 0 || h.reserved[2] != 0)
        return false;
    Config decoded{};
    decoded.sequence = h.sequence;
    for (std::uint32_t i = 0; i < h.count; ++i) {
        const MeshWireRow& r = block.rows[i];
        if (r.uid == 0 || r.mesh_kind > kMeshKindText3d || r.shader_mode >= kShaderModeCount ||
            (r.flags & ~kFlagMask) != 0)
            continue;
        bool ok = true;
        for (int k = 0; k < 6; ++k)
            if (r.reserved[k] != 0)
                ok = false;
        for (int k = 0; k < 4; ++k)
            ok &= finite_f(r.tint_rgba[k]);
        for (int k = 0; k < 3; ++k)
            ok &= finite_f(r.emissive_rgb[k]);
        ok &= finite_f(r.emissive_intensity) && finite_f(r.roughness) && finite_f(r.metallic) &&
              finite_f(r.outline_width) && finite_f(r.text_size) && finite_f(r.text_extrude) &&
              finite_f(r.text_bevel);
        if (!ok || !std::memchr(r.font_name, 0, sizeof(r.font_name)) ||
            !std::memchr(r.source_text_or_path, 0, sizeof(r.source_text_or_path)))
            continue;
        if (r.mesh_kind == kMeshKindFile && !is_safe_mesh_file_path(r.source_text_or_path))
            continue;
        bool dup = false;
        for (std::uint32_t j = 0; j < decoded.count; ++j)
            if (decoded.rows[j].uid == r.uid)
                dup = true;
        if (dup)
            continue;
        decoded.rows[decoded.count++] = r;
    }
    out = decoded;
    return true;
}

}  // namespace dolly::custom_mesh_wire

namespace dolly::custom_mesh_dx11 {

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr std::size_t kMaxMeshFileBytes = 64u * 1024u * 1024u;
constexpr std::size_t kMaxVertices = 2000000u;
constexpr std::size_t kMaxIndices = 6000000u;
constexpr std::size_t kMaxGpuCacheEntries = 32u;
constexpr std::uint32_t kIdleReclaimFrames = 180u;

// ---------------------------------------------------------------------------
// Minimal clean-room JSON DOM parser (RFC 8259 subset sufficient for glTF 2.0)
// ---------------------------------------------------------------------------
struct JsonVal {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<JsonVal> arr;
    std::map<std::string, JsonVal> obj;

    const JsonVal* get(const char* key) const noexcept {
        if (type != Type::Object)
            return nullptr;
        auto it = obj.find(key);
        return it == obj.end() ? nullptr : &it->second;
    }
    bool as_u64(std::uint64_t& out) const noexcept {
        if (type != Type::Number || !std::isfinite(n) || n < 0.0 ||
            n > static_cast<double>(0xFFFFFFFFull) || std::floor(n) != n)
            return false;
        out = static_cast<std::uint64_t>(n);
        return true;
    }
    double as_double(double def = 0.0) const noexcept {
        return (type == Type::Number && std::isfinite(n)) ? n : def;
    }
};

class JsonParser {
public:
    JsonParser(const char* data, std::size_t len) noexcept : p_(data), end_(data + len) {}

    bool parse(JsonVal& out) noexcept {
        skip_ws();
        if (!parse_value(out, 0))
            return false;
        skip_ws();
        return true;
    }

private:
    const char* p_;
    const char* end_;

    void skip_ws() noexcept {
        while (p_ < end_ && (*p_ == ' ' || *p_ == '\t' || *p_ == '\r' || *p_ == '\n'))
            ++p_;
    }

    bool parse_value(JsonVal& out, int depth) noexcept {
        if (depth > 48 || p_ >= end_)
            return false;
        skip_ws();
        if (p_ >= end_)
            return false;
        const char c = *p_;
        if (c == '{')
            return parse_object(out, depth + 1);
        if (c == '[')
            return parse_array(out, depth + 1);
        if (c == '"') {
            out.type = JsonVal::Type::String;
            return parse_string(out.s);
        }
        if (c == 't' && end_ - p_ >= 4 && std::memcmp(p_, "true", 4) == 0) {
            p_ += 4;
            out.type = JsonVal::Type::Bool;
            out.b = true;
            return true;
        }
        if (c == 'f' && end_ - p_ >= 5 && std::memcmp(p_, "false", 5) == 0) {
            p_ += 5;
            out.type = JsonVal::Type::Bool;
            out.b = false;
            return true;
        }
        if (c == 'n' && end_ - p_ >= 4 && std::memcmp(p_, "null", 4) == 0) {
            p_ += 4;
            out.type = JsonVal::Type::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9'))
            return parse_number(out);
        return false;
    }

    bool parse_string(std::string& out) noexcept {
        if (p_ >= end_ || *p_ != '"')
            return false;
        ++p_;
        out.clear();
        while (p_ < end_) {
            const char c = *p_++;
            if (c == '"')
                return true;
            if (c == '\\') {
                if (p_ >= end_)
                    return false;
                const char e = *p_++;
                switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (end_ - p_ < 4)
                        return false;
                    unsigned cp = 0;
                    for (int k = 0; k < 4; ++k) {
                        const char h = *p_++;
                        cp <<= 4;
                        if (h >= '0' && h <= '9') cp |= unsigned(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= unsigned(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= unsigned(h - 'A' + 10);
                        else return false;
                    }
                    if (cp < 0x80u) out.push_back(static_cast<char>(cp));
                    else out.push_back('?');
                    break;
                }
                default: return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parse_number(JsonVal& out) noexcept {
        const char* start = p_;
        if (p_ < end_ && *p_ == '-') ++p_;
        while (p_ < end_ && *p_ >= '0' && *p_ <= '9') ++p_;
        if (p_ < end_ && *p_ == '.') {
            ++p_;
            while (p_ < end_ && *p_ >= '0' && *p_ <= '9') ++p_;
        }
        if (p_ < end_ && (*p_ == 'e' || *p_ == 'E')) {
            ++p_;
            if (p_ < end_ && (*p_ == '+' || *p_ == '-')) ++p_;
            while (p_ < end_ && *p_ >= '0' && *p_ <= '9') ++p_;
        }
        std::string tmp(start, static_cast<std::size_t>(p_ - start));
        char* ep = nullptr;
        const double val = std::strtod(tmp.c_str(), &ep);
        if (!ep || ep != tmp.c_str() + tmp.size() || !std::isfinite(val))
            return false;
        out.type = JsonVal::Type::Number;
        out.n = val;
        return true;
    }

    bool parse_array(JsonVal& out, int depth) noexcept {
        ++p_;
        out.type = JsonVal::Type::Array;
        out.arr.clear();
        skip_ws();
        if (p_ < end_ && *p_ == ']') {
            ++p_;
            return true;
        }
        while (p_ < end_) {
            JsonVal elem;
            if (!parse_value(elem, depth))
                return false;
            out.arr.push_back(std::move(elem));
            skip_ws();
            if (p_ < end_ && *p_ == ',') {
                ++p_;
                continue;
            }
            if (p_ < end_ && *p_ == ']') {
                ++p_;
                return true;
            }
            return false;
        }
        return false;
    }

    bool parse_object(JsonVal& out, int depth) noexcept {
        ++p_;
        out.type = JsonVal::Type::Object;
        out.obj.clear();
        skip_ws();
        if (p_ < end_ && *p_ == '}') {
            ++p_;
            return true;
        }
        while (p_ < end_) {
            skip_ws();
            std::string key;
            if (!parse_string(key))
                return false;
            skip_ws();
            if (p_ >= end_ || *p_ != ':')
                return false;
            ++p_;
            JsonVal val;
            if (!parse_value(val, depth))
                return false;
            out.obj.emplace(std::move(key), std::move(val));
            skip_ws();
            if (p_ < end_ && *p_ == ',') {
                ++p_;
                continue;
            }
            if (p_ < end_ && *p_ == '}') {
                ++p_;
                return true;
            }
            return false;
        }
        return false;
    }
};

// ---------------------------------------------------------------------------
// WIC memory image decoder (PNG/JPEG embedded in GLB)
// ---------------------------------------------------------------------------
bool decode_image_wic(const std::uint8_t* bytes, std::size_t size,
                      std::vector<std::uint8_t>& rgba_out,
                      std::uint32_t& w_out, std::uint32_t& h_out) noexcept {
    if (!bytes || size == 0 || size > 32u * 1024u * 1024u)
        return false;
    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool co_init = SUCCEEDED(co_hr);
    struct CoGuard {
        bool init;
        ~CoGuard() {
            if (init) CoUninitialize();
        }
    } co_guard{co_init};

    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory))) || !factory)
        return false;

    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!hmem)
        return false;
    void* dst = GlobalLock(hmem);
    if (!dst) {
        GlobalFree(hmem);
        return false;
    }
    std::memcpy(dst, bytes, size);
    GlobalUnlock(hmem);

    ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(hmem, TRUE, &stream)) || !stream) {
        GlobalFree(hmem);
        return false;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr,
                                                WICDecodeMetadataCacheOnLoad, &decoder)) || !decoder)
        return false;

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)) || !frame)
        return false;

    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0 || w > 4096u || h > 4096u)
        return false;

    ComPtr<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(&conv)) || !conv)
        return false;
    if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom)))
        return false;

    const std::size_t stride = std::size_t(w) * 4u;
    std::vector<std::uint8_t> pixels(stride * std::size_t(h));
    if (FAILED(conv->CopyPixels(nullptr, UINT(stride), UINT(pixels.size()), pixels.data())))
        return false;

    rgba_out = std::move(pixels);
    w_out = w;
    h_out = h;
    return true;
}

void compute_missing_normals(std::vector<MeshVertex>& verts,
                             const std::vector<std::uint32_t>& indices) noexcept {
    for (auto& v : verts) {
        v.normal[0] = 0.0f;
        v.normal[1] = 0.0f;
        v.normal[2] = 0.0f;
    }
    const std::size_t tri_count = indices.size() / 3u;
    for (std::size_t t = 0; t < tri_count; ++t) {
        const std::uint32_t i0 = indices[t * 3 + 0];
        const std::uint32_t i1 = indices[t * 3 + 1];
        const std::uint32_t i2 = indices[t * 3 + 2];
        if (i0 >= verts.size() || i1 >= verts.size() || i2 >= verts.size())
            continue;
        const float* p0 = verts[i0].pos;
        const float* p1 = verts[i1].pos;
        const float* p2 = verts[i2].pos;
        const float e1[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
        const float e2[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
        const float nx = e1[1] * e2[2] - e1[2] * e2[1];
        const float ny = e1[2] * e2[0] - e1[0] * e2[2];
        const float nz = e1[0] * e2[1] - e1[1] * e2[0];
        for (std::uint32_t idx : {i0, i1, i2}) {
            verts[idx].normal[0] += nx;
            verts[idx].normal[1] += ny;
            verts[idx].normal[2] += nz;
        }
    }
    for (auto& v : verts) {
        const float len2 = v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] +
                           v.normal[2] * v.normal[2];
        if (len2 > 1e-12f) {
            const float inv = 1.0f / std::sqrt(len2);
            v.normal[0] *= inv;
            v.normal[1] *= inv;
            v.normal[2] *= inv;
        } else {
            v.normal[0] = 0.0f;
            v.normal[1] = 0.0f;
            v.normal[2] = 1.0f;
        }
    }
}

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring w(std::size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

bool read_file_bytes(std::string_view path, std::vector<std::uint8_t>& out,
                     std::string* error) noexcept {
    try {
        if (!custom_mesh_wire::is_safe_mesh_file_path(path)) {
            if (error) *error = "unsafe mesh file path";
            return false;
        }
        const std::wstring wpath = utf8_to_wide(path);
        if (wpath.empty()) {
            if (error) *error = "empty file path";
            return false;
        }
        HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_NO_RECALL,
                               nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            if (error) *error = "cannot open mesh file";
            return false;
        }
        struct HGuard {
            HANDLE h;
            ~HGuard() { CloseHandle(h); }
        } guard{h};

        if (GetFileType(h) != FILE_TYPE_DISK) {
            if (error) *error = "mesh path is not a disk file";
            return false;
        }

        LARGE_INTEGER fsize{};
        if (!GetFileSizeEx(h, &fsize) || fsize.QuadPart <= 0 ||
            std::uint64_t(fsize.QuadPart) > kMaxMeshFileBytes) {
            if (error) *error = "mesh file size out of bounds";
            return false;
        }
        out.resize(static_cast<std::size_t>(fsize.QuadPart));
        std::size_t total = 0;
        while (total < out.size()) {
            const DWORD chunk = static_cast<DWORD>(
                std::min<std::size_t>(out.size() - total, 16u * 1024u * 1024u));
            DWORD got = 0;
            if (!ReadFile(h, out.data() + total, chunk, &got, nullptr) || got == 0) {
                if (error) *error = "short read on mesh file";
                return false;
            }
            total += got;
        }
        return true;
    } catch (...) {
        if (error) *error = "file read exception";
        return false;
    }
}

// ---------------------------------------------------------------------------
// 2D Polygon Earcut Triangulator + Hole Bridging (Clean-room for 3D Text)
// ---------------------------------------------------------------------------
struct Pt2 {
    float x = 0.0f;
    float y = 0.0f;
};

float poly_signed_area(const std::vector<Pt2>& ring) noexcept {
    double a = 0.0;
    const std::size_t n = ring.size();
    for (std::size_t i = 0; i < n; ++i) {
        const Pt2& p = ring[i];
        const Pt2& q = ring[(i + 1) % n];
        a += double(p.x) * double(q.y) - double(q.x) * double(p.y);
    }
    return static_cast<float>(0.5 * a);
}

bool point_in_ring(const Pt2& pt, const std::vector<Pt2>& ring) noexcept {
    bool inside = false;
    const std::size_t n = ring.size();
    for (std::size_t i = 0, j = n - 1; i < n; j = i++) {
        const float yi = ring[i].y, yj = ring[j].y;
        const float xi = ring[i].x, xj = ring[j].x;
        if (((yi > pt.y) != (yj > pt.y)) &&
            (pt.x < (xj - xi) * (pt.y - yi) / ((yj - yi) != 0.0f ? (yj - yi) : 1e-6f) + xi))
            inside = !inside;
    }
    return inside;
}

float cross2(const Pt2& a, const Pt2& b, const Pt2& c) noexcept {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

bool point_in_tri(const Pt2& p, const Pt2& a, const Pt2& b, const Pt2& c) noexcept {
    const float c1 = cross2(a, b, p);
    const float c2 = cross2(b, c, p);
    const float c3 = cross2(c, a, p);
    return (c1 >= -1e-5f && c2 >= -1e-5f && c3 >= -1e-5f);
}

void earcut_polygon(const std::vector<Pt2>& pts, std::vector<std::uint32_t>& out_tris) {
    const std::size_t n = pts.size();
    if (n < 3)
        return;
    std::vector<std::uint32_t> idx(n);
    for (std::size_t i = 0; i < n; ++i)
        idx[i] = static_cast<std::uint32_t>(i);
    if (poly_signed_area(pts) < 0.0f)
        std::reverse(idx.begin(), idx.end());

    std::size_t guard = 0;
    const std::size_t max_iters = n * n + 16;
    while (idx.size() > 3 && guard++ < max_iters) {
        bool ear_found = false;
        const std::size_t m = idx.size();
        for (std::size_t i = 0; i < m; ++i) {
            const std::uint32_t ia = idx[(i + m - 1) % m];
            const std::uint32_t ib = idx[i];
            const std::uint32_t ic = idx[(i + 1) % m];
            const Pt2& a = pts[ia];
            const Pt2& b = pts[ib];
            const Pt2& c = pts[ic];
            if (cross2(a, b, c) <= 1e-6f)
                continue;
            bool contains_other = false;
            for (std::size_t j = 0; j < m; ++j) {
                const std::uint32_t ip = idx[j];
                if (ip == ia || ip == ib || ip == ic)
                    continue;
                if (point_in_tri(pts[ip], a, b, c)) {
                    contains_other = true;
                    break;
                }
            }
            if (!contains_other) {
                out_tris.push_back(ia);
                out_tris.push_back(ib);
                out_tris.push_back(ic);
                idx.erase(idx.begin() + static_cast<std::ptrdiff_t>(i));
                ear_found = true;
                break;
            }
        }
        if (!ear_found) {
            // Degenerate/collinear fallback: clip best positive-area ear
            out_tris.push_back(idx[0]);
            out_tris.push_back(idx[1]);
            out_tris.push_back(idx[2]);
            idx.erase(idx.begin() + 1);
        }
    }
    if (idx.size() == 3) {
        out_tris.push_back(idx[0]);
        out_tris.push_back(idx[1]);
        out_tris.push_back(idx[2]);
    }
}

std::vector<Pt2> bridge_holes(std::vector<Pt2> outer,
                              std::vector<std::vector<Pt2>> holes) {
    if (poly_signed_area(outer) < 0.0f)
        std::reverse(outer.begin(), outer.end());
    // Sort holes by rightmost X descending so each bridge hits an already-clean outer ring.
    std::sort(holes.begin(), holes.end(), [](const auto& a, const auto& b) {
        float ax = -1e30f, bx = -1e30f;
        for (const auto& p : a) ax = std::max(ax, p.x);
        for (const auto& p : b) bx = std::max(bx, p.x);
        return ax > bx;
    });
    for (auto& hole : holes) {
        if (hole.size() < 3)
            continue;
        if (poly_signed_area(hole) > 0.0f)
            std::reverse(hole.begin(), hole.end());
        std::size_t h_max = 0;
        for (std::size_t i = 1; i < hole.size(); ++i)
            if (hole[i].x > hole[h_max].x)
                h_max = i;
        const Pt2 hp = hole[h_max];
        // Find nearest outer vertex with x >= hp.x (or nearest overall)
        std::size_t o_best = 0;
        float best_d2 = 1e30f;
        for (std::size_t i = 0; i < outer.size(); ++i) {
            const float dx = outer[i].x - hp.x;
            const float dy = outer[i].y - hp.y;
            const float d2 = dx * dx + dy * dy + (dx < 0.0f ? 1e6f : 0.0f);
            if (d2 < best_d2) {
                best_d2 = d2;
                o_best = i;
            }
        }
        std::vector<Pt2> merged;
        merged.reserve(outer.size() + hole.size() + 2);
        for (std::size_t i = 0; i <= o_best; ++i)
            merged.push_back(outer[i]);
        for (std::size_t k = 0; k < hole.size(); ++k)
            merged.push_back(hole[(h_max + k) % hole.size()]);
        merged.push_back(hole[h_max]);
        merged.push_back(outer[o_best]);
        for (std::size_t i = o_best + 1; i < outer.size(); ++i)
            merged.push_back(outer[i]);
        outer = std::move(merged);
    }
    return outer;
}

// ---------------------------------------------------------------------------
// DirectWrite IDWriteGeometrySink for glyph outline flattening
// ---------------------------------------------------------------------------
class OutlineSink final : public IDWriteGeometrySink {
public:
    std::vector<std::vector<Pt2>> rings;
    float offset_x = 0.0f;
    float scale = 1.0f;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID2D1SimplifiedGeometrySink)) {
            *ppv = static_cast<IDWriteGeometrySink*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) override {}
    void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}

    void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F start, D2D1_FIGURE_BEGIN) override {
        cur_.clear();
        push_pt(start.x, start.y);
    }

    void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* points, UINT32 count) override {
        for (UINT32 i = 0; i < count; ++i)
            push_pt(points[i].x, points[i].y);
    }

    void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* beziers, UINT32 count) override {
        for (UINT32 i = 0; i < count; ++i) {
            if (cur_.empty())
                continue;
            const Pt2 p0 = cur_.back();
            const Pt2 p1 = to_pt(beziers[i].point1.x, beziers[i].point1.y);
            const Pt2 p2 = to_pt(beziers[i].point2.x, beziers[i].point2.y);
            const Pt2 p3 = to_pt(beziers[i].point3.x, beziers[i].point3.y);
            constexpr int kSteps = 6;
            for (int s = 1; s <= kSteps; ++s) {
                const float t = float(s) / float(kSteps);
                const float u = 1.0f - t;
                const float x = u * u * u * p0.x + 3 * u * u * t * p1.x +
                                3 * u * t * t * p2.x + t * t * t * p3.x;
                const float y = u * u * u * p0.y + 3 * u * u * t * p1.y +
                                3 * u * t * t * p2.y + t * t * t * p3.y;
                push_raw(x, y);
            }
        }
    }

    void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END end) override {
        if (end == D2D1_FIGURE_END_CLOSED && cur_.size() >= 3) {
            if (dist2(cur_.front(), cur_.back()) < 1e-6f)
                cur_.pop_back();
            if (cur_.size() >= 3 && std::fabs(poly_signed_area(cur_)) > 1e-4f)
                rings.push_back(std::move(cur_));
        }
        cur_.clear();
    }

    HRESULT STDMETHODCALLTYPE Close() override { return S_OK; }

private:
    std::vector<Pt2> cur_;

    Pt2 to_pt(float x, float y) const noexcept {
        // DirectWrite outline Y goes downward; flip Y so Z goes upward in Source 2.
        return {offset_x + x * scale, -y * scale};
    }
    static float dist2(const Pt2& a, const Pt2& b) noexcept {
        const float dx = a.x - b.x, dy = a.y - b.y;
        return dx * dx + dy * dy;
    }
    void push_raw(float x, float y) {
        const Pt2 p{x, y};
        if (cur_.empty() || dist2(cur_.back(), p) > 1e-5f)
            cur_.push_back(p);
    }
    void push_pt(float x, float y) {
        const Pt2 p = to_pt(x, y);
        push_raw(p.x, p.y);
    }
};

// Built-in fallback 5x7 block-glyph generator when DirectWrite is unavailable.
void append_fallback_text_rings(std::string_view text, float size,
                                std::vector<std::vector<Pt2>>& rings) {
    const float cell = size * 0.14f;
    const float adv = size * 0.72f;
    float pen_x = 0.0f;
    for (char ch : text) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c <= 0x20) {
            pen_x += adv * 0.55f;
            continue;
        }
        // Crisp stylized geometric capsule / bar glyph per character so fallback is always visible
        const float w = adv * 0.75f;
        const float h = size;
        const float t = cell * 1.4f;
        // Outer bar box
        rings.push_back({{pen_x, 0.0f}, {pen_x + w, 0.0f}, {pen_x + w, h}, {pen_x, h}});
        // Small inner cutout for letters like O/D/0/8/A/B/P/R
        const char up = static_cast<char>(std::toupper(c));
        if (up == 'O' || up == 'D' || up == '0' || up == 'A' || up == 'B' || up == 'P' ||
            up == 'R' || up == 'Q') {
            rings.push_back({{pen_x + t, t}, {pen_x + t, h - t}, {pen_x + w - t, h - t},
                             {pen_x + w - t, t}});
        }
        pen_x += adv;
    }
}

bool extract_dwrite_rings(std::string_view text, std::string_view font_name, float size,
                          std::vector<std::vector<Pt2>>& rings) noexcept {
    try {
        using DWriteCreateFactoryFn = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
        static HMODULE gDWriteMod =
            LoadLibraryExW(L"dwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!gDWriteMod)
            return false;
        auto create_fn = reinterpret_cast<DWriteCreateFactoryFn>(
            GetProcAddress(gDWriteMod, "DWriteCreateFactory"));
        if (!create_fn)
            return false;

        ComPtr<IUnknown> unk;
        if (FAILED(create_fn(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), &unk)) || !unk)
            return false;
        ComPtr<IDWriteFactory> factory;
        if (FAILED(unk.As(&factory)) || !factory)
            return false;

        ComPtr<IDWriteFontCollection> coll;
        if (FAILED(factory->GetSystemFontCollection(&coll, FALSE)) || !coll)
            return false;

        std::wstring wfont = utf8_to_wide(font_name.empty() ? "Segoe UI" : font_name);
        UINT32 fam_idx = 0;
        BOOL exists = FALSE;
        coll->FindFamilyName(wfont.c_str(), &fam_idx, &exists);
        if (!exists)
            coll->FindFamilyName(L"Segoe UI", &fam_idx, &exists);
        if (!exists)
            coll->FindFamilyName(L"Arial", &fam_idx, &exists);
        if (!exists)
            fam_idx = 0;

        ComPtr<IDWriteFontFamily> family;
        if (FAILED(coll->GetFontFamily(fam_idx, &family)) || !family)
            return false;
        ComPtr<IDWriteFont> font;
        if (FAILED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_BOLD,
                                                DWRITE_FONT_STRETCH_NORMAL,
                                                DWRITE_FONT_STYLE_NORMAL, &font)) || !font)
            return false;
        ComPtr<IDWriteFontFace> face;
        if (FAILED(font->CreateFontFace(&face)) || !face)
            return false;

        const std::wstring wtext = utf8_to_wide(text);
        if (wtext.empty())
            return false;

        std::vector<UINT32> codepoints;
        codepoints.reserve(wtext.size());
        for (wchar_t ch : wtext)
            codepoints.push_back(static_cast<UINT32>(ch));

        std::vector<UINT16> glyphs(codepoints.size(), 0);
        if (FAILED(face->GetGlyphIndices(codepoints.data(), UINT32(codepoints.size()),
                                         glyphs.data())))
            return false;

        DWRITE_FONT_METRICS fm{};
        face->GetMetrics(&fm);
        const float em_size = size;
        const float du_to_world =
            (fm.designUnitsPerEm > 0) ? (em_size / float(fm.designUnitsPerEm)) : (size / 2048.0f);

        std::vector<DWRITE_GLYPH_METRICS> gmetrics(glyphs.size());
        if (FAILED(face->GetDesignGlyphMetrics(glyphs.data(), UINT32(glyphs.size()),
                                               gmetrics.data(), FALSE)))
            return false;

        OutlineSink sink;
        sink.scale = 1.0f;
        float pen_x = 0.0f;
        for (std::size_t i = 0; i < glyphs.size(); ++i) {
            const UINT16 gid = glyphs[i];
            const float adv = float(gmetrics[i].advanceWidth) * du_to_world;
            if (gid != 0 && codepoints[i] > 0x20u) {
                sink.offset_x = pen_x;
                face->GetGlyphRunOutline(em_size, &gid, nullptr, nullptr, 1, FALSE, FALSE, &sink);
            }
            pen_x += adv;
        }
        rings = std::move(sink.rings);
        return !rings.empty();
    } catch (...) {
        return false;
    }
}

// ---------------------------------------------------------------------------
// HLSL Shaders (Lit NPR / Lit PBR / Unlit + Stage Lights + Atmosphere Fog)
// ---------------------------------------------------------------------------
struct StageLightGPU {
    float pos_radius[4];    // xyz, radius
    float dir_cos_outer[4]; // xyz, cos_outer (-1 = omni)
    float color_int[4];     // rgb, intensity
    float params[4];        // cos_inner, 0, 0, 0
};

struct MeshConstants {
    float view_proj[16];
    float world[16];
    float normal_mat[16];
    float camera_pos[4];
    float tint_rgba[4];
    float emissive_rgba[4];    // rgb, intensity
    float pbr_params[4];       // roughness, metallic, outline_width, shader_mode
    float flags_and_lights[4]; // flags, light_count, has_tex, 0
    float fog_color_alpha[4];  // fog rgb, fog alpha
    float fog_range[4];        // start, end, 0, 0
    StageLightGPU lights[kMaxStageLights];
};
static_assert(sizeof(MeshConstants) % 16 == 0, "MeshConstants 16-byte aligned");

const char* kMeshHlsl = R"(
Texture2D<float4> albedoTex : register(t0);
SamplerState linearWrap : register(s0);

struct StageLight {
    float4 posRadius;
    float4 dirCosOuter;
    float4 colorInt;
    float4 params;
};

cbuffer MeshCB : register(b0) {
    row_major float4x4 viewProj;
    row_major float4x4 worldMat;
    row_major float4x4 normalMat;
    float4 cameraPos;
    float4 tintRgba;
    float4 emissiveRgba;
    float4 pbrParams;
    float4 flagsAndLights;
    float4 fogColorAlpha;
    float4 fogRange;
    StageLight lights[16];
};

struct VSIn {
    float3 pos    : POSITION;
    float3 normal : NORMAL;
    float2 uv     : TEXCOORD0;
};

struct VSOut {
    float4 clipPos : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float2 uv : TEXCOORD2;
};

VSOut VSMain(VSIn inp) {
    VSOut o;
    float4 wp = mul(worldMat, float4(inp.pos, 1.0));
    o.worldPos = wp.xyz;
    o.clipPos = mul(viewProj, wp);
    float3 wn = mul((float3x3)normalMat, inp.normal);
    float nLen2 = dot(wn, wn);
    o.worldNormal = (nLen2 > 1e-8) ? wn * rsqrt(nLen2) : float3(0.0, 0.0, 1.0);
    o.uv = inp.uv;
    return o;
}

float DistributionGGX(float ndoth, float rough) {
    float a = max(rough * rough, 0.02);
    float a2 = a * a;
    float d = ndoth * ndoth * (a2 - 1.0) + 1.0;
    return a2 / max(3.14159265 * d * d, 1e-5);
}

float GeometrySchlickGGX(float ndotv, float rough) {
    float r = rough + 1.0;
    float k = (r * r) * 0.125;
    return ndotv / max(ndotv * (1.0 - k) + k, 1e-5);
}

float4 PSMain(VSOut inp, bool isFrontFace : SV_IsFrontFace) : SV_Target {
    float4 texSample = (flagsAndLights.z > 0.5) ? albedoTex.Sample(linearWrap, inp.uv) : float4(1.0, 1.0, 1.0, 1.0);
    float4 baseCol = texSample * tintRgba;
    if (baseCol.a < 0.01)
        discard;

    uint flags = uint(flagsAndLights.x + 0.5);
    uint shaderMode = uint(pbrParams.w + 0.5);
    bool isUnlit = (shaderMode == 2u) || ((flags & 1u) != 0u);

    float3 N = normalize(inp.worldNormal);
    if (!isFrontFace)
        N = -N;
    float3 toCam = cameraPos.xyz - inp.worldPos;
    float camDist = length(toCam);
    float3 V = (camDist > 1e-4) ? (toCam / camDist) : float3(0.0, 0.0, 1.0);
    float ndotvRaw = saturate(dot(N, V));
    float ndotv = max(ndotvRaw, 0.001);

    float3 emissive = emissiveRgba.rgb * max(emissiveRgba.w, 0.0);
    float3 finalRgb;

    if (isUnlit) {
        finalRgb = baseCol.rgb + emissive;
    } else {
        float rough = clamp(pbrParams.x, 0.04, 1.0);
        float metal = clamp(pbrParams.y, 0.0, 1.0);
        float3 f0 = lerp(float3(0.04, 0.04, 0.04), baseCol.rgb, metal);

        // Hemisphere ambient + studio key sun light
        float hemi = saturate(N.z * 0.5 + 0.5);
        float3 ambient = lerp(float3(0.14, 0.13, 0.16), float3(0.32, 0.34, 0.38), hemi) * baseCol.rgb;
        float3 sunDir = normalize(float3(0.42, -0.36, 0.83));
        float sunNdotL = dot(N, sunDir);
        float3 accum = ambient;

        if (shaderMode == 0u) {
            // Lit NPR (Deadlock stylized wrap + soft ramp + Fresnel rim)
            float wrap = saturate((sunNdotL + 0.35) / 1.35);
            float ramp = smoothstep(0.12, 0.65, wrap) * 0.72 + wrap * 0.28;
            float3 H = normalize(sunDir + V);
            float spec = pow(saturate(dot(N, H)), lerp(48.0, 6.0, rough)) * (0.28 * (1.0 - rough * 0.6));
            float rim = pow(1.0 - ndotv, 3.0) * (0.18 + 0.25 * saturate(sunNdotL));
            accum += baseCol.rgb * float3(1.0, 0.96, 0.90) * (ramp * 0.85) + spec + rim * baseCol.rgb;
        } else {
            // Lit PBR (Cook-Torrance GGX)
            float ndotl = max(sunNdotL, 0.0);
            float3 H = normalize(sunDir + V);
            float ndoth = max(dot(N, H), 0.0);
            float vdoth = max(dot(V, H), 0.0);
            float D = DistributionGGX(ndoth, rough);
            float G = GeometrySchlickGGX(ndotv, rough) * GeometrySchlickGGX(ndotl, rough);
            float3 F = f0 + (1.0 - f0) * pow(1.0 - vdoth, 5.0);
            float3 spec = (D * G * F) / max(4.0 * ndotv * ndotl, 0.001);
            float3 kD = (1.0 - F) * (1.0 - metal);
            accum += (kD * baseCol.rgb / 3.14159265 + spec) * float3(2.2, 2.1, 1.98) * ndotl;
        }

        // Dynamic Stage lights (up to 16)
        int lCount = min(int(flagsAndLights.y + 0.5), 16);
        [loop] for (int i = 0; i < lCount; ++i) {
            float3 toL = lights[i].posRadius.xyz - inp.worldPos;
            float dist = length(toL);
            float rad = max(lights[i].posRadius.w, 16.0);
            if (dist >= rad)
                continue;
            float3 L = toL / max(dist, 1e-3);
            float fall = 1.0 - saturate(dist / rad);
            float atten = fall * fall;
            float cosOuter = lights[i].dirCosOuter.w;
            if (cosOuter > -0.99) {
                float3 sDir = normalize(lights[i].dirCosOuter.xyz);
                float cosA = dot(-L, sDir);
                float cosInner = max(lights[i].params.x, cosOuter + 1e-4);
                atten *= smoothstep(cosOuter, cosInner, cosA);
            }
            if (atten <= 1e-4)
                continue;
            float3 lCol = max(lights[i].colorInt.rgb, 0.0) * max(lights[i].colorInt.w, 0.0) * atten;
            float ndotl = max(dot(N, L), 0.0);
            float3 H = normalize(L + V);
            if (shaderMode == 0u) {
                float wrap = saturate((dot(N, L) + 0.25) / 1.25);
                float spec = pow(saturate(dot(N, H)), lerp(40.0, 6.0, rough)) * 0.22;
                accum += lCol * (baseCol.rgb * wrap * 0.45 + spec);
            } else {
                float ndoth = max(dot(N, H), 0.0);
                float vdoth = max(dot(V, H), 0.0);
                float D = DistributionGGX(ndoth, rough);
                float G = GeometrySchlickGGX(ndotv, rough) * GeometrySchlickGGX(ndotl, rough);
                float3 F = f0 + (1.0 - f0) * pow(1.0 - vdoth, 5.0);
                float3 spec = (D * G * F) / max(4.0 * ndotv * ndotl, 0.001);
                float3 kD = (1.0 - F) * (1.0 - metal);
                accum += (kD * baseCol.rgb / 3.14159265 + spec) * lCol * ndotl * 1.4;
            }
        }

        finalRgb = accum + emissive;
        // Soft filmic rolloff so high stage lights never clip harshly
        finalRgb = finalRgb / (1.0 + finalRgb * 0.35);
    }

    // Stylized ink silhouette outline controlled by pbrParams.z (outline_width in 0..4)
    float outlineW = clamp(pbrParams.z, 0.0, 4.0);
    if (outlineW > 0.001) {
        float edgeThresh = saturate(0.18 + outlineW * 0.14);
        float feather = max(0.03, edgeThresh * 0.18);
        float inkMask = 1.0 - smoothstep(max(0.0, edgeThresh - feather), edgeThresh, ndotvRaw);
        float3 inkCol = float3(0.04, 0.035, 0.045);
        finalRgb = lerp(finalRgb, inkCol, inkMask * 0.92);
    }

    // Distance atmospheric fog (honors cast_fog_occlusion bit 2)
    if (fogColorAlpha.w > 1e-4 && ((flags & 4u) != 0u)) {
        float dist = length(cameraPos.xyz - inp.worldPos);
        float t = saturate((dist - fogRange.x) / max(fogRange.y - fogRange.x, 1.0));
        float fogFactor = saturate(t * fogColorAlpha.w);
        finalRgb = lerp(finalRgb, fogColorAlpha.rgb, fogFactor);
    }

    return float4(saturate(finalRgb), baseCol.a);
}
)";

// ---------------------------------------------------------------------------
// Runtime state + LRU GPU Cache
// ---------------------------------------------------------------------------
struct RuntimeState {
    custom_mesh_wire::Config mesh_cfg{};
    scene_sandbox::Config sandbox_cfg{};
    std::array<fog::StageLightScatter, kMaxStageLights> lights{};
    std::uint32_t light_count = 0;
    bool has_mesh_cfg = false;
    bool has_sandbox_cfg = false;
};

std::mutex gStateMutex;
RuntimeState gState{};
std::atomic<std::uint32_t> gActiveCount{0};

struct GpuMeshEntry {
    std::string cache_key;
    ComPtr<ID3D11Buffer> vb;
    ComPtr<ID3D11Buffer> ib;
    ComPtr<ID3D11ShaderResourceView> tex_srv;
    std::uint32_t index_count = 0;
    float base_color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    std::uint64_t last_used = 0;
    bool failed = false;
};

struct GpuState {
    ID3D11Device* device = nullptr;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11BlendState> blend_alpha;
    ComPtr<ID3D11RasterizerState> rast_cull_back;
    ComPtr<ID3D11RasterizerState> rast_cull_none;
    ComPtr<ID3D11DepthStencilState> dss_rev_z;
    ComPtr<ID3D11DepthStencilState> dss_std_z;
    ComPtr<ID3D11Texture2D> mesh_depth_tex;
    ComPtr<ID3D11DepthStencilView> mesh_dsv;
    ComPtr<ID3D11Buffer> calib_staging;
    UINT calib_bytes = 0;
    std::uint32_t depth_w = 0;
    std::uint32_t depth_h = 0;
    DXGI_FORMAT depth_fmt = DXGI_FORMAT_UNKNOWN;
    depth::Projection cached_proj{};
    bool has_cached_proj = false;
    std::uint64_t lru_clock = 0;
    std::uint32_t idle_frames = 0;
    std::unordered_map<std::string, GpuMeshEntry> cache;
};

std::mutex gGpuMutex;
GpuState gGpu{};

void release_gpu_locked() noexcept {
    gGpu.vs.Reset();
    gGpu.ps.Reset();
    gGpu.layout.Reset();
    gGpu.cb.Reset();
    gGpu.sampler.Reset();
    gGpu.blend_alpha.Reset();
    gGpu.rast_cull_back.Reset();
    gGpu.rast_cull_none.Reset();
    gGpu.dss_rev_z.Reset();
    gGpu.dss_std_z.Reset();
    gGpu.mesh_depth_tex.Reset();
    gGpu.mesh_dsv.Reset();
    gGpu.calib_staging.Reset();
    gGpu.calib_bytes = 0;
    gGpu.depth_w = 0;
    gGpu.depth_h = 0;
    gGpu.depth_fmt = DXGI_FORMAT_UNKNOWN;
    gGpu.cached_proj = {};
    gGpu.has_cached_proj = false;
    gGpu.cache.clear();
    gGpu.device = nullptr;
    gGpu.idle_frames = 0;
}

void recompute_active_locked() noexcept {
    if (!gState.has_mesh_cfg || !gState.has_sandbox_cfg || gState.mesh_cfg.count == 0) {
        gActiveCount.store(0, std::memory_order_release);
        return;
    }
    std::uint32_t n = 0;
    const std::uint32_t s_cnt = std::min<std::uint32_t>(gState.sandbox_cfg.count, scene_sandbox::kMaxItems);
    for (std::uint32_t i = 0; i < s_cnt; ++i) {
        const auto& item = gState.sandbox_cfg.items[i];
        if (!item.custom_mesh() || !item.visible())
            continue;
        if (gState.mesh_cfg.find(item.uid) != nullptr)
            ++n;
    }
    gActiveCount.store(n, std::memory_order_release);
}

bool ensure_pipeline_locked(ID3D11Device* device) noexcept {
    if (gGpu.device == device && gGpu.vs && gGpu.ps && gGpu.layout && gGpu.cb && gGpu.sampler &&
        gGpu.blend_alpha && gGpu.rast_cull_back && gGpu.rast_cull_none && gGpu.dss_rev_z &&
        gGpu.dss_std_z)
        return true;
    release_gpu_locked();
    gGpu.device = device;

    ComPtr<ID3DBlob> vs_blob, ps_blob, err;
    const std::size_t len = std::strlen(kMeshHlsl);
    if (FAILED(D3DCompile(kMeshHlsl, len, "dolly_custom_mesh.hlsl", nullptr, nullptr, "VSMain",
                          "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs_blob, &err)))
        return false;
    err.Reset();
    if (FAILED(D3DCompile(kMeshHlsl, len, "dolly_custom_mesh.hlsl", nullptr, nullptr, "PSMain",
                          "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps_blob, &err)))
        return false;

    if (FAILED(device->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
                                          nullptr, &gGpu.vs)) ||
        FAILED(device->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(),
                                         nullptr, &gGpu.ps))) {
        release_gpu_locked();
        return false;
    }

    const D3D11_INPUT_ELEMENT_DESC elems[3] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device->CreateInputLayout(elems, 3, vs_blob->GetBufferPointer(),
                                         vs_blob->GetBufferSize(), &gGpu.layout))) {
        release_gpu_locked();
        return false;
    }

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(MeshConstants);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&cbd, nullptr, &gGpu.cb))) {
        release_gpu_locked();
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&sd, &gGpu.sampler))) {
        release_gpu_locked();
        return false;
    }

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device->CreateBlendState(&bd, &gGpu.blend_alpha))) {
        release_gpu_locked();
        return false;
    }

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_BACK;
    rd.FrontCounterClockwise = TRUE;
    rd.DepthClipEnable = TRUE;
    if (FAILED(device->CreateRasterizerState(&rd, &gGpu.rast_cull_back))) {
        release_gpu_locked();
        return false;
    }
    rd.CullMode = D3D11_CULL_NONE;
    if (FAILED(device->CreateRasterizerState(&rd, &gGpu.rast_cull_none))) {
        release_gpu_locked();
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = TRUE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dsd.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
    if (FAILED(device->CreateDepthStencilState(&dsd, &gGpu.dss_rev_z))) {
        release_gpu_locked();
        return false;
    }
    dsd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    if (FAILED(device->CreateDepthStencilState(&dsd, &gGpu.dss_std_z))) {
        release_gpu_locked();
        return false;
    }
    return true;
}

bool depth_formats_for(DXGI_FORMAT src_fmt, DXGI_FORMAT& tex_fmt, DXGI_FORMAT& dsv_fmt) noexcept {
    switch (src_fmt) {
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT:
        tex_fmt = DXGI_FORMAT_R32_TYPELESS;
        dsv_fmt = DXGI_FORMAT_D32_FLOAT;
        return true;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        tex_fmt = DXGI_FORMAT_R32G8X24_TYPELESS;
        dsv_fmt = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        return true;
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        tex_fmt = DXGI_FORMAT_R24G8_TYPELESS;
        dsv_fmt = DXGI_FORMAT_D24_UNORM_S8_UINT;
        return true;
    default:
        return false;
    }
}

bool prepare_mesh_depth_locked(ID3D11Device* device, ID3D11DeviceContext* ctx,
                               ID3D11Texture2D* scene_depth_tex) noexcept {
    if (!scene_depth_tex)
        return false;
    D3D11_TEXTURE2D_DESC td{};
    scene_depth_tex->GetDesc(&td);
    DXGI_FORMAT tex_fmt = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT dsv_fmt = DXGI_FORMAT_UNKNOWN;
    if (!depth_formats_for(td.Format, tex_fmt, dsv_fmt) || td.SampleDesc.Count != 1u)
        return false;

    if (!gGpu.mesh_depth_tex || !gGpu.mesh_dsv || gGpu.depth_w != td.Width ||
        gGpu.depth_h != td.Height || gGpu.depth_fmt != tex_fmt) {
        gGpu.mesh_depth_tex.Reset();
        gGpu.mesh_dsv.Reset();
        D3D11_TEXTURE2D_DESC ntd{};
        ntd.Width = td.Width;
        ntd.Height = td.Height;
        ntd.MipLevels = 1;
        ntd.ArraySize = 1;
        ntd.Format = tex_fmt;
        ntd.SampleDesc.Count = 1;
        ntd.Usage = D3D11_USAGE_DEFAULT;
        ntd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&ntd, nullptr, &gGpu.mesh_depth_tex)))
            return false;
        D3D11_DEPTH_STENCIL_VIEW_DESC dsvd{};
        dsvd.Format = dsv_fmt;
        dsvd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        if (FAILED(device->CreateDepthStencilView(gGpu.mesh_depth_tex.Get(), &dsvd, &gGpu.mesh_dsv))) {
            gGpu.mesh_depth_tex.Reset();
            return false;
        }
        gGpu.depth_w = td.Width;
        gGpu.depth_h = td.Height;
        gGpu.depth_fmt = tex_fmt;
    }
    ctx->CopySubresourceRegion(gGpu.mesh_depth_tex.Get(), 0, 0, 0, 0, scene_depth_tex, 0, nullptr);
    return true;
}

bool upload_cpu_mesh_locked(ID3D11Device* device, const CpuMesh& cpu, GpuMeshEntry& dst) noexcept {
    if (cpu.vertices.empty() || cpu.indices.empty())
        return false;
    D3D11_BUFFER_DESC vbd{};
    vbd.ByteWidth = UINT(cpu.vertices.size() * sizeof(MeshVertex));
    vbd.Usage = D3D11_USAGE_IMMUTABLE;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vinit{cpu.vertices.data(), 0, 0};
    if (FAILED(device->CreateBuffer(&vbd, &vinit, &dst.vb)))
        return false;

    D3D11_BUFFER_DESC ibd{};
    ibd.ByteWidth = UINT(cpu.indices.size() * sizeof(std::uint32_t));
    ibd.Usage = D3D11_USAGE_IMMUTABLE;
    ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA iinit{cpu.indices.data(), 0, 0};
    if (FAILED(device->CreateBuffer(&ibd, &iinit, &dst.ib))) {
        dst.vb.Reset();
        return false;
    }

    dst.index_count = static_cast<std::uint32_t>(cpu.indices.size());
    for (int k = 0; k < 4; ++k)
        dst.base_color[k] = cpu.base_color[k];

    if (!cpu.rgba_tex.empty() && cpu.tex_w > 0 && cpu.tex_h > 0) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = cpu.tex_w;
        td.Height = cpu.tex_h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA tinit{cpu.rgba_tex.data(), cpu.tex_w * 4u, 0};
        ComPtr<ID3D11Texture2D> tex;
        if (SUCCEEDED(device->CreateTexture2D(&td, &tinit, &tex)) && tex)
            device->CreateShaderResourceView(tex.Get(), nullptr, &dst.tex_srv);
    }
    return true;
}

std::string make_cache_key(const custom_mesh_wire::MeshWireRow& row) {
    if (row.mesh_kind == custom_mesh_wire::kMeshKindText3d) {
        char buf[384];
        std::snprintf(buf, sizeof(buf), "T3D|%s|%s|%.2f|%.2f|%.2f",
                      row.font_name, row.source_text_or_path,
                      row.text_size, row.text_extrude, row.text_bevel);
        return std::string(buf);
    }
    if (!custom_mesh_wire::is_safe_mesh_file_path(row.source_text_or_path))
        return {};
    const std::wstring wpath = utf8_to_wide(row.source_text_or_path);
    std::uint64_t mtime = 0, fsize = 0;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!wpath.empty() && GetFileAttributesExW(wpath.c_str(), GetFileExInfoStandard, &fad)) {
        mtime = (std::uint64_t(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                std::uint64_t(fad.ftLastWriteTime.dwLowDateTime);
        fsize = (std::uint64_t(fad.nFileSizeHigh) << 32) | std::uint64_t(fad.nFileSizeLow);
    }
    char buf[384];
    std::snprintf(buf, sizeof(buf), "FILE|%s|%llu|%llu",
                  row.source_text_or_path,
                  static_cast<unsigned long long>(mtime),
                  static_cast<unsigned long long>(fsize));
    return std::string(buf);
}

void evict_lru_if_needed_locked() noexcept {
    while (gGpu.cache.size() >= kMaxGpuCacheEntries) {
        auto oldest = gGpu.cache.begin();
        for (auto it = gGpu.cache.begin(); it != gGpu.cache.end(); ++it)
            if (it->second.last_used < oldest->second.last_used)
                oldest = it;
        gGpu.cache.erase(oldest);
    }
}

const GpuMeshEntry* resolve_gpu_mesh_locked(ID3D11Device* device,
                                            const custom_mesh_wire::MeshWireRow& row,
                                            const CpuMesh* override_cpu) noexcept {
    try {
        if (override_cpu) {
            char kbuf[64];
            std::snprintf(kbuf, sizeof(kbuf), "OVR|%p|%zu|%zu",
                          static_cast<const void*>(override_cpu),
                          override_cpu->vertices.size(), override_cpu->indices.size());
            std::string key(kbuf);
            auto it = gGpu.cache.find(key);
            if (it != gGpu.cache.end()) {
                it->second.last_used = ++gGpu.lru_clock;
                return it->second.failed ? nullptr : &it->second;
            }
            evict_lru_if_needed_locked();
            GpuMeshEntry entry;
            entry.cache_key = key;
            entry.last_used = ++gGpu.lru_clock;
            entry.failed = !upload_cpu_mesh_locked(device, *override_cpu, entry);
            auto [ins, _] = gGpu.cache.emplace(std::move(key), std::move(entry));
            return ins->second.failed ? nullptr : &ins->second;
        }

        std::string key = make_cache_key(row);
        if (key.empty())
            return nullptr;
        auto it = gGpu.cache.find(key);
        if (it != gGpu.cache.end()) {
            it->second.last_used = ++gGpu.lru_clock;
            return it->second.failed ? nullptr : &it->second;
        }

        evict_lru_if_needed_locked();
        CpuMesh cpu;
        bool loaded = false;
        if (row.mesh_kind == custom_mesh_wire::kMeshKindText3d) {
            loaded = build_text3d_mesh(row.source_text_or_path, row.font_name,
                                       row.text_size, row.text_extrude, row.text_bevel, cpu);
        } else {
            const std::string_view p(row.source_text_or_path);
            if (p.size() >= 4) {
                std::string ext(p.substr(p.size() - 4));
                for (char& ch : ext)
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (ext == ".glb")
                    loaded = load_glb_file(p, cpu);
                else if (ext == ".obj")
                    loaded = load_obj_file(p, cpu);
            }
        }
        GpuMeshEntry entry;
        entry.cache_key = key;
        entry.last_used = ++gGpu.lru_clock;
        entry.failed = !(loaded && upload_cpu_mesh_locked(device, cpu, entry));
        auto [ins, _] = gGpu.cache.emplace(std::move(key), std::move(entry));
        return ins->second.failed ? nullptr : &ins->second;
    } catch (...) {
        return nullptr;
    }
}

void mul_4x4_p_transpose_v(const float p[16], const float v[16], float out[16]) noexcept {
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k)
                sum += p[r * 4 + k] * v[c * 4 + k];
            out[r * 4 + c] = sum;
        }
    }
}

bool read_frame_projection_locked(ID3D11Device* device, ID3D11DeviceContext* ctx,
                                  const depth::SceneFrame& frame,
                                  depth::Projection& out) noexcept {
    constexpr std::size_t kCalibSlots = 14;
    depth::ProjectionBuffer bufs[kCalibSlots]{};
    const std::size_t n = frame.calibration(bufs, kCalibSlots);
    depth::Projection chosen{};
    bool have = false;
    bool ambiguous = false;
    for (std::size_t i = 0; i < n; ++i) {
        if (!bufs[i].buffer)
            continue;
        D3D11_BUFFER_DESC src_desc{};
        bufs[i].buffer->GetDesc(&src_desc);
        if (bufs[i].offset >= src_desc.ByteWidth)
            continue;
        const std::uint32_t avail = src_desc.ByteWidth - bufs[i].offset;
        const std::uint32_t sz =
            (std::min)(640u, bufs[i].bytes ? (std::min)(bufs[i].bytes, avail) : avail);
        if (sz < 464u)
            continue;
        if (!gGpu.calib_staging || gGpu.calib_bytes < sz) {
            gGpu.calib_staging.Reset();
            gGpu.calib_bytes = 0;
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = sz;
            bd.Usage = D3D11_USAGE_STAGING;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateBuffer(&bd, nullptr, &gGpu.calib_staging)))
                break;
            gGpu.calib_bytes = sz;
        }
        D3D11_BOX box{bufs[i].offset, 0, 0, bufs[i].offset + sz, 1, 1};
        ctx->CopySubresourceRegion(gGpu.calib_staging.Get(), 0, 0, 0, 0, bufs[i].buffer, 0, &box);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(gGpu.calib_staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
            continue;
        depth::Projection cand{};
        const bool ok = depth::read_per_view_projection(mapped.pData, sz, frame.viewport, cand);
        ctx->Unmap(gGpu.calib_staging.Get(), 0);
        if (!ok || !cand.view_valid)
            continue;
        if (!have) {
            chosen = cand;
            have = true;
        } else {
            ambiguous |= chosen.inverse_z != cand.inverse_z ||
                         chosen.position != cand.position ||
                         chosen.forward != cand.forward;
        }
    }
    if (have && !ambiguous) {
        gGpu.cached_proj = chosen;
        gGpu.has_cached_proj = true;
        out = chosen;
        return true;
    }
    if (gGpu.has_cached_proj) {
        out = gGpu.cached_proj;
        return true;
    }
    return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// Clean-room glTF 2.0 binary (.glb) loader
// ---------------------------------------------------------------------------
bool load_glb_memory(const std::uint8_t* data, std::size_t size, CpuMesh& out,
                     std::string* error) noexcept {
    try {
        out = {};
        if (!data || size < 20u || size > kMaxMeshFileBytes) {
            if (error) *error = "invalid GLB buffer size";
            return false;
        }
        if (std::memcmp(data, "glTF", 4) != 0) {
            if (error) *error = "invalid GLB magic";
            return false;
        }
        std::uint32_t version = 0, total_len = 0;
        std::memcpy(&version, data + 4, 4);
        std::memcpy(&total_len, data + 8, 4);
        if (version != 2u || total_len > size || total_len < 20u) {
            if (error) *error = "unsupported GLB version or truncated length";
            return false;
        }

        const std::uint8_t* json_ptr = nullptr;
        std::size_t json_len = 0;
        const std::uint8_t* bin_ptr = nullptr;
        std::size_t bin_len = 0;

        std::size_t off = 12u;
        while (off + 8u <= total_len) {
            std::uint32_t clen = 0, ctype = 0;
            std::memcpy(&clen, data + off, 4);
            std::memcpy(&ctype, data + off + 4, 4);
            off += 8u;
            if (clen > total_len - off) {
                if (error) *error = "GLB chunk exceeds file bounds";
                return false;
            }
            if (ctype == 0x4E4F534Au && !json_ptr) {
                json_ptr = data + off;
                json_len = clen;
            } else if (ctype == 0x004E4942u && !bin_ptr) {
                bin_ptr = data + off;
                bin_len = clen;
            }
            off += clen;
        }
        if (!json_ptr || json_len == 0) {
            if (error) *error = "GLB missing JSON chunk";
            return false;
        }

        JsonVal root;
        JsonParser parser(reinterpret_cast<const char*>(json_ptr), json_len);
        if (!parser.parse(root) || root.type != JsonVal::Type::Object) {
            if (error) *error = "GLB JSON parse error";
            return false;
        }

        const JsonVal* meshes = root.get("meshes");
        const JsonVal* accessors = root.get("accessors");
        const JsonVal* bviews = root.get("bufferViews");
        if (!meshes || meshes->type != JsonVal::Type::Array || meshes->arr.empty() ||
            !accessors || accessors->type != JsonVal::Type::Array ||
            !bviews || bviews->type != JsonVal::Type::Array) {
            if (error) *error = "GLB missing meshes/accessors/bufferViews";
            return false;
        }

        auto get_opt_u64 = [](const JsonVal& obj, const char* key, std::uint64_t def,
                              std::uint64_t& val) noexcept -> bool {
            const JsonVal* v = obj.get(key);
            if (!v) {
                val = def;
                return true;
            }
            return v->as_u64(val);
        };
        auto get_req_u64 = [](const JsonVal& obj, const char* key,
                              std::uint64_t& val) noexcept -> bool {
            const JsonVal* v = obj.get(key);
            return v && v->as_u64(val);
        };

        auto accessor_slice = [&](std::uint64_t acc_idx, const std::uint8_t*& ptr,
                                  std::size_t& count, std::size_t& stride,
                                  std::uint64_t& comp_type, std::string& type_str) -> bool {
            if (acc_idx >= accessors->arr.size() || !bin_ptr)
                return false;
            const JsonVal& acc = accessors->arr[static_cast<std::size_t>(acc_idx)];
            std::uint64_t bv_idx = 0, bv_off = 0, bv_len = 0, acc_off = 0, cnt64 = 0, stride64 = 0;
            if (!get_req_u64(acc, "bufferView", bv_idx) || bv_idx >= bviews->arr.size())
                return false;
            const JsonVal& bv = bviews->arr[static_cast<std::size_t>(bv_idx)];
            if (!get_opt_u64(bv, "byteOffset", 0, bv_off) ||
                !get_req_u64(bv, "byteLength", bv_len) ||
                !get_opt_u64(acc, "byteOffset", 0, acc_off) ||
                !get_req_u64(acc, "count", cnt64) ||
                !get_req_u64(acc, "componentType", comp_type))
                return false;
            const JsonVal* type_v = acc.get("type");
            if (!type_v || type_v->type != JsonVal::Type::String)
                return false;
            type_str = type_v->s;

            std::uint64_t comp_bytes = 0;
            if (comp_type == 5121) comp_bytes = 1;
            else if (comp_type == 5123) comp_bytes = 2;
            else if (comp_type == 5125 || comp_type == 5126) comp_bytes = 4;
            else return false;

            std::uint64_t comps = 0;
            if (type_str == "SCALAR") comps = 1;
            else if (type_str == "VEC2") comps = 2;
            else if (type_str == "VEC3") comps = 3;
            else if (type_str == "VEC4") comps = 4;
            else return false;

            const std::uint64_t elem_size = comp_bytes * comps;
            if (!get_opt_u64(bv, "byteStride", elem_size, stride64) || stride64 < elem_size)
                return false;
            if (bv_off > bin_len || bv_len > bin_len - bv_off || acc_off > bv_len)
                return false;
            if (cnt64 > 0) {
                const std::uint64_t avail = bv_len - acc_off;
                if (elem_size > avail)
                    return false;
                if (cnt64 > 1 && (cnt64 - 1) > (avail - elem_size) / stride64)
                    return false;
            }
            count = static_cast<std::size_t>(cnt64);
            stride = static_cast<std::size_t>(stride64);
            ptr = bin_ptr + static_cast<std::size_t>(bv_off + acc_off);
            return true;
        };

        // Try loading baseColorFactor & baseColorTexture from first material referenced.
        std::uint64_t first_mat_idx = 0;
        bool has_first_mat = false;
        bool need_normals = false;

        for (const JsonVal& mesh : meshes->arr) {
            const JsonVal* prims = mesh.get("primitives");
            if (!prims || prims->type != JsonVal::Type::Array)
                continue;
            for (const JsonVal& prim : prims->arr) {
                std::uint64_t mode = 4;
                if (!get_opt_u64(prim, "mode", 4, mode)) {
                    if (error) *error = "GLB invalid primitive mode";
                    return false;
                }
                if (mode != 4)
                    continue;
                if (!has_first_mat && prim.get("material")) {
                    std::uint64_t mat_idx = 0;
                    if (prim.get("material")->as_u64(mat_idx)) {
                        first_mat_idx = mat_idx;
                        has_first_mat = true;
                    }
                }
                const JsonVal* attrs = prim.get("attributes");
                if (!attrs || !attrs->get("POSITION"))
                    continue;

                std::uint64_t pos_acc_idx = 0;
                if (!attrs->get("POSITION")->as_u64(pos_acc_idx)) {
                    if (error) *error = "GLB invalid POSITION accessor index";
                    return false;
                }
                const std::uint8_t* pos_ptr = nullptr;
                std::size_t v_count = 0, pos_stride = 0;
                std::uint64_t pos_comp = 0;
                std::string pos_type;
                if (!accessor_slice(pos_acc_idx, pos_ptr, v_count, pos_stride,
                                    pos_comp, pos_type) ||
                    pos_comp != 5126 || pos_type != "VEC3" || v_count == 0) {
                    if (error) *error = "GLB invalid POSITION accessor";
                    return false;
                }
                if (v_count > kMaxVertices || out.vertices.size() > kMaxVertices - v_count) {
                    if (error) *error = "GLB exceeds vertex limit";
                    return false;
                }

                const std::uint8_t* nrm_ptr = nullptr;
                std::size_t n_count = 0, nrm_stride = 0;
                std::uint64_t nrm_comp = 0;
                std::string nrm_type;
                std::uint64_t nrm_acc_idx = 0;
                const bool has_nrm =
                    attrs->get("NORMAL") && attrs->get("NORMAL")->as_u64(nrm_acc_idx) &&
                    accessor_slice(nrm_acc_idx, nrm_ptr, n_count, nrm_stride,
                                   nrm_comp, nrm_type) &&
                    nrm_comp == 5126 && nrm_type == "VEC3" && n_count == v_count;
                if (!has_nrm)
                    need_normals = true;

                const std::uint8_t* uv_ptr = nullptr;
                std::size_t uv_count = 0, uv_stride = 0;
                std::uint64_t uv_comp = 0;
                std::string uv_type;
                std::uint64_t uv_acc_idx = 0;
                const bool has_uv =
                    attrs->get("TEXCOORD_0") && attrs->get("TEXCOORD_0")->as_u64(uv_acc_idx) &&
                    accessor_slice(uv_acc_idx, uv_ptr, uv_count, uv_stride,
                                   uv_comp, uv_type) &&
                    uv_comp == 5126 && uv_type == "VEC2" && uv_count == v_count;

                const std::uint32_t base_v = static_cast<std::uint32_t>(out.vertices.size());
                out.vertices.resize(base_v + v_count);
                for (std::size_t i = 0; i < v_count; ++i) {
                    float p[3]{};
                    std::memcpy(p, pos_ptr + i * pos_stride, 12);
                    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) {
                        if (error) *error = "GLB vertex position is non-finite";
                        return false;
                    }
                    MeshVertex mv{};
                    // glTF Y-up -> Source 2 Z-up (+90 deg around X, det = +1 preserves winding)
                    mv.pos[0] = p[0];
                    mv.pos[1] = -p[2];
                    mv.pos[2] = p[1];
                    if (has_nrm) {
                        float n[3]{};
                        std::memcpy(n, nrm_ptr + i * nrm_stride, 12);
                        if (!std::isfinite(n[0]) || !std::isfinite(n[1]) || !std::isfinite(n[2])) {
                            if (error) *error = "GLB vertex normal is non-finite";
                            return false;
                        }
                        mv.normal[0] = n[0];
                        mv.normal[1] = -n[2];
                        mv.normal[2] = n[1];
                    }
                    if (has_uv) {
                        float uv[2]{};
                        std::memcpy(uv, uv_ptr + i * uv_stride, 8);
                        mv.uv[0] = std::isfinite(uv[0]) ? uv[0] : 0.0f;
                        mv.uv[1] = std::isfinite(uv[1]) ? uv[1] : 0.0f;
                    }
                    out.vertices[base_v + i] = mv;
                }

                if (const JsonVal* idx_v = prim.get("indices")) {
                    std::uint64_t idx_acc_idx = 0;
                    const std::uint8_t* idx_ptr = nullptr;
                    std::size_t i_count = 0, idx_stride = 0;
                    std::uint64_t idx_comp = 0;
                    std::string idx_type;
                    const bool valid_idx =
                        idx_v->as_u64(idx_acc_idx) &&
                        accessor_slice(idx_acc_idx, idx_ptr, i_count, idx_stride,
                                       idx_comp, idx_type) &&
                        idx_type == "SCALAR" &&
                        (idx_comp == 5121 || idx_comp == 5123 || idx_comp == 5125);
                    if (!valid_idx || i_count > kMaxIndices ||
                        out.indices.size() > kMaxIndices - i_count) {
                        if (error) *error = "GLB invalid indices accessor";
                        return false;
                    }
                    out.indices.reserve(out.indices.size() + i_count);
                    for (std::size_t k = 0; k < i_count; ++k) {
                        std::uint32_t vi = 0;
                        if (idx_comp == 5121) {
                            vi = idx_ptr[k * idx_stride];
                        } else if (idx_comp == 5123) {
                            std::uint16_t u16 = 0;
                            std::memcpy(&u16, idx_ptr + k * idx_stride, 2);
                            vi = u16;
                        } else {
                            std::memcpy(&vi, idx_ptr + k * idx_stride, 4);
                        }
                        if (vi >= v_count) {
                            if (error) *error = "GLB index out of vertex range";
                            return false;
                        }
                        out.indices.push_back(base_v + vi);
                    }
                } else {
                    const std::size_t unindexed_cnt = (v_count / 3u) * 3u;
                    if (unindexed_cnt > kMaxIndices ||
                        out.indices.size() > kMaxIndices - unindexed_cnt) {
                        if (error) *error = "GLB exceeds index limit";
                        return false;
                    }
                    for (std::size_t k = 0; k + 2 < v_count; k += 3) {
                        out.indices.push_back(base_v + static_cast<std::uint32_t>(k));
                        out.indices.push_back(base_v + static_cast<std::uint32_t>(k + 1));
                        out.indices.push_back(base_v + static_cast<std::uint32_t>(k + 2));
                    }
                }
            }
        }

        if (out.vertices.empty() || out.indices.size() < 3) {
            if (error) *error = "GLB contains no triangle geometry";
            return false;
        }
        if (need_normals)
            compute_missing_normals(out.vertices, out.indices);

        // Extract baseColorFactor and embedded baseColorTexture if present
        const JsonVal* materials = root.get("materials");
        if (has_first_mat && materials && materials->type == JsonVal::Type::Array &&
            first_mat_idx < materials->arr.size()) {
            const JsonVal* pbr =
                materials->arr[static_cast<std::size_t>(first_mat_idx)].get("pbrMetallicRoughness");
            if (pbr) {
                const JsonVal* bcf = pbr->get("baseColorFactor");
                if (bcf && bcf->type == JsonVal::Type::Array && bcf->arr.size() >= 3) {
                    for (std::size_t k = 0; k < std::min<std::size_t>(4, bcf->arr.size()); ++k)
                        out.base_color[k] = static_cast<float>(std::clamp(bcf->arr[k].as_double(1.0), 0.0, 1.0));
                }
                const JsonVal* bct = pbr->get("baseColorTexture");
                const JsonVal* textures = root.get("textures");
                const JsonVal* images = root.get("images");
                std::uint64_t tex_idx = 0;
                if (bct && textures && textures->type == JsonVal::Type::Array &&
                    images && images->type == JsonVal::Type::Array && bin_ptr &&
                    get_req_u64(*bct, "index", tex_idx) && tex_idx < textures->arr.size()) {
                    const JsonVal& tex = textures->arr[static_cast<std::size_t>(tex_idx)];
                    std::uint64_t img_idx = 0;
                    if (get_req_u64(tex, "source", img_idx) && img_idx < images->arr.size()) {
                        const JsonVal& img = images->arr[static_cast<std::size_t>(img_idx)];
                        std::uint64_t bv_idx = 0;
                        if (get_req_u64(img, "bufferView", bv_idx) && bv_idx < bviews->arr.size()) {
                            const JsonVal& bv = bviews->arr[static_cast<std::size_t>(bv_idx)];
                            std::uint64_t bo = 0, bl = 0;
                            if (get_opt_u64(bv, "byteOffset", 0, bo) &&
                                get_req_u64(bv, "byteLength", bl) &&
                                bo <= bin_len && bl <= bin_len - bo && bl > 0) {
                                decode_image_wic(bin_ptr + static_cast<std::size_t>(bo),
                                                 static_cast<std::size_t>(bl),
                                                 out.rgba_tex, out.tex_w, out.tex_h);
                            }
                        }
                    }
                }
            }
        }
        return true;
    } catch (...) {
        if (error) *error = "exception parsing GLB";
        return false;
    }
}

bool load_glb_file(std::string_view path, CpuMesh& out, std::string* error) noexcept {
    std::vector<std::uint8_t> bytes;
    if (!read_file_bytes(path, bytes, error))
        return false;
    return load_glb_memory(bytes.data(), bytes.size(), out, error);
}

// ---------------------------------------------------------------------------
// Clean-room Wavefront ASCII (.obj) loader
// ---------------------------------------------------------------------------
bool load_obj_memory(std::string_view text, CpuMesh& out, std::string* error) noexcept {
    try {
        out = {};
        if (text.empty()) {
            if (error) *error = "empty OBJ content";
            return false;
        }
        std::vector<std::array<float, 3>> positions;
        std::vector<std::array<float, 3>> normals;
        std::vector<std::array<float, 2>> uvs;
        bool has_any_normal = false;

        std::size_t pos = 0;
        while (pos < text.size()) {
            std::size_t nl = text.find('\n', pos);
            if (nl == std::string_view::npos)
                nl = text.size();
            std::string_view line = text.substr(pos, nl - pos);
            pos = nl + 1;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
                line.remove_suffix(1);
            while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
                line.remove_prefix(1);
            if (line.size() < 2 || line[0] == '#')
                continue;

            auto parse_floats = [](std::string_view sv, float* dst, int max_n) -> int {
                std::string tmp(sv);
                const char* cur = tmp.c_str();
                int got = 0;
                while (got < max_n) {
                    char* next = nullptr;
                    const float v = std::strtof(cur, &next);
                    if (next == cur)
                        break;
                    dst[got++] = v;
                    cur = next;
                }
                return got;
            };

            if (line[0] == 'v' && line[1] == ' ') {
                float p[3]{};
                if (parse_floats(line.substr(2), p, 3) == 3 &&
                    std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2])) {
                    positions.push_back({p[0], p[1], p[2]});
                }
            } else if (line.size() >= 3 && line[0] == 'v' && line[1] == 'n' && line[2] == ' ') {
                float n[3]{};
                if (parse_floats(line.substr(3), n, 3) == 3 &&
                    std::isfinite(n[0]) && std::isfinite(n[1]) && std::isfinite(n[2])) {
                    normals.push_back({n[0], n[1], n[2]});
                }
            } else if (line.size() >= 3 && line[0] == 'v' && line[1] == 't' && line[2] == ' ') {
                float t[2]{};
                if (parse_floats(line.substr(3), t, 2) >= 2 &&
                    std::isfinite(t[0]) && std::isfinite(t[1])) {
                    uvs.push_back({t[0], 1.0f - t[1]});
                }
            } else if (line[0] == 'f' && line[1] == ' ') {
                std::vector<std::uint32_t> face_verts;
                std::size_t cur = 2;
                while (cur < line.size()) {
                    while (cur < line.size() && (line[cur] == ' ' || line[cur] == '\t'))
                        ++cur;
                    if (cur >= line.size())
                        break;
                    std::size_t end_tok = cur;
                    while (end_tok < line.size() && line[end_tok] != ' ' && line[end_tok] != '\t')
                        ++end_tok;
                    std::string tok(line.substr(cur, end_tok - cur));
                    cur = end_tok;

                    int vi = 0, ti = 0, ni = 0;
                    const std::size_t s1 = tok.find('/');
                    if (s1 == std::string::npos) {
                        vi = std::atoi(tok.c_str());
                    } else {
                        vi = std::atoi(tok.substr(0, s1).c_str());
                        const std::size_t s2 = tok.find('/', s1 + 1);
                        if (s2 == std::string::npos) {
                            if (s1 + 1 < tok.size())
                                ti = std::atoi(tok.substr(s1 + 1).c_str());
                        } else {
                            if (s2 > s1 + 1)
                                ti = std::atoi(tok.substr(s1 + 1, s2 - s1 - 1).c_str());
                            if (s2 + 1 < tok.size())
                                ni = std::atoi(tok.substr(s2 + 1).c_str());
                        }
                    }
                    auto resolve_idx = [](int raw, std::size_t total) -> int {
                        if (raw > 0) return raw - 1;
                        if (raw < 0) return int(total) + raw;
                        return -1;
                    };
                    const int p_idx = resolve_idx(vi, positions.size());
                    if (p_idx < 0 || std::size_t(p_idx) >= positions.size())
                        continue;
                    MeshVertex mv{};
                    mv.pos[0] = positions[std::size_t(p_idx)][0];
                    mv.pos[1] = positions[std::size_t(p_idx)][1];
                    mv.pos[2] = positions[std::size_t(p_idx)][2];
                    const int t_idx = resolve_idx(ti, uvs.size());
                    if (t_idx >= 0 && std::size_t(t_idx) < uvs.size()) {
                        mv.uv[0] = uvs[std::size_t(t_idx)][0];
                        mv.uv[1] = uvs[std::size_t(t_idx)][1];
                    }
                    const int n_idx = resolve_idx(ni, normals.size());
                    if (n_idx >= 0 && std::size_t(n_idx) < normals.size()) {
                        mv.normal[0] = normals[std::size_t(n_idx)][0];
                        mv.normal[1] = normals[std::size_t(n_idx)][1];
                        mv.normal[2] = normals[std::size_t(n_idx)][2];
                        has_any_normal = true;
                    }
                    if (out.vertices.size() >= kMaxVertices) {
                        if (error) *error = "OBJ exceeds vertex limit";
                        return false;
                    }
                    face_verts.push_back(static_cast<std::uint32_t>(out.vertices.size()));
                    out.vertices.push_back(mv);
                }
                if (face_verts.size() >= 3) {
                    for (std::size_t k = 1; k + 1 < face_verts.size(); ++k) {
                        if (out.indices.size() + 3 > kMaxIndices) {
                            if (error) *error = "OBJ exceeds index limit";
                            return false;
                        }
                        out.indices.push_back(face_verts[0]);
                        out.indices.push_back(face_verts[k]);
                        out.indices.push_back(face_verts[k + 1]);
                    }
                }
            }
        }
        if (out.vertices.empty() || out.indices.size() < 3) {
            if (error) *error = "OBJ contains no triangle geometry";
            return false;
        }
        if (!has_any_normal)
            compute_missing_normals(out.vertices, out.indices);
        return true;
    } catch (...) {
        if (error) *error = "exception parsing OBJ";
        return false;
    }
}

bool load_obj_file(std::string_view path, CpuMesh& out, std::string* error) noexcept {
    std::vector<std::uint8_t> bytes;
    if (!read_file_bytes(path, bytes, error))
        return false;
    return load_obj_memory(
        std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), out, error);
}

// ---------------------------------------------------------------------------
// Clean-room 3D Text Mesh Generator (DirectWrite + Earcut + Bevel Extrusion)
// ---------------------------------------------------------------------------
bool build_text3d_mesh(std::string_view text, std::string_view font_name, float size,
                       float extrude, float bevel, CpuMesh& out) noexcept {
    try {
        out = {};
        if (text.empty())
            text = "DOLLY";
        const float sz = std::clamp(std::isfinite(size) ? size : 24.0f, 1.0f, 512.0f);
        const float ext = std::clamp(std::isfinite(extrude) ? extrude : 4.0f, 0.0f, 128.0f);
        const float bev = std::clamp(std::isfinite(bevel) ? bevel : 0.5f, 0.0f,
                                     std::min(16.0f, ext * 0.45f));

        std::vector<std::vector<Pt2>> rings;
        if (!extract_dwrite_rings(text, font_name, sz, rings) || rings.empty()) {
            rings.clear();
            append_fallback_text_rings(text, sz, rings);
        }
        if (rings.empty())
            return false;

        // Center horizontally & vertically around origin so gizmos sit at the text centroid
        float min_x = 1e30f, max_x = -1e30f, min_y = 1e30f, max_y = -1e30f;
        for (const auto& r : rings) {
            for (const auto& p : r) {
                min_x = std::min(min_x, p.x);
                max_x = std::max(max_x, p.x);
                min_y = std::min(min_y, p.y);
                max_y = std::max(max_y, p.y);
            }
        }
        const float cx = 0.5f * (min_x + max_x);
        const float cy = 0.5f * (min_y + max_y);
        for (auto& r : rings)
            for (auto& p : r) {
                p.x -= cx;
                p.y -= cy;
            }

        // Classify rings into outer contours vs holes by nesting parity
        std::vector<int> depth(rings.size(), 0);
        std::vector<int> parent(rings.size(), -1);
        for (std::size_t i = 0; i < rings.size(); ++i) {
            float best_parent_area = 1e30f;
            for (std::size_t j = 0; j < rings.size(); ++j) {
                if (i == j)
                    continue;
                if (point_in_ring(rings[i][0], rings[j])) {
                    ++depth[i];
                    const float aj = std::fabs(poly_signed_area(rings[j]));
                    if (aj < best_parent_area) {
                        best_parent_area = aj;
                        parent[i] = int(j);
                    }
                }
            }
        }

        const float half_d = std::max(ext * 0.5f, 0.1f);
        const float face_d = std::max(half_d - bev, 0.0f);
        const float span_x = std::max(max_x - min_x, 1.0f);
        const float span_y = std::max(max_y - min_y, 1.0f);

        auto map_pos = [](float tx, float ty, float tz, float out_p[3]) {
            // Upright in Source 2: text runs along +Y (or +X), height along +Z, thickness along X
            // Facing +X (front face at +half_d along X), horizontal along +Y, vertical along +Z
            out_p[0] = tz;
            out_p[1] = tx;
            out_p[2] = ty;
        };

        auto add_face_tris = [&](const std::vector<Pt2>& poly, const std::vector<std::uint32_t>& tris,
                                 float z_plane, float nx_sign) {
            const std::uint32_t base = static_cast<std::uint32_t>(out.vertices.size());
            out.vertices.reserve(base + poly.size());
            for (const auto& p : poly) {
                MeshVertex mv{};
                map_pos(p.x, p.y, z_plane, mv.pos);
                mv.normal[0] = nx_sign;
                mv.normal[1] = 0.0f;
                mv.normal[2] = 0.0f;
                mv.uv[0] = (p.x + 0.5f * span_x) / span_x;
                mv.uv[1] = 1.0f - (p.y + 0.5f * span_y) / span_y;
                out.vertices.push_back(mv);
            }
            for (std::size_t t = 0; t + 2 < tris.size(); t += 3) {
                if (nx_sign > 0.0f) {
                    out.indices.push_back(base + tris[t + 0]);
                    out.indices.push_back(base + tris[t + 1]);
                    out.indices.push_back(base + tris[t + 2]);
                } else {
                    out.indices.push_back(base + tris[t + 0]);
                    out.indices.push_back(base + tris[t + 2]);
                    out.indices.push_back(base + tris[t + 1]);
                }
            }
        };

        auto add_ring_strip = [&](const std::vector<Pt2>& ring, float z0, float z1,
                                  float inset0, float inset1, bool is_hole) {
            std::vector<Pt2> r = ring;
            const float area = poly_signed_area(r);
            if ((!is_hole && area < 0.0f) || (is_hole && area > 0.0f))
                std::reverse(r.begin(), r.end());
            const std::size_t m = r.size();
            for (std::size_t i = 0; i < m; ++i) {
                const Pt2 a = r[i];
                const Pt2 b = r[(i + 1) % m];
                const float ex = b.x - a.x;
                const float ey = b.y - a.y;
                const float elen = std::sqrt(ex * ex + ey * ey);
                if (elen < 1e-6f)
                    continue;
                // Outward 2D normal for CCW outer ring (or inward for CW hole)
                const float onx = ey / elen;
                const float ony = -ex / elen;

                const Pt2 a0{a.x - onx * inset0, a.y - ony * inset0};
                const Pt2 b0{b.x - onx * inset0, b.y - ony * inset0};
                const Pt2 a1{a.x - onx * inset1, a.y - ony * inset1};
                const Pt2 b1{b.x - onx * inset1, b.y - ony * inset1};

                float n3[3] = {inset1 - inset0, onx * (z0 - z1), ony * (z0 - z1)};
                const float nlen = std::sqrt(n3[0] * n3[0] + n3[1] * n3[1] + n3[2] * n3[2]);
                if (nlen > 1e-6f) {
                    n3[0] /= nlen;
                    n3[1] /= nlen;
                    n3[2] /= nlen;
                } else {
                    n3[0] = 0.0f;
                    n3[1] = onx;
                    n3[2] = ony;
                }

                const std::uint32_t base = static_cast<std::uint32_t>(out.vertices.size());
                MeshVertex q[4]{};
                map_pos(a0.x, a0.y, z0, q[0].pos);
                map_pos(b0.x, b0.y, z0, q[1].pos);
                map_pos(b1.x, b1.y, z1, q[2].pos);
                map_pos(a1.x, a1.y, z1, q[3].pos);
                for (int k = 0; k < 4; ++k) {
                    q[k].normal[0] = n3[0];
                    q[k].normal[1] = n3[1];
                    q[k].normal[2] = n3[2];
                    q[k].uv[0] = (k == 1 || k == 2) ? 1.0f : 0.0f;
                    q[k].uv[1] = (k >= 2) ? 1.0f : 0.0f;
                    out.vertices.push_back(q[k]);
                }
                out.indices.push_back(base + 0);
                out.indices.push_back(base + 2);
                out.indices.push_back(base + 1);
                out.indices.push_back(base + 0);
                out.indices.push_back(base + 3);
                out.indices.push_back(base + 2);
            }
        };

        for (std::size_t i = 0; i < rings.size(); ++i) {
            if (depth[i] % 2 != 0)
                continue;
            std::vector<std::vector<Pt2>> child_holes;
            for (std::size_t j = 0; j < rings.size(); ++j)
                if (depth[j] == depth[i] + 1 && parent[j] == int(i))
                    child_holes.push_back(rings[j]);
            const std::vector<Pt2> bridged = bridge_holes(rings[i], child_holes);
            std::vector<std::uint32_t> tris;
            earcut_polygon(bridged, tris);
            if (!tris.empty()) {
                add_face_tris(bridged, tris, half_d, 1.0f);
                add_face_tris(bridged, tris, -half_d, -1.0f);
            }
        }

        // Extruded side walls (+ bevelled shoulders when bevel > 0)
        for (std::size_t i = 0; i < rings.size(); ++i) {
            const bool is_hole = (depth[i] % 2) != 0;
            if (bev > 0.01f && face_d < half_d) {
                add_ring_strip(rings[i], half_d, face_d, bev * 0.5f, 0.0f, is_hole);
                add_ring_strip(rings[i], face_d, -face_d, 0.0f, 0.0f, is_hole);
                add_ring_strip(rings[i], -face_d, -half_d, 0.0f, bev * 0.5f, is_hole);
            } else {
                add_ring_strip(rings[i], half_d, -half_d, 0.0f, 0.0f, is_hole);
            }
        }

        return !out.vertices.empty() && out.indices.size() >= 3;
    } catch (...) {
        return false;
    }
}

// ---------------------------------------------------------------------------
// Runtime Config & Rendering Entry Points
// ---------------------------------------------------------------------------
void update_config(const custom_mesh_wire::Config& config) noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    gState.mesh_cfg = config;
    gState.has_mesh_cfg = true;
    recompute_active_locked();
}

void submit_scene(const scene_sandbox::Config& sandbox_config) noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    gState.sandbox_cfg = sandbox_config;
    gState.has_sandbox_cfg = true;
    gState.light_count = scene_sandbox::collect_fog_scatter_lights(
        sandbox_config, gState.lights.data(), kMaxStageLights);
    recompute_active_locked();
}

void clear_scene() noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    gState.sandbox_cfg = {};
    gState.light_count = 0;
    gState.has_sandbox_cfg = false;
    recompute_active_locked();
}

void clear() noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    gState.mesh_cfg = {};
    gState.sandbox_cfg = {};
    gState.light_count = 0;
    gState.has_mesh_cfg = false;
    gState.has_sandbox_cfg = false;
    gActiveCount.store(0, std::memory_order_release);
}

bool wants_render() noexcept {
    return gActiveCount.load(std::memory_order_acquire) > 0;
}

std::uint32_t active_count() noexcept {
    return gActiveCount.load(std::memory_order_acquire);
}

ID3D11Texture2D* render_explicit(ID3D11Device* device, ID3D11DeviceContext* ctx,
                                 ID3D11RenderTargetView* target,
                                 ID3D11Texture2D* scene_depth_tex,
                                 std::uint32_t width, std::uint32_t height,
                                 const float view_proj[16], const float cam_pos[3],
                                 bool reverse_z,
                                 const ExplicitInstance* instances, std::uint32_t instance_count,
                                 const fog::StageLightScatter* lights,
                                 std::uint32_t light_count,
                                 const atmosphere::Settings* atmo,
                                 const D3D11_VIEWPORT* explicit_vp) noexcept {
    if (!device || !ctx || !target || !scene_depth_tex || width == 0 || height == 0 ||
        !view_proj || !cam_pos || !instances || instance_count == 0)
        return nullptr;

    std::lock_guard<std::mutex> lock(gGpuMutex);
    gGpu.idle_frames = 0;
    if (!ensure_pipeline_locked(device))
        return nullptr;
    if (!prepare_mesh_depth_locked(device, ctx, scene_depth_tex))
        return nullptr;

    // Viewport matching the explicit sub-rect (e.g. FSR / <100% render scale) or full target
    D3D11_VIEWPORT vp{};
    if (explicit_vp && explicit_vp->Width > 0.0f && explicit_vp->Height > 0.0f) {
        vp = *explicit_vp;
    } else {
        vp.TopLeftX = 0.0f;
        vp.TopLeftY = 0.0f;
        vp.Width = static_cast<float>(width);
        vp.Height = static_cast<float>(height);
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
    }
    ctx->RSSetViewports(1, &vp);
    ctx->OMSetRenderTargets(1, &target, gGpu.mesh_dsv.Get());
    ctx->OMSetDepthStencilState(reverse_z ? gGpu.dss_rev_z.Get() : gGpu.dss_std_z.Get(), 0);
    const float blend_factor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    ctx->OMSetBlendState(gGpu.blend_alpha.Get(), blend_factor, 0xFFFFFFFFu);
    ctx->IASetInputLayout(gGpu.layout.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(gGpu.vs.Get(), nullptr, 0);
    ctx->PSSetShader(gGpu.ps.Get(), nullptr, 0);
    ID3D11SamplerState* samps[1] = {gGpu.sampler.Get()};
    ctx->PSSetSamplers(0, 1, samps);

    const std::uint32_t lc =
        lights ? std::min<std::uint32_t>(light_count, kMaxStageLights) : 0u;
    bool drew_any = false;

    for (std::uint32_t i = 0; i < instance_count; ++i) {
        const auto& inst = instances[i];
        if (!inst.item.visible())
            continue;
        const GpuMeshEntry* gpu_mesh =
            resolve_gpu_mesh_locked(device, inst.mesh, inst.override_cpu_mesh);
        if (!gpu_mesh || !gpu_mesh->vb || !gpu_mesh->ib || gpu_mesh->index_count < 3)
            continue;

        scene_sandbox::Transform tr{};
        if (!scene_sandbox::build_transform(inst.item, tr))
            continue;

        MeshConstants cb{};
        std::memcpy(cb.view_proj, view_proj, sizeof(cb.view_proj));
        // Row-major 4x4 world matrix from Source 2 3x4
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                cb.world[r * 4 + c] = tr.matrix[r][c];
        cb.world[15] = 1.0f;

        const float inv_scale = (tr.scale > 1e-6f) ? (1.0f / tr.scale) : 1.0f;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                cb.normal_mat[r * 4 + c] = tr.matrix[r][c] * inv_scale;
        cb.normal_mat[15] = 1.0f;

        cb.camera_pos[0] = cam_pos[0];
        cb.camera_pos[1] = cam_pos[1];
        cb.camera_pos[2] = cam_pos[2];
        cb.camera_pos[3] = 1.0f;

        for (int k = 0; k < 4; ++k)
            cb.tint_rgba[k] = inst.mesh.tint_rgba[k] * gpu_mesh->base_color[k];
        cb.emissive_rgba[0] = inst.mesh.emissive_rgb[0];
        cb.emissive_rgba[1] = inst.mesh.emissive_rgb[1];
        cb.emissive_rgba[2] = inst.mesh.emissive_rgb[2];
        cb.emissive_rgba[3] = inst.mesh.emissive_intensity;
        cb.pbr_params[0] = inst.mesh.roughness;
        cb.pbr_params[1] = inst.mesh.metallic;
        cb.pbr_params[2] = inst.mesh.outline_width;
        cb.pbr_params[3] = static_cast<float>(inst.mesh.shader_mode);
        cb.flags_and_lights[0] = static_cast<float>(inst.mesh.flags);
        cb.flags_and_lights[1] = static_cast<float>(lc);
        cb.flags_and_lights[2] = gpu_mesh->tex_srv ? 1.0f : 0.0f;
        cb.flags_and_lights[3] = 0.0f;

        if (atmo && atmo->fog_on()) {
            cb.fog_color_alpha[0] = atmo->fog_color[0];
            cb.fog_color_alpha[1] = atmo->fog_color[1];
            cb.fog_color_alpha[2] = atmo->fog_color[2];
            cb.fog_color_alpha[3] = atmo->fog_alpha;
            cb.fog_range[0] = atmo->fog_start;
            cb.fog_range[1] = atmo->fog_end;
        }

        for (std::uint32_t li = 0; li < lc; ++li) {
            const auto& sl = lights[li];
            auto& dst = cb.lights[li];
            dst.pos_radius[0] = sl.position[0];
            dst.pos_radius[1] = sl.position[1];
            dst.pos_radius[2] = sl.position[2];
            dst.pos_radius[3] = sl.radius;
            dst.dir_cos_outer[0] = sl.direction[0];
            dst.dir_cos_outer[1] = sl.direction[1];
            dst.dir_cos_outer[2] = sl.direction[2];
            dst.dir_cos_outer[3] = sl.cos_outer;
            dst.color_int[0] = sl.color[0];
            dst.color_int[1] = sl.color[1];
            dst.color_int[2] = sl.color[2];
            dst.color_int[3] = sl.intensity;
            dst.params[0] = sl.cos_inner;
        }

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(gGpu.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            continue;
        std::memcpy(mapped.pData, &cb, sizeof(cb));
        ctx->Unmap(gGpu.cb.Get(), 0);

        const bool double_sided =
            (inst.mesh.flags & custom_mesh_wire::kFlagDoubleSided) != 0 ||
            inst.mesh.mesh_kind == custom_mesh_wire::kMeshKindFile;
        ctx->RSSetState(double_sided ? gGpu.rast_cull_none.Get() : gGpu.rast_cull_back.Get());

        ID3D11Buffer* cbs[1] = {gGpu.cb.Get()};
        ctx->VSSetConstantBuffers(0, 1, cbs);
        ctx->PSSetConstantBuffers(0, 1, cbs);
        ID3D11ShaderResourceView* srv = gpu_mesh->tex_srv.Get();
        ctx->PSSetShaderResources(0, 1, &srv);

        const UINT stride = sizeof(MeshVertex);
        const UINT offset = 0;
        ID3D11Buffer* vb = gpu_mesh->vb.Get();
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        ctx->IASetIndexBuffer(gpu_mesh->ib.Get(), DXGI_FORMAT_R32_UINT, 0);
        ctx->DrawIndexed(gpu_mesh->index_count, 0, 0);
        drew_any = true;
    }

    ID3D11ShaderResourceView* null_srv[1] = {nullptr};
    ctx->PSSetShaderResources(0, 1, null_srv);
    ctx->OMSetRenderTargets(1, &target, nullptr);
    return drew_any ? gGpu.mesh_depth_tex.Get() : nullptr;
}

ID3D11Texture2D* render(ID3D11Device* device, ID3D11DeviceContext* ctx,
                        ID3D11RenderTargetView* target, const depth::SceneFrame* frame,
                        bool players_plate_only,
                        const atmosphere::Settings* atmo) noexcept {
    std::array<ExplicitInstance, scene_sandbox::kMaxItems> instances{};
    std::uint32_t inst_count = 0;
    std::array<fog::StageLightScatter, kMaxStageLights> local_lights{};
    std::uint32_t local_light_count = 0;
    {
        std::lock_guard<std::mutex> lock(gStateMutex);
        if (!gState.has_mesh_cfg || !gState.has_sandbox_cfg || gState.mesh_cfg.count == 0) {
            std::lock_guard<std::mutex> glock(gGpuMutex);
            if (gGpu.device && ++gGpu.idle_frames >= kIdleReclaimFrames)
                release_gpu_locked();
            return nullptr;
        }
        const std::uint32_t n =
            std::min<std::uint32_t>(gState.sandbox_cfg.count, scene_sandbox::kMaxItems);
        for (std::uint32_t i = 0; i < n; ++i) {
            const auto& item = gState.sandbox_cfg.items[i];
            if (!item.custom_mesh() || !item.visible())
                continue;
            if (players_plate_only && !item.include_in_players())
                continue;
            const auto* mrow = gState.mesh_cfg.find(item.uid);
            if (!mrow)
                continue;
            instances[inst_count].item = item;
            instances[inst_count].mesh = *mrow;
            instances[inst_count].override_cpu_mesh = nullptr;
            ++inst_count;
        }
        local_light_count = gState.light_count;
        for (std::uint32_t i = 0; i < local_light_count; ++i)
            local_lights[i] = gState.lights[i];
    }
    if (inst_count == 0 || !device || !ctx || !target || !frame)
        return nullptr;
    ID3D11Texture2D* depth_tex = frame->texture();
    if (!depth_tex)
        return nullptr;

    depth::Projection proj{};
    {
        std::lock_guard<std::mutex> lock(gGpuMutex);
        if (!read_frame_projection_locked(device, ctx, *frame, proj))
            return nullptr;
    }

    float p_f[16]{}, v_f[16]{}, vp_mat[16]{};
    for (int i = 0; i < 16; ++i) {
        p_f[i] = static_cast<float>(proj.projection_matrix[i]);
        v_f[i] = static_cast<float>(proj.view_matrix[i]);
    }
    mul_4x4_p_transpose_v(p_f, v_f, vp_mat);
    const float cam_pos[3] = {
        static_cast<float>(proj.position[0]),
        static_cast<float>(proj.position[1]),
        static_cast<float>(proj.position[2]),
    };

    float d_hi = 0.0f, d_lo = 0.0f;
    bool reverse_z = true;
    if (proj.linearize(0.9, d_hi) && proj.linearize(0.1, d_lo))
        reverse_z = (d_hi < d_lo);

    D3D11_TEXTURE2D_DESC td{};
    depth_tex->GetDesc(&td);

    D3D11_VIEWPORT sub_vp{};
    const D3D11_VIEWPORT* vp_ptr = nullptr;
    if (frame->viewport.vp_w > 0 && frame->viewport.vp_h > 0) {
        sub_vp.TopLeftX = static_cast<float>(frame->viewport.vp_x);
        sub_vp.TopLeftY = static_cast<float>(frame->viewport.vp_y);
        sub_vp.Width = static_cast<float>(frame->viewport.vp_w);
        sub_vp.Height = static_cast<float>(frame->viewport.vp_h);
        sub_vp.MinDepth = static_cast<float>(std::clamp(proj.viewport_min, 0.0, 1.0));
        sub_vp.MaxDepth = static_cast<float>(std::clamp(proj.viewport_max, 0.0, 1.0));
        if (sub_vp.MaxDepth <= sub_vp.MinDepth) {
            sub_vp.MinDepth = 0.0f;
            sub_vp.MaxDepth = 1.0f;
        }
        vp_ptr = &sub_vp;
    }

    return render_explicit(device, ctx, target, depth_tex, td.Width, td.Height, vp_mat, cam_pos,
                           reverse_z, instances.data(), inst_count,
                           local_light_count ? local_lights.data() : nullptr, local_light_count,
                           atmo, vp_ptr);
}

void release_gpu() noexcept {
    std::lock_guard<std::mutex> lock(gGpuMutex);
    release_gpu_locked();
}

}  // namespace dolly::custom_mesh_dx11
