#pragma once
// Psyop Cryptomatte v1.2.0 compliant MurmurHash3_32 hashing, IEEE-754 float32
// conversion, handle-reuse-safe ID registry, and deterministic EXR manifest
// builder for Deadlock Dolly (Hero, Object, Material Cryptomatte AOVs).
//
// Invariants verified by native/src/CryptomatteIdMap.tla:
//   - NoHandleReuseAliasing: reusing an entity handle for a different identity
//     bumps a monotonic generation suffix so old and new actors never collide.
//   - EveryPixelIdInManifest: every non-zero ID written to a resolved pixel
//     appears in that layer's JSON manifest with its exact 8-hex hash.
//   - FailClosedOnOverflow: exceeding kMaxUniqueIds (65536) latches overflow
//     and refuses to alias or emit a partial frame.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dolly::crypto {

constexpr std::uint32_t kMaxUniqueIds = 65536u;
constexpr std::uint32_t kRankCount = 6u;
constexpr std::uint32_t kRankPairs = 3u;

enum class LayerKind : std::uint8_t {
    Hero = 0,
    Object = 1,
    Material = 2,
};

inline const char* layer_name(LayerKind kind) noexcept {
    switch (kind) {
    case LayerKind::Hero:
        return "CryptoHero";
    case LayerKind::Object:
        return "CryptoObject";
    case LayerKind::Material:
        return "CryptoMaterial";
    }
    return "CryptoObject";
}

// Reference MurmurHash3 x86-32 (Austin Appleby, seed 0 for Cryptomatte v1.2.0).
inline std::uint32_t murmur3_32(const void* key, std::size_t len, std::uint32_t seed = 0u) noexcept {
    const auto* data = static_cast<const std::uint8_t*>(key);
    const std::size_t nblocks = len / 4u;
    std::uint32_t h1 = seed;
    constexpr std::uint32_t c1 = 0xcc9e2d51u;
    constexpr std::uint32_t c2 = 0x1b873593u;

    auto rotl32 = [](std::uint32_t x, int r) noexcept -> std::uint32_t {
        return (x << r) | (x >> (32 - r));
    };

    for (std::size_t i = 0; i < nblocks; ++i) {
        std::uint32_t k1 = 0;
        std::memcpy(&k1, data + i * 4u, 4u);
        k1 *= c1;
        k1 = rotl32(k1, 15);
        k1 *= c2;
        h1 ^= k1;
        h1 = rotl32(h1, 13);
        h1 = h1 * 5u + 0xe6546b64u;
    }

    const auto* tail = data + nblocks * 4u;
    std::uint32_t k1 = 0;
    switch (len & 3u) {
    case 3:
        k1 ^= static_cast<std::uint32_t>(tail[2]) << 16;
        [[fallthrough]];
    case 2:
        k1 ^= static_cast<std::uint32_t>(tail[1]) << 8;
        [[fallthrough]];
    case 1:
        k1 ^= static_cast<std::uint32_t>(tail[0]);
        k1 *= c1;
        k1 = rotl32(k1, 15);
        k1 *= c2;
        h1 ^= k1;
        break;
    default:
        break;
    }

    h1 ^= static_cast<std::uint32_t>(len);
    h1 ^= h1 >> 16;
    h1 *= 0x85ebca6bu;
    h1 ^= h1 >> 13;
    h1 *= 0xc2b2ae35u;
    h1 ^= h1 >> 16;
    return h1;
}

// Psyop Cryptomatte v1.2.0 uint32_to_float32 exponent guard:
// guarantees no NaN, Inf, or subnormal floats in EXR pixel channels.
inline std::uint32_t hash_to_float_bits(std::uint32_t raw_hash) noexcept {
    const std::uint32_t exp = (raw_hash >> 23) & 0xFFu;
    if (exp == 0x00u || exp == 0xFFu) {
        raw_hash ^= (1u << 23);
    }
    return raw_hash;
}

inline std::uint32_t crypto_hash_u32(std::string_view name) noexcept {
    if (name.empty())
        return 0u;
    return hash_to_float_bits(murmur3_32(name.data(), name.size(), 0u));
}

