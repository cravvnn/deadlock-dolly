#pragma once
// Shared Source 2 container readers: VPK v1/v2 directories, compiled resource
// (`*_c`) blocks and binary KV3 (legacy VKV3 and KV3 v1..v5; raw, LZ4 or ZSTD).
//
// Adapted from ValveResourceFormat (MIT License, Copyright (c) 2015
// ValveResourceFormat Contributors) and SourceMVM (MIT License,
// Copyright (c) 2021 advancedfx.org, Copyright (c) 2026 Wockstajit (SOURCE:MVM)).
// Used by the map grid baker and the AnimGraph2 clip reader.

#include "dolly_zstd_lz4.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dolly::source2 {

inline std::string to_lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c | 0x20);
    }
    return s;
}

inline uint64_t fnv1a_64(const void* data, size_t size, uint64_t seed = 14695981039346656037ULL) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = seed;
    for (size_t i = 0; i < size; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

struct Cursor {
    const uint8_t* p = nullptr;
    size_t n = 0;
    size_t at = 0;

    void need(size_t k) const {
        if (k > n || at > n - k)
            throw std::runtime_error("truncated binary data");
    }

    template <class T> T get() {
        need(sizeof(T));
        T v{};
        std::memcpy(&v, p + at, sizeof(T));
        at += sizeof(T);
        return v;
    }

    std::string cstr() {
        const size_t start = at;
        while (true) {
            need(1);
            if (p[at++] == 0)
                break;
        }
        return std::string(reinterpret_cast<const char*>(p + start), at - start - 1);
    }

    const uint8_t* take(size_t k) {
        need(k);
        const uint8_t* r = p + at;
        at += k;
        return r;
    }
};

// -----------------------------------------------------------------------------
// Zero-dependency VPK v1/v2 Reader

class VpkReader {
public:
    explicit VpkReader(const std::filesystem::path& path) : VpkReader(path, {}) {}

    // Only keep entries whose extension (lowercase, without the dot, e.g.
    // "vnmclip_c") is listed; empty keeps every entry. The tree groups entries by
    // extension, so a filtered open skips the rest without building names.
    VpkReader(const std::filesystem::path& path, const std::vector<std::string>& extensions)
        : path_(path) {
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in)
            throw std::runtime_error("cannot open VPK: " + path.string());
        const auto end_pos = in.tellg();
        if (end_pos < 12)
            throw std::runtime_error("truncated VPK: " + path.string());
        const uint64_t file_size = static_cast<uint64_t>(end_pos);
        in.seekg(0);

        uint32_t hdr[7] = {};
        in.read(reinterpret_cast<char*>(hdr), 12);
        if (!in || hdr[0] != 0x55AA1234u)
            throw std::runtime_error("invalid VPK magic: " + path.string());
        const uint32_t version = hdr[1];
        const uint32_t tree_size = hdr[2];
        size_t header_size = 12;
        if (version == 2) {
            in.read(reinterpret_cast<char*>(hdr + 3), 16);
            if (!in)
                throw std::runtime_error("truncated VPK v2 header");
            header_size = 28;
        } else if (version != 1) {
            throw std::runtime_error("unsupported VPK version");
        }
        if (tree_size > file_size - header_size)
            throw std::runtime_error("VPK tree exceeds file size");

        std::vector<uint8_t> tree(tree_size);
        in.read(reinterpret_cast<char*>(tree.data()), static_cast<std::streamsize>(tree_size));
        if (!in)
            throw std::runtime_error("truncated VPK tree");

        data_start_ = header_size + tree_size;
        Cursor c{tree.data(), tree.size(), 0};
        while (true) {
            const std::string ext = c.cstr();
            if (ext.empty())
                break;
            const bool keep = extensions.empty() ||
                              std::find(extensions.begin(), extensions.end(), to_lower(ext)) !=
                                  extensions.end();
            while (true) {
                const std::string dir = c.cstr();
                if (dir.empty())
                    break;
                while (true) {
                    const std::string name = c.cstr();
                    if (name.empty())
                        break;
                    Entry e{};
                    e.crc = c.get<uint32_t>();
                    e.preload_bytes = c.get<uint16_t>();
                    e.archive = c.get<uint16_t>();
                    e.offset = c.get<uint32_t>();
                    e.length = c.get<uint32_t>();
                    if (c.get<uint16_t>() != 0xFFFFu)
                        throw std::runtime_error("bad VPK entry terminator");
                    e.preload_offset = header_size + c.at;
                    c.take(e.preload_bytes);
                    if (!keep)
                        continue;

                    std::string full;
                    if (dir != " ")
                        full = dir + "/";
                    full += name;
                    if (ext != " ")
                        full += "." + ext;
                    entries_.emplace(to_lower(full), e);
                }
            }
        }
    }

    bool read(const std::string& rel_path, std::vector<uint8_t>& out) const {
        const auto it = entries_.find(to_lower(rel_path));
        if (it == entries_.end())
            return false;
        const Entry& e = it->second;
        out.resize(static_cast<size_t>(e.preload_bytes) + static_cast<size_t>(e.length));
        if (e.preload_bytes > 0) {
            if (!read_range(path_, e.preload_offset, e.preload_bytes, out.data()))
                throw std::runtime_error("failed reading VPK preload: " + rel_path);
        }
        if (e.length > 0) {
            const auto archive_file = (e.archive == 0x7FFFu) ? path_ : archive_path(e.archive);
            const uint64_t off =
                (e.archive == 0x7FFFu) ? (data_start_ + e.offset) : static_cast<uint64_t>(e.offset);
            if (!read_range(archive_file, off, e.length, out.data() + e.preload_bytes))
                throw std::runtime_error("failed reading VPK entry: " + rel_path);
        }
        return true;
    }

    // `size` bytes at `offset` within an entry (clamped to its end); false when
    // the entry is missing or the offset lies past it.
    bool read_part(const std::string& rel_path, uint64_t offset, uint64_t size,
                   std::vector<uint8_t>& out) const {
        const auto it = entries_.find(to_lower(rel_path));
        if (it == entries_.end())
            return false;
        const Entry& e = it->second;
        const uint64_t total = uint64_t(e.preload_bytes) + e.length;
        if (offset > total)
            return false;
        size = std::min<uint64_t>(size, total - offset);
        out.resize(static_cast<size_t>(size));
        uint64_t done = 0;
        if (offset < e.preload_bytes && size > 0) {
            const uint64_t n = std::min<uint64_t>(size, e.preload_bytes - offset);
            if (!read_range(path_, e.preload_offset + offset, n, out.data()))
                return false;
            done = n;
        }
        if (done < size) {
            const uint64_t at = offset + done - e.preload_bytes;
            const auto archive_file = (e.archive == 0x7FFFu) ? path_ : archive_path(e.archive);
            const uint64_t off = ((e.archive == 0x7FFFu) ? data_start_ + e.offset
                                                         : static_cast<uint64_t>(e.offset)) +
                                 at;
            if (!read_range(archive_file, off, size - done, out.data() + done))
                return false;
        }
        return true;
    }

    // Where an entry's bytes live, for readers that keep archives open.
    struct Location {
        std::filesystem::path preload_file;
        uint64_t preload_offset = 0;
        uint32_t preload_bytes = 0;
        uint16_t archive = 0;
        uint64_t offset = 0;  // absolute, within `archive_file(archive)`
        uint32_t length = 0;
    };

    bool locate(const std::string& rel_path, Location& out) const {
        const auto it = entries_.find(to_lower(rel_path));
        if (it == entries_.end())
            return false;
        const Entry& e = it->second;
        out.preload_file = path_;
        out.preload_offset = e.preload_offset;
        out.preload_bytes = e.preload_bytes;
        out.archive = e.archive;
        out.offset = (e.archive == 0x7FFFu) ? data_start_ + e.offset : uint64_t(e.offset);
        out.length = e.length;
        return true;
    }

    std::filesystem::path archive_file(uint16_t archive) const {
        return archive == 0x7FFFu ? path_ : archive_path(archive);
    }

    struct Info {
        uint32_t crc = 0;
        uint32_t size = 0;  // preload plus archive bytes
    };

    bool info(const std::string& rel_path, Info& out) const {
        const auto it = entries_.find(to_lower(rel_path));
        if (it == entries_.end())
            return false;
        out.crc = it->second.crc;
        out.size = uint32_t(it->second.preload_bytes) + it->second.length;
        return true;
    }

    std::size_t size() const noexcept { return entries_.size(); }

    // Calls fn(lower_path, info) for every kept entry, in no particular order.
    template <class Fn> void for_each(Fn&& fn) const {
        for (const auto& [k, v] : entries_)
            fn(k, Info{v.crc, uint32_t(v.preload_bytes) + v.length});
    }

    std::string find_first_matching(const std::string& suffix_lower) const {
        std::string best;
        for (const auto& [k, v] : entries_) {
            if (k.size() >= suffix_lower.size() &&
                k.compare(k.size() - suffix_lower.size(), suffix_lower.size(), suffix_lower) == 0) {
                if (best.empty() || k < best)
                    best = k;
            }
        }
        return best;
    }

private:
    struct Entry {
        uint32_t crc = 0;
        uint16_t preload_bytes = 0;
        uint16_t archive = 0;
        uint32_t offset = 0;
        uint32_t length = 0;
        uint64_t preload_offset = 0;
    };

    static bool read_range(const std::filesystem::path& file, uint64_t offset, uint64_t size,
                           uint8_t* dst) {
        std::ifstream in(file, std::ios::binary);
        if (!in)
            return false;
        in.seekg(static_cast<std::streamoff>(offset));
        in.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(size));
        return static_cast<bool>(in) && static_cast<uint64_t>(in.gcount()) == size;
    }

    std::filesystem::path archive_path(uint16_t idx) const {
        std::string stem = path_.stem().string();
        if (stem.size() > 4 && stem.compare(stem.size() - 4, 4, "_dir") == 0)
            stem.resize(stem.size() - 4);
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "_%03u.vpk", static_cast<unsigned>(idx));
        return path_.parent_path() / (stem + buf);
    }

    std::filesystem::path path_;
    uint64_t data_start_ = 0;
    std::unordered_map<std::string, Entry> entries_;
};

