#include "dolly_post_fx_runtime.hpp"

#include "dolly_cube_lut.hpp"
#include "dolly_editor.hpp"
#include "dolly_post_fx_dx11.hpp"
#include "dolly_post_fx_wire.hpp"
#include "dolly_seqlock_win.hpp"
#include "dolly_video.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace dolly::post_fx_runtime {
namespace {

namespace pfx = ::post_fx;

// Grain advances at this many steps per second of shot or replay time.
constexpr double kGrainRate = 60.0;

// ---- editor block (worker -> Present) ----
std::shared_ptr<const pfx::Wire> gBlock;

// ---- LUT (worker -> Present) ----
// The table for one LUT choice; `key` names the choice it was built for, so a
// stale table is never drawn after the choice changes.
struct LutState {
    std::string key;
    std::shared_ptr<const pfx::LutTexels> texels;
    std::string error;
};
std::shared_ptr<const LutState> gLut;
// Worker-only: the choice last built and the built-in tables already made.
std::string gWorkerKey;
std::shared_ptr<const pfx::LutTexels> gBuiltin[pfx::kBuiltinPresetCount];
std::uint64_t gNextLutId = 1;

// ---- rendered view (view thread -> Present) ----
struct View {
    bool valid = false;
    float fov = 0.0f;
    double shot_phase = -1.0;
    bool paused = false;
    double time = -1.0;
};
std::mutex gViewMutex;
View gView;

// ---- Present-thread state ----
pfx::Renderer gRenderer;
// Grain on resolved motion-blur frames (B-18). A separate renderer: the shared
// one caches its scene copy by format and would re-create it every frame when
// alternated between the back buffer and the typeless resolved texture.
pfx::Renderer gResolveRenderer;
std::uint32_t gLiveFrame = 0;

std::string lut_key(const pfx::Settings& s) {
    if (s.preset == pfx::kPresetCustom)
        return std::string("custom:") + std::string(s.lut_file, strnlen(s.lut_file, sizeof(s.lut_file)));
    return "builtin:" + std::to_string(s.preset);
}

std::optional<pfx::Settings> current() noexcept {
    const auto block = std::atomic_load(&gBlock);
    return block ? pfx::decode(*block) : std::nullopt;
}

// Worker: build the table the block asks for (only while the LUT is on).
void build_lut(const pfx::Settings& s) {
    if (!s.on(pfx::kToggleLut))
        return;
    const std::string key = lut_key(s);
    if (key == gWorkerKey)
        return;
    gWorkerKey = key;
    auto next = std::make_shared<LutState>();
    next->key = key;
    if (s.preset < unsigned(pfx::kBuiltinPresetCount)) {
        auto& cached = gBuiltin[s.preset];
        if (!cached)
            cached = pfx::make_lut_texels(pfx::builtin_preset(int(s.preset)), gNextLutId++);
        next->texels = cached;
    } else {
        const std::string_view name(s.lut_file, strnlen(s.lut_file, sizeof(s.lut_file)));
        pfx::CubeLut lut;
        std::string error;
        if (name.empty())
            error = "Load a .cube file.";
        else if (pfx::load_cube_file(pfx::user_lut_directory(), name, lut, &error))
            next->texels = pfx::make_lut_texels(lut, gNextLutId++);
        if (!next->texels) {
            // The previous table stays on screen; the drawer shows why.
            next->error = error.empty() ? "The .cube file could not be loaded." : error;
            if (const auto previous = std::atomic_load(&gLut))
                next->texels = previous->texels;
        }
    }
    std::atomic_store(&gLut, std::shared_ptr<const LutState>(std::move(next)));
}

std::uint32_t grain_frame(const View& view, bool advance = true) noexcept {
    double t = -1.0;
    if (view.valid && view.shot_phase >= 0.0)
        t = view.shot_phase;
    else if (view.valid && view.time >= 0.0)
        t = view.time;
    if (t >= 0.0 && std::isfinite(t))
        return std::uint32_t(std::fmod(std::floor(t * kGrainRate), 4294967296.0));
    if (advance && !(view.valid && view.paused))
        ++gLiveFrame;
    return gLiveFrame;
}

} // namespace

void poll_editor_block(const unsigned char* memory) noexcept {
    if (!memory)
        return;
    try {
        accept_seqlocked(memory + pfx::kWireOffset, gBlock,
                         [](const pfx::Wire& w) { return pfx::decode(w).has_value(); });
        if (const auto settings = current())
            build_lut(*settings);
    } catch (...) {
    }
}

void publish_view(float horizontal_fov_deg, double shot_phase, bool paused,
                  double replay_time) noexcept {
    View next;
    next.valid = true;
    next.fov = std::isfinite(horizontal_fov_deg) ? horizontal_fov_deg : 0.0f;
    next.shot_phase = std::isfinite(shot_phase) ? shot_phase : -1.0;
    next.paused = paused;
    next.time = std::isfinite(replay_time) ? replay_time : -1.0;
    std::lock_guard<std::mutex> lock(gViewMutex);
    gView = next;
}

std::uint32_t settings_generation() noexcept {
    static std::shared_ptr<const pfx::Wire> seen;
    static std::uint32_t generation = 0;
    auto now = std::atomic_load(&gBlock);
    if (now != seen) {
        seen = std::move(now);
        ++generation;
    }
    return generation;
}

bool panel_settings(pfx::Settings& out) noexcept {
    const auto settings = current();
    if (!settings)
        return false;
    out = *settings;
    return true;
}

