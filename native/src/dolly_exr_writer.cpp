#include "dolly_exr_writer.hpp"

#include <openexr.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <unordered_map>

#ifdef _WIN32
#    define WIN32_LEAN_AND_MEAN
#    define NOMINMAX
#    include <windows.h>
#endif

namespace dolly::exr {
namespace {

struct ErrorCapture {
    std::string message;
};

void exr_error_callback(exr_const_context_t ctxt, exr_result_t /*code*/, const char* msg) {
    void* ud = nullptr;
    if (exr_get_user_data(ctxt, &ud) == EXR_ERR_SUCCESS && ud != nullptr && msg != nullptr) {
        auto* cap = static_cast<ErrorCapture*>(ud);
        if (cap->message.empty()) {
            cap->message = msg;
        }
    }
}

void set_error(std::string* out, const ErrorCapture& cap, const char* fallback, exr_result_t rc) {
    if (!out) return;
    if (!cap.message.empty()) {
        *out = cap.message;
        return;
    }
    const char* err = exr_get_default_error_message(rc);
    if (fallback && *fallback) {
        *out = std::string(fallback) + ": " + (err ? err : "unknown OpenEXRCore error");
    } else {
        *out = err ? err : "unknown OpenEXRCore error";
    }
}

exr_compression_t to_exr_compression(Compression c) noexcept {
    switch (c) {
        case Compression::None: return EXR_COMPRESSION_NONE;
        case Compression::Zip: return EXR_COMPRESSION_ZIP;
        case Compression::Zips: return EXR_COMPRESSION_ZIPS;
        case Compression::Piz: return EXR_COMPRESSION_PIZ;
    }
    return EXR_COMPRESSION_ZIP;
}

Compression from_exr_compression(exr_compression_t c) noexcept {
    switch (c) {
        case EXR_COMPRESSION_NONE: return Compression::None;
        case EXR_COMPRESSION_ZIP: return Compression::Zip;
        case EXR_COMPRESSION_ZIPS: return Compression::Zips;
        case EXR_COMPRESSION_PIZ: return Compression::Piz;
        default: return Compression::Zip;
    }
}

exr_pixel_type_t to_exr_pixel_type(PixelType t) noexcept {
    switch (t) {
        case PixelType::Uint: return EXR_PIXEL_UINT;
        case PixelType::Half: return EXR_PIXEL_HALF;
        case PixelType::Float: return EXR_PIXEL_FLOAT;
    }
    return EXR_PIXEL_HALF;
}

PixelType from_exr_pixel_type(exr_pixel_type_t t) noexcept {
    switch (t) {
        case EXR_PIXEL_UINT: return PixelType::Uint;
        case EXR_PIXEL_HALF: return PixelType::Half;
        case EXR_PIXEL_FLOAT: return PixelType::Float;
        default: return PixelType::Float;
    }
}

int16_t bytes_per_pixel_type(PixelType t) noexcept {
    return t == PixelType::Half ? 2 : 4;
}

bool apply_common_part_attrs(exr_context_t ctx,
                             int part_index,
                             const std::vector<std::pair<std::string, std::string>>& string_attrs,
                             const std::vector<std::pair<std::string, float>>& float_attrs,
                             const std::vector<std::pair<std::string, double>>& double_attrs,
                             bool write_rec709,
                             const ErrorCapture& cap,
                             std::string* error_out) {
    if (write_rec709) {
        exr_attr_chromaticities_t chroma{};
        chroma.red_x = 0.64f;
        chroma.red_y = 0.33f;
        chroma.green_x = 0.30f;
        chroma.green_y = 0.60f;
        chroma.blue_x = 0.15f;
        chroma.blue_y = 0.06f;
        chroma.white_x = 0.3127f;
        chroma.white_y = 0.3290f;
        exr_result_t rc = exr_attr_set_chromaticities(ctx, part_index, "chromaticities", &chroma);
        if (rc != EXR_ERR_SUCCESS) {
            set_error(error_out, cap, "exr_attr_set_chromaticities", rc);
            return false;
        }
    }
    for (const auto& kv : string_attrs) {
        if (kv.first.empty()) continue;
        exr_result_t rc = exr_attr_set_string(ctx, part_index, kv.first.c_str(), kv.second.c_str());
        if (rc != EXR_ERR_SUCCESS) {
            set_error(error_out, cap, "exr_attr_set_string", rc);
            return false;
        }
    }
    for (const auto& kv : float_attrs) {
        if (kv.first.empty()) continue;
        exr_result_t rc = exr_attr_set_float(ctx, part_index, kv.first.c_str(), kv.second);
        if (rc != EXR_ERR_SUCCESS) {
            set_error(error_out, cap, "exr_attr_set_float", rc);
            return false;
        }
    }
    for (const auto& kv : double_attrs) {
        if (kv.first.empty()) continue;
        exr_result_t rc = exr_attr_set_double(ctx, part_index, kv.first.c_str(), kv.second);
        if (rc != EXR_ERR_SUCCESS) {
            set_error(error_out, cap, "exr_attr_set_double", rc);
            return false;
        }
    }
    return true;
}

bool path_exists_utf8(const std::string& utf8_path) noexcept {
#ifdef _WIN32
    if (utf8_path.empty()) return false;
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8_path.data(), static_cast<int>(utf8_path.size()), nullptr, 0);
    if (n <= 0) return false;
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8_path.data(), static_cast<int>(utf8_path.size()), w.data(), n);
    return GetFileAttributesW(w.c_str()) != INVALID_FILE_ATTRIBUTES;
#else
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::u8path(utf8_path), ec);
#endif
}

