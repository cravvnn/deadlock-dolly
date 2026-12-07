#include "dolly_rig_expressions.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace dolly::rig {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;

// ----- small vector helpers ------------------------------------------------------

struct V3 {
    float x = 0, y = 0, z = 0;
};
V3 v3(const float p[3]) noexcept { return {p[0], p[1], p[2]}; }
V3 operator+(V3 a, V3 b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, float s) noexcept { return {a.x * s, a.y * s, a.z * s}; }
float dot(V3 a, V3 b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
float length(V3 a) noexcept { return std::sqrt(dot(a, a)); }
bool finite3(V3 a) noexcept { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }
// Unit `a`, or false when it is too short to have a direction.
bool unit(V3 a, V3& out, float min_length = 1e-4f) noexcept {
    const float l = length(a);
    if (!(l > min_length) || !std::isfinite(l))
        return false;
    out = a * (1.0f / l);
    return true;
}
V3 rotate(const Quat& q, V3 v) noexcept {
    const float in[3] = {v.x, v.y, v.z};
    float out[3];
    quat_rotate(q, in, out);
    return {out[0], out[1], out[2]};
}
V3 position(const std::vector<BoneTransform>& model, int bone) noexcept {
    return v3(model[std::size_t(bone)].position);
}
Quat axis_quat(V3 axis, float degrees) noexcept {
    const float a[3] = {axis.x, axis.y, axis.z};
    return quat_axis_angle(a, degrees * kDegToRad);
}

// Left-compose `q` onto one bone's delta (the order pose_deltas uses).
void turn(std::vector<Quat>& deltas, int bone, const Quat& q) {
    if (bone < 0 || std::size_t(bone) >= deltas.size())
        return;
    deltas[std::size_t(bone)] = quat_normalize(quat_multiply(q, deltas[std::size_t(bone)]));
}
void turn_axis(std::vector<Quat>& deltas, int bone, V3 axis, float degrees) {
    if (degrees == 0.0f || !std::isfinite(degrees))
        return;
    turn(deltas, bone, axis_quat(axis, degrees));
}

// ----- names ------------------------------------------------------------------------

char lower(char c) noexcept { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; }

struct Tokens {
    static constexpr std::size_t kMax = 8;
    std::string_view items[kMax];
    std::string storage;
    std::size_t count = 0;
    bool has(std::string_view word) const noexcept {
        for (std::size_t i = 0; i < count; ++i)
            if (items[i] == word)
                return true;
        return false;
    }
};

// Lowercase underscore tokens; false for an empty name or too many tokens.
bool tokenize(std::string_view name, Tokens& out) {
    out.storage.assign(name.begin(), name.end());
    for (char& c : out.storage)
        c = lower(c);
    out.count = 0;
    std::size_t start = 0;
    const std::string_view text = out.storage;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i < text.size() && text[i] != '_' && text[i] != ' ' && text[i] != '.')
            continue;
        if (i > start) {
            if (out.count == Tokens::kMax)
                return false;
            out.items[out.count++] = text.substr(start, i - start);
        }
        start = i + 1;
    }
    return out.count > 0;
}

bool number(std::string_view text, int& out) noexcept {
    if (text.empty() || text.size() > 3)
        return false;
    int value = 0;
    for (char c : text) {
        if (c < '0' || c > '9')
            return false;
        value = value * 10 + (c - '0');
    }
    out = value;
    return true;
}

bool side_token(std::string_view token, Side& side) noexcept {
    if (token == "l" || token == "left") {
        side = Side::Left;
        return true;
    }
    if (token == "r" || token == "right") {
        side = Side::Right;
        return true;
    }
    return false;
}

// Side from any token of the name (Center when none).
Side name_side(const Tokens& t) noexcept {
    Side side = Side::Center;
    for (std::size_t i = 0; i < t.count; ++i)
        side_token(t.items[i], side);
    return side;
}

// Whether `bone` sits strictly below `ancestor`.
bool below(const Skeleton& skeleton, int bone, int ancestor) noexcept {
    if (bone < 0 || ancestor < 0)
        return false;
    int at = skeleton.parents[std::size_t(bone)];
    for (std::size_t steps = 0; at >= 0 && steps <= skeleton.size(); ++steps) {
        if (at == ancestor)
            return true;
        at = skeleton.parents[std::size_t(at)];
    }
    return false;
}

int first_child(const Skeleton& skeleton, int bone) noexcept {
    for (std::size_t i = 0; i < skeleton.size(); ++i)
        if (skeleton.parents[i] == bone)
            return int(i);
    return -1;
}

bool has_lid_below(const Skeleton& skeleton, int bone) {
    for (std::size_t i = 0; i < skeleton.size(); ++i) {
        if (!below(skeleton, int(i), bone))
            continue;
        Tokens t;
        if (tokenize(skeleton.names[i], t) && (t.has("lid") || t.has("eyelid")))
            return true;
    }
    return false;
}

// Where a face bone sits across its feature (brows, forehead, lips, ...).
enum Zone : std::uint8_t { kZoneMid = 0, kZoneInner = 1, kZoneOuter = 2 };

// The face part of a tokenized bone name (see face_part_name).
bool face_part_tokens(const Tokens& t, FacePart& part, std::uint8_t& zone) noexcept {
    const Side named = name_side(t);
    zone = t.has("inner") ? kZoneInner : t.has("outer") ? kZoneOuter : kZoneMid;
    // Eyelids: "lid_upper_mid_pivot_L", Mid-boss' "eyelid_0_L" (an upper lid).
    if (t.has("end"))
        return false;
    const bool eyelid = t.has("eyelid");
    if (t.has("lid") || eyelid) {
        if (named == Side::Center || t.has("corner") || t.has("main"))
            return false;
        if (t.has("upper"))
            part = FacePart::LidUpper;
        else if (t.has("lower"))
            part = FacePart::LidLower;
        else if (eyelid)
            part = FacePart::LidUpper;
        else
            return false;
        return true;
    }
    if (t.has("brow") || t.has("brows") || t.has("eyebrow")) {
        part = t.has("inner")   ? FacePart::BrowInner
               : t.has("outer") ? FacePart::BrowOuter
                                : FacePart::BrowMid;
        return true;
    }
    if (named != Side::Center &&
        (((t.has("lip") || t.has("mouth")) && t.has("corner")) || t.has("smile"))) {
        part = t.has("lower") ? FacePart::CornerLower : FacePart::CornerUpper;
        return true;
    }
    if (t.has("philtrum")) {
        part = FacePart::LipUpper;
        zone = t.has("corner") ? kZoneOuter : kZoneMid;
        return true;
    }
    if (t.has("lip") && (t.has("upper") || t.has("lower"))) {
        part = t.has("upper") ? FacePart::LipUpper : FacePart::LipLower;
        return true;
    }
    if (t.has("squint")) {
        part = FacePart::Squint;
        return true;
    }
    if (t.has("aboveeye")) {
        part = FacePart::AboveEye;
        return true;
    }
    if (t.has("forehead")) {
        part = FacePart::Forehead;
        return true;
    }
    // A nose: its corners, nostrils, bridge, tip and the nasolabial folds
    // (Rat King's bare "nose_0" snout is no expression bone).
    if (t.has("nostril") || t.has("nosebridge") || t.has("nasolabial") ||
        (t.has("nose") && (t.has("corner") || t.has("upper") || t.has("lower")))) {
        part = FacePart::Nose;
        zone = named == Side::Center ? kZoneMid : kZoneOuter;
        return true;
    }
    if (t.has("cheekbone") || (t.has("cheek") && t.has("lower") && named != Side::Center)) {
        part = FacePart::Cheekbone;
        return true;
    }
    if (named != Side::Center && t.has("cheek")) {
        part = FacePart::Cheek;
        return true;
    }
    if (t.has("chin") && t.count <= 3) {
        part = FacePart::Chin;
        return true;
    }
    return false;
}

std::string normalized_model(std::string_view path) {
    std::string text(path.begin(), path.end());
    for (char& c : text)
        c = c == '\\' ? '/' : lower(c);
    const std::size_t at = text.rfind("models/");
    if (at != std::string::npos)
        text.erase(0, at);
    if (text.rfind("models/dolly_stock/", 0) == 0)
        text.erase(7, 12);
    if (text.size() > 2 && text.compare(text.size() - 2, 2, "_c") == 0)
        text.resize(text.size() - 2);
    return text;
}

// Joint order inside one finger / wing chain.
void sort_chain(std::vector<std::pair<int, int>>& joints) {
    std::sort(joints.begin(), joints.end());
}

}  // namespace

bool finger_name(std::string_view name, Finger& finger, int& joint, Side& side,
                 bool* extra) noexcept {
    Tokens t;
    try {
        if (!tokenize(name, t))
            return false;
    } catch (...) {
        return false;
    }
    // "finger_<name>_<n>_<side>", the bare "<name>_<n>_<side>", or one body
    // prefix in front ("baba_finger_..."); the hand it hangs under decides
    // whose finger it is.
    std::size_t at = 0;
    if (t.items[0] == "finger")
        at = 1;
    else if (t.count == 5 && t.items[1] == "finger")
        at = 2;
    // finger name, joint number (or "meta"), side (in that order), nothing else.
    if (t.count != at + 3)
        return false;
    static constexpr std::string_view kNames[kFingerCount] = {"thumb", "index", "middle", "ring",
                                                              "pinky"};
    int which = -1;
    for (std::size_t i = 0; i < kFingerCount; ++i)
        if (t.items[at] == kNames[i] || (i == 4 && t.items[at] == "little"))
            which = int(i);
    const bool is_extra = t.items[at] == "extra";
    if (is_extra)
        which = int(Finger::Pinky);
    int n = 0;
    Side s = Side::Center;
    if (t.items[at + 1] == "meta")
        n = -1;
    else if (!number(t.items[at + 1], n))
        return false;
    if (which < 0 || !side_token(t.items[at + 2], s))
        return false;
    finger = Finger(which);
    joint = n;
    side = s;
    if (extra)
        *extra = is_extra;
    return true;
}

bool face_part_name(std::string_view name, FacePart& part) noexcept {
    Tokens t;
    try {
        if (!tokenize(name, t))
            return false;
    } catch (...) {
        return false;
    }
    std::uint8_t zone = 0;
    return face_part_tokens(t, part, zone);
}

