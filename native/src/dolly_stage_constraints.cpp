#include "dolly_stage_constraints.hpp"
#include "dolly_rig_pose.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <queue>
#include <set>
#include <unordered_set>

namespace dolly::stage_constraints {
namespace {

constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;

bool finite3(const float v[3], float limit) noexcept {
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(v[i]) || std::fabs(v[i]) > limit)
            return false;
    }
    return true;
}

bool valid_bone_text(const char raw[kBoneNameBytes]) noexcept {
    bool saw_nul = false;
    for (std::size_t i = 0; i < kBoneNameBytes; ++i) {
        const unsigned char ch = static_cast<unsigned char>(raw[i]);
        if (ch == 0) {
            saw_nul = true;
            break;
        }
        if (ch < 32 || ch >= 127)
            return false;
    }
    return saw_nul;
}

rig::Quat to_quat(const float angles[3]) noexcept {
    rig::BoneAngles ba;
    ba.pitch = angles[0];
    ba.yaw = angles[1];
    ba.roll = angles[2];
    return rig::angles_quat(ba);
}

void from_quat(const rig::Quat& q, float out_angles[3]) noexcept {
    const rig::BoneAngles ba = rig::quat_angles(q);
    out_angles[0] = ba.pitch;
    out_angles[1] = ba.yaw;
    out_angles[2] = ba.roll;
}

rig::Quat quat_slerp(const rig::Quat& a_in, const rig::Quat& b_in, float u) noexcept {
    const float t = std::clamp(u, 0.0f, 1.0f);
    const rig::Quat a = rig::quat_normalize(a_in);
    rig::Quat b = rig::quat_normalize(b_in);
    float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (dot < 0.0f) {
        b.x = -b.x;
        b.y = -b.y;
        b.z = -b.z;
        b.w = -b.w;
        dot = -dot;
    }
    if (dot > 0.9995f) {
        return rig::quat_normalize({
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t,
        });
    }
    const float theta0 = std::acos(std::clamp(dot, -1.0f, 1.0f));
    const float sin_theta0 = std::sin(theta0);
    const float theta = theta0 * t;
    const float s0 = std::cos(theta) - dot * std::sin(theta) / sin_theta0;
    const float s1 = std::sin(theta) / sin_theta0;
    return rig::quat_normalize({
        s0 * a.x + s1 * b.x,
        s0 * a.y + s1 * b.y,
        s0 * a.z + s1 * b.z,
        s0 * a.w + s1 * b.w,
    });
}

rig::Quat look_at_quat(const float origin[3], const float target[3]) noexcept {
    const double dx = double(target[0]) - double(origin[0]);
    const double dy = double(target[1]) - double(origin[1]);
    const double dz = double(target[2]) - double(origin[2]);
    const double horiz = std::hypot(dx, dy);
    if (horiz <= 1e-8 && std::fabs(dz) <= 1e-8)
        return {0.0f, 0.0f, 0.0f, 1.0f};
    const float yaw = float(std::atan2(dy, dx) * kRadToDeg);
    const float pitch = float(-std::atan2(dz, horiz) * kRadToDeg);
    const float angles[3] = {pitch, yaw, 0.0f};
    return to_quat(angles);
}

void solve_single(const Constraint& c, const float slave_pos[3], const rig::Quat& slave_q,
                  const float target_pos[3], const rig::Quat& target_q, float out_pos[3],
                  rig::Quat& out_q, bool& has_pos, bool& has_rot) noexcept {
    const float zero3[3] = {0.0f, 0.0f, 0.0f};
    const float* off_p = c.maintain_offset ? c.offset_pos : zero3;
    const rig::Quat q_off = c.maintain_offset ? to_quat(c.offset_rot) : rig::Quat{0, 0, 0, 1};

    switch (c.kind) {
    case Kind::Parent: {
        float rot_off[3]{};
        rig::quat_rotate(target_q, off_p, rot_off);
        for (int i = 0; i < 3; ++i)
            out_pos[i] = target_pos[i] + rot_off[i];
        out_q = rig::quat_normalize(rig::quat_multiply(target_q, q_off));
        has_pos = true;
        has_rot = true;
        return;
    }
    case Kind::Point: {
        for (int i = 0; i < 3; ++i)
            out_pos[i] = target_pos[i] + off_p[i];
        out_q = slave_q;
        has_pos = true;
        has_rot = false;
        return;
    }
    case Kind::Orient: {
        for (int i = 0; i < 3; ++i)
            out_pos[i] = slave_pos[i];
        out_q = rig::quat_normalize(rig::quat_multiply(target_q, q_off));
        has_pos = false;
        has_rot = true;
        return;
    }
    case Kind::Aim:
    default: {
        for (int i = 0; i < 3; ++i)
            out_pos[i] = slave_pos[i];
        const rig::Quat q_aim = look_at_quat(slave_pos, target_pos);
        out_q = rig::quat_normalize(rig::quat_multiply(q_aim, q_off));
        has_pos = false;
        has_rot = true;
        return;
    }
    }
}

}  // namespace