bool atomic_replace_utf8(const std::string& src_utf8,
                         const std::string& dst_utf8,
                         std::string* error_out,
                         bool allow_overwrite = true) {
#ifdef _WIN32
    auto to_wide = [](const std::string& s) -> std::wstring {
        if (s.empty()) return {};
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (n <= 0) return {};
        std::wstring w(static_cast<std::size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
        return w;
    };
    const std::wstring wsrc = to_wide(src_utf8);
    const std::wstring wdst = to_wide(dst_utf8);
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (allow_overwrite ? MOVEFILE_REPLACE_EXISTING : 0u);
    if (!MoveFileExW(wsrc.c_str(), wdst.c_str(), flags)) {
        if (error_out) *error_out = allow_overwrite ? "MoveFileExW failed publishing EXR file"
                                                    : "Destination EXR already exists or cannot be published";
        DeleteFileW(wsrc.c_str());
        return false;
    }
    return true;
#else
    std::error_code ec;
    if (!allow_overwrite && std::filesystem::exists(std::filesystem::u8path(dst_utf8), ec)) {
        if (error_out) *error_out = "Destination EXR already exists";
        std::filesystem::remove(std::filesystem::u8path(src_utf8), ec);
        return false;
    }
    std::filesystem::rename(std::filesystem::u8path(src_utf8), std::filesystem::u8path(dst_utf8), ec);
    if (ec) {
        if (error_out) *error_out = ec.message();
        std::filesystem::remove(std::filesystem::u8path(src_utf8), ec);
        return false;
    }
    return true;
#endif
}

std::string unique_temp_path(const std::string& utf8_path) {
    static std::atomic<std::uint64_t> gSeq{0};
    const std::uint64_t seq = gSeq.fetch_add(1, std::memory_order_relaxed) + 1;
    char suffix[24]{};
    std::snprintf(suffix, sizeof(suffix), ".t%llx", static_cast<unsigned long long>(seq));
    return utf8_path + suffix;
}

void remove_utf8_quiet(const std::string& path_utf8) noexcept {
    if (path_utf8.empty()) return;
    try {
#ifdef _WIN32
        const int n = MultiByteToWideChar(CP_UTF8, 0, path_utf8.c_str(), -1, nullptr, 0);
        if (n > 0) {
            std::wstring w(static_cast<std::size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, path_utf8.c_str(), -1, w.data(), n);
            DeleteFileW(w.c_str());
        }
#else
        std::error_code ec;
        std::filesystem::remove(std::filesystem::u8path(path_utf8), ec);
#endif
    } catch (...) {
    }
}

struct ExrContextGuard {
    exr_context_t ctx = nullptr;
    std::string temp_cleanup;
    ~ExrContextGuard() {
        if (ctx) {
            exr_finish(&ctx);
        }
        if (!temp_cleanup.empty()) {
            remove_utf8_quiet(temp_cleanup);
        }
    }
    exr_result_t finish() {
        if (!ctx) return EXR_ERR_SUCCESS;
        return exr_finish(&ctx);
    }
};

struct ExrEncodeGuard {
    exr_const_context_t ctx = nullptr;
    exr_encode_pipeline_t pipe = EXR_ENCODE_PIPELINE_INITIALIZER;
    bool initialized = false;
    ~ExrEncodeGuard() {
        if (initialized && ctx) {
            exr_encoding_destroy(ctx, &pipe);
        }
    }
};

struct ExrDecodeGuard {
    exr_const_context_t ctx = nullptr;
    exr_decode_pipeline_t pipe = EXR_DECODE_PIPELINE_INITIALIZER;
    bool initialized = false;
    ~ExrDecodeGuard() {
        if (initialized && ctx) {
            exr_decoding_destroy(ctx, &pipe);
        }
    }
};

}  // namespace

const ReadChannel* ReadPart::find_channel(const std::string& channel_name) const noexcept {
    for (const auto& ch : channels) {
        if (ch.name == channel_name) return &ch;
    }
    return nullptr;
}

bool ReadPart::find_string_attr(const std::string& attr_name, std::string& out) const {
    for (const auto& kv : string_attrs) {
        if (kv.first == attr_name) {
            out = kv.second;
            return true;
        }
    }
    return false;
}

bool ReadPart::find_float_attr(const std::string& attr_name, float& out) const {
    for (const auto& kv : float_attrs) {
        if (kv.first == attr_name) {
            out = kv.second;
            return true;
        }
    }
    return false;
}

bool ReadPart::find_double_attr(const std::string& attr_name, double& out) const {
    for (const auto& kv : double_attrs) {
        if (kv.first == attr_name) {
            out = kv.second;
            return true;
        }
    }
    return false;
}

