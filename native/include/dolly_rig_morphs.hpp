#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "dolly_rig_expressions.hpp"
#include "dolly_rig_pose.hpp"

namespace dolly::rig {

struct FlexControllerDesc {
    std::string name;
    float min_val = 0.0f;
    float max_val = 1.0f;
};

enum class MorphControl : std::uint8_t {
    EyeClosedAndLidRaiser = 0,
    EyeClosed,
    UpperLidRaiser,
    InnerBrowRaiser,
    OuterBrowRaiser,
    BrowLowerer,
    InnerBrowLowerer,
    Squint,
    CheekRaiser,
    LipCornerPuller,
    LipCornerDepressor,
    LipStretcher,
    ChinRaiser,
    UpperLipRaiser,
    NoseWrinkler,
    NostrilDilator,
    LipPuckerer,
    UpperLipTightener,
    LowerLipTightener,
    UpperLipForward,
    LowerLipForward,
    LowerLipDepressor,
    JawOpen,
    JawSuckAndThrust,
    Count
};
inline constexpr std::size_t kMorphControlCount = std::size_t(MorphControl::Count);
const char* morph_control_name(MorphControl control) noexcept;
bool morph_control_sided(MorphControl control) noexcept;

inline constexpr std::size_t kMaxMorphControllers = 256;

struct MorphRig {
    std::vector<FlexControllerDesc> controllers;
    int index[kMorphControlCount][2];
    std::uint32_t features = 0;

    MorphRig() noexcept;
    bool has(MorphControl control) const noexcept {
        return index[std::size_t(control)][0] >= 0 || index[std::size_t(control)][1] >= 0;
    }
    bool usable() const noexcept { return features != 0 && !controllers.empty(); }
    // The jaw opens through the jawOpen morph: the jaw bone must not open too.
    bool has_jaw() const noexcept { return usable() && has(MorphControl::JawOpen); }
};

MorphRig build_morph_rig(const std::vector<FlexControllerDesc>& controllers);

void solve_morph_weights(const MorphRig& rig, const Pose& pose, std::vector<float>& out);
void solve_morph_weights(const MorphRig& rig, const FaceChannels& channels,
                         std::vector<float>& out);

}
