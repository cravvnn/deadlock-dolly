#pragma once
// Stage Constraints (DLYCON01): keyframable bone & object constraints wire
// layout, cycle-guarded topological ordering, and pure-math evaluator.
//
// Appended in its own 16 KiB additive extension page at offset 2,314,240
// strictly after DLYFX002 (2,297,856..2,314,240), so no existing shared-memory
// offset shifts. Pure math only (no Windows or engine dependencies).
#include "dolly_protocol.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

namespace dolly::stage_constraints {

inline constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'C', 'O', 'N', '0', '1'};
inline constexpr std::uint32_t kWireAbi = 1;
inline constexpr std::size_t kMaxConstraints = 64;
inline constexpr std::size_t kMaxInfluenceKeys = 512;
inline constexpr std::size_t kBoneNameBytes = 48;
inline constexpr std::size_t kWireOffset = kEditorStageConstraintsOffset;
inline constexpr std::size_t kPageBytes = kEditorStageConstraintsPageBytes;

inline constexpr std::uint32_t kFlagMaintainOffset = 1u << 0;
inline constexpr std::uint32_t kFlagMuted = 1u << 1;
inline constexpr std::uint32_t kValidFlagsMask = kFlagMaintainOffset | kFlagMuted;

inline constexpr float kTimeMin = 0.0f;
inline constexpr float kTimeMax = 300.0f;
inline constexpr float kPositionLimit = 1000000.0f;
inline constexpr float kAngleLimit = 3600.0f;
inline constexpr float kSameTime = 1e-4f;

enum class Kind : std::uint32_t { Parent = 0, Point = 1, Orient = 2, Aim = 3, Count };
enum class Anchor : std::uint32_t {
    Origin = 0,
    Pelvis = 1,
    Chest = 2,
    Head = 3,
    HandL = 4,
    HandR = 5,
    Muzzle = 6,
    Bone = 7,
    Count
};
enum class Easing : std::uint32_t { Linear = 0, Smooth = 1, Step = 2, Count };

#pragma pack(push, 1)
struct WireHeader {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t constraint_count;
    std::uint32_t key_count;
    std::uint32_t reserved;
};

struct WireConstraint {
    std::uint32_t id;
    std::uint32_t slave_uid;
    std::uint32_t target_uid;
    std::uint32_t kind;
    std::uint32_t target_anchor;
    std::uint32_t flags;
    std::uint32_t first_key;
    std::uint32_t key_count;
    float influence;
    float offset_pos[3];
    float offset_rot[3];
    char target_bone[kBoneNameBytes];
};

struct WireInfluenceKey {
    float time_s;
    float influence;
    std::uint32_t easing;
};

// Flat block so the seqlock sequence sits at offset 8.
struct WireBlock {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t constraint_count;
    std::uint32_t key_count;
    std::uint32_t reserved;
    WireConstraint constraints[kMaxConstraints];
    WireInfluenceKey keys[kMaxInfluenceKeys];
};
#pragma pack(pop)

static_assert(sizeof(WireHeader) == 32, "DLYCON01 header is 32 bytes");
static_assert(sizeof(WireConstraint) == 108, "DLYCON01 constraint row is 108 bytes");
static_assert(sizeof(WireInfluenceKey) == 12, "DLYCON01 influence key is 12 bytes");
static_assert(sizeof(WireBlock) == 13088, "DLYCON01 block is 13,088 bytes");
static_assert(offsetof(WireBlock, sequence) == 8, "DLYCON01 seqlock sequence at offset 8");
static_assert(offsetof(WireBlock, constraints) == 32, "DLYCON01 constraints follow header");
static_assert(offsetof(WireBlock, keys) == 32 + kMaxConstraints * sizeof(WireConstraint),
              "DLYCON01 keys follow constraints");
static_assert(sizeof(WireBlock) <= kPageBytes, "DLYCON01 fits its 16 KiB page");
static_assert(kWireOffset == 2314240, "DLYCON01 starts right after DLYFX002");
static_assert(kWireOffset + sizeof(WireBlock) <= kMappingBytes, "DLYCON01 fits mapping");

struct InfluenceKey {
    float time_s = 0.0f;
    float influence = 1.0f;
    Easing easing = Easing::Linear;
};

struct Constraint {
    std::uint32_t id = 0;
    std::uint32_t slave_uid = 0;
    std::uint32_t target_uid = 0;
    Kind kind = Kind::Parent;
    Anchor target_anchor = Anchor::Origin;
    bool maintain_offset = true;
    bool muted = false;
    std::uint32_t first_key = 0;
    std::uint32_t key_count = 0;
    float influence = 1.0f;
    float offset_pos[3]{};
    float offset_rot[3]{};
    char target_bone[kBoneNameBytes]{};
};

struct Config {
    std::uint32_t sequence = 0;
    std::uint32_t constraint_count = 0;
    std::uint32_t key_count = 0;
    Constraint constraints[kMaxConstraints]{};
    InfluenceKey keys[kMaxInfluenceKeys]{};
};

struct Transform {
    float position[3]{};
    float angles[3]{};  // Source 2 pitch, yaw, roll in degrees.
};

struct EvaluationOrder {
    std::vector<std::uint32_t> ordered_indices;  // indices into Config::constraints
    std::vector<std::uint32_t> rejected_ids;     // constraint ids excluded due to cycles
    std::vector<std::uint32_t> cycle_uids;       // object uids involved in cycles
};

using AnchorResolver = std::function<bool(std::uint32_t target_uid, Anchor anchor,
                                          const char* bone_name, const Transform& base_target,
                                          Transform& out_target)>;

bool decode(const WireBlock& block, Config& out) noexcept;
bool encode(const Config& config, std::uint32_t sequence, WireBlock& out) noexcept;

// Evaluate a single constraint's influence in [0, 1] at time `t`.
float evaluate_influence(const Config& config, const Constraint& c, double t) noexcept;

// Cycle-guarded deterministic topological sort (Kahn's algorithm with min-heap).
EvaluationOrder resolve_order(const Config& config);

// Compute exact maintain_offset (offset_pos, offset_rot) so evaluating `kind`
// at this pose produces `slave` with zero world-space pop.
bool compute_maintain_offset(const Transform& slave, const Transform& target, Kind kind,
                             float out_offset_pos[3], float out_offset_rot[3]) noexcept;

// Evaluate all non-cyclic constraints in topological order on `transforms` in-place.
EvaluationOrder evaluate(const Config& config, std::unordered_map<std::uint32_t, Transform>& transforms,
                         double t, const AnchorResolver& anchor_resolver = {});

}  // namespace dolly::stage_constraints