FaceCalibration face_calibration(std::string_view model_path) noexcept {
    FaceCalibration c;
    if (model_path.empty())
        return c;
    std::string path;
    try {
        path = normalized_model(model_path);
    } catch (...) {
        return c;
    }
    // Eye limits, jaw range, and verified skin-weight flags per hero model
    // (audited against pak01_dir.vpk m_remappingTable + MDAT bone spheres).
    struct Entry {
        const char* model;
        float up, down, in, out, jaw;
        bool bone_jaw = true;
        bool bone_eyes = true;
        bool bone_tongue = true;
    };
    static constexpr float kKeep = -1.0f;
    static constexpr Entry kHeroes[] = {
        {"models/heroes_wip/lash/lash.vmdl", 10, 10, 15, 15, 20, false, false, true},
        {"models/heroes_wip/vampirebat/vampirebat.vmdl", 10, 14, 18, 18, 22, false, true, true},
        {"models/heroes_wip/necro/necro.vmdl", 10, 14, 18, 18, 22, false, true, true},
        {"models/heroes_wip/bookworm/bookworm.vmdl", 10, 14, 18, 18, 22, false, true, true},
        {"models/heroes_wip/nurse/nurse.vmdl", 10, 14, 18, 18, 22},
        {"models/heroes_wip/geist/geist.vmdl", 12, 14, 18, 18, kKeep},
        {"models/heroes_wip/fencer/fencer.vmdl", 14, 14, 18, 18, 22, false, true, true},
        {"models/heroes_wip/unicorn/unicorn.vmdl", 14, 14, 18, 18, 22, false, true, true},
        {"models/heroes_wip/drifter/drifter.vmdl", 14, 14, 18, 18, 22, false, true, true},
        {"models/heroes_wip/werewolf/werewolf.vmdl", 14, 14, 18, 18, 22},
        {"models/heroes_wip/werewolf/transform/werewolf_transform.vmdl", 12, 12, 16, 16, 28},
        {"models/heroes_wip/abrams/abrams.vmdl", 15, 15, 22, 22, 22},
        {"models/heroes_wip/mcginnis/mcginnis.vmdl", 15, 15, 22, 22, 22},
        {"models/heroes_wip/punkgoat/punkgoat.vmdl", 12, 14, 18, 18, 22},
        {"models/heroes_wip/frank/frank.vmdl", 12, 14, 18, 18, 22, false, true, true},
        {"models/heroes_wip/doorman_v2/doorman.vmdl", 12, 14, 18, 18, 22, false, true, true},
        {"models/heroes_wip/priest/priest.vmdl", 12, 14, 18, 18, 22, false, true, true},
        {"models/heroes_wip/artist/artist.vmdl", 12, 14, 18, 18, 22, false, true, true},
        {"models/heroes_wip/wraith/wraith.vmdl", 12, 14, 18, 18, 22, true, false, true},
        {"models/heroes_wip/wraith/wraith_gen_man.vmdl", 12, 14, 18, 18, 22, true, false, true},
        {"models/heroes_wip/deadpack/deadpack.vmdl", 12, 14, 18, 18, 22},
        {"models/heroes_wip/ivy/ivy.vmdl", kKeep, kKeep, kKeep, kKeep, 28},
        {"models/heroes_staging/tengu/tengu_v2/tengu.vmdl", kKeep, kKeep, kKeep, kKeep, 28},
        {"models/heroes_staging/viper/viper.vmdl", kKeep, kKeep, kKeep, kKeep, 24},
        {"models/heroes_wip/ratking/ratking.vmdl", kKeep, kKeep, kKeep, kKeep, 20},
        {"models/heroes_wip/familiar/familiar_wip.vmdl", kKeep, kKeep, kKeep, kKeep, 20, false,
         false, true},
        {"models/heroes_wip/familiar/familiar.vmdl", kKeep, kKeep, kKeep, kKeep, 20, false, false,
         true},
    };
    for (const Entry& e : kHeroes) {
        if (path != e.model)
            continue;
        const auto set = [](float& field, float value) {
            if (value >= 0.0f)
                field = value;
        };
        set(c.max_pitch_up, e.up);
        set(c.max_pitch_down, e.down);
        set(c.max_yaw_in, e.in);
        set(c.max_yaw_out, e.out);
        set(c.jaw_max_deg, e.jaw);
        c.bone_jaw = e.bone_jaw;
        c.bone_eyes = e.bone_eyes;
        c.bone_tongue = e.bone_tongue;
        break;
    }
    return c;
}

bool eye_name(std::string_view name, Side& side) noexcept {
    Tokens t;
    try {
        if (!tokenize(name, t))
            return false;
    } catch (...) {
        return false;
    }
    if (t.items[0] != "eye" && t.items[0] != "eyeball")
        return false;
    int n = 0;
    Side s = Side::Center;
    if (t.count == 2 && side_token(t.items[1], s)) {
        side = s;
        return true;
    }
    if (t.count == 3 && number(t.items[1], n) && side_token(t.items[2], s)) {
        side = s;
        return true;
    }
    return false;
}

int HandRig::inner_knuckle() const noexcept {
    for (Finger f : {Finger::Index, Finger::Middle, Finger::Ring})
        if (fingers[std::size_t(f)].count)
            return fingers[std::size_t(f)].bones[0];
    return -1;
}

int HandRig::outer_knuckle() const noexcept {
    for (Finger f : {Finger::Pinky, Finger::Ring, Finger::Middle})
        if (fingers[std::size_t(f)].count) {
            const int bone = fingers[std::size_t(f)].bones[0];
            return bone == inner_knuckle() ? -1 : bone;
        }
    return -1;
}

bool HandRig::usable() const noexcept {
    if (hand < 0 || inner_knuckle() < 0 || outer_knuckle() < 0)
        return false;
    int fingers_found = 0, joints = 0;
    for (Finger f : {Finger::Index, Finger::Middle, Finger::Ring, Finger::Pinky})
        if (fingers[std::size_t(f)].count) {
            ++fingers_found;
            joints += fingers[std::size_t(f)].count;
        }
    return fingers_found >= 2 && joints >= 3;
}

ExpressionRig build_expression_rig(const Skeleton& bind, const std::vector<BoneClass>& classes,
                                   const RigMap& map, std::string_view model_path,
                                   const std::vector<std::uint8_t>* bone_deforms) {
    ExpressionRig rig;
    rig.face.calibration = face_calibration(model_path);
    if (!valid_skeleton(bind) || classes.size() != bind.size())
        return rig;
    rig.bone_count = bind.size();
    const std::size_t count = bind.size();
    try {
        // Hands: the finger chains under each side's mapped hand.
        for (int s = 0; s < 2; ++s) {
            HandRig& hand = rig.hands[s];
            hand.hand = map.hand[s];
            if (hand.hand < 0)
                continue;
            const Side want = s == 0 ? Side::Left : Side::Right;
            // [kFingerCount]: a three-finger hand's "extra" finger.
            std::vector<std::pair<int, int>> joints[kFingerCount + 1];
            for (std::size_t i = 0; i < count; ++i) {
                Finger finger{};
                int joint = 0;
                Side side{};
                bool extra = false;
                if (!finger_name(bind.names[i], finger, joint, side, &extra) || side != want ||
                    classes[i].helper || !below(bind, int(i), hand.hand))
                    continue;
                joints[extra ? kFingerCount : std::size_t(finger)].emplace_back(joint, int(i));
            }
            // The extra finger takes the free outer slot (pinky, else ring).
            for (Finger slot : {Finger::Pinky, Finger::Ring})
                if (!joints[kFingerCount].empty() && joints[std::size_t(slot)].empty())
                    joints[std::size_t(slot)].swap(joints[kFingerCount]);
            for (std::size_t f = 0; f < kFingerCount; ++f) {
                sort_chain(joints[f]);
                // The "_meta" bone (joint -1) stands in only for a finger
                // without numbered joints (Vindicta's index).
                if (joints[f].size() > 1 && joints[f].front().first < 0)
                    joints[f].erase(joints[f].begin());
                FingerChain& chain = hand.fingers[f];
                for (const auto& j : joints[f]) {
                    if (chain.count == int(kMaxFingerJoints))
                        break;
                    // Each joint must hang under the previous one.
                    if (chain.count && !below(bind, j.second, chain.bones[chain.count - 1]))
                        break;
                    chain.bones[chain.count++] = j.second;
                }
            }
            if (hand.usable())
                rig.features |= s == 0 ? kFeatureHandL : kFeatureHandR;
        }

        // Face: everything under the mapped head.
        FaceRig& face = rig.face;
        face.head = map.head;
        const bool have_deforms = bone_deforms && bone_deforms->size() == count;
        const auto bone_skins = [&](int bone) -> bool {
            return !have_deforms || (bone >= 0 && std::size_t(bone) < count &&
                                     (*bone_deforms)[std::size_t(bone)] != 0);
        };
        const auto is_mouth_prop_tokens = [](const Tokens& t) -> bool {
            if (t.count == 0 || t.has("end"))
                return false;
            const std::string_view first = t.items[0];
            if (first != "cig" && first != "cigar" && first != "cigarette" &&
                first != "toothpick" && first != "pipe")
                return false;
            int n = 0;
            return t.count == 1 || (t.count == 2 && number(t.items[1], n));
        };
        if (face.head >= 0) {
            std::vector<int> eyes[2];
            std::vector<std::pair<int, int>> tongue;
            std::vector<int> mouth_prop_bones;
            for (std::size_t i = 0; i < count; ++i) {
                const int bone = int(i);
                if (!below(bind, bone, face.head))
                    continue;
                Side side{};
                if (eye_name(bind.names[i], side)) {
                    if (face.calibration.bone_eyes && bone_skins(bone))
                        eyes[side == Side::Left ? 0 : 1].push_back(bone);
                    continue;
                }
                Tokens t;
                if (!tokenize(bind.names[i], t))
                    continue;
                int n = 0;
                if ((t.count == 1 && (t.items[0] == "jaw" || t.items[0] == "jawbone")) ||
                    (t.count == 2 && t.items[0] == "jaw" && number(t.items[1], n))) {
                    if (face.jaw < 0 && face.calibration.bone_jaw && bone_skins(bone))
                        face.jaw = bone;
                    continue;
                }
                // The tongue: "tongue_<n>" (its "tongue_end" tip excluded).
                if (t.count == 2 && t.items[0] == "tongue" && number(t.items[1], n)) {
                    if (face.calibration.bone_tongue && bone_skins(bone))
                        tongue.emplace_back(n, bone);
                    continue;
                }
                if (is_mouth_prop_tokens(t) && bone_skins(bone)) {
                    mouth_prop_bones.push_back(bone);
                    continue;
                }
                FaceBone fb;
                fb.bone = bone;
                if (face_part_tokens(t, fb.part, fb.zone))
                    face.bones.push_back(fb);
            }
            // tongue_0, tongue_1, ... each under the one before.
            sort_chain(tongue);
            for (std::size_t j = 0; j < tongue.size() && face.tongue.size() < kMaxTongueJoints; ++j) {
                if (tongue[j].first != int(j))
                    break;
                if (!face.tongue.empty() &&
                    bind.parents[std::size_t(tongue[j].second)] != face.tongue.back())
                    break;
                face.tongue.push_back(tongue[j].second);
            }
            if (!face.tongue.empty())
                face.tongue_end = first_child(bind, face.tongue.back());
            // The eyeball: the candidate without eyelids under it (Abrams'
            // "eye_0_L" carries his lids; "eye_L" is the ball).
            for (int s = 0; s < 2; ++s) {
                int pick = -1;
                for (int bone : eyes[s])
                    if (pick < 0 || (has_lid_below(bind, pick) && !has_lid_below(bind, bone)))
                        pick = bone;
                face.eyes[s] = pick;
            }
            // Eyelids: the pivots when a side has them (the lid bone then
            // marks the edge), else the lid bones themselves.
            std::vector<FaceBone> kept;
            for (const FaceBone& fb : face.bones) {
                if (fb.part != FacePart::LidUpper && fb.part != FacePart::LidLower) {
                    kept.push_back(fb);
                    continue;
                }
                Tokens t;
                tokenize(bind.names[std::size_t(fb.bone)], t);
                const Side side = name_side(t);
                bool pivots = false;
                for (const FaceBone& other : face.bones) {
                    Tokens o;
                    tokenize(bind.names[std::size_t(other.bone)], o);
                    if ((other.part == FacePart::LidUpper || other.part == FacePart::LidLower) &&
                        name_side(o) == side && o.has("pivot"))
                        pivots = true;
                }
                if (pivots && !t.has("pivot"))
                    continue;
                FaceBone lid = fb;
                lid.tip = first_child(bind, fb.bone);
                kept.push_back(lid);
            }
            face.bones.swap(kept);
            // Mouth props (cig, cig_0, toothpick_0) parented under head (not jaw):
            // compute each prop's vertical share between upper and lower lip so it
            // moves naturally with the jaw instead of freezing on the upper lip.
            if (!mouth_prop_bones.empty()) {
                std::vector<BoneTransform> bind_pose;
                const bool solved = solve_model(bind, {}, bind_pose);
                float upper_z = 0.0f, lower_z = 0.0f;
                int upper_n = 0, lower_n = 0;
                if (solved) {
                    for (const FaceBone& fb : face.bones) {
                        if (fb.part == FacePart::LipUpper && fb.zone == 0) {
                            upper_z += bind_pose[std::size_t(fb.bone)].position[2];
                            ++upper_n;
                        } else if (fb.part == FacePart::LipLower && fb.zone == 0) {
                            lower_z += bind_pose[std::size_t(fb.bone)].position[2];
                            ++lower_n;
                        }
                    }
                    if (!upper_n || !lower_n) {
                        upper_z = lower_z = 0.0f;
                        upper_n = lower_n = 0;
                        for (const FaceBone& fb : face.bones) {
                            if (fb.part == FacePart::LipUpper) {
                                upper_z += bind_pose[std::size_t(fb.bone)].position[2];
                                ++upper_n;
                            } else if (fb.part == FacePart::LipLower) {
                                lower_z += bind_pose[std::size_t(fb.bone)].position[2];
                                ++lower_n;
                            }
                        }
                    }
                }
                for (int bone : mouth_prop_bones) {
                    if (face.jaw >= 0 && below(bind, bone, face.jaw))
                        continue;
                    float share = 0.5f;
                    if (solved && upper_n > 0 && lower_n > 0) {
                        const float zu = upper_z / float(upper_n);
                        const float zl = lower_z / float(lower_n);
                        const float gap = zu - zl;
                        if (gap > 1e-3f) {
                            const float zp = bind_pose[std::size_t(bone)].position[2];
                            share = std::clamp((zu - zp) / gap, 0.0f, 1.0f);
                        }
                    }
                    face.mouth_props.push_back(MouthProp{bone, share});
                }
            }
            bool lid = false, corners[2]{}, brow = false, lips = false, nose = false,
                 squint = false;
            for (const FaceBone& fb : face.bones) {
                Tokens t;
                tokenize(bind.names[std::size_t(fb.bone)], t);
                const Side side = name_side(t);
                if (fb.part == FacePart::LidUpper)
                    lid = true;
                if (fb.part == FacePart::LipUpper || fb.part == FacePart::LipLower)
                    lips = true;
                if (fb.part == FacePart::Nose)
                    nose = true;
                if (fb.part == FacePart::Squint || fb.part == FacePart::LidUpper ||
                    fb.part == FacePart::LidLower)
                    squint = true;
                if (fb.part == FacePart::CornerUpper || fb.part == FacePart::CornerLower)
                    corners[side == Side::Right ? 1 : 0] = true;
                if (fb.part == FacePart::BrowInner || fb.part == FacePart::BrowMid ||
                    fb.part == FacePart::BrowOuter)
                    brow = true;
            }
            if (face.eyes[0] >= 0 && face.eyes[1] >= 0)
                rig.features |= kFeatureEyes;
            if (lid)
                rig.features |= kFeatureBlink;
            if (corners[0] && corners[1])
                rig.features |= kFeatureSmile;
            if (brow)
                rig.features |= kFeatureBrows;
            if (face.jaw >= 0)
                rig.features |= kFeatureJaw | kFeatureJawSide;
            if (lips)
                rig.features |= kFeatureLips;
            if (nose)
                rig.features |= kFeatureNose;
            if (!face.tongue.empty())
                rig.features |= kFeatureTongue;
            if (squint)
                rig.features |= kFeatureSquint;
        }

        // Krill: Mo & Krill's rider body ("rider_head", "rider_neck_0", ...).
        {
            KrillRig& krill = rig.krill;
            std::vector<std::pair<int, int>> neck, spine;
            for (std::size_t i = 0; i < count; ++i) {
                const std::string& name = bind.names[i];
                if (name.size() < 6)
                    continue;
                std::string prefix = name.substr(0, 6);
                for (char& c : prefix)
                    c = lower(c);
                if (prefix != "rider_" || classes[i].helper)
                    continue;
                const BoneClass& c = classes[i];
                if (c.role == Role::Head && krill.head < 0)
                    krill.head = int(i);
                else if (c.role == Role::Neck)
                    neck.emplace_back(c.chain, int(i));
                else if (c.role == Role::Spine)
                    spine.emplace_back(c.chain, int(i));
                else if (c.role == Role::ArmUpper && c.side != Side::Center)
                    krill.arm_upper[c.side == Side::Left ? 0 : 1] = int(i);
            }
            sort_chain(neck);
            sort_chain(spine);
            for (const auto& n : neck)
                krill.neck.push_back(n.second);
            for (const auto& n : spine)
                krill.spine.push_back(n.second);
            if (krill.head >= 0)
                rig.features |= kFeatureKrill;
        }

        // Wings: "wing_<n>_<L|R>" chains (Ivy).
        {
            std::vector<std::pair<int, int>> joints[2];
            for (std::size_t i = 0; i < count; ++i) {
                Tokens t;
                if (!tokenize(bind.names[i], t) || t.count != 3 || t.items[0] != "wing")
                    continue;
                int n = 0;
                Side side{};
                if (!number(t.items[1], n) || !side_token(t.items[2], side))
                    continue;
                joints[side == Side::Left ? 0 : 1].emplace_back(n, int(i));
            }
            for (int s = 0; s < 2; ++s) {
                sort_chain(joints[s]);
                for (const auto& j : joints[s]) {
                    if (rig.wings.count[s] == int(kMaxWingJoints))
                        break;
                    if (rig.wings.count[s] &&
                        !below(bind, j.second, rig.wings.bones[s][rig.wings.count[s] - 1]))
                        break;
                    rig.wings.bones[s][rig.wings.count[s]++] = j.second;
                }
            }
            // The tip and the membrane ribs: a joint's other non-helper
            // children beside the next joint fan with that joint.
            std::vector<BoneTransform> model;
            const bool solved = solve_model(bind, {}, model);
            for (int s = 0; s < 2 && solved; ++s) {
                WingRig& w = rig.wings;
                const int n = w.count[s];
                if (n == 0)
                    continue;
                w.tip[s] = first_child(bind, w.bones[s][n - 1]);
                for (int j = 0; j + 1 < n; ++j) {
                    const int next = w.bones[s][j + 1];
                    V3 span;
                    const int next_tip = j + 2 < n ? w.bones[s][j + 2] : w.tip[s];
                    if (next_tip < 0 ||
                        !unit(position(model, next_tip) - position(model, next), span, 1e-3f))
                        continue;
                    for (std::size_t i = 0; i < count; ++i) {
                        const int bone = int(i);
                        if (bind.parents[i] != w.bones[s][j] || bone == next || classes[i].helper ||
                            w.rib_count[s] == int(kMaxWingRibs))
                            continue;
                        const int child = first_child(bind, bone);
                        V3 rib;
                        if (child < 0 ||
                            !unit(position(model, child) - position(model, bone), rib, 1e-3f))
                            continue;
                        const int r = w.rib_count[s]++;
                        w.ribs[s][r] = bone;
                        w.rib_joint[s][r] = j + 1;
                        w.rib_share[s][r] = std::clamp(dot(rib, span), 0.2f, 1.0f);
                    }
                }
            }
            if (rig.wings.count[0] && rig.wings.count[1])
                rig.features |= kFeatureWings;
        }

        // Tail: "tail_0..N" in parent order (Calico's cat form: "cat_tail_N";
        // a pet's, a cloak's or a minion's prefixed tail is not the hero's).
        for (std::string_view prefix : {std::string_view(), std::string_view("cat")}) {
            std::vector<std::pair<int, int>> joints;
            for (std::size_t i = 0; i < count; ++i) {
                Tokens t;
                if (!tokenize(bind.names[i], t))
                    continue;
                const std::size_t at = prefix.empty() ? 0 : 1;
                if (t.count != at + 2 || (at && t.items[0] != prefix) || t.items[at] != "tail")
                    continue;
                int n = 0;
                if (number(t.items[at + 1], n))
                    joints.emplace_back(n, int(i));
            }
            sort_chain(joints);
            std::vector<int> chain;
            for (std::size_t j = 0; j < joints.size() && chain.size() < kMaxTailJoints; ++j) {
                if (joints[j].first != int(j))
                    break;
                if (!chain.empty() && bind.parents[std::size_t(joints[j].second)] != chain.back())
                    break;
                chain.push_back(joints[j].second);
            }
            if (chain.size() >= 2) {
                rig.tail = std::move(chain);
                rig.features |= kFeatureTail;
                break;
            }
        }
    } catch (...) {
        ExpressionRig empty;
        empty.bone_count = bind.size();
        return empty;
    }
    return rig;
}

