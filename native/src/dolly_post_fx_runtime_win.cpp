#include "dolly_post_fx_runtime.hpp"

#include "dolly_cube_lut.hpp"
#include "dolly_depth_scene.hpp"
#include "dolly_editor.hpp"
#include "dolly_optical_dof_dx11.hpp"
#include "dolly_optical_dof_wire.hpp"
#include "dolly_post_fx_dx11.hpp"
#include "dolly_post_fx_wire.hpp"
#include "dolly_seqlock_win.hpp"
#include "dolly_video.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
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

constexpr double kGrainRate = 60.0;

std::shared_ptr<const pfx::Wire> gBlock;
std::shared_ptr<const pfx::OpticsWire> gOpticsBlock;
std::shared_ptr<const ::optical_dof::Wire> gOpticalDofBlock;
std::shared_ptr<const ::optical_dof::KeyframesWire> gOpticalDofKeysBlock;
std::atomic<double> gRackFocusDist{0.0};
std::atomic<bool> gRackFocusActive{false};
::optical_dof_dx11::Engine gOpticalDof;

struct LutState {
    std::string key;
    std::shared_ptr<const pfx::LutTexels> texels;
    std::string error;
};
std::shared_ptr<const LutState> gLut;
std::string gWorkerKey;
std::shared_ptr<const pfx::LutTexels> gBuiltin[pfx::kBuiltinPresetCount];
std::uint64_t gNextLutId = 1;

struct View {
    bool valid = false;
    float fov = 0.0f;
    double shot_phase = -1.0;
    bool paused = false;
    double time = -1.0;
    double dof_time_s = -1.0;
};
std::mutex gViewMutex;
View gView;

pfx::Renderer gRenderer;
pfx::Renderer gResolveRenderer;
std::uint32_t gLiveFrame = 0;

struct DepthCopy {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    std::uint32_t width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;

    void reset() noexcept {
        srv.Reset();
        texture.Reset();
        device.Reset();
        width = height = 0;
        format = DXGI_FORMAT_UNKNOWN;
    }
};
DepthCopy gDepth;

constexpr std::size_t kCalibSlots = 14;
struct CalibReader {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, kCalibSlots> buffers;
    std::array<std::uint32_t, kCalibSlots> bytes{};
    std::uint32_t count = 0;
    depth::DepthViewportRect pending_vp{};
    bool pending = false;
    depth::Projection projection{};
    depth::DepthViewportRect valid_vp{};
    bool valid = false;

    void reset() noexcept {
        for (auto& b : buffers)
            b.Reset();
        bytes.fill(0);
        device.Reset();
        count = 0;
        pending_vp = {};
        pending = false;
        projection = {};
        valid_vp = {};
        valid = false;
    }
};
CalibReader gCalib;

DXGI_FORMAT typeless_depth(DXGI_FORMAT src, DXGI_FORMAT& srv_format) noexcept {
    switch (src) {
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        srv_format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        return DXGI_FORMAT_R24G8_TYPELESS;
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
        srv_format = DXGI_FORMAT_R32_FLOAT;
        return DXGI_FORMAT_R32_TYPELESS;
    default:
        srv_format = DXGI_FORMAT_UNKNOWN;
        return DXGI_FORMAT_UNKNOWN;
    }
}

