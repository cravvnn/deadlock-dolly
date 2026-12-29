// Stage FX on Windows: the Reconciler (dolly_stage_fx.cpp) over the
// fingerprinted Source 2 particle calls of dolly_confetti.cpp, with cue
// anchors read from the editor's decoded scene, timeline and the live rigs.
//
// Runs on the admitted main view (the game thread that also drives the
// classic camera particles), right after the sandbox tick advanced the Anim
// clock. Only snapshot atomics and the short rig-info mutex are touched here.
#include "dolly_stage_fx.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

#include "dolly_clip_service.hpp"
#include "dolly_confetti.hpp"
#include "dolly_editor.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_video.hpp"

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
    void simulate_paused(int handle, float dt) noexcept override {
        confetti::api_simulate_paused(handle, dt);
    }
};

std::mutex gMutex;
stage_fx::Reconciler gReconciler;
stage_fx::PreviewController gPreview;
ParticleBackend gBackend;
std::mutex gPreviewMutex;
stage_fx::PreviewRequest gPreviewRequest;
std::atomic<bool> gStopRequested{false};

struct Context {
    const SceneSandboxConfig* scene;
    const anim::Timeline* timeline;
};

rig::AttachPoint attach_point(stage_fx::Anchor anchor) noexcept {
    switch (anchor) {
    case stage_fx::Anchor::HandR:
    case stage_fx::Anchor::Muzzle:
    case stage_fx::Anchor::MuzzleR:
        return rig::AttachPoint::HandR;
    case stage_fx::Anchor::HandL:
    case stage_fx::Anchor::MuzzleL:
        return rig::AttachPoint::HandL;
    case stage_fx::Anchor::Head:
        return rig::AttachPoint::Head;
    case stage_fx::Anchor::Chest:
        return rig::AttachPoint::Chest;
    default:
        return rig::AttachPoint::Pelvis;
    }
}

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
    case stage_fx::Anchor::Muzzle:
    case stage_fx::Anchor::MuzzleL:
    case stage_fx::Anchor::MuzzleR:
        return 50.0f;
    default:
        return 0.0f;
    }
}

std::size_t muzzle_slot(stage_fx::Anchor anchor) noexcept {
    return anchor == stage_fx::Anchor::MuzzleL   ? 1u
           : anchor == stage_fx::Anchor::MuzzleR ? 2u
                                                 : 0u;
}

bool resolve_anchor_frame(const Context& context, std::uint32_t uid, stage_fx::Anchor anchor,
                          double t, float base[3], float rotation[4]) noexcept {
    const auto* item = context.scene ? context.scene->find(uid) : nullptr;
    if (!item)
        return false;
    float position[3]{item->position[0], item->position[1], item->position[2]};
    float facing[3]{item->angles[0], item->angles[1], item->angles[2]};
    float scale = item->scale;
    anim::MoveSample moved{};
    if (context.timeline && anim::evaluate_move(*context.timeline, uid, t, moved)) {
        for (int i = 0; i < 3; ++i) {
            position[i] = moved.position[i];
            facing[i] = moved.angles[i];
        }
        scale = moved.scale;
    }
    for (int i = 0; i < 3; ++i)
        base[i] = position[i];
    stage_fx::angles_rotation(facing, rotation);
    if (anchor != stage_fx::Anchor::Origin && item->rig()) {
        bool placed = false;
        if (const auto info = scene_sandbox_runtime::rig_info(uid)) {
            const float root_rotation[4]{info->object_rotation.x, info->object_rotation.y,
                                         info->object_rotation.z, info->object_rotation.w};
            const float shown_rotation[4]{rotation[0], rotation[1], rotation[2], rotation[3]};
            auto on_root = [&](const rig::BoneTransform& frame) {
                const float bone_rotation[4]{frame.rotation.x, frame.rotation.y, frame.rotation.z,
                                             frame.rotation.w};
                return stage_fx::rebase_frame(info->object_position, root_rotation, position,
                                              shown_rotation, frame.position, bone_rotation, base,
                                              rotation);
            };
            const std::size_t slot = muzzle_slot(anchor);
            if (stage_fx::is_muzzle(anchor) && (info->muzzle_valid & (1u << slot))) {
                placed = on_root(info->muzzle_frames[slot]);
            } else {
                const auto point = std::size_t(attach_point(anchor));
                if (info->attach_valid & (1u << point))
                    placed = on_root(info->attach_frames[point]);
            }
        }
        if (!placed) {
            for (int i = 0; i < 3; ++i)
                base[i] = position[i];
            base[2] += fallback_height(anchor) * scale;
        }
    }
    return true;
}