std::uint32_t detail_mask(std::uint32_t features) noexcept {
    std::uint32_t mask = 0;
    const auto set = [&mask](Detail d) { mask |= 1u << std::uint32_t(d); };
    for (int s = 0; s < 2; ++s)
        if (features & (s == 0 ? kFeatureHandL : kFeatureHandR))
            for (int which = 0; which < 4; ++which)
                set(hand_detail(s, which));
    if (features & kFeatureEyes)
        for (Detail d : {Detail::LookAt, Detail::HeadFollow, Detail::EyeYaw, Detail::EyePitch})
            set(d);
    if (features & kFeatureBlink)
        set(Detail::Blink);
    if (features & kFeatureSmile)
        set(Detail::Smile);
    if (features & kFeatureBrows)
        set(Detail::Brows);
    if (features & kFeatureJaw)
        set(Detail::Jaw);
    if (features & kFeatureKrill)
        for (Detail d : {Detail::KrillYaw, Detail::KrillPitch, Detail::KrillArms, Detail::KrillBend})
            set(d);
    if (features & kFeatureWings)
        for (Detail d : {Detail::WingFlap, Detail::WingFold})
            set(d);
    if (features & kFeatureTail)
        for (Detail d : {Detail::TailCurl, Detail::TailSway})
            set(d);
    if (has_face_presets(features)) {
        set(Detail::FacePreset);
        set(Detail::ExprStrength);
    }
    if (features & kFeatureSquint)
        set(Detail::Squint);
    if (features & kFeatureNose)
        set(Detail::Sneer);
    if (features & kFeatureLips)
        set(Detail::MouthPucker);
    if (features & kFeatureBrows)
        set(Detail::BrowTilt);
    if (features & kFeatureJawSide)
        set(Detail::JawSide);
    if (features & kFeatureTongue)
        set(Detail::Tongue);
    return mask;
}

bool face_preset_supported(FacePreset preset, std::uint32_t features) noexcept {
    switch (preset) {
    case FacePreset::None:
        return true;
    case FacePreset::Wink:
        return (features & kFeatureBlink) != 0;
    case FacePreset::Smirk:
        return (features & kFeatureSmile) != 0;
    case FacePreset::Happy:
    case FacePreset::Sad:
    case FacePreset::Focused:
        return (features & (kFeatureBrows | kFeatureSmile | kFeatureBlink)) != 0;
    case FacePreset::Angry:
        return (features & (kFeatureBrows | kFeatureSmile | kFeatureBlink | kFeatureNose)) != 0;
    case FacePreset::Surprised:
    case FacePreset::Shout:
        return (features & (kFeatureBrows | kFeatureBlink | kFeatureLips)) != 0;
    default:
        return false;
    }
}

bool has_face_presets(std::uint32_t features) noexcept {
    for (int id = 1; id < int(FacePreset::Count); ++id)
        if (face_preset_supported(FacePreset(id), features))
            return true;
    return false;
}

// ----- expression channels ------------------------------------------------------------

namespace {

// One preset's channels at full Strength, grounded in the facial action
// units each expression reads by.
FaceChannels preset_recipe(FacePreset preset) noexcept {
    FaceChannels c;
    const auto both = [](float (&v)[2], float a) { v[0] = v[1] = a; };
    switch (preset) {
    case FacePreset::Happy:  // AU6 + AU12: a smile that reaches the eyes
        both(c.smile, 0.8f);
        both(c.cheek, 0.5f);
        both(c.squint, 0.3f);
        both(c.brows, 0.1f);
        c.upper_lip = 0.1f;
        c.jaw = 0.08f;
        break;
    case FacePreset::Angry:  // AU4 + AU7 + AU9 + AU23/24: furrow, glare, press
        both(c.brows, -0.8f);
        c.tilt = -0.5f;
        both(c.squint, 0.45f);
        c.sneer = 0.5f;
        c.press = 0.6f;
        both(c.smile, -0.25f);
        c.chin = 0.2f;
        break;
    case FacePreset::Sad:  // AU1 + AU4 + AU15 + AU17: inner brows up, frown, pout
        c.tilt = 0.8f;
        both(c.brows, 0.05f);
        both(c.smile, -0.6f);
        c.chin = 0.5f;
        c.lower_lip = -0.25f;
        both(c.blink, 0.15f);
        both(c.squint, 0.05f);
        break;
    case FacePreset::Surprised:  // AU1 + AU2 + AU5 + AU26: brows high, eyes wide, jaw drop
        both(c.blink, -0.6f);
        both(c.brows, 0.9f);
        c.tilt = 0.1f;
        c.forehead = 0.8f;
        c.jaw = 0.45f;
        c.pucker = 0.3f;
        break;
    case FacePreset::Smirk:  // one-sided AU12 (left), a slight press on the right
        c.smile[0] = 0.75f;
        c.smile[1] = -0.1f;
        c.cheek[0] = 0.4f;
        c.squint[0] = 0.15f;
        c.brows[0] = 0.1f;
        c.press = 0.15f;
        break;
    case FacePreset::Focused:  // mild AU4 + AU7: a light furrow, narrowed lids
        both(c.brows, -0.35f);
        c.tilt = -0.15f;
        both(c.squint, 0.35f);
        both(c.blink, 0.2f);
        c.press = 0.25f;
        break;
    case FacePreset::Shout:  // AU4 + AU10 + AU20 + AU27: brows down, mouth stretched wide open
        both(c.brows, -0.6f);
        c.tilt = -0.3f;
        both(c.squint, 0.3f);
        c.jaw = 0.75f;
        c.upper_lip = 0.6f;
        c.lower_lip = 0.6f;
        c.pucker = -0.5f;
        c.sneer = 0.4f;
        break;
    case FacePreset::Wink:  // left AU46 with the cheek and corner of that side
        c.blink[0] = 1.0f;
        c.squint[0] = 0.2f;
        c.cheek[0] = 0.5f;
        c.smile[0] = 0.35f;
        c.smile[1] = 0.1f;
        c.brows[0] = -0.2f;
        break;
    default:
        break;
    }
    return c;
}

}  // namespace

