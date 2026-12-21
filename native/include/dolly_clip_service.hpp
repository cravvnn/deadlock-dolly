#pragma once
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

struct Shape {
    std::string model;
    std::shared_ptr<const rig::Skeleton> bind;
    std::vector<rig::Attachment> attach;
    std::shared_ptr<const rig::Skeleton> idle;
};

struct Prepared {
    std::uint32_t id = 0;
    std::shared_ptr<const vnmclip::DecodedClip> clip;
    vnmclip::ClipBinding binding;
    std::vector<rig::Attachment> attach;
    bool retargeted = false;
};

enum class State : std::uint8_t { Loading = 0, Ready, Failed };

std::vector<rig::Attachment> kept_attachments(const std::vector<rig::Attachment>& attach,
                                              const vnmclip::ClipBinding& binding);
std::string owner_label(std::string_view dir);
std::size_t shared_core_bones(const rig::Skeleton& a, const rig::Skeleton& b);
void append_rows(const vnmclip::ClipIndex& index, bool own, const std::string& owner,
                 std::vector<scene_sandbox_runtime::ClipRow>& rows);

std::filesystem::path game_vpk();
void configure(const std::filesystem::path& vpk, const std::filesystem::path& cache_dir);

std::shared_ptr<const scene_sandbox_runtime::ClipCatalog> catalog(const std::string& model,
                                                                  bool shared,
                                                                  const std::string& vpk_hint);
bool sample_positions(const Prepared& prepared, const rig::Skeleton& base, double time_s,
                      bool loop, bool in_place, std::vector<rig::BoneTransform>& scratch,
                      std::vector<float>& out) noexcept;

State prepared(const std::shared_ptr<const Shape>& shape, std::uint32_t id,
               std::shared_ptr<const Prepared>& out);
State constraints(const std::shared_ptr<const Shape>& shape,
                  std::shared_ptr<const rig::ConstraintRig>& out,
                  std::shared_ptr<const rig::ClothFeModel>* cloth = nullptr);
State mesh_groups(const std::string& model, std::shared_ptr<const rig::MeshGroups>& out);
State fx_size_spec(const std::string& vpcf_path, std::shared_ptr<const stage_fx::SizeSpec>& out);
std::shared_ptr<const rig::ConstraintRig> bind_model_constraints(const rig::ConstraintList& list,
                                                                 const rig::Skeleton& bind);
int seamless_state(std::uint32_t clip_id);
struct MotionMeta {
    int state = -1;
    float speed = 0.0f;
    bool default_tie = false;
};
MotionMeta motion_meta(std::uint32_t clip_id);
int root_motion_state(std::uint32_t clip_id);
bool wait_idle(int timeout_ms);
void stop() noexcept;

}