bool resolve(void* raw, const stage_fx::Cue& cue, double t, float origin[3],
             float angles[3]) noexcept {
    const auto& context = *static_cast<const Context*>(raw);
    if (!cue.uid) {
        for (int i = 0; i < 3; ++i) {
            origin[i] = cue.position[i];
            angles[i] = cue.angles[i];
        }
        return true;
    }
    float base[3]{};
    float rotation[4]{};
    if (!resolve_anchor_frame(context, cue.uid, cue.anchor, t, base, rotation))
        return false;
    return stage_fx::place_on_frame(base, rotation, cue, origin, angles);
}

bool resolve_cp_target(void* raw, std::uint32_t uid, stage_fx::Anchor anchor, double t,
                       float origin[3]) noexcept {
    const auto& context = *static_cast<const Context*>(raw);
    float rotation[4]{};
    return resolve_anchor_frame(context, uid, anchor, t, origin, rotation);
}

void publish_targets(const stage_fx::Config* fx, const stage_fx::CpConfig* cp) noexcept {
    std::uint32_t uids[scene_sandbox_runtime::kFxTargetCount]{};
    std::size_t count = 0;
    auto push_uid = [&](std::uint32_t uid) {
        if (!uid || count >= std::size(uids))
            return;
        for (std::size_t j = 0; j < count; ++j)
            if (uids[j] == uid)
                return;
        uids[count++] = uid;
    };
    if (fx)
        for (std::uint32_t i = 0; i < fx->count; ++i) {
            const auto& cue = fx->cues[i];
            if (cue.uid && cue.anchor != stage_fx::Anchor::Origin)
                push_uid(cue.uid);
        }
    if (cp)
        for (std::uint32_t i = 0; i < cp->track_count; ++i) {
            const auto& track = cp->tracks[i];
            if (track.target_uid && track.target_anchor != stage_fx::Anchor::Origin)
                push_uid(track.target_uid);
        }
    scene_sandbox_runtime::set_fx_targets(uids, count);
}

stage_fx::SpecState lookup_spec(void*, const char* path, stage_fx::SizeSpec& out) noexcept {
    return size_spec(path, out);
}

}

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

stage_fx::Config merge_stage_fx_configs(const stage_fx::Config* base,
                                        const stage_fx::ExtConfig* ext) noexcept {
    stage_fx::Config combined{};
    if (base)
        combined = *base;
    if (ext && ext->count > 0)
        stage_fx::merge_ext(combined, *ext);
    return combined;
}