// Reads VPK entries through archive files kept open between reads (one
// instance per thread): batch scans skip a file open per entry.
class VpkStreams {
public:
    explicit VpkStreams(const VpkReader& vpk) : vpk_(vpk) {}

    bool read(const std::string& rel_path, std::vector<uint8_t>& out) {
        VpkReader::Location at;
        if (!vpk_.locate(rel_path, at))
            return false;
        out.resize(size_t(at.preload_bytes) + at.length);
        if (at.preload_bytes &&
            !read_at(0x7FFEu, at.preload_file, at.preload_offset, at.preload_bytes, out.data()))
            return false;
        return !at.length || read_at(at.archive, vpk_.archive_file(at.archive), at.offset,
                                     at.length, out.data() + at.preload_bytes);
    }

    // `size` bytes at `offset` within an entry, clamped to its end.
    bool read_part(const std::string& rel_path, uint64_t offset, uint64_t size,
                   std::vector<uint8_t>& out) {
        VpkReader::Location at;
        if (!vpk_.locate(rel_path, at))
            return false;
        const uint64_t total = uint64_t(at.preload_bytes) + at.length;
        if (offset > total)
            return false;
        size = std::min<uint64_t>(size, total - offset);
        out.resize(size_t(size));
        uint64_t done = 0;
        if (offset < at.preload_bytes && size) {
            done = std::min<uint64_t>(size, at.preload_bytes - offset);
            if (!read_at(0x7FFEu, at.preload_file, at.preload_offset + offset, done, out.data()))
                return false;
        }
        return done == size ||
               read_at(at.archive, vpk_.archive_file(at.archive),
                       at.offset + (offset + done - at.preload_bytes), size - done,
                       out.data() + done);
    }

private:
    bool read_at(uint16_t key, const std::filesystem::path& file, uint64_t offset,
                 uint64_t size, uint8_t* dst) {
        auto& stream = streams_[key];
        if (!stream.is_open()) {
            stream.open(file, std::ios::binary);
            if (!stream)
                return false;
        }
        stream.clear();
        stream.seekg(static_cast<std::streamoff>(offset));
        stream.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(size));
        return static_cast<bool>(stream) && static_cast<uint64_t>(stream.gcount()) == size;
    }

    const VpkReader& vpk_;
    std::unordered_map<uint16_t, std::ifstream> streams_;
};