inline float crypto_hash_f32(std::string_view name) noexcept {
    const std::uint32_t bits = crypto_hash_u32(name);
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

// Metadata prefix `cryptomatte/<7hex>/*` uses the raw MurmurHash3_32 of the
// layer name with NO float-exponent bit-flip, per Cryptomatte v1.2.0 spec.
inline std::string layer_prefix_7hex(std::string_view name) {
    const std::uint32_t h = murmur3_32(name.data(), name.size(), 0u);
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%08x", h);
    return std::string(buf, 7u);
}

inline std::string format_hash_8hex(std::uint32_t bits) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%08x", bits);
    return std::string(buf, 8u);
}

inline std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4u);
    for (unsigned char c : s) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (c < 0x20u) {
                char esc[8]{};
                std::snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned>(c));
                out += esc;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

// Track handle/slot reuse across a recording session so a despawned entity's
// handle reused by a new actor produces a distinct `_g<gen>` Cryptomatte name.
class HandleGenerationTracker {
  public:
    struct Record {
        std::uint64_t fingerprint = 0;
        std::uint32_t generation = 0;
    };

    void reset() { records_.clear(); }

    std::uint32_t generation_for(std::uint32_t handle, std::uint64_t fingerprint) {
        if (!handle)
            return 0u;
        auto it = records_.find(handle);
        if (it == records_.end()) {
            records_.emplace(handle, Record{fingerprint, 0u});
            return 0u;
        }
        if (it->second.fingerprint != fingerprint) {
            it->second.fingerprint = fingerprint;
            ++it->second.generation;
        }
        return it->second.generation;
    }

    std::string qualify_name(std::string_view base_name,
                             std::uint32_t handle,
                             std::uint64_t fingerprint) {
        const std::uint32_t gen = generation_for(handle, fingerprint);
        if (gen == 0u)
            return std::string(base_name);
        return std::string(base_name) + "_g" + std::to_string(gen);
    }

  private:
    std::unordered_map<std::uint32_t, Record> records_;
};

struct TripleEntry {
    std::uint32_t uid = 0;
    std::string hero_name;
    std::string object_name;
    std::string material_name;
    std::uint32_t hero_hash = 0;
    std::uint32_t object_hash = 0;
    std::uint32_t material_hash = 0;
};

// Frame-scoped Single-UID registry mapping (hero, object, material) triples to
// compact 1..kMaxUniqueIds indices for GPU accumulation. Fails closed on overflow.
class IdRegistry {
  public:
    explicit IdRegistry(std::uint32_t max_ids = kMaxUniqueIds) noexcept
        : max_ids_(max_ids > 0u ? std::min(max_ids, kMaxUniqueIds) : kMaxUniqueIds) {
        reset_frame();
    }

    void reset_session() {
        handles_.reset();
        reset_frame();
    }

    void reset_frame() {
        entries_.clear();
        entries_.push_back(TripleEntry{});  // Index 0 reserved for empty / sky.
        key_to_uid_.clear();
        overflow_ = false;
    }

    HandleGenerationTracker& handles() noexcept { return handles_; }

    // Register a (hero, object, material) identity triple and return its 1-based UID.
    // Returns 0 and latches overflow_ if unique ID capacity would be exceeded.
    std::uint32_t register_triple(std::string_view hero_name,
                                  std::string_view object_name,
                                  std::string_view material_name) {
        if (overflow_)
            return 0u;
        if (hero_name.empty() && object_name.empty() && material_name.empty())
            return 0u;

        std::string key;
        key.reserve(hero_name.size() + object_name.size() + material_name.size() + 2u);
        key.append(hero_name);
        key.push_back('\x1f');
        key.append(object_name);
        key.push_back('\x1f');
        key.append(material_name);

        if (auto it = key_to_uid_.find(key); it != key_to_uid_.end()) {
            return it->second;
        }
        const std::size_t current_unique = entries_.size() - 1u;
        if (current_unique >= max_ids_) {
            overflow_ = true;
            return 0u;
        }
        const auto uid = static_cast<std::uint32_t>(entries_.size());
        TripleEntry entry{};
        entry.uid = uid;
        entry.hero_name.assign(hero_name);
        entry.object_name.assign(object_name);
        entry.material_name.assign(material_name);
        entry.hero_hash = crypto_hash_u32(hero_name);
        entry.object_hash = crypto_hash_u32(object_name);
        entry.material_hash = crypto_hash_u32(material_name);
        entries_.push_back(std::move(entry));
        key_to_uid_.emplace(std::move(key), uid);
        return uid;
    }