bool FaceChannels::any_translation() const noexcept {
    for (int s = 0; s < 2; ++s)
        if (squint[s] != 0.0f || smile[s] != 0.0f || cheek[s] != 0.0f || brows[s] != 0.0f ||
            blink[s] < 0.0f)
            return true;
    return tilt != 0.0f || sneer != 0.0f || pucker != 0.0f || upper_lip != 0.0f ||
           lower_lip != 0.0f || press != 0.0f || chin != 0.0f || forehead != 0.0f ||
           tongue != 0.0f;
}

bool FaceChannels::any_rotation() const noexcept {
    for (int s = 0; s < 2; ++s)
        if (blink[s] != 0.0f || squint[s] != 0.0f)
            return true;
    return jaw != 0.0f || jaw_side != 0.0f || tongue != 0.0f;
}

FaceChannels face_channels(const Pose& pose) noexcept {
    const auto amount = [&pose](Detail d) { return float(pose.detail(d)) / 100.0f; };
    const int id = std::clamp(pose.detail(Detail::FacePreset), 0, int(FacePreset::Count) - 1);
    const float strength = std::clamp(amount(Detail::ExprStrength), 0.0f, 1.0f);
    FaceChannels c;
    if (id != 0 && strength > 0.0f) {
        const FaceChannels r = preset_recipe(FacePreset(id));
        for (int s = 0; s < 2; ++s) {
            c.blink[s] = r.blink[s] * strength;
            c.squint[s] = r.squint[s] * strength;
            c.smile[s] = r.smile[s] * strength;
            c.cheek[s] = r.cheek[s] * strength;
            c.brows[s] = r.brows[s] * strength;
        }
        c.tilt = r.tilt * strength;
        c.sneer = r.sneer * strength;
        c.pucker = r.pucker * strength;
        c.upper_lip = r.upper_lip * strength;
        c.lower_lip = r.lower_lip * strength;
        c.press = r.press * strength;
        c.chin = r.chin * strength;
        c.forehead = r.forehead * strength;
        c.jaw = r.jaw * strength;
    }
    // The manual sliders add on top of the preset.
    const float blink = amount(Detail::Blink), squint = amount(Detail::Squint),
                smile = amount(Detail::Smile), brows = amount(Detail::Brows);
    // FaceLR: per-side asymmetry (left minus right halves) and the sided
    // cheeks, so a captured wink or half smirk reconstructs exactly.
    const float side[2] = {1.0f, -1.0f};
    const float blink_d = amount(Detail::BlinkDelta), squint_d = amount(Detail::SquintDelta),
                smile_d = amount(Detail::SmileDelta), brows_d = amount(Detail::BrowsDelta);
    const float cheek[2] = {amount(Detail::CheekL), amount(Detail::CheekR)};
    for (int s = 0; s < 2; ++s) {
        c.blink[s] = std::clamp(c.blink[s] + blink + side[s] * blink_d, -1.0f, 1.0f);
        c.squint[s] = std::clamp(c.squint[s] + squint + side[s] * squint_d, -1.0f, 1.0f);
        c.smile[s] = std::clamp(c.smile[s] + smile + side[s] * smile_d, -1.0f, 1.0f);
        c.cheek[s] = std::clamp(c.cheek[s] + cheek[s], 0.0f, 1.0f);
        c.brows[s] = std::clamp(c.brows[s] + brows + side[s] * brows_d, -1.0f, 1.0f);
    }
    const float upper = amount(Detail::UpperLip), lower = amount(Detail::LowerLip);
    if (upper > 0.0f)
        c.upper_lip += upper;
    else
        c.press -= upper;
    if (lower > 0.0f)
        c.lower_lip += lower;
    else
        c.chin -= lower;
    c.tilt = std::clamp(c.tilt + amount(Detail::BrowTilt), -1.0f, 1.0f);
    c.sneer = std::clamp(c.sneer + amount(Detail::Sneer), 0.0f, 1.0f);
    c.pucker = std::clamp(c.pucker + amount(Detail::MouthPucker), -1.0f, 1.0f);
    c.upper_lip = std::clamp(c.upper_lip, -1.0f, 1.0f);
    c.lower_lip = std::clamp(c.lower_lip, -1.0f, 1.0f);
    c.press = std::clamp(c.press, 0.0f, 1.0f);
    c.chin = std::clamp(c.chin, 0.0f, 1.0f);
    c.forehead = std::clamp(c.forehead, 0.0f, 1.0f);
    c.jaw = std::clamp(c.jaw + amount(Detail::Jaw), 0.0f, 1.0f);
    c.jaw_side = std::clamp(amount(Detail::JawSide), -1.0f, 1.0f);
    c.tongue = std::clamp(amount(Detail::Tongue), 0.0f, 1.0f);
    return c;
}

FaceLive face_live(const Pose& pose, const ExpressionRig& rig) noexcept {
    FaceLive live;
    const std::uint32_t f = rig.features;
    live.eyes = (f & kFeatureEyes) &&
                (pose.looking() || pose.detail(Detail::EyeYaw) != 0 ||
                 pose.detail(Detail::EyePitch) != 0);
    const FaceChannels c = face_channels(pose);
    bool lids = false, smile = false, cheek = false, brows = false, squint = false;
    for (int s = 0; s < 2; ++s) {
        lids |= c.blink[s] != 0.0f || c.squint[s] != 0.0f;
        smile |= (f & kFeatureSmile) && c.smile[s] != 0.0f;
        cheek |= c.cheek[s] != 0.0f || ((f & kFeatureSmile) && c.smile[s] > 0.0f) ||
                 c.squint[s] > 0.0f;
        brows |= (f & kFeatureBrows) && c.brows[s] != 0.0f;
        squint |= c.squint[s] != 0.0f || c.blink[s] < 0.0f;
    }
    // The eyelids also follow the eyes' pitch.
    lids = ((f & (kFeatureBlink | kFeatureSquint)) != 0) &&
           (lids || (live.eyes && (f & kFeatureEyes) && (f & kFeatureBlink)));
    const bool tilt = (f & kFeatureBrows) && c.tilt != 0.0f;
    const bool mouth = c.pucker != 0.0f || c.upper_lip != 0.0f || c.lower_lip != 0.0f ||
                       c.press != 0.0f || c.sneer != 0.0f;
    auto& p = live.parts;
    p[std::size_t(FacePart::LidUpper)] = p[std::size_t(FacePart::LidLower)] = lids;
    p[std::size_t(FacePart::BrowInner)] = p[std::size_t(FacePart::BrowMid)] =
        p[std::size_t(FacePart::BrowOuter)] = brows || tilt;
    p[std::size_t(FacePart::CornerUpper)] = p[std::size_t(FacePart::CornerLower)] =
        smile || mouth;
    p[std::size_t(FacePart::Cheek)] = cheek;
    p[std::size_t(FacePart::LipUpper)] = p[std::size_t(FacePart::LipLower)] =
        smile || mouth || c.chin != 0.0f;
    p[std::size_t(FacePart::Squint)] = squint;
    p[std::size_t(FacePart::AboveEye)] = squint || brows || tilt || c.blink[0] < 0.0f ||
                                         c.blink[1] < 0.0f;
    p[std::size_t(FacePart::Forehead)] = c.forehead != 0.0f || brows || tilt;
    p[std::size_t(FacePart::Nose)] = c.sneer != 0.0f;
    p[std::size_t(FacePart::Cheekbone)] = cheek;
    p[std::size_t(FacePart::Chin)] = c.chin != 0.0f || c.pucker > 0.0f;
    live.jaw = ((f & kFeatureJaw) && c.jaw != 0.0f && !rig.morph_jaw) ||
               ((f & kFeatureJawSide) && c.jaw_side != 0.0f);
    live.tongue = (f & kFeatureTongue) && c.tongue != 0.0f;
    return live;
}

// ----- kernels ----------------------------------------------------------------------

bool look_target(const BoneTransform& root, const double world[3], LookTarget& out) noexcept {
    if (!world || !std::isfinite(world[0]) || !std::isfinite(world[1]) || !std::isfinite(world[2]))
        return false;
    const Quat r = quat_normalize(root.rotation);
    if (!(root.scale > 1e-4f) || !std::isfinite(root.scale) || !std::isfinite(r.w))
        return false;
    const V3 d{float(world[0] - double(root.position[0])), float(world[1] - double(root.position[1])),
               float(world[2] - double(root.position[2]))};
    const V3 local = rotate(quat_conjugate(r), d) * (1.0f / root.scale);
    if (!finite3(local))
        return false;
    out.valid = true;
    out.position[0] = local.x;
    out.position[1] = local.y;
    out.position[2] = local.z;
    return true;
}

bool palm_normal(const std::vector<BoneTransform>& model, const HandRig& hand, int side,
                 float out[3]) noexcept {
    // The innermost and outermost knuckles: index (else middle) and pinky
    // (else ring, else middle); Ivy's and Vyper's third finger sits in the
    // pinky slot, troopers carry no index.
    const int index = hand.inner_knuckle();
    const int outer = hand.outer_knuckle();
    const auto in = [&](int bone) { return bone >= 0 && std::size_t(bone) < model.size(); };
    if (!in(hand.hand) || !in(index) || !in(outer) || outer == index)
        return false;
    for (const FingerChain& chain : hand.fingers)
        for (int j = 0; j < chain.count; ++j)
            if (!in(chain.bones[j]))
                return false;
    const V3 h = position(model, hand.hand);
    const V3 n = cross(position(model, index) - h, position(model, outer) - h);
    // The palm of a right hand faces index x pinky; a left hand mirrors it.
    V3 palm;
    if (!unit(side == 0 ? n * -1.0f : n, palm, 1e-6f))
        return false;
    // Every hero's bind hand rests a little flexed toward its palm. When the
    // fingers clearly bend the other way (a mirrored or claw rig), trust them.
    float vote = 0.0f;
    int voters = 0;
    for (Finger f : {Finger::Index, Finger::Middle, Finger::Ring, Finger::Pinky}) {
        const FingerChain& chain = hand.fingers[std::size_t(f)];
        if (chain.count < 3)
            continue;
        V3 a, b;
        if (!unit(position(model, chain.bones[1]) - position(model, chain.bones[0]), a, 1e-4f) ||
            !unit(position(model, chain.bones[2]) - position(model, chain.bones[1]), b, 1e-4f))
            continue;
        vote += dot(b - a * dot(b, a), palm);
        ++voters;
    }
    if (voters >= 2 && vote / float(voters) < -0.05f)
        palm = palm * -1.0f;
    out[0] = palm.x;
    out[1] = palm.y;
    out[2] = palm.z;
    return true;
}

