#pragma once
// Stage FX size support: which control point of a stock particle carries a
// numeric size, read from its compiled definition (.vpcf_c).
//
// Source 2 particles have no uniform scale. An effect is resizable only when
// its authored preview configuration drives a control point (1..3) at a world
// offset whose components the effect reads as numbers (a ring's radius, a
// sphere's spawn radius) and nothing in the effect, its children included,
// uses that control point as a position, a direction or a transform. Every
// other effect is fixed size: its control points are never written, so a beam
// or a target point is never moved to a "radius".
//
// Engine-free and I/O-free: the caller hands in the bytes and a reader for
// the effect's children (the clip worker reads them from pak01_dir.vpk).
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "dolly_stage_fx.hpp"

namespace dolly::source2 {
struct Kv3;
}

namespace dolly::stage_fx {

using ParticleReader =
    std::function<bool(const std::string& compiled_path, std::vector<std::uint8_t>& out)>;
using ParticleTree = std::function<const source2::Kv3*(const std::string& path)>;

inline constexpr int kSpecMaxDepth = 4;
inline constexpr std::size_t kSpecMaxFiles = 96;

SizeSpec size_spec_from_tree(const source2::Kv3& root, const ParticleTree& child,
                             std::string* why = nullptr) noexcept;
bool load_size_spec(const std::uint8_t* data, std::size_t size, const ParticleReader& read,
                    SizeSpec& out, std::string* why = nullptr) noexcept;

inline constexpr std::size_t kResourceBytesMax = 64u << 20;
inline constexpr std::size_t kResourceJsonMax = 48u << 20;
bool resource_json(const std::uint8_t* data, std::size_t size, const char block[4],
                   std::uint32_t index, std::string& out) noexcept;

}

#if defined(_WIN32)
#define DOLLY_STAGE_FX_EXPORT extern "C" __declspec(dllexport)
#else
#define DOLLY_STAGE_FX_EXPORT extern "C"
#endif

// C ABI for ctypes (dolly/source2_assets.py): the JSON length (without the
// terminating NUL), or -1 when the block cannot be decoded. The text and a NUL
// are written to `out` only when the length is below `capacity`, so a call
// with capacity 0 asks for the size.
DOLLY_STAGE_FX_EXPORT long long dolly_resource_kv3_json(const std::uint8_t* data,
                                                        std::size_t size, const char* block,
                                                        std::uint32_t index, char* out,
                                                        std::size_t capacity) noexcept;