bool decode(const WireBlock& block, Config& out) noexcept {
    if (std::memcmp(block.magic, kWireMagic, sizeof(kWireMagic)) != 0)
        return false;
    if (block.abi != kWireAbi || block.flags != 0 || block.reserved != 0)
        return false;
    if (block.constraint_count > kMaxConstraints || block.key_count > kMaxInfluenceKeys)
        return false;

    Config parsed{};
    parsed.sequence = block.sequence;
    parsed.constraint_count = block.constraint_count;
    parsed.key_count = block.key_count;

    for (std::uint32_t i = 0; i < block.key_count; ++i) {
        const WireInfluenceKey& wk = block.keys[i];
        if (!std::isfinite(wk.time_s) || wk.time_s < kTimeMin || wk.time_s > kTimeMax)
            return false;
        if (!std::isfinite(wk.influence) || wk.influence < 0.0f || wk.influence > 1.0f)
            return false;
        if (wk.easing >= std::uint32_t(Easing::Count))
            return false;
        parsed.keys[i] = {wk.time_s, wk.influence, static_cast<Easing>(wk.easing)};
    }

    for (std::uint32_t i = 0; i < block.constraint_count; ++i) {
        const WireConstraint& wc = block.constraints[i];
        if (wc.id == 0 || wc.slave_uid == 0)
            return false;
        if (wc.kind >= std::uint32_t(Kind::Count))
            return false;
        if (wc.target_anchor >= std::uint32_t(Anchor::Count))
            return false;
        if ((wc.flags & ~kValidFlagsMask) != 0)
            return false;
        if (wc.first_key > block.key_count || wc.key_count > block.key_count - wc.first_key)
            return false;
        if (!std::isfinite(wc.influence) || wc.influence < 0.0f || wc.influence > 1.0f)
            return false;
        if (!finite3(wc.offset_pos, kPositionLimit) || !finite3(wc.offset_rot, kAngleLimit))
            return false;
        if (!valid_bone_text(wc.target_bone))
            return false;
        const Anchor anchor = static_cast<Anchor>(wc.target_anchor);
        if (wc.target_uid == 0 && anchor != Anchor::Origin)
            return false;
        if (anchor == Anchor::Bone && wc.target_bone[0] == '\0')
            return false;
        // Duplicate id check.
        for (std::uint32_t j = 0; j < i; ++j) {
            if (parsed.constraints[j].id == wc.id)
                return false;
        }
        // Key ordering check within slice.
        for (std::uint32_t k = 1; k < wc.key_count; ++k) {
            const float prev_t = parsed.keys[wc.first_key + k - 1].time_s;
            const float cur_t = parsed.keys[wc.first_key + k].time_s;
            if (cur_t - prev_t < kSameTime)
                return false;
        }

        Constraint& dst = parsed.constraints[i];
        dst.id = wc.id;
        dst.slave_uid = wc.slave_uid;
        dst.target_uid = wc.target_uid;
        dst.kind = static_cast<Kind>(wc.kind);
        dst.target_anchor = anchor;
        dst.maintain_offset = (wc.flags & kFlagMaintainOffset) != 0;
        dst.muted = (wc.flags & kFlagMuted) != 0;
        dst.first_key = wc.first_key;
        dst.key_count = wc.key_count;
        dst.influence = wc.influence;
        for (int a = 0; a < 3; ++a) {
            dst.offset_pos[a] = wc.offset_pos[a];
            dst.offset_rot[a] = wc.offset_rot[a];
        }
        std::memcpy(dst.target_bone, wc.target_bone, kBoneNameBytes);
    }

    out = parsed;
    return true;
}