bool head_frame(const std::vector<BoneTransform>& model, const Skeleton& skeleton,
                const FaceRig& face, float forward[3], float up[3], const Quat* carry) noexcept {
    if (face.head < 0 || std::size_t(face.head) >= model.size() ||
        model.size() != skeleton.size() || skeleton.parents.size() != model.size())
        return false;
    const V3 head = position(model, face.head);
    // The model axes in the head's posed frame when the pose carries one (a
    // clip pitching the body).
    const Quat frame = carry ? quat_normalize(*carry) : Quat{};
    const V3 carried_up = rotate(frame, {0, 0, 1});
    const V3 carried_fwd = rotate(frame, {1, 0, 0});
    // Up along the neck only while the neck stands up: a forward-leaning or
    // quadruped neck (neck -> head mostly forward) keeps the carried up.
    V3 u = carried_up;
    const int parent = skeleton.parents[std::size_t(face.head)];
    if (parent >= 0 && std::size_t(parent) < model.size()) {
        V3 candidate;
        if (unit(head - position(model, parent), candidate, 1e-3f) &&
            dot(candidate, carried_up) >= 0.7f)
            u = candidate;
    }
    const bool eyes = face.eyes[0] >= 0 && face.eyes[1] >= 0 &&
                      std::size_t(face.eyes[0]) < model.size() &&
                      std::size_t(face.eyes[1]) < model.size();
    if (eyes) {
        // Square to the line between the eyes, facing the way they sit.
        const V3 eye_l = position(model, face.eyes[0]), eye_r = position(model, face.eyes[1]);
        V3 left, toward = carried_fwd, aim, uu, ff;
        if (unit(eye_l - eye_r, left, 1e-4f)) {
            if (unit((eye_l + eye_r) * 0.5f - head, aim, 1e-4f) && dot(aim, carried_fwd) > 0.2f)
                toward = aim;
            if (unit(u - left * dot(u, left), uu, 1e-4f) && unit(cross(left, uu), ff, 1e-4f)) {
                if (dot(ff, toward) < 0.0f)
                    ff = ff * -1.0f;  // eyes named the other way round
                if (dot(uu, carried_up) < 0.0f)
                    uu = uu * -1.0f;
                forward[0] = ff.x;
                forward[1] = ff.y;
                forward[2] = ff.z;
                up[0] = uu.x;
                up[1] = uu.y;
                up[2] = uu.z;
                return true;
            }
        }
    }
    V3 f = carried_fwd;
    if (eyes) {
        const V3 mid = (position(model, face.eyes[0]) + position(model, face.eyes[1])) * 0.5f;
        f = mid - head;
    }
    f = f - u * dot(f, u);
    V3 fu;
    if (!unit(f, fu, 1e-4f)) {
        // Eyes straight above the head pivot: model forward, flattened.
        V3 x = rotate(frame, {1, 0, 0});
        x = x - u * dot(x, u);
        if (!unit(x, fu, 1e-4f))
            return false;
    }
    forward[0] = fu.x;
    forward[1] = fu.y;
    forward[2] = fu.z;
    up[0] = u.x;
    up[1] = u.y;
    up[2] = u.z;
    return true;
}

EyeAim aim_angles(const float direction[3], const float forward[3], const float up[3],
                  float max_yaw, float max_pitch) noexcept {
    EyeAim aim;
    const V3 v = v3(direction), f = v3(forward), u = v3(up);
    const V3 l = cross(u, f);
    const float x = dot(v, f), y = dot(v, l), z = dot(v, u);
    const float horizontal = std::sqrt(x * x + y * y);
    if (!finite3(v) || !(horizontal + std::abs(z) > 1e-6f)) {
        aim.weight = 0.0f;
        return aim;
    }
    const float yaw = std::atan2(y, x) * kRadToDeg;
    const float pitch = std::atan2(z, horizontal) * kRadToDeg;
    // Behind the head the eyes ease back to rest instead of rolling back.
    const float off = std::abs(yaw);
    float t = std::clamp((off - kLookFadeStart) / (kLookFadeEnd - kLookFadeStart), 0.0f, 1.0f);
    t = t * t * (3.0f - 2.0f * t);
    aim.weight = 1.0f - t;
    aim.yaw = std::clamp(yaw, -max_yaw, max_yaw);
    aim.pitch = std::clamp(pitch, -max_pitch, max_pitch);
    return aim;
}

Quat aim_quat(const float forward[3], const float up[3], float yaw, float pitch) noexcept {
    const V3 f = v3(forward), u = v3(up);
    V3 l;
    if (!unit(cross(u, f), l, 1e-6f))
        return Quat{};
    // Turning about l by +a moves forward toward -up: looking up is -pitch.
    return quat_normalize(quat_multiply(axis_quat(u, yaw), axis_quat(l, -pitch)));
}

