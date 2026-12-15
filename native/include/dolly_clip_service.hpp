#pragma once
// Scene sandbox animation clips: the engine-free half of clip playback.
//
// One lazily started worker thread owns the game VPK's clip directory
// (vnmclip::ClipLibrary), a 32-clip LRU of decoded clips (vnmclip::ClipCache)
// and the per-character clip catalogs the Rig drawer browses. It decodes a
// clip and binds it to a character's skeleton by bone name. The game thread
// only picks up a ready `Prepared` clip and samples it: no disk I/O and no
// decoding ever runs in a frame. Requests run one at a time, so a whole
// shared catalog never competes with a decode for memory.
#include "dolly_rig_cloth.hpp"
#include "dolly_rig_constraints.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_stage_fx.hpp"
#include "dolly_vnmclip.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace dolly::clip_service {

// A spawned character as the worker needs it; immutable once built.
struct Shape {
    std::string model;  // lowercase "models/.../x.vmdl"
    std::shared_ptr<const rig::Skeleton> bind;
    // The idle preset's carried accessories (rig::resolve_attachments).
    std::vector<rig::Attachment> attach;
    // The skeleton with the idle preset's locals (the Idle base), or null when
    // the model has none. Same bones as `bind`.
    std::shared_ptr<const rig::Skeleton> idle;
};

// One clip bound to one character, ready to sample on the game thread.
struct Prepared {
    std::uint32_t id = 0;
    std::shared_ptr<const vnmclip::DecodedClip> clip;
    vnmclip::ClipBinding binding;
    // The carried accessories this clip leaves on their hands. The character's
    // own clip animates its weapon and book natively, so only the accessories
    // it does not drive stay attached; another character's clip keeps every
    // accessory in the hand (its retargeted weapon track would float off a hand
    // of different proportions).
    std::vector<rig::Attachment> attach;
    bool retargeted = false;
};

enum class State : std::uint8_t { Loading = 0, Ready, Failed };

// Accessories kept on their carriers under `binding` (see Prepared::attach).
std::vector<rig::Attachment> kept_attachments(const std::vector<rig::Attachment>& attach,
                                              const vnmclip::ClipBinding& binding);
// "models/heroes_staging/haze/clips" -> "Haze"; "models/animgraph2/..." -> "Shared".
std::string owner_label(std::string_view dir);
// Core humanoid bones a skeleton shares with another, by name.
std::size_t shared_core_bones(const rig::Skeleton& a, const rig::Skeleton& b);
// The catalog rows of one index.
void append_rows(const vnmclip::ClipIndex& index, bool own, const std::string& owner,
                 std::vector<scene_sandbox_runtime::ClipRow>& rows);

// The game's pak01_dir.vpk from the running executable (game/bin/win64 ->
// game/citadel); empty when it is not there.
std::filesystem::path game_vpk();
// Tests: use `vpk` (and no disk cache when `cache_dir` is empty).
void configure(const std::filesystem::path& vpk, const std::filesystem::path& cache_dir);

// Overlay thread (see scene_sandbox_runtime::clip_catalog).
std::shared_ptr<const scene_sandbox_runtime::ClipCatalog> catalog(const std::string& model,
                                                                  bool shared,
                                                                  const std::string& vpk_hint);
// Model-space bone origins (x, y, z per bone of `base`) of `prepared` at
// `time_s` on `base` (the bind or idle skeleton the clip is bound to): the
// Browse clips stick figure. `scratch` and `out` are reused, so a frame
// allocates nothing once they have grown; no I/O.
bool sample_positions(const Prepared& prepared, const rig::Skeleton& base, double time_s,
                      bool loop, bool in_place, std::vector<rig::BoneTransform>& scratch,
                      std::vector<float>& out) noexcept;

// Game thread: clip `id` bound to `shape`. Ready fills `out`; Loading queues
// the decode once; Failed for an unknown id or a clip that cannot bind.
State prepared(const std::shared_ptr<const Shape>& shape, std::uint32_t id,
               std::shared_ptr<const Prepared>& out);
// Game thread: the model's authored bone constraints bound to `shape`'s
// skeleton (plus the fallback twist chain for a model that has twist bones
// but no twist rules). The worker reads the compiled model once per path and
// binds it once per shape. Ready fills `out` (an empty rig when the model has
// no constraints); Loading queues the read once; Failed when the model cannot
// be read. The same read parses the model's cloth description (its FE body
// shapes, rods and control offsets): Ready also fills `cloth` when given,
// null for a model without one.
State constraints(const std::shared_ptr<const Shape>& shape,
                  std::shared_ptr<const rig::ConstraintRig>& out,
                  std::shared_ptr<const rig::ClothFeModel>* cloth = nullptr);
// Game thread: the bodygroups (mesh group names and default mask) of `model`
// (lowercase "models/.../x.vmdl"), read once per model path on the worker.
// Ready fills `out`; Loading queues the read once; Failed when the model
// cannot be read.
State mesh_groups(const std::string& model, std::shared_ptr<const rig::MeshGroups>& out);
// Any thread: the size spec (dolly_stage_fx_meta.hpp) of stock effect
// `vpcf_path` ("particles/.../x.vpcf"), read with its children once per path
// on the worker. Ready fills `out` (a fixed-size spec for an effect without a
// numeric size); Loading queues the read once; Failed when the effect cannot
// be read. Never blocks on I/O.
State fx_size_spec(const std::string& vpcf_path, std::shared_ptr<const stage_fx::SizeSpec>& out);
// A model's constraint list with its fallback twists, bound to `bind`.
std::shared_ptr<const rig::ConstraintRig> bind_model_constraints(const rig::ConstraintList& list,
                                                                 const rig::Skeleton& bind);
// Any thread: whether clip `clip_id` loops seamlessly (its last frame
// repeats the first): -1 while it has never been decoded, 0 no, 1 yes. Reads
// the worker's decoded metadata only; never decodes or blocks on I/O.
int seamless_state(std::uint32_t clip_id);
struct MotionMeta {
    int state = -1;  // -1 unknown, 0 none, 1 native, 2 foot-plant, 3 velocity fallback
    float speed = 0.0f;
    bool default_tie = false;
};
// Any thread: decoded root-motion summary for `clip_id` (never decodes).
MotionMeta motion_meta(std::uint32_t clip_id);
// Any thread: whether clip `clip_id` carries root motion (native or synthesized):
// -1 while it has never been decoded, 0 no, 1 yes. Reads cached metadata only.
int root_motion_state(std::uint32_t clip_id);
// Blocks until the worker has drained its queue (tests only).
bool wait_idle(int timeout_ms);
// Joins the worker and drops the library, caches and results.
void stop() noexcept;

}  // namespace dolly::clip_service