bool write_exr_file(const std::string& utf8_path,
                    const std::vector<PartSpec>& parts,
                    std::string* error_out,
                    bool allow_overwrite) {
    if (utf8_path.empty() || parts.empty()) {
        if (error_out) *error_out = "EXR path and parts list must be non-empty";
        return false;
    }
    if (!allow_overwrite && path_exists_utf8(utf8_path)) {
        if (error_out) *error_out = "Destination EXR already exists";
        return false;
    }
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto& p = parts[i];
        if (p.width == 0 || p.height == 0 || p.channels.empty()) {
            if (error_out) *error_out = "EXR part dimensions and channels must be non-empty";
            return false;
        }
        if (parts.size() > 1 && p.name.empty()) {
            if (error_out) *error_out = "Multi-part EXR requires a non-empty name for every part";
            return false;
        }
        for (const auto& ch : p.channels) {
            if (ch.name.empty() || ch.data == nullptr || ch.x_stride == 0 || ch.y_stride == 0) {
                if (error_out) *error_out = "EXR channel input missing name, data, or strides";
                return false;
            }
        }
    }

    ErrorCapture cap;
    exr_context_initializer_t init = EXR_DEFAULT_CONTEXT_INITIALIZER;
    init.error_handler_fn = &exr_error_callback;
    init.user_data = &cap;

    const std::string temp_path = unique_temp_path(utf8_path);
    remove_utf8_quiet(temp_path);

    ExrContextGuard guard;
    guard.temp_cleanup = temp_path;
    exr_result_t rc = exr_start_write(
        &guard.ctx, temp_path.c_str(), EXR_WRITE_FILE_DIRECTLY, &init);
    if (rc != EXR_ERR_SUCCESS) {
        set_error(error_out, cap, "exr_start_write", rc);
        return false;
    }

    std::vector<int> part_indices(parts.size(), 0);
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto& p = parts[i];
        int part_index = 0;
        const char* part_name = p.name.empty() ? "part0" : p.name.c_str();
        rc = exr_add_part(guard.ctx, part_name, EXR_STORAGE_SCANLINE, &part_index);
        if (rc != EXR_ERR_SUCCESS) {
            set_error(error_out, cap, "exr_add_part", rc);
            return false;
        }
        part_indices[i] = part_index;

        rc = exr_initialize_required_attr_simple(
            guard.ctx, part_index, static_cast<int32_t>(p.width), static_cast<int32_t>(p.height),
            to_exr_compression(p.compression));
        if (rc != EXR_ERR_SUCCESS) {
            set_error(error_out, cap, "exr_initialize_required_attr_simple", rc);
            return false;
        }
        rc = exr_set_lineorder(guard.ctx, part_index, EXR_LINEORDER_INCREASING_Y);
        if (rc != EXR_ERR_SUCCESS) {
            set_error(error_out, cap, "exr_set_lineorder", rc);
            return false;
        }
        for (const auto& ch : p.channels) {
            rc = exr_add_channel(
                guard.ctx, part_index, ch.name.c_str(), to_exr_pixel_type(ch.type),
                ch.perceptual_linear ? EXR_PERCEPTUALLY_LINEAR : EXR_PERCEPTUALLY_LOGARITHMIC,
                1, 1);
            if (rc != EXR_ERR_SUCCESS) {
                set_error(error_out, cap, "exr_add_channel", rc);
                return false;
            }
        }
        if (!apply_common_part_attrs(guard.ctx, part_index, p.string_attrs, p.float_attrs,
                                     p.double_attrs, p.write_rec709_chromaticities, cap, error_out)) {
            return false;
        }
    }

    rc = exr_write_header(guard.ctx);
    if (rc != EXR_ERR_SUCCESS) {
        set_error(error_out, cap, "exr_write_header", rc);
        return false;
    }

    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto& p = parts[i];
        const int part_index = part_indices[i];

        std::unordered_map<std::string, const ChannelInput*> by_name;
        by_name.reserve(p.channels.size());
        for (const auto& ch : p.channels) {
            by_name.emplace(ch.name, &ch);
        }

        int32_t lines_per_chunk = 1;
        rc = exr_get_scanlines_per_chunk(guard.ctx, part_index, &lines_per_chunk);
        if (rc != EXR_ERR_SUCCESS || lines_per_chunk <= 0) {
            set_error(error_out, cap, "exr_get_scanlines_per_chunk", rc);
            return false;
        }

        ExrEncodeGuard enc;
        enc.ctx = guard.ctx;

        for (std::uint32_t y = 0; y < p.height; y += static_cast<std::uint32_t>(lines_per_chunk)) {
            exr_chunk_info_t cinfo{};
            rc = exr_write_scanline_chunk_info(guard.ctx, part_index, static_cast<int>(y), &cinfo);
            if (rc != EXR_ERR_SUCCESS) {
                set_error(error_out, cap, "exr_write_scanline_chunk_info", rc);
                return false;
            }
            if (!enc.initialized) {
                rc = exr_encoding_initialize(guard.ctx, part_index, &cinfo, &enc.pipe);
                if (rc != EXR_ERR_SUCCESS) {
                    set_error(error_out, cap, "exr_encoding_initialize", rc);
                    return false;
                }
                enc.initialized = true;
            } else {
                rc = exr_encoding_update(guard.ctx, part_index, &cinfo, &enc.pipe);
                if (rc != EXR_ERR_SUCCESS) {
                    set_error(error_out, cap, "exr_encoding_update", rc);
                    return false;
                }
            }

            for (int16_t c = 0; c < enc.pipe.channel_count; ++c) {
                auto& ch_info = enc.pipe.channels[c];
                auto it = by_name.find(ch_info.channel_name);
                if (it == by_name.end()) {
                    if (error_out) *error_out = std::string("Missing channel data for ") + ch_info.channel_name;
                    return false;
                }
                const ChannelInput* src = it->second;
                const auto* base = static_cast<const std::uint8_t*>(src->data);
                ch_info.user_bytes_per_element = bytes_per_pixel_type(src->type);
                ch_info.user_data_type = static_cast<uint16_t>(to_exr_pixel_type(src->type));
                ch_info.user_pixel_stride = static_cast<int32_t>(src->x_stride);
                ch_info.user_line_stride = static_cast<int32_t>(src->y_stride);
                ch_info.encode_from_ptr = base + static_cast<std::size_t>(y) * src->y_stride;
            }

            if (y == 0) {
                rc = exr_encoding_choose_default_routines(guard.ctx, part_index, &enc.pipe);
                if (rc != EXR_ERR_SUCCESS) {
                    set_error(error_out, cap, "exr_encoding_choose_default_routines", rc);
                    return false;
                }
            }
            rc = exr_encoding_run(guard.ctx, part_index, &enc.pipe);
            if (rc != EXR_ERR_SUCCESS) {
                set_error(error_out, cap, "exr_encoding_run", rc);
                return false;
            }
        }
    }

    rc = guard.finish();
    if (rc != EXR_ERR_SUCCESS) {
        set_error(error_out, cap, "exr_finish", rc);
        return false;
    }
    guard.temp_cleanup.clear();
    return atomic_replace_utf8(temp_path, utf8_path, error_out, allow_overwrite);
}

