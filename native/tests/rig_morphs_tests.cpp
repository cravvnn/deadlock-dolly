// Face morphs: the flex controller lists of Billy (punkgoat, 30), Victor
// (frank, 28) and Rem (familiar_wip, 17) as compiled in build 6895's MRPH
// blocks, Deadman Danny's basis morphs (no FACS name, no feature), the
// neutral face, Blink, Surprised and Happy on each, range clamping, bad
// ranges, and the hybrid jaw: a jawOpen morph keeps the jaw bone from opening
// the mouth a second time while Jaw side still turns it.
#include "dolly_rig_expressions.hpp"
#include "dolly_rig_morphs.hpp"

#include <cmath>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace dolly::rig;

namespace {

int gChecks = 0;

void require(bool value, const std::string& message) {
    ++gChecks;
    if (!value)
        throw std::runtime_error(message);
}

std::vector<FlexControllerDesc> controllers(std::initializer_list<const char*> names) {
    std::vector<FlexControllerDesc> out;
    for (const char* name : names) {
        FlexControllerDesc d;
        d.name = name;
        const std::string n = name;
        // The bipolar controllers run -1..1, every other one 0..1.
        if (n.rfind("eyeClosedAndLidRaiser", 0) == 0 || n == "jawSuckAndThrust")
            d.min_val = -1.0f;
        out.push_back(d);
    }
    return out;
}

const std::vector<FlexControllerDesc>& billy() {
    static const auto list = controllers(
        {"outerBrowRaiserL", "outerBrowRaiserR", "browLowererL", "browLowererR",
         "eyeClosedAndLidRaiserL", "eyeClosedAndLidRaiserR", "nostrilDilatorL",
         "nostrilDilatorR", "upperLipRaiserL", "upperLipRaiserR", "upperLipForwardL",
         "upperLipForwardR", "lowerLipForwardL", "lowerLipForwardR", "lipStretcherL",
         "lipStretcherR", "chinRaiserL", "chinRaiserR", "jawOpen", "neckTightenerL",
         "neckTightenerR", "lipCornerDepressorL", "lipCornerDepressorR", "lipPuckererL",
         "lipPuckererR", "pupilDilate", "upperTeethUp", "upperTeethIn", "lowerTeethUp",
         "lowerTeethIn"});
    return list;
}
const std::vector<FlexControllerDesc>& victor() {
    static const auto list = controllers(
        {"jawOpen", "jawSuckAndThrust", "innerBrowRaiserL", "innerBrowRaiserR",
         "outerBrowRaiserL", "outerBrowRaiserR", "innerBrowLowererL", "innerBrowLowererR",
         "noseWrinklerL", "noseWrinklerR", "eyeClosedAndLidRaiserL", "eyeClosedAndLidRaiserR",
         "squintL", "squintR", "nostrilDilatorL", "nostrilDilatorR", "upperLipRaiserL",
         "upperLipRaiserR", "lipCornerPullerL", "lipCornerPullerR", "lipStretcherL",
         "lipStretcherR", "lowerLipDepressorL", "lowerLipDepressorR", "upperLipTightenerL",
         "lowerLipTightenerL", "upperLipTightenerR", "lowerLipTightenerR"});
    return list;
}
const std::vector<FlexControllerDesc>& rem() {
    static const auto list = controllers(
        {"jawOpen", "eyeClosedAndLidRaiserL", "eyeClosedAndLidRaiserR", "cheekRaiserL",
         "cheekRaiserR", "browLowererL", "browLowererR", "lipCornerPullerL", "lipCornerPullerR",
         "lipStretcherL", "lipStretcherR", "squintL", "squintR", "innerBrowRaiserL",
         "outerBrowRaiserL", "innerBrowRaiserR", "outerBrowRaiserR"});
    return list;
}

// The raw value of controller `name` in `weights`.
float value(const MorphRig& rig, const std::vector<float>& weights, const std::string& name) {
    for (std::size_t i = 0; i < rig.controllers.size(); ++i)
        if (rig.controllers[i].name == name)
            return weights.at(i);
    throw std::runtime_error("no controller " + name);
}

Pose preset_pose(FacePreset preset, int strength = 100) {
    Pose pose;
    pose.set_detail(Detail::FacePreset, int(preset));
    pose.set_detail(Detail::ExprStrength, strength);
    return pose;
}

void test_lists() {
    require(billy().size() == 30 && victor().size() == 28 && rem().size() == 17,
            "controller counts as compiled");
    const MorphRig b = build_morph_rig(billy());
    const MorphRig v = build_morph_rig(victor());
    const MorphRig r = build_morph_rig(rem());
    for (const MorphRig* rig : {&b, &v, &r})
        require(rig->usable() && rig->has_jaw() &&
                    (rig->features & kFeatureBlink) && (rig->features & kFeatureBrows) &&
                    (rig->features & kFeatureSmile) && (rig->features & kFeatureJaw),
                "every FACS hero blinks, moves brows, smiles and opens the jaw");
    require((v.features & kFeatureNose) && (v.features & kFeatureSquint) &&
                (v.features & kFeatureLips),
            "Victor's nose, squint and lips");
    require((b.features & kFeatureNose) && (b.features & kFeatureLips) &&
                !(b.features & kFeatureSquint),
            "Billy's nostrils and lips, no squint");
    require((r.features & kFeatureSquint) && !(r.features & kFeatureNose) &&
                !(r.features & kFeatureLips),
            "Rem's squint and cheeks, no nose or lip controls");
    require(has_face_presets(b.features) && has_face_presets(v.features) &&
                has_face_presets(r.features),
            "the expression presets light up");
    require(b.index[std::size_t(MorphControl::EyeClosedAndLidRaiser)][0] == 4 &&
                b.index[std::size_t(MorphControl::EyeClosedAndLidRaiser)][1] == 5,
            "sided controls map by L / R");
    require(!b.has(MorphControl::LipCornerPuller) && v.has(MorphControl::LipCornerPuller),
            "Billy has no corner puller");

    // Deadman Danny's basis morphs and single body morphs carry no FACS name.
    std::vector<FlexControllerDesc> danny;
    for (int i = 0; i < 24; ++i)
        danny.push_back({"basis_" + std::to_string(i), 0.0f, 1.0f});
    const MorphRig d = build_morph_rig(danny);
    require(d.features == 0 && !d.usable() && !d.has_jaw(), "basis morphs map nothing");
    std::vector<float> out;
    solve_morph_weights(d, preset_pose(FacePreset::Happy), out);
    require(out.empty(), "an unusable rig solves nothing");
    for (const char* body : {"sitting_pose", "shrink"})
        require(build_morph_rig({{body, 0.0f, 1.0f}}).features == 0, "a body morph is no face");
    // Bad tables map nothing.
    require(!build_morph_rig({{"jawOpen", 1.0f, 0.0f}}).usable(), "min > max");
    require(!build_morph_rig({{"jawOpen", 0.0f, NAN}}).usable(), "a non-finite range");
    require(!build_morph_rig({}).usable(), "no controllers");
    std::vector<FlexControllerDesc> huge(kMaxMorphControllers + 1, {"jawOpen", 0.0f, 1.0f});
    require(!build_morph_rig(huge).usable(), "too many controllers");
    // Names are exact.
    require(!build_morph_rig({{"jawopen", 0.0f, 1.0f}}).usable() &&
                !build_morph_rig({{"squintX", 0.0f, 1.0f}}).usable() &&
                !build_morph_rig({{"squint", 0.0f, 1.0f}}).usable(),
            "case, side letter and the side are exact");
}

void test_solve() {
    for (const auto* list : {&billy(), &victor(), &rem()}) {
        const MorphRig rig = build_morph_rig(*list);
        std::vector<float> out;
        solve_morph_weights(rig, Pose{}, out);
        bool zero = out.size() == list->size();
        for (float w : out)
            zero = zero && w == 0.0f;
        require(zero, "a neutral face is all zeros");

        Pose blink;
        blink.set_detail(Detail::Blink, 100);
        solve_morph_weights(rig, blink, out);
        require(value(rig, out, "eyeClosedAndLidRaiserL") == -1.0f &&
                    value(rig, out, "eyeClosedAndLidRaiserR") == -1.0f,
                "Blink closes both eyes (negative)");

        solve_morph_weights(rig, preset_pose(FacePreset::Surprised), out);
        require(value(rig, out, "eyeClosedAndLidRaiserL") > 0.5f &&
                    value(rig, out, "eyeClosedAndLidRaiserR") > 0.5f,
                "Surprised opens the eyes wide (positive)");
        require(std::fabs(value(rig, out, "jawOpen") - 0.45f) < 1e-5f, "Surprised drops the jaw");
        require(value(rig, out, "outerBrowRaiserL") > 0.8f && value(rig, out, "outerBrowRaiserR") > 0.8f,
                "Surprised raises the brows");
        if (rig.has(MorphControl::InnerBrowRaiser))
            require(value(rig, out, "innerBrowRaiserL") > 0.8f, "and the inner brows");

        solve_morph_weights(rig, preset_pose(FacePreset::Happy), out);
        if (rig.has(MorphControl::LipCornerPuller)) {
            require(std::fabs(value(rig, out, "lipCornerPullerL") - 0.8f) < 1e-5f &&
                        std::fabs(value(rig, out, "lipCornerPullerR") - 0.8f) < 1e-5f,
                    "Happy pulls the corners");
            require(value(rig, out, "lipStretcherL") == 0.0f, "a smile does not stretch");
        } else {
            require(value(rig, out, "lipStretcherL") > 0.5f && value(rig, out, "lipStretcherR") > 0.5f &&
                        value(rig, out, "chinRaiserL") > 0.0f &&
                        value(rig, out, "chinRaiserL") < 0.3f,
                    "Billy smiles by stretching with a slight chin raise");
        }
        if (rig.has(MorphControl::CheekRaiser))
            require(value(rig, out, "cheekRaiserL") > 0.5f, "Happy lifts the cheeks");

        // Half strength halves a recipe value.
        solve_morph_weights(rig, preset_pose(FacePreset::Surprised, 50), out);
        require(std::fabs(value(rig, out, "jawOpen") - 0.225f) < 1e-5f, "strength scales");
    }
    // A frown uses the corner depressor where the model has one.
    const MorphRig b = build_morph_rig(billy());
    Pose frown;
    frown.set_detail(Detail::Smile, -100);
    std::vector<float> out;
    solve_morph_weights(b, frown, out);
    require(value(b, out, "lipCornerDepressorL") == 1.0f && value(b, out, "lipStretcherL") == 0.0f,
            "a negative smile frowns");
    // Unmapped controllers stay 0 whatever the face does.
    solve_morph_weights(b, preset_pose(FacePreset::Shout), out);
    for (const char* idle : {"neckTightenerL", "pupilDilate", "upperTeethUp", "lowerTeethIn"})
        require(value(b, out, idle) == 0.0f, std::string(idle) + " stays 0");
    const MorphRig v = build_morph_rig(victor());
    solve_morph_weights(v, preset_pose(FacePreset::Shout), out);
    require(value(v, out, "jawSuckAndThrust") == 0.0f, "no channel thrusts the jaw");
    require(value(v, out, "noseWrinklerL") > 0.0f && value(v, out, "upperLipRaiserL") > 0.5f,
            "Shout sneers and raises the upper lip");

    // Each value is clamped to its controller's own range.
    FaceChannels c;
    c.blink[0] = c.blink[1] = -1.0f;
    c.squint[0] = c.squint[1] = -1.0f;  // eyes wide twice over
    c.jaw = 1.0f;
    std::vector<FlexControllerDesc> narrow = victor();
    for (auto& d : narrow)
        if (d.name == "jawOpen")
            d.max_val = 0.6f;
    const MorphRig n = build_morph_rig(narrow);
    solve_morph_weights(n, c, out);
    require(value(n, out, "eyeClosedAndLidRaiserL") == 1.0f, "clamped to max");
    require(value(n, out, "jawOpen") == 0.6f, "clamped to the controller's own max");
    narrow[0].min_val = 0.25f;  // jawOpen at least 0.25
    const MorphRig floor = build_morph_rig(narrow);
    solve_morph_weights(floor, FaceChannels{}, out);
    require(value(floor, out, "jawOpen") == 0.25f, "clamped to the controller's own min");
}

// FaceLR: a captured wink, half smirk, single brow and sided cheek drive the
// left and right controllers apart; the lips split into raise / press and
// depress / chin raise.
void test_face_lr() {
    Pose wink;
    wink.set_detail(Detail::Blink, 50);
    wink.set_detail(Detail::BlinkDelta, 50);
    const FaceChannels w = face_channels(wink);
    require(w.blink[0] == 1.0f && w.blink[1] == 0.0f, "blink 50 + delta 50: a crisp left wink");
    Pose right;
    right.set_detail(Detail::Blink, 50);
    right.set_detail(Detail::BlinkDelta, -50);
    const FaceChannels r = face_channels(right);
    require(r.blink[0] == 0.0f && r.blink[1] == 1.0f, "a negative delta winks the right eye");
    Pose clamp;
    clamp.set_detail(Detail::Blink, 100);
    clamp.set_detail(Detail::BlinkDelta, 100);
    const FaceChannels k = face_channels(clamp);
    require(k.blink[0] == 1.0f && k.blink[1] == 0.0f, "per-side blink stays in -1..1");

    const MorphRig rig = build_morph_rig(rem());
    Pose smirk;
    smirk.set_detail(Detail::Smile, 40);
    smirk.set_detail(Detail::SmileDelta, 40);
    smirk.set_detail(Detail::BrowsDelta, 60);
    smirk.set_detail(Detail::CheekR, 70);
    std::vector<float> out;
    solve_morph_weights(rig, smirk, out);
    require(std::fabs(value(rig, out, "lipCornerPullerL") - 0.8f) < 1e-5f &&
                value(rig, out, "lipCornerPullerR") == 0.0f,
            "a half smirk pulls one corner");
    require(value(rig, out, "outerBrowRaiserL") > 0.5f && value(rig, out, "outerBrowRaiserR") == 0.0f,
            "a single brow raise");
    require(value(rig, out, "cheekRaiserR") > value(rig, out, "cheekRaiserL"),
            "the right cheek raises on its own");
    Pose sym;
    sym.set_detail(Detail::Blink, 100);
    solve_morph_weights(rig, sym, out);
    require(value(rig, out, "eyeClosedAndLidRaiserL") == value(rig, out, "eyeClosedAndLidRaiserR"),
            "zero deltas stay symmetric");
    Pose wink_m;
    wink_m.set_detail(Detail::Blink, 50);
    wink_m.set_detail(Detail::BlinkDelta, 50);
    solve_morph_weights(rig, wink_m, out);
    require(value(rig, out, "eyeClosedAndLidRaiserL") == -1.0f &&
                value(rig, out, "eyeClosedAndLidRaiserR") == 0.0f,
            "the wink reaches the eyelid controllers");

    Pose lips;
    lips.set_detail(Detail::UpperLip, 60);
    lips.set_detail(Detail::LowerLip, -40);
    FaceChannels c = face_channels(lips);
    require(std::fabs(c.upper_lip - 0.6f) < 1e-5f && c.press == 0.0f &&
                std::fabs(c.chin - 0.4f) < 1e-5f && c.lower_lip == 0.0f,
            "upper lip raises, lower lip below 0 raises the chin");
    lips.set_detail(Detail::UpperLip, -30);
    lips.set_detail(Detail::LowerLip, 50);
    c = face_channels(lips);
    require(std::fabs(c.press - 0.3f) < 1e-5f && c.upper_lip == 0.0f &&
                std::fabs(c.lower_lip - 0.5f) < 1e-5f && c.chin == 0.0f,
            "upper lip below 0 presses, lower lip depresses");
    const MorphRig v = build_morph_rig(victor());
    solve_morph_weights(v, lips, out);
    require(value(v, out, "upperLipTightenerL") > 0.0f && value(v, out, "lowerLipDepressorL") > 0.0f,
            "press and depress reach Victor's controllers");

    // The FaceLR row round-trips through DLYRIG01.
    Pose all;
    for (std::size_t d = std::size_t(Detail::BlinkDelta); d < kDetailCount; ++d)
        all.set_detail(Detail(d), float(detail_info(Detail(d)).min));
    float row[3]{};
    require(encode_detail_row(all, DetailGroup::FaceLR, row), "encode a FaceLR row");
    Pose back;
    DetailGroup g{};
    require(decode_detail_row(row, back, &g) && g == DetailGroup::FaceLR && back.details == all.details,
            "decode a FaceLR row");
    require(std::string(detail_info(Detail::LowerLip).id) == "lower_lip" && kDetailCount == 40 &&
                kDetailGroups == 5,
            "five groups of eight, ids stable");
    // B09: FaceLR wire op (7) must never collide with kDetailLookTarget (4).
    require(detail_group_wire_op(DetailGroup::FaceLR) == kDetailFaceLR &&
                kDetailFaceLR != kDetailLookTarget && kDetailFaceLR == 7,
            "FaceLR wire op is 7 and distinct from LookTarget (4)");
    DetailGroup decoded_group{};
    require(wire_op_to_detail_group(double(kDetailFaceLR), decoded_group) &&
                decoded_group == DetailGroup::FaceLR,
            "wire op 7 decodes back to DetailGroup::FaceLR");
    require(!wire_op_to_detail_group(double(kDetailLookTarget), decoded_group),
            "wire op 4 is reserved for LookTarget and rejected as a detail group");
}

// A head with two eyes and a jaw: the jaw bone opens with Jaw unless the
// jawOpen morph does it; Jaw side still turns the bone.
void test_hybrid_jaw() {
    Skeleton s;
    const auto bone = [&s](const char* name, int parent, float x, float y, float z) {
        s.names.push_back(name);
        s.parents.push_back(std::int16_t(parent));
        BoneTransform t;
        t.position[0] = x;
        t.position[1] = y;
        t.position[2] = z;
        s.bind_local.push_back(t);
        return int(s.names.size() - 1);
    };
    const int pelvis = bone("pelvis", -1, 0, 0, 40);
    const int spine = bone("spine_0", pelvis, 0, 0, 10);
    const int spine1 = bone("spine_1", spine, 0, 0, 10);
    const int spine2 = bone("spine_2", spine1, 0, 0, 10);
    const int neck = bone("neck_0", spine2, 0, 0, 8);
    const int head = bone("head", neck, 0, 0, 6);
    bone("eye_0_L", head, 4, 2, 4);
    bone("eye_0_R", head, 4, -2, 4);
    const int jaw = bone("jaw_0", head, 1, 0, -1);
    bone("jaw_end", jaw, 4, 0, -3);
    for (const char* side : {"l", "r"}) {
        const float y = side[0] == 'l' ? 6.0f : -6.0f;
        const int clav = bone((std::string("clavicle_") + side).c_str(), spine2, 0, y * 0.5f, 6);
        const int upper = bone((std::string("arm_upper_") + side).c_str(), clav, 0, y, 0);
        const int lower = bone((std::string("arm_lower_") + side).c_str(), upper, 0, y * 2, 0);
        bone((std::string("hand_") + side).c_str(), lower, 0, y * 2, 0);
        const int thigh = bone((std::string("leg_upper_") + side).c_str(), pelvis, 0, y * 0.6f, -4);
        const int calf = bone((std::string("leg_lower_") + side).c_str(), thigh, 0, 0, -18);
        bone((std::string("ankle_") + side).c_str(), calf, 0, 0, -18);
    }
    require(valid_skeleton(s), "test skeleton");
    const auto classes = classify(s);
    const RigMap map = build_rig_map(s, classes);
    require(map.riggable(), "test skeleton riggable");
    ExpressionRig rig = build_expression_rig(s, classes, map);
    require((rig.features & kFeatureJaw) && rig.face.jaw == jaw, "jaw bone mapped");

    Pose open;
    open.set_detail(Detail::Jaw, 100);
    const auto turned = [&](const Pose& pose) {
        const std::vector<Quat> deltas = character_deltas(s, map, &rig, pose, nullptr);
        const Quat& q = deltas.at(std::size_t(jaw));
        return std::fabs(q.w) < 0.99999f;
    };
    require(turned(open), "a bone-only jaw opens with Jaw");
    const MorphRig morphs = build_morph_rig(victor());
    rig.morph_jaw = morphs.has_jaw();
    require(rig.morph_jaw && !turned(open), "the jawOpen morph keeps the jaw bone shut");
    std::vector<float> out;
    solve_morph_weights(morphs, open, out);
    require(value(morphs, out, "jawOpen") == 1.0f, "and opens the mouth itself");
    Pose side;
    side.set_detail(Detail::JawSide, 100);
    require(turned(side), "Jaw side still turns the bone");
    require(!face_live(open, rig).jaw && face_live(side, rig).jaw,
            "Freeze to pose follows the same split");
}

}  // namespace

int main() {
    try {
        test_lists();
        test_solve();
        test_hybrid_jaw();
        test_face_lr();
    } catch (const std::exception& e) {
        std::cerr << "rig_morphs_tests FAILED: " << e.what() << "\n";
        return 1;
    }
    std::printf("rig_morphs_tests passed (%d checks)\n", gChecks);
    return 0;
}