bool encode(const Config& config, std::uint32_t sequence, WireBlock& out) noexcept {
    if (config.constraint_count > kMaxConstraints || config.key_count > kMaxInfluenceKeys)
        return false;
    WireBlock tmp{};
    std::memcpy(tmp.magic, kWireMagic, sizeof(kWireMagic));
    tmp.sequence = sequence;
    tmp.abi = kWireAbi;
    tmp.flags = 0;
    tmp.constraint_count = config.constraint_count;
    tmp.key_count = config.key_count;
    tmp.reserved = 0;

    for (std::uint32_t i = 0; i < config.key_count; ++i) {
        tmp.keys[i].time_s = config.keys[i].time_s;
        tmp.keys[i].influence = config.keys[i].influence;
        tmp.keys[i].easing = static_cast<std::uint32_t>(config.keys[i].easing);
    }
    for (std::uint32_t i = 0; i < config.constraint_count; ++i) {
        const Constraint& src = config.constraints[i];
        WireConstraint& dst = tmp.constraints[i];
        dst.id = src.id;
        dst.slave_uid = src.slave_uid;
        dst.target_uid = src.target_uid;
        dst.kind = static_cast<std::uint32_t>(src.kind);
        dst.target_anchor = static_cast<std::uint32_t>(src.target_anchor);
        dst.flags = (src.maintain_offset ? kFlagMaintainOffset : 0u) |
                    (src.muted ? kFlagMuted : 0u);
        dst.first_key = src.first_key;
        dst.key_count = src.key_count;
        dst.influence = src.influence;
        for (int a = 0; a < 3; ++a) {
            dst.offset_pos[a] = src.offset_pos[a];
            dst.offset_rot[a] = src.offset_rot[a];
        }
        std::memcpy(dst.target_bone, src.target_bone, kBoneNameBytes);
        dst.target_bone[kBoneNameBytes - 1] = '\0';
    }

    Config roundtrip{};
    if (!decode(tmp, roundtrip))
        return false;
    out = tmp;
    return true;
}

float evaluate_influence(const Config& config, const Constraint& c, double t) noexcept {
    if (c.muted)
        return 0.0f;
    if (c.key_count == 0 || c.first_key + c.key_count > config.key_count)
        return std::clamp(c.influence, 0.0f, 1.0f);

    const InfluenceKey* keys = &config.keys[c.first_key];
    const std::uint32_t n = c.key_count;
    if (t <= double(keys[0].time_s))
        return std::clamp(keys[0].influence, 0.0f, 1.0f);
    if (t >= double(keys[n - 1].time_s))
        return std::clamp(keys[n - 1].influence, 0.0f, 1.0f);

    std::uint32_t idx = 0;
    for (std::uint32_t i = 0; i + 1 < n; ++i) {
        if (double(keys[i].time_s) <= t && t <= double(keys[i + 1].time_s)) {
            idx = i;
            break;
        }
    }
    const InfluenceKey& a = keys[idx];
    const InfluenceKey& b = keys[idx + 1];
    const double span = double(b.time_s) - double(a.time_s);
    if (span <= 1e-9)
        return std::clamp(b.influence, 0.0f, 1.0f);
    double u = std::clamp((t - double(a.time_s)) / span, 0.0, 1.0);
    if (a.easing == Easing::Step)
        return std::clamp(u >= 1.0 ? b.influence : a.influence, 0.0f, 1.0f);
    if (a.easing == Easing::Smooth)
        u = u * u * (3.0 - 2.0 * u);
    return std::clamp(float(double(a.influence) + (double(b.influence) - double(a.influence)) * u),
                      0.0f, 1.0f);
}

