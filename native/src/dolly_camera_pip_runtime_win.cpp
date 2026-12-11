// Camera-preview PiP (B-16): Present <-> view-callback handoff. A single
// writer (Present) publishes the target through a seqlock of atomics, so the
// view callback never blocks and never reads a torn camera.
#include "dolly_camera_pip_runtime.hpp"

#include <atomic>

namespace dolly::camera_pip {
namespace {
std::atomic<std::uint32_t> gSequence{0};
std::atomic<bool> gActive{false};
std::atomic<double> gPose[7]{};
std::atomic<double> gLens{0}, gTime{0};
std::atomic<bool> gCinema{false};
std::atomic<std::uint32_t> gBurst{0};
// The view callback renders the target for at most this many views after the
// last publish: Present re-publishes every frame of a burst, so a Present that
// stops running (a hung overlay, an unhooked swap chain) can never leave the
// game stuck on the preview camera.
constexpr int kLeaseViews = 16;
std::atomic<int> gLease{0};

std::atomic<bool> gOpen{false};
std::atomic<bool> gAbort{false};
std::atomic<std::uint32_t> gRenderedBurst{0};
std::atomic<std::uint64_t> gRenderedFrames{0}, gMainFrames{0};
std::atomic<double> gPinnedFov{0}, gPinnedAspect{0}, gRenderedFov{0};
std::atomic<bool> gAspectChannel{false}, gBasisValid{false};
// The main view's pose source (single writer: the view callback).
std::atomic<std::uint32_t> gSourceSequence{0};
std::atomic<bool> gSourceLocked{false}, gSourceShaped{false};
std::atomic<double> gSourcePose[7]{};
std::atomic<double> gSourceTime{0};
} // namespace

void publish_target(const PipCameraTarget& target) noexcept {
    const std::uint32_t begin = gSequence.load(std::memory_order_relaxed) + 1;
    gSequence.store(begin | 1u, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_release);
    for (int i = 0; i < 7; ++i)
        gPose[i].store(target.pose[std::size_t(i)], std::memory_order_relaxed);
    gLens.store(target.lens_scale, std::memory_order_relaxed);
    gTime.store(target.time, std::memory_order_relaxed);
    gCinema.store(target.apply_cinema, std::memory_order_relaxed);
    gBurst.store(target.burst_id, std::memory_order_relaxed);
    gSequence.store((begin | 1u) + 1, std::memory_order_release);
    gLease.store(kLeaseViews, std::memory_order_release);
    gActive.store(true, std::memory_order_release);
}

void clear_target() noexcept {
    gActive.store(false, std::memory_order_release);
}

void set_open(bool open) noexcept {
    gOpen.store(open, std::memory_order_release);
}

bool is_open() noexcept {
    return gOpen.load(std::memory_order_acquire);
}

void note_abort() noexcept {
    gActive.store(false, std::memory_order_release);
    gAbort.store(true, std::memory_order_release);
}

bool take_abort() noexcept {
    return gAbort.exchange(false, std::memory_order_acq_rel);
}

bool override_target(PipCameraTarget& out) noexcept {
    if (!gActive.load(std::memory_order_acquire))
        return false;
    for (int attempt = 0; attempt < 16; ++attempt) {
        const std::uint32_t before = gSequence.load(std::memory_order_acquire);
        if (before & 1u)
            continue;
        PipCameraTarget copy;
        for (int i = 0; i < 7; ++i)
            copy.pose[std::size_t(i)] = gPose[i].load(std::memory_order_relaxed);
        copy.lens_scale = gLens.load(std::memory_order_relaxed);
        copy.time = gTime.load(std::memory_order_relaxed);
        copy.apply_cinema = gCinema.load(std::memory_order_relaxed);
        copy.burst_id = gBurst.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (gSequence.load(std::memory_order_acquire) != before)
            continue;
        if (!gActive.load(std::memory_order_acquire))
            return false;
        if (gLease.fetch_sub(1, std::memory_order_acq_rel) <= 0) {
            gActive.store(false, std::memory_order_release);
            return false;
        }
        out = copy;
        return true;
    }
    return false;
}

void note_view(bool pip, std::uint32_t burst_id) noexcept {
    if (pip) {
        gRenderedBurst.store(burst_id, std::memory_order_release);
        gRenderedFrames.fetch_add(1, std::memory_order_acq_rel);
    } else {
        gMainFrames.fetch_add(1, std::memory_order_acq_rel);
    }
}

void publish_lens_basis(double pinned_fov, double pinned_aspect, bool aspect_channel) noexcept {
    gPinnedFov.store(pinned_fov, std::memory_order_relaxed);
    gPinnedAspect.store(pinned_aspect, std::memory_order_relaxed);
    gAspectChannel.store(aspect_channel, std::memory_order_relaxed);
    gBasisValid.store(true, std::memory_order_release);
}

void publish_rendered_fov(double fov) noexcept {
    gRenderedFov.store(fov, std::memory_order_release);
}

void publish_main_source(const MainViewSource& source) noexcept {
    const std::uint32_t begin = gSourceSequence.load(std::memory_order_relaxed) + 1;
    gSourceSequence.store(begin | 1u, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_release);
    gSourceLocked.store(source.locked, std::memory_order_relaxed);
    gSourceShaped.store(source.shaped, std::memory_order_relaxed);
    for (int i = 0; i < 7; ++i)
        gSourcePose[i].store(source.pose[std::size_t(i)], std::memory_order_relaxed);
    gSourceTime.store(source.time, std::memory_order_relaxed);
    gSourceSequence.store((begin | 1u) + 1, std::memory_order_release);
}

MainViewSource main_source() noexcept {
    for (int attempt = 0; attempt < 16; ++attempt) {
        const std::uint32_t before = gSourceSequence.load(std::memory_order_acquire);
        if (before & 1u)
            continue;
        MainViewSource copy;
        copy.locked = gSourceLocked.load(std::memory_order_relaxed);
        copy.shaped = gSourceShaped.load(std::memory_order_relaxed);
        for (int i = 0; i < 7; ++i)
            copy.pose[std::size_t(i)] = gSourcePose[i].load(std::memory_order_relaxed);
        copy.time = gSourceTime.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (gSourceSequence.load(std::memory_order_acquire) == before)
            return copy;
    }
    return MainViewSource{};
}

std::uint32_t rendered_burst() noexcept {
    return gRenderedBurst.load(std::memory_order_acquire);
}

std::uint64_t rendered_frames() noexcept {
    return gRenderedFrames.load(std::memory_order_acquire);
}

std::uint64_t main_frames() noexcept {
    return gMainFrames.load(std::memory_order_acquire);
}

bool lens_basis(double& pinned_fov, double& pinned_aspect, bool& aspect_channel) noexcept {
    if (!gBasisValid.load(std::memory_order_acquire))
        return false;
    pinned_fov = gPinnedFov.load(std::memory_order_relaxed);
    pinned_aspect = gPinnedAspect.load(std::memory_order_relaxed);
    aspect_channel = gAspectChannel.load(std::memory_order_relaxed);
    return pinned_fov > 1.0 && pinned_aspect > .01;
}

double rendered_fov() noexcept {
    return gRenderedFov.load(std::memory_order_acquire);
}

} // namespace dolly::camera_pip