void on_frame(double clock_time, bool active, bool seeking, bool paused_game_clock,
              double wall_dt) noexcept {
    std::scoped_lock lock(gMutex);
    if (gStopRequested.exchange(false, std::memory_order_acq_rel)) {
        gReconciler.stop_all(gBackend);
        gPreview.clear(gBackend);
        {
            std::scoped_lock plock(gPreviewMutex);
            gPreviewRequest = stage_fx::PreviewRequest{};
        }
        publish_targets(nullptr, nullptr);
    }
    const float paused_dt =
        paused_game_clock && std::isfinite(wall_dt) && wall_dt > 0.0
            ? float(std::clamp(wall_dt, 1.0 / 240.0, 0.05))
            : 0.0f;
    stage_fx::PreviewRequest preview{};
    {
        std::scoped_lock plock(gPreviewMutex);
        preview = gPreviewRequest;
    }
    if (confetti::api_available()) {
        gPreview.frame(gBackend, preview, paused_game_clock, paused_dt);
    } else if (gPreview.has_live_handle()) {
        gPreview.clear(gBackend);
    }
    const auto fx = editor_stage_fx_snapshot();
    const auto fx_ext = editor_stage_fx_ext_snapshot();
    static stage_fx::Config merged;
    static const stage_fx::Config* last_fx_ptr = nullptr;
    static std::uint32_t last_fx_seq = ~0u;
    static const stage_fx::ExtConfig* last_ext_ptr = nullptr;
    static std::uint32_t last_ext_seq = ~0u;
    static std::uint64_t merged_gen = 0;
    const std::uint32_t fx_seq = fx ? fx->sequence : 0u;
    const std::uint32_t ext_seq = fx_ext ? fx_ext->sequence : 0u;
    if (merged_gen == 0 || fx.get() != last_fx_ptr || fx_seq != last_fx_seq ||
        fx_ext.get() != last_ext_ptr || ext_seq != last_ext_seq) {
        merged = merge_stage_fx_configs(fx.get(), fx_ext.get());
        last_fx_ptr = fx.get();
        last_fx_seq = fx_seq;
        last_ext_ptr = fx_ext.get();
        last_ext_seq = ext_seq;
        ++merged_gen;
    }
    if (!merged.count) {
        if (gReconciler.live_handles())
            gReconciler.stop_all(gBackend);
        publish_targets(nullptr, nullptr);
        return;
    }
    if (!confetti::api_available()) {
        publish_targets(nullptr, nullptr);
        return;
    }
    const auto fx_cp = editor_stage_fx_cp_snapshot();
    publish_targets(&merged, fx_cp.get());
    const auto scene = editor_scene_sandbox_snapshot();
    const auto timeline = editor_scene_anim_snapshot();
    Context context{scene.get(), timeline.get()};
    const stage_fx::Config* play = &merged;
    static stage_fx::Config filtered;
    static std::uint64_t filtered_merged_gen = 0;
    static const void* last_filter_ptr = nullptr;
    static std::uint32_t last_filter_seq = ~0u;
    static bool last_filtered_valid = false;
    const auto filter = editor_fx_filter_snapshot();
    const bool has_filter = filter && filter->stage() && fx_filter::filters_cues(*filter);
    const auto rec_state = video::current_state();
    const bool recording =
        rec_state == video::State::starting || rec_state == video::State::recording;
    const bool has_blink = !active && !recording && editor_fx_hover_blink_active();
    if (has_filter || has_blink) {
        const std::uint32_t filter_seq = filter ? filter->sequence : 0u;
        const bool cache_hit = !has_blink && last_filtered_valid &&
                               filtered_merged_gen == merged_gen &&
                               filter.get() == last_filter_ptr &&
                               filter_seq == last_filter_seq;
        if (!cache_hit) {
            if (has_filter) {
                fx_filter::filter_cues(merged, *filter, filtered);
            } else {
                filtered = merged;
            }
            if (has_blink) {
                std::uint32_t out_n = 0;
                for (std::uint32_t ci = 0; ci < filtered.count; ++ci) {
                    if (editor_fx_hover_suppressed(filtered.cues[ci].path))
                        continue;
                    if (out_n != ci)
                        filtered.cues[out_n] = filtered.cues[ci];
                    ++out_n;
                }
                filtered.count = out_n;
                last_filtered_valid = false;
            } else {
                filtered_merged_gen = merged_gen;
                last_filter_ptr = filter.get();
                last_filter_seq = filter_seq;
                last_filtered_valid = true;
            }
        }
        play = &filtered;
    }
    gReconciler.frame(gBackend, play, std::isfinite(clock_time) ? clock_time : 0.0,
                      active && std::isfinite(clock_time), seeking, resolve, &context,
                      lookup_spec, nullptr, fx_cp.get(), resolve_cp_target,
                      paused_game_clock, paused_dt);
}

bool paused_preview_available() noexcept {
    return confetti::api_paused_simulate_available();
}

void disable() noexcept {
    {
        std::scoped_lock plock(gPreviewMutex);
        gPreviewRequest = stage_fx::PreviewRequest{};
    }
    gStopRequested.store(true, std::memory_order_release);
}

stage_fx::Diagnostics diagnostics() noexcept {
    std::scoped_lock lock(gMutex);
    return gReconciler.diagnostics();
}

void set_preview(const char* path, const float origin[3], const float angles[3]) noexcept {
    std::scoped_lock plock(gPreviewMutex);
    if (!path || !origin || !angles || !stage_fx::valid_path(path)) {
        gPreviewRequest = stage_fx::PreviewRequest{};
        return;
    }
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(origin[i]) || !std::isfinite(angles[i])) {
            gPreviewRequest = stage_fx::PreviewRequest{};
            return;
        }
    }
    stage_fx::PreviewRequest next{};
    next.active = true;
    for (int i = 0; i < 3; ++i) {
        next.origin[i] = origin[i];
        next.angles[i] = angles[i];
    }
    const std::size_t n = strnlen(path, stage_fx::kPathBytes - 1);
    std::memcpy(next.path, path, n);
    next.path[n] = '\0';
    gPreviewRequest = next;
}

void clear_preview() noexcept {
    std::scoped_lock plock(gPreviewMutex);
    gPreviewRequest = stage_fx::PreviewRequest{};
}

stage_fx::PreviewDiagnostics preview_diagnostics() noexcept {
    std::scoped_lock lock(gMutex);
    return gPreview.diagnostics();
}

}
