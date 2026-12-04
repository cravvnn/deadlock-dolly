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

// Reads one compiled particle by its compiled path ("particles/.../x.vpcf_c").
using ParticleReader =
    std::function<bool(const std::string& compiled_path, std::vector<std::uint8_t>& out)>;
// A child definition by its source path ("particles/.../x.vpcf"); null when it
// cannot be read (the effect is then treated as fixed size).
using ParticleTree = std::function<const source2::Kv3*(const std::string& path)>;

// Bounds on the child walk: an effect deeper or wider than this is fixed size.
inline constexpr int kSpecMaxDepth = 4;
inline constexpr std::size_t kSpecMaxFiles = 96;

// The size spec of a decoded definition (`root` is its DATA block). `child`
// resolves m_Children references. Never throws; `out` is fixed size on any
// doubt.
SizeSpec size_spec_from_tree(const source2::Kv3& root, const ParticleTree& child,
                             std::string* why = nullptr) noexcept;
// The size spec of compiled bytes; `read` loads the children. False only when
// `data` is not a compiled particle; a readable effect that is not resizable
// returns true with `out.resizable` false.
bool load_size_spec(const std::uint8_t* data, std::size_t size, const ParticleReader& read,
                    SizeSpec& out, std::string* why = nullptr) noexcept;

}  // namespace dolly::stage_fx