ID3D11ShaderResourceView* prepare_depth(ID3D11Device* device, ID3D11DeviceContext* context,
                                        const depth::SceneFrame* scene,
                                        depth::DepthViewportRect& out_vp) noexcept {
    out_vp = {};
    if (!device || !context || !scene || scene->result != depth::SceneResult::ready ||
        !scene->texture())
        return nullptr;
    D3D11_TEXTURE2D_DESC dd{};
    scene->texture()->GetDesc(&dd);
    DXGI_FORMAT srv_format = DXGI_FORMAT_UNKNOWN;
    const DXGI_FORMAT copy_format = typeless_depth(dd.Format, srv_format);
    if (copy_format == DXGI_FORMAT_UNKNOWN || dd.SampleDesc.Count != 1 || dd.ArraySize != 1)
        return nullptr;
    const depth::DepthViewportRect vp =
        (scene->viewport.valid() && scene->viewport.tex_w == dd.Width &&
         scene->viewport.tex_h == dd.Height)
            ? scene->viewport
            : depth::DepthViewportRect::full(dd.Width, dd.Height);
    if (!vp.valid())
        return nullptr;
    if (gDepth.device.Get() != device || !gDepth.texture || gDepth.width != vp.vp_w ||
        gDepth.height != vp.vp_h || gDepth.format != copy_format) {
        gDepth.reset();
        D3D11_TEXTURE2D_DESC d = dd;
        d.Width = vp.vp_w;
        d.Height = vp.vp_h;
        d.Format = copy_format;
        d.MipLevels = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        d.CPUAccessFlags = 0;
        d.MiscFlags = 0;
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = srv_format;
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels = 1;
        if (FAILED(device->CreateTexture2D(&d, nullptr, gDepth.texture.GetAddressOf())) ||
            FAILED(device->CreateShaderResourceView(gDepth.texture.Get(), &sv,
                                                    gDepth.srv.GetAddressOf()))) {
            gDepth.reset();
            return nullptr;
        }
        gDepth.device = device;
        gDepth.width = vp.vp_w;
        gDepth.height = vp.vp_h;
        gDepth.format = copy_format;
    }
    if (vp.is_subrect()) {
        const D3D11_BOX box{vp.vp_x, vp.vp_y, 0, vp.vp_x + vp.vp_w, vp.vp_y + vp.vp_h, 1};
        context->CopySubresourceRegion(gDepth.texture.Get(), 0, 0, 0, 0, scene->texture(), 0, &box);
    } else {
        context->CopyResource(gDepth.texture.Get(), scene->texture());
    }
    out_vp = vp;
    return gDepth.srv.Get();
}

void update_calibration(ID3D11Device* device, ID3D11DeviceContext* context,
                        const depth::SceneFrame* scene,
                        const depth::DepthViewportRect& vp) noexcept {
    if (!device || !context || !scene || !vp.valid())
        return;
    if (gCalib.device.Get() != device) {
        gCalib.reset();
        gCalib.device = device;
    }
    if (gCalib.valid && gCalib.valid_vp != vp)
        gCalib.valid = false;
    if (gCalib.pending) {
        bool stalled = false;
        bool have = false, ambiguous = false;
        depth::Projection chosen{};
        for (std::uint32_t i = 0; i < gCalib.count; ++i) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            const HRESULT hr = context->Map(gCalib.buffers[i].Get(), 0, D3D11_MAP_READ,
                                            D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
            if (hr == DXGI_ERROR_WAS_STILL_DRAWING) {
                stalled = true;
                break;
            }
            if (FAILED(hr))
                continue;
            depth::Projection cand{};
            const bool ok = depth::read_per_view_projection(mapped.pData, gCalib.bytes[i],
                                                            gCalib.pending_vp, cand);
            context->Unmap(gCalib.buffers[i].Get(), 0);
            if (!ok)
                continue;
            if (!have) {
                chosen = cand;
                have = true;
            } else {
                ambiguous |= chosen.inverse_z != cand.inverse_z ||
                             chosen.viewport_min != cand.viewport_min ||
                             chosen.viewport_max != cand.viewport_max;
            }
        }
        if (stalled)
            return;
        gCalib.pending = false;
        if (have && !ambiguous && gCalib.pending_vp == vp) {
            gCalib.projection = chosen;
            gCalib.valid_vp = vp;
            gCalib.valid = true;
        }
    }
    std::array<depth::ProjectionBuffer, kCalibSlots> inputs{};
    const std::size_t n = scene->calibration(inputs.data(), inputs.size());
    std::uint32_t copied = 0;
    for (std::size_t i = 0; i < n && copied < kCalibSlots; ++i) {
        const auto& in = inputs[i];
        if (!in.buffer)
            continue;
        D3D11_BUFFER_DESC bd{};
        in.buffer->GetDesc(&bd);
        if (in.offset > bd.ByteWidth)
            continue;
        const std::uint32_t avail = bd.ByteWidth - in.offset;
        const std::uint32_t sz = (std::min)(640u, in.bytes ? (std::min)(in.bytes, avail) : avail);
        if (sz < 464)
            continue;
        if (!gCalib.buffers[copied] || gCalib.bytes[copied] != sz) {
            gCalib.buffers[copied].Reset();
            D3D11_BUFFER_DESC sd{};
            sd.ByteWidth = sz;
            sd.Usage = D3D11_USAGE_STAGING;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateBuffer(&sd, nullptr, gCalib.buffers[copied].GetAddressOf())))
                continue;
            gCalib.bytes[copied] = sz;
        }
        const D3D11_BOX box{in.offset, 0, 0, in.offset + sz, 1, 1};
        context->CopySubresourceRegion(gCalib.buffers[copied].Get(), 0, 0, 0, 0, in.buffer, 0,
                                       &box);
        ++copied;
    }
    if (copied > 0) {
        gCalib.count = copied;
        gCalib.pending_vp = vp;
        gCalib.pending = true;
    }
}

