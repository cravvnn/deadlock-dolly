#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dolly {

// X, Y, Z, pitch, yaw, roll, aspect ratio. Angles are degrees, continuously
// unwrapped exactly as authored by the Python editor's evaluator.
using CameraPose = std::array<double, 7>;

// Camera key segment eases (path.Keyframe ease / ease_bezier). The u32 ease
// word: 0 not authored, kCameraEasePreset | preset (0 Linear, 1 Easy Ease,
// 2 Step), or a DLYANM01 Bezier word (bit 31 set, bit 30 clear; x1 bits 0..6
// k / 127, y1 7..14 (k - 64) / 127, x2 15..21, y2 22..29).
inline constexpr std::uint32_t kCameraEasePreset = 0x40000000u;
inline constexpr std::uint32_t kCameraEaseBezier = 0x80000000u;
struct CameraEase {
    double x1 = 1.0 / 3.0, y1 = 0.0, x2 = 2.0 / 3.0, y2 = 1.0;
};
// True for 0, a preset word or a Bezier word.
bool valid_camera_ease_word(std::uint32_t word) noexcept;
// The handles of a Bezier word (false for any other word).
bool camera_ease_handles(std::uint32_t word, CameraEase& out) noexcept;
// The Bezier word of handles clamped onto the wire grid (x 0..1, y -0.5..1.5).
std::uint32_t camera_ease_word(double x1, double y1, double x2, double y2) noexcept;
// The grid handles of Linear (1/3, 1/3, 2/3, 2/3) and Easy Ease (1/3, 0, 2/3, 1).
CameraEase camera_ease_preset(unsigned preset) noexcept;
// The handles a key's outgoing segment draws with: its custom Bezier, else
// Linear's for a Linear key, else Easy Ease's (Step and an unauthored key).
CameraEase camera_ease_shown(std::uint32_t word) noexcept;
// Progress at segment time u (0..1) of the cubic Bezier (0, 0), (x1, y1),
// (x2, y2), (1, 1): x(t) = u by Newton steps with a bisection fallback,
// exactly like anim_timeline.bezier_ease.
double camera_bezier_ease(double x1, double y1, double x2, double y2, double u) noexcept;
// A segment's eased progress for an ease word: Step 0 before u = 1, Linear u,
// a Bezier its curve; an unauthored word (0) returns u.
double camera_ease_progress(std::uint32_t word, double u) noexcept;

class NativePath {
public:
    static constexpr std::size_t max_camera_keys = 4096;
    static constexpr std::size_t header_bytes = 160;
    static constexpr std::size_t segment_bytes = 296;
    static constexpr std::size_t lens_header_bytes = 176, lens_segment_bytes = 336;
    static constexpr std::size_t max_bytes =
        lens_header_bytes + (max_camera_keys - 1) * lens_segment_bytes;

    // Load once on the non-render thread. Failure leaves a previous valid
    // object untouched. Publish a successful object immutably to the view
    // callback; load/evaluate must not run concurrently on the same object.
    bool load(const void* data, std::size_t bytes, std::string& error);

    // Binary search and polynomial evaluation only: no allocation, lock,
    // engine call, derivative calculation, or external clock access.
    // A zero lens scale means a legacy path with no captured lens metadata.
    bool evaluate(double shot_seconds, CameraPose& out,
                  double* lens_scale = nullptr) const noexcept;
    double duration() const noexcept { return duration_; }
    bool empty() const noexcept { return !loaded_; }

private:
    struct Channel {
        std::uint32_t kind = 0;
        std::uint32_t flags = 0;
        double left = 0;
        double right = 0;
        double left_derivative = 0;
        double right_derivative = 0;
    };
    struct Segment {
        double begin = 0;
        double end = 0;
        std::array<Channel, 8> channels{};
    };

    bool loaded_ = false;
    double duration_ = 0;
    double first_time_ = 0;
    double last_time_ = 0;
    std::array<double, 8> first_{};
    std::array<double, 8> last_{};
    std::vector<Segment> segments_;
};

} // namespace dolly
