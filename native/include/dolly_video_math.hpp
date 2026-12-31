#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

namespace dolly::video {
inline std::wstring partial_path(const std::wstring& path) {
    const auto dot = path.find_last_of(L'.');
    const auto slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash))
        return path + L".partial";
    return path.substr(0, dot) + L".partial" + path.substr(dot);
}
// FFmpeg finalization after its input closes: the encoder tail and the MP4
// +faststart rewrite of a long take can take minutes on a slow disk. The wait
// continues while the child's I/O or CPU counters advance, ends after the idle
// limit without progress, and never exceeds the hard cap (desktop waits longer).
constexpr std::uint64_t kFinalizeIdleLimitMs = 30 * 1000;
constexpr std::uint64_t kFinalizeHardCapMs = 20 * 60 * 1000;
constexpr std::uint64_t kShutdownFinalizeMs = 120 * 1000;
struct FinalizeWatch {
    std::uint64_t deadline = 0, progressed = 0, activity = 0;
    void begin(std::uint64_t now, std::uint64_t counters) noexcept {
        deadline = now + kFinalizeHardCapMs;
        progressed = now;
        activity = counters;
    }
    // Brings the deadline forward to limit after since; never extends it.
    void cap(std::uint64_t since, std::uint64_t limit) noexcept {
        deadline = std::min(deadline, since + limit);
    }
    void next_child(std::uint64_t now, std::uint64_t counters) noexcept {
        progressed = now;
        activity = counters;
    }
    bool keep_waiting(std::uint64_t now, std::uint64_t counters) noexcept {
        if (counters != activity) {
            activity = counters;
            progressed = now;
        }
        return now - progressed < kFinalizeIdleLimitMs && now < deadline;
    }
};
// A pipe write to an FFmpeg that stopped reading never returns by itself, and
// a normal Finish does not end the children. Once a stop is requested, writes
// that complete no chunk for the stall limit end the take.
constexpr std::uint64_t kWriteStallLimitMs = 30 * 1000;
struct WriteStallWatch {
    std::uint64_t since = 0, progress = 0;
    bool armed = false;
    bool stalled(std::uint64_t now, bool stopping, std::uint64_t writes) noexcept {
        if (!stopping) {
            armed = false;
            return false;
        }
        if (!armed || writes != progress) {
            armed = true;
            since = now;
            progress = writes;
            return false;
        }
        return now - since >= kWriteStallLimitMs;
    }
};
// Fixed-step export holds the render thread until the encoder frees a queue
// slot. A slow disk or a busy software encoder can take seconds for one frame
// and still finish every frame, so the wait ends only when the writer makes no
// progress (no frame consumed, no pipe chunk written) for the stall limit.
// Stop, cancel and failure end the wait without this watch. The limit stays
// below the desktop's 15 s fixed-step rendered-view guard so a wedged writer is
// reported as the recording failure rather than as a lost camera.
constexpr std::uint64_t kQueueRoomStallLimitMs = 10 * 1000;
struct QueueRoomWatch {
    std::uint64_t since = 0, progress = 0;
    QueueRoomWatch(std::uint64_t now, std::uint64_t counters) noexcept
        : since(now), progress(counters) {}
    bool stalled(std::uint64_t now, std::uint64_t counters) noexcept {
        if (counters != progress) {
            progress = counters;
            since = now;
            return false;
        }
        return now - since >= kQueueRoomStallLimitMs;
    }
};
// Encoder children another thread may terminate, so a write blocked on an
// FFmpeg that stopped reading returns. The owner holds one lock around every
// call. A handle leaves the registry before its owner closes it, so stop()
// never terminates a closed or reused handle; after stop(), a late add() is
// terminated at once instead of escaping the stop.
template <class Handle, std::size_t Count> struct ChildRegistry {
    std::array<Handle, Count> slots{};
    bool stopped = false;
    template <class Kill> bool add(Handle child, Kill&& kill) {
        for (auto& slot : slots) {
            if (slot)
                continue;
            slot = child;
            if (stopped)
                kill(child);
            return true;
        }
        return false;
    }
    void remove(Handle child) noexcept {
        for (auto& slot : slots)
            if (slot == child)
                slot = Handle{};
    }
    template <class Kill> void stop(Kill&& kill) {
        stopped = true;
        for (const auto& slot : slots)
            if (slot)
                kill(slot);
    }
};
inline bool frame_admission_open(std::uint64_t submitted, std::uint32_t limit) noexcept {
    return !limit || submitted < limit;
}
constexpr double kDepthUnitMax = 8192.0;
inline std::uint16_t depth_gray16(float value, double max_units) noexcept {
    if (!std::isfinite(value) || value < 0)
        return 65535;
    const double clamped = std::clamp(double(value) / max_units, 0.0, 1.0);
    return static_cast<std::uint16_t>(std::lround(clamped * 65535.0));
}
inline std::uint64_t clock_units(std::uint64_t ticks, std::uint64_t frequency,
                                 std::uint64_t units) noexcept {
    if (!frequency)
        return 0;
    return ticks / frequency * units + ticks % frequency * units / frequency;
}
inline std::uint64_t final_sample_end(std::uint64_t previous_pts, std::uint32_t fixed_fps,
                                      std::uint64_t elapsed_pts) noexcept {
    if (!fixed_fps)
        return std::max(elapsed_pts, previous_pts + 1);
    const auto frame = clock_units(previous_pts, 10000000, fixed_fps);
    auto end = clock_units(frame + 1, fixed_fps, 10000000);
    if (end <= previous_pts)
        end = clock_units(frame + 2, fixed_fps, 10000000);
    return end;
}
// Real-time (non-fixed-step) CFR frame-hold count for FFmpeg rawvideo pipes.
// FFmpeg assigns constant frame duration 1/fps to every piped rawvideo frame.
// When the game renders slower than the target FPS or hitches, the next
// captured frame arrives with pts_100ns ahead of the next CFR slot
// (written_frames / fps). Adding 1 tick (100 ns) compensates for floor
// truncation when converting QPC ticks -> 100ns -> fps slot. Returns how many
// copies of the previous frame must be held before emitting the new frame so
// real-time duration and A/V sync stay exact.
inline std::uint32_t realtime_cfr_hold_count(std::uint64_t written_frames,
                                             std::uint64_t pts_100ns, std::uint32_t fps,
                                             std::uint32_t max_hold = 600u) noexcept {
    if (!written_frames || !fps || !max_hold)
        return 0u;
    const std::uint64_t adjusted =
        pts_100ns < (std::numeric_limits<std::uint64_t>::max)() ? pts_100ns + 1ull : pts_100ns;
    const std::uint64_t target_slot = clock_units(adjusted, 10000000ull, fps);
    if (target_slot <= written_frames)
        return 0u;
    const std::uint64_t gap = target_slot - written_frames;
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(gap, max_hold));
}
struct CaptureTrace {
    enum Outcome : unsigned { other, admitted, cadence_wait, repeated_phase, queue_full, count };
    struct Sample {
        std::uint64_t entry = 0, readback = 0, end = 0, missed = 0;
        double phase = 0;
        unsigned pending = 0;
        Outcome outcome = other;
    };
    std::array<Sample, 512> samples{};
    std::size_t size = 0;
    Sample* begin(bool enabled, double phase, std::uint64_t entry, unsigned pending) noexcept {
        if (!enabled || !std::isfinite(phase) || phase < 0 || size == samples.size())
            return nullptr;
        auto& sample = samples[size++];
        sample.entry = entry;
        sample.phase = phase;
        sample.pending = pending;
        return &sample;
    }
};
struct Cadence {
    std::uint64_t frequency = 1, start = 0, last_slot = 0;
    std::uint32_t fps = 30;
    bool started = false;
    bool sample(std::uint64_t now, std::uint64_t& pts, std::uint64_t& missed) noexcept {
        missed = 0;
        if (!started) {
            started = true;
            start = now;
            last_slot = 0;
            pts = 0;
            return true;
        }
        if (now < start)
            return false;
        const auto elapsed = now - start;
        const auto slot = clock_units(elapsed, frequency, fps);
        if (slot <= last_slot)
            return false;
        missed = slot - last_slot - 1;
        last_slot = slot;
        pts = clock_units(elapsed, frequency, 10000000);
        return true;
    }
};

