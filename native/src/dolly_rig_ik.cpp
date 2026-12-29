#include "dolly_rig_ik.hpp"

#include <algorithm>
#include <cmath>

namespace dolly::rig {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr double kRadToDeg = 180.0 / kPi;

struct V3 {
    double x = 0, y = 0, z = 0;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double length(V3 a) { return std::sqrt(dot(a, a)); }
bool finite3(V3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }
V3 unit(V3 a) {
    const double l = length(a);
    return l > 1e-12 ? a * (1.0 / l) : V3{};
}
V3 from(const float p[3]) { return {p[0], p[1], p[2]}; }
V3 position(const BoneTransform& t) { return {t.position[0], t.position[1], t.position[2]}; }
void store(V3 v, float out[3]) {
    out[0] = float(v.x);
    out[1] = float(v.y);
    out[2] = float(v.z);
}

struct Q {
    double x = 0, y = 0, z = 0, w = 1;
};
Q mul(Q a, Q b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
Q conj(Q q) { return {-q.x, -q.y, -q.z, q.w}; }
Q norm(Q q) {
    const double l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(l > 1e-12) || !std::isfinite(l))
        return Q{};
    return {q.x / l, q.y / l, q.z / l, q.w / l};
}
Q toq(const Quat& q) { return norm(Q{q.x, q.y, q.z, q.w}); }
Quat tof(Q q) {
    q = norm(q);
    return quat_normalize(Quat{float(q.x), float(q.y), float(q.z), float(q.w)});
}
V3 rotate(Q q, V3 v) {
    const V3 u{q.x, q.y, q.z};
    const V3 t = cross(u, v) * 2.0;
    return v + t * q.w + cross(u, t);
}
Q axis_angle(V3 axis, double radians) {
    const V3 a = unit(axis);
    const double s = std::sin(radians * 0.5);
    return norm(Q{a.x * s, a.y * s, a.z * s, std::cos(radians * 0.5)});
}
Q from_to(V3 a, V3 b) {
    a = unit(a);
    b = unit(b);
    const double d = dot(a, b);
    if (d > -0.999999) {
        const V3 c = cross(a, b);
        return norm(Q{c.x, c.y, c.z, 1.0 + d});
    }
    V3 side = cross(a, V3{1, 0, 0});
    if (length(side) < 1e-6)
        side = cross(a, V3{0, 1, 0});
    return axis_angle(side, kPi);
}

bool descends(const std::vector<std::int16_t>& parents, int bone, int ancestor) {
    for (std::size_t guard = 0; bone >= 0 && guard <= parents.size(); ++guard) {
        bone = parents[std::size_t(bone)];
        if (bone == ancestor)
            return true;
    }
    return false;
}

V3 pole_side(const LimbChain& chain, Q frame, V3 axis) {
    const V3 pole = rotate(frame, from(chain.pole));
    const V3 fallback = rotate(frame, from(chain.fallback));
    V3 p = pole - axis * dot(pole, axis);
    const double l = length(p);
    constexpr double kBlend = 0.25;
    if (l < kBlend) {
        const V3 q = fallback - axis * dot(fallback, axis);
        p = p + q * ((kBlend - l) / kBlend);
    }
    if (length(p) < 1e-9) {
        p = cross(axis, V3{0, 0, 1});
        if (length(p) < 1e-9)
            p = cross(axis, V3{0, 1, 0});
    }
    return unit(p);
}

Q chain_frame(const LimbChain& chain, const std::vector<BoneTransform>& posed) {
    if (chain.frame_bone < 0 || std::size_t(chain.frame_bone) >= posed.size())
        return Q{};
    return norm(mul(toq(posed[std::size_t(chain.frame_bone)].rotation), conj(toq(chain.frame_bind))));
}

double natural_roll(const LimbChain& chain, Q frame, V3 a, V3 b, V3 c) {
    const V3 axis = unit(c - a);
    const V3 elbow = b - a;
    const V3 current = elbow - axis * dot(elbow, axis);
    const double upper = length(elbow);
    if (length(axis) < 0.5 || !(upper > 1e-6) || length(current) < 0.01 * upper)
        return 0.0;
    const V3 side = pole_side(chain, frame, axis);
    const V3 bent = unit(current);
    const double roll = std::atan2(dot(cross(side, bent), axis), dot(side, bent)) * kRadToDeg;
    return std::isfinite(roll) ? roll : 0.0;
}

Q delta_frame(const ModelSolve& solve, int bone) {
    const int parent = solve.parents[std::size_t(bone)];
    if (parent < 0)
        return Q{};
    return norm(mul(toq(solve.posed[std::size_t(parent)].rotation),
                    conj(toq(solve.base[std::size_t(parent)].rotation))));
}

void fold(std::vector<Quat>& deltas, int bone, Q frame, Q turn) {
    const Q delta = toq(deltas[std::size_t(bone)]);
    deltas[std::size_t(bone)] = tof(mul(conj(frame), mul(turn, mul(frame, delta))));
}

// Prepare `lifted` and the FK of `shown` + `deltas` with the pelvis offset.
bool lifted_solve(const Skeleton& shown, const std::vector<Attachment>& attach, const IkRig& rig,
                  const std::vector<Quat>& deltas, float pelvis_z, Skeleton& lifted,
                  ModelSolve& solve) {
    if (!solve_model(shown, deltas, attach, solve))
        return false;
    if (lifted.size() != shown.size() || lifted.parents != shown.parents) {
        lifted = shown;
    } else {
        lifted.bind_local = shown.bind_local;
    }
    const int pelvis = rig.pelvis;
    if (pelvis_z == 0.0f || pelvis < 0 || std::size_t(pelvis) >= shown.size())
        return true;
    // Move the pelvis' local position by the model-space offset, then shift
    // the posed positions of everything it carries (rotations are unchanged).
    const V3 offset{0.0, 0.0, double(pelvis_z)};
    V3 local = offset;
    const int parent = solve.parents[std::size_t(pelvis)];
    if (parent >= 0) {
        const BoneTransform& p = solve.posed[std::size_t(parent)];
        local = rotate(conj(toq(p.rotation)), offset) * (1.0 / double(p.scale));
    }
    float* at = lifted.bind_local[std::size_t(pelvis)].position;
    at[0] += float(local.x);
    at[1] += float(local.y);
    at[2] += float(local.z);
    const std::size_t count = shown.size();
    constexpr std::size_t kStackBones = 512;
    signed char under_stack[kStackBones];
    int chain_stack[kStackBones];
    std::vector<signed char> under_heap;
    std::vector<int> chain_heap;
    signed char* under = under_stack;
    int* chain = chain_stack;
    if (count > kStackBones) {
        under_heap.resize(count);
        chain_heap.resize(count);
        under = under_heap.data();
        chain = chain_heap.data();
    }
    std::fill_n(under, count, static_cast<signed char>(-1));
    under[std::size_t(pelvis)] = 1;
    for (std::size_t i = 0; i < count; ++i) {
        if (under[i] >= 0)
            continue;
        std::size_t depth = 0;
        int bone = int(i);
        for (std::size_t guard = 0; bone >= 0 && under[std::size_t(bone)] < 0 && guard < count;
             ++guard) {
            chain[depth++] = bone;
            bone = solve.parents[std::size_t(bone)];
        }
        const signed char verdict = bone >= 0 && under[std::size_t(bone)] > 0 ? 1 : 0;
        for (std::size_t k = 0; k < depth; ++k)
            under[std::size_t(chain[k])] = verdict;
    }
    for (std::size_t i = 0; i < count; ++i)
        if (under[i] > 0)
            solve.posed[i].position[2] += pelvis_z;
    return true;
}

void report_limbs(const IkRig& rig, const ModelSolve& solve, IkReport& report) {
    for (std::size_t limb = 0; limb < kLimbCount; ++limb) {
        const LimbChain& chain = rig.limbs[limb];
        if (!chain.valid())
            continue;
        const V3 a = position(solve.posed[std::size_t(chain.upper)]);
        const V3 b = position(solve.posed[std::size_t(chain.lower)]);
        const V3 c = position(solve.posed[std::size_t(chain.end)]);
        store(c, report.fk_end[limb]);
        store(c, report.end[limb]);
        store(b, report.elbow[limb]);
        const double l1 = length(b - a), l2 = length(c - b);
        report.limb_length[limb] = float(l1 + l2);
        const V3 axis = unit(c - a);
        const Q frame = chain_frame(chain, solve.posed);
        const V3 nat = pole_side(chain, frame, length(axis) > 0.5 ? axis : V3{1.0, 0.0, 0.0});
        const V3 bend = (b - a) - axis * dot(b - a, axis);
        const V3 pdir = (length(axis) > 0.5 && length(bend) > 1e-4 * (l1 + l2)) ? unit(bend) : nat;
        store(pdir, report.pole_dir[limb]);
        report.natural_roll[limb] =
            float(natural_roll(chain, frame, a, b, c));
        report.mapped |= 1u << limb;
    }
}

}

std::uint32_t IkRig::mask() const noexcept {
    std::uint32_t bits = 0;
    for (std::size_t limb = 0; limb < kLimbCount; ++limb)
        if (limbs[limb].valid())
            bits |= 1u << limb;
    return bits;
}

IkRig build_ik_rig(const Skeleton& bind, const RigMap& map) {
    IkRig rig;
    if (!valid_skeleton(bind))
        return rig;
    std::vector<BoneTransform> model;
    if (!solve_model(bind, {}, model) || model.size() != bind.size())
        return rig;
    rig.bones = bind.size();
    rig.pelvis = map.pelvis;
    for (std::size_t limb = 0; limb < kLimbCount; ++limb) {
        const bool arm = limb < 2;
        const int side = int(limb & 1);
        LimbChain chain;
        chain.upper = arm ? map.arm_upper[side] : map.leg_upper[side];
        chain.lower = arm ? map.arm_lower[side] : map.leg_lower[side];
        chain.end = arm ? map.hand[side] : map.ankle[side];
        if (!chain.valid() || !descends(bind.parents, chain.lower, chain.upper) ||
            !descends(bind.parents, chain.end, chain.lower))
            continue;
        chain.frame_bone = bind.parents[std::size_t(chain.upper)];
        if (chain.frame_bone >= 0)
            chain.frame_bind = quat_normalize(model[std::size_t(chain.frame_bone)].rotation);
        const double out = side == 0 ? 1.0 : -1.0;
        const V3 natural = arm ? unit(V3{-1.0, 0.35 * out, -0.3}) : V3{1.0, 0.0, 0.0};
        const V3 fallback = arm ? V3{0.0, 0.0, -1.0} : V3{0.0, 0.0, 1.0};
        V3 pole = natural;
        const V3 a = position(model[std::size_t(chain.upper)]);
        const V3 b = position(model[std::size_t(chain.lower)]);
        const V3 c = position(model[std::size_t(chain.end)]);
        const V3 axis = unit(c - a);
        const V3 elbow = b - a;
        const V3 bend = elbow - axis * dot(elbow, axis);
        if (length(axis) > 0.5 && length(bend) > 0.03 * length(elbow) &&
            dot(unit(bend), natural) > 0.0)
            pole = unit(bend);
        store(pole, chain.pole);
        store(fallback, chain.fallback);
        rig.limbs[limb] = chain;
    }
    return rig;
}

float soft_reach(float distance, float upper, float lower, float hold) noexcept {
    const double total = double(upper) + double(lower);
    if (!(total > 1e-6) || !std::isfinite(distance))
        return 0.0f;
    double low = std::max(std::abs(double(upper) - double(lower)) + 0.01 * total, 0.03 * total);
    if (std::isfinite(hold) && hold > 0.0f)
        low = std::min(low, double(hold));
    double knee = 0.99 * total, ceiling = double(kIkSoftReach) * total;
    if (std::isfinite(hold) && double(hold) > knee) {
        knee = std::min(double(hold), total);
        ceiling = std::max(ceiling, std::min(total, knee + 0.0009 * total));
    }
    double d = std::max(double(distance), low);
    if (d > knee)
        d = ceiling > knee ? knee + (ceiling - knee) * std::tanh((d - knee) / (ceiling - knee))
                           : knee;
    return float(d);
}

float stretch_factor(float distance, float total) noexcept {
    if (!std::isfinite(distance) || !std::isfinite(total) || !(total > 1e-6f))
        return 1.0f;
    const double knee = 0.99 * double(total);
    if (!(double(distance) > knee))
        return 1.0f;
    return float(std::min(double(distance) / knee, double(kIkStretchMax)));
}

bool limb_report(const Skeleton& shown, const std::vector<Attachment>& attach, const IkRig& rig,
                 const std::vector<Quat>& deltas, float pelvis_z, IkReport& report) {
    report = IkReport{};
    if (!rig.fits(shown))
        return false;
    try {
        Skeleton lifted;
        ModelSolve solve;
        if (!lifted_solve(shown, attach, rig, deltas, pelvis_z, lifted, solve))
            return false;
        report_limbs(rig, solve, report);
        return true;
    } catch (...) {
        return false;
    }
}

bool apply_limb_ik(const Skeleton& shown, const std::vector<Attachment>& attach, const IkRig& rig,
                   const LimbIk& ik, std::vector<Quat>& deltas, Skeleton& lifted,
                   IkReport* report) {
    if (!ik.active() || !rig.fits(shown) || (!deltas.empty() && deltas.size() != shown.size()))
        return false;
    try {
        std::vector<Quat> next = deltas;
        if (next.empty())
            next.assign(shown.size(), Quat{});
        Skeleton scratch;
        Skeleton& out = &lifted == &shown ? scratch : lifted;
        ModelSolve solve;
        if (!lifted_solve(shown, attach, rig, next, ik.pelvis_z, out, solve))
            return false;
        IkReport local;
        report_limbs(rig, solve, local);
        // Allow stretch: a leg whose target lies past the knee of its reach
        // band lengthens its thigh and shin together (their local offsets in
        // the lifted skeleton), up to kIkStretchMax, so the ankle stays on
        // the target; Lock to limit keeps the natural length.
        if (ik.stretch) {
            bool stretched = false;
            for (Limb leg : {Limb::LegL, Limb::LegR}) {
                const std::size_t limb = std::size_t(leg);
                const LimbChain& chain = rig.limbs[limb];
                const LimbTarget& want = ik.limbs[limb];
                if (!want.enabled || !chain.valid())
                    continue;
                const V3 target = from(want.target);
                const V3 a = position(solve.posed[std::size_t(chain.upper)]);
                const V3 b = position(solve.posed[std::size_t(chain.lower)]);
                const V3 c = position(solve.posed[std::size_t(chain.end)]);
                const double total = length(b - a) + length(c - b);
                const double factor =
                    stretch_factor(float(length(target - a)), float(total));
                if (!finite3(target) || !(factor > 1.0))
                    continue;
                for (int bone : {chain.lower, chain.end}) {
                    float* at = out.bind_local[std::size_t(bone)].position;
                    for (int axis = 0; axis < 3; ++axis)
                        at[axis] = float(double(at[axis]) * factor);
                }
                stretched = true;
            }
            if (stretched && !solve_model(out, next, attach, solve))
                return false;
        }
        float hold[kLimbCount]{};
        for (std::size_t limb = 0; limb < kLimbCount; ++limb)
            if (rig.limbs[limb].valid())
                hold[limb] = float(length(position(solve.posed[std::size_t(rig.limbs[limb].end)]) -
                                          position(solve.posed[std::size_t(rig.limbs[limb].upper)])));
        for (int pass = 0; pass < 2; ++pass) {
            if (pass == 1 && !solve_model(out, next, attach, solve))
                return false;
            bool moved = false;
            for (std::size_t limb = 0; limb < kLimbCount; ++limb) {
                const LimbChain& chain = rig.limbs[limb];
                const LimbTarget& want = ik.limbs[limb];
                if (!want.enabled || !chain.valid())
                    continue;
                const V3 target = from(want.target);
                if (!finite3(target))
                    continue;
                const V3 a = position(solve.posed[std::size_t(chain.upper)]);
                const V3 b = position(solve.posed[std::size_t(chain.lower)]);
                const V3 c = position(solve.posed[std::size_t(chain.end)]);
                const double l1 = length(b - a), l2 = length(c - b);
                if (!(l1 > 1e-4) || !(l2 > 1e-4))
                    continue;
                V3 axis = unit(target - a);
                if (length(axis) < 0.5)
                    axis = unit(c - a);
                if (length(axis) < 0.5)
                    continue;
                const double reach =
                    double(soft_reach(float(length(target - a)), float(l1), float(l2), hold[limb]));
                const Q frame = chain_frame(chain, solve.posed);
                V3 side = pole_side(chain, frame, axis);
                if (want.pole_mode == PoleMode::Position) {
                    const V3 p = from(want.pole);
                    if (finite3(p)) {
                        const V3 rel = p - a;
                        const double rel_len = length(rel);
                        const V3 s_raw = rel - axis * dot(rel, axis);
                        const double s_len = length(s_raw);
                        if (rel_len > 1e-4 && s_len > 1e-5) {
                            const V3 s_pos = s_raw * (1.0 / s_len);
                            const double sin_ang = s_len / rel_len;
                            constexpr double kLo = 0.002;
                            constexpr double kHi = 0.0349; // sin(2 deg)
                            if (sin_ang >= kHi) {
                                side = s_pos;
                            } else if (sin_ang > kLo) {
                                const double t = (sin_ang - kLo) / (kHi - kLo);
                                const double w = t * t * (3.0 - 2.0 * t);
                                const V3 blended = side * (1.0 - w) + s_pos * w;
                                if (length(blended) > 1e-5)
                                    side = unit(blended);
                            }
                        }
                    }
                } else {
                    const double roll = double(quantize_ik_roll(want.roll)) * kDegToRad;
                    side = unit(side * std::cos(roll) + cross(axis, side) * std::sin(roll));
                }
                const double cosine =
                    std::clamp((l1 * l1 + reach * reach - l2 * l2) / (2.0 * l1 * reach), -1.0, 1.0);
                const double sine = std::sqrt(std::max(0.0, 1.0 - cosine * cosine));
                const V3 elbow = a + (axis * cosine + side * sine) * l1;
                const V3 tip = a + axis * reach;
                const Q turn_upper = from_to(b - a, elbow - a);
                const Q turn_lower = from_to(rotate(turn_upper, c - b), tip - elbow);
                if (!finite3(elbow) || !finite3(tip))
                    continue;
                const Q upper_frame = delta_frame(solve, chain.upper);
                const Q lower_frame = delta_frame(solve, chain.lower);
                const Q end_frame = delta_frame(solve, chain.end);
                const Q both = norm(mul(turn_lower, turn_upper));
                fold(next, chain.upper, upper_frame, turn_upper);
                fold(next, chain.lower, lower_frame,
                     norm(mul(conj(turn_upper), mul(turn_lower, turn_upper))));
                fold(next, chain.end, end_frame, conj(both));
                store(tip, local.end[limb]);
                store(elbow, local.elbow[limb]);
                store(side, local.pole_dir[limb]);
                local.limb_length[limb] = float(l1 + l2);
                local.solved |= 1u << limb;
                moved = true;
            }
            if (!moved)
                break;
        }
        for (const Quat& q : next)
            if (!std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z) ||
                !std::isfinite(q.w))
                return false;
        if (&out == &scratch)
            lifted = std::move(scratch);
        deltas.swap(next);
        if (report)
            *report = local;
        return true;
    } catch (...) {
        return false;
    }
}

