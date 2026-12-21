#pragma once
#include <cmath>

namespace dolly {
inline bool capture_phase_advances(double previous, double phase) noexcept {
    return std::isfinite(phase) && phase >= 0 && phase > previous;
}
inline bool capture_video_phase(double previous, double phase, bool fixed_step, bool native_clock,
                                bool completed) noexcept {
    return capture_phase_advances(previous, phase) ||
           (!fixed_step && native_clock && !completed && std::isfinite(phase) && phase >= 0 &&
            phase == previous);
}

enum class CaptureImageAdmission { skip, capture, missing, inconsistent };
inline CaptureImageAdmission capture_image_admission(double previous, double phase,
                                                     bool image) noexcept {
    if (!capture_phase_advances(previous, phase))
        return image ? CaptureImageAdmission::inconsistent : CaptureImageAdmission::skip;
    return image ? CaptureImageAdmission::capture : CaptureImageAdmission::missing;
}
}
