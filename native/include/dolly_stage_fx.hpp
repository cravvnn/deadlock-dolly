#pragma once
// Stage FX: stock Deadlock particle cues on the Anim timeline (dolly/stage_fx.py).
//
// A cue plays one stock effect ("particles/.../x.vpcf") from `start` for
// `duration` timeline seconds, at a world point (uid 0) or riding on a placed
// object (its origin, a character's pelvis, chest, head or a hand, or the
// muzzle of the gun it holds, plus an offset). The editor publishes the cues
// as DLYFX001 in the unused tail of the 64 KiB Anim page (kPageOffset), so the
// shared mapping does not grow.
//
// An attached cue's offset and angles are local to its anchor frame (see
// place_on_frame): a muzzle anchor uses the model's muzzle attachment, so +X
// runs along the barrel; a character's body anchor (pelvis, chest, head or a
// hand) uses that bone's full frame, so the effect turns with the bone; the
// origin anchor (and any object without a live rig) uses the object's facing
// (+X forward, +Y left, +Z up). A world cue (uid 0) keeps world values.
//
// This unit is engine-free: the wire decode / encode, the active-cue
// evaluator and the Reconciler that decides, frame by frame, which effects to
// spawn, move and release through an injected Backend. The Windows half
// (dolly_stage_fx_runtime_win.cpp) supplies the Source 2 particle calls and
// the object anchors.
#include <cstddef>
#include <cstdint>
#include <string>
#include "dolly_anim_timeline.hpp"

namespace dolly::stage_fx {

inline constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'F', 'X', '0', '0', '1'};
inline constexpr std::uint32_t kWireAbi = 1;
inline constexpr std::size_t kMaxCues = 32;
inline constexpr std::size_t kPathBytes = 184;
// The block's offset inside the Anim page (DLYANM01 ends at 56,624).
inline constexpr std::size_t kPageOffset = 57344;

inline constexpr float kStartMax = 300.0f;
inline constexpr float kDurationMin = 0.1f, kDurationMax = 300.0f, kDurationDefault = 3.0f;
inline constexpr float kScaleMin = 0.1f, kScaleMax = 10.0f;
// The Size slider's range (the wire still accepts kScaleMin..kScaleMax).
inline constexpr float kSizeMin = 0.1f, kSizeMax = 4.0f;
inline constexpr float kCp1Max = 2000.0f;
inline constexpr float kOffsetLimit = 1000.0f;
inline constexpr float kPositionLimit = 1000000.0f;
inline constexpr float kAngleLimit = 3600.0f;
// A clock step back by more than this restarts every live effect.
inline constexpr double kRewindTolerance = 0.05;
// The row id Browse FX never sends (reserved; the editor refuses it).
inline constexpr std::uint32_t kAddSentinel = 0xFFFFFFFFu;

// Muzzle, MuzzleL and MuzzleR were appended after Hand L: a block written
// before them never names them, so every older block still decodes.
enum class Anchor : std::uint32_t {
    Origin = 0,
    Pelvis,
    Chest,
    Head,
    HandR,
    HandL,
    Muzzle,
    MuzzleL,
    MuzzleR,
    Count
};
inline constexpr std::uint32_t kAnchorCount = std::uint32_t(Anchor::Count);
inline constexpr const char* kAnchorLabels[kAnchorCount] = {
    "Origin", "Pelvis", "Chest", "Head", "Hand R", "Hand L", "Muzzle", "Muzzle L", "Muzzle R"};
