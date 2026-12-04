#include "dolly_rig_morphs.hpp"

#include <algorithm>
#include <cmath>

namespace dolly::rig {
namespace {

struct MorphControlInfo {
    const char* name;
    bool sided;
};
constexpr MorphControlInfo kControls[kMorphControlCount] = {
    {"eyeClosedAndLidRaiser", true},
    {"eyeClosed", true},
    {"upperLidRaiser", true},
    {"innerBrowRaiser", true},
    {"outerBrowRaiser", true},
    {"browLowerer", true},
    {"innerBrowLowerer", true},
    {"squint", true},
    {"cheekRaiser", true},
    {"lipCornerPuller", true},
    {"lipCornerDepressor", true},
    {"lipStretcher", true},
    {"chinRaiser", true},
    {"upperLipRaiser", true},
    {"noseWrinkler", true},
    {"nostrilDilator", true},
    {"lipPuckerer", true},
    {"upperLipTightener", true},
    {"lowerLipTightener", true},
    {"upperLipForward", true},
    {"lowerLipForward", true},
    {"lowerLipDepressor", true},
    {"jawOpen", false},
    {"jawSuckAndThrust", false},
};

float pos(float v) noexcept { return v > 0.0f ? v : 0.0f; }
float neg(float v) noexcept { return v < 0.0f ? -v : 0.0f; }

}  // namespace

const char* morph_control_name(MorphControl control) noexcept {
    return std::size_t(control) < kMorphControlCount ? kControls[std::size_t(control)].name : "";
}

bool morph_control_sided(MorphControl control) noexcept {
    return std::size_t(control) < kMorphControlCount && kControls[std::size_t(control)].sided;
}

MorphRig::MorphRig() noexcept {
    for (auto& row : index)
        row[0] = row[1] = -1;
}

MorphRig build_morph_rig(const std::vector<FlexControllerDesc>& controllers) {
    MorphRig rig;
    if (controllers.empty() || controllers.size() > kMaxMorphControllers)
        return rig;
    for (const FlexControllerDesc& c : controllers)
        if (!std::isfinite(c.min_val) || !std::isfinite(c.max_val) || c.min_val > c.max_val)
            return rig;
    rig.controllers = controllers;
    for (std::size_t i = 0; i < controllers.size(); ++i) {
        const std::string& name = controllers[i].name;
        for (std::size_t k = 0; k < kMorphControlCount; ++k) {
            const MorphControlInfo& info = kControls[k];
            if (!info.sided) {
                if (name == info.name && rig.index[k][0] < 0)
                    rig.index[k][0] = int(i);
                continue;
            }
            const std::size_t n = std::char_traits<char>::length(info.name);
            if (name.size() != n + 1 || name.compare(0, n, info.name) != 0)
                continue;
            const int side = name.back() == 'L' ? 0 : name.back() == 'R' ? 1 : -1;
            if (side >= 0 && rig.index[k][side] < 0)
                rig.index[k][side] = int(i);
        }
    }
    using C = MorphControl;
    const auto any = [&rig](std::initializer_list<C> list) {
        for (C c : list)
            if (rig.has(c))
                return true;
        return false;
    };
    if (any({C::EyeClosedAndLidRaiser, C::EyeClosed}))
        rig.features |= kFeatureBlink;
    if (any({C::InnerBrowRaiser, C::OuterBrowRaiser, C::BrowLowerer, C::InnerBrowLowerer}))
        rig.features |= kFeatureBrows;
    if (any({C::LipCornerPuller, C::LipCornerDepressor, C::LipStretcher}))
        rig.features |= kFeatureSmile;
    if (any({C::Squint, C::CheekRaiser}))
        rig.features |= kFeatureSquint;
    if (any({C::NoseWrinkler, C::NostrilDilator}))
        rig.features |= kFeatureNose;
    if (any({C::LipPuckerer, C::UpperLipTightener, C::LowerLipTightener, C::UpperLipForward,
             C::LowerLipForward, C::LowerLipDepressor, C::UpperLipRaiser}))
        rig.features |= kFeatureLips;
    if (any({C::JawOpen}))
        rig.features |= kFeatureJaw;
    if (!rig.features)
        rig.controllers.clear();
    return rig;
}

void solve_morph_weights(const MorphRig& rig, const Pose& pose, std::vector<float>& out) {
    solve_morph_weights(rig, face_channels(pose), out);
}

void solve_morph_weights(const MorphRig& rig, const FaceChannels& c, std::vector<float>& out) {
    out.assign(rig.controllers.size(), 0.0f);
    if (!rig.usable())
        return;
    using C = MorphControl;
    float v[kMorphControlCount][2]{};
    const auto both = [&v](C control, float value) {
        v[std::size_t(control)][0] += value;
        v[std::size_t(control)][1] += value;
    };
    const bool puller = rig.has(C::LipCornerPuller);
    const bool inner_lowerer = rig.has(C::InnerBrowLowerer);
    const bool lowerer = rig.has(C::BrowLowerer);
    for (int s = 0; s < 2; ++s) {
        const auto set = [&v, s](C control, float value) { v[std::size_t(control)][s] += value; };
        // Eyes: Blink closes (below 0 opens wide); eyes-wide squint opens too.
        const float wide = neg(c.blink[s]) + 0.5f * neg(c.squint[s]);
        set(C::EyeClosedAndLidRaiser, wide - pos(c.blink[s]));
        set(C::EyeClosed, pos(c.blink[s]));
        set(C::UpperLidRaiser, wide);
        set(C::Squint, pos(c.squint[s]));
        set(C::CheekRaiser, c.cheek[s] + 0.5f * pos(c.smile[s]) + 0.3f * pos(c.squint[s]));
        // Brows: up raises the whole brow; Tilt raises the inner (above 0)
        // or the outer (below 0) half; down lowers it, the inner half most.
        set(C::InnerBrowRaiser, pos(c.brows[s]) + pos(c.tilt));
        set(C::OuterBrowRaiser, pos(c.brows[s]) + neg(c.tilt));
        if (lowerer && inner_lowerer) {
            set(C::BrowLowerer, neg(c.brows[s]));
            set(C::InnerBrowLowerer, neg(c.tilt));
        } else {
            const float down = neg(c.brows[s]) + 0.6f * neg(c.tilt);
            set(lowerer ? C::BrowLowerer : C::InnerBrowLowerer, down);
        }
        // Mouth corners: a model without a corner puller smiles by stretching
        // the lips with a slight chin raise.
        if (puller) {
            set(C::LipCornerPuller, pos(c.smile[s]));
        } else {
            set(C::LipStretcher, 0.8f * pos(c.smile[s]));
            set(C::ChinRaiser, 0.25f * pos(c.smile[s]));
        }
        if (rig.has(C::LipCornerDepressor))
            set(C::LipCornerDepressor, neg(c.smile[s]));
        else
            set(C::LowerLipDepressor, 0.4f * neg(c.smile[s]));
    }
    // Centre channels reach both sides.
    both(C::LipStretcher, neg(c.pucker));
    both(C::LipPuckerer, pos(c.pucker));
    both(C::UpperLipForward, 0.6f * pos(c.pucker));
    both(C::LowerLipForward, 0.6f * pos(c.pucker));
    both(C::UpperLipRaiser, pos(c.upper_lip) + 0.6f * c.sneer);
    both(C::NoseWrinkler, c.sneer);
    both(C::NostrilDilator, (rig.has(C::NoseWrinkler) ? 0.5f : 0.8f) * c.sneer);
    if (rig.has(C::UpperLipTightener) || rig.has(C::LowerLipTightener)) {
        both(C::UpperLipTightener, c.press);
        both(C::LowerLipTightener, c.press);
    } else {
        both(C::ChinRaiser, 0.3f * c.press);
    }
    both(C::LowerLipDepressor, pos(c.lower_lip));
    both(C::ChinRaiser, c.chin + 0.5f * neg(c.lower_lip));
    v[std::size_t(C::JawOpen)][0] = c.jaw;
    v[std::size_t(C::JawSuckAndThrust)][0] = 0.0f;
    for (std::size_t k = 0; k < kMorphControlCount; ++k)
        for (int s = 0; s < 2; ++s) {
            const int i = rig.index[k][s];
            if (i < 0 || std::size_t(i) >= out.size())
                continue;
            const FlexControllerDesc& ctrl = rig.controllers[std::size_t(i)];
            const float value = std::isfinite(v[k][s]) ? v[k][s] : 0.0f;
            out[std::size_t(i)] = std::clamp(value, ctrl.min_val, ctrl.max_val);
        }
}

}  // namespace dolly::rig