bool write_rgba16f_exr(const std::string& utf8_path,
                       std::uint32_t width,
                       std::uint32_t height,
                       const std::uint16_t* rgba16f,
                       std::size_t row_pitch_bytes,
                       bool include_alpha,
                       Compression compression,
                       const std::vector<std::pair<std::string, std::string>>& string_attrs,
                       const std::vector<std::pair<std::string, float>>& float_attrs,
                       std::string* error_out) {
    if (!rgba16f || width == 0 || height == 0 || row_pitch_bytes < static_cast<std::size_t>(width) * 8u) {
        if (error_out) *error_out = "Invalid RGBA16F buffer or row pitch";
        return false;
    }
    PartSpec part;
    part.name = "beauty";
    part.width = width;
    part.height = height;
    part.compression = compression;
    part.string_attrs = string_attrs;
    part.float_attrs = float_attrs;
    part.write_rec709_chromaticities = true;

    const auto* bytes = reinterpret_cast<const std::uint8_t*>(rgba16f);
    part.channels.push_back(ChannelInput{"B", PixelType::Half, bytes + 4, 8, row_pitch_bytes, false});
    part.channels.push_back(ChannelInput{"G", PixelType::Half, bytes + 2, 8, row_pitch_bytes, false});
    part.channels.push_back(ChannelInput{"R", PixelType::Half, bytes + 0, 8, row_pitch_bytes, false});
    if (include_alpha) {
        part.channels.push_back(ChannelInput{"A", PixelType::Half, bytes + 6, 8, row_pitch_bytes, false});
    }
    return write_exr_file(utf8_path, {part}, error_out);
}

struct TiledExrWriter::Impl {
    ErrorCapture cap;
    exr_context_t ctx = nullptr;
    std::string final_path;
    std::string temp_path;
    int part_index = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t tile_w = 0;
    std::uint32_t tile_h = 0;
    std::uint32_t tiles_x = 0;
    std::uint32_t tiles_y = 0;
    exr_encode_pipeline_t pipe = EXR_ENCODE_PIPELINE_INITIALIZER;
    bool pipe_init = false;
    bool routines_chosen = false;
    bool failed = false;

    void cleanup() noexcept {
        if (pipe_init && ctx) {
            exr_encoding_destroy(ctx, &pipe);
            pipe_init = false;
            routines_chosen = false;
        }
        if (ctx) {
            exr_finish(&ctx);
            ctx = nullptr;
        }
        if (failed && !temp_path.empty()) {
            remove_utf8_quiet(temp_path);
        }
        temp_path.clear();
        final_path.clear();
    }

    ~Impl() {
        if (ctx || !temp_path.empty()) {
            failed = true;
            cleanup();
        }
    }
};

TiledExrWriter::TiledExrWriter() : impl_(std::make_unique<Impl>()) {}
TiledExrWriter::~TiledExrWriter() = default;