inline constexpr bool is_muzzle(Anchor anchor) noexcept {
    return anchor == Anchor::Muzzle || anchor == Anchor::MuzzleL || anchor == Anchor::MuzzleR;
}
// The short burst "+ Muzzle flash" spawns.
inline constexpr float kMuzzleBurst = 0.25f;
// A shooting / muzzle-flash effect that rides a character's gun muzzle when
// added on it (mirrors dolly/vpk_clip_events.py is_muzzle_fx): a file-name
// word "muzzle" / "shoot" anywhere, or inside particles/weapon_fx a flash,
// firing / fire, barrel, flamethrower or weapon effect. Impacts, blood,
// explosions, tracers, trails and projectiles never do.
inline bool is_muzzle_fx(const std::string& path) {
    std::string text;
    text.reserve(path.size());
    for (char c : path)
        text.push_back(c == '\\' ? '/' : (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c);
    for (const char* suffix : {"_c", ".vpcf"}) {
        const std::size_t n = std::char_traits<char>::length(suffix);
        if (text.size() >= n && text.compare(text.size() - n, n, suffix) == 0)
            text.resize(text.size() - n);
    }
    const std::size_t slash = text.rfind('/');
    const std::string folder = slash == std::string::npos ? std::string() : text.substr(0, slash);
    const std::string name = slash == std::string::npos ? text : text.substr(slash + 1);
    static const char* const kNot[] = {
        "impact", "impacts", "impact2", "hit", "blood", "splat", "splatter", "gore", "ground",
        "explode", "explosion", "explosions", "detonation", "tracer", "tracers", "trail", "trails",
        "projectile", "proj", "bullet", "bullets", "grenade", "debuff", "buff", "aoe", "warning",
        "shockwave", "reload", "dmg", "tgt", "target", "death", "decal", "world", "shell",
        "casing"};
    static const char* const kAlways[] = {"muzzle", "shoot", "shooting", "gunfire"};
    static const char* const kWeapon[] = {"flash", "firing",       "fire",   "barrel",
                                          "flamethrower", "weapon", "shotgun"};
    bool any = false, always = false, weapon = false;
    std::size_t start = 0;
    while (start <= name.size()) {
        std::size_t end = name.find_first_of("_-", start);
        if (end == std::string::npos)
            end = name.size();
        const std::string word = name.substr(start, end - start);
        if (!word.empty()) {
            any = true;
            for (const char* w : kNot)
                if (word == w)
                    return false;
            for (const char* w : kAlways)
                always = always || word == w;
            for (const char* w : kWeapon)
                weapon = weapon || word == w;
        }
        start = end + 1;
    }
    if (!any)
        return false;
    if (always)
        return true;
    return weapon && ("/" + folder + "/").find("/weapon_fx/") != std::string::npos;
}

#pragma pack(push, 1)
struct WireHeader {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t count;
};
struct WireCue {
    std::uint32_t id;
    std::uint32_t uid;
    std::uint32_t anchor;
    std::uint32_t flags;
    float start;
    float duration;
    float position[3];
    float angles[3];
    float scale;
    float cp1_radius;
    char path[kPathBytes];
};
// Flat, so the seqlock sequence is a top-level member at offset 8.
struct WireBlock {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t count;
    WireCue cues[kMaxCues];
};
#pragma pack(pop)
static_assert(sizeof(WireHeader) == 24, "DLYFX001 header is 24 bytes");
static_assert(sizeof(WireCue) == 240, "DLYFX001 cue is 240 bytes");
static_assert(sizeof(WireBlock) == 7704, "DLYFX001 block is 7,704 bytes");
static_assert(kPageOffset >= sizeof(anim::WireBlock), "DLYFX001 follows DLYANM01");
static_assert(kPageOffset + sizeof(WireBlock) <= anim::kPageBytes,
              "DLYFX001 fits the Anim page's tail");

struct Cue {
    std::uint32_t id = 0;
    std::uint32_t uid = 0;
    Anchor anchor = Anchor::Origin;
    std::uint8_t track = 0;
    float start = 0.0f;
    float duration = kDurationDefault;
    float position[3]{};
    float angles[3]{};
    float scale = 1.0f;
    float cp1_radius = 0.0f;
    char path[kPathBytes]{};
    double end() const noexcept { return double(start) + double(duration); }
    // Start inclusive, end exclusive.
    bool live(double t) const noexcept { return t >= double(start) && t < end(); }
    // Path, id, uid and anchor: a change of any restarts the effect. (A size
    // change restarts a resizable effect too; see Reconciler::frame.)
    bool same_identity(const Cue& other) const noexcept;
};

// ----- Size ------------------------------------------------------------------------
// The authored size of one stock effect (dolly_stage_fx_meta.hpp reads it from
// the compiled definition). `cp_index` (1..3) is the control point the effect
// reads numbers from, `base_value` its authored value and `scale_axes` the
// components that are sizes (bit i for component i); the other components
// (a duration, a count) are sent unchanged.
struct SizeSpec {
    bool resizable = false;
    int cp_index = 0;
    float base_value[3]{};
    std::uint32_t scale_axes = 0;
};
enum class SpecState : std::uint8_t { Loading = 0, Ready, Failed };
// The control point value `cue` sends under `spec`: the authored value with
// its size components times cue.scale (a saved cue's CP1 radius replaces the
// authored X when the effect sizes CP1.x). False when the effect is fixed
// size: nothing is sent.
bool size_control(const SizeSpec& spec, const Cue& cue, float out[3]) noexcept;

struct Config {
    std::uint32_t sequence = 0;
    std::uint32_t count = 0;
    Cue cues[kMaxCues];
    const Cue* find(std::uint32_t id) const noexcept;
};

// A stock effect path the engine creates from: ASCII [A-Za-z0-9_./-],
// "particles/" ... ".vpcf", no "..", "//" or backslash, under kPathBytes.
bool valid_path(const char* path, std::size_t capacity = kPathBytes) noexcept;
// Whole-block decode. A bad header, a bad cue (path, id 0 or repeated, a
// value out of range, stray flags, an anchor past Count, a world anchor on
// uid 0) rejects the block: the dock's cue index must match the editor's.
bool decode(const WireBlock& block, Config& out) noexcept;
// The block the editor would publish for `config` (tests and the smoke stub).
bool encode(const Config& config, std::uint32_t sequence, WireBlock& out) noexcept;

// Bit i set when cue i plays at `t`.
std::uint32_t active_mask(const Config& config, double t) noexcept;
// The latest cue end (0 without cues): the Anim timeline's fx_end.
double content_end(const Config& config) noexcept;
// Where an attached cue sits on its anchor frame: `base` is the frame's world
// origin and `rotation` its world rotation (unit quaternion x, y, z, w). The
// cue's position is an offset along the frame's axes and its angles (pitch,
// yaw, roll) turn the effect within the frame, so +X follows a barrel or the
// object's facing. False (outputs untouched) on a non-finite input.
bool place_on_frame(const float base[3], const float rotation[4], const Cue& cue,
                    float origin[3], float angles[3]) noexcept;
// A frame's rotation from Source angles (pitch, yaw, roll in degrees).
void angles_rotation(const float angles[3], float rotation[4]) noexcept;
// A bone's frame from the character's last solve, carried onto the root the
// object shows now: the bone's offset and turn relative to the solved root
// (`root_position`, `root_rotation`) applied to the shown root
// (`shown_position`, `shown_rotation`), so a body or muzzle anchor follows
// move keys between solves. Equal roots return the bone frame unchanged.
// Rotations are quaternions (x, y, z, w), normalized here. False (outputs
// untouched) on a non-finite input or a zero-length rotation.
bool rebase_frame(const float root_position[3], const float root_rotation[4],
                  const float shown_position[3], const float shown_rotation[4],
                  const float bone_position[3], const float bone_rotation[4], float base[3],
                  float rotation[4]) noexcept;
// "Dynamo Singularity" from ".../dynamo_singularity.vpcf".
std::string display_name(const char* path);

// Editor action payloads: `kind` 0 SceneAnimFxAdd (value the catalog row id;
// pose[0] uid, pose[1] anchor, pose[2] start, pose[3] length, pose[4..6] the
// world point for uid 0, else an offset within kOffsetLimit), 1
// SceneAnimFxEdit (value the cue index; pose[0] op: 0 move / trim pose[1]
// start, pose[2] length; 1 delete; 2 retarget pose[1] uid, pose[2] anchor,
// pose[3] scale, pose[4] CP1 radius, pose[5] track; 3 place pose[1..3] the
// offset (pose[4] 0) or the angles (pose[4] 1), or a reset of both (pose[4]
// 2, values 0), pose[6] 1 merges a drag into the previous step; 4 add the
// stock FX events of clip strip pose[1] (value 0); 5 add a muzzle flash on
// character pose[1] at pose[2] s on anchor pose[3] (a muzzle) for pose[4] s
// (value 0); unused values 0).
inline constexpr std::uint32_t kEditMove = 0, kEditDelete = 1, kEditRetarget = 2;
inline constexpr std::uint32_t kEditPlace = 3, kEditClipFx = 4, kEditMuzzle = 5;
inline constexpr std::uint32_t kEditCpKey = 6, kEditCpTrack = 7;
inline constexpr std::uint32_t kCpTrackSet = 0, kCpTrackDeleteKey = 1, kCpTrackClear = 2;
inline constexpr std::uint32_t kPlaceOffset = 0, kPlaceAngles = 1, kPlaceReset = 2;
// The Anim timeline's strip cap (anim_timeline.MAX_STRIPS).
inline constexpr std::uint32_t kClipStripMax = 64;
inline constexpr std::uint32_t kTrackMax = 7;
inline constexpr std::uint32_t kCueTrackShift = 8;
inline constexpr std::uint32_t kCueTrackMask = 0x700u;
bool valid_action(unsigned kind, double value, const double pose[7]) noexcept;

// ----- DLYFX002 Multi-CP Animation Tracks (CP0-CP3) --------------------------------
// Additive shared-memory extension page appended after kEditorFxFilterOffset +
// kEditorFxFilterPageBytes (2,297,856). Keeps every DLYFX001 offset invariant.
inline constexpr char kCpWireMagic[8] = {'D', 'L', 'Y', 'F', 'X', '0', '0', '2'};
inline constexpr std::uint32_t kCpWireAbi = 1;
inline constexpr std::uint32_t kCpCount = 4;
inline constexpr std::size_t kMaxCpTracks = 128;
inline constexpr std::size_t kMaxCpKeys = 512;
inline constexpr float kCpTimeMax = 300.0f;
inline constexpr float kCpValueLimit = kPositionLimit;
inline constexpr float kCpKeySameTime = 1e-4f;

enum class CpInterp : std::uint32_t {
    Linear = 0,
    Cubic = 1,
    Count
};
inline constexpr std::uint32_t kCpInterpCount = std::uint32_t(CpInterp::Count);
inline constexpr const char* kCpInterpLabels[kCpInterpCount] = {"Linear", "Cubic"};

#pragma pack(push, 1)
struct CpWireHeader {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t track_count;
    std::uint32_t key_count;
    std::uint32_t reserved;
};
struct CpWireTrack {
    std::uint32_t cue_id;
    std::uint32_t cp_index;
    std::uint32_t interp;
    std::uint32_t target_uid;
    std::uint32_t target_anchor;
    std::uint32_t first_key;
    std::uint32_t key_count;
    std::uint32_t flags;
};
struct CpWireKey {
    float t;
    float value[3];
};
// Flat, so the seqlock sequence is a top-level member at offset 8.
struct CpWireBlock {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t track_count;
    std::uint32_t key_count;
    std::uint32_t reserved;
    CpWireTrack tracks[kMaxCpTracks];
    CpWireKey keys[kMaxCpKeys];
};
#pragma pack(pop)
static_assert(sizeof(CpWireHeader) == 32, "DLYFX002 header is 32 bytes");
static_assert(sizeof(CpWireTrack) == 32, "DLYFX002 track is 32 bytes");
static_assert(sizeof(CpWireKey) == 16, "DLYFX002 key is 16 bytes");
static_assert(sizeof(CpWireBlock) == 12320, "DLYFX002 block is 12,320 bytes");
static_assert(sizeof(CpWireBlock) <= 16384, "DLYFX002 fits its 16 KiB extension page");
static_assert(offsetof(CpWireBlock, sequence) == 8, "DLYFX002 seqlock sequence at offset 8");

struct CpKey {
    float t = 0.0f;
    float value[3]{};
};

struct CpTrack {
    std::uint32_t cue_id = 0;
    std::uint32_t cp_index = 0;
    CpInterp interp = CpInterp::Linear;
    std::uint32_t target_uid = 0;
    Anchor target_anchor = Anchor::Origin;
    std::uint32_t first_key = 0;
    std::uint32_t key_count = 0;
};

struct CpConfig {
    std::uint32_t sequence = 0;
    std::uint32_t track_count = 0;
    std::uint32_t key_count = 0;
    CpTrack tracks[kMaxCpTracks]{};
    CpKey keys[kMaxCpKeys]{};
    const CpTrack* find_track(std::uint32_t cue_id, std::uint32_t cp_index) const noexcept;
};

bool decode_cp(const CpWireBlock& block, CpConfig& out) noexcept;
bool encode_cp(const CpConfig& config, std::uint32_t sequence, CpWireBlock& out) noexcept;
// Evaluate a CP track's keyframe curve at cue-relative time `local_t`.
// Returns false when `local_t` is non-finite or the track has no keys.
bool evaluate_cp_track(const CpTrack& track, const CpConfig& config, double local_t,
                       float out[3]) noexcept;

// ----- Reconciler ------------------------------------------------------------------
// The engine half the reconciler drives (Source 2 particles on Windows, a
// recorder in the tests). Handles are >= 0; create returns < 0 on failure.
struct Backend {
    virtual ~Backend() = default;
    virtual bool ready() noexcept = 0;
    // Opaque identity of the current particle manager (0 when unavailable). A
    // change between two non-zero tokens means a map reload swapped the manager
    // and every prior handle was already freed by the engine.
    virtual std::uintptr_t manager_token() noexcept { return ready() ? 1u : 0u; }
    virtual int create(const char* path) noexcept = 0;
    virtual void transform(int handle, const float origin[3], const float angles[3]) noexcept = 0;
    virtual void control(int handle, int point, const float value[3]) noexcept = 0;
    virtual void release(int handle) noexcept = 0;
    // Soft stop at a cue's natural end: stop emission so live particles fade
    // out cleanly (defaults to immediate release for test backends).
    virtual void release_soft(int handle) noexcept { release(handle); }
    // Advance one live particle handle by `dt` seconds when a paused replay
    // freezes Source 2's game clock (gpGlobals->frametime == 0).
    virtual void simulate_paused(int /*handle*/, float /*dt*/) noexcept {}
};
// Where one live cue sits at `t` (world origin and angles); false while its
// target is missing, which holds the effect where it was (or delays a spawn).
using Resolve = bool (*)(void* context, const Cue& cue, double t, float origin[3],
                         float angles[3]);
// The size spec of an effect path (non-blocking). Loading delays a spawn so
// its first burst is born at the authored size; Failed spawns it fixed size.
using SpecLookup = SpecState (*)(void* context, const char* path, SizeSpec& out);
// Resolve a CP track's target-object world anchor position at timeline time `t`.
using ResolveTarget = bool (*)(void* context, std::uint32_t uid, Anchor anchor, double t,
                               float origin[3]);

struct Diagnostics {
    std::uint32_t active_count = 0;
    std::uint32_t starts = 0;
    std::uint32_t failures = 0;
    std::uint32_t stops = 0;
    std::uint32_t rewinds = 0;
    std::uint32_t frames = 0;
    std::uint32_t paused_steps = 0;
};

class Reconciler {
public:
    // One rendered frame. `active` false (paused, no clock) or no config
    // releases everything; `seeking` or a rewind past kRewindTolerance
    // releases every live effect so the next frame replays its burst. A
    // backend that is not ready (no particle manager) forgets every handle
    // without releasing it: the engine already dropped them. `lookup` (null:
    // every effect fixed size) gives each path's size spec: a resizable
    // effect gets its size control point every frame, and a size change
    // restarts it so a burst is reborn at the new size; a fixed-size effect
    // never has a control point written. When `paused_game_clock` is true
    // (paused Replay mode while Anim Play or scrub drives cues), each live
    // handle is advanced by `wall_dt` via `backend.simulate_paused`.
    void frame(Backend& backend, const Config* config, double t, bool active, bool seeking,
               Resolve resolve, void* context, SpecLookup lookup = nullptr,
               void* lookup_context = nullptr, const CpConfig* cp_config = nullptr,
               ResolveTarget resolve_target = nullptr, bool paused_game_clock = false,
               float wall_dt = 0.0f) noexcept;
    // Release every owned handle (cue exit, teardown, disconnect).
    void stop_all(Backend& backend) noexcept;
    Diagnostics diagnostics() const noexcept;
    std::size_t live_handles() const noexcept;

private:
    struct Slot {
        bool used = false;
        bool failed = false;  // create refused: retried only once the cue leaves
        bool sized = false;   // spawned resizable: a size change restarts it
        int handle = -1;
        Cue cue{};
    };
    Slot slots_[kMaxCues]{};
    double last_time_ = 0.0;
    bool have_time_ = false;
    std::uintptr_t manager_token_ = 0;
    Diagnostics counts_{};
    void forget_all() noexcept;
    void release(Backend& backend, Slot& slot, bool soft = false) noexcept;
};

// ----- Isolated 3D Hover Preview (L3-12) -------------------------------------------
// Single reserved preview handle for Browse FX hover preview. Completely
// isolated from Reconciler, DLYFX001 cues, Project.anim_timeline and Undo.
struct PreviewRequest {
    bool active = false;
    float origin[3]{};
    float angles[3]{};
    char path[kPathBytes]{};
};

struct PreviewDiagnostics {
    bool active = false;
    std::uint32_t starts = 0;
    std::uint32_t switches = 0;
    std::uint32_t stops = 0;
    std::uint32_t failures = 0;
    std::uint32_t paused_steps = 0;
};

class PreviewController {
public:
    // Reconcile the single reserved preview handle for one frame.
    // Inactive, invalid or non-finite requests immediately destroy any live
    // handle. Switching paths destroys the old handle before spawning the new
    // one. A missing or changed particle manager forgets stale handles safely.
    // When `paused_game_clock` is true (paused Replay mode), steps the preview
    // handle by `wall_dt` so Browse FX hover and cue-menu previews animate live.
    void frame(Backend& backend, const PreviewRequest& request,
               bool paused_game_clock = false, float wall_dt = 0.0f) noexcept;
    // Immediately destroy any live preview handle (hover exit, tab change,
    // panel close, session teardown).
    void clear(Backend& backend) noexcept;
    bool has_live_handle() const noexcept { return handle_ >= 0; }
    int live_handle() const noexcept { return handle_; }
    const char* active_path() const noexcept { return active_path_; }
    PreviewDiagnostics diagnostics() const noexcept;

private:
    int handle_ = -1;
    bool failed_ = false;
    char active_path_[kPathBytes]{};
    std::uintptr_t manager_token_ = 0;
    PreviewDiagnostics counts_{};
    void forget() noexcept;
    void release(Backend& backend) noexcept;
};

}  // namespace dolly::stage_fx

