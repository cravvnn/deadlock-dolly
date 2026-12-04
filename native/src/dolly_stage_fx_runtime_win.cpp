// Stage FX on Windows: the Reconciler (dolly_stage_fx.cpp) over the
// fingerprinted Source 2 particle calls of dolly_confetti.cpp, with cue
// anchors read from the editor's decoded scene, timeline and the live rigs.
//
// Runs on the admitted main view (the game thread that also drives the
// classic camera particles), right after the sandbox tick advanced the Anim
// clock. Only snapshot atomics and the short rig-info mutex are touched here.
#include "dolly_stage_fx.hpp"

#include <atomic>
#include <cmath>
#include <mutex>

#include "dolly_clip_service.hpp"
#include "dolly_confetti.hpp"
#include "dolly_editor.hpp"
#include "dolly_scene_sandbox_runtime.hpp"

namespace dolly::stage_fx_runtime {
namespace {

struct ParticleBackend final : stage_fx::Backend {
    bool ready() noexcept override { return confetti::api_manager_token() != 0; }
    std::uintptr_t manager_token() noexcept override { return confetti::api_manager_token(); }
    int create(const char* path) noexcept override { return confetti::api_create(path); }
    void transform(int handle, const float origin[3], const float angles[3]) noexcept override {
        confetti::api_set_transform(handle, {origin[0], origin[1], origin[2]},
                                    {angles[0], angles[1], angles[2]});
    }
    void control(int handle, int point, const float value[3]) noexcept override {
        confetti::api_set_control(handle, point, {value[0], value[1], value[2]});
    }
    void release(int handle) noexcept override { confetti::api_destroy_and_release(handle, true); }
    void release_soft(int handle) noexcept override {
        confetti::api_destroy_and_release(handle, false);
    }
};

std::mutex gMutex;
stage_fx::Reconciler gReconciler;
ParticleBackend gBackend;
// disable() may come from the bridge worker (a disconnect or session end);
// the engine calls stay on the game thread, which honours it next frame.
std::atomic<bool> gStopRequested{false};

struct Context {
    const SceneSandboxConfig* scene;
    const anim::Timeline* timeline;
};

rig::AttachPoint attach_point(stage_fx::Anchor anchor) noexcept {
    switch (anchor) {
    case stage_fx::Anchor::HandR:
        return rig::AttachPoint::HandR;
    case stage_fx::Anchor::HandL:
        return rig::AttachPoint::HandL;
    case stage_fx::Anchor::Head:
        return rig::AttachPoint::Head;
    case stage_fx::Anchor::Chest:
        return rig::AttachPoint::Chest;
    default:
        return rig::AttachPoint::Pelvis;
    }
}

// A rough standing height per anchor (units at scale 1) while the rig has not
// published its frames yet.
float fallback_height(stage_fx::Anchor anchor) noexcept {
    switch (anchor) {
    case stage_fx::Anchor::Pelvis:
        return 40.0f;
    case stage_fx::Anchor::Chest:
        return 58.0f;
    case stage_fx::Anchor::Head:
        return 72.0f;
    case stage_fx::Anchor::HandR:
    case stage_fx::Anchor::HandL:
        return 42.0f;
    default:
        return 0.0f;
    }
}

// The world point of one cue at `t`: its own position for a world cue, else
// the target's shown position (move keys win), its body anchor and the offset.
bool resolve(void* raw, const stage_fx::Cue& cue, double t, float origin[3],
             float angles[3]) noexcept {
    const auto& context = *static_cast<const Context*>(raw);
    for (int i = 0; i < 3; ++i)
        angles[i] = cue.angles[i];
    if (!cue.uid) {
        for (int i = 0; i < 3; ++i)
            origin[i] = cue.position[i];
        return true;
    }
    const auto* item = context.scene ? context.scene->find(cue.uid) : nullptr;
    if (!item)
        return false;
    float position[3]{item->position[0], item->position[1], item->position[2]};
    float scale = item->scale;
    anim::MoveSample moved{};
    if (context.timeline && anim::evaluate_move(*context.timeline, cue.uid, t, moved)) {
        for (int i = 0; i < 3; ++i)
            position[i] = moved.position[i];
        scale = moved.scale;
    }
    float base[3]{position[0], position[1], position[2]};
    if (cue.anchor != stage_fx::Anchor::Origin && item->rig()) {
        bool placed = false;
        if (const auto info = scene_sandbox_runtime::rig_info(cue.uid)) {
            const auto point = std::size_t(attach_point(cue.anchor));
            if (info->attach_valid & (1u << point)) {
                const auto& frame = info->attach_frames[point];
                placed = true;
                for (int i = 0; i < 3; ++i) {
                    // The bone relative to the solved root, on the shown root:
                    // exact while the clock matches, and it follows move keys.
                    base[i] = position[i] + (frame.position[i] - info->root_position[i]);
                    placed = placed && std::isfinite(base[i]);
                }
            }
        }
        if (!placed) {
            for (int i = 0; i < 3; ++i)
                base[i] = position[i];
            base[2] += fallback_height(cue.anchor) * scale;
        }
    }
    for (int i = 0; i < 3; ++i) {
        origin[i] = base[i] + cue.position[i];
        if (!std::isfinite(origin[i]))
            return false;
    }
    return true;
}

// Characters a cue rides by a body anchor skip the rig-info throttle.
void publish_targets(const stage_fx::Config* fx) noexcept {
    std::uint32_t uids[scene_sandbox_runtime::kFxTargetCount]{};
    std::size_t count = 0;
    if (fx)
        for (std::uint32_t i = 0; i < fx->count && count < std::size(uids); ++i) {
            const auto& cue = fx->cues[i];
            if (cue.uid && cue.anchor != stage_fx::Anchor::Origin)
                uids[count++] = cue.uid;
        }
    scene_sandbox_runtime::set_fx_targets(uids, count);
}

// The clip worker's cached size spec of an effect (never blocks).
stage_fx::SpecState lookup_spec(void*, const char* path, stage_fx::SizeSpec& out) noexcept {
    return size_spec(path, out);
}

} // namespace

stage_fx::SpecState size_spec(const char* path, stage_fx::SizeSpec& out) noexcept {
    try {
        if (!path)
            return stage_fx::SpecState::Failed;
        std::shared_ptr<const stage_fx::SizeSpec> spec;
        switch (clip_service::fx_size_spec(path, spec)) {
        case clip_service::State::Loading:
            return stage_fx::SpecState::Loading;
        case clip_service::State::Ready:
            if (!spec)
                return stage_fx::SpecState::Failed;
            out = *spec;
            return stage_fx::SpecState::Ready;
        case clip_service::State::Failed:
            break;
        }
    } catch (...) {
    }
    return stage_fx::SpecState::Failed;
}

void on_frame(double clock_time, bool active, bool seeking) noexcept {
    std::scoped_lock lock(gMutex);
    if (gStopRequested.exchange(false, std::memory_order_acq_rel)) {
        gReconciler.stop_all(gBackend);
        publish_targets(nullptr);
    }
    const auto fx = editor_stage_fx_snapshot();
    if (!fx || !fx->count) {
        if (gReconciler.live_handles())
            gReconciler.stop_all(gBackend);
        publish_targets(nullptr);
        return;
    }
    if (!confetti::api_available()) {
        publish_targets(nullptr);
        return;
    }
    publish_targets(fx.get());
    const auto scene = editor_scene_sandbox_snapshot();
    const auto timeline = editor_scene_anim_snapshot();
    Context context{scene.get(), timeline.get()};
    gReconciler.frame(gBackend, fx.get(), std::isfinite(clock_time) ? clock_time : 0.0,
                      active && std::isfinite(clock_time), seeking, resolve, &context,
                      lookup_spec, nullptr);
}

void disable() noexcept { gStopRequested.store(true, std::memory_order_release); }

stage_fx::Diagnostics diagnostics() noexcept {
    std::scoped_lock lock(gMutex);
    return gReconciler.diagnostics();
}

} // namespace dolly::stage_fx_runtime