std::vector<BoneOverride> bake_limb(const Skeleton& skeleton, const IkRig& rig, Limb limb,
                                    const std::vector<Quat>& before,
                                    const std::vector<Quat>& after, const Pose& pose) {
    std::vector<BoneOverride> out;
    const std::size_t at = std::size_t(limb);
    if (at >= kLimbCount || !rig.fits(skeleton) || after.size() != skeleton.size() ||
        (!before.empty() && before.size() != skeleton.size()))
        return out;
    const LimbChain& chain = rig.limbs[at];
    if (!chain.valid())
        return out;
    for (int bone : {chain.upper, chain.lower, chain.end}) {
        const std::uint32_t key = bone_key(skeleton.names[std::size_t(bone)]);
        const Q was = before.empty() ? Q{} : toq(before[std::size_t(bone)]);
        const Q now = toq(after[std::size_t(bone)]);
        const BoneAngles* own = pose.find(key);
        const Q mine = own ? toq(angles_quat(*own)) : Q{};
        BoneAngles angles = quat_angles(tof(mul(now, mul(conj(was), mine))));
        for (float* v : {&angles.pitch, &angles.yaw, &angles.roll}) {
            if (!std::isfinite(*v))
                *v = 0.0f;
            *v = std::clamp(*v, -kBoneAngleLimit, kBoneAngleLimit);
            if (std::abs(*v) < 1e-4f)
                *v = 0.0f;
        }
        out.push_back({key, angles});
    }
    return out;
}

