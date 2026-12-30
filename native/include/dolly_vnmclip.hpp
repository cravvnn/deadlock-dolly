#pragma once
// AnimGraph2 animation clips (`.vnmclip_c`) for the Scene sandbox rig.
//
// Reads Deadlock's compiled NmClip resources straight from the game VPK: the
// clip's quantized pose tracks, its root motion and the `.vnmskel_c` skeleton
// the tracks follow, and samples them onto a character's skeleton by bone name.
// Engine-free and allocation-free while sampling, so the game thread can play
// a clip every frame.
//
// Format (checked against all 13,005 clips of Deadlock build 6891):
//
// * DATA is binary KV3 v5 (LZ4, one clip ZSTD). Top-level keys: m_skeleton,
//   m_nNumFrames, m_flDuration, m_compressedPoseData (blob of little-endian
//   uint16), m_trackCompressionSettings (one per skeleton bone),
//   m_compressedPoseOffsets (uint16 index of each frame), m_rootMotion,
//   m_bIsAdditive, m_syncTrack, m_events and four lists empty in every clip
//   (secondary animations, float channels, model-space sampling).
// * A track reads, at `frame offset + m_nTrackReadOffset`: 3 x uint16
//   rotation unless static, 3 x uint16 translation unless static, 1 x uint16
//   scale unless static. A static rotation is m_constantRotation; a static
//   translation or scale is its range start.
// * Rotation: 48-bit smallest-three. The top bits of the first two words name
//   the dropped (largest) component, (a >> 15) << 1 | (b >> 15); the low 15
//   bits of all three words map [0, 32767] onto [-1/sqrt2, 1/sqrt2] for the
//   other three components in x, y, z, w order.
// * Translation and scale: start + (value / 65535) * length.
// * Transforms in the skeleton and root motion are 8 floats:
//   tx, ty, tz, scale, qx, qy, qz, qw. Root motion is per frame, cumulative
//   from an identity first frame; the bone tracks themselves stay in place.
// * Frame i sits at i * duration / (frames - 1); the last frame closes a loop.

#include "dolly_rig_pose.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dolly::source2 {
struct Kv3Doc;
}

namespace dolly::vnmclip {

struct QuantRange {
    float start = 0.0f;
    float length = 0.0f;
};

// Named scalar channel (float curve) stored on an AnimGraph2 clip.
// Ported from ValveResourceFormat ModelAnimation2/AnimationClip.cs (MIT License,
// Copyright (c) 2015 ValveResourceFormat Contributors).
struct FloatCurve {
    std::string id;
    float static_value = 0.0f;
    QuantRange range{};
    std::int32_t dynamic_rank = -1;
    bool is_static = true;
    std::vector<float> values;

    float sample(std::uint32_t frame) const noexcept {
        if (is_static || values.empty())
            return static_value;
        const std::size_t idx =
            frame < values.size() ? std::size_t(frame) : values.size() - 1;
        return values[idx];
    }

    float sample_time(double time_s, float duration, bool loop = false) const noexcept;
};

float decode_float(std::uint16_t value, const QuantRange& range) noexcept;
std::uint16_t encode_float(float value, const QuantRange& range) noexcept;
rig::Quat decode_quat48(std::uint16_t a, std::uint16_t b, std::uint16_t c) noexcept;
void encode_quat48(const rig::Quat& q, std::uint16_t out[3]) noexcept;

struct TrackSettings {
    QuantRange translation[3];
    QuantRange scale{1.0f, 0.0f};
    std::uint32_t read_offset = 0;
    rig::Quat constant_rotation{};
    bool rotation_static = true;
    bool translation_static = true;
    bool scale_static = true;

    std::uint32_t words() const noexcept {
        return (rotation_static ? 0u : 3u) + (translation_static ? 0u : 3u) +
               (scale_static ? 0u : 1u);
    }
};

inline constexpr std::uint32_t kMaxFrames = 1u << 16;
inline constexpr std::uint32_t kMaxTracks = std::uint32_t(rig::kMaxBones);

// Where a clip's planar root motion comes from:
// * None: stationary clip (idle, emote, aim offset, etc.).
// * Native: Valve's baked `m_rootMotion` (direction-sanitized on compass runs).
// * FootPlant: synthesized from grounded foot/ankle stance frames (zero skate).
// * VelocityFallback: physics-driven slide / air-dash / hover-run profile.
enum class RootMotionSource : std::uint8_t {
    None = 0,
    Native = 1,
    FootPlant = 2,
    VelocityFallback = 3,
};

struct DecodedClip {
    std::string path;
    std::string skeleton_id;
    std::shared_ptr<const rig::Skeleton> skeleton;
    std::uint32_t frame_count = 0;
    float duration = 0.0f;
    bool additive = false;
    bool seamless = false;
    bool loop_blend_seam = false;
    float average_speed = 0.0f;
    float average_turn_rate = 0.0f;
    bool has_root_motion = false;
    RootMotionSource root_motion_source = RootMotionSource::None;
    bool locomotion_default_tie = false;
    std::vector<TrackSettings> tracks;
    std::vector<std::uint16_t> pose_data;
    std::vector<std::uint32_t> frame_offsets;
    std::vector<rig::BoneTransform> root_motion;
    rig::BoneTransform root_total{};
    std::vector<std::int16_t> track_parents;
    std::vector<std::uint32_t> track_keys;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> lookup;
    std::vector<FloatCurve> float_curves;
    std::vector<DecodedClip> secondary_animations;

