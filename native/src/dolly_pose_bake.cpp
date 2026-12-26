#include "dolly_pose_bake.hpp"

#include "dolly_rig_appearance.hpp"
#include "dolly_rig_expressions.hpp"
#include "dolly_rig_ik.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string_view>

namespace dolly::pose_bake {
namespace {

void write_error_buf(char* err_buf, std::uint32_t err_cap, std::string_view msg) noexcept {
    if (!err_buf || err_cap == 0)
        return;
    const std::size_t n = std::min<std::size_t>(msg.size(), std::size_t(err_cap - 1u));
    if (n > 0)
        std::memcpy(err_buf, msg.data(), n);
    err_buf[n] = '\0';
}

template <typename T>
void append_le(std::vector<std::uint8_t>& out, const T& val) {
    const std::size_t off = out.size();
    out.resize(off + sizeof(T));
    std::memcpy(out.data() + off, &val, sizeof(T));
}

void append_bytes(std::vector<std::uint8_t>& out, const void* data, std::size_t size) {
    if (size == 0)
        return;
    const std::size_t off = out.size();
    out.resize(off + size);
    std::memcpy(out.data() + off, data, size);
}

bool append_string(std::vector<std::uint8_t>& out, const std::string& s, std::string* error) {
    if (s.size() > 65535u) {
        if (error)
            *error = "string exceeds uint16 DLYBAK01 length limit";
        return false;
    }
    const std::uint16_t len = static_cast<std::uint16_t>(s.size());
    append_le(out, len);
    append_bytes(out, s.data(), len);
    return true;
}

struct Reader {
    const std::uint8_t* ptr = nullptr;
    std::size_t size = 0;
    std::size_t pos = 0;

    template <typename T>
    bool read(T& out) noexcept {
        if (pos + sizeof(T) > size)
            return false;
        std::memcpy(&out, ptr + pos, sizeof(T));
        pos += sizeof(T);
        return true;
    }

    bool read_string(std::string& out) {
        std::uint16_t len = 0;
        if (!read(len))
            return false;
        if (pos + len > size)
            return false;
        out.assign(reinterpret_cast<const char*>(ptr + pos), len);
        pos += len;
        return true;
    }
};

std::string compiled_vmdl_path(const scene_sandbox::Item& item) {
    std::string raw = item.wire_model[0] ? std::string(item.wire_model) : std::string(item.model);
    for (char& ch : raw) {
        if (ch == '\\')
            ch = '/';
    }
    while (!raw.empty() && raw.front() == '/')
        raw.erase(raw.begin());
    constexpr std::string_view kStockPrefix = "models/dolly_stock/";
    if (raw.size() > kStockPrefix.size() &&
        raw.compare(0, kStockPrefix.size(), kStockPrefix) == 0) {
        raw = "models/" + raw.substr(kStockPrefix.size());
    }
    if (raw.size() >= 5 && raw.compare(raw.size() - 5, 5, ".vmdl") == 0)
        raw += "_c";
    return raw;
}

struct PreparedClip {
    std::shared_ptr<const vnmclip::DecodedClip> clip;
    vnmclip::ClipBinding binding;
    std::vector<rig::Attachment> attach;
};

struct ActorRuntime {
    std::uint32_t uid = 0;
    std::string model_path;
    rig::Skeleton skeleton;
    rig::Skeleton idle;
    bool has_idle = false;
    std::vector<rig::Attachment> idle_attach;
    std::vector<rig::BoneClass> classes;
    rig::RigMap map;
    rig::ExpressionRig expressions;
    rig::IkRig ik;
    std::shared_ptr<rig::ConstraintRig> constraints;
    rig::TwistHistory twist;
    std::shared_ptr<rig::ClothRig> cloth;
    rig::ClothState cloth_state;
    rig::MorphRig morph_rig;
    rig::BoundMuzzle muzzles[rig::kMuzzleCount]{};
    std::vector<rig::BoneTransform> bind_model;
    std::unordered_map<std::uint32_t, PreparedClip> clips;

