#include "dolly_rig_face_pins.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace dolly::rig {

namespace {

constexpr double kPi = 3.14159265358979323846;

struct V3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

inline V3 v3(const float p[3]) noexcept { return {p[0], p[1], p[2]}; }
inline V3 operator+(V3 a, V3 b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, float s) noexcept { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(V3 a, V3 b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float length(V3 a) noexcept { return std::sqrt(dot(a, a)); }
inline V3 unit(V3 a) noexcept {
    const float l = length(a);
    return l > 1e-6f ? a * (1.0f / l) : V3{0.0f, 0.0f, 0.0f};
}
inline bool finite3(V3 a) noexcept {
    return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z);
}
inline void store3(V3 v, float out[3]) noexcept {
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
}
inline V3 rotate_v3(const Quat& q, V3 v) noexcept {
    const float in[3]{v.x, v.y, v.z};
    float out[3]{};
    quat_rotate(q, in, out);
    return v3(out);
}
inline float smoothstep(float lo, float hi, float x) noexcept {
    if (!(hi > lo))
        return x >= hi ? 1.0f : 0.0f;
    const float t = std::clamp((x - lo) / (hi - lo), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline std::int8_t clamp_d(Detail d, float v) noexcept {
    return std::int8_t(clamp_detail(d, v));
}

// Asymmetric paired channel helper (FaceLR: c_L = base + delta, c_R = base - delta).
void apply_paired_channel(Detail base_d, Detail delta_d,
                          const std::array<std::int8_t, kDetailCount>& start, int side,
                          float delta_amount, bool x_mirror,
                          std::array<std::int8_t, kDetailCount>& out, int& shown_val) noexcept {
    const DetailInfo& info = detail_info(base_d);
    const float c_l = float(start[std::size_t(base_d)]) + float(start[std::size_t(delta_d)]);
    const float c_r = float(start[std::size_t(base_d)]) - float(start[std::size_t(delta_d)]);
    if (x_mirror || side == 0) {
        const float cur = side == 2 ? c_r : c_l;
        const float next = std::clamp(cur + delta_amount, float(info.min), float(info.max));
        out[std::size_t(base_d)] = clamp_d(base_d, next);
        out[std::size_t(delta_d)] = 0;
        shown_val = int(out[std::size_t(base_d)]);
        return;
    }
    if (side == 1) {
        const float next_l = std::clamp(c_l + delta_amount, float(info.min), float(info.max));
        const float next_base = 0.5f * (next_l + c_r);
        const float next_delta = 0.5f * (next_l - c_r);
        out[std::size_t(base_d)] = clamp_d(base_d, next_base);
        out[std::size_t(delta_d)] = clamp_d(delta_d, next_delta);
        shown_val = int(std::lround(next_l));
    } else {
        const float next_r = std::clamp(c_r + delta_amount, float(info.min), float(info.max));
        const float next_base = 0.5f * (c_l + next_r);
        const float next_delta = 0.5f * (c_l - next_r);
        out[std::size_t(base_d)] = clamp_d(base_d, next_base);
        out[std::size_t(delta_d)] = clamp_d(delta_d, next_delta);
        shown_val = int(std::lround(next_r));
    }
}

void reset_paired_channel(Detail base_d, Detail delta_d, int side, bool x_mirror,
                          std::array<std::int8_t, kDetailCount>& details) noexcept {
    if (x_mirror || side == 0) {
        details[std::size_t(base_d)] = 0;
        details[std::size_t(delta_d)] = 0;
        return;
    }
    const float c_l = float(details[std::size_t(base_d)]) + float(details[std::size_t(delta_d)]);
    const float c_r = float(details[std::size_t(base_d)]) - float(details[std::size_t(delta_d)]);
    const float next_l = side == 1 ? 0.0f : c_l;
    const float next_r = side == 2 ? 0.0f : c_r;
    details[std::size_t(base_d)] = clamp_d(base_d, 0.5f * (next_l + next_r));
    details[std::size_t(delta_d)] = clamp_d(delta_d, 0.5f * (next_l - next_r));
}

bool match_pin_part(FacePinId pin, FacePart part) noexcept {
    switch (pin) {
    case FacePinId::BrowL:
    case FacePinId::BrowR:
        return part == FacePart::BrowInner || part == FacePart::BrowMid ||
               part == FacePart::BrowOuter;
    case FacePinId::LidL:
    case FacePinId::LidR:
        return part == FacePart::LidUpper || part == FacePart::LidLower ||
               part == FacePart::Squint;
    case FacePinId::CheekL:
    case FacePinId::CheekR:
        return part == FacePart::Cheek || part == FacePart::Cheekbone;
    case FacePinId::Nose:
        return part == FacePart::Nose;
    case FacePinId::MouthCornerL:
    case FacePinId::MouthCornerR:
        return part == FacePart::CornerUpper || part == FacePart::CornerLower;
    case FacePinId::UpperLip:
        return part == FacePart::LipUpper;
    case FacePinId::LowerLip:
        return part == FacePart::LipLower || part == FacePart::Chin;
    default:
        return false;
    }
}

struct RatioOffset {
    float fwd, left, up;
};

RatioOffset tier2_offset(FacePinId pin) noexcept {
    switch (pin) {
    case FacePinId::EyeAim:       return {+3.20f,  0.00f,  0.00f};
    case FacePinId::BrowL:        return {+0.45f, +0.50f, +0.42f};
    case FacePinId::BrowR:        return {+0.45f, -0.50f, +0.42f};
    case FacePinId::LidL:         return {+0.48f, +0.50f, +0.16f};
    case FacePinId::LidR:         return {+0.48f, -0.50f, +0.16f};
    case FacePinId::CheekL:       return {+0.38f, +0.72f, -0.35f};
    case FacePinId::CheekR:       return {+0.38f, -0.72f, -0.35f};
    case FacePinId::Nose:         return {+0.68f,  0.00f, -0.30f};
    case FacePinId::MouthCornerL: return {+0.52f, +0.46f, -0.92f};
    case FacePinId::MouthCornerR: return {+0.52f, -0.46f, -0.92f};
    case FacePinId::UpperLip:     return {+0.62f,  0.00f, -0.82f};
    case FacePinId::LowerLip:     return {+0.60f,  0.00f, -1.04f};
    case FacePinId::Jaw:          return {+0.42f,  0.00f, -1.42f};
    case FacePinId::Tongue:       return {+0.50f,  0.00f, -1.02f};
    default:                      return {0.0f, 0.0f, 0.0f};
    }
}

} // namespace

const char* face_pin_label(FacePinId id) noexcept {
    switch (id) {
    case FacePinId::EyeAim:       return "Eye Aim";
    case FacePinId::BrowL:        return "Brow L";
    case FacePinId::BrowR:        return "Brow R";
    case FacePinId::LidL:         return "Lid L";
    case FacePinId::LidR:         return "Lid R";
    case FacePinId::CheekL:       return "Cheek L";
    case FacePinId::CheekR:       return "Cheek R";
    case FacePinId::Nose:         return "Nose";
    case FacePinId::MouthCornerL: return "Mouth L";
    case FacePinId::MouthCornerR: return "Mouth R";
    case FacePinId::UpperLip:     return "Upper Lip";
    case FacePinId::LowerLip:     return "Lower Lip";
    case FacePinId::Jaw:          return "Jaw";
    case FacePinId::Tongue:       return "Tongue";
    default:                      return "Face";
    }
}

std::uint32_t face_pin_features(FacePinId id) noexcept {
    switch (id) {
    case FacePinId::EyeAim:       return kFeatureEyes;
    case FacePinId::BrowL:
    case FacePinId::BrowR:        return kFeatureBrows;
    case FacePinId::LidL:
    case FacePinId::LidR:         return kFeatureBlink | kFeatureSquint;
    case FacePinId::CheekL:
    case FacePinId::CheekR:       return kFeatureSmile | kFeatureLips | kFeatureNose;
    case FacePinId::Nose:         return kFeatureNose;
    case FacePinId::MouthCornerL:
    case FacePinId::MouthCornerR: return kFeatureSmile | kFeatureLips;
    case FacePinId::UpperLip:
    case FacePinId::LowerLip:     return kFeatureLips;
    case FacePinId::Jaw:          return kFeatureJaw | kFeatureJawSide;
    case FacePinId::Tongue:       return kFeatureTongue;
    default:                      return 0u;
    }
}

std::uint8_t face_pin_side(FacePinId id) noexcept {
    switch (id) {
    case FacePinId::BrowL:
    case FacePinId::LidL:
    case FacePinId::CheekL:
    case FacePinId::MouthCornerL:
        return 1u;
    case FacePinId::BrowR:
    case FacePinId::LidR:
    case FacePinId::CheekR:
    case FacePinId::MouthCornerR:
        return 2u;
    default:
        return 0u;
    }
}

FacePinFrame resolve_face_pins(const Skeleton& bind_skeleton,
                               const std::vector<BoneTransform>& bind_model,
                               const std::vector<BoneTransform>& world_frames,
                               const ExpressionRig& expr, const Pose* pose,
                               std::uint32_t combined_features) noexcept {
    FacePinFrame out{};
    if (shows_bind(pose) || (combined_features & kFeatureFace) == 0u)
        return out;
    const FaceRig& face = expr.face;
    if (face.head < 0 || std::size_t(face.head) >= world_frames.size() ||
        std::size_t(face.head) >= bind_model.size())
        return out;

    float bind_fwd_arr[3]{}, bind_left_arr[3]{}, bind_up_arr[3]{};
    float bind_scale = 4.0f;
    if (!face_head_axes(bind_model, bind_skeleton, face, bind_fwd_arr, bind_left_arr, bind_up_arr,
                        bind_scale))
        return out;

    const BoneTransform& head_bind = bind_model[std::size_t(face.head)];
    const BoneTransform& head_world_tf = world_frames[std::size_t(face.head)];
    const Quat head_delta = quat_normalize(
        quat_multiply(quat_normalize(head_world_tf.rotation),
                      quat_conjugate(quat_normalize(head_bind.rotation))));

    const V3 fwd = unit(rotate_v3(head_delta, v3(bind_fwd_arr)));
    const V3 up = unit(rotate_v3(head_delta, v3(bind_up_arr)));
    const V3 left = unit(cross(up, fwd));
    if (!finite3(fwd) || !finite3(left) || !finite3(up) || length(fwd) < 0.5f ||
        length(left) < 0.5f)
        return out;

    const float world_scale =
        (std::isfinite(head_world_tf.scale) && head_world_tf.scale > 0.01f)
            ? head_world_tf.scale
            : 1.0f;
    float eye_span = bind_scale * world_scale;
    V3 eye_mid = v3(head_world_tf.position);
    if (face.eyes[0] >= 0 && face.eyes[1] >= 0 &&
        std::size_t(face.eyes[0]) < world_frames.size() &&
        std::size_t(face.eyes[1]) < world_frames.size()) {
        const V3 e_l = v3(world_frames[std::size_t(face.eyes[0])].position);
        const V3 e_r = v3(world_frames[std::size_t(face.eyes[1])].position);
        eye_mid = (e_l + e_r) * 0.5f;
        const float span = length(e_l - e_r);
        if (std::isfinite(span) && span > 0.2f)
            eye_span = span;
    } else {
        // Head bone origin sits near the base of the skull; shift eye midpoint forward/up.
        eye_mid = eye_mid + fwd * (0.35f * eye_span) + up * (0.55f * eye_span);
    }
    eye_span = std::clamp(eye_span, 0.2f, 80.0f);

    store3(v3(head_world_tf.position), out.head_world);
    store3(eye_mid, out.eye_mid_world);
    store3(fwd, out.forward_world);
    store3(left, out.left_world);
    store3(up, out.up_world);
    out.eye_span_world = eye_span;
    out.valid = true;

    const int jaw_val = pose ? int(pose->details[std::size_t(Detail::Jaw)]) : 0;
    const int tongue_val = pose ? int(pose->details[std::size_t(Detail::Tongue)]) : 0;
    const float eye_yaw_rad =
        pose ? float(double(pose->details[std::size_t(Detail::EyeYaw)]) * kPi / 180.0) : 0.0f;
    const float eye_pitch_rad =
        pose ? float(double(pose->details[std::size_t(Detail::EyePitch)]) * kPi / 180.0) : 0.0f;

    for (std::size_t i = 0; i < kFacePinCount; ++i) {
        const auto pin_id = FacePinId(i);
        const std::uint32_t req = face_pin_features(pin_id);
        FacePinAnchor& anchor = out.pins[i];
        anchor.feature_mask = req;
        anchor.side = face_pin_side(pin_id);
        if ((combined_features & req) == 0u)
            continue;
        if (pin_id == FacePinId::Tongue && jaw_val <= 15 && tongue_val <= 0)
            continue;

        if (pin_id == FacePinId::EyeAim) {
            V3 gaze = unit(fwd * (std::cos(eye_yaw_rad) * std::cos(eye_pitch_rad)) +
                           left * std::sin(eye_yaw_rad) + up * std::sin(eye_pitch_rad));
            if (length(gaze) < 0.5f)
                gaze = fwd;
            const V3 pos = eye_mid + gaze * (3.2f * eye_span);
            if (finite3(pos)) {
                store3(pos, anchor.world_pos);
                anchor.valid = true;
            }
            continue;
        }

        // Tier 1: live FaceRig bone centroid + subtle skin-surface offset.
        V3 sum{};
        int count = 0;
        if (pin_id == FacePinId::Jaw && face.jaw >= 0 &&
            std::size_t(face.jaw) < world_frames.size()) {
            sum = v3(world_frames[std::size_t(face.jaw)].position) + fwd * (0.45f * eye_span) -
                  up * (0.25f * eye_span);
            count = 1;
        } else if (pin_id == FacePinId::Tongue && !face.tongue.empty()) {
            const int tb = face.tongue.back();
            if (tb >= 0 && std::size_t(tb) < world_frames.size()) {
                sum = v3(world_frames[std::size_t(tb)].position) + fwd * (0.15f * eye_span);
                count = 1;
            }
        } else {
            for (const FaceBone& fb : face.bones) {
                if (fb.bone < 0 || std::size_t(fb.bone) >= world_frames.size())
                    continue;
                if (!match_pin_part(pin_id, fb.part))
                    continue;
                const V3 bp = v3(world_frames[std::size_t(fb.bone)].position);
                const float side_proj = dot(bp - eye_mid, left);
                if (anchor.side == 1u && side_proj < -0.02f * eye_span)
                    continue;
                if (anchor.side == 2u && side_proj > 0.02f * eye_span)
                    continue;
                sum = sum + bp;
                ++count;
            }
            if (count > 0)
                sum = sum * (1.0f / float(count)) + fwd * (0.12f * eye_span);
        }

        if (count > 0 && finite3(sum)) {
            store3(sum, anchor.world_pos);
            anchor.valid = true;
            anchor.tier1_bone = true;
            continue;
        }

        // Tier 2: morph-only anatomical proportions over calibrated head frame.
        const RatioOffset r = tier2_offset(pin_id);
        const V3 pos = eye_mid + (fwd * r.fwd + left * r.left + up * r.up) * eye_span;
        if (finite3(pos)) {
            store3(pos, anchor.world_pos);
            anchor.valid = true;
            anchor.tier1_bone = false;
        }
    }
    return out;
}

float face_pin_span_alpha(float eye_span_px, float ui_scale) noexcept {
    if (!std::isfinite(eye_span_px) || !std::isfinite(ui_scale) || ui_scale <= 0.0f)
        return 0.0f;
    return smoothstep(28.0f * ui_scale, 56.0f * ui_scale, eye_span_px);
}

float face_pin_facing_alpha(const float forward_world[3], const float head_world[3],
                            const double camera_world[3]) noexcept {
    const V3 fwd = unit(v3(forward_world));
    const V3 to_cam = unit({float(camera_world[0] - double(head_world[0])),
                            float(camera_world[1] - double(head_world[1])),
                            float(camera_world[2] - double(head_world[2]))});
    if (!finite3(fwd) || !finite3(to_cam) || length(fwd) < 0.5f || length(to_cam) < 0.5f)
        return 0.0f;
    return smoothstep(-0.20f, 0.15f, dot(fwd, to_cam));
}

float face_pin_scale(float eye_span_px, float ui_scale, float bone_dot_scale) noexcept {
    const float s = std::isfinite(ui_scale) ? std::max(0.5f, ui_scale) : 1.0f;
    const float b = std::isfinite(bone_dot_scale) ? std::clamp(bone_dot_scale, 0.5f, 2.0f) : 1.0f;
    const float span_factor =
        std::isfinite(eye_span_px) ? std::clamp(eye_span_px / (96.0f * s), 0.70f, 1.25f) : 1.0f;
    return s * b * span_factor;
}

bool apply_face_pin_drag(FacePinId pin, const std::array<std::int8_t, kDetailCount>& start_details,
                         float dx_head_left, float dy_head_up, bool x_mirror,
                         std::array<std::int8_t, kDetailCount>& out_details, char* readout,
                         std::size_t readout_cap) noexcept {
    if (!std::isfinite(dx_head_left) || !std::isfinite(dy_head_up))
        return false;
    out_details = start_details;
    constexpr float kGain = 110.0f; // ~0.9 eye-spans for full 0..100% travel
    const std::uint8_t side = face_pin_side(pin);
    // Inward motion toward nose bridge: -dx for Left side (+left), +dx for Right side (-left).
    const float inward = side == 1u ? -dx_head_left : (side == 2u ? dx_head_left : 0.0f);
    int shown_primary = 0;
    const char* unit_suffix = "%";

    switch (pin) {
    case FacePinId::EyeAim: {
        const float yaw = float(start_details[std::size_t(Detail::EyeYaw)]) + dx_head_left * 30.0f;
        const float pitch = float(start_details[std::size_t(Detail::EyePitch)]) + dy_head_up * 24.0f;
        out_details[std::size_t(Detail::EyeYaw)] = clamp_d(Detail::EyeYaw, yaw);
        out_details[std::size_t(Detail::EyePitch)] = clamp_d(Detail::EyePitch, pitch);
        shown_primary = int(out_details[std::size_t(Detail::EyeYaw)]);
        unit_suffix = "\xC2\xB0";
        break;
    }
    case FacePinId::BrowL:
    case FacePinId::BrowR: {
        apply_paired_channel(Detail::Brows, Detail::BrowsDelta, start_details, int(side),
                             dy_head_up * kGain, x_mirror, out_details, shown_primary);
        const float tilt = float(start_details[std::size_t(Detail::BrowTilt)]) + inward * kGain;
        out_details[std::size_t(Detail::BrowTilt)] = clamp_d(Detail::BrowTilt, tilt);
        break;
    }
    case FacePinId::LidL:
    case FacePinId::LidR: {
        // Dragging down closes the eyelid (+Blink), dragging inward squints.
        apply_paired_channel(Detail::Blink, Detail::BlinkDelta, start_details, int(side),
                             -dy_head_up * kGain, x_mirror, out_details, shown_primary);
        int squint_v = 0;
        apply_paired_channel(Detail::Squint, Detail::SquintDelta, start_details, int(side),
                             inward * kGain, x_mirror, out_details, squint_v);
        break;
    }
    case FacePinId::CheekL:
    case FacePinId::CheekR: {
        const Detail own = side == 1u ? Detail::CheekL : Detail::CheekR;
        const float next = float(start_details[std::size_t(own)]) + dy_head_up * kGain;
        const std::int8_t clamped = clamp_d(own, next);
        out_details[std::size_t(own)] = clamped;
        if (x_mirror)
            out_details[std::size_t(side == 1u ? Detail::CheekR : Detail::CheekL)] = clamped;
        const float sneer = float(start_details[std::size_t(Detail::Sneer)]) +
                            std::max(0.0f, inward) * kGain * 0.65f;
        out_details[std::size_t(Detail::Sneer)] = clamp_d(Detail::Sneer, sneer);
        shown_primary = int(clamped);
        break;
    }
    case FacePinId::Nose: {
        const float sneer = float(start_details[std::size_t(Detail::Sneer)]) + dy_head_up * kGain;
        out_details[std::size_t(Detail::Sneer)] = clamp_d(Detail::Sneer, sneer);
        shown_primary = int(out_details[std::size_t(Detail::Sneer)]);
        break;
    }
    case FacePinId::MouthCornerL:
    case FacePinId::MouthCornerR: {
        apply_paired_channel(Detail::Smile, Detail::SmileDelta, start_details, int(side),
                             dy_head_up * kGain, x_mirror, out_details, shown_primary);
        const float pucker =
            float(start_details[std::size_t(Detail::MouthPucker)]) + inward * kGain;
        out_details[std::size_t(Detail::MouthPucker)] = clamp_d(Detail::MouthPucker, pucker);
        break;
    }
    case FacePinId::UpperLip: {
        const float v = float(start_details[std::size_t(Detail::UpperLip)]) + dy_head_up * kGain;
        out_details[std::size_t(Detail::UpperLip)] = clamp_d(Detail::UpperLip, v);
        shown_primary = int(out_details[std::size_t(Detail::UpperLip)]);
        break;
    }
    case FacePinId::LowerLip: {
        // Dragging down depresses lower lip (+LowerLip); dragging up raises chin (-LowerLip).
        const float v = float(start_details[std::size_t(Detail::LowerLip)]) - dy_head_up * kGain;
        out_details[std::size_t(Detail::LowerLip)] = clamp_d(Detail::LowerLip, v);
        shown_primary = int(out_details[std::size_t(Detail::LowerLip)]);
        break;
    }
    case FacePinId::Jaw: {
        // Dragging down opens the jaw (+Jaw); dragging left/right slides JawSide.
        const float open = float(start_details[std::size_t(Detail::Jaw)]) - dy_head_up * kGain;
        const float slide =
            float(start_details[std::size_t(Detail::JawSide)]) + dx_head_left * kGain;
        out_details[std::size_t(Detail::Jaw)] = clamp_d(Detail::Jaw, open);
        out_details[std::size_t(Detail::JawSide)] = x_mirror ? 0 : clamp_d(Detail::JawSide, slide);
        shown_primary = int(out_details[std::size_t(Detail::Jaw)]);
        break;
    }
    case FacePinId::Tongue: {
        const float t = float(start_details[std::size_t(Detail::Tongue)]) - dy_head_up * kGain;
        out_details[std::size_t(Detail::Tongue)] = clamp_d(Detail::Tongue, t);
        shown_primary = int(out_details[std::size_t(Detail::Tongue)]);
        break;
    }
    default:
        return false;
    }

    if (readout && readout_cap > 0) {
        std::snprintf(readout, readout_cap, "%s \xC2\xB7 %+d%s", face_pin_label(pin), shown_primary,
                      unit_suffix);
    }
    return true;
}

bool reset_face_pin_channels(FacePinId pin, bool x_mirror,
                             std::array<std::int8_t, kDetailCount>& details) noexcept {
    const auto before = details;
    const int side = int(face_pin_side(pin));
    switch (pin) {
    case FacePinId::EyeAim:
        details[std::size_t(Detail::EyeYaw)] = 0;
        details[std::size_t(Detail::EyePitch)] = 0;
        break;
    case FacePinId::BrowL:
    case FacePinId::BrowR:
        reset_paired_channel(Detail::Brows, Detail::BrowsDelta, side, x_mirror, details);
        details[std::size_t(Detail::BrowTilt)] = 0;
        break;
    case FacePinId::LidL:
    case FacePinId::LidR:
        reset_paired_channel(Detail::Blink, Detail::BlinkDelta, side, x_mirror, details);
        reset_paired_channel(Detail::Squint, Detail::SquintDelta, side, x_mirror, details);
        break;
    case FacePinId::CheekL:
    case FacePinId::CheekR:
        details[std::size_t(side == 1 ? Detail::CheekL : Detail::CheekR)] = 0;
        if (x_mirror)
            details[std::size_t(side == 1 ? Detail::CheekR : Detail::CheekL)] = 0;
        break;
    case FacePinId::Nose:
        details[std::size_t(Detail::Sneer)] = 0;
        break;
    case FacePinId::MouthCornerL:
    case FacePinId::MouthCornerR:
        reset_paired_channel(Detail::Smile, Detail::SmileDelta, side, x_mirror, details);
        details[std::size_t(Detail::MouthPucker)] = 0;
        break;
    case FacePinId::UpperLip:
        details[std::size_t(Detail::UpperLip)] = 0;
        break;
    case FacePinId::LowerLip:
        details[std::size_t(Detail::LowerLip)] = 0;
        break;
    case FacePinId::Jaw:
        details[std::size_t(Detail::Jaw)] = 0;
        details[std::size_t(Detail::JawSide)] = 0;
        break;
    case FacePinId::Tongue:
        details[std::size_t(Detail::Tongue)] = 0;
        break;
    default:
        return false;
    }
    return details != before;
}

std::size_t pack_face_pin_action(const std::array<std::int8_t, kDetailCount>& before,
                                 const std::array<std::int8_t, kDetailCount>& after,
                                 int merge_mode, double out_pose[7]) noexcept {
    for (int i = 0; i < 7; ++i)
        out_pose[i] = 0.0;
    FacePinDelta changed[8]{};
    std::size_t count = 0;
    for (std::size_t d = 0; d < kDetailCount && count < 8; ++d) {
        if (before[d] != after[d]) {
            changed[count++] = {std::uint8_t(d), after[d]};
        }
    }
    if (count == 0)
        return 0;
    // Pack 2 (detail_id + 1: 1..40, value + 128: 0..255) pairs per exact uint32
    // inside out_pose[0..3]. Non-zero (detail_id + 1) distinguishes active slots
    // from empty 0 slots cleanly.
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t pair =
            std::uint32_t(changed[i].detail_id + 1u) |
            (std::uint32_t(std::uint8_t(int(changed[i].value) + kDetailBias)) << 8);
        const std::size_t slot = i / 2;
        const std::uint32_t cur = static_cast<std::uint32_t>(out_pose[slot]);
        const std::uint32_t next = (i % 2 == 0) ? (cur | pair) : (cur | (pair << 16));
        out_pose[slot] = double(next);
    }
    out_pose[4] = double(count);
    out_pose[5] = 0.0;
    out_pose[6] = double(std::clamp(merge_mode, 0, 2));
    return count;
}

bool unpack_face_pin_action(const double pose[7], std::vector<FacePinDelta>& out_deltas,
                            int& out_merge_mode) noexcept {
    out_deltas.clear();
    out_merge_mode = 0;
    for (int i = 0; i < 7; ++i)
        if (!std::isfinite(pose[i]) || pose[i] != std::floor(pose[i]))
            return false;
    if (pose[4] < 1.0 || pose[4] > 8.0 || pose[5] != 0.0 || pose[6] < 0.0 || pose[6] > 2.0)
        return false;
    const auto count = static_cast<std::size_t>(pose[4]);
    out_merge_mode = static_cast<int>(pose[6]);
    for (int s = 0; s < 4; ++s) {
        if (pose[s] < 0.0 || pose[s] >= 4294967296.0)
            return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto word = static_cast<std::uint32_t>(pose[i / 2]);
        const std::uint32_t pair = (i % 2 == 0) ? (word & 0xFFFFu) : ((word >> 16) & 0xFFFFu);
        const std::uint32_t raw_id = pair & 0xFFu;
        const std::uint32_t raw_val = (pair >> 8) & 0xFFu;
        if (raw_id == 0u || raw_id > kDetailCount)
            return false;
        const auto detail_id = static_cast<std::uint8_t>(raw_id - 1u);
        const int signed_val = int(raw_val) - kDetailBias;
        const DetailInfo& info = detail_info(Detail(detail_id));
        if (signed_val < info.min || signed_val > info.max)
            return false;
        out_deltas.push_back({detail_id, std::int8_t(signed_val)});
    }
    return !out_deltas.empty();
}

} // namespace dolly::rig
