#include "dolly_path.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <limits>
#include <utility>

namespace dolly {
namespace {

static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559,
              "Dolly path format requires IEEE-754 binary64");

class Reader {
public:
    explicit Reader(const void* data) : cursor_(static_cast<const std::uint8_t*>(data)) {}

    std::uint32_t u32() noexcept {
        std::uint32_t value = 0;
        for (unsigned i = 0; i != 4; ++i)
            value |= std::uint32_t(*cursor_++) << (i * 8);
        return value;
    }
    double number() noexcept {
        std::uint64_t bits = 0;
        for (unsigned i = 0; i != 8; ++i)
            bits |= std::uint64_t(*cursor_++) << (i * 8);
        double value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }
    void skip(std::size_t bytes) noexcept { cursor_ += bytes; }

private:
    const std::uint8_t* cursor_;
};

template <std::size_t N> bool finite_pose(const std::array<double, N>& pose) noexcept {
    for (double value : pose)
        if (!std::isfinite(value))
            return false;
    return true;
}

std::uint32_t grid_x(double x) noexcept {
    return std::uint32_t(std::min(127.0, std::max(0.0, std::floor(std::min(1.0, std::max(0.0, x)) *
                                                                         127.0 + 0.5))));
}
std::uint32_t grid_y(double y) noexcept {
    return std::uint32_t(std::min(
        254.0, std::max(1.0, std::floor(std::min(1.5, std::max(-0.5, y)) * 127.0 + 64.5))));
}
double from_grid_x(std::uint32_t k) noexcept { return double(k) / 127.0; }
double from_grid_y(std::uint32_t k) noexcept { return (double(k) - 64.0) / 127.0; }

// A kind 3 channel at piece time u: the source segment's ease restricted to
// [u0, u1] and rescaled onto the piece's endpoints. Framing/lens channels clamp
// ease progress to [0, 1] so overshoot handles keep aspect_ratio and lens_scale
// within their valid bounds.
double eased_value(std::uint32_t word, double left, double right, double u0, double u1,
                   double u, bool clamp_unit) noexcept {
    CameraEase ease;
    if (!camera_ease_handles(word, ease))
        return left;
    auto eval = [&](double t) noexcept {
        const double v = camera_bezier_ease(ease.x1, ease.y1, ease.x2, ease.y2, t);
        return clamp_unit ? std::min(1.0, std::max(0.0, v)) : v;
    };
    const double b0 = eval(u0);
    const double b1 = eval(u1);
    if (std::abs(b1 - b0) <= 1e-12)
        return left;
    const double bu = eval(u0 + u * (u1 - u0));
    return left + (right - left) * (bu - b0) / (b1 - b0);
}

} // namespace

bool valid_camera_ease_word(std::uint32_t word) noexcept {
    if (!word)
        return true;
    if ((word & 0xC0000000u) == kCameraEaseBezier)
        return true;
    return (word & 0xC0000000u) == kCameraEasePreset && (word & 0x3FFFFFFFu) < 3u;
}

bool camera_ease_handles(std::uint32_t word, CameraEase& out) noexcept {
    if ((word & 0xC0000000u) != kCameraEaseBezier)
        return false;
    out.x1 = from_grid_x(word & 0x7Fu);
    out.y1 = from_grid_y((word >> 7) & 0xFFu);
    out.x2 = from_grid_x((word >> 15) & 0x7Fu);
    out.y2 = from_grid_y((word >> 22) & 0xFFu);
    return true;
}

std::uint32_t camera_ease_word(double x1, double y1, double x2, double y2) noexcept {
    if (!std::isfinite(x1) || !std::isfinite(y1) || !std::isfinite(x2) || !std::isfinite(y2)) {
        x1 = y1 = 1.0 / 3.0;
        x2 = y2 = 2.0 / 3.0;
    }
    return kCameraEaseBezier | grid_x(x1) | (grid_y(y1) << 7) | (grid_x(x2) << 15) |
           (grid_y(y2) << 22);
}

CameraEase camera_ease_preset(unsigned preset) noexcept {
    CameraEase ease;
    camera_ease_handles(preset == 0 ? camera_ease_word(1.0 / 3.0, 1.0 / 3.0, 2.0 / 3.0, 2.0 / 3.0)
                                    : camera_ease_word(1.0 / 3.0, 0.0, 2.0 / 3.0, 1.0),
                        ease);
    return ease;
}

CameraEase camera_ease_shown(std::uint32_t word) noexcept {
    CameraEase ease;
    if (camera_ease_handles(word, ease))
        return ease;
    return camera_ease_preset(word == (kCameraEasePreset | 0u) ? 0u : 1u);
}