// -----------------------------------------------------------------------------
// Zero-copy Binary KV3 Decoder (VKV3 legacy + KV3 v1..v5, Raw / LZ4 / ZSTD)

struct Kv3 {
    enum class Type : uint8_t { Null, Bool, Int, UInt, Double, String, Blob, Array, Object };
    Type type = Type::Null;
    uint8_t flag = 0;
    bool b = false;
    int64_t i = 0;
    uint64_t u = 0;
    double d = 0.0;
    std::string s;
    uint32_t blob_offset = 0;
    uint32_t blob_length = 0;
    std::vector<Kv3> arr;
    std::vector<std::pair<std::string, Kv3>> obj;

    static const Kv3& null_value() noexcept {
        static const Kv3 kNull;
        return kNull;
    }

    const Kv3* find(std::string_view key) const noexcept {
        if (type != Type::Object)
            return nullptr;
        for (const auto& [k, v] : obj) {
            if (k == key)
                return &v;
        }
        return nullptr;
    }

    const Kv3* find(const char* key) const noexcept {
        return key ? find(std::string_view(key)) : nullptr;
    }

    const Kv3& operator[](const char* key) const noexcept {
        const Kv3* p = find(key);
        return p ? *p : null_value();
    }

    bool is_null() const noexcept { return type == Type::Null; }

    double number(double fallback = 0.0) const noexcept {
        switch (type) {
        case Type::Bool:
            return b ? 1.0 : 0.0;
        case Type::Int:
            return static_cast<double>(i);
        case Type::UInt:
            return static_cast<double>(u);
        case Type::Double:
            return d;
        default:
            return fallback;
        }
    }

    int64_t integer(int64_t fallback = 0) const noexcept {
        switch (type) {
        case Type::Bool:
            return b ? 1 : 0;
        case Type::Int:
            return i;
        case Type::UInt:
            return static_cast<int64_t>(u);
        case Type::Double:
            return static_cast<int64_t>(d);
        default:
            return fallback;
        }
    }

    const std::string& str() const noexcept {
        static const std::string kEmpty;
        return type == Type::String ? s : kEmpty;
    }

    const Kv3& at(size_t idx) const noexcept {
        return (type == Type::Array && idx < arr.size()) ? arr[idx] : null_value();
    }
};

struct Kv3Doc {
    Kv3 root;
    std::vector<uint8_t> blobs_storage;

    const uint8_t* blob_ptr(const Kv3& v) const noexcept {
        if (v.type != Kv3::Type::Blob || v.blob_length == 0)
            return nullptr;
        if (static_cast<size_t>(v.blob_offset) + static_cast<size_t>(v.blob_length) >
            blobs_storage.size())
            return nullptr;
        return blobs_storage.data() + v.blob_offset;
    }
};

namespace kv3_detail {

enum NodeType : uint8_t {
    KV_NULL = 1,
    KV_BOOLEAN = 2,
    KV_INT64 = 3,
    KV_UINT64 = 4,
    KV_DOUBLE = 5,
    KV_STRING = 6,
    KV_BLOB = 7,
    KV_ARRAY = 8,
    KV_OBJECT = 9,
    KV_ARRAY_TYPED = 10,
    KV_INT32 = 11,
    KV_UINT32 = 12,
    KV_TRUE = 13,
    KV_FALSE = 14,
    KV_INT64_ZERO = 15,
    KV_INT64_ONE = 16,
    KV_DOUBLE_ZERO = 17,
    KV_DOUBLE_ONE = 18,
    KV_FLOAT = 19,
    KV_INT16 = 20,
    KV_UINT16 = 21,
    KV_INT8 = 22,
    KV_UINT8 = 23,
    KV_ARRAY_BYTE_LENGTH = 24,
    KV_ARRAY_AUX = 25,
    KV_UINT32_ZERO = 26,
    KV_UINT32_ONE = 27,
};

struct Span {
    const uint8_t* p = nullptr;
    size_t n = 0;

    template <class T> T pop() {
        if (n < sizeof(T))
            throw std::runtime_error("KV3 buffer underrun");
        T v{};
        std::memcpy(&v, p, sizeof(T));
        p += sizeof(T);
        n -= sizeof(T);
        return v;
    }