    // Scratch buffers reused across frames.
    rig::Skeleton clip_pose;
    rig::Skeleton shaped;
    rig::Skeleton lifted;
    std::vector<rig::BoneTransform> fade_a;
    std::vector<rig::BoneTransform> fade_b;
    std::vector<rig::BoneTransform> world_frames;
    rig::BoneTransform attach_frames[rig::kAttachPointCount]{};
    std::uint32_t attach_valid = 0;
    rig::BoneTransform muzzle_frames[rig::kMuzzleCount]{};
    std::uint32_t muzzle_valid = 0;
    std::vector<float> morph_scratch;
};

struct ChainContext {
    const ActorRuntime* actor = nullptr;
};

bool chain_motion_cb(void* ctx, const anim::Strip& strip, double clip_time,
                     anim::Planar& out) {
    const auto* cctx = static_cast<const ChainContext*>(ctx);
    if (!cctx || !cctx->actor)
        return false;
    const auto it = cctx->actor->clips.find(strip.clip_id);
    if (it == cctx->actor->clips.end() || !it->second.clip)
        return false;
    out = anim::planar_of(
        vnmclip::root_motion(*it->second.clip, clip_time, strip.loop, strip.in_place));
    return true;
}

const rig::Pose* shown_pose_at(const rig::PoseConfig& rigs, const anim::Timeline& timeline,
                               std::uint32_t uid, double t, rig::Pose& keyed) {
    const rig::Pose* published = rigs.find(uid);
    if (!timeline.has_poses(uid))
        return published;
    rig::Pose sampled;
    if (!anim::evaluate_pose(timeline, uid, t, sampled))
        return published;
    keyed = published ? *published : rig::Pose{};
    keyed.controls = sampled.controls;
    keyed.bones = std::move(sampled.bones);
    keyed.details = sampled.details;
    keyed.ik = sampled.ik;
    keyed.root_pos = sampled.root_pos;
    keyed.root_rot = sampled.root_rot;
    rig::ClothSettings cloth;
    if (anim::evaluate_cloth(timeline, uid, t, cloth))
        keyed.cloth = cloth;
    return &keyed;
}

bool evaluate_actor_clips(ActorRuntime& actor, const anim::Timeline& timeline,
                          const rig::Pose* pose, double t, double start_s,
                          const rig::Skeleton& base, bool& out_drives_legs,
                          const std::vector<rig::Attachment>*& out_attach) {
    out_drives_legs = false;
    out_attach = nullptr;
    const std::size_t bones = actor.skeleton.size();
    if (bones == 0 || actor.clip_pose.bind_local.size() != bones)
        return false;

    if (timeline.has_strips(actor.uid)) {
        anim::ClipLayer layers[anim::kMaxActiveClips];
        const std::size_t count =
            anim::clip_layers(timeline, actor.uid, t, layers, anim::kMaxActiveClips);
        if (count == 0)
            return false;

        const PreparedClip* prepped[anim::kMaxActiveClips]{};
        bool ready[anim::kMaxActiveClips]{};
        std::size_t ready_count = 0;
        std::size_t dominant = 0;
        float dominant_weight = -1.0f;
        for (std::size_t i = 0; i < count; ++i) {
            const auto it = actor.clips.find(layers[i].strip->clip_id);
            if (it != actor.clips.end() && it->second.clip) {
                prepped[i] = &it->second;
                ready[i] = true;
                ++ready_count;
                const float score = layers[i].weight * layers[i].strip->weight;
                if (score >= dominant_weight) {
                    dominant_weight = score;
                    dominant = i;
                }
            }
        }
        if (ready_count == 0)
            return false;

        ChainContext cctx{&actor};
        auto sample_layer = [&](std::size_t i, double clip_time, rig::BoneTransform* dst) {
            const anim::Strip& strip = *layers[i].strip;
            if (!vnmclip::sample_clip(*prepped[i]->clip, prepped[i]->binding, base, clip_time,
                                      strip.loop, strip.in_place, dst, bones))
                return false;
            anim::Planar offset;
            anim::chain_offset(timeline, layers[i].index, &chain_motion_cb, &cctx, offset);
            if (offset.x != 0.0f || offset.y != 0.0f || offset.yaw != 0.0f) {
                const rig::BoneTransform shift = anim::planar_transform(offset);
                for (std::size_t bone = 0; bone < bones; ++bone) {
                    if (bone >= base.parents.size() || base.parents[bone] < 0)
                        dst[bone] = rig::concat(shift, dst[bone]);
                }
            }
            return true;
        };

        const rig::BoneClass* cls =
            actor.classes.size() == bones ? actor.classes.data() : nullptr;
        const rig::BoneTransform* bind_rest = actor.skeleton.bind_local.data();
        rig::BoneTransform* out_pose = actor.clip_pose.bind_local.data();
        std::copy_n(base.bind_local.data(), bones, out_pose);
        actor.fade_a.resize(bones);
        actor.fade_b.resize(bones);
        std::vector<rig::BoneTransform> clip_first_rest;
        bool has_applied = false;
        for (std::size_t i = 0; i < count; ++i) {
            if (!ready[i])
                continue;
            const anim::Strip& strip = *layers[i].strip;
            if (!sample_layer(i, layers[i].clip_time, actor.fade_b.data()))
                return false;
            const bool masked_or_add =
                strip.mask != anim::StripMask::Full || strip.additive || strip.weight < 0.995f;
            const float eff_w = has_applied ? (strip.weight * layers[i].weight) : strip.weight;
            if (masked_or_add) {
                const rig::BoneTransform* rest_ptr = bind_rest;
                if (strip.additive) {
                    if (strip.additive_ref == anim::AdditiveRef::Identity) {
                        rest_ptr = nullptr;
                    } else if (strip.additive_ref == anim::AdditiveRef::ClipFirstFrame) {
                        clip_first_rest.resize(bones);
                        if (!vnmclip::sample_clip(*prepped[i]->clip, prepped[i]->binding,
                                                  actor.skeleton, double(strip.trim_in),
                                                  strip.loop, strip.in_place,
                                                  clip_first_rest.data(), bones))
                            return false;
                        rest_ptr = clip_first_rest.data();
                    }
                }
                std::copy_n(out_pose, bones, actor.fade_a.data());
                if (!anim::blend_frames_masked(actor.fade_a.data(), actor.fade_b.data(), rest_ptr,
                                               cls, bones, strip.mask, strip.additive, eff_w,
                                               out_pose))
                    return false;
            } else if (!has_applied) {
                std::copy_n(actor.fade_b.data(), bones, out_pose);
            } else {
                std::copy_n(out_pose, bones, actor.fade_a.data());
                if (!anim::blend_frames(actor.fade_a.data(), actor.fade_b.data(), bones, eff_w,
                                        out_pose))
                    return false;
            }
            if (anim::strip_drives_legs(strip.mask))
                out_drives_legs = true;
            has_applied = true;
        }
        if (has_applied) {
            out_attach = &prepped[dominant]->attach;
            return true;
        }
        return false;
    }

    if (pose && pose->clip.active()) {
        const auto it = actor.clips.find(pose->clip.id);
        if (it == actor.clips.end() || !it->second.clip)
            return false;
        const double ct = pose->clip.paused
                              ? double(pose->clip.time)
                              : double(pose->clip.time) + (t - start_s) * double(pose->clip.speed);
        if (!vnmclip::sample_clip(*it->second.clip, it->second.binding, base, ct, pose->clip.loop,
                                  pose->clip.in_place, actor.clip_pose.bind_local.data(), bones))
            return false;
        out_drives_legs = !pose->clip.paused;
        out_attach = &it->second.attach;
        return true;
    }
    return false;
}

bool solve_actor_frame(ActorRuntime& actor, const scene_sandbox::Item& item,
                       const scene_sandbox::Config& frame_sandbox,
                       const rig::PoseConfig& rigs, const anim::Timeline& timeline,
                       const std::unordered_map<std::uint32_t, ActorRuntime*>& actor_by_uid,
                       double t, double start_s, float dt, bool cloth_cut,
                       std::vector<rig::BoneTransform>& out_model,
                       std::vector<float>& out_morphs,
                       rig::BoneTransform* out_root_offset = nullptr) {
    scene_sandbox::Transform tf{};
    if (!scene_sandbox::build_transform(item, tf))
        return false;
    rig::BoneTransform root{};
    for (int a = 0; a < 3; ++a)
        root.position[a] = tf.position[a];
    root.scale = tf.scale;
    root.rotation = {tf.quat[0], tf.quat[1], tf.quat[2], tf.quat[3]};

    rig::Pose keyed;
    const rig::Pose* pose = shown_pose_at(rigs, timeline, item.uid, t, keyed);
    const bool bind_preview = rig::shows_bind(pose);
    if (bind_preview)
        pose = nullptr;

    const bool idle = pose && pose->preset == rig::Preset::Idle && actor.has_idle;
    const rig::Skeleton& pre_clip_base = idle ? actor.idle : actor.skeleton;

    bool clip_drives_legs = false;
    const std::vector<rig::Attachment>* clip_attach = nullptr;
    const bool clipped = !bind_preview && evaluate_actor_clips(actor, timeline, pose, t, start_s,
                                                               pre_clip_base, clip_drives_legs,
                                                               clip_attach);

    rig::Pose unpinned;
    if (clipped && clip_drives_legs && pose && rig::without_leg_pins(*pose, unpinned))
        pose = &unpinned;

    const rig::BoneTransform pose_root_offset =
        (pose && pose->root_active()) ? rig::root_transform(*pose) : rig::BoneTransform{};
    root = rig::posed_root(root, pose);
    const rig::Skeleton& base = clipped ? actor.clip_pose : pre_clip_base;
    const rig::Skeleton* upright = clipped ? &actor.skeleton : nullptr;
    const rig::Skeleton* face_ref = (clipped || idle) ? &actor.skeleton : nullptr;

    const bool details = pose && !pose->details_default() && actor.expressions.fits(base);
    const rig::Skeleton& shown =
        details && rig::shape_skeleton(base, actor.skeleton, actor.expressions, *pose,
                                       actor.shaped, face_ref)
            ? actor.shaped
            : base;

    rig::LookTarget look{};
    if (details && pose->looking() && (actor.expressions.features & rig::kFeatureEyes)) {
        if (pose->look_aim.mode == rig::LookMode::Point) {
            const double pt[3] = {pose->look_aim.point[0], pose->look_aim.point[1],
                                  pose->look_aim.point[2]};
            rig::look_target(root, pt, look);
        } else if (pose->look_aim.mode == rig::LookMode::Object && pose->look_aim.uid != 0 &&
                   pose->look_aim.uid != item.uid) {
            if (const scene_sandbox::Item* tgt = frame_sandbox.find(pose->look_aim.uid)) {
                const double pt[3] = {tgt->position[0], tgt->position[1],
                                      tgt->position[2] + (tgt->rig() ? 64.0 * tgt->scale : 0.0)};
                rig::look_target(root, pt, look);
            }
        }
    }

    std::vector<rig::Quat> deltas =
        pose && pose->edited()
            ? rig::character_deltas(shown, actor.map, details ? &actor.expressions : nullptr,
                                    *pose, look.valid ? &look : nullptr, upright, face_ref)
            : std::vector<rig::Quat>{};

    static const std::vector<rig::Attachment> kNoneAttach;
    const std::vector<rig::Attachment>& attach =
        (clipped && clip_attach) ? *clip_attach : (idle ? actor.idle_attach : kNoneAttach);

    const rig::Skeleton* posed_on = &shown;
    if (actor.ik.fits(shown) && pose && pose->ik.active()) {
        rig::LimbIk resolved_ik = pose->ik;
        auto resolve_space_frame = [&](rig::IkSpace space, std::uint32_t ref_uid,
                                       std::uint32_t ref_bone,
                                       rig::BoneTransform& frame_out) -> bool {
            if (space == rig::IkSpace::Model) {
                frame_out = root;
                return true;
            }
            if (space == rig::IkSpace::World) {
                frame_out = rig::BoneTransform{};
                return true;
            }
            if (space == rig::IkSpace::Pelvis) {
                if (actor.ik.pelvis >= 0 && std::size_t(actor.ik.pelvis) < shown.size()) {
                    int chain[32]{};
                    int depth = 0;
                    for (int b = actor.ik.pelvis;
                         b >= 0 && std::size_t(b) < shown.size() && depth < 32;
                         b = shown.parents[std::size_t(b)]) {
                        chain[depth++] = b;
                    }
                    rig::BoneTransform model_tf{};
                    for (int ci = depth - 1; ci >= 0; --ci) {
                        const std::size_t bi = std::size_t(chain[ci]);
                        rig::BoneTransform local = shown.bind_local[bi];
                        if (bi < deltas.size()) {
                            local.rotation = rig::quat_normalize(
                                rig::quat_multiply(deltas[bi], local.rotation));
                        }
                        model_tf = rig::concat(model_tf, local);
                    }
                    model_tf.position[2] += resolved_ik.pelvis_z;
                    frame_out = rig::concat(root, model_tf);
                    frame_out.rotation = rig::quat_normalize(frame_out.rotation);
                    return true;
                }
                frame_out = root;
                return true;
            }
            if (space == rig::IkSpace::Object && ref_uid != 0 && ref_uid != item.uid) {
                if (ref_bone != 0) {
                    const auto ait = actor_by_uid.find(ref_uid);
                    if (ait != actor_by_uid.end() && ait->second) {
                        const ActorRuntime& other = *ait->second;
                        const std::size_t n =
                            std::min(other.skeleton.names.size(), other.world_frames.size());
                        for (std::size_t bi = 0; bi < n; ++bi) {
                            if (rig::bone_key(other.skeleton.names[bi]) == ref_bone) {
                                frame_out = other.world_frames[bi];
                                return true;
                            }
                        }
                    }
                }
                if (const scene_sandbox::Item* ref_item = frame_sandbox.find(ref_uid)) {
                    scene_sandbox::Transform ptf{};
                    if (scene_sandbox::build_transform(*ref_item, ptf)) {
                        frame_out = rig::BoneTransform{};
                        for (int a = 0; a < 3; ++a)
                            frame_out.position[a] = ptf.position[a];
                        frame_out.rotation = {ptf.quat[0], ptf.quat[1], ptf.quat[2], ptf.quat[3]};
                        frame_out.scale = ptf.scale;
                        return true;
                    }
                }
            }
            return false;
        };

        for (std::size_t limb_i = 0; limb_i < rig::kLimbCount; ++limb_i) {
            auto& lt = resolved_ik.limbs[limb_i];
            if (!lt.enabled)
                continue;
            if (lt.target_space != rig::IkSpace::Model) {
                rig::BoneTransform src_tf{};
                float model_pt[3]{};
                if (resolve_space_frame(lt.target_space, lt.target_space_uid, lt.target_space_bone,
                                        src_tf) &&
                    rig::ik_space_convert_point(src_tf, root, lt.target, model_pt)) {
                    for (int a = 0; a < 3; ++a)
                        lt.target[a] = model_pt[a];
                }
            }
            if (lt.pole_mode == rig::PoleMode::Position &&
                lt.pole_space != rig::IkSpace::Model) {
                rig::BoneTransform src_tf{};
                float model_pole[3]{};
                if (resolve_space_frame(lt.pole_space, lt.pole_space_uid, lt.pole_space_bone,
                                        src_tf) &&
                    rig::ik_space_convert_point(src_tf, root, lt.pole, model_pole)) {
                    for (int a = 0; a < 3; ++a)
                        lt.pole[a] = model_pole[a];
                }
            }
        }
        if (rig::apply_limb_ik(shown, attach, actor.ik, resolved_ik, deltas, actor.lifted))
            posed_on = &actor.lifted;
    }

    rig::ConstrainedSolve constrained;
    if (!rig::solve_constrained(*posed_on, deltas, attach, actor.constraints.get(),
                                actor.constraints ? &actor.twist : nullptr, constrained, false) ||
        constrained.model.size() != actor.skeleton.size()) {
        return false;
    }

    if (bind_preview) {
        actor.cloth_state.reset();
    } else if (actor.cloth && !actor.cloth->empty()) {
        const rig::ClothSettings cset = pose ? pose->cloth : rig::ClothSettings{};
        const rig::ClothEnvironment env = rig::cloth_environment(false, 0.0f, 0.0f, 1.0f);
        if (cloth_cut || dt <= 0.0f) {
            rig::ClothStep step{};
            step.dt = 0.0f;
            step.cut = cloth_cut;
            step.pose = pose;
            rig::apply_cloth(*actor.cloth, cset, env, step, root, constrained.model,
                             actor.cloth_state);
        } else {
            // Fixed 1/60s substeps so low-fps bakes (e.g. 24fps) match 60Hz cloth physics.
            float rem = dt;
            while (rem > 1e-6f) {
                const float sub = std::min(rem, rig::kClothSubstep);
                rig::ClothStep step{};
                step.dt = sub;
                step.cut = false;
                step.pose = pose;
                rig::apply_cloth(*actor.cloth, cset, env, step, root, constrained.model,
                                 actor.cloth_state);
                rem -= sub;
            }
        }
    }

    rig::BoneTransform world_root = root;
    world_root.rotation = rig::quat_normalize(world_root.rotation);
    actor.world_frames.resize(constrained.model.size());
    for (std::size_t b = 0; b < constrained.model.size(); ++b) {
        rig::BoneTransform frame = rig::concat(world_root, constrained.model[b]);
        frame.rotation = rig::quat_normalize(frame.rotation);
        actor.world_frames[b] = frame;
    }
    actor.attach_valid = 0;
    for (std::size_t pt = 0; pt < rig::kAttachPointCount; ++pt) {
        const int bone = rig::attach_bone(actor.map, rig::AttachPoint(pt));
        if (bone < 0 || std::size_t(bone) >= constrained.model.size())
            continue;
        rig::BoneTransform frame = rig::concat(world_root, constrained.model[std::size_t(bone)]);
        frame.rotation = rig::quat_normalize(frame.rotation);
        actor.attach_frames[pt] = frame;
        actor.attach_valid |= (1u << pt);
    }
    actor.muzzle_valid = 0;
    for (std::size_t slot = 0; slot < rig::kMuzzleCount; ++slot) {
        const rig::BoundMuzzle& muzzle = actor.muzzles[slot];
        if (muzzle.bone < 0 || std::size_t(muzzle.bone) >= constrained.model.size())
            continue;
        rig::BoneTransform local{};
        for (int a = 0; a < 3; ++a)
            local.position[a] = muzzle.position[a];
        local.rotation = muzzle.rotation;
        rig::BoneTransform frame = rig::concat(
            rig::concat(world_root, constrained.model[std::size_t(muzzle.bone)]), local);
        frame.rotation = rig::quat_normalize(frame.rotation);
        actor.muzzle_frames[slot] = frame;
        actor.muzzle_valid |= (1u << slot);
    }

    if (actor.morph_rig.usable()) {
        if (pose)
            rig::solve_morph_weights(actor.morph_rig, *pose, out_morphs);
        else
            out_morphs.assign(actor.morph_rig.controllers.size(), 0.0f);
    } else {
        out_morphs.clear();
    }

    if (out_root_offset)
        *out_root_offset = pose_root_offset;
    out_model = std::move(constrained.model);
    return true;
}

std::vector<BakedCollider> extract_colliders(const ActorRuntime& actor) {
    std::vector<BakedCollider> out;
    if (!actor.cloth)
        return out;
    out.reserve(actor.cloth->colliders.size());
    for (const rig::ClothCollider& col : actor.cloth->colliders) {
        if (col.bone[0] < 0 || std::size_t(col.bone[0]) >= actor.skeleton.size())
            continue;
        BakedCollider bc{};
        bc.bone_index = col.bone[0];
        bc.r0 = col.radius[0];
        bc.r1 = col.radius[1];
        for (int a = 0; a < 3; ++a)
            bc.p0[a] = col.center[0][a];
        if (col.bone[1] >= 0 && col.bone[1] != col.bone[0] &&
            std::size_t(col.bone[1]) < actor.bind_model.size() &&
            std::size_t(col.bone[0]) < actor.bind_model.size()) {
            // Express p1 in bone[0]'s bind-local frame so Blender capsule meshes parent cleanly.
            const rig::BoneTransform b1_to_b0 = rig::concat(
                rig::inverse_transform(actor.bind_model[std::size_t(col.bone[0])]),
                actor.bind_model[std::size_t(col.bone[1])]);
            float rot[3]{};
            rig::quat_rotate(b1_to_b0.rotation, col.center[1], rot);
            for (int a = 0; a < 3; ++a)
                bc.p1[a] = b1_to_b0.position[a] + rot[a] * b1_to_b0.scale;
        } else {
            for (int a = 0; a < 3; ++a)
                bc.p1[a] = col.center[1][a];
        }
        out.push_back(bc);
    }
    return out;
}

void collect_needed_clip_ids(const rig::PoseConfig& rigs, const anim::Timeline& timeline,
                             std::uint32_t uid, std::vector<std::uint32_t>& out_ids) {
    auto add = [&](std::uint32_t id) {
        if (id != 0 && std::find(out_ids.begin(), out_ids.end(), id) == out_ids.end())
            out_ids.push_back(id);
    };
    if (const rig::Pose* p = rigs.find(uid)) {
        if (p->clip.active())
            add(p->clip.id);
    }
    for (const anim::Strip& s : timeline.strips) {
        if (s.uid == uid)
            add(s.clip_id);
    }
}

void load_vpk_clips(const vnmclip::ClipLibrary& library, const std::string& vmdl_path,
                    const std::vector<std::uint32_t>& needed_ids, ActorRuntime& actor) {
    if (needed_ids.empty())
        return;
    std::vector<std::string> dirs = vnmclip::hero_clip_dirs(library, vmdl_path);
    const std::vector<std::string> shared = vnmclip::shared_clip_dirs(library, dirs);
    dirs.insert(dirs.end(), shared.begin(), shared.end());

    std::unordered_map<std::uint32_t, std::string> id_to_path;
    for (const std::string& dir : dirs) {
        const auto* files = library.clips_in(dir);
        if (!files)
            continue;
        for (const auto& f : *files) {
            const std::string full = dir.empty() ? f.name : (dir + "/" + f.name);
            const std::uint32_t cid = vnmclip::clip_id(full);
            if (std::find(needed_ids.begin(), needed_ids.end(), cid) != needed_ids.end()) {
                id_to_path[cid] = full;
            }
            const std::string base = vnmclip::base_clip_path(full);
            const std::uint32_t bid = vnmclip::clip_id(base);
            if (std::find(needed_ids.begin(), needed_ids.end(), bid) != needed_ids.end()) {
                if (vnmclip::is_non_additive_variant(full) || id_to_path.find(bid) == id_to_path.end())
                    id_to_path[bid] = full;
            }
        }
    }

    for (std::uint32_t cid : needed_ids) {
        const auto it = id_to_path.find(cid);
        if (it == id_to_path.end())
            continue;
        std::shared_ptr<const vnmclip::DecodedClip> clip = vnmclip::load_clip(library, it->second);
        if (!clip || !clip->valid())
            continue;
        PreparedClip prep;
        if (!vnmclip::make_binding(*clip, actor.skeleton, prep.binding))
            continue;
        prep.clip = std::move(clip);
        actor.clips.emplace(cid, std::move(prep));
    }
}

void build_actor_runtime(ActorRuntime& actor, const rig::ConstraintList& raw_constraints,
                         const rig::ClothFeModel* fe_model,
                         const std::vector<rig::FlexControllerDesc>& morph_descs) {
    actor.classes = rig::classify(actor.skeleton);
    actor.map = rig::build_rig_map(actor.skeleton, actor.classes);
    actor.clip_pose = actor.skeleton;
    actor.bind_model.clear();
    rig::solve_model(actor.skeleton, {}, actor.bind_model);

    if (const rig::PresetEntry* preset = rig::find_idle_preset(actor.model_path)) {
        if (rig::apply_preset(actor.skeleton, rig::preset_bones(*preset), preset->count,
                              actor.idle) > 0) {
            actor.has_idle = true;
            actor.idle_attach = rig::resolve_attachments(
                actor.idle, rig::preset_attachments(*preset), preset->attach_count);
        }
    }

    rig::ConstraintList clist = raw_constraints;
    rig::add_fallback_twists(actor.skeleton, clist);
    auto bound_constraints =
        std::make_shared<rig::ConstraintRig>(rig::bind_constraints(clist, actor.skeleton));
    for (std::size_t slot = 0; slot < rig::kMuzzleCount; ++slot)
        actor.muzzles[slot] = bound_constraints->muzzles[slot];
    if (!bound_constraints->empty() && bound_constraints->fits(actor.skeleton))
        actor.constraints = std::move(bound_constraints);

    actor.expressions =
        rig::build_expression_rig(actor.skeleton, actor.classes, actor.map, actor.model_path);
    actor.ik = rig::build_ik_rig(actor.skeleton, actor.map);

    actor.morph_rig = rig::build_morph_rig(
        morph_descs.empty() ? canonical_facs_controllers() : morph_descs);
    if (actor.morph_rig.has_jaw())
        actor.expressions.morph_jaw = true;

    const std::vector<char>* constrained_mask =
        actor.constraints && actor.constraints->fits(actor.skeleton)
            ? &actor.constraints->constrained
            : nullptr;
    rig::ConstrainedSolve rest_solve;
    const bool has_rest =
        fe_model && actor.has_idle &&
        rig::solve_constrained(actor.idle, {}, actor.idle_attach, actor.constraints.get(), nullptr,
                               rest_solve);
    auto cloth = std::make_shared<rig::ClothRig>(rig::build_cloth_rig(
        actor.skeleton, actor.classes, constrained_mask, fe_model,
        has_rest ? &rest_solve.model : nullptr));
    if (!cloth->empty() && cloth->fits(actor.skeleton))
        actor.cloth = std::move(cloth);
}

}  // namespace

std::vector<rig::FlexControllerDesc> canonical_facs_controllers() {
    std::vector<rig::FlexControllerDesc> out;
    out.reserve(46);
    for (std::size_t i = 0; i < rig::kMorphControlCount; ++i) {
        const auto ctrl = static_cast<rig::MorphControl>(i);
        const char* base = rig::morph_control_name(ctrl);
        const bool bipolar = (ctrl == rig::MorphControl::EyeClosedAndLidRaiser ||
                              ctrl == rig::MorphControl::JawSuckAndThrust);
        const float min_v = bipolar ? -1.0f : 0.0f;
        if (rig::morph_control_sided(ctrl)) {
            out.push_back({std::string(base) + "L", min_v, 1.0f});
            out.push_back({std::string(base) + "R", min_v, 1.0f});
        } else {
            out.push_back({std::string(base), min_v, 1.0f});
        }
    }
    return out;
}

std::array<float, 16> to_row_matrix4(const rig::BoneTransform& tf) noexcept {
    const rig::Matrix3x4 m = rig::to_matrix(tf);
    // Matrix3x4 stores columns 0..2 as basis vectors and column 3 as translation.
    // Transpose to OpenUSD row-vector 4x4 (row 3 = translation).
    return {
        m.m[0][0], m.m[1][0], m.m[2][0], 0.0f,
        m.m[0][1], m.m[1][1], m.m[2][1], 0.0f,
        m.m[0][2], m.m[1][2], m.m[2][2], 0.0f,
        m.m[0][3], m.m[1][3], m.m[2][3], 1.0f,
    };
}

bool serialize_baked_scene(const BakedScene& scene, std::vector<std::uint8_t>& out_blob,
                           std::string* error) {
    out_blob.clear();
    if (scene.version != kBakeVersion) {
        if (error)
            *error = "unsupported DLYBAK01 version";
        return false;
    }
    if (!std::isfinite(scene.fps) || scene.fps <= 0.0f || !std::isfinite(scene.start_s)) {
        if (error)
            *error = "non-finite bake timing metadata";
        return false;
    }

    append_bytes(out_blob, kBakeMagic, 8);
    append_le<std::uint32_t>(out_blob, scene.version);
    append_le<std::uint32_t>(out_blob, scene.frame_count);
    append_le<float>(out_blob, scene.fps);
    append_le<float>(out_blob, scene.start_s);
    append_le<std::uint32_t>(out_blob, static_cast<std::uint32_t>(scene.actors.size()));
    append_le<std::uint32_t>(out_blob, static_cast<std::uint32_t>(scene.xforms.size()));

    for (const ActorBake& actor : scene.actors) {
        const std::uint32_t jcount = static_cast<std::uint32_t>(actor.joint_names.size());
        const std::uint32_t mcount = static_cast<std::uint32_t>(actor.morph_names.size());
        const std::uint32_t ccount = static_cast<std::uint32_t>(actor.colliders.size());
        if (actor.parent_indices.size() != jcount || actor.bind_matrices.size() != jcount ||
            actor.rest_matrices.size() != jcount ||
            actor.joint_samples.size() != std::size_t(scene.frame_count) * jcount ||
            actor.morph_weights.size() != std::size_t(scene.frame_count) * mcount) {
            if (error)
                *error = "inconsistent ActorBake array sizes";
            return false;
        }
        append_le<std::uint32_t>(out_blob, actor.uid);
        append_le<std::uint32_t>(out_blob, jcount);
        append_le<std::uint32_t>(out_blob, mcount);
        append_le<std::uint32_t>(out_blob, ccount);
        for (const std::string& jn : actor.joint_names) {
            if (!append_string(out_blob, jn, error))
                return false;
        }
        for (std::int16_t parent : actor.parent_indices)
            append_le<std::int16_t>(out_blob, parent);
        for (const auto& mat : actor.bind_matrices)
            append_bytes(out_blob, mat.data(), sizeof(float) * 16u);
        for (const auto& mat : actor.rest_matrices)
            append_bytes(out_blob, mat.data(), sizeof(float) * 16u);
        for (const std::string& mn : actor.morph_names) {
            if (!append_string(out_blob, mn, error))
                return false;
        }
        for (const BakedCollider& col : actor.colliders) {
            append_le<std::int32_t>(out_blob, col.bone_index);
            append_bytes(out_blob, col.p0, sizeof(float) * 3u);
            append_bytes(out_blob, col.p1, sizeof(float) * 3u);
            append_le<float>(out_blob, col.r0);
            append_le<float>(out_blob, col.r1);
        }
        for (const JointSample& js : actor.joint_samples) {
            const float vals[7] = {js.tx, js.ty, js.tz, js.qx, js.qy, js.qz, js.qw};
            append_bytes(out_blob, vals, sizeof(vals));
        }
        if (!actor.morph_weights.empty()) {
            append_bytes(out_blob, actor.morph_weights.data(),
                         actor.morph_weights.size() * sizeof(float));
        }
    }

    for (const XformBake& xf : scene.xforms) {
        if (xf.samples.size() != scene.frame_count) {
            if (error)
                *error = "inconsistent XformBake frame count";
            return false;
        }
        append_le<std::uint32_t>(out_blob, xf.uid);
        for (const XformSample& s : xf.samples) {
            const float vals[7] = {s.tx, s.ty, s.tz, s.pitch, s.yaw, s.roll, s.scale};
            append_bytes(out_blob, vals, sizeof(vals));
        }
        for (const XformSample& s : xf.samples)
            append_le<std::uint8_t>(out_blob, s.visible ? 1u : 0u);
    }
    return true;
}

bool deserialize_baked_scene(const std::uint8_t* data, std::size_t size, BakedScene& out_scene,
                             std::string* error) {
    out_scene = BakedScene{};
    if (!data || size < 32u) {
        if (error)
            *error = "DLYBAK01 buffer is too small";
        return false;
    }
    if (std::memcmp(data, kBakeMagic, 8) != 0) {
        if (error)
            *error = "DLYBAK01 magic mismatch";
        return false;
    }
    Reader rd{data, size, 8u};
    std::uint32_t version = 0, frame_count = 0, actor_count = 0, xform_count = 0;
    float fps = 0.0f, start_s = 0.0f;
    if (!rd.read(version) || !rd.read(frame_count) || !rd.read(fps) || !rd.read(start_s) ||
        !rd.read(actor_count) || !rd.read(xform_count)) {
        if (error)
            *error = "truncated DLYBAK01 header";
        return false;
    }
    if (version != kBakeVersion || frame_count > kMaxBakeFrames || !std::isfinite(fps) ||
        fps <= 0.0f || !std::isfinite(start_s) || actor_count > scene_sandbox::kMaxItems ||
        xform_count > scene_sandbox::kMaxItems) {
        if (error)
            *error = "invalid DLYBAK01 header fields";
        return false;
    }

    BakedScene result;
    result.version = version;
    result.frame_count = frame_count;
    result.fps = fps;
    result.start_s = start_s;
    result.actors.reserve(actor_count);
    result.xforms.reserve(xform_count);

    for (std::uint32_t ai = 0; ai < actor_count; ++ai) {
        ActorBake actor;
        std::uint32_t jcount = 0, mcount = 0, ccount = 0;
        if (!rd.read(actor.uid) || !rd.read(jcount) || !rd.read(mcount) || !rd.read(ccount)) {
            if (error)
                *error = "truncated DLYBAK01 actor header";
            return false;
        }
        if (jcount > rig::kMaxBones || mcount > rig::kMaxMorphControllers ||
            ccount > rig::kMaxClothColliders * 4u) {
            if (error)
                *error = "DLYBAK01 actor counts exceed bounds";
            return false;
        }
        actor.joint_names.resize(jcount);
        for (std::uint32_t j = 0; j < jcount; ++j) {
            if (!rd.read_string(actor.joint_names[j])) {
                if (error)
                    *error = "truncated DLYBAK01 joint name";
                return false;
            }
        }
        actor.parent_indices.resize(jcount);
        for (std::uint32_t j = 0; j < jcount; ++j) {
            if (!rd.read(actor.parent_indices[j])) {
                if (error)
                    *error = "truncated DLYBAK01 parent indices";
                return false;
            }
        }
        actor.bind_matrices.resize(jcount);
        for (std::uint32_t j = 0; j < jcount; ++j) {
            for (int k = 0; k < 16; ++k) {
                if (!rd.read(actor.bind_matrices[j][std::size_t(k)])) {
                    if (error)
                        *error = "truncated DLYBAK01 bind matrices";
                    return false;
                }
            }
        }
        actor.rest_matrices.resize(jcount);
        for (std::uint32_t j = 0; j < jcount; ++j) {
            for (int k = 0; k < 16; ++k) {
                if (!rd.read(actor.rest_matrices[j][std::size_t(k)])) {
                    if (error)
                        *error = "truncated DLYBAK01 rest matrices";
                    return false;
                }
            }
        }
        actor.morph_names.resize(mcount);
        for (std::uint32_t m = 0; m < mcount; ++m) {
            if (!rd.read_string(actor.morph_names[m])) {
                if (error)
                    *error = "truncated DLYBAK01 morph name";
                return false;
            }
        }
        actor.colliders.resize(ccount);
        for (std::uint32_t c = 0; c < ccount; ++c) {
            BakedCollider& bc = actor.colliders[c];
            if (!rd.read(bc.bone_index) || !rd.read(bc.p0[0]) || !rd.read(bc.p0[1]) ||
                !rd.read(bc.p0[2]) || !rd.read(bc.p1[0]) || !rd.read(bc.p1[1]) ||
                !rd.read(bc.p1[2]) || !rd.read(bc.r0) || !rd.read(bc.r1)) {
                if (error)
                    *error = "truncated DLYBAK01 collider";
                return false;
            }
        }
        const std::size_t total_js = std::size_t(frame_count) * jcount;
        actor.joint_samples.resize(total_js);
        for (std::size_t k = 0; k < total_js; ++k) {
            JointSample& js = actor.joint_samples[k];
            if (!rd.read(js.tx) || !rd.read(js.ty) || !rd.read(js.tz) || !rd.read(js.qx) ||
                !rd.read(js.qy) || !rd.read(js.qz) || !rd.read(js.qw)) {
                if (error)
                    *error = "truncated DLYBAK01 joint samples";
                return false;
            }
        }
        const std::size_t total_mw = std::size_t(frame_count) * mcount;
        actor.morph_weights.resize(total_mw);
        for (std::size_t k = 0; k < total_mw; ++k) {
            if (!rd.read(actor.morph_weights[k])) {
                if (error)
                    *error = "truncated DLYBAK01 morph weights";
                return false;
            }
        }
        result.actors.push_back(std::move(actor));
    }

    for (std::uint32_t xi = 0; xi < xform_count; ++xi) {
        XformBake xf;
        if (!rd.read(xf.uid)) {
            if (error)
                *error = "truncated DLYBAK01 xform uid";
            return false;
        }
        xf.samples.resize(frame_count);
        for (std::uint32_t f = 0; f < frame_count; ++f) {
            XformSample& s = xf.samples[f];
            if (!rd.read(s.tx) || !rd.read(s.ty) || !rd.read(s.tz) || !rd.read(s.pitch) ||
                !rd.read(s.yaw) || !rd.read(s.roll) || !rd.read(s.scale)) {
                if (error)
                    *error = "truncated DLYBAK01 xform sample";
                return false;
            }
        }
        for (std::uint32_t f = 0; f < frame_count; ++f) {
            if (!rd.read(xf.samples[f].visible)) {
                if (error)
                    *error = "truncated DLYBAK01 xform visibility";
                return false;
            }
        }
        result.xforms.push_back(std::move(xf));
    }

    out_scene = std::move(result);
    return true;
}

bool bake_scene(const BakeInputs& inputs, BakedScene& out_scene, std::string* error) {
    if (!std::isfinite(inputs.fps) || inputs.fps < 1.0f || inputs.fps > 240.0f) {
        if (error)
            *error = "fps must be finite and in [1, 240]";
        return false;
    }
    if (!std::isfinite(inputs.start_s) || !std::isfinite(inputs.end_s) ||
        inputs.end_s < inputs.start_s) {
        if (error)
            *error = "invalid [start_s, end_s] bake range";
        return false;
    }
    const double span = double(inputs.end_s) - double(inputs.start_s);
    const double raw_frames = std::floor(span * double(inputs.fps) + 1e-4) + 1.0;
    if (!(raw_frames >= 1.0) || raw_frames > double(kMaxBakeFrames)) {
        if (error)
            *error = "frame count exceeds kMaxBakeFrames";
        return false;
    }
    const std::uint32_t frame_count = static_cast<std::uint32_t>(raw_frames);

    std::shared_ptr<vnmclip::ClipLibrary> library;
    if (!inputs.vpk_path.empty()) {
        std::string vpk_err;
        library = vnmclip::ClipLibrary::open(std::filesystem::u8path(inputs.vpk_path), &vpk_err);
        // If synthetic actors cover everything, a missing VPK is non-fatal; otherwise fail only
        // when a real VPK path was explicitly provided and failed to open with no synthetic actors.
        if (!library && inputs.synthetic_actors.empty()) {
            if (error)
                *error = "failed to open VPK: " + vpk_err;
            return false;
        }
    }

    const std::uint32_t item_count =
        std::min<std::uint32_t>(inputs.sandbox.count, std::uint32_t(scene_sandbox::kMaxItems));

    std::vector<std::unique_ptr<ActorRuntime>> actors;
    std::unordered_map<std::uint32_t, ActorRuntime*> actor_by_uid;

    for (std::uint32_t i = 0; i < item_count; ++i) {
        const scene_sandbox::Item& item = inputs.sandbox.items[i];
        if (!item.uid)
            continue;
        const auto syn_it = inputs.synthetic_actors.find(item.uid);
        const bool is_actor = (syn_it != inputs.synthetic_actors.end()) || item.rig();
        if (!is_actor)
            continue;

        auto rt = std::make_unique<ActorRuntime>();
        rt->uid = item.uid;
        rt->model_path = compiled_vmdl_path(item);

        if (syn_it != inputs.synthetic_actors.end()) {
            const SyntheticActorAsset& syn = syn_it->second;
            if (!rig::valid_skeleton(syn.skeleton))
                continue;
            rt->skeleton = syn.skeleton;
            for (const auto& kv : syn.clips) {
                if (!kv.second || !kv.second->valid())
                    continue;
                PreparedClip prep;
                if (vnmclip::make_binding(*kv.second, rt->skeleton, prep.binding)) {
                    prep.clip = kv.second;
                    rt->clips.emplace(kv.first, std::move(prep));
                }
            }
            build_actor_runtime(*rt, syn.constraints, syn.has_cloth_fe ? &syn.cloth_fe : nullptr,
                                syn.morph_controllers);
        } else if (library && !rt->model_path.empty()) {
            std::vector<std::uint8_t> vmdl_bytes;
            if (!library->read(rt->model_path, vmdl_bytes))
                continue;
            rig::ModelResource mr;
            if (!rig::load_model_resource(vmdl_bytes.data(), vmdl_bytes.size(), mr))
                continue;
            if (!rig::valid_skeleton(mr.skeleton))
                continue;
            rt->skeleton = std::move(mr.skeleton);

            rig::ClothFeModel fe_model;
            rig::ClothResourceReader reader = [&library](const std::string& path,
                                                         std::vector<std::uint8_t>& dst) {
                return library->read(path, dst);
            };
            const bool has_fe =
                rig::load_cloth_fe(vmdl_bytes.data(), vmdl_bytes.size(), fe_model, nullptr, &reader);

            std::vector<std::uint32_t> needed_clips;
            collect_needed_clip_ids(inputs.rigs, inputs.timeline, item.uid, needed_clips);
            load_vpk_clips(*library, rt->model_path, needed_clips, *rt);

            build_actor_runtime(*rt, mr.constraints, has_fe ? &fe_model : nullptr, {});
        } else {
            continue;
        }

        actor_by_uid[rt->uid] = rt.get();
        actors.push_back(std::move(rt));
    }

    BakedScene result;
    result.version = kBakeVersion;
    result.frame_count = frame_count;
    result.fps = inputs.fps;
    result.start_s = inputs.start_s;
    result.actors.resize(actors.size());

    for (std::size_t ai = 0; ai < actors.size(); ++ai) {
        const ActorRuntime& rt = *actors[ai];
        ActorBake& ab = result.actors[ai];
        const std::size_t jcount = rt.skeleton.size();
        const std::size_t mcount = rt.morph_rig.controllers.size();
        ab.uid = rt.uid;
        ab.joint_names = rt.skeleton.names;
        ab.parent_indices = rt.skeleton.parents;
        ab.bind_matrices.resize(jcount);
        ab.rest_matrices.resize(jcount);
        for (std::size_t j = 0; j < jcount; ++j) {
            ab.bind_matrices[j] = to_row_matrix4(rt.bind_model[j]);
            ab.rest_matrices[j] = to_row_matrix4(rt.skeleton.bind_local[j]);
        }
        ab.morph_names.reserve(mcount);
        for (const auto& ctrl : rt.morph_rig.controllers)
            ab.morph_names.push_back(ctrl.name);
        ab.colliders = extract_colliders(rt);
        ab.joint_samples.resize(std::size_t(frame_count) * jcount);
        ab.morph_weights.resize(std::size_t(frame_count) * mcount, 0.0f);
    }

    std::vector<std::uint32_t> xform_uids;
    xform_uids.reserve(item_count);
    for (std::uint32_t i = 0; i < item_count; ++i) {
        const scene_sandbox::Item& item = inputs.sandbox.items[i];
        if (!item.uid || item.plume() || item.fog_volume())
            continue;
        xform_uids.push_back(item.uid);
    }
    result.xforms.resize(xform_uids.size());
    for (std::size_t xi = 0; xi < xform_uids.size(); ++xi) {
        result.xforms[xi].uid = xform_uids[xi];
        result.xforms[xi].samples.resize(frame_count);
    }

    auto build_frame_sandbox = [&](double t) {
        scene_sandbox::Config cfg = inputs.sandbox;
        if (!inputs.timeline.moves.empty()) {
            for (std::uint32_t i = 0; i < item_count; ++i) {
                scene_sandbox::Item& item = cfg.items[i];
                anim::MoveSample sample;
                if (!item.uid || !anim::evaluate_move(inputs.timeline, item.uid, t, sample))
                    continue;
                scene_sandbox::apply_drag_override(cfg, item.uid, sample.position, sample.angles,
                                                   sample.scale);
                if (sample.visible)
                    item.flags |= scene_sandbox::kRowVisible;
                else
                    item.flags &= ~scene_sandbox::kRowVisible;
            }
        }
        return cfg;
    };

    // Prewarm cloth simulation at start_s so coats/capes/hair start settled on frame 0.
    const float prewarm_s = std::isfinite(inputs.cloth_prewarm_s)
                                ? std::clamp(inputs.cloth_prewarm_s, 0.0f, 10.0f)
                                : 0.0f;
    if (prewarm_s > 0.0f && !actors.empty()) {
        const scene_sandbox::Config pre_cfg = build_frame_sandbox(double(inputs.start_s));
        const int pre_steps = std::max(1, int(std::round(prewarm_s / rig::kClothSubstep)));
        std::vector<rig::BoneTransform> scratch_model;
        std::vector<float> scratch_morphs;
        for (int step_i = 0; step_i <= pre_steps; ++step_i) {
            const bool is_reset = (step_i == 0);
            const float step_dt = is_reset ? 0.0f : rig::kClothSubstep;
            for (auto& rt_ptr : actors) {
                const scene_sandbox::Item* item = pre_cfg.find(rt_ptr->uid);
                if (!item)
                    continue;
                solve_actor_frame(*rt_ptr, *item, pre_cfg, inputs.rigs, inputs.timeline,
                                  actor_by_uid, double(inputs.start_s), double(inputs.start_s),
                                  step_dt, is_reset, scratch_model, scratch_morphs);
            }
        }
    }

    std::vector<rig::BoneTransform> solved_model;
    std::vector<float> solved_morphs;

    for (std::uint32_t fi = 0; fi < frame_count; ++fi) {
        const double t = double(inputs.start_s) + double(fi) / double(inputs.fps);
        const float frame_dt = (fi == 0u) ? 0.0f : (1.0f / inputs.fps);
        const bool cloth_cut = (fi == 0u && prewarm_s <= 0.0f);
        scene_sandbox::Config frame_cfg = build_frame_sandbox(t);

        for (std::size_t ai = 0; ai < actors.size(); ++ai) {
            ActorRuntime& rt = *actors[ai];
            const scene_sandbox::Item* item = frame_cfg.find(rt.uid);
            if (!item)
                continue;
            rig::BoneTransform pose_root_offset{};
            if (!solve_actor_frame(rt, *item, frame_cfg, inputs.rigs, inputs.timeline,
                                   actor_by_uid, t, double(inputs.start_s), frame_dt, cloth_cut,
                                   solved_model, solved_morphs, &pose_root_offset)) {
                if (error)
                    *error = "failed to solve actor pose for uid " + std::to_string(rt.uid);
                return false;
            }
            ActorBake& ab = result.actors[ai];
            const std::size_t jcount = rt.skeleton.size();
            const std::size_t base_j = std::size_t(fi) * jcount;
            for (std::size_t j = 0; j < jcount; ++j) {
                const int parent = rt.skeleton.parents[j];
                rig::BoneTransform local =
                    (parent < 0 || std::size_t(parent) >= jcount)
                        ? rig::concat(pose_root_offset, solved_model[j])
                        : rig::concat(rig::inverse_transform(solved_model[std::size_t(parent)]),
                                      solved_model[j]);
                local.rotation = rig::quat_normalize(local.rotation);
                JointSample& js = ab.joint_samples[base_j + j];
                js.tx = local.position[0];
                js.ty = local.position[1];
                js.tz = local.position[2];
                js.qx = local.rotation.x;
                js.qy = local.rotation.y;
                js.qz = local.rotation.z;
                js.qw = local.rotation.w;
            }
            const std::size_t mcount = ab.morph_names.size();
            const std::size_t base_m = std::size_t(fi) * mcount;
            for (std::size_t m = 0; m < mcount && m < solved_morphs.size(); ++m)
                ab.morph_weights[base_m + m] = solved_morphs[m];
        }

        // Apply legacy PropAttach (DLYRIG01 kAttachKey) for props riding hero bones.
        for (std::uint32_t i = 0; i < item_count; ++i) {
            scene_sandbox::Item& item = frame_cfg.items[i];
            if (!item.uid || item.is_light || item.rig())
                continue;
            const rig::Pose* p = inputs.rigs.find(item.uid);
            if (!p || !p->attach.active())
                continue;
            rig::BoneTransform parent_frame{};
            bool have_frame = false;
            const auto ait = actor_by_uid.find(p->attach.parent);
            if (ait != actor_by_uid.end() && ait->second) {
                const ActorRuntime& prt = *ait->second;
                have_frame = rig::resolve_attach_frame(p->attach, prt.skeleton.names,
                                                       prt.world_frames, prt.attach_frames,
                                                       prt.attach_valid, parent_frame);
            }
            if (!have_frame) {
                if (const scene_sandbox::Item* pitem = frame_cfg.find(p->attach.parent)) {
                    scene_sandbox::Transform ptf{};
                    if (scene_sandbox::build_transform(*pitem, ptf)) {
                        for (int a = 0; a < 3; ++a)
                            parent_frame.position[a] = ptf.position[a];
                        parent_frame.scale = ptf.scale;
                        parent_frame.rotation = {ptf.quat[0], ptf.quat[1], ptf.quat[2],
                                                 ptf.quat[3]};
                        have_frame = true;
                    }
                }
            }
            if (have_frame) {
                rig::BoneTransform world{};
                if (rig::attached_world(parent_frame, item.position, item.angles, item.scale,
                                        world)) {
                    for (int a = 0; a < 3; ++a)
                        item.position[a] = world.position[a];
                    rig::source_angles(world.rotation, item.angles);
                    item.scale = world.scale;
                }
            }
        }

        // Evaluate DLYCON01 Stage constraints across props, lights, and hero attachments.
        if (inputs.constraints.constraint_count > 0) {
            std::unordered_map<std::uint32_t, stage_constraints::Transform> transforms;
            transforms.reserve(item_count);
            for (std::uint32_t i = 0; i < item_count; ++i) {
                const scene_sandbox::Item& item = frame_cfg.items[i];
                if (!item.uid)
                    continue;
                stage_constraints::Transform tf{};
                for (int a = 0; a < 3; ++a) {
                    tf.position[a] = item.position[a];
                    tf.angles[a] = item.angles[a];
                }
                transforms[item.uid] = tf;
            }
            auto anchor_resolver = [&](std::uint32_t target_uid,
                                       stage_constraints::Anchor anchor, const char* bone_name,
                                       const stage_constraints::Transform& base_target,
                                       stage_constraints::Transform& out_target) -> bool {
                if (anchor == stage_constraints::Anchor::Origin)
                    return false;
                out_target = base_target;
                const auto ait = actor_by_uid.find(target_uid);
                if (ait != actor_by_uid.end() && ait->second) {
                    const ActorRuntime& rt = *ait->second;
                    const rig::BoneTransform* frame = nullptr;
                    auto socket_frame = [&](rig::AttachPoint pt) -> const rig::BoneTransform* {
                        const std::size_t idx = std::size_t(pt);
                        return (rt.attach_valid & (1u << idx)) ? &rt.attach_frames[idx] : nullptr;
                    };
                    switch (anchor) {
                    case stage_constraints::Anchor::Pelvis:
                        frame = socket_frame(rig::AttachPoint::Pelvis);
                        break;
                    case stage_constraints::Anchor::Chest:
                        frame = socket_frame(rig::AttachPoint::Chest);
                        break;
                    case stage_constraints::Anchor::Head:
                        frame = socket_frame(rig::AttachPoint::Head);
                        break;
                    case stage_constraints::Anchor::HandL:
                        frame = socket_frame(rig::AttachPoint::HandL);
                        break;
                    case stage_constraints::Anchor::HandR:
                        frame = socket_frame(rig::AttachPoint::HandR);
                        break;
                    case stage_constraints::Anchor::Muzzle:
                        if (rt.muzzle_valid & 1u)
                            frame = &rt.muzzle_frames[0];
                        break;
                    case stage_constraints::Anchor::Bone:
                        if (bone_name && bone_name[0]) {
                            const std::size_t n =
                                std::min(rt.world_frames.size(), rt.skeleton.names.size());
                            for (std::size_t bi = 0; bi < n; ++bi) {
                                if (rt.skeleton.names[bi] == bone_name) {
                                    frame = &rt.world_frames[bi];
                                    break;
                                }
                            }
                        }
                        break;
                    default:
                        break;
                    }
                    if (frame) {
                        for (int a = 0; a < 3; ++a)
                            out_target.position[a] = frame->position[a];
                        rig::source_angles(frame->rotation, out_target.angles);
                        return true;
                    }
                }
                const float z_off = anchor == stage_constraints::Anchor::Head     ? 64.0f
                                  : anchor == stage_constraints::Anchor::Chest    ? 48.0f
                                  : anchor == stage_constraints::Anchor::Pelvis   ? 36.0f
                                  : anchor == stage_constraints::Anchor::HandL ||
                                            anchor == stage_constraints::Anchor::HandR
                                      ? 44.0f
                                      : 0.0f;
                out_target.position[2] += z_off;
                return true;
            };
            stage_constraints::evaluate(inputs.constraints, transforms, t, anchor_resolver);
            for (std::uint32_t i = 0; i < item_count; ++i) {
                scene_sandbox::Item& item = frame_cfg.items[i];
                const auto it = transforms.find(item.uid);
                if (it == transforms.end())
                    continue;
                for (int a = 0; a < 3; ++a) {
                    item.position[a] = it->second.position[a];
                    item.angles[a] = it->second.angles[a];
                }
            }
        }

        for (std::size_t xi = 0; xi < xform_uids.size(); ++xi) {
            const scene_sandbox::Item* item = frame_cfg.find(xform_uids[xi]);
            if (!item)
                continue;
            XformSample& s = result.xforms[xi].samples[fi];
            s.tx = item->position[0];
            s.ty = item->position[1];
            s.tz = item->position[2];
            s.pitch = item->angles[0];
            s.yaw = item->angles[1];
            s.roll = item->angles[2];
            s.scale = item->scale;
            s.visible = item->visible() ? 1u : 0u;
        }
    }

    out_scene = std::move(result);
    return true;
}

bool bake_scene(const BakeInputs& inputs, std::vector<std::uint8_t>& out_blob,
                std::string* error) {
    BakedScene scene;
    if (!bake_scene(inputs, scene, error))
        return false;
    return serialize_baked_scene(scene, out_blob, error);
}

}  // namespace dolly::pose_bake