// Windows only (dolly_stage_fx_runtime_win.cpp): the owned Source 2 particle
// handles of the Stage FX cues, driven once per rendered frame from the main
// view hook next to the classic camera particles. It reads the editor's
// decoded scene, timeline and cue snapshots itself (atomic loads, no IPC).
namespace dolly::stage_fx_runtime {
// `clock_time` is the Anim timeline clock (a playing shot's phase, the dock's
// Play or scrub); `active` while it moves or scrubs; `seeking` while a replay
// seek is in flight; `paused_game_clock` while a paused replay freezes Source 2's
// simulation delta (`wall_dt` advances previews and paused Anim FX playback).
void on_frame(double clock_time, bool active, bool seeking,
              bool paused_game_clock = false, double wall_dt = 0.0) noexcept;
// Whether live particle simulation during paused replays is available on this build.
bool paused_preview_available() noexcept;
// Release every owned effect (a disconnect, a session end). Safe from any
// thread: the engine calls run on the next rendered frame.
void disable() noexcept;
stage_fx::Diagnostics diagnostics() noexcept;
// Any thread: set or clear the isolated Browse FX 3D hover preview target.
// Reconciled on the game thread in on_frame(); never touches saved cues.
void set_preview(const char* path, const float origin[3], const float angles[3]) noexcept;
void clear_preview() noexcept;
stage_fx::PreviewDiagnostics preview_diagnostics() noexcept;
// Any thread: the size spec of stock effect `path` from the clip worker's
// cache (dolly_clip_service.hpp); Loading queues the read, never blocks.
stage_fx::SpecState size_spec(const char* path, stage_fx::SizeSpec& out) noexcept;
}  // namespace dolly::stage_fx_runtime
