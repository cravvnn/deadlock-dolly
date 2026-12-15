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

// ----- quantization ----------------------------------------------------------

struct QuantRange {
    float start = 0.0f;
    float length = 0.0f;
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

    // uint16 words this track reads per frame (0..7).
    std::uint32_t words() const noexcept {
        return (rotation_static ? 0u : 3u) + (translation_static ? 0u : 3u) +
               (scale_static ? 0u : 1u);
    }
};

// ----- decoded resources -----------------------------------------------------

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

// One clip, immutable once built. `skeleton` is the clip's own `.vnmskel`
// (track i follows bone i); its reference pose composes additive clips and
// scales cross-character root offsets.
struct DecodedClip {
    std::string path;         // lowercase VPK path, ".vnmclip_c"
    std::string skeleton_id;  // "models/.../x.vnmskel"
    std::shared_ptr<const rig::Skeleton> skeleton;
    std::uint32_t frame_count = 0;
    float duration = 0.0f;
    bool additive = false;
    bool seamless = false;  // last frame repeats the first: a clean loop
    // Non-seamless cyclic locomotion/idle clips cross-blend their tail into
    // frame 0 when looped so extending them on the timeline never pops.
    bool loop_blend_seam = false;
    float average_speed = 0.0f;       // root motion, units per second
    float average_turn_rate = 0.0f;   // root motion, radians per second
    // The clip travels: its root moves more than 1 unit across the clip (on
    // the ground plane), or its average speed is above 1 unit per second.
    // False for an in-place clip, where "Tie motion" has nothing to add.
    bool has_root_motion = false;
    RootMotionSource root_motion_source = RootMotionSource::None;
    // True when "Tie motion" should default to checked on selection (locomotion,
    // dashes, slides, rolls; false for idles, emotes, aims, reactions).
    bool locomotion_default_tie = false;
    std::vector<TrackSettings> tracks;
    std::vector<std::uint16_t> pose_data;
    std::vector<std::uint32_t> frame_offsets;
    std::vector<rig::BoneTransform> root_motion;  // one per frame, or one constant
    rig::BoneTransform root_total{};              // root motion over the whole clip
    // Each track's parent track (-1 for a root), from the skeleton.
    std::vector<std::int16_t> track_parents;
    // rig::bone_key of each track's bone, and (key, track) sorted by key.
    std::vector<std::uint32_t> track_keys;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> lookup;

    std::size_t track_count() const noexcept { return tracks.size(); }
    bool valid() const noexcept;
    int find_track(std::uint32_t key) const noexcept;
    // One track's transform at one frame (no bounds checks beyond `valid`).
    rig::BoneTransform frame_track(std::uint32_t frame, std::uint32_t track) const noexcept;
    rig::BoneTransform root_motion_at(double time_s) const noexcept;
};

// The KV3 clip document (the DATA block) into `out`, without a skeleton.
bool parse_clip_document(const source2::Kv3Doc& doc, DecodedClip& out, std::string* error);
// A whole compiled `.vnmclip_c` resource.
bool parse_clip(const std::uint8_t* data, std::size_t size, DecodedClip& out, std::string* error);
// A whole compiled `.vnmskel_c` resource: bone names, parents, reference pose.
bool parse_skeleton(const std::uint8_t* data, std::size_t size, std::string& id,
                    rig::Skeleton& out, std::string* error);
// True Deadlock movement speeds (Source units/s and dash distances in units)
// read from `scripts/heroes.vdata_c` (`m_mapStartingStats`).
struct HeroMoveSpeeds {
    float move_u = 0.0f;         // EMaxMoveSpeed (combat run)
    float ooc_u = 0.0f;          // EMaxMoveSpeed + ESprintSpeed (out-of-combat sprint)
    float crouch_u = 0.0f;       // ECrouchSpeed
    float walk_u = 0.0f;         // m_flStealthSpeedMetersPerSecond
    float ground_dash_u = 0.0f;  // EGroundDashDistanceInMeters (distance)
    float air_dash_u = 0.0f;     // EAirDashDistanceInMeters (distance)
};

// Attach the clip's skeleton: its bone count must match the tracks. Fills the
// bone keys and lookup, measures `seamless`, and calibrates cyclic locomotion
// root motion to `hero_speeds` when provided.
bool bind_skeleton(DecodedClip& clip, std::shared_ptr<const rig::Skeleton> skeleton,
                   std::string* error, const HeroMoveSpeeds* hero_speeds = nullptr);

// ----- sampling ----------------------------------------------------------------

// Mode-agnostic evaluation input shared by replay playback and the stage: the
// session's time, whether it advances and whether clips wrap.
struct SessionClock {
    double time_s = 0.0;
    bool playing = false;
    bool loop = true;
};