EvaluationOrder resolve_order(const Config& config) {
    EvaluationOrder result{};
    std::vector<std::uint32_t> active_indices;
    std::set<std::uint32_t> cycle_uids;

    for (std::uint32_t i = 0; i < config.constraint_count; ++i) {
        const Constraint& c = config.constraints[i];
        if (c.muted)
            continue;
        if (c.target_uid != 0 && c.target_uid == c.slave_uid) {
            result.rejected_ids.push_back(c.id);
            cycle_uids.insert(c.slave_uid);
            continue;
        }
        active_indices.push_back(i);
    }

    std::set<std::uint32_t> nodes;
    std::unordered_map<std::uint32_t, std::set<std::uint32_t>> adj;
    std::unordered_map<std::uint32_t, std::uint32_t> indegree;

    for (std::uint32_t idx : active_indices) {
        const Constraint& c = config.constraints[idx];
        nodes.insert(c.slave_uid);
        indegree.emplace(c.slave_uid, 0u);
        if (c.target_uid != 0) {
            nodes.insert(c.target_uid);
            indegree.emplace(c.target_uid, 0u);
            auto [it, inserted] = adj[c.target_uid].insert(c.slave_uid);
            if (inserted)
                indegree[c.slave_uid] += 1u;
        }
    }

    std::priority_queue<std::uint32_t, std::vector<std::uint32_t>, std::greater<std::uint32_t>>
        ready;
    for (std::uint32_t uid : nodes) {
        if (indegree[uid] == 0)
            ready.push(uid);
    }

    std::vector<std::uint32_t> uid_order;
    uid_order.reserve(nodes.size());
    while (!ready.empty()) {
        const std::uint32_t u = ready.top();
        ready.pop();
        uid_order.push_back(u);
        const auto it = adj.find(u);
        if (it != adj.end()) {
            for (std::uint32_t v : it->second) {
                if (--indegree[v] == 0)
                    ready.push(v);
            }
        }
    }

    std::unordered_set<std::uint32_t> resolved(uid_order.begin(), uid_order.end());
    std::unordered_set<std::uint32_t> remaining_cycles;
    for (std::uint32_t uid : nodes) {
        if (resolved.find(uid) == resolved.end()) {
            remaining_cycles.insert(uid);
            cycle_uids.insert(uid);
        }
    }

    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> by_slave;
    for (std::uint32_t idx : active_indices) {
        const Constraint& c = config.constraints[idx];
        if (remaining_cycles.count(c.slave_uid) ||
            (c.target_uid != 0 && remaining_cycles.count(c.target_uid))) {
            result.rejected_ids.push_back(c.id);
        } else {
            by_slave[c.slave_uid].push_back(idx);
        }
    }

    for (std::uint32_t uid : uid_order) {
        auto it = by_slave.find(uid);
        if (it == by_slave.end())
            continue;
        std::sort(it->second.begin(), it->second.end(),
                  [&](std::uint32_t a, std::uint32_t b) {
                      return config.constraints[a].id < config.constraints[b].id;
                  });
        for (std::uint32_t idx : it->second)
            result.ordered_indices.push_back(idx);
    }

    std::sort(result.rejected_ids.begin(), result.rejected_ids.end());
    result.cycle_uids.assign(cycle_uids.begin(), cycle_uids.end());
    return result;
}

bool compute_maintain_offset(const Transform& slave, const Transform& target, Kind kind,
                             float out_offset_pos[3], float out_offset_rot[3]) noexcept {
    if (!out_offset_pos || !out_offset_rot)
        return false;
    if (!finite3(slave.position, kPositionLimit) || !finite3(slave.angles, kAngleLimit) ||
        !finite3(target.position, kPositionLimit) || !finite3(target.angles, kAngleLimit)) {
        return false;
    }
    const rig::Quat q_s = to_quat(slave.angles);
    const rig::Quat q_t = to_quat(target.angles);
    const rig::Quat q_t_inv = rig::quat_conjugate(q_t);

    if (kind == Kind::Parent) {
        const float delta[3] = {
            slave.position[0] - target.position[0],
            slave.position[1] - target.position[1],
            slave.position[2] - target.position[2],
        };
        rig::quat_rotate(q_t_inv, delta, out_offset_pos);
        from_quat(rig::quat_normalize(rig::quat_multiply(q_t_inv, q_s)), out_offset_rot);
        return true;
    }
    if (kind == Kind::Point) {
        for (int i = 0; i < 3; ++i) {
            out_offset_pos[i] = slave.position[i] - target.position[i];
            out_offset_rot[i] = 0.0f;
        }
        return true;
    }
    if (kind == Kind::Orient) {
        for (int i = 0; i < 3; ++i)
            out_offset_pos[i] = 0.0f;
        from_quat(rig::quat_normalize(rig::quat_multiply(q_t_inv, q_s)), out_offset_rot);
        return true;
    }
    // Aim
    for (int i = 0; i < 3; ++i)
        out_offset_pos[i] = 0.0f;
    const rig::Quat q_aim = look_at_quat(slave.position, target.position);
    from_quat(rig::quat_normalize(rig::quat_multiply(rig::quat_conjugate(q_aim), q_s)),
              out_offset_rot);
    return true;
}