bool lut_error(char* out, std::size_t size) noexcept {
    if (!out || !size)
        return false;
    out[0] = '\0';
    const auto settings = current();
    const auto state = std::atomic_load(&gLut);
    if (!settings || !state || !settings->on(pfx::kToggleLut) ||
        settings->preset != unsigned(pfx::kPresetCustom) || state->error.empty())
        return false;
    try {
        if (state->key != lut_key(*settings))
            return false;
    } catch (...) {
        return false;
    }
    std::snprintf(out, size, "%s", state->error.c_str());
    return true;
}

bool wants_render() noexcept {
    const auto settings = current();
    const auto w2 = editor_wave2_post_fx();
    const bool rays = w2 && w2->god_rays();
    if ((settings && settings->any_active()) || rays) {
        if (!video::shutter_accumulating())
            gResolveRenderer.note_idle_frame();
        return true;
    }
    // Every effect off: no device work, only the idle count that frees VRAM.
    gRenderer.note_idle_frame();
    gResolveRenderer.note_idle_frame();
    return false;
}

void render(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
            bool layered_export, bool is_pip_capture, float fov_override) noexcept {
    try {
        auto settings = current();
        const auto w2 = editor_wave2_post_fx();
        const bool rays = w2 && w2->god_rays();
        const bool pfx_on = settings && settings->any_active();
        if ((!pfx_on && !rays) || !device || !context || !target)
            return;
        // Clean plates, Players, both Effects takes, Depth and the Sky take stay ungraded.
        if (!video::post_fx_allowed())
            return;
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        target->GetResource(&resource);
        Microsoft::WRL::ComPtr<ID3D11Texture2D> back_buffer;
        if (!resource || FAILED(resource.As(&back_buffer)))
            return;
        if (rays)
            gRenderer.render_god_rays(device, context, back_buffer.Get(), nullptr, *w2);
        if (!pfx_on)
            return;
        // A motion-blur take blends sub-frames: grain averaged over them would
        // lose 1/sqrt(samples) of its strength, so it is drawn once on the
        // resolved frame instead (render_resolved). Stages 1-5 stay per sub-frame.
        if (video::shutter_accumulating())
            settings->flags &= ~pfx::kFlagGrain;
        View view;
        {
            std::lock_guard<std::mutex> lock(gViewMutex);
            view = gView;
        }
        pfx::FrameInputs frame;
        frame.horizontal_fov_deg = view.valid ? view.fov : 0.0f;
        if (is_pip_capture && std::isfinite(fov_override) && fov_override > 1.0f)
            frame.horizontal_fov_deg = fov_override;
        frame.grain_frame = grain_frame(view, !is_pip_capture);
        frame.allow_warp = !layered_export && (settings->flags & pfx::kFlagWarpHold) == 0;
        std::shared_ptr<const pfx::LutTexels> lut;
        if (settings->on(pfx::kToggleLut)) {
            const auto state = std::atomic_load(&gLut);
            if (state && state->key == lut_key(*settings))
                lut = state->texels;
        }
        gRenderer.render(device, context, back_buffer.Get(), *settings, frame, lut);
    } catch (...) {
    }
}

void render_viewfinder(ID3D11Device* device, ID3D11DeviceContext* context,
                       ID3D11RenderTargetView* target) noexcept {
    try {
        const auto w2 = editor_wave2_post_fx();
        if (!w2 || !w2->viewfinder_active() || !device || !context || !target)
            return;
        const auto rec = editor_recording_status();
        if (rec.state == video::State::starting || rec.state == video::State::recording)
            return;
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        target->GetResource(&resource);
        Microsoft::WRL::ComPtr<ID3D11Texture2D> back_buffer;
        if (!resource || FAILED(resource.As(&back_buffer)))
            return;
        const auto cam = editor_wave2_camera();
        const float near_clip = (cam && cam->clip_override()) ? cam->near_clip : 4.0f;
        const float far_clip = (cam && cam->clip_override()) ? cam->far_clip : 24000.0f;
        gRenderer.render_viewfinder(device, context, back_buffer.Get(), nullptr, *w2, near_clip,
                                    far_clip);
    } catch (...) {
    }
}

void render_resolved(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* resolved,
                     double phase, std::uint64_t output_frame) noexcept {
    try {
        (void)phase;
        const auto settings = current();
        if (!settings || !device || !context || !resolved || !settings->on(pfx::kToggleGrain) ||
            !(settings->value(pfx::kGrainAmount) > 0.0f) || !video::post_fx_allowed())
            return;
        // Only the grain, at the shot's amount and size; every other stage ran
        // per sub-frame before accumulation.
        pfx::Settings grain;
        grain.flags = pfx::kFlagGrain;
        grain.warp = pfx::kWarpOff;
        grain.values[pfx::kGrainAmount] = settings->value(pfx::kGrainAmount);
        grain.values[pfx::kGrainSize] = settings->value(pfx::kGrainSize);
        pfx::FrameInputs frame;
        frame.allow_warp = false;
        // Seeded by the output frame, so every recorded frame gets fresh grain
        // at any fps, speed or angle, and every layer take of a run the same.
        frame.grain_frame = std::uint32_t(output_frame % 4294967296ull);
        gResolveRenderer.render(device, context, resolved, grain, frame, nullptr);
    } catch (...) {
    }
}

void release() noexcept {
    gRenderer.release();
    gResolveRenderer.release();
}

} // namespace dolly::post_fx_runtime