    Span slice(size_t from, size_t to) const {
        if (from > to || to > n)
            throw std::runtime_error("KV3 slice out of range");
        return Span{p + from, to - from};
    }
};

struct Buffers {
    Span b1, b2, b4, b8;
};

struct Context {
    static constexpr int kMaxDepth = 64;
    int version = 0;
    int depth = 0;
    uint32_t node_count = 0;
    uint32_t max_nodes = 0;  // 0 = unlimited
    Span types, object_lengths, blob_lengths;
    const uint8_t* blobs_base = nullptr;
    size_t blobs_size = 0;
    size_t blobs_cursor = 0;
    std::vector<uint8_t>* doc_blobs = nullptr;
    std::vector<std::string> strings;
    Buffers buffer, aux;
    const std::vector<std::string>* skip = nullptr;  // member names consumed, not built
    const char* only_top_key = nullptr;              // when set, skip all other depth-1 keys
};

struct DepthGuard {
    Context& ctx;
    explicit DepthGuard(Context& c) : ctx(c) {
        if (++ctx.depth > Context::kMaxDepth)
            throw std::runtime_error("KV3 nesting limit exceeded");
        if (ctx.max_nodes && ++ctx.node_count > ctx.max_nodes)
            throw std::runtime_error("KV3 node limit exceeded");
    }
    ~DepthGuard() { --ctx.depth; }
};

inline void align_up(size_t& offset, size_t alignment) noexcept {
    offset = (offset + alignment - 1) & ~(alignment - 1);
}

inline std::string read_string(const Context& ctx, int32_t id) {
    return (id >= 0 && static_cast<size_t>(id) < ctx.strings.size())
               ? ctx.strings[static_cast<size_t>(id)]
               : std::string();
}

inline uint8_t normalize_flag(uint8_t raw, int version) {
    if (version >= 3) {
        if (raw > 6)
            throw std::runtime_error("unexpected KV3 flag");
        return raw;
    }
    if (raw & 4)
        raw ^= 4;
    switch (raw) {
    case 0:
        return 0;
    case 1:
        return 1;
    case 2:
        return 2;
    case 8:
        return 3;
    case 16:
        return 4;
    case 32:
        return 5;
    default:
        throw std::runtime_error("unexpected legacy KV3 flag");
    }
}

inline std::pair<uint8_t, uint8_t> read_type(Context& ctx) {
    uint8_t type = ctx.types.pop<uint8_t>();
    uint8_t flag = 0;
    if (ctx.version >= 3) {
        if (type & 0x80)
            flag = normalize_flag(ctx.types.pop<uint8_t>(), ctx.version);
        if (type & 0x40)
            ctx.types.pop<uint8_t>();
        type &= 0x3F;
    } else if (type & 0x80) {
        type &= 0x7F;
        flag = normalize_flag(ctx.types.pop<uint8_t>(), ctx.version);
    }
    return {type, flag};
}

inline Kv3 read_value(Context& ctx, uint8_t type, uint8_t flag);

inline void add_member(Kv3& parent, std::string name, Kv3 value) {
    for (auto& [k, v] : parent.obj) {
        if (k == name) {
            v = std::move(value);
            return;
        }
    }
    parent.obj.emplace_back(std::move(name), std::move(value));
}

// Consumes a value exactly as read_value would, building nothing.
inline void skip_value(Context& ctx, uint8_t type) {
    DepthGuard depth_guard(ctx);
    Buffers& buf = ctx.buffer;
    switch (type) {
    case KV_NULL:
    case KV_TRUE:
    case KV_FALSE:
    case KV_INT64_ZERO:
    case KV_INT64_ONE:
    case KV_DOUBLE_ZERO:
    case KV_DOUBLE_ONE:
    case KV_UINT32_ZERO:
    case KV_UINT32_ONE:
        break;
    case KV_BOOLEAN:
    case KV_INT8:
    case KV_UINT8:
        buf.b1.pop<uint8_t>();
        break;
    case KV_INT16:
    case KV_UINT16:
        buf.b2.pop<uint16_t>();
        break;
    case KV_INT32:
    case KV_UINT32:
    case KV_FLOAT:
    case KV_STRING:
        buf.b4.pop<int32_t>();
        break;
    case KV_INT64:
    case KV_UINT64:
    case KV_DOUBLE:
        buf.b8.pop<int64_t>();
        break;
    case KV_BLOB:
        if (ctx.version < 2) {
            const int32_t len = buf.b4.pop<int32_t>();
            if (len < 0 || static_cast<size_t>(len) > buf.b1.n)
                throw std::runtime_error("KV3 v1 blob out of range");
            buf.b1 = buf.b1.slice(static_cast<size_t>(len), buf.b1.n);
        } else {
            const int32_t len = ctx.blob_lengths.pop<int32_t>();
            if (len < 0 || static_cast<size_t>(len) > ctx.blobs_size - ctx.blobs_cursor)
                throw std::runtime_error("KV3 blob out of range");
            ctx.blobs_cursor += static_cast<size_t>(len);
        }
        break;
    case KV_ARRAY: {
        const int32_t len = buf.b4.pop<int32_t>();
        if (len < 0)
            throw std::runtime_error("negative KV3 array length");
        for (int32_t k = 0; k < len; ++k)
            skip_value(ctx, read_type(ctx).first);
        break;
    }
    case KV_ARRAY_TYPED:
    case KV_ARRAY_BYTE_LENGTH: {
        const int32_t len = (type == KV_ARRAY_BYTE_LENGTH)
                                ? static_cast<int32_t>(buf.b1.pop<uint8_t>())
                                : buf.b4.pop<int32_t>();
        if (len < 0)
            throw std::runtime_error("negative KV3 typed array length");
        const uint8_t sub = read_type(ctx).first;
        for (int32_t k = 0; k < len; ++k)
            skip_value(ctx, sub);
        break;
    }
    case KV_ARRAY_AUX: {
        const int32_t len = buf.b1.pop<uint8_t>();
        const uint8_t sub = read_type(ctx).first;
        std::swap(ctx.buffer, ctx.aux);
        for (int32_t k = 0; k < len; ++k)
            skip_value(ctx, sub);
        std::swap(ctx.buffer, ctx.aux);
        break;
    }
    case KV_OBJECT: {
        const int32_t len =
            (ctx.version >= 5) ? ctx.object_lengths.pop<int32_t>() : buf.b4.pop<int32_t>();
        if (len < 0)
            throw std::runtime_error("negative KV3 object length");
        for (int32_t k = 0; k < len; ++k) {
            const uint8_t sub = read_type(ctx).first;
            ctx.buffer.b4.pop<int32_t>();  // member name
            skip_value(ctx, sub);
        }
        break;
    }
    default:
        throw std::runtime_error("unknown KV3 node type " + std::to_string(type));
    }
}

inline void parse_member(Context& ctx, Kv3& parent) {
    const auto [type, flag] = read_type(ctx);
    if (parent.type == Kv3::Type::Array) {
        parent.arr.push_back(read_value(ctx, type, flag));
        return;
    }
    const int32_t id = ctx.buffer.b4.pop<int32_t>();
    std::string name = read_string(ctx, id);
    if ((ctx.depth == 1 && ctx.only_top_key && name != ctx.only_top_key) ||
        (ctx.skip &&
         std::find(ctx.skip->begin(), ctx.skip->end(), name) != ctx.skip->end())) {
        skip_value(ctx, type);
        return;
    }
    add_member(parent, std::move(name), read_value(ctx, type, flag));
}

inline Kv3 read_value(Context& ctx, uint8_t type, uint8_t flag) {
    DepthGuard depth_guard(ctx);
    Kv3 v;
    v.flag = flag;
    Buffers& buf = ctx.buffer;
    switch (type) {
    case KV_NULL:
        v.type = Kv3::Type::Null;
        break;
    case KV_TRUE:
        v.type = Kv3::Type::Bool;
        v.b = true;
        break;
    case KV_FALSE:
        v.type = Kv3::Type::Bool;
        v.b = false;
        break;
    case KV_INT64_ZERO:
        v.type = Kv3::Type::Int;
        v.i = 0;
        break;
    case KV_INT64_ONE:
        v.type = Kv3::Type::Int;
        v.i = 1;
        break;
    case KV_DOUBLE_ZERO:
        v.type = Kv3::Type::Double;
        v.d = 0.0;
        break;
    case KV_DOUBLE_ONE:
        v.type = Kv3::Type::Double;
        v.d = 1.0;
        break;
    case KV_UINT32_ZERO:
        v.type = Kv3::Type::UInt;
        v.u = 0;
        break;
    case KV_UINT32_ONE:
        v.type = Kv3::Type::UInt;
        v.u = 1;
        break;
    case KV_BOOLEAN:
        v.type = Kv3::Type::Bool;
        v.b = buf.b1.pop<uint8_t>() == 1;
        break;
    case KV_INT8:
        v.type = Kv3::Type::Int;
        v.i = buf.b1.pop<int8_t>();
        break;
    case KV_UINT8:
        v.type = Kv3::Type::UInt;
        v.u = buf.b1.pop<uint8_t>();
        break;
    case KV_INT16:
        v.type = Kv3::Type::Int;
        v.i = buf.b2.pop<int16_t>();
        break;
    case KV_UINT16:
        v.type = Kv3::Type::UInt;
        v.u = buf.b2.pop<uint16_t>();
        break;
    case KV_INT32:
        v.type = Kv3::Type::Int;
        v.i = buf.b4.pop<int32_t>();
        break;
    case KV_UINT32:
        v.type = Kv3::Type::UInt;
        v.u = buf.b4.pop<uint32_t>();
        break;
    case KV_FLOAT:
        v.type = Kv3::Type::Double;
        v.d = buf.b4.pop<float>();
        break;
    case KV_INT64:
        v.type = Kv3::Type::Int;
        v.i = buf.b8.pop<int64_t>();
        break;
    case KV_UINT64:
        v.type = Kv3::Type::UInt;
        v.u = buf.b8.pop<uint64_t>();
        break;
    case KV_DOUBLE:
        v.type = Kv3::Type::Double;
        v.d = buf.b8.pop<double>();
        break;
    case KV_STRING:
        v.type = Kv3::Type::String;
        v.s = read_string(ctx, buf.b4.pop<int32_t>());
        break;
    case KV_BLOB: {
        v.type = Kv3::Type::Blob;
        if (ctx.version < 2) {
            const int32_t len = buf.b4.pop<int32_t>();
            if (len < 0 || static_cast<size_t>(len) > buf.b1.n)
                throw std::runtime_error("KV3 v1 blob out of range");
            v.blob_offset = static_cast<uint32_t>(ctx.doc_blobs->size());
            v.blob_length = static_cast<uint32_t>(len);
            ctx.doc_blobs->insert(ctx.doc_blobs->end(), buf.b1.p, buf.b1.p + len);
            buf.b1 = buf.b1.slice(static_cast<size_t>(len), buf.b1.n);
        } else {
            const int32_t len = ctx.blob_lengths.pop<int32_t>();
            if (len < 0 || static_cast<size_t>(len) > ctx.blobs_size - ctx.blobs_cursor)
                throw std::runtime_error("KV3 blob out of range");
            v.blob_offset = static_cast<uint32_t>(ctx.blobs_cursor);
            v.blob_length = static_cast<uint32_t>(len);
            ctx.blobs_cursor += static_cast<size_t>(len);
        }
        break;
    }
    case KV_ARRAY: {
        v.type = Kv3::Type::Array;
        const int32_t len = buf.b4.pop<int32_t>();
        if (len < 0)
            throw std::runtime_error("negative KV3 array length");
        v.arr.reserve(std::min<size_t>(static_cast<size_t>(len), 4096));
        for (int32_t k = 0; k < len; ++k)
            parse_member(ctx, v);
        break;
    }
    case KV_ARRAY_TYPED:
    case KV_ARRAY_BYTE_LENGTH: {
        v.type = Kv3::Type::Array;
        const int32_t len = (type == KV_ARRAY_BYTE_LENGTH)
                                ? static_cast<int32_t>(buf.b1.pop<uint8_t>())
                                : buf.b4.pop<int32_t>();
        if (len < 0)
            throw std::runtime_error("negative KV3 typed array length");
        const auto [sub, sub_flag] = read_type(ctx);
        v.arr.reserve(std::min<size_t>(static_cast<size_t>(len), 4096));
        for (int32_t k = 0; k < len; ++k)
            v.arr.push_back(read_value(ctx, sub, sub_flag));
        break;
    }
    case KV_ARRAY_AUX: {
        v.type = Kv3::Type::Array;
        const int32_t len = buf.b1.pop<uint8_t>();
        const auto [sub, sub_flag] = read_type(ctx);
        std::swap(ctx.buffer, ctx.aux);
        v.arr.reserve(std::min<size_t>(static_cast<size_t>(len), 4096));
        for (int32_t k = 0; k < len; ++k)
            v.arr.push_back(read_value(ctx, sub, sub_flag));
        std::swap(ctx.buffer, ctx.aux);
        break;
    }
    case KV_OBJECT: {
        v.type = Kv3::Type::Object;
        const int32_t len =
            (ctx.version >= 5) ? ctx.object_lengths.pop<int32_t>() : buf.b4.pop<int32_t>();
        if (len < 0)
            throw std::runtime_error("negative KV3 object length");
        v.obj.reserve(std::min<size_t>(static_cast<size_t>(len), 4096));
        for (int32_t k = 0; k < len; ++k)
            parse_member(ctx, v);
        break;
    }
    default:
        throw std::runtime_error("unknown KV3 node type " + std::to_string(type));
    }
    return v;
}

inline std::vector<std::string> read_strings(Span& s, int count) {
    std::vector<std::string> out;
    out.reserve(static_cast<size_t>(count));
    for (int k = 0; k < count; ++k) {
        const auto* end = static_cast<const uint8_t*>(std::memchr(s.p, 0, s.n));
        if (!end)
            throw std::runtime_error("unterminated KV3 string");
        const size_t len = static_cast<size_t>(end - s.p);
        out.emplace_back(reinterpret_cast<const char*>(s.p), len);
        s = s.slice(len + 1, s.n);
    }
    return out;
}

inline void lz4_exact(const uint8_t* src, size_t src_sz, uint8_t* dst, size_t dst_sz) {
    size_t written = 0;
    if (!::dolly::map_grid::detail::lz4_decompress_block(src, src_sz, dst, dst_sz, nullptr, 0, written) ||
        written != dst_sz) {
        throw std::runtime_error("LZ4 decompression failed");
    }
}

inline void zstd_exact(const uint8_t* src, size_t src_sz, uint8_t* dst, size_t dst_sz) {
    std::string err;
    if (!::dolly::map_grid::detail::zstd_decompress_exact(src, src_sz, dst, dst_sz, &err))
        throw std::runtime_error("ZSTD decompression failed: " + err);
}

inline bool is_kv3_magic(const uint8_t* data, size_t size) noexcept {
    if (size < 4)
        return false;
    const uint32_t magic = ::dolly::map_grid::detail::read_u32_le(data);
    return magic == 0x03564B56u ||
           ((magic & 0xFFFFFF00u) == 0x4B563300u && (magic & 0xFFu) >= 1 && (magic & 0xFFu) <= 5);
}

// `load_blobs = false` parses the tree but leaves binary blobs unread (their
// nodes keep offsets and lengths, `blob_ptr` returns nullptr): a fast path for
// metadata scans of resources whose bulk lives in blobs.
// `skip_keys` names object members to consume without building (and without
// keeping): metadata scans skip bulky arrays they do not read.
inline Kv3Doc decode_kv3(const uint8_t* data, size_t size, bool load_blobs = true,
                         const std::vector<std::string>* skip_keys = nullptr,
                         size_t max_decoded_bytes = 256u * 1024u * 1024u,
                         uint32_t max_nodes = 0, const char* only_top_key = nullptr) {
    Kv3Doc doc;
    Cursor c{data, size, 0};
    const uint32_t magic = c.get<uint32_t>();
    const int version = static_cast<int>(magic & 0xFFu);
    if ((magic & 0xFFFFFF00u) != 0x4B563300u || version < 1 || version > 5)
        throw std::runtime_error("unsupported or non-binary KV3 magic");

    Context ctx;
    ctx.skip = skip_keys;
    ctx.only_top_key = only_top_key;
    ctx.max_nodes = max_nodes;
    ctx.version = version;
    ctx.doc_blobs = &doc.blobs_storage;
    c.take(16); // format GUID

    const uint32_t compression = c.get<uint32_t>();
    if (compression > 2)
        throw std::runtime_error("unsupported KV3 compression method " +
                                 std::to_string(compression));

    uint16_t frame_size = 0;
    int32_t count_b1 = 0, count_b4 = 0, count_b8 = 0, count_types = 0;
    int32_t size_u_total = 0, size_c_total = 0, count_blocks = 0, size_blobs = 0, count_b2 = 0;

    if (version == 1) {
        count_b1 = c.get<int32_t>();
        count_b4 = c.get<int32_t>();
        count_b8 = c.get<int32_t>();
        size_u_total = c.get<int32_t>();
        size_c_total = static_cast<int32_t>(size - c.at);
    } else {
        if (c.get<uint16_t>() != 0)
            throw std::runtime_error("KV3 compression dictionaries unsupported");
        frame_size = c.get<uint16_t>();
        count_b1 = c.get<int32_t>();
        count_b4 = c.get<int32_t>();
        count_b8 = c.get<int32_t>();
        count_types = c.get<int32_t>();
        (void)c.get<uint16_t>(); // object count
        (void)c.get<uint16_t>(); // array count
        size_u_total = c.get<int32_t>();
        size_c_total = c.get<int32_t>();
        count_blocks = c.get<int32_t>();
        size_blobs = c.get<int32_t>();
    }
    if (version >= 4) {
        count_b2 = c.get<int32_t>();
        (void)c.get<int32_t>(); // block compressed sizes bytes
    }

    int32_t size_u1 = size_u_total, size_c1 = size_c_total, size_u2 = 0, size_c2 = 0;
    int32_t b2c1 = 0, b2c2 = 0, b2c4 = 0, b2c8 = 0, b2objects = 0;
    if (version >= 5) {
        size_u1 = c.get<int32_t>();
        size_c1 = c.get<int32_t>();
        size_u2 = c.get<int32_t>();
        size_c2 = c.get<int32_t>();
        b2c1 = c.get<int32_t>();
        b2c2 = c.get<int32_t>();
        b2c4 = c.get<int32_t>();
        b2c8 = c.get<int32_t>();
        (void)c.get<int32_t>();
        b2objects = c.get<int32_t>();
        (void)c.get<int32_t>(); // arrays
        (void)c.get<int32_t>();
    }

    const auto sane = [&](int32_t v) {
        return v >= 0 && static_cast<size_t>(v) <= max_decoded_bytes;
    };
    if (!sane(size_u1) || !sane(size_c1) || !sane(size_u2) || !sane(size_c2) || !sane(size_blobs) ||
        count_blocks < 0) {
        throw std::runtime_error("KV3 section sizes out of range");
    }

    // Buffer 1: validate compressed payload bounds before allocating destination.
    const bool zstd_with_blobs = (version < 5 && compression == 2);
    const size_t b1_src_len = compression == 0 ? static_cast<size_t>(size_u1)
                                               : static_cast<size_t>(size_c1);
    const uint8_t* b1_src = c.take(b1_src_len);
    std::vector<uint8_t> buffer1(static_cast<size_t>(size_u1) +
                                 (zstd_with_blobs ? static_cast<size_t>(size_blobs) : 0));
    if (compression == 0) {
        std::memcpy(buffer1.data(), b1_src, b1_src_len);
    } else if (compression == 1) {
        lz4_exact(b1_src, b1_src_len, buffer1.data(), static_cast<size_t>(size_u1));
    } else {
        zstd_exact(b1_src, b1_src_len, buffer1.data(), buffer1.size());
    }

    Span s1{buffer1.data(), static_cast<size_t>(size_u1)};
    Buffers b1;
    size_t offset = 0;
    if (count_b1 > 0) {
        b1.b1 = s1.slice(offset, offset + static_cast<size_t>(count_b1));
        offset += static_cast<size_t>(count_b1);
    }
    if (count_b2 > 0) {
        align_up(offset, 2);
        b1.b2 = s1.slice(offset, offset + static_cast<size_t>(count_b2) * 2);
        offset += static_cast<size_t>(count_b2) * 2;
    }
    if (count_b4 > 0) {
        align_up(offset, 4);
        b1.b4 = s1.slice(offset, offset + static_cast<size_t>(count_b4) * 4);
        offset += static_cast<size_t>(count_b4) * 4;
    }
    if (count_b8 > 0) {
        align_up(offset, 8);
        b1.b8 = s1.slice(offset, offset + static_cast<size_t>(count_b8) * 8);
        offset += static_cast<size_t>(count_b8) * 8;
    } else if (version < 5) {
        align_up(offset, 8);
    }

    const int32_t count_strings = b1.b4.pop<int32_t>();
    if (count_strings < 0)
        throw std::runtime_error("negative KV3 string count");

    Span blob_sizes;
    if (version >= 5) {
        ctx.aux = b1;
        ctx.strings = read_strings(ctx.aux.b1, count_strings);
    } else {
        ctx.buffer = b1;
        ctx.aux = b1;
        Span strings = s1.slice(offset, s1.n);
        const size_t before = strings.n;
        ctx.strings = read_strings(strings, count_strings);
        const size_t strings_start = offset;
        offset += before - strings.n;
        const size_t types_len = (version == 1)
                                     ? (static_cast<size_t>(size_u_total) - offset - 4)
                                     : (static_cast<size_t>(count_types) - offset + strings_start);
        ctx.types = s1.slice(offset, offset + types_len);
        offset += types_len;
        if (count_blocks == 0) {
            Span trailer = s1.slice(offset, s1.n);
            if (trailer.pop<uint32_t>() != 0xFFEEDD00u)
                throw std::runtime_error("bad KV3 v1..4 trailer");
        } else {
            blob_sizes = s1.slice(offset, s1.n);
        }
    }

    // Buffer 2 (KV3 v5)
    std::vector<uint8_t> buffer2;
    if (version >= 5) {
        const size_t b2_src_len = compression == 0 ? static_cast<size_t>(size_u2)
                                                   : static_cast<size_t>(size_c2);
        const uint8_t* b2_src = c.take(b2_src_len);
        buffer2.resize(static_cast<size_t>(size_u2));
        if (compression == 0) {
            std::memcpy(buffer2.data(), b2_src, b2_src_len);
        } else if (compression == 1) {
            lz4_exact(b2_src, b2_src_len, buffer2.data(), static_cast<size_t>(size_u2));
        } else {
            zstd_exact(b2_src, b2_src_len, buffer2.data(), static_cast<size_t>(size_u2));
        }

        Span s2{buffer2.data(), buffer2.size()};
        size_t o = static_cast<size_t>(b2objects) * 4;
        ctx.object_lengths = s2.slice(0, o);
        Buffers b;
        if (b2c1 > 0) {
            b.b1 = s2.slice(o, o + static_cast<size_t>(b2c1));
            o += static_cast<size_t>(b2c1);
        }
        if (b2c2 > 0) {
            align_up(o, 2);
            b.b2 = s2.slice(o, o + static_cast<size_t>(b2c2) * 2);
            o += static_cast<size_t>(b2c2) * 2;
        }
        if (b2c4 > 0) {
            align_up(o, 4);
            b.b4 = s2.slice(o, o + static_cast<size_t>(b2c4) * 4);
            o += static_cast<size_t>(b2c4) * 4;
        }
        if (b2c8 > 0) {
            align_up(o, 8);
            b.b8 = s2.slice(o, o + static_cast<size_t>(b2c8) * 8);
            o += static_cast<size_t>(b2c8) * 8;
        }
        ctx.buffer = b;
        ctx.types = s2.slice(o, o + static_cast<size_t>(count_types));
        o += static_cast<size_t>(count_types);
        if (count_blocks == 0) {
            Span trailer = s2.slice(o, s2.n);
            if (trailer.pop<uint32_t>() != 0xFFEEDD00u)
                throw std::runtime_error("bad KV3 v5 trailer");
        } else {
            blob_sizes = s2.slice(o, s2.n);
        }
    }

    // Binary blobs
    if (count_blocks > 0) {
        ctx.blob_lengths = blob_sizes.slice(0, static_cast<size_t>(count_blocks) * 4);
        blob_sizes = blob_sizes.slice(static_cast<size_t>(count_blocks) * 4, blob_sizes.n);
        if (blob_sizes.pop<uint32_t>() != 0xFFEEDD00u)
            throw std::runtime_error("bad KV3 blob length trailer");

        if (!load_blobs) {
            // Lengths stay checked against the declared total; no payload is read.
            ctx.blobs_base = nullptr;
            ctx.blobs_size = static_cast<size_t>(size_blobs);
            ctx.blobs_cursor = 0;
        } else {
        doc.blobs_storage.resize(static_cast<size_t>(size_blobs));
        if (compression == 0) {
            std::memcpy(doc.blobs_storage.data(), c.take(static_cast<size_t>(size_blobs)),
                        static_cast<size_t>(size_blobs));
        } else if (compression == 1) {
            size_t written = 0;
            Span lengths = ctx.blob_lengths;
            while (lengths.n > 0) {
                const int32_t len = lengths.pop<int32_t>();
                if (len < 0 || static_cast<size_t>(len) > doc.blobs_storage.size() - written)
                    throw std::runtime_error("KV3 LZ4 blob out of range");
                const size_t blob_end = written + static_cast<size_t>(len);
                while (written < blob_end) {
                    const uint16_t comp = blob_sizes.pop<uint16_t>();
                    const size_t frame = std::min<size_t>(frame_size, blob_end - written);
                    size_t got = 0;
                    if (!::dolly::map_grid::detail::lz4_decompress_block(c.take(comp), comp,
                                                      doc.blobs_storage.data() + written, frame,
                                                      doc.blobs_storage.data(), written, got) ||
                        got == 0) {
                        throw std::runtime_error("KV3 LZ4 chained blob decompression failed");
                    }
                    written += got;
                }
            }
            if (written != doc.blobs_storage.size())
                throw std::runtime_error("KV3 LZ4 blob size mismatch");
        } else if (version >= 5) {
            const int32_t comp_blobs = size_c_total - size_c1 - size_c2;
            if (comp_blobs < 0)
                throw std::runtime_error("invalid KV3 v5 compressed blob size");
            zstd_exact(c.take(static_cast<size_t>(comp_blobs)), static_cast<size_t>(comp_blobs),
                       doc.blobs_storage.data(), doc.blobs_storage.size());
        } else {
            std::memcpy(doc.blobs_storage.data(), buffer1.data() + static_cast<size_t>(size_u1),
                        static_cast<size_t>(size_blobs));
        }
        ctx.blobs_base = doc.blobs_storage.data();
        ctx.blobs_size = doc.blobs_storage.size();
        ctx.blobs_cursor = 0;
        if (c.get<uint32_t>() != 0xFFEEDD00u)
            throw std::runtime_error("bad KV3 final blob trailer");
        }
    }

    const auto [root_type, root_flag] = read_type(ctx);
    doc.root = read_value(ctx, root_type, root_flag);
    return doc;
}

} // namespace kv3_detail