struct ShotClockTrace {
    struct Sample {
        std::uint64_t frame = 0;
        double phase = 0;
        bool native = false;
    };
    std::array<Sample, 256> samples{};
    std::size_t count = 0;
    std::uint64_t native_frames = 0, fallback_frames = 0;
    void observe(std::uint64_t frame, double phase, bool native) noexcept {
        if (!std::isfinite(phase) || phase < 0)
            return;
        if (native)
            ++native_frames;
        else
            ++fallback_frames;
        if (count < samples.size())
            samples[count++] = {frame, phase, native};
    }
};

struct ShotRange {
    std::uint64_t first = 0, last = 0;
    double first_time = -1, last_time = -1;
    bool open() const noexcept { return first_time >= 0; }
    void observe(std::uint64_t frame, double replay_time) noexcept {
        if (!(replay_time >= 0))
            return;
        if (!open()) {
            first = last = frame;
            first_time = last_time = replay_time;
            return;
        }
        last = frame;
        last_time = replay_time;
    }
};

// Full-range SDR RGB to limited-range BT.709 NV12. Both rows and chroma
// samples stay top-down. RGB bytes are read explicitly; alpha is ignored.
// Width and height must be positive/even and both buffers suitably sized.
template <bool Rgba>
inline void rgb_to_nv12_impl(const std::uint8_t* source, std::size_t stride,
                             std::uint8_t* destination, std::uint32_t width,
                             std::uint32_t height) noexcept {
    constexpr unsigned kR = Rgba ? 0u : 2u;
    constexpr unsigned kB = Rgba ? 2u : 0u;
    auto* chroma = destination + std::size_t(width) * height;
    const auto byte = [](int value, int low, int high) {
        return std::uint8_t(std::max(low, std::min(high, value)));
    };
    const auto rounded = [](int value) {
        return value >= 0 ? (value + 131072) / 262144 : -((-value + 131072) / 262144);
    };
    for (std::uint32_t y = 0; y < height; y += 2) {
        const auto* row0 = source + std::size_t(y) * stride;
        const auto* row1 = row0 + stride;
        auto* dst0 = destination + std::size_t(y) * width;
        auto* dst1 = dst0 + width;
        auto* uv = chroma + std::size_t(y / 2) * width;
        for (std::uint32_t x = 0; x < width; x += 2) {
            const auto* p00 = row0 + std::size_t(x) * 4;
            const auto* p01 = p00 + 4;
            const auto* p10 = row1 + std::size_t(x) * 4;
            const auto* p11 = p10 + 4;
            const int r00 = p00[kR], g00 = p00[1], b00 = p00[kB];
            const int r01 = p01[kR], g01 = p01[1], b01 = p01[kB];
            const int r10 = p10[kR], g10 = p10[1], b10 = p10[kB];
            const int r11 = p11[kR], g11 = p11[1], b11 = p11[kB];
            dst0[x] = byte(16 + (11966 * r00 + 40254 * g00 + 4064 * b00 + 32768) / 65536, 16, 235);
            dst0[x + 1] = byte(16 + (11966 * r01 + 40254 * g01 + 4064 * b01 + 32768) / 65536, 16, 235);
            dst1[x] = byte(16 + (11966 * r10 + 40254 * g10 + 4064 * b10 + 32768) / 65536, 16, 235);
            dst1[x + 1] = byte(16 + (11966 * r11 + 40254 * g11 + 4064 * b11 + 32768) / 65536, 16, 235);
            const int red = r00 + r01 + r10 + r11;
            const int green = g00 + g01 + g10 + g11;
            const int blue = b00 + b01 + b10 + b11;
            // Average the complete 2x2 block before chroma quantization.
            uv[x] = byte(128 + rounded(-6596 * red - 22189 * green + 28784 * blue), 16, 240);
            uv[x + 1] = byte(128 + rounded(28784 * red - 26145 * green - 2639 * blue), 16, 240);
        }
    }
}

inline void rgb_to_nv12(const std::uint8_t* source, std::size_t stride, std::uint8_t* destination,
                        std::uint32_t width, std::uint32_t height, bool rgba) noexcept {
    if (rgba)
        rgb_to_nv12_impl<true>(source, stride, destination, width, height);
    else
        rgb_to_nv12_impl<false>(source, stride, destination, width, height);
}
}