bool TiledExrWriter::open(const std::string& utf8_path,
                          std::uint32_t width,
                          std::uint32_t height,
                          std::uint32_t tile_width,
                          std::uint32_t tile_height,
                          Compression compression,
                          const std::vector<TileChannelDesc>& channels,
                          const std::vector<std::pair<std::string, std::string>>& string_attrs,
                          const std::vector<std::pair<std::string, float>>& float_attrs,
                          bool write_rec709_chromaticities,
                          std::string* error_out) {
    abort();
    if (utf8_path.empty() || width == 0 || height == 0 || tile_width == 0 || tile_height == 0 ||
        channels.empty()) {
        if (error_out) *error_out = "Invalid tiled EXR dimensions or channels";
        return false;
    }

    impl_->cap.message.clear();
    impl_->failed = false;
    impl_->final_path = utf8_path;
    impl_->temp_path = unique_temp_path(utf8_path);
    remove_utf8_quiet(impl_->temp_path);

    exr_context_initializer_t init = EXR_DEFAULT_CONTEXT_INITIALIZER;
    init.error_handler_fn = &exr_error_callback;
    init.user_data = &impl_->cap;

    exr_result_t rc = exr_start_write(
        &impl_->ctx, impl_->temp_path.c_str(), EXR_WRITE_FILE_DIRECTLY, &init);
    if (rc != EXR_ERR_SUCCESS) {
        set_error(error_out, impl_->cap, "exr_start_write", rc);
        remove_utf8_quiet(impl_->temp_path);
        impl_->temp_path.clear();
        impl_->final_path.clear();
        return false;
    }

    rc = exr_add_part(impl_->ctx, "tiled", EXR_STORAGE_TILED, &impl_->part_index);
    if (rc != EXR_ERR_SUCCESS) {
        set_error(error_out, impl_->cap, "exr_add_part", rc);
        abort();
        return false;
    }
    rc = exr_initialize_required_attr_simple(
        impl_->ctx, impl_->part_index, static_cast<int32_t>(width), static_cast<int32_t>(height),
        to_exr_compression(compression));
    if (rc != EXR_ERR_SUCCESS) {
        set_error(error_out, impl_->cap, "exr_initialize_required_attr_simple", rc);
        abort();
        return false;
    }
    rc = exr_set_tile_descriptor(
        impl_->ctx, impl_->part_index, tile_width, tile_height,
        EXR_TILE_ONE_LEVEL, EXR_TILE_ROUND_DOWN);
    if (rc != EXR_ERR_SUCCESS) {
        set_error(error_out, impl_->cap, "exr_set_tile_descriptor", rc);
        abort();
        return false;
    }
    rc = exr_set_lineorder(impl_->ctx, impl_->part_index, EXR_LINEORDER_RANDOM_Y);
    if (rc != EXR_ERR_SUCCESS) {
        set_error(error_out, impl_->cap, "exr_set_lineorder", rc);
        abort();
        return false;
    }
    for (const auto& ch : channels) {
        rc = exr_add_channel(
            impl_->ctx, impl_->part_index, ch.name.c_str(), to_exr_pixel_type(ch.type),
            ch.perceptual_linear ? EXR_PERCEPTUALLY_LINEAR : EXR_PERCEPTUALLY_LOGARITHMIC,
            1, 1);
        if (rc != EXR_ERR_SUCCESS) {
            set_error(error_out, impl_->cap, "exr_add_channel", rc);
            abort();
            return false;
        }
    }
    if (!apply_common_part_attrs(impl_->ctx, impl_->part_index, string_attrs, float_attrs, {},
                                 write_rec709_chromaticities, impl_->cap, error_out)) {
        abort();
        return false;
    }

    rc = exr_write_header(impl_->ctx);
    if (rc != EXR_ERR_SUCCESS) {
        set_error(error_out, impl_->cap, "exr_write_header", rc);
        abort();
        return false;
    }

    int32_t tx = 0;
    int32_t ty = 0;
    rc = exr_get_tile_counts(impl_->ctx, impl_->part_index, 0, 0, &tx, &ty);
    if (rc != EXR_ERR_SUCCESS || tx <= 0 || ty <= 0) {
        set_error(error_out, impl_->cap, "exr_get_tile_counts", rc);
        abort();
        return false;
    }

    impl_->width = width;
    impl_->height = height;
    impl_->tile_w = tile_width;
    impl_->tile_h = tile_height;
    impl_->tiles_x = static_cast<std::uint32_t>(tx);
    impl_->tiles_y = static_cast<std::uint32_t>(ty);
    return true;
}

bool TiledExrWriter::write_tile(std::uint32_t tile_x,
                                std::uint32_t tile_y,
                                const std::vector<ChannelInput>& tile_channels,
                                std::string* error_out) {
    if (!impl_->ctx || tile_x >= impl_->tiles_x || tile_y >= impl_->tiles_y) {
        if (error_out) *error_out = "TiledExrWriter not open or tile coordinates out of bounds";
        return false;
    }

    std::unordered_map<std::string, const ChannelInput*> by_name;
    by_name.reserve(tile_channels.size());
    for (const auto& ch : tile_channels) {
        by_name.emplace(ch.name, &ch);
    }

    exr_chunk_info_t cinfo{};
    exr_result_t rc = exr_write_tile_chunk_info(
        impl_->ctx, impl_->part_index,
        static_cast<int>(tile_x), static_cast<int>(tile_y), 0, 0, &cinfo);
    if (rc != EXR_ERR_SUCCESS) {
        impl_->failed = true;
        set_error(error_out, impl_->cap, "exr_write_tile_chunk_info", rc);
        return false;
    }

    if (!impl_->pipe_init) {
        rc = exr_encoding_initialize(impl_->ctx, impl_->part_index, &cinfo, &impl_->pipe);
        if (rc != EXR_ERR_SUCCESS) {
            impl_->failed = true;
            set_error(error_out, impl_->cap, "exr_encoding_initialize", rc);
            return false;
        }
        impl_->pipe_init = true;
    } else {
        rc = exr_encoding_update(impl_->ctx, impl_->part_index, &cinfo, &impl_->pipe);
        if (rc != EXR_ERR_SUCCESS) {
            impl_->failed = true;
            set_error(error_out, impl_->cap, "exr_encoding_update", rc);
            return false;
        }
    }

    for (int16_t c = 0; c < impl_->pipe.channel_count; ++c) {
        auto& ch_info = impl_->pipe.channels[c];
        auto it = by_name.find(ch_info.channel_name);
        if (it == by_name.end() || it->second->data == nullptr) {
            impl_->failed = true;
            if (error_out) *error_out = std::string("Missing tile channel data for ") + ch_info.channel_name;
            return false;
        }
        const ChannelInput* src = it->second;
        ch_info.user_bytes_per_element = bytes_per_pixel_type(src->type);
        ch_info.user_data_type = static_cast<uint16_t>(to_exr_pixel_type(src->type));
        ch_info.user_pixel_stride = static_cast<int32_t>(src->x_stride);
        ch_info.user_line_stride = static_cast<int32_t>(src->y_stride);
        ch_info.encode_from_ptr = static_cast<const std::uint8_t*>(src->data);
    }

    if (!impl_->routines_chosen) {
        rc = exr_encoding_choose_default_routines(impl_->ctx, impl_->part_index, &impl_->pipe);
        if (rc != EXR_ERR_SUCCESS) {
            impl_->failed = true;
            set_error(error_out, impl_->cap, "exr_encoding_choose_default_routines", rc);
            return false;
        }
        impl_->routines_chosen = true;
    }

    rc = exr_encoding_run(impl_->ctx, impl_->part_index, &impl_->pipe);
    if (rc != EXR_ERR_SUCCESS) {
        impl_->failed = true;
        set_error(error_out, impl_->cap, "exr_encoding_run", rc);
        return false;
    }
    return true;
}