    std::size_t track_count() const noexcept { return tracks.size(); }
    bool valid() const noexcept;
    int find_track(std::uint32_t key) const noexcept;
    const FloatCurve* find_float_curve(std::string_view id) const noexcept;
    float sample_float_curve(std::string_view id, std::uint32_t frame,
                             float fallback = 0.0f) const noexcept;
    rig::BoneTransform frame_track(std::uint32_t frame, std::uint32_t track) const noexcept;
    rig::BoneTransform root_motion_at(double time_s) const noexcept;
};

bool parse_clip_document(const source2::Kv3Doc& doc, DecodedClip& out, std::string* error);
bool parse_clip(const std::uint8_t* data, std::size_t size, DecodedClip& out, std::string* error);
bool parse_skeleton(const std::uint8_t* data, std::size_t size, std::string& id,
                    rig::Skeleton& out, std::string* error);
// True Deadlock movement speeds (Source units/s and dash distances in units)
// read from `scripts/heroes.vdata_c` (`m_mapStartingStats`).
struct HeroMoveSpeeds {
    float move_u = 0.0f;
    float ooc_u = 0.0f;
    float crouch_u = 0.0f;
    float walk_u = 0.0f;
    float ground_dash_u = 0.0f;
    float air_dash_u = 0.0f;
};

// Attach the clip's skeleton: its bone count must match the tracks. Fills the
// bone keys and lookup, measures `seamless`, and calibrates cyclic locomotion
// root motion to `hero_speeds` when provided.
bool bind_skeleton(DecodedClip& clip, std::shared_ptr<const rig::Skeleton> skeleton,
                   std::string* error, const HeroMoveSpeeds* hero_speeds = nullptr);

// Mode-agnostic evaluation input shared by replay playback and the stage: the
// session's time, whether it advances and whether clips wrap.
struct SessionClock {
    double time_s = 0.0;
    bool playing = false;
    bool loop = true;
};

double clip_time(const DecodedClip& clip, double time_s, bool loop) noexcept;

struct ClipBinding {
    std::vector<std::int32_t> track;
    std::vector<float> offset_scale;
    std::size_t matched = 0;
    bool same_skeleton = false;
    std::vector<rig::BoneTransform> target_bind;
};
bool make_binding(const DecodedClip& clip, const rig::Skeleton& target, ClipBinding& out);

bool sample_clip(const DecodedClip& clip, const ClipBinding& binding, const rig::Skeleton& base,
                 double time_s, bool loop, bool in_place, rig::BoneTransform* out,
                 std::size_t out_count) noexcept;
rig::BoneTransform root_motion(const DecodedClip& clip, double time_s, bool loop,
                               bool in_place) noexcept;
bool sample_clip(const DecodedClip& clip, const rig::Skeleton& base, double time_s, bool loop,
                 bool in_place, rig::BoneTransform* out, std::size_t out_count) noexcept;
bool sample_clip(const DecodedClip& clip, const rig::Skeleton& base, double time_s, bool loop,
                 bool in_place, std::vector<rig::BoneTransform>& out);
bool sample_clip(const DecodedClip& clip, const ClipBinding& binding, const rig::Skeleton& base,
                 const SessionClock& clock, bool in_place, rig::BoneTransform* out,
                 std::size_t out_count) noexcept;

enum class Category : std::uint8_t { Idle = 0, Move, Combat, Ability, Melee, HideoutUi, Other, Count };
const char* category_label(Category category) noexcept;
Category classify_category(std::string_view stem) noexcept;
std::string display_name(std::string_view stem);
std::uint32_t clip_id(std::string_view path) noexcept;
std::string base_clip_path(std::string_view path);
bool is_non_additive_variant(std::string_view path) noexcept;
std::string clip_stem(std::string_view path);
bool loops_by_name(std::string_view stem) noexcept;

struct ClipEntry {
    std::uint32_t id = 0;
    std::string path;
    std::string play_path;
    std::string stem;
    std::string name;
    std::string skeleton_id;
    Category category = Category::Other;
    std::uint32_t frames = 0;
    float duration = 0.0f;
    float average_speed = 0.0f;
    bool additive = false;
    bool has_non_additive = false;
    bool looping = false;
};

std::vector<ClipEntry> fold_non_additive(std::vector<ClipEntry> raw);

class ClipLibrary {
public:
    static std::shared_ptr<ClipLibrary> open(const std::filesystem::path& vpk,
                                             std::string* error = nullptr);
    ~ClipLibrary();
    ClipLibrary(const ClipLibrary&) = delete;
    ClipLibrary& operator=(const ClipLibrary&) = delete;