double camera_bezier_ease(double x1, double y1, double x2, double y2, double u) noexcept {
    if (!std::isfinite(u))
        return 0.0;
    u = std::min(1.0, std::max(0.0, u));
    x1 = std::min(1.0, std::max(0.0, std::isfinite(x1) ? x1 : 0.0));
    x2 = std::min(1.0, std::max(0.0, std::isfinite(x2) ? x2 : 1.0));
    if (!std::isfinite(y1))
        y1 = 0.0;
    if (!std::isfinite(y2))
        y2 = 1.0;
    auto curve = [](double p1, double p2, double t) {
        const double v = 1.0 - t;
        return 3.0 * v * v * t * p1 + 3.0 * v * t * t * p2 + t * t * t;
    };
    auto slope = [](double p1, double p2, double t) {
        const double v = 1.0 - t;
        return 3.0 * v * v * p1 + 6.0 * v * t * (p2 - p1) + 3.0 * t * t * (1.0 - p2);
    };
    constexpr double kEpsilon = 1e-9;
    double t = u;
    bool solved = false;
    for (int step = 0; step < 8; ++step) {
        const double error = curve(x1, x2, t) - u;
        if (std::abs(error) < kEpsilon) {
            solved = true;
            break;
        }
        const double d = slope(x1, x2, t);
        if (std::abs(d) < 1e-6)
            break;
        t -= error / d;
        if (t < 0.0 || t > 1.0)
            break;
    }
    if (!solved) {
        double low = 0.0, high = 1.0;
        t = u;
        for (int step = 0; step < 60; ++step) {
            const double x = curve(x1, x2, t);
            if (std::abs(x - u) < kEpsilon)
                break;
            if (x < u)
                low = t;
            else
                high = t;
            t = 0.5 * (low + high);
        }
    }
    return curve(y1, y2, t);
}

double camera_ease_progress(std::uint32_t word, double u) noexcept {
    if (!std::isfinite(u))
        return 0.0;
    u = std::min(1.0, std::max(0.0, u));
    CameraEase ease;
    if (camera_ease_handles(word, ease))
        return camera_bezier_ease(ease.x1, ease.y1, ease.x2, ease.y2, u);
    if (word == (kCameraEasePreset | 2u))
        return u >= 1.0 ? 1.0 : 0.0;
    if (word == (kCameraEasePreset | 1u)) {
        const CameraEase smooth = camera_ease_preset(1);
        return camera_bezier_ease(smooth.x1, smooth.y1, smooth.x2, smooth.y2, u);
    }
    return u;
}