EvaluationOrder evaluate(const Config& config,
                         std::unordered_map<std::uint32_t, Transform>& transforms, double t,
                         const AnchorResolver& anchor_resolver) {
    EvaluationOrder order = resolve_order(config);
    if (order.ordered_indices.empty())
        return order;

    std::size_t cursor = 0;
    while (cursor < order.ordered_indices.size()) {
        const std::uint32_t s_uid = config.constraints[order.ordered_indices[cursor]].slave_uid;
        std::size_t group_end = cursor + 1;
        while (group_end < order.ordered_indices.size() &&
               config.constraints[order.ordered_indices[group_end]].slave_uid == s_uid) {
            ++group_end;
        }

        auto s_it = transforms.find(s_uid);
        if (s_it != transforms.end()) {
            const Transform base = s_it->second;
            const rig::Quat base_q = to_quat(base.angles);

            float pos_acc[3] = {0.0f, 0.0f, 0.0f};
            float pos_w_sum = 0.0f;

            rig::Quat rot_acc{0.0f, 0.0f, 0.0f, 1.0f};
            float rot_w_sum = 0.0f;
            bool has_any_rot = false;

            for (std::size_t i = cursor; i < group_end; ++i) {
                const Constraint& c = config.constraints[order.ordered_indices[i]];
                const float w = evaluate_influence(config, c, t);
                if (w <= 1e-7f)
                    continue;

                Transform target{};
                if (c.target_uid != 0) {
                    const auto t_it = transforms.find(c.target_uid);
                    if (t_it == transforms.end())
                        continue;
                    target = t_it->second;
                    if (anchor_resolver) {
                        Transform resolved{};
                        if (anchor_resolver(c.target_uid, c.target_anchor, c.target_bone, target,
                                            resolved)) {
                            target = resolved;
                        }
                    }
                }

                const rig::Quat target_q = to_quat(target.angles);
                float c_pos[3]{};
                rig::Quat c_q{};
                bool has_pos = false;
                bool has_rot = false;
                solve_single(c, base.position, base_q, target.position, target_q, c_pos, c_q,
                             has_pos, has_rot);

                if (has_pos) {
                    for (int a = 0; a < 3; ++a)
                        pos_acc[a] += w * c_pos[a];
                    pos_w_sum += w;
                }
                if (has_rot) {
                    if (!has_any_rot) {
                        rot_acc = c_q;
                        rot_w_sum = w;
                        has_any_rot = true;
                    } else {
                        rot_w_sum += w;
                        rot_acc = quat_slerp(rot_acc, c_q, w / rot_w_sum);
                    }
                }
            }

            Transform out = base;
            if (pos_w_sum > 1e-7f) {
                const float total_w = std::min(1.0f, pos_w_sum);
                for (int a = 0; a < 3; ++a) {
                    const float blended = pos_acc[a] / pos_w_sum;
                    out.position[a] = base.position[a] + (blended - base.position[a]) * total_w;
                }
            }
            if (has_any_rot && rot_w_sum > 1e-7f) {
                const float total_w = std::min(1.0f, rot_w_sum);
                const rig::Quat out_q = quat_slerp(base_q, rot_acc, total_w);
                from_quat(out_q, out.angles);
            }
            s_it->second = out;
        }
        cursor = group_end;
    }

    return order;
}

}  // namespace dolly::stage_constraints