namespace {

// ----- the detail layers --------------------------------------------------------------

// Per preset and finger (index, middle, ring, pinky): how much of Curl each
// finger takes. Point keeps the innermost finger straight; Relax cascades.
float finger_share(HandPreset preset, Finger finger, bool is_inner) noexcept {
    const int f = int(finger) - 1;
    if (f < 0 || f > 3)
        return 1.0f;
    switch (preset) {
    case HandPreset::Relax: {
        static constexpr float k[4] = {0.70f, 0.85f, 1.0f, 1.1f};
        return k[f];
    }
    case HandPreset::Grip: {
        static constexpr float k[4] = {0.9f, 1.0f, 1.0f, 1.0f};
        return k[f];
    }
    case HandPreset::Point:
        return is_inner ? 0.0f : 1.0f;
    default:
        return 1.0f;
    }
}

// Degrees at 100 %: curl per joint, spread per finger, thumb per joint.
constexpr float kCurlDeg[kMaxFingerJoints] = {65.0f, 90.0f, 70.0f, 60.0f};
constexpr float kSpreadDeg[kFingerCount] = {0.0f, 14.0f, 0.0f, 9.0f, 20.0f};
constexpr float kThumbDeg[kMaxFingerJoints] = {30.0f, 35.0f, 45.0f, 40.0f};

// Direction of joint `j` of a chain: toward the next joint, else toward its
// first child, else the previous joint's direction (or from `root_bone` for a
// 1-joint leaf finger/thumb).
bool joint_direction(const std::vector<BoneTransform>& rest, const Skeleton& skeleton,
                     const int* bones, int count, int j, V3& out, int root_bone = -1) noexcept {
    const V3 at = position(rest, bones[j]);
    if (j + 1 < count && unit(position(rest, bones[j + 1]) - at, out, 1e-4f))
        return true;
    const int child = first_child(skeleton, bones[j]);
    if (child >= 0 && unit(position(rest, child) - at, out, 1e-4f))
        return true;
    if (j > 0)
        return unit(at - position(rest, bones[j - 1]), out, 1e-4f);
    if (root_bone >= 0) {
        // A one-bone leaf finger or thumb points along its own rest +X axis
        // (the hand-to-knuckle direction can be far off it, e.g. Vindicta's
        // index and thumb), turned to agree with the hand-to-knuckle side.
        V3 knuckle;
        if (!unit(at - position(rest, root_bone), knuckle, 1e-4f))
            return false;
        const V3 axis = rotate(rest[std::size_t(bones[j])].rotation, V3{1.0f, 0.0f, 0.0f});
        if (!unit(axis, out, 1e-4f))
            return false;
        if (dot(out, knuckle) < 0.0f)
            out = out * -1.0f;
        return true;
    }
    return false;
}

void apply_hands(const Skeleton& base, const std::vector<BoneTransform>& rest,
                 const ExpressionRig& rig, const Pose& pose, std::vector<Quat>& deltas) {
    for (int s = 0; s < 2; ++s) {
        if (!(rig.features & (s == 0 ? kFeatureHandL : kFeatureHandR)))
            continue;
        const auto preset = HandPreset(std::clamp(pose.detail(hand_detail(s, 0)), 0,
                                                  int(HandPreset::Count) - 1));
        const float curl = float(pose.detail(hand_detail(s, 1))) / 100.0f;
        const float spread = float(pose.detail(hand_detail(s, 2))) / 100.0f;
        const float thumb = float(pose.detail(hand_detail(s, 3))) / 100.0f;
        if (curl == 0.0f && spread == 0.0f && thumb == 0.0f)
            continue;
        const HandRig& hand = rig.hands[s];
        float palm_raw[3];
        if (!palm_normal(rest, hand, s, palm_raw))
            continue;
        const V3 palm = v3(palm_raw);
        const FingerChain& middle = hand.fingers[std::size_t(Finger::Middle)];
        const int inner_knuckle = hand.inner_knuckle();
        const int centre_knuckle = middle.count ? middle.bones[0] : inner_knuckle;
        for (Finger finger : {Finger::Index, Finger::Middle, Finger::Ring, Finger::Pinky}) {
            const FingerChain& chain = hand.fingers[std::size_t(finger)];
            if (chain.count < 1)
                continue;
            V3 d;
            if (!joint_direction(rest, base, chain.bones, chain.count, 0, d, hand.hand))
                continue;
            // Spread first: fan the knuckle away from the middle finger.
            if (spread != 0.0f && kSpreadDeg[std::size_t(finger)] != 0.0f && centre_knuckle >= 0 &&
                chain.bones[0] != centre_knuckle) {
                V3 lateral = position(rest, chain.bones[0]) - position(rest, centre_knuckle);
                lateral = lateral - d * dot(lateral, d);
                V3 l, axis;
                if (unit(lateral, l, 1e-4f) && unit(cross(d, l), axis, 1e-6f))
                    turn_axis(deltas, chain.bones[0], axis,
                              spread * kSpreadDeg[std::size_t(finger)]);
            }
            const bool is_inner = inner_knuckle >= 0 && chain.bones[0] == inner_knuckle;
            const float share = finger_share(preset, finger, is_inner) * curl;
            if (share == 0.0f && preset == HandPreset::None)
                continue;
            // One hinge per finger: rotating the finger about d x palm
            // carries it toward the palm. Nudging a bent base finger hinges
            // in its own plane when that plane agrees.
            V3 axis;
            if (!unit(cross(d, palm), axis, 1e-4f))
                continue;
            if (chain.count >= 3 && preset == HandPreset::None) {
                const V3 a = position(rest, chain.bones[1]) - position(rest, chain.bones[0]);
                const V3 b = position(rest, chain.bones[2]) - position(rest, chain.bones[1]);
                V3 plane;
                if (unit(cross(a, b), plane, 0.15f * length(a) * length(b)) &&
                    dot(plane, axis) > 0.7f)
                    axis = plane;
            }
            // A preset is absolute: the knuckle ends `share` of its full
            // flexion below the palm plane and every later joint that much
            // past the segment before it, whatever the bind hand already
            // bends. Without one, Curl nudges the base pose.
            V3 previous{};
            bool known = preset != HandPreset::None;
            for (int j = 0; j < chain.count; ++j) {
                float degrees = share * kCurlDeg[std::size_t(j)];
                V3 segment;
                const bool has =
                    joint_direction(rest, base, chain.bones, chain.count, j, segment, hand.hand);
                known = known && has;
                if (known) {
                    const float flex =
                        j == 0 ? std::asin(std::clamp(dot(segment, palm), -1.0f, 1.0f)) * kRadToDeg
                               : std::atan2(dot(cross(previous, segment), axis),
                                            dot(previous, segment)) *
                                     kRadToDeg;
                    degrees = std::clamp(degrees - flex, -150.0f, 150.0f);
                    previous = segment;
                }
                turn_axis(deltas, chain.bones[j], axis, degrees);
            }
        }
        // Thumb: folds toward the palm and the middle knuckle.
        const FingerChain& t = hand.fingers[std::size_t(Finger::Thumb)];
        if (thumb != 0.0f && t.count >= 1 && centre_knuckle >= 0) {
            V3 toward;
            if (unit(position(rest, centre_knuckle) - position(rest, t.bones[0]), toward, 1e-4f)) {
                V3 target;
                if (unit(palm + toward, target, 1e-4f)) {
                    for (int j = 0; j < t.count; ++j) {
                        V3 d, axis;
                        if (!joint_direction(rest, base, t.bones, t.count, j, d, hand.hand) ||
                            !unit(cross(d, target), axis, 1e-4f))
                            continue;
                        turn_axis(deltas, t.bones[j], axis, thumb * kThumbDeg[std::size_t(j)]);
                    }
                }
            }
        }
    }
}

struct FaceFrame {
    V3 forward, up, left;
    float scale = 4.0f;  // eye spacing (Source units)
    bool valid = false;
};

FaceFrame face_frame(const std::vector<BoneTransform>& rest, const Skeleton& base,
                     const FaceRig& face, const Quat* carry = nullptr) noexcept {
    FaceFrame frame;
    float f[3], u[3];
    if (!head_frame(rest, base, face, f, u, carry))
        return frame;
    frame.forward = v3(f);
    frame.up = v3(u);
    frame.left = cross(frame.up, frame.forward);
    if (face.eyes[0] >= 0 && face.eyes[1] >= 0) {
        frame.scale = length(position(rest, face.eyes[0]) - position(rest, face.eyes[1]));
    } else if (face.jaw >= 0) {
        const float head_to_jaw = length(position(rest, face.jaw) - position(rest, face.head));
        const int jaw_tip = first_child(base, face.jaw);
        const float jaw_span =
            jaw_tip >= 0 && std::size_t(jaw_tip) < rest.size()
                ? length(position(rest, jaw_tip) - position(rest, face.jaw))
                : 0.0f;
        frame.scale = 0.6f * std::max(head_to_jaw, jaw_span);
        if (frame.scale > 0.2f && std::isfinite(frame.scale))
            frame.scale = std::max(frame.scale, 2.0f);
    }
    if (!(frame.scale > 0.2f) || !std::isfinite(frame.scale))
        frame.scale = 4.0f;
    frame.scale = std::min(frame.scale, 40.0f);
    frame.valid = true;
    return frame;
}

// Degrees at 100 %: Jaw side, the lids opening wide (upper up, lower down)
// and each tongue joint's droop.
constexpr float kJawSideDeg = 12.0f;
constexpr float kLidWideUpperDeg = 12.0f;
constexpr float kLidWideLowerDeg = 6.0f;
constexpr float kTongueDeg[kMaxTongueJoints] = {10.0f, 8.0f, 7.0f, 6.0f, 5.0f, 4.0f};
// On lip-rigged heroes (Abrams, McGinnis), the base joint lifts slightly over
// the lower teeth/lip and only distal joints past the lip curl softly down.
constexpr float kTongueDistalDeg[kMaxTongueJoints] = {0.0f, 5.0f, 7.0f, 6.0f, 5.0f, 4.0f};

struct TonguePath {
    bool lip_guarded = false;
    float ext = 0.0f;
    float length = 0.0f;
    float clearance = 0.0f;
    float base_lift_deg = 0.0f;
};

TonguePath compute_tongue_path(const std::vector<BoneTransform>& rest, const ExpressionRig& rig,
                               const FaceFrame& frame, const FaceChannels& c) noexcept {
    TonguePath out;
    const FaceRig& face = rig.face;
    if (face.tongue.empty() || !(c.tongue > 0.0f))
        return out;
    const V3 root = position(rest, face.tongue.front());
    const int tip_bone =
        face.tongue_end >= 0 && std::size_t(face.tongue_end) < rest.size()
            ? face.tongue_end
            : face.tongue.back();
    out.length = std::max(length(position(rest, tip_bone) - root), 0.25f * frame.scale);
    // Find the centre lower lip (fallback: mean of all lower-lip bones).
    V3 lip_sum{};
    int lip_n = 0;
    for (const FaceBone& fb : face.bones) {
        if (fb.part == FacePart::LipLower && fb.zone == 0) {
            lip_sum = lip_sum + position(rest, fb.bone);
            ++lip_n;
        }
    }
    if (!lip_n) {
        for (const FaceBone& fb : face.bones) {
            if (fb.part == FacePart::LipLower) {
                lip_sum = lip_sum + position(rest, fb.bone);
                ++lip_n;
            }
        }
    }
    if (lip_n > 0) {
        out.lip_guarded = true;
        // Keep the tongue behind closed teeth/lips when the jaw is shut.
        const float jaw_gate =
            (rig.features & kFeatureJaw) ? std::clamp(c.jaw / 0.35f, 0.0f, 1.0f) : 1.0f;
        out.ext = c.tongue * jaw_gate;
        const V3 lip_pos = lip_sum * (1.0f / float(lip_n));
        const float gap = dot(lip_pos - root, frame.up);
        out.clearance = std::clamp(gap + 0.16f * out.length, 0.0f, 0.70f * out.length);
        const float sin_lift = std::clamp(out.clearance / std::max(out.length, 0.5f), 0.0f, 0.9f);
        out.base_lift_deg = std::clamp(std::asin(sin_lift) * kRadToDeg * 0.35f, 0.0f, 14.0f);
    } else {
        // Non-lip rigs (Vyper's snake tongue) flick freely along the jaw span.
        out.ext = c.tongue;
    }
    return out;
}

// 0 for a bone on the character's left of the head, 1 on its right.
int face_side(const std::vector<BoneTransform>& rest, const FaceRig& face, V3 left,
              int bone) noexcept {
    return dot(position(rest, bone) - position(rest, face.head), left) >= 0.0f ? 0 : 1;
}

// The head bone's own rotation over `reference` (not its parent neck's):
// every face bone under `head` already rides `head`'s clip orientation.
bool head_carry_quat(const Skeleton& base, const std::vector<BoneTransform>& rest,
                     const Skeleton* reference, int head, Quat& out) {
    if (!reference || reference == &base || reference->size() != base.size() || head < 0 ||
        std::size_t(head) >= rest.size())
        return false;
    std::vector<BoneTransform> upright;
    if (!solve_model(*reference, {}, upright) || std::size_t(head) >= upright.size())
        return false;
    const Quat& posed = rest[std::size_t(head)].rotation;
    const Quat& ref = upright[std::size_t(head)].rotation;
    if (posed.x == ref.x && posed.y == ref.y && posed.z == ref.z && posed.w == ref.w)
        return false;
    out = quat_normalize(
        quat_multiply(quat_normalize(posed), quat_conjugate(quat_normalize(ref))));
    return true;
}

void apply_face(const Skeleton& base, const std::vector<BoneTransform>& rest,
                const ExpressionRig& rig, const Pose& pose, const Quat* head_carry,
                std::vector<Quat>& deltas) {
    const FaceChannels c = face_channels(pose);
    if (!c.any_rotation())
        return;
    const FaceRig& face = rig.face;
    const FaceFrame frame = face_frame(rest, base, face, head_carry);
    if (!frame.valid)
        return;
    const float jaw_deg = std::clamp(face.calibration.jaw_max_deg, 0.0f, 45.0f);
    const bool bone_jaw_open = face.jaw >= 0 && (rig.features & kFeatureJaw) && !rig.morph_jaw;
    const bool bone_jaw_side = face.jaw >= 0 && (rig.features & kFeatureJawSide);
    if (bone_jaw_open && c.jaw != 0.0f)
        turn_axis(deltas, face.jaw, frame.left, c.jaw * jaw_deg);
    if (bone_jaw_side && c.jaw_side != 0.0f)
        turn_axis(deltas, face.jaw, frame.up, c.jaw_side * kJawSideDeg);
    // Mouth props (cig_0, toothpick_0) parented to head follow their lip share of the jaw.
    if (!face.mouth_props.empty() && (bone_jaw_open || bone_jaw_side)) {
        for (const MouthProp& mp : face.mouth_props) {
            if (bone_jaw_open && c.jaw != 0.0f)
                turn_axis(deltas, mp.bone, frame.left, mp.share * c.jaw * jaw_deg);
            if (bone_jaw_side && c.jaw_side != 0.0f)
                turn_axis(deltas, mp.bone, frame.up, mp.share * c.jaw_side * kJawSideDeg);
        }
    }
    if ((rig.features & kFeatureTongue) && c.tongue != 0.0f) {
        const TonguePath tp = compute_tongue_path(rest, rig, frame, c);
        if (tp.ext > 0.0f) {
            for (std::size_t j = 0; j < face.tongue.size() && j < kMaxTongueJoints; ++j) {
                const float deg = tp.lip_guarded
                                      ? (j == 0 ? -tp.base_lift_deg : kTongueDistalDeg[j])
                                      : kTongueDeg[j];
                turn_axis(deltas, face.tongue[j], frame.left, tp.ext * deg);
            }
        }
    }
    // Per side: how far each lid closes (1 meets the other lid, below 0
    // opens wide). Squint lifts the lower lid most; a wide squint opens both.
    float upper_amount[2], lower_amount[2];
    bool lids_move = false;
    for (int s = 0; s < 2; ++s) {
        const float squint = c.squint[s];
        upper_amount[s] =
            std::clamp(c.blink[s] + (squint > 0.0f ? 0.15f : 0.5f) * squint, -1.0f, 1.0f);
        lower_amount[s] =
            std::clamp(c.blink[s] + (squint > 0.0f ? 0.6f : 0.5f) * squint, -1.0f, 1.0f);
        lids_move |= upper_amount[s] != 0.0f || lower_amount[s] != 0.0f;
    }
    if (!lids_move || !(rig.features & (kFeatureBlink | kFeatureSquint)))
        return;
    // Lid elevations (degrees above the eye's horizontal) per side: the
    // upper lid closes most of the gap, the lower lid rises to meet it.
    float sum[2][2]{}, n[2][2]{};
    const auto elevation = [&](const FaceBone& fb, float& out) {
        if (fb.tip < 0)
            return false;
        V3 r;
        if (!unit(position(rest, fb.tip) - position(rest, fb.bone), r, 1e-3f))
            return false;
        out = std::asin(std::clamp(dot(r, frame.up), -1.0f, 1.0f)) * kRadToDeg;
        return true;
    };
    const auto side_of = [&](const FaceBone& fb) {
        return face_side(rest, face, frame.left, fb.bone);
    };
    for (const FaceBone& fb : face.bones) {
        if (fb.part != FacePart::LidUpper && fb.part != FacePart::LidLower)
            continue;
        float e = 0.0f;
        if (!elevation(fb, e))
            continue;
        const int part = fb.part == FacePart::LidUpper ? 0 : 1;
        sum[side_of(fb)][part] += e;
        n[side_of(fb)][part] += 1.0f;
    }
    for (const FaceBone& fb : face.bones) {
        if (fb.part != FacePart::LidUpper && fb.part != FacePart::LidLower)
            continue;
        const int s = side_of(fb);
        float upper = 35.0f, lower = 8.0f;
        if (n[s][0] > 0 && n[s][1] > 0) {
            const float up = sum[s][0] / n[s][0], low = sum[s][1] / n[s][1];
            const float meet = low + 0.25f * (up - low);
            upper = up - meet;
            lower = meet - low;
        } else if (n[s][0] > 0) {
            upper = sum[s][0] / n[s][0] + 20.0f;
        }
        upper = std::clamp(upper, 5.0f, 80.0f);
        lower = std::clamp(lower, 0.0f, 30.0f);
        // Closing never carries a lid past where the two lids meet; opening
        // wide lifts the upper lid and drops the lower one a little.
        if (fb.part == FacePart::LidUpper) {
            const float a = upper_amount[s];
            turn_axis(deltas, fb.bone, frame.left, a > 0.0f ? a * upper : a * kLidWideUpperDeg);
        } else {
            const float a = lower_amount[s];
            turn_axis(deltas, fb.bone, frame.left,
                      a > 0.0f ? -a * lower : -a * kLidWideLowerDeg);
        }
    }
}

// Joint `j`'s own turn when the joints of a chain turn their subtrees by the
// cumulative `total[j]` about the same model axes: inv(T[j-1]) * T[j].
Quat chain_step(const Quat* total, int j) noexcept {
    return j == 0 ? total[0] : quat_normalize(quat_multiply(quat_conjugate(total[j - 1]), total[j]));
}

// `q` scaled to `share` of its angle (about the same axis).
Quat partial(const Quat& q, float share) noexcept {
    Quat n = quat_normalize(q);
    if (n.w < 0.0f)
        n = {-n.x, -n.y, -n.z, -n.w};
    const float half = std::acos(std::clamp(n.w, -1.0f, 1.0f));
    const float s = std::sin(half);
    if (!(s > 1e-6f))
        return Quat{};
    const V3 axis{n.x / s, n.y / s, n.z / s};
    return axis_quat(axis, 2.0f * half * share * kRadToDeg);
}

// Signed angle (degrees) from `a` to `b` about unit `axis` (both projected off it).
float angle_about(V3 a, V3 b, V3 axis) noexcept {
    a = a - axis * dot(a, axis);
    b = b - axis * dot(b, axis);
    return std::atan2(dot(cross(a, b), axis), dot(a, b)) * kRadToDeg;
}

void apply_wings(const std::vector<BoneTransform>& rest, const ExpressionRig& rig,
                 const Pose& pose, const std::vector<Quat>& carry, std::vector<Quat>& deltas) {
    const float flap = float(pose.detail(Detail::WingFlap)) / 100.0f;
    const float fold = float(pose.detail(Detail::WingFold)) / 100.0f;
    if (flap == 0.0f && fold == 0.0f)
        return;
    // Degrees at 100 %: the whole stroke, and each joint's base share of Fold.
    static constexpr float kFlapTotal = 75.0f;
    static constexpr float kFlapLimit = 85.0f;
    static constexpr float kFoldShare[kMaxWingJoints] = {55.0f, 45.0f, 30.0f, 20.0f};
    // Fold aims the span this far past straight back, toward the spine.
    static constexpr float kFoldInward = 10.0f;
    const WingRig& w = rig.wings;
    for (int s = 0; s < 2; ++s) {
        const int count = w.count[s];
        if (count < 1)
            continue;
        const float side = s == 0 ? 1.0f : -1.0f;
        // The chest frame: the model axes carried from the upright reference
        // by the wing root's parent (exactly the model axes when upright).
        const int root = w.bones[s][0];
        const Quat chest = std::size_t(root) < carry.size() ? carry[std::size_t(root)] : Quat{};
        const V3 forward = rotate(chest, {1, 0, 0}), left = rotate(chest, {0, 1, 0}),
                 up = rotate(chest, {0, 0, 1});
        // Each joint's outgoing segment, and the whole span to the tip.
        V3 segments[kMaxWingJoints]{};
        float lengths[kMaxWingJoints]{};
        for (int j = 0; j < count; ++j) {
            const int to = j + 1 < count ? w.bones[s][j + 1] : w.tip[s];
            if (to >= 0)
                segments[j] = position(rest, to) - position(rest, w.bones[s][j]);
            lengths[j] = length(segments[j]);
        }
        const int end = w.tip[s] >= 0 ? w.tip[s] : w.bones[s][count - 1];
        const V3 span = position(rest, end) - position(rest, root);
        V3 flat = span - up * dot(span, up);
        // A span pointing straight up or down reads as straight out.
        if (!(length(flat) > 0.2f * length(span)))
            flat = left * side;
        // Fold: sweep the span about the chest up toward straight back (a
        // little past it, toward the spine); never forward. Measure against
        // -forward with the branch cut behind the spine so forward-swept wings
        // stay continuous across +forward.
        const V3 fold_axis = up * side;
        float deg = angle_about(flat, forward * -1.0f, fold_axis);
        if (deg < -90.0f)
            deg += 360.0f;
        const float sweep = std::clamp(deg + kFoldInward, 0.0f, 150.0f) * fold;
        float fold_total = 0.0f;
        for (int j = 0; j < count; ++j)
            fold_total += kFoldShare[std::size_t(j)];
        // Flap: the hinge is the folded span x the chest up (+ lifts the
        // span toward up); the joints whose segment the stroke lifts
        // (long, across the hinge) carry it.
        const Quat folded = axis_quat(fold_axis, sweep);
        V3 hinge;
        if (!unit(cross(rotate(folded, flat), up), hinge, 1e-4f))
            hinge = forward * side;
        // The stroke turns the span's elevation; it stops short of straight
        // up or straight down (a wing hanging at rest only strokes down as
        // far as it can still fall).
        float stroke = flap * kFlapTotal;
        V3 span_dir;
        if (unit(rotate(folded, span), span_dir, 1e-4f)) {
            const float elevation =
                std::asin(std::clamp(dot(span_dir, up), -1.0f, 1.0f)) * kRadToDeg;
            stroke = std::clamp(stroke, std::min(0.0f, -(elevation + kFlapLimit)),
                                std::max(0.0f, kFlapLimit - elevation));
        }
        float weight[kMaxWingJoints]{}, weight_total = 0.0f;
        for (int j = 0; j < count; ++j) {
            V3 lift;
            if (!(lengths[j] > 1e-3f) ||
                !unit(cross(hinge, rotate(folded, segments[j])), lift, 1e-4f))
                continue;
            const float vertical = std::max(0.0f, dot(lift, up));
            weight[j] = vertical * vertical * lengths[j];
            weight_total += weight[j];
        }
        // Cumulative turn of each joint's subtree: fold first, then flap.
        Quat total[kMaxWingJoints];
        float fold_sum = 0.0f, flap_sum = 0.0f;
        for (int j = 0; j < count; ++j) {
            fold_sum += kFoldShare[std::size_t(j)] / fold_total;
            flap_sum = weight_total > 0.0f ? flap_sum + weight[j] / weight_total
                                           : float(j + 1) / float(count);
            total[j] = quat_normalize(quat_multiply(axis_quat(hinge, stroke * flap_sum),
                                                    axis_quat(fold_axis, sweep * fold_sum)));
        }
        for (int j = 0; j < count; ++j)
            turn(deltas, w.bones[s][j], chain_step(total, j));
        // The membrane ribs fan with the joint beside them.
        for (int r = 0; r < w.rib_count[s]; ++r) {
            const int j = w.rib_joint[s][r];
            if (j >= 1 && j < count)
                turn(deltas, w.ribs[s][r], partial(chain_step(total, j), w.rib_share[s][r]));
        }
    }
}

void apply_extras(const std::vector<BoneTransform>& rest, const ExpressionRig& rig,
                  const Pose& pose, const std::vector<Quat>& carry, std::vector<Quat>& deltas) {
    // A model axis in `bone`'s posed anatomical frame (exact on an upright base).
    const auto axis = [&carry](int bone, V3 a) {
        return bone >= 0 && std::size_t(bone) < carry.size() ? rotate(carry[std::size_t(bone)], a)
                                                             : a;
    };
    static const V3 kX{1, 0, 0}, kNegX{-1, 0, 0}, kY{0, 1, 0}, kZ{0, 0, 1};
    if (rig.features & kFeatureKrill) {
        const KrillRig& k = rig.krill;
        const float yaw = float(pose.detail(Detail::KrillYaw));
        const float pitch = float(pose.detail(Detail::KrillPitch));
        // Head 60 %, the neck chain 40 % (the quick-pose split).
        const auto split = [&](V3 a, float degrees) {
            if (degrees == 0.0f)
                return;
            const float head = k.neck.empty() ? 1.0f : 0.6f;
            turn_axis(deltas, k.head, axis(k.head, a), degrees * head);
            for (int bone : k.neck)
                turn_axis(deltas, bone, axis(bone, a),
                          degrees * (1.0f - head) / float(k.neck.size()));
        };
        split(kZ, yaw);
        split(kY, pitch);
        const float arms = float(pose.detail(Detail::KrillArms)) / 100.0f;
        turn_axis(deltas, k.arm_upper[0], axis(k.arm_upper[0], kX), arms * 70.0f);
        turn_axis(deltas, k.arm_upper[1], axis(k.arm_upper[1], kNegX), arms * 70.0f);
        const float bend = float(pose.detail(Detail::KrillBend)) / 100.0f;
        if (!k.spine.empty())
            for (int bone : k.spine)
                turn_axis(deltas, bone, axis(bone, kY), bend * 40.0f / float(k.spine.size()));
    }
    if (rig.features & kFeatureWings)
        apply_wings(rest, rig, pose, carry, deltas);
    if ((rig.features & kFeatureTail) && !rig.tail.empty()) {
        const float n = float(rig.tail.size());
        const float curl = float(pose.detail(Detail::TailCurl)) / 100.0f;
        const float sway = float(pose.detail(Detail::TailSway)) / 100.0f;
        for (int bone : rig.tail) {
            turn_axis(deltas, bone, axis(bone, kY), curl * 110.0f / n);
            turn_axis(deltas, bone, axis(bone, kZ), sway * 80.0f / n);
        }
    }
}

// The rotation that carries the base model axes at `bone`'s parent onto the
// posed ones (identity at a root).
Quat carry(const Skeleton& skeleton, const std::vector<BoneTransform>& rest,
           const std::vector<BoneTransform>& posed, int bone) noexcept {
    const int parent = skeleton.parents[std::size_t(bone)];
    if (parent < 0)
        return Quat{};
    return quat_normalize(quat_multiply(posed[std::size_t(parent)].rotation,
                                        quat_conjugate(rest[std::size_t(parent)].rotation)));
}

// Right-compose `q` onto a bone's delta: it turns inside whatever that
// bone already does (its quick pose, an override).
void turn_inside(std::vector<Quat>& deltas, int bone, const Quat& q) {
    if (bone < 0 || std::size_t(bone) >= deltas.size())
        return;
    deltas[std::size_t(bone)] = quat_normalize(quat_multiply(deltas[std::size_t(bone)], q));
}

void apply_eyes(const Skeleton& base, const std::vector<BoneTransform>& rest,
                const ExpressionRig& rig, const Pose& pose, const LookTarget* look,
                const Quat* head_carry, std::vector<Quat>& deltas) {
    if (!(rig.features & kFeatureEyes))
        return;
    const FaceRig& face = rig.face;
    const bool looking = pose.looking() && look && look->valid;
    const float manual_yaw = float(pose.detail(Detail::EyeYaw));
    const float manual_pitch = float(pose.detail(Detail::EyePitch));
    if (!looking && manual_yaw == 0.0f && manual_pitch == 0.0f)
        return;
    float f[3], u[3];
    if (!head_frame(rest, base, face, f, u, head_carry))
        return;
    const V3 target = looking ? v3(look->position) : V3{};
    std::vector<BoneTransform> posed;
    // Head follow: the head (and a little of the neck) turn part of the way.
    const float follow = looking ? float(pose.detail(Detail::HeadFollow)) / 100.0f : 0.0f;
    if (follow > 0.0f && face.head >= 0 && solve_model(base, deltas, posed)) {
        const int head = face.head;
        const Quat head_frame_now =
            quat_multiply(carry(base, rest, posed, head), quat_normalize(deltas[std::size_t(head)]));
        const V3 v = rotate(quat_conjugate(head_frame_now), target - position(posed, head));
        const float dir[3] = {v.x, v.y, v.z};
        const EyeAim aim = aim_angles(dir, f, u, kHeadFollowMaxYaw, kHeadFollowMaxPitch);
        const float yaw = aim.yaw * aim.weight * follow;
        const float pitch = aim.pitch * aim.weight * follow;
        const int parent = base.parents[std::size_t(head)];
        Tokens t;
        const bool neck = parent >= 0 && tokenize(base.names[std::size_t(parent)], t) &&
                          t.has("neck");
        const float head_part = neck ? 0.7f : 1.0f;
        turn_inside(deltas, head, aim_quat(f, u, yaw * head_part, pitch * head_part));
        if (neck)
            turn_inside(deltas, parent,
                        aim_quat(f, u, yaw * (1.0f - head_part), pitch * (1.0f - head_part)));
    }
    if (looking && !solve_model(base, deltas, posed))
        return;
    // This hero's own limits: an eye turns "in" toward the nose and "out"
    // toward its own side (the left eye's out is +yaw, the right eye's -yaw).
    const FaceCalibration& cal = face.calibration;
    const float yaw_in = std::clamp(cal.max_yaw_in, 0.0f, kEyeMaxYaw);
    const float yaw_out = std::clamp(cal.max_yaw_out, 0.0f, kEyeMaxYaw);
    const float pitch_up = std::clamp(cal.max_pitch_up, 0.0f, kEyeMaxPitch);
    const float pitch_down = std::clamp(cal.max_pitch_down, 0.0f, kEyeMaxPitch);
    const bool track_lids = (rig.features & kFeatureBlink) != 0;
    const V3 left_axis = cross(v3(u), v3(f));
    for (int s = 0; s < 2; ++s) {
        const int eye = face.eyes[s];
        if (eye < 0)
            continue;
        float yaw = 0.0f, pitch = 0.0f;
        if (looking) {
            const Quat frame =
                quat_multiply(carry(base, rest, posed, eye), quat_normalize(deltas[std::size_t(eye)]));
            const V3 v = rotate(quat_conjugate(frame), target - position(posed, eye));
            const float dir[3] = {v.x, v.y, v.z};
            const EyeAim aim = aim_angles(dir, f, u, 180.0f, 90.0f);
            const float low = s == 0 ? -yaw_in : -yaw_out;
            const float high = s == 0 ? yaw_out : yaw_in;
            yaw = std::clamp(aim.yaw, low, high) * aim.weight;
            pitch = std::clamp(aim.pitch, -pitch_down, pitch_up) * aim.weight;
        }
        // The manual angles on top, never past the eye's total range.
        yaw = std::clamp(yaw + manual_yaw, -kEyeTotalYaw, kEyeTotalYaw);
        pitch = std::clamp(pitch + manual_pitch, -kEyeTotalPitch, kEyeTotalPitch);
        turn_inside(deltas, eye, aim_quat(f, u, yaw, pitch));
        // The eyelids follow the eye's pitch: both lids of the side turn
        // together (so they never cross, closed or open), a little looking
        // up and more looking down. Lids under the eyeball already ride it.
        if (!track_lids || pitch == 0.0f)
            continue;
        const float share = std::clamp(pitch > 0.0f ? cal.lid_track_up : cal.lid_track_down,
                                       0.0f, 1.0f);
        for (const FaceBone& fb : face.bones) {
            if ((fb.part != FacePart::LidUpper && fb.part != FacePart::LidLower) ||
                below(base, fb.bone, eye) || face_side(rest, face, left_axis, fb.bone) != s)
                continue;
            turn_axis(deltas, fb.bone, left_axis, -pitch * share);
        }
    }
}

}  // namespace