bool NativePath::load(const void* data, std::size_t bytes, std::string& error) {
    error.clear();
    auto fail = [&error](const char* reason) {
        error = reason;
        return false;
    };
    if (!data || bytes < header_bytes || bytes > max_bytes)
        return fail("Native path has an invalid byte length");
    if (std::memcmp(data, "DLYPATH\0", 8) != 0)
        return fail("Native path magic does not match");
    Reader reader(data);
    reader.skip(8);
    const auto version = reader.u32();
    const auto count = reader.u32();
    const auto channels = reader.u32();
    const auto reserved = reader.u32();
    if (!((version == 1 && channels == 7) || (version == 2 && channels == 8)) || reserved != 0)
        return fail("Native path version, channel count, or reserved field is invalid");
    const auto header_size = version == 2 ? lens_header_bytes : header_bytes;
    const auto segment_size = version == 2 ? lens_segment_bytes : segment_bytes;
    if (count >= max_camera_keys || bytes != header_size + std::size_t(count) * segment_size)
        return fail("Native path segment count does not match its byte length");

    NativePath candidate;
    candidate.duration_ = reader.number();
    candidate.first_time_ = reader.number();
    candidate.last_time_ = reader.number();
    for (unsigned i = 0; i < channels; ++i)
        candidate.first_[i] = reader.number();
    for (unsigned i = 0; i < channels; ++i)
        candidate.last_[i] = reader.number();
    if (version == 2 && (candidate.first_[7] < .001 || candidate.first_[7] > 100 ||
                         candidate.last_[7] < .001 || candidate.last_[7] > 100))
        return fail("Native path lens is outside its supported range");
    if (!std::isfinite(candidate.duration_) || !std::isfinite(candidate.first_time_) ||
        !std::isfinite(candidate.last_time_) || candidate.first_time_ < 0 ||
        candidate.last_time_ < candidate.first_time_ ||
        candidate.duration_ < candidate.last_time_ || !finite_pose(candidate.first_) ||
        !finite_pose(candidate.last_))
        return fail("Native path header contains nonfinite or unordered values");
    if (count == 0 &&
        (candidate.first_time_ != candidate.last_time_ || candidate.first_ != candidate.last_))
        return fail("A single-key native path must have identical endpoints");

    try {
        candidate.segments_.reserve(count);
        auto previous = candidate.first_;
        double previous_time = candidate.first_time_;
        for (std::uint32_t index = 0; index < count; ++index) {
            Segment segment;
            segment.begin = reader.number();
            segment.end = reader.number();
            if (!std::isfinite(segment.begin) || !std::isfinite(segment.end) ||
                segment.begin != previous_time || segment.end <= segment.begin ||
                segment.end > candidate.last_time_)
                return fail("Native path segments are not ordered and contiguous");
            for (std::size_t channel_index = 0; channel_index < channels; ++channel_index) {
                Channel& channel = segment.channels[channel_index];
                channel.kind = reader.u32();
                channel.flags = reader.u32();
                channel.left = reader.number();
                channel.right = reader.number();
                channel.left_derivative = reader.number();
                channel.right_derivative = reader.number();
                const bool eased = channel.kind == 3;
                if (eased && ((channel.flags & 0xC0000000u) != kCameraEaseBezier ||
                              !std::isfinite(channel.left_derivative) ||
                              !std::isfinite(channel.right_derivative) ||
                              channel.left_derivative < 0 ||
                              channel.right_derivative <= channel.left_derivative ||
                              channel.right_derivative > 1))
                    return fail("Native path eased channel has an invalid ease or range");
                if (channel.kind > 3 || (!eased && channel.flags > 1) ||
                    !std::isfinite(channel.left) ||
                    !std::isfinite(channel.right) || !std::isfinite(channel.left_derivative) ||
                    !std::isfinite(channel.right_derivative) ||
                    channel.left != previous[channel_index])
                    return fail(
                        "Native path channel has invalid coefficients or disconnected endpoints");
                if (channel_index == 7 &&
                    ((!eased && channel.flags != 1) || channel.left < .001 || channel.left > 100 ||
                     channel.right < .001 || channel.right > 100))
                    return fail("Native path lens coefficients are invalid");
                previous[channel_index] = channel.right;
            }
            candidate.segments_.push_back(segment);
            previous_time = segment.end;
        }
        if (previous_time != candidate.last_time_ || previous != candidate.last_)
            return fail("Native path final segment does not match the final key");
    } catch (const std::exception&) {
        return fail("Could not allocate native camera path storage");
    }
    candidate.loaded_ = true;
    *this = std::move(candidate);
    return true;
}

bool NativePath::evaluate(double shot_seconds, CameraPose& out, double* lens_scale) const noexcept {
    if (!loaded_ || !std::isfinite(shot_seconds))
        return false;
    if (shot_seconds <= first_time_ || segments_.empty()) {
        std::copy_n(first_.begin(), out.size(), out.begin());
        if (lens_scale)
            *lens_scale = first_[7];
        return true;
    }
    if (shot_seconds >= last_time_) {
        std::copy_n(last_.begin(), out.size(), out.begin());
        if (lens_scale)
            *lens_scale = last_[7];
        return true;
    }
    // bisect_right on segment begin times makes a step channel switch at
    // the authored key itself, exactly like the editor's evaluator.
    std::size_t low = 0, high = segments_.size();
    while (low < high) {
        const std::size_t middle = low + (high - low) / 2;
        if (segments_[middle].begin <= shot_seconds)
            low = middle + 1;
        else
            high = middle;
    }
    const Segment& segment = segments_[low - 1];
    const double span = segment.end - segment.begin;
    const double u = (shot_seconds - segment.begin) / span;
    const double u2 = u * u, u3 = u * u * u;
    std::array<double, 8> result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
        const Channel& channel = segment.channels[i];
        double value = channel.left;
        if (channel.kind == 1) {
            value = (1 - u) * channel.left + u * channel.right;
        } else if (channel.kind == 2) {
            value =
                ((2 * u3 - 3 * u2 + 1) * channel.left +
                 (u3 - 2 * u2 + u) * span * channel.left_derivative +
                 (-2 * u3 + 3 * u2) * channel.right + (u3 - u2) * span * channel.right_derivative);
            if (!std::isfinite(value))
                value = (1 - u) * channel.left + u * channel.right;
            else if (channel.flags & 1)
                value = std::max(std::min(channel.left, channel.right),
                                 std::min(std::max(channel.left, channel.right), value));
        } else if (channel.kind == 3) {
            value = eased_value(channel.flags, channel.left, channel.right,
                                channel.left_derivative, channel.right_derivative, u, i >= 6);
        }
        if (!std::isfinite(value))
            return false;
        result[i] = value;
    }
    std::copy_n(result.begin(), out.size(), out.begin());
    if (lens_scale)
        *lens_scale = result[7];
    return true;
}

} // namespace dolly
