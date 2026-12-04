#pragma once
// Face morphs: a model's flex controllers (its MRPH FACS controls, Billy's,
// Victor's and Rem's) driven from the same face channels as the bone rigs.
//
// The engine already evaluates the model's flex rules (in-between shapes
// included) and composites the GPU morph atlas every frame from one raw
// value per flex controller. This module maps the controller names a model
// offers to Dolly's face channels (dolly_rig_expressions.hpp face_channels:
// the expression preset times Strength plus the manual sliders) and solves
// the raw controller values, each clamped to the controller's own range.
// A model whose controllers carry no FACS name (Deadman Danny's basis_0..23,
// Calico's sitting_pose, Pocket's shrink) maps nothing and offers no
// feature.
//
// Pure: no Windows, no engine, no I/O.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "dolly_rig_expressions.hpp"
#include "dolly_rig_pose.hpp"

namespace dolly::rig {

// One model flex controller as the engine lists it (name, range).
struct FlexControllerDesc {
    std::string name;
    float min_val = 0.0f;
    float max_val = 1.0f;
};

// The FACS controls a morph rig knows, per side where the face has two.
enum class MorphControl : std::uint8_t {
    EyeClosedAndLidRaiser = 0,  // bipolar: below 0 closes the eye, above 0 opens it wide
    EyeClosed,                  // the split pair a model may offer instead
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
    JawOpen,          // centre
    JawSuckAndThrust,  // centre, bipolar (no channel drives it: held at 0)
    Count
};
inline constexpr std::size_t kMorphControlCount = std::size_t(MorphControl::Count);
// The controller name of a control ("lipCornerPuller"; a sided control adds
// "L" or "R").
const char* morph_control_name(MorphControl control) noexcept;
// Whether a control comes in a left and a right controller.
bool morph_control_sided(MorphControl control) noexcept;

inline constexpr std::size_t kMaxMorphControllers = 256;

struct MorphRig {
    std::vector<FlexControllerDesc> controllers;
    // controller index of each control per side ([0] left, [1] right; a
    // centre control uses [0]); -1 when the model has none.
    int index[kMorphControlCount][2];
    // The face features the controllers can show (kFeature* bits).
    std::uint32_t features = 0;

    MorphRig() noexcept;
    bool has(MorphControl control) const noexcept {
        return index[std::size_t(control)][0] >= 0 || index[std::size_t(control)][1] >= 0;
    }
    // A controller maps to a face channel.
    bool usable() const noexcept { return features != 0 && !controllers.empty(); }
    // The jaw opens through the jawOpen morph: the jaw bone must not open too.
    bool has_jaw() const noexcept { return usable() && has(MorphControl::JawOpen); }
};

// Map the model's controllers by name (exact, case sensitive, as compiled).
// More than kMaxMorphControllers, a non-finite range or min > max maps
// nothing.
MorphRig build_morph_rig(const std::vector<FlexControllerDesc>& controllers);

// The raw value of every controller (out.size() == controllers.size()) for
// `pose`'s face channels, each clamped to its controller's range. A neutral
// face is all zeros; controllers no channel drives stay 0.
void solve_morph_weights(const MorphRig& rig, const Pose& pose, std::vector<float>& out);
// The same from solved channels (tests, and callers that already hold them).
void solve_morph_weights(const MorphRig& rig, const FaceChannels& channels,
                         std::vector<float>& out);

}  // namespace dolly::rig