    struct File {
        std::string name;
        std::uint32_t crc = 0;
        std::uint32_t size = 0;
    };
    bool read(const std::string& path, std::vector<std::uint8_t>& out) const;
    class Batch {
    public:
        explicit Batch(const ClipLibrary& library);
        ~Batch();
        bool read(const std::string& path, std::vector<std::uint8_t>& out);
        bool read_part(const std::string& path, std::size_t offset, std::size_t size,
                       std::vector<std::uint8_t>& out);

    private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };
    bool read_prefix(const std::string& path, std::size_t max_bytes,
                     std::vector<std::uint8_t>& out) const;
    bool read_part(const std::string& path, std::size_t offset, std::size_t size,
                   std::vector<std::uint8_t>& out) const;
    bool exists(const std::string& path) const;
    const std::vector<File>* clips_in(const std::string& dir) const;
    std::vector<std::string> clip_dirs() const;
    std::size_t clip_count() const noexcept;
    std::uint64_t fingerprint() const noexcept;
    double open_ms() const noexcept;
    std::string model_skeleton(const std::string& vmdl_path) const;
    std::string dir_skeleton(const std::string& dir, Batch* batch = nullptr) const;
    std::shared_ptr<const rig::Skeleton> skeleton(const std::string& id,
                                                  std::string* error = nullptr) const;
    // True Deadlock movement speeds from `scripts/heroes.vdata_c` for the hero
    // owning `clip_path`'s directory (lazy-loaded once per library).
    bool hero_speeds_for_clip(std::string_view clip_path, HeroMoveSpeeds& out) const;

private:
    ClipLibrary();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct IndexOptions {
    std::filesystem::path cache_dir;
    unsigned threads = 0;
};

struct ClipIndex {
    std::string owner;
    std::vector<std::string> dirs;
    std::string skeleton_id;
    std::vector<ClipEntry> clips;
    std::uint32_t files = 0;
    std::uint64_t content_hash = 0;
    double build_ms = 0.0;
    bool from_cache = false;

    const ClipEntry* find(std::uint32_t id) const noexcept;
};

std::filesystem::path default_cache_dir();
std::vector<std::string> hero_clip_dirs(const ClipLibrary& library, std::string_view vmdl_path);
bool build_hero_index(const ClipLibrary& library, std::string_view vmdl_path,
                      const IndexOptions& options, ClipIndex& out, std::string* error = nullptr);
bool build_dir_index(const ClipLibrary& library, const std::vector<std::string>& dirs,
                     std::string_view owner, const IndexOptions& options, ClipIndex& out,
                     std::string* error = nullptr);
std::vector<std::string> shared_clip_dirs(const ClipLibrary& library,
                                          const std::vector<std::string>& exclude);

bool save_index_cache(const std::filesystem::path& file, const ClipIndex& index);
bool load_index_cache(const std::filesystem::path& file, std::uint64_t content_hash,
                      ClipIndex& out);

// Thread-safe least-recently-used cache of decoded clips. A miss calls the
// loader outside the lock; concurrent misses on one path may both decode, and
// the first result wins.
class ClipCache {
public:
    using Loader =
        std::function<std::shared_ptr<const DecodedClip>(const std::string& path, std::string* error)>;
    explicit ClipCache(Loader loader, std::size_t capacity = 32);

    std::shared_ptr<const DecodedClip> get(const std::string& path, std::string* error = nullptr);
    std::shared_ptr<const DecodedClip> peek(const std::string& path) const;
    void clear();
    std::size_t size() const;
    std::size_t capacity() const noexcept { return capacity_; }
    std::uint64_t hits() const;
    std::uint64_t misses() const;
    std::uint64_t evictions() const;

private:
    using Item = std::pair<std::string, std::shared_ptr<const DecodedClip>>;
    Loader loader_;
    std::size_t capacity_;
    mutable std::mutex mutex_;
    std::list<Item> order_;
    std::unordered_map<std::string, std::list<Item>::iterator> items_;
    std::uint64_t hits_ = 0, misses_ = 0, evictions_ = 0;
};

std::shared_ptr<const DecodedClip> load_clip(const ClipLibrary& library, const std::string& path,
                                             std::string* error = nullptr);
ClipCache::Loader library_loader(std::shared_ptr<const ClipLibrary> library);

}