bool shape_skeleton(const Skeleton& base, const Skeleton& bind, const ExpressionRig& rig,
                    const Pose& pose, Skeleton& out, const Skeleton* reference) {
    if (!rig.fits(base) || bind.size() != base.size() || pose.details_default())
        return false;
    bool hands = false;
    for (int s = 0; s < 2; ++s)
        hands |= (rig.features & (s == 0 ? kFeatureHandL : kFeatureHandR)) &&
                 pose.detail(hand_detail(s, 0)) != 0;
    FaceChannels c = face_channels(pose);
    // Smile and Brows move only a face that has both corners / a brow.
    if (!(rig.features & kFeatureSmile))
        c.smile[0] = c.smile[1] = 0.0f;
    if (!(rig.features & kFeatureBrows)) {
        c.brows[0] = c.brows[1] = 0.0f;
        c.tilt = 0.0f;
    }
    if (!(rig.features & kFeatureTongue))
        c.tongue = 0.0f;
    bool has_shift_bone = c.tongue != 0.0f && !rig.face.tongue.empty();
    if (!has_shift_bone)
        for (const FaceBone& fb : rig.face.bones)
            if (fb.part != FacePart::LidUpper && fb.part != FacePart::LidLower) {
                has_shift_bone = true;
                break;
            }
    const bool mouth_prop_shift =
        rig.face.jaw >= 0 && !rig.morph_jaw && !rig.face.mouth_props.empty() &&
        (((rig.features & kFeatureJaw) && c.jaw != 0.0f) ||
         ((rig.features & kFeatureJawSide) && c.jaw_side != 0.0f));
    const bool face =
        rig.face.head >= 0 && ((has_shift_bone && c.any_translation()) || mouth_prop_shift);
    if (!hands && !face)
        return false;
    try {
        Skeleton shaped;
        shaped.names = base.names;
        shaped.parents = base.parents;
        shaped.bind_local = base.bind_local;
        bool changed = false;
        // A preset hand starts from the bind hand (straight fingers).
        for (int s = 0; s < 2; ++s) {
            if (!(rig.features & (s == 0 ? kFeatureHandL : kFeatureHandR)) ||
                pose.detail(hand_detail(s, 0)) == 0)
                continue;
            for (const FingerChain& chain : rig.hands[s].fingers)
                for (int j = 0; j < chain.count; ++j) {
                    const auto b = std::size_t(chain.bones[j]);
                    shaped.bind_local[b].rotation = bind.bind_local[b].rotation;
                    for (int axis = 0; axis < 3; ++axis)
                        shaped.bind_local[b].position[axis] = bind.bind_local[b].position[axis];
                    changed = true;
                }
        }
        if (face) {
            std::vector<BoneTransform> rest;
            if (!solve_model(shaped, {}, rest))
                return false;
            Quat head_q;
            const Quat* head_carry =
                head_carry_quat(shaped, rest, reference, rig.face.head, head_q) ? &head_q
                                                                                : nullptr;
            const FaceFrame frame = face_frame(rest, shaped, rig.face, head_carry);
            // A model-space shift -> the bone's parent-local position.
            const auto shift = [&](int bone, V3 offset) {
                if (bone < 0 || std::size_t(bone) >= shaped.size() || !(length(offset) > 0.0f))
                    return;
                const int parent = shaped.parents[std::size_t(bone)];
                V3 local = offset;
                if (parent >= 0) {
                    const BoneTransform& p = rest[std::size_t(parent)];
                    local = rotate(quat_conjugate(quat_normalize(p.rotation)), offset) *
                            (1.0f / p.scale);
                }
                if (!finite3(local))
                    return;
                BoneTransform& t = shaped.bind_local[std::size_t(bone)];
                t.position[0] += local.x;
                t.position[1] += local.y;
                t.position[2] += local.z;
                changed = true;
            };
            if (frame.valid) {
                const V3 u = frame.up, f = frame.forward, l = frame.left;
                const float k = frame.scale;
                const V3 head = position(rest, rig.face.head);
                for (const FaceBone& fb : rig.face.bones) {
                    const float side = dot(position(rest, fb.bone) - head, l);
                    const bool centre = std::abs(side) < 0.05f * k;
                    const V3 out_dir = centre ? V3{} : l * (side > 0 ? 1.0f : -1.0f);
                    // This side's channels; a centre bone takes both sides' mean.
                    const int s = side >= 0.0f ? 0 : 1;
                    const auto per_side = [&](const float(&v)[2]) {
                        return centre ? 0.5f * (v[0] + v[1]) : v[s];
                    };
                    const float smile = per_side(c.smile), cheek = per_side(c.cheek),
                                brows = per_side(c.brows), squint = per_side(c.squint),
                                blink = per_side(c.blink);
                    const bool inner = fb.zone == kZoneInner, outer = fb.zone == kZoneOuter;
                    V3 offset{};
                    switch (fb.part) {
                    case FacePart::CornerUpper:
                    case FacePart::CornerLower: {
                        const bool lower = fb.part == FacePart::CornerLower;
                        const float share = lower ? 0.7f : 1.0f;
                        if (smile > 0)
                            offset = (u * 0.20f - f * 0.10f + out_dir * 0.07f) * (k * smile * share);
                        else if (smile < 0)
                            offset = (u * -0.16f + out_dir * 0.02f) * (k * -smile * share);
                        // Pucker draws the corners in and forward; below 0
                        // stretches them wide.
                        if (c.pucker > 0)
                            offset = offset + (out_dir * -0.12f + f * 0.06f) * (k * c.pucker);
                        else if (c.pucker < 0)
                            offset = offset + (out_dir * 0.12f - f * 0.03f) * (k * -c.pucker);
                        offset = offset + u * (k * (lower ? -0.05f * c.lower_lip
                                                          : 0.03f * c.upper_lip + 0.03f * c.sneer));
                        break;
                    }
                    case FacePart::Cheek:
                        offset = (u * 0.08f - f * 0.02f) *
                                     (k * std::min(1.5f, std::max(smile, 0.0f) + cheek)) +
                                 u * (0.04f * k * std::max(squint, 0.0f));
                        break;
                    case FacePart::Cheekbone:
                        offset = u * (0.05f * k *
                                      (0.5f * std::max(smile, 0.0f) + cheek +
                                       0.6f * std::max(squint, 0.0f)));
                        break;
                    case FacePart::BrowInner:
                        if (brows > 0)
                            offset = (u * 0.14f + f * 0.01f) * (k * brows);
                        else if (brows < 0)
                            offset = (u * -0.12f - out_dir * 0.07f + f * 0.03f) * (k * -brows);
                        offset = offset + u * (0.12f * k * c.tilt);
                        break;
                    case FacePart::BrowMid:
                        if (brows > 0)
                            offset = (u * 0.14f + f * 0.01f) * (k * brows);
                        else if (brows < 0)
                            offset = (u * -0.09f - out_dir * 0.03f) * (k * -brows);
                        offset = offset + u * (0.03f * k * c.tilt);
                        break;
                    case FacePart::BrowOuter:
                        if (brows > 0)
                            offset = (u * 0.11f) * (k * brows);
                        else if (brows < 0)
                            offset = (u * -0.05f) * (k * -brows);
                        offset = offset + u * (-0.08f * k * c.tilt);
                        break;
                    case FacePart::LipUpper:
                        offset = u * (k * (0.10f * c.upper_lip - 0.04f * c.press +
                                           (outer ? 0.06f : 0.03f) * c.sneer +
                                           (centre ? 0.0f : 0.04f) * smile));
                        if (c.pucker > 0)
                            offset = offset + (f * 0.08f - out_dir * 0.05f) * (k * c.pucker);
                        else if (c.pucker < 0)
                            offset = offset + out_dir * (0.05f * k * -c.pucker);
                        break;
                    case FacePart::LipLower:
                        offset = u * (k * (-0.10f * c.lower_lip + 0.04f * c.press +
                                           0.05f * c.chin + (centre ? 0.0f : 0.03f) * smile)) +
                                 f * (0.02f * k * c.chin);
                        if (c.pucker > 0)
                            offset = offset + (f * 0.08f - out_dir * 0.05f) * (k * c.pucker);
                        else if (c.pucker < 0)
                            offset = offset + out_dir * (0.05f * k * -c.pucker);
                        break;
                    case FacePart::Squint:
                        offset = u * (k * (squint > 0 ? 0.06f : 0.04f) * squint);
                        break;
                    case FacePart::AboveEye:
                        offset = u * (k * (0.08f * brows - 0.03f * std::max(squint, 0.0f) -
                                           0.04f * std::min(blink, 0.0f) +
                                           (inner ? 0.05f : outer ? -0.04f : 0.0f) * c.tilt));
                        break;
                    case FacePart::Forehead:
                        offset = u * (k * (0.10f * c.forehead + 0.05f * std::max(brows, 0.0f) +
                                           (inner ? 0.05f : 0.0f) * c.tilt));
                        break;
                    case FacePart::Nose:
                        offset = centre ? u * (0.03f * k * c.sneer)
                                        : (u * 0.08f + out_dir * 0.02f) * (k * c.sneer);
                        break;
                    case FacePart::Chin:
                        offset = (u * 0.08f + f * 0.03f) * (k * c.chin) +
                                 f * (0.03f * k * std::max(c.pucker, 0.0f));
                        break;
                    default:
                        break;
                    }
                    shift(fb.bone, offset);
                }
                // Mouth props (cig_0, toothpick_0) ride partway along the jaw's arc.
                if (mouth_prop_shift) {
                    const float jaw_deg =
                        std::clamp(rig.face.calibration.jaw_max_deg, 0.0f, 45.0f);
                    Quat q_jaw{0, 0, 0, 1};
                    if ((rig.features & kFeatureJaw) && c.jaw != 0.0f)
                        q_jaw = axis_quat(l, c.jaw * jaw_deg);
                    if ((rig.features & kFeatureJawSide) && c.jaw_side != 0.0f)
                        q_jaw = quat_multiply(axis_quat(u, c.jaw_side * kJawSideDeg), q_jaw);
                    const V3 jaw_pos = position(rest, rig.face.jaw);
                    for (const MouthProp& mp : rig.face.mouth_props) {
                        const V3 p = position(rest, mp.bone);
                        const V3 p_jaw = jaw_pos + rotate(q_jaw, p - jaw_pos);
                        shift(mp.bone, (p_jaw - p) * mp.share);
                    }
                }
                // The tongue slides out of the mouth (lifted over the lower lip on
                // lip-rigged heroes so it never pokes through the chin).
                if (c.tongue != 0.0f && !rig.face.tongue.empty()) {
                    const TonguePath tp = compute_tongue_path(rest, rig, frame, c);
                    if (tp.ext > 0.0f) {
                        const V3 slide =
                            tp.lip_guarded
                                ? (f * (0.48f * tp.length) + u * tp.clearance) * tp.ext
                                : (f * 0.50f - u * 0.04f) * (k * tp.ext);
                        shift(rig.face.tongue.front(), slide);
                    }
                }
            }
        }
        if (!changed || !valid_skeleton(shaped))
            return false;
        out = std::move(shaped);
        return true;
    } catch (...) {
        return false;
    }
}