bool TiledExrWriter::finish(std::string* error_out) {
    if (!impl_->ctx) {
        if (error_out) *error_out = "TiledExrWriter not open";
        return false;
    }
    if (impl_->pipe_init) {
        exr_encoding_destroy(impl_->ctx, &impl_->pipe);
        impl_->pipe_init = false;
        impl_->routines_chosen = false;
    }
    exr_result_t rc = exr_finish(&impl_->ctx);
    impl_->ctx = nullptr;
    const std::string tmp = std::move(impl_->temp_path);
    const std::string dst = std::move(impl_->final_path);
    if (impl_->failed || rc != EXR_ERR_SUCCESS) {
        remove_utf8_quiet(tmp);
        if (rc != EXR_ERR_SUCCESS) {
            set_error(error_out, impl_->cap, "exr_finish", rc);
        } else if (error_out && error_out->empty()) {
            *error_out = impl_->cap.message.empty()
                             ? "Earlier tiled EXR write failed; output discarded"
                             : impl_->cap.message;
        }
        return false;
    }
    return atomic_replace_utf8(tmp, dst, error_out);
}

void TiledExrWriter::abort() noexcept {
    if (impl_) {
        impl_->failed = true;
        impl_->cleanup();
    }
}

std::uint32_t TiledExrWriter::tile_count_x() const noexcept {
    return impl_ ? impl_->tiles_x : 0;
}

std::uint32_t TiledExrWriter::tile_count_y() const noexcept {
    return impl_ ? impl_->tiles_y : 0;
}

bool query_exr_part_count(const std::string& utf8_path,
                          int& part_count,
                          std::string* error_out) {
    part_count = 0;
    ErrorCapture cap;
    exr_context_initializer_t init = EXR_DEFAULT_CONTEXT_INITIALIZER;
    init.error_handler_fn = &exr_error_callback;
    init.user_data = &cap;

    ExrContextGuard guard;
    exr_result_t rc = exr_start_read(&guard.ctx, utf8_path.c_str(), &init);
    if (rc != EXR_ERR_SUCCESS) {
        set_error(error_out, cap, "exr_start_read", rc);
        return false;
    }
    rc = exr_get_count(guard.ctx, &part_count);
    if (rc != EXR_ERR_SUCCESS) {
        set_error(error_out, cap, "exr_get_count", rc);
        return false;
    }
    return true;
}