// Clip-local seconds for a session time: wrapped into [0, duration) when
// looping, clamped to [0, duration] otherwise.
double clip_time(const DecodedClip& clip, double time_s, bool loop) noexcept;

// Precomputed bone -> track mapping for one (clip, target skeleton) pair.
struct ClipBinding {
    std::vector<std::int32_t> track;  // per target bone, -1 when the clip lacks it
    std::vector<float> offset_scale;  // per target bone, root-child translation scale
    std::size_t matched = 0;
    bool same_skeleton = false;  // every target bone maps to the identical clip bone
    // Retargeted: the target's bind pose in model space (one per target bone).
    std::vector<rig::BoneTransform> target_bind;
};
// Matches bones by rig::bone_key (lowercased name). A different skeleton is
// retargeted in model space: each matched bone turns from the target's own
// model-space bind by the clip bone's model-space turn from the clip
// skeleton's bind, so bones whose bind axes or rolls differ (or with extra
// spine / collar bones between) still point where the clip points them;
// bone offsets come from the target base, and a root and a root's child (the
// pelvis) take the clip's displacement from its bind scaled by the pelvis
// height ratio (target / clip, within [0.4, 2.5]). Additive clips turn
// their deltas into the target's bind frames.
bool make_binding(const DecodedClip& clip, const rig::Skeleton& target, ClipBinding& out);

// Samples the clip at `time_s` into bone-local transforms for `base` (the
// target character's skeleton). Bones the clip lacks keep `base.bind_local`,
// so pass an idle-posed skeleton to keep them idle. Additive clips compose
// over the base. Root bones of `base` take their track in the clip's model
// space plus the clip's root motion: `in_place` drops the root motion's XY
// travel (and holds a clip root's own XY at its first frame) while keeping
// height, turning and the pelvis sway; otherwise the root motion accumulates
// over whole loops. A root the clip does not drive (a model's cloth sheet
// roots) follows the first driven root rigidly, so it travels with the body.
// No allocation, no I/O.
bool sample_clip(const DecodedClip& clip, const ClipBinding& binding, const rig::Skeleton& base,
                 double time_s, bool loop, bool in_place, rig::BoneTransform* out,
                 std::size_t out_count) noexcept;
// The root motion sample_clip puts under the roots at `time_s`: the clip's
// motion carried over whole loops, or its first frame's X / Y when in place.
rig::BoneTransform root_motion(const DecodedClip& clip, double time_s, bool loop,
                               bool in_place) noexcept;
// Same without a precomputed binding (bones are matched on the fly).
bool sample_clip(const DecodedClip& clip, const rig::Skeleton& base, double time_s, bool loop,
                 bool in_place, rig::BoneTransform* out, std::size_t out_count) noexcept;
bool sample_clip(const DecodedClip& clip, const rig::Skeleton& base, double time_s, bool loop,
                 bool in_place, std::vector<rig::BoneTransform>& out);
bool sample_clip(const DecodedClip& clip, const ClipBinding& binding, const rig::Skeleton& base,
                 const SessionClock& clock, bool in_place, rig::BoneTransform* out,
                 std::size_t out_count) noexcept;

// ----- naming and catalog ------------------------------------------------------

enum class Category : std::uint8_t { Idle = 0, Move, Combat, Ability, Melee, HideoutUi, Other, Count };
const char* category_label(Category category) noexcept;
Category classify_category(std::string_view stem) noexcept;
// "ability_charge_start" -> "Ability Charge Start".
std::string display_name(std::string_view stem);
// Stable 32-bit FNV-1a of the lowercase clip path.
std::uint32_t clip_id(std::string_view path) noexcept;
// "dir/foo.vnmclip+non_additive.vnmclip_c" -> "dir/foo.vnmclip_c"; other paths unchanged.
std::string base_clip_path(std::string_view path);
bool is_non_additive_variant(std::string_view path) noexcept;
// Clip name without directory and extension.
std::string clip_stem(std::string_view path);
// Looping by name: idles, loops, runs and walks, minus starts, stops and impacts.
bool loops_by_name(std::string_view stem) noexcept;

struct ClipEntry {
    std::uint32_t id = 0;
    std::string path;       // visible clip
    std::string play_path;  // what to decode: the +non_additive variant of an additive clip
    std::string stem;
    std::string name;
    std::string skeleton_id;
    Category category = Category::Other;
    std::uint32_t frames = 0;
    float duration = 0.0f;
    float average_speed = 0.0f;
    bool additive = false;       // the visible clip
    bool has_non_additive = false;
    bool looping = false;
};

// Folds generated "+non_additive" variants into the clips they come from:
// visible entries only, each additive one playing its variant when there is
// one. Sorted by category, then name. Variants without a base stay visible.
std::vector<ClipEntry> fold_non_additive(std::vector<ClipEntry> raw);