std::string lut_key(const pfx::Settings& s) {
    if (s.preset == pfx::kPresetCustom)
        return std::string("custom:") + std::string(s.lut_file, strnlen(s.lut_file, sizeof(s.lut_file)));
    return "builtin:" + std::to_string(s.preset);
}

std::optional<pfx::Settings> current() noexcept {
    const auto block = std::atomic_load(&gBlock);
    return block ? pfx::decode(*block) : std::nullopt;
}

pfx::OpticsSettings current_optics() noexcept {
    const auto block = std::atomic_load(&gOpticsBlock);
    if (block) {
        if (const auto decoded = pfx::decode_optics(*block))
            return *decoded;
    }
    return pfx::OpticsSettings{};
}

::optical_dof::Settings current_optical_dof() noexcept {
    const auto block = std::atomic_load(&gOpticalDofBlock);
    if (block) {
        if (const auto decoded = ::optical_dof::decode(*block))
            return *decoded;
    }
    return ::optical_dof::Settings{};
}

::optical_dof::KeyframeTrack current_optical_dof_keyframes() noexcept {
    const auto block = std::atomic_load(&gOpticalDofKeysBlock);
    if (block) {
        if (const auto decoded = ::optical_dof::decode_keyframes(*block))
            return *decoded;
    }
    return ::optical_dof::KeyframeTrack{};
}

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

}

void poll_editor_block(const unsigned char* memory) noexcept {
    if (!memory)
        return;
    try {
        accept_seqlocked(memory + pfx::kWireOffset, gBlock,
                         [](const pfx::Wire& w) { return pfx::decode(w).has_value(); });
        accept_seqlocked(memory + pfx::kOpticsOffset, gOpticsBlock,
                         [](const pfx::OpticsWire& w) { return pfx::decode_optics(w).has_value(); });
        accept_seqlocked(memory + ::optical_dof::kWireOffset, gOpticalDofBlock,
                         [](const ::optical_dof::Wire& w) {
                             return ::optical_dof::decode(w).has_value();
                         });
        accept_seqlocked(memory + ::optical_dof::kKeyframesWireOffset, gOpticalDofKeysBlock,
                         [](const ::optical_dof::KeyframesWire& w) {
                             return ::optical_dof::decode_keyframes(w).has_value();
                         });
        if (const auto settings = current())
            build_lut(*settings);
    } catch (...) {
    }
}

void publish_view(float horizontal_fov_deg, double shot_phase, bool paused,
                  double replay_time, double dof_time_s) noexcept {
    View next;
    next.valid = true;
    next.fov = std::isfinite(horizontal_fov_deg) ? horizontal_fov_deg : 0.0f;
    next.shot_phase = std::isfinite(shot_phase) ? shot_phase : -1.0;
    next.paused = paused;
    next.time = std::isfinite(replay_time) ? replay_time : -1.0;
    next.dof_time_s = std::isfinite(dof_time_s) ? dof_time_s : -1.0;
    std::lock_guard<std::mutex> lock(gViewMutex);
    gView = next;
}

void publish_rack_focus(double distance, bool active) noexcept {
    if (active && std::isfinite(distance) && distance >= 10.0) {
        gRackFocusDist.store(distance, std::memory_order_relaxed);
        gRackFocusActive.store(true, std::memory_order_release);
    } else {
        gRackFocusActive.store(false, std::memory_order_release);
    }
}

bool live_rack_focus_distance(float& out_dist) noexcept {
    if (!gRackFocusActive.load(std::memory_order_acquire))
        return false;
    const double d = gRackFocusDist.load(std::memory_order_relaxed);
    if (!std::isfinite(d) || d < 10.0)
        return false;
    out_dist = static_cast<float>(d);
    return true;
}