bool read_exr_part(const std::string& utf8_path,
                   int part_index,
                   ReadPart& out,
                   std::string* error_out) {
    out = ReadPart{};
    ErrorCapture cap;
    exr_context_initializer_t init = EXR_DEFAULT_CONTEXT_INITIALIZER;
    init.error_handler_fn = &exr_error_callback;
    init.user_data = &cap;

    ExrContextGuard guard;
    exr_result_t rc = exr_start_read(&guard.ctx, utf8_path.c_str(), &init);
    if (rc != EXR_ERR_SUCCESS) {
        set_error(error_out, cap, "exr_start_read", rc);
        return false;
    }

    int count = 0;
    rc = exr_get_count(guard.ctx, &count);
    if (rc != EXR_ERR_SUCCESS || part_index < 0 || part_index >= count) {
        set_error(error_out, cap, "exr_get_count", rc);
        return false;
    }

    const char* name_ptr = nullptr;
    if (exr_get_name(guard.ctx, part_index, &name_ptr) == EXR_ERR_SUCCESS && name_ptr) {
        out.name = name_ptr;
    }

    exr_storage_t storage = EXR_STORAGE_SCANLINE;
    rc = exr_get_storage(guard.ctx, part_index, &storage);
    if (rc != EXR_ERR_SUCCESS) {
        set_error(error_out, cap, "exr_get_storage", rc);
        return false;
    }
    out.tiled = (storage == EXR_STORAGE_TILED);

    exr_compression_t comp = EXR_COMPRESSION_NONE;
    if (exr_get_compression(guard.ctx, part_index, &comp) == EXR_ERR_SUCCESS) {
        out.compression = from_exr_compression(comp);
    }

    exr_attr_box2i_t dw{};
    rc = exr_get_data_window(guard.ctx, part_index, &dw);
    if (rc != EXR_ERR_SUCCESS || dw.max.x < dw.min.x || dw.max.y < dw.min.y) {
        set_error(error_out, cap, "exr_get_data_window", rc);
        return false;
    }
    out.width = static_cast<std::uint32_t>(dw.max.x - dw.min.x + 1);
    out.height = static_cast<std::uint32_t>(dw.max.y - dw.min.y + 1);

    exr_attr_chromaticities_t chroma{};
    if (exr_attr_get_chromaticities(guard.ctx, part_index, "chromaticities", &chroma) == EXR_ERR_SUCCESS) {
        out.has_chromaticities = true;
        out.chromaticities = Chromaticities{
            chroma.red_x, chroma.red_y, chroma.green_x, chroma.green_y,
            chroma.blue_x, chroma.blue_y, chroma.white_x, chroma.white_y,
        };
    }

    int32_t attr_count = 0;
    if (exr_get_attribute_count(guard.ctx, part_index, &attr_count) == EXR_ERR_SUCCESS) {
        for (int32_t ai = 0; ai < attr_count; ++ai) {
            const exr_attribute_t* attr = nullptr;
            if (exr_get_attribute_by_index(
                    guard.ctx, part_index, EXR_ATTR_LIST_FILE_ORDER, ai, &attr) != EXR_ERR_SUCCESS ||
                !attr) {
                continue;
            }
            if (attr->type == EXR_ATTR_STRING && attr->string && attr->string->str) {
                out.string_attrs.emplace_back(
                    attr->name, std::string(attr->string->str, static_cast<std::size_t>(attr->string->length)));
            } else if (attr->type == EXR_ATTR_FLOAT) {
                out.float_attrs.emplace_back(attr->name, attr->f);
            } else if (attr->type == EXR_ATTR_DOUBLE) {
                out.double_attrs.emplace_back(attr->name, attr->d);
            }
        }
    }

    const exr_attr_chlist_t* chlist = nullptr;
    rc = exr_get_channels(guard.ctx, part_index, &chlist);
    if (rc != EXR_ERR_SUCCESS || !chlist || chlist->num_channels <= 0) {
        set_error(error_out, cap, "exr_get_channels", rc);
        return false;
    }

    const std::size_t npix = static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height);
    out.channels.resize(static_cast<std::size_t>(chlist->num_channels));
    std::unordered_map<std::string, std::size_t> name_to_idx;
    for (int i = 0; i < chlist->num_channels; ++i) {
        auto& dst = out.channels[static_cast<std::size_t>(i)];
        dst.name = std::string(chlist->entries[i].name.str,
                               static_cast<std::size_t>(chlist->entries[i].name.length));
        dst.type = from_exr_pixel_type(chlist->entries[i].pixel_type);
        if (dst.type == PixelType::Half) {
            dst.half_pixels.resize(npix);
        } else if (dst.type == PixelType::Float) {
            dst.float_pixels.resize(npix);
        } else {
            dst.uint_pixels.resize(npix);
        }
        name_to_idx.emplace(dst.name, static_cast<std::size_t>(i));
    }

    auto bind_chunk_outputs = [&](exr_decode_pipeline_t& pipe, std::uint32_t x0, std::uint32_t y0) {
        for (int16_t c = 0; c < pipe.channel_count; ++c) {
            auto& ch_info = pipe.channels[c];
            auto it = name_to_idx.find(ch_info.channel_name);
            if (it == name_to_idx.end()) {
                ch_info.decode_to_ptr = nullptr;
                continue;
            }
            auto& dst = out.channels[it->second];
            const std::size_t bpp = static_cast<std::size_t>(bytes_per_pixel_type(dst.type));
            const std::size_t row_bytes = static_cast<std::size_t>(out.width) * bpp;
            std::uint8_t* base = nullptr;
            if (dst.type == PixelType::Half) {
                base = reinterpret_cast<std::uint8_t*>(dst.half_pixels.data());
            } else if (dst.type == PixelType::Float) {
                base = reinterpret_cast<std::uint8_t*>(dst.float_pixels.data());
            } else {
                base = reinterpret_cast<std::uint8_t*>(dst.uint_pixels.data());
            }
            ch_info.user_bytes_per_element = static_cast<int16_t>(bpp);
            ch_info.user_data_type = static_cast<uint16_t>(to_exr_pixel_type(dst.type));
            ch_info.user_pixel_stride = static_cast<int32_t>(bpp);
            ch_info.user_line_stride = static_cast<int32_t>(row_bytes);
            ch_info.decode_to_ptr = base + static_cast<std::size_t>(y0) * row_bytes +
                                    static_cast<std::size_t>(x0) * bpp;
        }
    };

    ExrDecodeGuard dec;
    dec.ctx = guard.ctx;

    if (out.tiled) {
        uint32_t tile_w = 0, tile_h = 0;
        exr_tile_level_mode_t lmode = EXR_TILE_ONE_LEVEL;
        exr_tile_round_mode_t rmode = EXR_TILE_ROUND_DOWN;
        rc = exr_get_tile_descriptor(guard.ctx, part_index, &tile_w, &tile_h, &lmode, &rmode);
        if (rc != EXR_ERR_SUCCESS || tile_w == 0 || tile_h == 0) {
            set_error(error_out, cap, "exr_get_tile_descriptor", rc);
            return false;
        }
        int32_t tiles_x = 0, tiles_y = 0;
        rc = exr_get_tile_counts(guard.ctx, part_index, 0, 0, &tiles_x, &tiles_y);
        if (rc != EXR_ERR_SUCCESS) {
            set_error(error_out, cap, "exr_get_tile_counts", rc);
            return false;
        }
        bool chose = false;
        for (int32_t ty = 0; ty < tiles_y; ++ty) {
            for (int32_t tx = 0; tx < tiles_x; ++tx) {
                exr_chunk_info_t cinfo{};
                rc = exr_read_tile_chunk_info(guard.ctx, part_index, tx, ty, 0, 0, &cinfo);
                if (rc != EXR_ERR_SUCCESS) {
                    set_error(error_out, cap, "exr_read_tile_chunk_info", rc);
                    return false;
                }
                if (!dec.initialized) {
                    rc = exr_decoding_initialize(guard.ctx, part_index, &cinfo, &dec.pipe);
                    if (rc != EXR_ERR_SUCCESS) {
                        set_error(error_out, cap, "exr_decoding_initialize", rc);
                        return false;
                    }
                    dec.initialized = true;
                } else {
                    rc = exr_decoding_update(guard.ctx, part_index, &cinfo, &dec.pipe);
                    if (rc != EXR_ERR_SUCCESS) {
                        set_error(error_out, cap, "exr_decoding_update", rc);
                        return false;
                    }
                }
                bind_chunk_outputs(dec.pipe,
                                   static_cast<std::uint32_t>(tx) * tile_w,
                                   static_cast<std::uint32_t>(ty) * tile_h);
                if (!chose) {
                    rc = exr_decoding_choose_default_routines(guard.ctx, part_index, &dec.pipe);
                    if (rc != EXR_ERR_SUCCESS) {
                        set_error(error_out, cap, "exr_decoding_choose_default_routines", rc);
                        return false;
                    }
                    chose = true;
                }
                rc = exr_decoding_run(guard.ctx, part_index, &dec.pipe);
                if (rc != EXR_ERR_SUCCESS) {
                    set_error(error_out, cap, "exr_decoding_run", rc);
                    return false;
                }
            }
        }
    } else {
        int32_t lines_per_chunk = 1;
        rc = exr_get_scanlines_per_chunk(guard.ctx, part_index, &lines_per_chunk);
        if (rc != EXR_ERR_SUCCESS || lines_per_chunk <= 0) {
            set_error(error_out, cap, "exr_get_scanlines_per_chunk", rc);
            return false;
        }
        bool chose = false;
        for (int32_t y = dw.min.y; y <= dw.max.y; y += lines_per_chunk) {
            exr_chunk_info_t cinfo{};
            rc = exr_read_scanline_chunk_info(guard.ctx, part_index, y, &cinfo);
            if (rc != EXR_ERR_SUCCESS) {
                set_error(error_out, cap, "exr_read_scanline_chunk_info", rc);
                return false;
            }
            if (!dec.initialized) {
                rc = exr_decoding_initialize(guard.ctx, part_index, &cinfo, &dec.pipe);
                if (rc != EXR_ERR_SUCCESS) {
                    set_error(error_out, cap, "exr_decoding_initialize", rc);
                    return false;
                }
                dec.initialized = true;
            } else {
                rc = exr_decoding_update(guard.ctx, part_index, &cinfo, &dec.pipe);
                if (rc != EXR_ERR_SUCCESS) {
                    set_error(error_out, cap, "exr_decoding_update", rc);
                    return false;
                }
            }
            bind_chunk_outputs(dec.pipe, 0u, static_cast<std::uint32_t>(y - dw.min.y));
            if (!chose) {
                rc = exr_decoding_choose_default_routines(guard.ctx, part_index, &dec.pipe);
                if (rc != EXR_ERR_SUCCESS) {
                    set_error(error_out, cap, "exr_decoding_choose_default_routines", rc);
                    return false;
                }
                chose = true;
            }
            rc = exr_decoding_run(guard.ctx, part_index, &dec.pipe);
            if (rc != EXR_ERR_SUCCESS) {
                set_error(error_out, cap, "exr_decoding_run", rc);
                return false;
            }
        }
    }

    return true;
}