    bool overflow() const noexcept { return overflow_; }
    std::uint32_t unique_count() const noexcept {
        return entries_.size() > 1u ? static_cast<std::uint32_t>(entries_.size() - 1u) : 0u;
    }
    const std::vector<TripleEntry>& entries() const noexcept { return entries_; }

    std::vector<std::uint32_t> build_uid_lut(LayerKind kind) const {
        std::vector<std::uint32_t> lut(entries_.size(), 0u);
        for (std::size_t i = 1u; i < entries_.size(); ++i) {
            const auto& e = entries_[i];
            switch (kind) {
            case LayerKind::Hero:
                lut[i] = e.hero_hash;
                break;
            case LayerKind::Object:
                lut[i] = e.object_hash;
                break;
            case LayerKind::Material:
                lut[i] = e.material_hash;
                break;
            }
        }
        return lut;
    }

    std::string build_manifest_json(LayerKind kind) const {
        std::vector<std::pair<std::string, std::uint32_t>> pairs;
        pairs.reserve(entries_.size());
        for (std::size_t i = 1u; i < entries_.size(); ++i) {
            const auto& e = entries_[i];
            const std::string* name = nullptr;
            std::uint32_t h = 0u;
            switch (kind) {
            case LayerKind::Hero:
                name = &e.hero_name;
                h = e.hero_hash;
                break;
            case LayerKind::Object:
                name = &e.object_name;
                h = e.object_hash;
                break;
            case LayerKind::Material:
                name = &e.material_name;
                h = e.material_hash;
                break;
            }
            if (name && !name->empty() && h != 0u) {
                pairs.emplace_back(*name, h);
            }
        }
        std::sort(pairs.begin(), pairs.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        pairs.erase(std::unique(pairs.begin(), pairs.end(),
                                [](const auto& a, const auto& b) { return a.first == b.first; }),
                    pairs.end());

        std::string json = "{";
        for (std::size_t i = 0; i < pairs.size(); ++i) {
            if (i > 0u)
                json.push_back(',');
            json.push_back('"');
            json += json_escape(pairs[i].first);
            json += "\":\"";
            json += format_hash_8hex(pairs[i].second);
            json.push_back('"');
        }
        json.push_back('}');
        return json;
    }

    std::vector<std::pair<std::string, std::string>> build_exr_metadata(LayerKind kind) const {
        const std::string lname = layer_name(kind);
        const std::string prefix = "cryptomatte/" + layer_prefix_7hex(lname) + "/";
        return {
            {prefix + "name", lname},
            {prefix + "hash", "MurmurHash3_32"},
            {prefix + "conversion", "uint32_to_float32"},
            {prefix + "manifest", build_manifest_json(kind)},
        };
    }

  private:
    std::uint32_t max_ids_ = kMaxUniqueIds;
    HandleGenerationTracker handles_;
    std::vector<TripleEntry> entries_;
    std::unordered_map<std::string, std::uint32_t> key_to_uid_;
    bool overflow_ = false;
};

struct LayerFrame {
    LayerKind kind = LayerKind::Object;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    // Three tightly-packed RGBA32F rank-pair planes (00, 01, 02 -> ranks 0..5).
    // Each plane holds width * height * 4 float32 values: (id0, cov0, id1, cov1).
    std::array<std::vector<float>, kRankPairs> planes;
    std::string manifest_json;
    std::vector<std::pair<std::string, std::string>> metadata;

    bool valid() const noexcept {
        if (width == 0 || height == 0)
            return false;
        const std::size_t expected = static_cast<std::size_t>(width) * height * 4u;
        return planes[0].size() == expected && planes[1].size() == expected &&
               planes[2].size() == expected;
    }
};

struct CapturedFrame {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t unique_ids = 0;
    std::uint32_t samples_deposited = 0;
    bool overflow = false;
    std::vector<LayerFrame> layers;

    bool valid() const noexcept {
        if (overflow || width == 0 || height == 0 || layers.empty())
            return false;
        for (const auto& l : layers) {
            if (!l.valid())
                return false;
        }
        return true;
    }
};

}  // namespace dolly::crypto