// ----- VPK library and indexes -----------------------------------------------------

// The game VPK's clip and skeleton directory, opened once (only `.vnmclip_c`,
// `.vnmskel_c` and `.vmdl_c` entries are kept). Thread-safe reads.
class ClipLibrary {
public:
    static std::shared_ptr<ClipLibrary> open(const std::filesystem::path& vpk,
                                             std::string* error = nullptr);
    ~ClipLibrary();
    ClipLibrary(const ClipLibrary&) = delete;
    ClipLibrary& operator=(const ClipLibrary&) = delete;

    struct File {
        std::string name;  // file name, lowercase
        std::uint32_t crc = 0;
        std::uint32_t size = 0;
    };
    bool read(const std::string& path, std::vector<std::uint8_t>& out) const;
    // One thread's reader that keeps the archives open between reads.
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
    // Up to `max_bytes` from the start of an entry.
    bool read_prefix(const std::string& path, std::size_t max_bytes,
                     std::vector<std::uint8_t>& out) const;
    bool read_part(const std::string& path, std::size_t offset, std::size_t size,
                   std::vector<std::uint8_t>& out) const;
    bool exists(const std::string& path) const;
    // Clip files directly in `dir` ("models/x/clips", no trailing slash).
    const std::vector<File>* clips_in(const std::string& dir) const;
    // Every directory holding clips, sorted.
    std::vector<std::string> clip_dirs() const;
    std::size_t clip_count() const noexcept;
    std::uint64_t fingerprint() const noexcept;
    double open_ms() const noexcept;
    // The skeleton a model animates with, from its RERL ("" when none).
    std::string model_skeleton(const std::string& vmdl_path) const;
    // The skeleton a clip directory animates (its first clip's RERL), cached.
    // A batch reader makes a sweep over many folders cheap.
    std::string dir_skeleton(const std::string& dir, Batch* batch = nullptr) const;
    // A decoded `.vnmskel` ("models/.../x.vnmskel"), shared and cached.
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
    std::filesystem::path cache_dir;  // empty: no disk cache
    unsigned threads = 0;             // 0: hardware concurrency, capped at 8
};

struct ClipIndex {
    std::string owner;                  // hero model or "shared"
    std::vector<std::string> dirs;      // clip directories indexed
    std::string skeleton_id;            // the owner's skeleton ("" for shared)
    std::vector<ClipEntry> clips;       // visible, folded
    std::uint32_t files = 0;            // raw clip files scanned (variants included)
    std::uint64_t content_hash = 0;     // names, CRCs and sizes of every file
    double build_ms = 0.0;
    bool from_cache = false;

    const ClipEntry* find(std::uint32_t id) const noexcept;
};

std::filesystem::path default_cache_dir();
// "models/heroes_wip/abrams/abrams.vmdl[_c]" -> its clip directories: those
// whose clips use the model's skeleton and are named "clips" or "clip"
// (checking the model's own folder first), else any using its skeleton.
std::vector<std::string> hero_clip_dirs(const ClipLibrary& library, std::string_view vmdl_path);
// Index a hero's clips: lazy, only its own directories.
bool build_hero_index(const ClipLibrary& library, std::string_view vmdl_path,
                      const IndexOptions& options, ClipIndex& out, std::string* error = nullptr);
// Index arbitrary clip directories (shared `models/animgraph2` folders, other
// heroes), for the cross-character catalog the user opts into.
bool build_dir_index(const ClipLibrary& library, const std::vector<std::string>& dirs,
                     std::string_view owner, const IndexOptions& options, ClipIndex& out,
                     std::string* error = nullptr);
// Every clip directory except `exclude` ones: `models/animgraph2` first.
std::vector<std::string> shared_clip_dirs(const ClipLibrary& library,
                                          const std::vector<std::string>& exclude);

// Index cache files: "<cache_dir>/<fnv(owner + dirs)>_<vpk fingerprint>.dclipidx".
bool save_index_cache(const std::filesystem::path& file, const ClipIndex& index);
bool load_index_cache(const std::filesystem::path& file, std::uint64_t content_hash,
                      ClipIndex& out);

// ----- decode cache ------------------------------------------------------------------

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
    std::list<Item> order_;  // front = most recent
    std::unordered_map<std::string, std::list<Item>::iterator> items_;
    std::uint64_t hits_ = 0, misses_ = 0, evictions_ = 0;
};

// Decodes one clip and its skeleton from the library. Skeletons are shared
// between the clips that use them.
std::shared_ptr<const DecodedClip> load_clip(const ClipLibrary& library, const std::string& path,
                                             std::string* error = nullptr);
ClipCache::Loader library_loader(std::shared_ptr<const ClipLibrary> library);

}  // namespace dolly::vnmclip