std::uint16_t float_to_half(float value) noexcept {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const std::uint32_t exp = (bits >> 23) & 0xFFu;
    const std::uint32_t mant = bits & 0x7FFFFFu;
    if (exp == 0xFFu) {
        if (mant == 0) return static_cast<std::uint16_t>(sign | 0x7C00u);
        return static_cast<std::uint16_t>(sign | 0x7C00u | (mant >> 13) | 1u);
    }
    const int new_exp = static_cast<int>(exp) - 127 + 15;
    if (new_exp >= 31) {
        return static_cast<std::uint16_t>(sign | 0x7C00u);
    }
    if (new_exp <= 0) {
        if (new_exp < -10) return static_cast<std::uint16_t>(sign);
        const std::uint32_t full_mant = mant | 0x800000u;
        const int shift = 14 - new_exp;
        std::uint32_t rounded = full_mant >> shift;
        const std::uint32_t rem = full_mant & ((1u << shift) - 1u);
        const std::uint32_t half = 1u << (shift - 1);
        if (rem > half || (rem == half && (rounded & 1u))) {
            ++rounded;
        }
        return static_cast<std::uint16_t>(sign | rounded);
    }
    std::uint32_t half_mant = mant >> 13;
    const std::uint32_t rem = mant & 0x1FFFu;
    if (rem > 0x1000u || (rem == 0x1000u && (half_mant & 1u))) {
        ++half_mant;
        if (half_mant == 0x400u) {
            half_mant = 0;
            if (new_exp + 1 >= 31) return static_cast<std::uint16_t>(sign | 0x7C00u);
            return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(new_exp + 1) << 10));
        }
    }
    return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(new_exp) << 10) | half_mant);
}

float half_to_float(std::uint16_t h) noexcept {
    const std::uint32_t sign = static_cast<std::uint32_t>(h & 0x8000u) << 16;
    const std::uint32_t exp = (h >> 10) & 0x1Fu;
    const std::uint32_t mant = h & 0x3FFu;
    std::uint32_t out = 0;
    if (exp == 0) {
        if (mant == 0) {
            out = sign;
        } else {
            std::uint32_t m = mant;
            int e = -14;
            while ((m & 0x400u) == 0) {
                m <<= 1;
                --e;
            }
            m &= 0x3FFu;
            out = sign | (static_cast<std::uint32_t>(e + 127) << 23) | (m << 13);
        }
    } else if (exp == 31) {
        out = sign | 0x7F800000u | (mant << 13);
    } else {
        out = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float f = 0.0f;
    std::memcpy(&f, &out, sizeof(f));
    return f;
}

}  // namespace dolly::exr