std::vector<Quat> character_deltas(const Skeleton& base, const RigMap& map,
                                   const ExpressionRig* rig, const Pose& pose,
                                   const LookTarget* look, const Skeleton* reference,
                                   const Skeleton* face_reference) {
    if (!rig || !rig->fits(base) || pose.details_default())
        return pose_deltas(base, map, pose, reference);
    std::vector<Quat> deltas = quick_deltas(base, map, pose, reference);
    if (deltas.size() != base.size())
        return deltas;
    std::vector<BoneTransform> rest;
    if (!solve_model(base, {}, rest)) {
        apply_overrides(base, pose, deltas);
        return deltas;
    }
    try {
        apply_hands(base, rest, *rig, pose, deltas);
        Quat head_q;
        const Skeleton* face_ref = face_reference ? face_reference : reference;
        const Quat* head_carry =
            head_carry_quat(base, rest, face_ref, rig->face.head, head_q) ? &head_q : nullptr;
        apply_face(base, rest, *rig, pose, head_carry, deltas);
        if (!pose.group_default(DetailGroup::Extras)) {
            const std::vector<Quat> carry = posed_carry(base, reference);
            apply_extras(rest, *rig, pose, carry, deltas);
        }
        apply_overrides(base, pose, deltas);
        apply_eyes(base, rest, *rig, pose, look, head_carry, deltas);
    } catch (...) {
        return pose_deltas(base, map, pose, reference);
    }
    return deltas;
}

}  // namespace dolly::rig