void promote_roll_to_pole(const float elbow[3], const float pole_dir[3], float limb_length,
                          float out_pole[3]) noexcept {
    if (!elbow || !pole_dir || !out_pole)
        return;
    const float span =
        (std::isfinite(limb_length) && limb_length > 1.0f) ? (0.45f * limb_length) : 18.0f;
    for (int axis = 0; axis < 3; ++axis) {
        const float v = elbow[axis] + span * pole_dir[axis];
        out_pole[axis] = std::isfinite(v) ? v : elbow[axis];
    }
}

bool ik_space_convert_point(const BoneTransform& from_frame, const BoneTransform& to_frame,
                            const float in_pt[3], float out_pt[3]) noexcept {
    if (!in_pt || !out_pt)
        return false;
    const V3 p = from(in_pt);
    if (!finite3(p) || !std::isfinite(from_frame.scale) || !std::isfinite(to_frame.scale) ||
        !(to_frame.scale > 1e-5f))
        return false;
    const Q q_from = norm(toq(from_frame.rotation));
    const V3 p_world = from(from_frame.position) + rotate(q_from, p * double(from_frame.scale));
    const Q q_to = norm(toq(to_frame.rotation));
    const V3 p_out = rotate(conj(q_to), p_world - from(to_frame.position)) *
                     (1.0 / double(to_frame.scale));
    if (!finite3(p_out))
        return false;
    store(p_out, out_pt);
    return true;
}

}