std::uint32_t settings_generation() noexcept {
    static std::shared_ptr<const pfx::Wire> seen;
    static std::shared_ptr<const pfx::OpticsWire> seen_optics;
    static std::shared_ptr<const ::optical_dof::Wire> seen_odof;
    static std::shared_ptr<const ::optical_dof::KeyframesWire> seen_odof_keys;
    static std::uint32_t generation = 0;
    auto now = std::atomic_load(&gBlock);
    auto now_optics = std::atomic_load(&gOpticsBlock);
    auto now_odof = std::atomic_load(&gOpticalDofBlock);
    auto now_odof_keys = std::atomic_load(&gOpticalDofKeysBlock);
    if (now != seen || now_optics != seen_optics || now_odof != seen_odof ||
        now_odof_keys != seen_odof_keys) {
        seen = std::move(now);
        seen_optics = std::move(now_optics);
        seen_odof = std::move(now_odof);
        seen_odof_keys = std::move(now_odof_keys);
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

bool panel_optics(pfx::OpticsSettings& out) noexcept {
    const auto block = std::atomic_load(&gOpticsBlock);
    if (!block) {
        out = pfx::OpticsSettings{};
        return false;
    }
    if (const auto decoded = pfx::decode_optics(*block)) {
        out = *decoded;
        return true;
    }
    return false;
}

bool panel_optical_dof(::optical_dof::Settings& out) noexcept {
    const auto block = std::atomic_load(&gOpticalDofBlock);
    if (!block) {
        out = ::optical_dof::Settings{};
        return false;
    }
    if (const auto decoded = ::optical_dof::decode(*block)) {
        out = *decoded;
        return true;
    }
    return false;
}

bool panel_optical_dof_keyframes(::optical_dof::KeyframeTrack& out) noexcept {
    const auto block = std::atomic_load(&gOpticalDofKeysBlock);
    if (!block) {
        out = ::optical_dof::KeyframeTrack{};
        return false;
    }
    if (const auto decoded = ::optical_dof::decode_keyframes(*block)) {
        out = *decoded;
        return true;
    }
    out = ::optical_dof::KeyframeTrack{};
    return false;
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

bool wants_optical_dof() noexcept {
    return current_optical_dof().enabled();
}

bool wants_scene_depth() noexcept {
    const auto w2 = editor_wave2_post_fx();
    return (w2 && (w2->god_rays() || w2->peaking())) || wants_optical_dof();
}

bool wants_pre_tonemap() noexcept {
    const auto w2 = editor_wave2_post_fx();
    return w2 && w2->pre_tonemap_post_fx();
}

bool wants_render() noexcept {
    const auto settings = current();
    const auto optics = current_optics();
    const auto w2 = editor_wave2_post_fx();
    const bool rays = w2 && w2->god_rays();
    const bool pre_tm = w2 && w2->pre_tonemap_post_fx();
    const bool odof = wants_optical_dof();
    if (!odof)
        gOpticalDof.note_idle_frame();
    if ((settings && settings->any_active()) || optics.any_active() || rays || pre_tm || odof) {
        if (!video::shutter_accumulating())
            gResolveRenderer.note_idle_frame();
        return true;
    }
    if (gRenderer.note_idle_frame() && !wants_scene_depth()) {
        gDepth.reset();
        gCalib.reset();
    }
    gResolveRenderer.note_idle_frame();
    return false;
}

ID3D11ShaderResourceView* render_optical_dof(ID3D11Device* device, ID3D11DeviceContext* context,
                                             ID3D11ShaderResourceView* linear_hdr_srv,
                                             std::uint32_t hdr_w, std::uint32_t hdr_h,
                                             const depth::SceneFrame* scene_sample) noexcept {
    try {
        const auto base_odof = current_optical_dof();
        if (!base_odof.enabled() || !device || !context || !linear_hdr_srv || !scene_sample ||
            !video::post_fx_allowed())
            return nullptr;
        View view;
        {
            std::lock_guard<std::mutex> lock(gViewMutex);
            view = gView;
        }
        const double eval_t = (view.valid && view.dof_time_s >= 0.0)
                                  ? view.dof_time_s
                                  : ((view.valid && view.shot_phase >= 0.0) ? view.shot_phase
                                                                            : 0.0);
        const auto odof =
            ::optical_dof::evaluate_at(base_odof, current_optical_dof_keyframes(), eval_t);
        depth::DepthViewportRect vp{};
        ID3D11ShaderResourceView* depth_srv = prepare_depth(device, context, scene_sample, vp);
        if (!depth_srv)
            return nullptr;
        const depth::DepthViewportRect calib_vp =
            scene_sample->view_viewport().valid() ? scene_sample->view_viewport() : vp;
        update_calibration(device, context, scene_sample, calib_vp);
        ::optical_dof_dx11::DepthInputs din{};
        din.reversed_z = true;
        if (gCalib.valid && gCalib.valid_vp == calib_vp && gCalib.projection.valid()) {
            din.has_projection = true;
            for (int i = 0; i < 4; ++i)
                din.inv_z[i] = static_cast<float>(gCalib.projection.inverse_z[i]);
            din.vp_min = static_cast<float>(gCalib.projection.viewport_min);
            din.vp_max = static_cast<float>(gCalib.projection.viewport_max);
        }
        if (odof.rack_link() && gRackFocusActive.load(std::memory_order_acquire)) {
            din.focus_override = static_cast<float>(gRackFocusDist.load(std::memory_order_relaxed));
            din.focus_override_active = true;
        }
        return gOpticalDof.render(device, context, linear_hdr_srv, depth_srv, hdr_w, hdr_h, odof,
                                  din);
    } catch (...) {
        return nullptr;
    }
}

bool render_pre_tonemap(ID3D11Device* device, ID3D11DeviceContext* context,
                        ID3D11RenderTargetView* target,
                        ID3D11ShaderResourceView* linear_hdr_srv,
                        std::uint32_t hdr_w, std::uint32_t hdr_h,
                        bool layered_export, bool is_pip_capture,
                        float fov_override, bool force_optical_dof) noexcept {
    try {
        const auto w2 = editor_wave2_post_fx();
        const bool w2_pre_tm = w2 && w2->pre_tonemap_post_fx();
        if ((!w2_pre_tm && !force_optical_dof) || !linear_hdr_srv || !device || !context || !target)
            return false;
        if (!video::post_fx_allowed())
            return false;
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        target->GetResource(&resource);
        Microsoft::WRL::ComPtr<ID3D11Texture2D> back_buffer;
        if (!resource || FAILED(resource.As(&back_buffer)))
            return false;
        const auto settings_opt = current();
        const auto optics = current_optics();
        pfx::Settings settings = settings_opt ? *settings_opt : pfx::Settings{};
        if (video::shutter_accumulating())
            settings.flags &= ~pfx::kFlagGrain;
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
        const bool still_color_override =
            optics.still_warp() && video::current_plate() == video::Plate::Color &&
            (settings.flags & pfx::kFlagWarpHold) == 0;
        frame.allow_warp =
            (!layered_export || still_color_override) &&
            (settings.flags & pfx::kFlagWarpHold) == 0;
        frame.linear_hdr_srv = linear_hdr_srv;
        frame.linear_hdr_w = hdr_w;
        frame.linear_hdr_h = hdr_h;
        frame.odt_mode = w2 ? w2->odt_mode() : 0u;
        frame.lut_shaper = w2 ? w2->lut_shaper() : 0u;
        std::shared_ptr<const pfx::LutTexels> lut;
        if (settings.on(pfx::kToggleLut)) {
            const auto state = std::atomic_load(&gLut);
            if (state && state->key == lut_key(settings))
                lut = state->texels;
        }
        return gRenderer.render(device, context, back_buffer.Get(), settings, frame, lut, optics,
                                target);
    } catch (...) {
        return false;
    }
}

void render(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
            bool layered_export, bool is_pip_capture, float fov_override,
            const depth::SceneFrame* scene_sample, bool skip_composite) noexcept {
    try {
        auto settings_opt = current();
        const auto optics = current_optics();
        const auto w2 = editor_wave2_post_fx();
        const bool rays = w2 && w2->god_rays();
        const bool pfx_on = !skip_composite &&
                            ((settings_opt && settings_opt->any_active()) || optics.any_active());
        if ((!pfx_on && !rays) || !device || !context || !target)
            return;
        if (!video::post_fx_allowed())
            return;
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        target->GetResource(&resource);
        Microsoft::WRL::ComPtr<ID3D11Texture2D> back_buffer;
        if (!resource || FAILED(resource.As(&back_buffer)))
            return;
        if (rays) {
            depth::DepthViewportRect vp{};
            ID3D11ShaderResourceView* depth_srv = prepare_depth(device, context, scene_sample, vp);
            pfx::DepthParams dp{};
            dp.reversed_z = true;
            gRenderer.render_god_rays(device, context, back_buffer.Get(), depth_srv, *w2, dp,
                                      target);
        }
        if (!pfx_on)
            return;
        pfx::Settings settings = settings_opt ? *settings_opt : pfx::Settings{};
        if (video::shutter_accumulating())
            settings.flags &= ~pfx::kFlagGrain;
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
        const bool still_color_override =
            optics.still_warp() && video::current_plate() == video::Plate::Color &&
            (settings.flags & pfx::kFlagWarpHold) == 0;
        frame.allow_warp =
            (!layered_export || still_color_override) &&
            (settings.flags & pfx::kFlagWarpHold) == 0;
        std::shared_ptr<const pfx::LutTexels> lut;
        if (settings.on(pfx::kToggleLut)) {
            const auto state = std::atomic_load(&gLut);
            if (state && state->key == lut_key(settings))
                lut = state->texels;
        }
        gRenderer.render(device, context, back_buffer.Get(), settings, frame, lut, optics, target);
    } catch (...) {
    }
}

void render_viewfinder(ID3D11Device* device, ID3D11DeviceContext* context,
                       ID3D11RenderTargetView* target,
                       const depth::SceneFrame* scene_sample) noexcept {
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
        ID3D11ShaderResourceView* depth_srv = nullptr;
        pfx::DepthParams dp{};
        dp.reversed_z = true;
        if (w2->peaking() && scene_sample) {
            depth::DepthViewportRect vp{};
            depth_srv = prepare_depth(device, context, scene_sample, vp);
            if (depth_srv) {
                const depth::DepthViewportRect calib_vp =
                    scene_sample->view_viewport().valid() ? scene_sample->view_viewport() : vp;
                update_calibration(device, context, scene_sample, calib_vp);
                if (gCalib.valid && gCalib.valid_vp == calib_vp && gCalib.projection.valid()) {
                    dp.has_projection = true;
                    for (int i = 0; i < 4; ++i)
                        dp.inv_z[i] = static_cast<float>(gCalib.projection.inverse_z[i]);
                    dp.vp_min = static_cast<float>(gCalib.projection.viewport_min);
                    dp.vp_max = static_cast<float>(gCalib.projection.viewport_max);
                }
            }
        }
        gRenderer.render_viewfinder(device, context, back_buffer.Get(), depth_srv, *w2, dp, target);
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
        pfx::Settings grain;
        grain.flags = pfx::kFlagGrain;
        grain.warp = pfx::kWarpOff;
        grain.values[pfx::kGrainAmount] = settings->value(pfx::kGrainAmount);
        grain.values[pfx::kGrainSize] = settings->value(pfx::kGrainSize);
        pfx::FrameInputs frame;
        frame.allow_warp = false;
        frame.grain_frame = std::uint32_t(output_frame % 4294967296ull);
        gResolveRenderer.render(device, context, resolved, grain, frame, nullptr);
    } catch (...) {
    }
}

bool active_lut_srv(ID3D11Device* device, ID3D11ShaderResourceView*& out_srv,
                    std::uint32_t& out_size, float out_min[3], float out_max[3]) noexcept {
    out_srv = nullptr;
    out_size = 0;
    try {
        if (!device)
            return false;
        const auto state = std::atomic_load(&gLut);
        if (!state || !state->texels)
            return false;
        out_srv = gResolveRenderer.ensure_lut_srv(device, state->texels, out_size, out_min, out_max);
        return out_srv != nullptr;
    } catch (...) {
        out_srv = nullptr;
        out_size = 0;
        return false;
    }
}

void release() noexcept {
    gOpticalDof.release();
    gDepth.reset();
    gCalib.reset();
    gRenderer.release();
    gResolveRenderer.release();
}

}