// -----------------------------------------------------------------------------
// Source 2 Compiled Resource (`*_c`) Block Reader

struct ResourceBlock {
    uint32_t type = 0;
    uint32_t offset = 0;
    uint32_t size = 0;
};

class CompiledResource {
public:
    explicit CompiledResource(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {
        Cursor c{bytes_.data(), bytes_.size(), 0};
        (void)c.get<uint32_t>(); // declared file size
        if (c.get<uint16_t>() != 12)
            throw std::runtime_error("not a Source 2 v12 compiled resource");
        (void)c.get<uint16_t>(); // version
        const size_t block_off_field = c.at;
        const uint32_t block_off = c.get<uint32_t>();
        const uint32_t block_count = c.get<uint32_t>();
        // Models with many LODs and mesh parts carry several hundred blocks.
        if (block_count > 4096)
            throw std::runtime_error("too many resource blocks");
        c.at = block_off_field + block_off;
        for (uint32_t k = 0; k < block_count; ++k) {
            ResourceBlock b{};
            b.type = c.get<uint32_t>();
            const size_t field = c.at;
            b.offset = static_cast<uint32_t>(field + c.get<uint32_t>());
            b.size = c.get<uint32_t>();
            if (b.size > 0 && (b.offset > bytes_.size() || b.size > bytes_.size() - b.offset))
                throw std::runtime_error("resource block out of range");
            blocks_.push_back(b);
        }
    }

    const ResourceBlock* find_block(const char fourcc[4]) const noexcept {
        const uint32_t t = static_cast<uint32_t>(static_cast<uint8_t>(fourcc[0])) |
                           (static_cast<uint32_t>(static_cast<uint8_t>(fourcc[1])) << 8) |
                           (static_cast<uint32_t>(static_cast<uint8_t>(fourcc[2])) << 16) |
                           (static_cast<uint32_t>(static_cast<uint8_t>(fourcc[3])) << 24);
        for (const auto& b : blocks_) {
            if (b.type == t && b.size > 0)
                return &b;
        }
        return nullptr;
    }

    const std::vector<ResourceBlock>& blocks() const noexcept { return blocks_; }

    Kv3Doc decode_kv3_block(const ResourceBlock& b, bool load_blobs = true,
                            const std::vector<std::string>* skip_keys = nullptr) const {
        const uint8_t* ptr = bytes_.data() + b.offset;
        if (!kv3_detail::is_kv3_magic(ptr, b.size))
            throw std::runtime_error("resource block is not binary KV3");
        return kv3_detail::decode_kv3(ptr, b.size, load_blobs, skip_keys);
    }

    const std::vector<uint8_t>& bytes() const noexcept { return bytes_; }

private:
    std::vector<uint8_t> bytes_;
    std::vector<ResourceBlock> blocks_;
};

} // namespace dolly::source2