extern "C" DOLLY_POSE_BAKE_EXPORT int dolly_bake_scene(
    const std::uint8_t* sandbox_buf, std::uint32_t sandbox_size,
    const std::uint8_t* rig_buf, std::uint32_t rig_size,
    const std::uint8_t* anim_buf, std::uint32_t anim_size,
    const std::uint8_t* constraints_buf, std::uint32_t constraints_size,
    const char* vpk_path_utf8, float fps, float start_s, float end_s, float cloth_prewarm_s,
    const char* out_bake_path_utf8, char* err_buf, std::uint32_t err_cap) noexcept {
    using namespace dolly;
    using namespace dolly::pose_bake;
    write_error_buf(err_buf, err_cap, "");
    if (!sandbox_buf || sandbox_size == 0 || !out_bake_path_utf8 || !out_bake_path_utf8[0]) {
        write_error_buf(err_buf, err_cap, "sandbox_buf and out_bake_path_utf8 are required");
        return kBakeErrInvalidArgs;
    }
    try {
        BakeInputs inputs;
        if (!scene_sandbox::decode(sandbox_buf, sandbox_size, inputs.sandbox)) {
            write_error_buf(err_buf, err_cap, "failed to decode DLYSCN01 sandbox block");
            return kBakeErrDecode;
        }
        if (rig_buf && rig_size > 0) {
            if (rig_size < sizeof(rig::RigWireBlock)) {
                write_error_buf(err_buf, err_cap, "DLYRIG01 buffer too small");
                return kBakeErrDecode;
            }
            rig::RigWireBlock block{};
            std::memcpy(&block, rig_buf, sizeof(block));
            if (!rig::decode(block, inputs.rigs)) {
                write_error_buf(err_buf, err_cap, "failed to decode DLYRIG01 rig block");
                return kBakeErrDecode;
            }
        }
        if (anim_buf && anim_size > 0) {
            if (anim_size < sizeof(anim::WireBlock)) {
                write_error_buf(err_buf, err_cap, "DLYANM01 buffer too small");
                return kBakeErrDecode;
            }
            anim::WireBlock block{};
            std::memcpy(&block, anim_buf, sizeof(block));
            if (!anim::decode(block, inputs.timeline)) {
                write_error_buf(err_buf, err_cap, "failed to decode DLYANM01 timeline block");
                return kBakeErrDecode;
            }
        }
        if (constraints_buf && constraints_size > 0) {
            if (constraints_size < sizeof(stage_constraints::WireBlock)) {
                write_error_buf(err_buf, err_cap, "DLYCON01 buffer too small");
                return kBakeErrDecode;
            }
            stage_constraints::WireBlock block{};
            std::memcpy(&block, constraints_buf, sizeof(block));
            if (!stage_constraints::decode(block, inputs.constraints)) {
                write_error_buf(err_buf, err_cap, "failed to decode DLYCON01 constraints block");
                return kBakeErrDecode;
            }
        }
        if (vpk_path_utf8 && vpk_path_utf8[0])
            inputs.vpk_path = vpk_path_utf8;
        inputs.fps = fps;
        inputs.start_s = start_s;
        inputs.end_s = end_s;
        inputs.cloth_prewarm_s = cloth_prewarm_s;

        std::vector<std::uint8_t> blob;
        std::string err;
        if (!bake_scene(inputs, blob, &err)) {
            write_error_buf(err_buf, err_cap, err.empty() ? "bake_scene failed" : err);
            return kBakeErrSolve;
        }
        const std::filesystem::path out_path = std::filesystem::u8path(out_bake_path_utf8);
        std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            write_error_buf(err_buf, err_cap, "failed to open output bake path for writing");
            return kBakeErrIo;
        }
        ofs.write(reinterpret_cast<const char*>(blob.data()), std::streamsize(blob.size()));
        if (!ofs.good()) {
            write_error_buf(err_buf, err_cap, "failed to write DLYBAK01 output file");
            return kBakeErrIo;
        }
        return kBakeOk;
    } catch (const std::exception& ex) {
        write_error_buf(err_buf, err_cap, ex.what());
        return kBakeErrSolve;
    } catch (...) {
        write_error_buf(err_buf, err_cap, "unknown exception in dolly_bake_scene");
        return kBakeErrSolve;
    }
}
