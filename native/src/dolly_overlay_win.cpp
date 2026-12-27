#include "dolly_overlay.hpp"
#include "dolly_overlay_panel.hpp"
#include "dolly_overlay_assets.hpp"
#include "dolly_sandbox_catalog.hpp"
#include "dolly_editor.hpp"
#include "dolly_bone_picker.hpp"
#include "dolly_visualization.hpp"
#include "dolly_visualization_runtime.hpp"
#include "dolly_video.hpp"
#include "dolly_depth_live.hpp"
#include "dolly_depth_scene.hpp"
#include "dolly_hdr_tap.hpp"
#include "dolly_cryptomatte.hpp"
#include "dolly_render_class.hpp"
#include "dolly_player_capture.hpp"
#include "dolly_media.hpp"
#include "dolly_reshade.hpp"
#include "dolly_weather_runtime.hpp"
#include "dolly_hero_relight_dx11.hpp"
#include "dolly_custom_mesh_dx11.hpp"
#include "dolly_optical_sampler.hpp"
#include "dolly_lens_rain_runtime.hpp"
#include "dolly_post_fx_runtime.hpp"
#include "dolly_camera_pip.hpp"
#include "dolly_camera_pip_runtime.hpp"
#include "dolly_retry_backoff.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_cut_thumbs.hpp"
#include "dolly_rail_kit.hpp"
#include "MinHook.h"
#include <d3d11_1.h>
#include "dolly_camera_pip_dx11.hpp"
#include <dxgi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace dolly {
namespace {
using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using ResizeFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using ReleaseFn = ULONG(STDMETHODCALLTYPE*)(IDXGISwapChain*);
PresentFn original_present = nullptr;
ResizeFn original_resize = nullptr;
ReleaseFn original_release = nullptr;
std::atomic<bool> installed{false}, enabled{false}, resizing{false};
std::atomic<bool> renderer_pressure{false};
std::atomic<bool> rail_drawers_open{false}, rail_escape_requested{false};
std::atomic<bool> sandbox_interaction_active{false}, sandbox_cancel_requested{false};
std::atomic<std::uint32_t> scene_transform_keys_mask{0};
std::atomic<bool> anim_dock_open{false};
std::atomic<bool> curve_ease_key_live{false};
bool rail_background_attempted = false; // render-lock-owned, reset with the device
bool shader_notice_art_attempted = false;
std::atomic<std::uint64_t> diagnostic_present{0}, diagnostic_panel{0}, diagnostic_init_attempts{0},
    diagnostic_init_successes{0}, diagnostic_releases{0}, diagnostic_resizes{0};
std::atomic<std::uint64_t> diagnostic_draw{0}, diagnostic_guides{0}, diagnostic_overlay_last_us{0},
    diagnostic_overlay_max_us{0}, diagnostic_present_last_us{0}, diagnostic_present_max_us{0},
    diagnostic_lock_skips{0}, diagnostic_overlay_active_ms{0}, diagnostic_present_active_ms{0},
    diagnostic_guide_lines{0}, diagnostic_guide_labels{0}, diagnostic_grid{0};
std::atomic<const char*> last_error{"Waiting for the DirectX 11 game window."};
std::recursive_mutex render_mutex;
struct InputMessage {
    HWND window;
    UINT message = 0;
    WPARAM wparam = 0;
    LPARAM lparam = 0;
    unsigned raw_kind = 0;
    int button = 0;
    bool down = false;
    float vertical = 0, horizontal = 0;
};
std::mutex input_mutex;
std::deque<InputMessage> pending_input;
bool input_overflow = false;
IDXGISwapChain* swapchain = nullptr;
std::atomic<IDXGISwapChain*> swapchain_identity{nullptr};
UINT target_width = 0, target_height = 0;
ID3D11Device* device = nullptr;
ID3D11DeviceContext* immediate = nullptr;
ID3D11DeviceContext1* context1 = nullptr;
ID3DDeviceContextState* overlay_state = nullptr;
ID3D11RenderTargetView* target = nullptr;
// ---- Camera-preview PiP (B-16): render-lock-owned ----
// Present drives the burst state machine and the smart-live scheduler from
// the request the panel drew on the previous frame; the view callback
// (bridge_win.cpp) renders the preview camera for the hidden burst frames.
camera_pip::PipScheduleConfig pip_schedule_config() noexcept {
    char settle[16]{}, restore[16]{};
    const DWORD settle_n = GetEnvironmentVariableA("DOLLY_PIP_SETTLE_FRAMES", settle, sizeof(settle));
    const DWORD restore_n =
        GetEnvironmentVariableA("DOLLY_PIP_RESTORE_FRAMES", restore, sizeof(restore));
    return camera_pip::with_frame_overrides(camera_pip::PipScheduleConfig{},
                                            settle_n && settle_n < sizeof(settle) ? settle : nullptr,
                                            restore_n && restore_n < sizeof(restore) ? restore
                                                                                    : nullptr);
}
::pip_dx11::Resources pip_resources;
camera_pip::PipBurstMachine pip_machine;
camera_pip::PipDirtyScheduler pip_scheduler{pip_schedule_config()};
camera_pip::BurstTargetLatch<camera_pip::PipCameraTarget> pip_latch;
bool pip_texture_ready = false;
bool pip_drawn = false;
double pip_now_ms() noexcept {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
        .count();
}
void pip_abort_burst(bool release_textures) noexcept {
    pip_latch.clear();
    if (pip_machine.reset()) {
        camera_pip::note_abort();
        pip_scheduler.note_burst_end(pip_now_ms());
    } else {
        camera_pip::clear_target();
    }
    if (release_textures) {
        pip_resources.release_textures();
        pip_texture_ready = false;
    }
}
void pip_reclaim_transient() noexcept {
    if (pip_resources.transient_bytes())
        pip_resources.release_transient();
    if (weather_runtime::pip_surface_bytes())
        weather_runtime::reclaim_pip_surfaces();
}
ID3D11Texture2D* picker_portrait_texture = nullptr;
ID3D11ShaderResourceView* picker_portrait_view = nullptr;
ID3D11ShaderResourceView* rail_background_view = nullptr;
ID3D11ShaderResourceView* help_card_backdrop_view = nullptr;
ID3D11ShaderResourceView* help_card_emblem_view = nullptr;
ID3D11ShaderResourceView* shader_notice_icon_view = nullptr;
ID3D11ShaderResourceView* shader_notice_chalk_view = nullptr;
DXGI_FORMAT picker_portrait_format = DXGI_FORMAT_UNKNOWN;
std::uint32_t picker_portrait_captured_request = 0;
ImGuiContext* imgui = nullptr;
OverlayPanel panel_ui;
std::atomic<HWND> game_window{nullptr};
bool win32_ready = false, dx11_ready = false, last_panel = false;
depth::LiveDepth depth_live;
std::shared_ptr<depth::SceneTracker> depth_tracker;
bool media_suspended = false;
RetryBackoff initialization_backoff{2, 60};
bool initialization_costly = false;
constexpr wchar_t kWindowProperty[] = L"DeadlockDolly.Overlay.OriginalWindowProcedure";

struct GuiContextScope {
    ImGuiContext* previous;
    explicit GuiContextScope(ImGuiContext* current) : previous(ImGui::GetCurrentContext()) {
        ImGui::SetCurrentContext(current);
    }
    ~GuiContextScope() { ImGui::SetCurrentContext(previous); }
};

struct DiagnosticTimer {
    std::atomic<std::uint64_t>& last;
    std::atomic<std::uint64_t>& maximum;
    std::atomic<std::uint64_t>& active_since;
    LARGE_INTEGER begin{};
    static LONGLONG frequency() noexcept {
        static const LONGLONG value = []() {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            return f.QuadPart;
        }();
        return value;
    }
    DiagnosticTimer(std::atomic<std::uint64_t>& last_value,
                    std::atomic<std::uint64_t>& maximum_value,
                    std::atomic<std::uint64_t>& active_value) noexcept
        : last(last_value), maximum(maximum_value), active_since(active_value) {
        active_since.store(GetTickCount64(), std::memory_order_relaxed);
        QueryPerformanceCounter(&begin);
    }
    ~DiagnosticTimer() {
        LARGE_INTEGER end{};
        QueryPerformanceCounter(&end);
        const auto hz = frequency();
        const auto duration =
            hz > 0 && end.QuadPart >= begin.QuadPart
                ? std::uint64_t(double(end.QuadPart - begin.QuadPart) * 1000000.0 / double(hz))
                : 0;
        last.store(duration, std::memory_order_relaxed);
        auto prior = maximum.load(std::memory_order_relaxed);
        while (prior < duration &&
               !maximum.compare_exchange_weak(prior, duration, std::memory_order_relaxed)) {
        }
        active_since.store(0, std::memory_order_relaxed);
    }
};

template <typename T> void release(T*& object) noexcept {
    if (object) {
        object->Release();
        object = nullptr;
    }
}
LRESULT CALLBACK window_proc(HWND, UINT, WPARAM, LPARAM);

void release_target() noexcept {
    release(target);
}
// Source 2's DX11 reverse-Z spritecard pass (F_REVERSE_DEPTH = 1, e.g.
// particles/environmental/storm_glow_01.vpcf) drops out when CPU submission
// queues frames ahead of GPU completion. A lightweight D3D11_QUERY_EVENT fence
// bounds in-flight GPU queue depth without modifying game CVars or map assets.
struct FrameLatencyFence {
    static constexpr unsigned kSlots = 1;
    std::array<ID3D11Query*, kSlots> queries{};
    std::array<bool, kSlots> issued{};
    unsigned cursor = 0;

    void reset() noexcept {
        for (unsigned i = 0; i < kSlots; ++i) {
            release(queries[i]);
            issued[i] = false;
        }
        cursor = 0;
    }

    void step_locked(ID3D11Device* dev, ID3D11DeviceContext* ctx,
                     ID3D11DeviceContext*& out_ctx, ID3D11Query*& out_wait) noexcept {
        if (!dev || !ctx)
            return;
        D3D11_QUERY_DESC desc{};
        desc.Query = D3D11_QUERY_EVENT;
        for (unsigned i = 0; i < kSlots; ++i) {
            if (!queries[i] && FAILED(dev->CreateQuery(&desc, &queries[i]))) {
                reset();
                return;
            }
        }
        const unsigned curr = cursor % kSlots;
        ctx->End(queries[curr]);
        issued[curr] = true;
        const unsigned wait_idx = (kSlots == 1) ? 0u : ((curr + 1u) % kSlots);
        cursor = (curr + 1u) % kSlots;
        if (issued[wait_idx] && queries[wait_idx]) {
            out_ctx = ctx;
            out_ctx->AddRef();
            out_wait = queries[wait_idx];
            out_wait->AddRef();
        }
    }
};
FrameLatencyFence frame_fence;

void wait_frame_fence(ID3D11DeviceContext* ctx, ID3D11Query* query) noexcept {
    if (!ctx || !query)
        return;
    BOOL done = FALSE;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    for (;;) {
        const HRESULT hr = ctx->GetData(query, &done, sizeof(done), 0);
        if (hr == S_OK && done)
            return;
        if (hr != S_FALSE)
            return;
        if (std::chrono::steady_clock::now() >= deadline)
            return;
        SwitchToThread();
    }
}
void clear_pending_input() {
    std::lock_guard<std::mutex> lock(input_mutex);
    pending_input.clear();
    input_overflow = false;
}
int overlay_focus_message(UINT msg, WPARAM wparam) noexcept {
    switch (msg) {
    case WM_KILLFOCUS:
        return 0;
    case WM_SETFOCUS:
        return 1;
    case WM_ACTIVATEAPP:
        return wparam ? 1 : 0;
    case WM_ACTIVATE:
        return LOWORD(wparam) == WA_INACTIVE || HIWORD(wparam) != 0 ? 0 : 1;
    default:
        return -1;
    }
}
bool imgui_latest_focus(ImGuiIO& io) {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    for (int n = g.InputEventsQueue.Size - 1; n >= 0; --n)
        if (g.InputEventsQueue[n].Type == ImGuiInputEventType_Focus)
            return g.InputEventsQueue[n].AppFocused.Focused;
    return !io.AppFocusLost;
}
void sync_imgui_focus(ImGuiIO& io, bool focused) {
    if (!focused)
        io.ClearEventsQueue();
    io.ClearInputKeys();
    io.ClearInputMouse();
    io.AddFocusEvent(focused);
}
void feed_window_input(const InputMessage& message) {
    // The official Win32 mouse handler changes OS capture and cursor ownership.
    // Never replay those side effects from Present: the game's window thread
    // may be waiting for this frame. Dolly also must not release a mouse capture
    // that belongs to Deadlock's hero/replay UI. Mouse events only update ImGui.
    auto& io = ImGui::GetIO();
    const auto msg = message.message;
    if (panel_ui.lite_mode() && message.wparam == VK_TAB &&
        (msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP))
        return;
    int button = -1;
    bool down = false;
    switch (msg) {
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        button = 0;
        down = true;
        break;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONDBLCLK:
        button = 1;
        down = true;
        break;
    case WM_MBUTTONDOWN:
    case WM_MBUTTONDBLCLK:
        button = 2;
        down = true;
        break;
    case WM_XBUTTONDOWN:
    case WM_XBUTTONDBLCLK:
        button = HIWORD(message.wparam) == XBUTTON1 ? 3 : 4;
        down = true;
        break;
    case WM_LBUTTONUP:
        button = 0;
        break;
    case WM_RBUTTONUP:
        button = 1;
        break;
    case WM_MBUTTONUP:
        button = 2;
        break;
    case WM_XBUTTONUP:
        button = HIWORD(message.wparam) == XBUTTON1 ? 3 : 4;
        break;
    case WM_MOUSEMOVE:
        io.AddMousePosEvent(float(static_cast<short>(LOWORD(message.lparam))),
                            float(static_cast<short>(HIWORD(message.lparam))));
        return;
    case WM_MOUSEWHEEL:
        io.AddMouseWheelEvent(0, float(static_cast<short>(HIWORD(message.wparam))) / WHEEL_DELTA);
        return;
    case WM_MOUSEHWHEEL:
        io.AddMouseWheelEvent(-float(static_cast<short>(HIWORD(message.wparam))) / WHEEL_DELTA, 0);
        return;
    case WM_SETCURSOR:
        return;
    default:
        break;
    }
    if (button >= 0) {
        io.AddMouseButtonEvent(button, down);
        return;
    }
    if (const int focus = overlay_focus_message(msg, message.wparam); focus >= 0) {
        if (imgui_latest_focus(io) != (focus == 1))
            sync_imgui_focus(io, focus == 1);
        return;
    }
    // Keyboard and text handling do not change Win32 mouse ownership.
    if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) {
        ImGui_ImplWin32_WndProcHandler(message.window, msg, message.wparam, message.lparam);
        if ((msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) &&
            message.wparam == VK_MENU) {
            const bool key_down = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
            const bool right_alt = (message.lparam & (1 << 24)) != 0;
            io.AddKeyEvent(right_alt ? ImGuiKey_RightAlt : ImGuiKey_LeftAlt, key_down);
        }
    }
}
int pending_focus_state() {
    std::lock_guard<std::mutex> lock(input_mutex);
    for (auto it = pending_input.rbegin(); it != pending_input.rend(); ++it)
        if (it->raw_kind == 0)
            if (const int focus = overlay_focus_message(it->message, it->wparam); focus >= 0)
                return focus;
    return -1;
}
void feed_pending_input() {
    std::deque<InputMessage> messages;
    bool overflow = false;
    {
        std::lock_guard<std::mutex> lock(input_mutex);
        messages.swap(pending_input);
        overflow = input_overflow;
        input_overflow = false;
    }
    if (overflow) {
        ImGui::GetIO().ClearInputKeys();
        ImGui::GetIO().ClearInputMouse();
    }
    for (const auto& message : messages)
        if (message.window == game_window) {
            auto& io = ImGui::GetIO();
            if (message.raw_kind == 1)
                io.AddMouseButtonEvent(message.button, message.down);
            else if (message.raw_kind == 2)
                io.AddMouseWheelEvent(message.horizontal, message.vertical);
            else {
                feed_window_input(message);
                if (message.raw_kind == 3) {
                    io.AddKeyEvent(ImGuiMod_Ctrl, (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0);
                    io.AddKeyEvent(ImGuiMod_Shift, (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0);
                    io.AddKeyEvent(ImGuiMod_Alt, (GetAsyncKeyState(VK_MENU) & 0x8000) != 0);
                    io.AddKeyEvent(ImGuiKey_LeftAlt, (GetAsyncKeyState(VK_LMENU) & 0x8000) != 0);
                    io.AddKeyEvent(ImGuiKey_RightAlt, (GetAsyncKeyState(VK_RMENU) & 0x8000) != 0);
                    io.AddKeyEvent(ImGuiMod_Super, (GetAsyncKeyState(VK_LWIN) & 0x8000) ||
                                                       (GetAsyncKeyState(VK_RWIN) & 0x8000));
                }
            }
        }
}
void reset_depth_lifecycle() noexcept {
    depth_tracker.reset();
    depth::set_scene_tracker(nullptr);
    depth::set_white_clear(false);
    hdr_tap::reset_resources();
    player_capture::crypto_reset_resources();
    classify::probe(false);
    depth_live.clear_device();
}
void release_cut_thumbnails() noexcept;
void release_hero_portraits() noexcept;
void release_device() noexcept {
    rail_drawers_open.store(false);
    anim_dock_open.store(false, std::memory_order_release);
    curve_ease_key_live.store(false, std::memory_order_release);
    editor_set_anim_camera_lock(false);
    rail_escape_requested.store(false);
    panel_ui.cancel_sandbox_interaction();
    sandbox_interaction_active.store(false, std::memory_order_release);
    scene_transform_keys_mask.store(0, std::memory_order_release);
    sandbox_cancel_requested.store(false, std::memory_order_release);
    rail_background_attempted = false;
    shader_notice_art_attempted = false;
    release(rail_background_view);
    rail_kit::SetHelpCardArt(0, 0);
    rail_kit::SetHeroPortraitProvider(nullptr);
    release(help_card_backdrop_view);
    release(help_card_emblem_view);
    panel_ui.set_shader_notice_art(0, 0);
    panel_ui.reset_shader_notice_clock();
    release(shader_notice_icon_view);
    release(shader_notice_chalk_view);
    release_cut_thumbnails();
    release_hero_portraits();
    // Release every thumbnail SRV before the device goes away; a reset must not
    // leave a reference behind.
    sandbox_catalog::textures::release_device_resources();
    reset_depth_lifecycle();
    hdr_tap::set_probe_armed(false, 0, true);
    hdr_tap::set_live_fx_armed(false);
    hdr_tap::reset_resources();
    player_capture::crypto_reset_resources();
    player_capture::hero_matte_reset_resources();
    hero_relight::release_gpu();
    custom_mesh_dx11::release_gpu();
    optical_sampler::clear_config();
    video::reset_resources();
    reshade_release_device();
    weather_runtime::release();
    lens_rain_runtime::release();
    post_fx_runtime::release();
    pip_abort_burst(true);
    pip_resources.release();
    pip_drawn = false;
    panel_ui.cancel_pip_interaction();
    panel_ui.set_pip_frame(0, 0, 0, false, 0);
    editor_force_release_boundless_rmb_look();
    if (device || imgui)
        diagnostic_releases.fetch_add(1, std::memory_order_relaxed);
    editor_overlay_available(false);
    editor_text_input_active(false);
    clear_pending_input();
    release_target();
    release(picker_portrait_view);
    release(picker_portrait_texture);
    picker_portrait_format = DXGI_FORMAT_UNKNOWN;
    picker_portrait_captured_request = 0;
    if (imgui) {
        panel_ui.cancel_position_graph();
        auto* previous = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(imgui);
        panel_ui.flush_layout(true);
        if (dx11_ready)
            ImGui_ImplDX11_Shutdown();
        if (win32_ready)
            ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext(imgui);
        ImGui::SetCurrentContext(previous == imgui ? nullptr : previous);
    }
    imgui = nullptr;
    panel_ui.reset_fonts();
    dx11_ready = win32_ready = last_panel = false;
    release(overlay_state);
    frame_fence.reset();
    release(context1);
    release(immediate);
    release(device);
    if (game_window && IsWindow(game_window)) {
        auto previous = reinterpret_cast<WNDPROC>(GetPropW(game_window, kWindowProperty));
        // Another overlay may have chained our callback. Never overwrite its hook.
        // In that case the property stays until WM_NCDESTROY and our callback simply
        // forwards. The module is pinned so that chained callback remains valid.
        if (previous && reinterpret_cast<WNDPROC>(GetWindowLongPtrW(game_window, GWLP_WNDPROC)) ==
                            window_proc) {
            SetWindowLongPtrW(game_window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(previous));
            RemovePropW(game_window, kWindowProperty);
        }
    }
    game_window = nullptr;
    swapchain = nullptr;
    swapchain_identity.store(nullptr, std::memory_order_release);
    editor_attach_window(nullptr);
}

bool suitable_window(HWND window) noexcept {
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    RECT bounds{};
    return pid == GetCurrentProcessId() && IsWindowVisible(window) &&
           GetAncestor(window, GA_ROOT) == window && GetClientRect(window, &bounds) &&
           bounds.right - bounds.left >= 320 && bounds.bottom - bounds.top >= 200;
}

bool create_target(IDXGISwapChain* chain) noexcept {
    ID3D11Texture2D* buffer = nullptr;
    if (FAILED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&buffer))))
        return false;
    D3D11_TEXTURE2D_DESC description{};
    buffer->GetDesc(&description);
    const HRESULT result = device->CreateRenderTargetView(buffer, nullptr, &target);
    buffer->Release();
    target_width = SUCCEEDED(result) ? description.Width : 0;
    target_height = SUCCEEDED(result) ? description.Height : 0;
    return SUCCEEDED(result);
}

void update_picker_portrait(const PickerFrame& frame) noexcept {
    if (!frame.ready || !frame.catalog || !device ||
        picker_portrait_captured_request == frame.catalog->sequence)
        return;
    picker_portrait_captured_request = frame.catalog->sequence;
    const auto& portrait = frame.catalog->portrait;
    if (portrait.bgra.empty())
        return;
    D3D11_TEXTURE2D_DESC image{};
    image.Width = portrait.width;
    image.Height = portrait.height;
    image.MipLevels = image.ArraySize = 1;
    image.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    image.SampleDesc.Count = 1;
    image.Usage = D3D11_USAGE_IMMUTABLE;
    image.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA pixels{};
    pixels.pSysMem = portrait.bgra.data();
    pixels.SysMemPitch = portrait.width * 4;
    if (FAILED(device->CreateTexture2D(&image, &pixels, &picker_portrait_texture)) ||
        FAILED(device->CreateShaderResourceView(picker_portrait_texture, nullptr,
                                                &picker_portrait_view))) {
        release(picker_portrait_view);
        release(picker_portrait_texture);
    }
}

void release_cut_thumbnails() noexcept {
    void* views[cut_thumbs::kSlots]{};
    cut_thumbs::take_all(views);
    for (void* view : views)
        if (view)
            static_cast<ID3D11ShaderResourceView*>(view)->Release();
}

std::unordered_map<std::string, ID3D11ShaderResourceView*> hero_portrait_views;
void release_hero_portraits() noexcept {
    for (auto& kv : hero_portrait_views)
        release(kv.second);
    hero_portrait_views.clear();
}
ImTextureID lookup_hero_portrait(const char* model_path) noexcept {
    if (!device || !model_path || !*model_path)
        return 0;
    try {
        const auto key = hero_portrait_key(model_path);
        if (key.empty())
            return 0;
        if (const auto it = hero_portrait_views.find(key); it != hero_portrait_views.end())
            return reinterpret_cast<ImTextureID>(it->second);
        if (hero_portrait_views.size() >= 128)
            return 0;
        const auto decoded = editor_hero_portrait(model_path);
        if (!decoded || decoded->bgra.empty() || !decoded->width || !decoded->height)
            return 0;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = decoded->width;
        desc.Height = decoded->height;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{};
        init.pSysMem = decoded->bgra.data();
        init.SysMemPitch = decoded->width * 4;
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* view = nullptr;
        if (FAILED(device->CreateTexture2D(&desc, &init, &tex)))
            return 0;
        const HRESULT made = device->CreateShaderResourceView(tex, nullptr, &view);
        tex->Release();
        if (FAILED(made) || !view)
            return 0;
        hero_portrait_views.emplace(key, view);
        return reinterpret_cast<ImTextureID>(view);
    } catch (...) {
        return 0;
    }
}

float half_to_float(std::uint16_t h) noexcept {
    const std::uint32_t sign = std::uint32_t(h & 0x8000u) << 16;
    std::uint32_t exponent = (h >> 10) & 0x1Fu, mantissa = h & 0x3FFu;
    std::uint32_t bits;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else {
            exponent = 127 - 15 + 1;
            while (!(mantissa & 0x400u)) {
                mantissa <<= 1;
                --exponent;
            }
            mantissa &= 0x3FFu;
            bits = sign | (exponent << 23) | (mantissa << 13);
        }
    } else if (exponent == 31) {
        bits = sign | 0x7F800000u | (mantissa << 13);
    } else {
        bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
    }
    float out;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

void capture_cut_thumbnail(IDXGISwapChain* chain) noexcept {
    std::uint64_t key = 0;
    if (!chain || !device || !immediate || !cut_thumbs::due(key))
        return;
    ID3D11Texture2D* buffer = nullptr;
    if (FAILED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&buffer))))
        return;
    D3D11_TEXTURE2D_DESC desc{};
    buffer->GetDesc(&desc);
    enum class Layout { Rgba8, Bgra8, Rgb10a2, Rgba16f, None };
    Layout layout = Layout::None;
    bool srgb = false;
    switch (desc.Format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        srgb = true;
        [[fallthrough]];
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        layout = Layout::Rgba8;
        break;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        srgb = true;
        [[fallthrough]];
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        layout = Layout::Bgra8;
        break;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        layout = Layout::Rgb10a2;
        break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        layout = Layout::Rgba16f;
        break;
    default:
        break;
    }
    if (layout == Layout::None || desc.Width < cut_thumbs::kWidth ||
        desc.Height < cut_thumbs::kHeight) {
        buffer->Release();
        return;
    }
    ID3D11Texture2D* source = buffer;
    ID3D11Texture2D* resolved = nullptr;
    if (desc.SampleDesc.Count > 1) {
        DXGI_FORMAT resolve_format = desc.Format;
        switch (desc.Format) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            resolve_format = DXGI_FORMAT_R8G8B8A8_UNORM;
            break;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            resolve_format = DXGI_FORMAT_B8G8R8A8_UNORM;
            break;
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:
            resolve_format = DXGI_FORMAT_B8G8R8X8_UNORM;
            break;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            resolve_format = DXGI_FORMAT_R10G10B10A2_UNORM;
            break;
        default:
            break;
        }
        D3D11_TEXTURE2D_DESC single = desc;
        single.Format = resolve_format;
        single.SampleDesc.Count = 1;
        single.SampleDesc.Quality = 0;
        single.Usage = D3D11_USAGE_DEFAULT;
        single.BindFlags = 0;
        single.CPUAccessFlags = 0;
        single.MiscFlags = 0;
        if (FAILED(device->CreateTexture2D(&single, nullptr, &resolved))) {
            buffer->Release();
            return;
        }
        immediate->ResolveSubresource(resolved, 0, buffer, 0, resolve_format);
        source = resolved;
        desc.Format = resolve_format;
    }
    D3D11_TEXTURE2D_DESC staging_desc = desc;
    staging_desc.SampleDesc.Count = 1;
    staging_desc.SampleDesc.Quality = 0;
    staging_desc.MipLevels = staging_desc.ArraySize = 1;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.BindFlags = 0;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging_desc.MiscFlags = 0;
    ID3D11Texture2D* staging = nullptr;
    // Present runs under the render mutex: one scratch image is enough.
    static std::uint8_t pixels[cut_thumbs::kWidth * cut_thumbs::kHeight * 4];
    bool ok = SUCCEEDED(device->CreateTexture2D(&staging_desc, nullptr, &staging));
    if (ok) {
        immediate->CopyResource(staging, source);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        ok = SUCCEEDED(immediate->Map(staging, 0, D3D11_MAP_READ, 0, &mapped));
        if (ok) {
            const auto* base = static_cast<const std::uint8_t*>(mapped.pData);
            auto read = [&](unsigned x, unsigned y, float rgb[3]) {
                const std::uint8_t* row = base + std::size_t(y) * mapped.RowPitch;
                switch (layout) {
                case Layout::Rgba8: {
                    const std::uint8_t* p = row + std::size_t(x) * 4;
                    rgb[0] = p[0], rgb[1] = p[1], rgb[2] = p[2];
                    break;
                }
                case Layout::Bgra8: {
                    const std::uint8_t* p = row + std::size_t(x) * 4;
                    rgb[0] = p[2], rgb[1] = p[1], rgb[2] = p[0];
                    break;
                }
                case Layout::Rgb10a2: {
                    std::uint32_t v;
                    std::memcpy(&v, row + std::size_t(x) * 4, 4);
                    rgb[0] = float(v & 1023u) * (255.0f / 1023.0f);
                    rgb[1] = float((v >> 10) & 1023u) * (255.0f / 1023.0f);
                    rgb[2] = float((v >> 20) & 1023u) * (255.0f / 1023.0f);
                    break;
                }
                default: {
                    std::uint16_t h[4];
                    std::memcpy(h, row + std::size_t(x) * 8, 8);
                    for (int c = 0; c < 3; ++c) {
                        const float linear = std::clamp(half_to_float(h[c]), 0.0f, 1.0f);
                        rgb[c] = 255.0f * std::pow(linear, 1.0f / 2.2f);
                    }
                    break;
                }
                }
            };
            constexpr unsigned kTaps = 4;
            for (unsigned ty = 0; ty < cut_thumbs::kHeight; ++ty)
                for (unsigned tx = 0; tx < cut_thumbs::kWidth; ++tx) {
                    float sum[3]{};
                    for (unsigned sy = 0; sy < kTaps; ++sy)
                        for (unsigned sx = 0; sx < kTaps; ++sx) {
                            const unsigned x = unsigned(
                                (double(tx) + (sx + .5) / kTaps) * desc.Width / cut_thumbs::kWidth);
                            const unsigned y = unsigned(
                                (double(ty) + (sy + .5) / kTaps) * desc.Height / cut_thumbs::kHeight);
                            float rgb[3];
                            read(std::min(x, desc.Width - 1), std::min(y, desc.Height - 1), rgb);
                            for (int c = 0; c < 3; ++c)
                                sum[c] += rgb[c];
                        }
                    std::uint8_t* out = pixels + (std::size_t(ty) * cut_thumbs::kWidth + tx) * 4;
                    for (int c = 0; c < 3; ++c)
                        out[c] = std::uint8_t(std::clamp(sum[c] / float(kTaps * kTaps), 0.0f, 255.0f));
                    out[3] = 255;
                }
            immediate->Unmap(staging, 0);
        }
    }
    release(staging);
    release(resolved);
    buffer->Release();
    if (!ok)
        return;
    D3D11_TEXTURE2D_DESC image{};
    image.Width = cut_thumbs::kWidth;
    image.Height = cut_thumbs::kHeight;
    image.MipLevels = image.ArraySize = 1;
    image.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    image.SampleDesc.Count = 1;
    image.Usage = D3D11_USAGE_IMMUTABLE;
    image.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{};
    data.pSysMem = pixels;
    data.SysMemPitch = cut_thumbs::kWidth * 4;
    ID3D11Texture2D* texture = nullptr;
    ID3D11ShaderResourceView* view = nullptr;
    if (FAILED(device->CreateTexture2D(&image, &data, &texture)))
        return;
    const HRESULT made = device->CreateShaderResourceView(texture, nullptr, &view);
    texture->Release();
    if (FAILED(made) || !view)
        return;
    if (void* evicted = cut_thumbs::store(key, view))
        static_cast<ID3D11ShaderResourceView*>(evicted)->Release();
}

void reset_picker_portrait() noexcept {
    release(picker_portrait_view);
    release(picker_portrait_texture);
    picker_portrait_format = DXGI_FORMAT_UNKNOWN;
    picker_portrait_captured_request = 0;
}
ImTextureID picker_portrait_id() noexcept {
    return reinterpret_cast<ImTextureID>(picker_portrait_view);
}
const PickerPortrait picker_portrait{reset_picker_portrait, update_picker_portrait, picker_portrait_id};

struct DeviceStateScope {
    ID3DDeviceContextState* saved = nullptr;
    DeviceStateScope() { context1->SwapDeviceContextState(overlay_state, &saved); }
    ~DeviceStateScope() {
        immediate->OMSetRenderTargets(0, nullptr, nullptr);
        context1->SwapDeviceContextState(saved, nullptr);
        release(saved);
    }
};

void overlay_timing(const char* message) {
    if (GetEnvironmentVariableW(L"DOLLY_OVERLAY_TIMING", nullptr, 0) == 0)
        return;
    wchar_t dir[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, dir) == 0)
        return;
    wchar_t path[MAX_PATH]{};
    _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%sdolly_overlay_timing.log", dir);
    FILE* file = nullptr;
    if (_wfopen_s(&file, path, L"a") == 0 && file) {
        std::fprintf(file, "%s\n", message);
        std::fclose(file);
    }
}

bool initialize_device(IDXGISwapChain* chain) {
    const ULONGLONG t_start = GetTickCount64();
    ULONGLONG t_phase = t_start;
    auto mark = [&](const char* label) {
        const ULONGLONG now = GetTickCount64();
        char text[160]{};
        std::snprintf(text, sizeof(text), "init %-28s %5llu ms", label, now - t_phase);
        overlay_timing(text);
        t_phase = now;
    };
    diagnostic_init_attempts.fetch_add(1, std::memory_order_relaxed);
    initialization_costly = false;
    DXGI_SWAP_CHAIN_DESC description{};
    if (FAILED(chain->GetDesc(&description)) || !suitable_window(description.OutputWindow))
        return false;
    if (FAILED(chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device)))) {
        last_error = "The presenting game window is not using DirectX 11.";
        return false;
    }
    device->GetImmediateContext(&immediate);
    sandbox_catalog::textures::attach(device);
    ID3D11Device1* device1 = nullptr;
    if (!immediate ||
        FAILED(
            device->QueryInterface(__uuidof(ID3D11Device1), reinterpret_cast<void**>(&device1))) ||
        FAILED(immediate->QueryInterface(__uuidof(ID3D11DeviceContext1),
                                         reinterpret_cast<void**>(&context1)))) {
        last_error = "The DirectX 11.1 context API is unavailable; in-game editor disabled.";
        release(device1);
        release_device();
        return false;
    }
    const D3D_FEATURE_LEVEL feature = device->GetFeatureLevel();
    D3D_FEATURE_LEVEL chosen{};
    const HRESULT state_result = device1->CreateDeviceContextState(
        0, &feature, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device), &chosen, &overlay_state);
    device1->Release();
    if (FAILED(state_result)) {
        last_error = "Could not create an isolated DirectX state for the editor.";
        release_device();
        return false;
    }
    game_window = description.OutputWindow;
    swapchain = chain;
    swapchain_identity.store(chain, std::memory_order_release);
    mark("device_state");
    if (!create_target(chain)) {
        last_error = "Could not create the editor render target.";
        release_device();
        return false;
    }
    mark("create_target");
    initialization_costly = true;
    IMGUI_CHECKVERSION();
    auto* previous = ImGui::GetCurrentContext();
    imgui = ImGui::CreateContext();
    {
        GuiContextScope scope(imgui);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.ConfigFlags = ImGuiConfigFlags_NoMouseCursorChange;
        panel_ui.style_panel();
        panel_ui.initialize_layout();
        const float panel_scale = std::clamp(ImGui_ImplWin32_GetDpiScaleForHwnd(game_window), 1.0f, 2.5f);
        panel_ui.load_panel_fonts(panel_scale);
        panel_ui.set_display_dpi_scale(panel_scale);
        ImGui::GetStyle().ScaleAllSizes(panel_scale);
        win32_ready = ImGui_ImplWin32_Init(game_window);
        if (win32_ready)
            dx11_ready = ImGui_ImplDX11_Init(device, immediate);
    }
    ImGui::SetCurrentContext(previous);
    if (!win32_ready || !dx11_ready) {
        last_error = "Could not initialize the DirectX 11 editor UI.";
        release_device();
        return false;
    }
    mark("imgui_fonts");
    bool gpu_ready = false;
    {
        GuiContextScope scope(imgui);
        DeviceStateScope graphics;
        gpu_ready = ImGui_ImplDX11_CreateDeviceObjects();
    }
    if (!gpu_ready) {
        last_error =
            "Could not compile or create the editor shaders; in-game controls remain disabled.";
        release_device();
        return false;
    }
    mark("device_objects");
    auto prior = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(game_window, GWLP_WNDPROC));
    auto retained = reinterpret_cast<WNDPROC>(GetPropW(game_window, kWindowProperty));
    if (retained && prior == retained) {
        RemovePropW(game_window, kWindowProperty);
        retained = nullptr;
    }
    // If a second overlay chained our window procedure, it remains in that
    // chain after device loss. Reuse it instead of wrapping the chain twice.
    if (!retained) {
        if (!prior || !SetPropW(game_window, kWindowProperty, reinterpret_cast<HANDLE>(prior))) {
            last_error = "Could not attach the editor to the game window.";
            release_device();
            return false;
        }
        SetLastError(0);
        auto replaced =
            SetWindowLongPtrW(game_window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(window_proc));
        if (!replaced && GetLastError() != 0) {
            last_error = "Could not attach editor input to the game window.";
            RemovePropW(game_window, kWindowProperty);
            release_device();
            return false;
        }
        // Preserve the actual previous callback if another hook raced the read.
        if (replaced)
            SetPropW(game_window, kWindowProperty, reinterpret_cast<HANDLE>(replaced));
    }
    last_error = "";
    editor_attach_window(game_window);
    editor_overlay_available(true);
    diagnostic_init_successes.fetch_add(1, std::memory_order_relaxed);
    mark("window_attach");
    {
        char text[160]{};
        std::snprintf(text, sizeof(text), "init TOTAL                     %5llu ms",
                      GetTickCount64() - t_start);
        overlay_timing(text);
    }
    return true;
}

bool try_initialize_device(IDXGISwapChain* chain) {
    const double now = double(GetTickCount64()) / 1000.0;
    if (!initialization_backoff.due(now, reinterpret_cast<std::uintptr_t>(chain)))
        return false;
    if (initialize_device(chain)) {
        initialization_backoff.clear();
        return true;
    }
    if (initialization_costly)
        initialization_backoff.failed(now);
    else
        initialization_backoff.defer(now, 2);
    return false;
}
void suspend_media(IDXGISwapChain* chain) {
    if (media_suspended || chain != swapchain || !immediate)
        return;
    reset_depth_lifecycle();
    hdr_tap::set_probe_armed(false, 0, true);
    hdr_tap::set_live_fx_armed(false);
    hdr_tap::reset_resources();
    player_capture::crypto_reset_resources();
    player_capture::hero_matte_reset_resources();
    hero_relight::release_gpu();
    custom_mesh_dx11::release_gpu();
    optical_sampler::clear_config();
    video::reset_resources();
    pip_abort_burst(true);
    panel_ui.set_pip_frame(0, 0, 0, false, 0);
    reshade_set_enabled(false);
    if (context1 && overlay_state) {
        DeviceStateScope graphics_scope;
        reshade_release_device();
    } else
        reshade_release_device();
    media_suspended = true;
}
void render_overlay(IDXGISwapChain* chain) {
    const auto state = editor_snapshot();
    bool boundless_look = false;
    struct LookRequest {
        bool& on;
        ~LookRequest() { editor_set_boundless_rmb_look(on); }
    } look_request{boundless_look};
    bool pip_stepped = false;
    struct PipFrameGuard {
        bool& stepped;
        ~PipFrameGuard() {
            if (!stepped && !pip_machine.idle())
                pip_abort_burst(false);
        }
    } pip_guard{pip_stepped};
    const bool sandbox_drawn =
        state.enabled && state.focused && state.owner == EditorOwner::Panel &&
        !state.playing && !state.bone_picker && !state.object_picker &&
        !reshade_overlay_open() && !reshade_overlay_pending() &&
        panel_ui.rail_enabled() && !renderer_pressure.load(std::memory_order_acquire) &&
        editor_panel_visible();
    if (!sandbox_drawn) {
        panel_ui.cancel_sandbox_interaction();
        // The PiP's aim, wheel burst, window drag and menu end with it: a
        // gesture stranded behind a picker, ReShade, playback or focus loss
        // must never commit later.
        panel_ui.cancel_pip_interaction();
        sandbox_interaction_active.store(false, std::memory_order_release);
        scene_transform_keys_mask.store(0, std::memory_order_release);
    }
    if (!state.enabled || !state.focused || state.owner != EditorOwner::Panel ||
        state.bone_picker || state.object_picker || renderer_pressure.load()) {
        rail_drawers_open.store(false, std::memory_order_release);
        anim_dock_open.store(false, std::memory_order_release);
        curve_ease_key_live.store(false, std::memory_order_release);
    }
    if (resizing.load(std::memory_order_acquire))
        return;
    const bool media_live = media_session_active();
    if (!media_live)
        depth::set_white_clear(false);
    if (!state.enabled && !media_live && !panel_ui.shader_notice_visible(state)) {
        panel_ui.cancel_position_graph();
        suspend_media(chain);
        return;
    }
    if (renderer_pressure.load(std::memory_order_acquire)) {
        panel_ui.cancel_position_graph();
        // The engine's DirectX 11 vertex-buffer retirement queue is near its
        // 16-bit capacity. Stop all optional Dolly rendering (effects, capture
        // and the editor) so the engine can retire queued buffers and avoid the
        // fatal "EnsureCapacity allocation count overflow". The editor itself
        // stays alive and resumes automatically once pressure clears.
        suspend_media(chain);
        return;
    }
    media_suspended = false;
    if (!swapchain) {
        if (!try_initialize_device(chain))
            return;
    }
    if (chain != swapchain) {
        DXGI_SWAP_CHAIN_DESC replacement{};
        if (FAILED(chain->GetDesc(&replacement)) || replacement.OutputWindow != game_window ||
            !suitable_window(replacement.OutputWindow))
            return;
        release_device();
        if (!try_initialize_device(chain))
            return;
    }
    if (!target && !create_target(chain))
        return;
    player_capture::present_boundary(immediate);
    if (player_capture::layout_hook_requested())
        player_capture::install_layout_hook(device);
    if (player_capture::draw_hooks_requested())
        player_capture::draw_hooks_result(depth::install_scene_hooks(device, immediate));
    if (player_capture::producer_hook_requested())
        player_capture::install_producer_hook();
    depth::SceneFrame scene_frame{};
    const depth::SceneFrame* scene_sample = nullptr;
    hdr_tap::CapturedFrame hdr_frame{};
    hdr_tap::CapturedFrame* hdr_sample = nullptr;
    hdr_tap::GpuTapView hdr_gpu{};
    bool hdr_frame_latched = false;
    struct HdrTapFrameGuard {
        bool& latched;
        ~HdrTapFrameGuard() {
            if (latched) hdr_tap::end_frame();
        }
    } hdr_frame_guard{hdr_frame_latched};
    crypto::CapturedFrame crypto_frame{};
    crypto::CapturedFrame* crypto_sample = nullptr;
    bool crypto_frame_latched = false;
    struct CryptoFrameGuard {
        bool& latched;
        ~CryptoFrameGuard() {
            if (latched) player_capture::crypto_end_frame();
        }
    } crypto_frame_guard{crypto_frame_latched};
    bool hero_matte_latched = false;
    struct HeroMatteFrameGuard {
        bool& latched;
        ~HeroMatteFrameGuard() {
            if (latched) player_capture::hero_matte_end_frame();
        }
    } hero_matte_frame_guard{hero_matte_latched};
    {
        const auto editor = editor_snapshot();
        const auto snapshot = video::status();
        const bool hdr_recording = video::wants_hdr_tap();
        const bool hdr_probing = hdr_tap::probe_armed();
        const bool optical_dof_on = post_fx_runtime::wants_optical_dof();
        const bool hdr_live_fx = post_fx_runtime::wants_pre_tonemap() || optical_dof_on;
        hdr_tap::set_live_fx_armed(media_session_active() && hdr_live_fx);
        const bool crypto_recording = video::wants_crypto();
        if (crypto_recording)
            crypto_frame_latched = true;
        const bool hero_relight_on = hero_relight::wants_render();
        const bool custom_mesh_on = custom_mesh_dx11::wants_render();
        const auto opt_params = optical_sampler::active_frame_params();
        player_capture::hero_matte_set_armed(media_session_active() && hero_relight_on);
        if (media_session_active() && hero_relight_on)
            hero_matte_latched = true;
        const bool shutter_linear = video::shutter_linear_active();
        const bool shutter_active = video::shutter_accumulating();
        if (media_session_active() &&
            (hdr_recording || hdr_probing || hdr_live_fx || crypto_recording || hero_relight_on ||
             opt_params.active)) {
            depth::install_scene_hooks(device, immediate);
            depth::install_crypto_multidraw_hooks();
            if (hdr_tap::install_hooks(device, immediate)) {
                const bool should_consume =
                    hdr_probing || video::present_should_capture(snapshot.state, editor.focused);
                const std::uint32_t tap_mode =
                    hdr_recording ? video::hdr_tap_mode()
                                  : (hdr_probing ? hdr_tap::probe_tap_mode() : aov::kTapModeAuto);
                if (hdr_recording || hdr_probing || hdr_live_fx) {
                    hdr_frame_latched = true;
                    const bool live_only = !hdr_recording && !hdr_probing && hdr_live_fx;
                    hdr_tap::acquire_gpu_tap(device, immediate, tap_mode, hdr_gpu, live_only);
                }
                if (should_consume && ((hdr_recording && !shutter_linear) || hdr_probing)) {
                    const bool req_proof = hdr_recording ? video::hdr_tap_require_proof()
                                                         : hdr_tap::probe_require_hdr_proof();
                    if (hdr_tap::consume_frame(device, immediate, tap_mode, req_proof, hdr_frame,
                                               false)) {
                        hdr_sample = &hdr_frame;
                    }
                }
                if (crypto_recording && !shutter_active &&
                    video::present_should_capture(snapshot.state, editor.focused)) {
                    if (player_capture::crypto_deposit_sample(device, immediate, 1.0f, true) &&
                        player_capture::crypto_resolve_frame(device, immediate, video::crypto_mask(),
                                                             1.0f, crypto_frame)) {
                        crypto_sample = &crypto_frame;
                    } else if (crypto_frame.overflow) {
                        crypto_sample = &crypto_frame;
                    }
                }
            }
        }
        if (media_session_active() && (snapshot.state == video::State::starting ||
                                       snapshot.state == video::State::recording ||
                                       editor.focused || weather_runtime::wants_scene_depth() ||
                                       post_fx_runtime::wants_scene_depth() ||
                                       hero_relight_on || custom_mesh_on)) {
            UINT depth_width = snapshot.width, depth_height = snapshot.height;
            if ((!depth_width || !depth_height) && chain) {
                ID3D11Texture2D* buffer = nullptr;
                if (SUCCEEDED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                               reinterpret_cast<void**>(&buffer)))) {
                    D3D11_TEXTURE2D_DESC desc{};
                    buffer->GetDesc(&desc);
                    depth_width = desc.Width;
                    depth_height = desc.Height;
                    buffer->Release();
                }
            }
            if (depth_width && depth_height) {
                depth_live.publish(reinterpret_cast<std::uintptr_t>(device),
                                   reinterpret_cast<std::uintptr_t>(immediate), depth_width,
                                   depth_height);
                depth_live.request(video::wants_depth() || reshade_available() ||
                                   weather_runtime::wants_scene_depth() ||
                                   post_fx_runtime::wants_scene_depth() ||
                                   hero_relight_on || custom_mesh_on);
                depth::set_white_clear(video::wants_white_clear());
                const bool matte_hooks =
                    (video::wants_white_clear() || video::wants_shot_only()) && !depth_live.hooks();
                if ((depth_live.needs_hooks() || matte_hooks) &&
                    depth::install_scene_hooks(device, immediate))
                    depth_live.note_hooks(true);
                depth::scene_note_hooks(depth_live.hooks());
                if (depth_live.needs_tracker()) {
                    auto tracker = std::make_shared<depth::SceneTracker>(device, depth_live.width(),
                                                                         depth_live.height());
                    depth_tracker = tracker;
                    depth::set_scene_tracker(tracker);
                    depth_live.note_tracker(tracker != nullptr);
                } else if (depth_live.needs_drop()) {
                    depth_tracker.reset();
                    depth::set_scene_tracker(nullptr);
                    reshade_set_scene_depth(nullptr);
                    depth_live.note_tracker(false);
                }
                classify::probe(depth_live.active() && video::wants_depth());
            }
            if (depth_live.active() && depth_tracker) {
                scene_frame = depth_tracker->consume(immediate);
                scene_sample = &scene_frame;
                if (scene_frame.result == depth::SceneResult::ready)
                    reshade_set_scene_depth(scene_frame.texture(), scene_frame.viewport);
            }
        }
    }
    struct CleanUser {
        const depth::SceneFrame* sample = nullptr;
        hdr_tap::CapturedFrame* hdr = nullptr;
        const hdr_tap::GpuTapView* hdr_gpu = nullptr;
        crypto::CapturedFrame* crypto = nullptr;
        bool pip = false, pip_done = false, skip_video = false;
        float pip_width = 0;
    };
    const auto clean_frame = [](IDXGISwapChain* capture_chain, ID3D11Device* capture_device,
                                ID3D11DeviceContext* capture_context, void* user) {
        auto* clean = static_cast<CleanUser*>(user);
        if (clean && clean->pip && !clean->pip_done && capture_chain) {
            ID3D11Texture2D* buffer = nullptr;
            if (SUCCEEDED(capture_chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                                   reinterpret_cast<void**>(&buffer)))) {
                D3D11_TEXTURE2D_DESC desc{};
                buffer->GetDesc(&desc);
                unsigned out_w = 0, out_h = 0;
                camera_pip::pip_output_size(desc.Width, desc.Height, clean->pip_width, out_w,
                                            out_h);
                clean->pip_done =
                    pip_resources.capture(capture_device, capture_context, buffer, out_w, out_h);
                buffer->Release();
            }
        }
        if (clean && clean->skip_video)
            return;
        const auto editor = editor_snapshot();
        const auto snapshot = video::status();
        if (!media_session_active() ||
            !video::present_should_capture(snapshot.state, editor.focused))
            return;
        const auto* sample = clean ? clean->sample : nullptr;
        auto* hdr = clean ? clean->hdr : nullptr;
        const auto* hdr_gpu_view = clean ? clean->hdr_gpu : nullptr;
        auto* crypto = clean ? clean->crypto : nullptr;
        double replay_time = -1.0;
        const bool native_clock = video::path_replay_time(replay_time);
        if (!native_clock)
            replay_time = editor.playing ? editor.phase : -1.0;
        video::capture(capture_chain, capture_device, capture_context, sample, replay_time,
                       native_clock, hdr, crypto, hdr_gpu_view);
    };
    const auto pip_req = panel_ui.pip_request();
    const bool pip_fresh = pip_drawn;
    pip_drawn = false;
    const bool pip_open = panel_ui.pip_open();
    const double pip_now = pip_now_ms();
    const bool pip_recording = editor_recording_locks_cameras(editor_recording_status().state);
    const bool pip_allowed = pip_open && pip_fresh && pip_req.visible && pip_req.capture_allowed &&
                             pip_req.has_target && sandbox_drawn && !reshade_overlay_open() &&
                             !reshade_overlay_pending() && !pip_recording;
    auto pip_action = pip_machine.step(!pip_allowed, camera_pip::rendered_burst(),
                                       camera_pip::rendered_frames(), camera_pip::main_frames());
    pip_stepped = true;
    bool pip_mirror = false;
    if (pip_action.aborted || pip_action.finished) {
        pip_scheduler.note_burst_end(pip_now);
        pip_latch.clear();
    }
    const bool pip_playing_or_rec = pip_recording || state.playing;
    if (pip_machine.idle() && !pip_action.restore_main) {
        if (!pip_open) {
            pip_texture_ready = false;
            pip_scheduler.close();
        } else {
            if (panel_ui.take_pip_refresh())
                pip_scheduler.request_manual_refresh();
            camera_pip::SchedulerInput input{};
            input.now_ms = pip_now;
            input.open = true;
            input.suspended = !pip_allowed;
            input.main_fly_orbit = pip_req.main_fly_orbit;
            input.main_drag = pip_req.main_drag;
            input.pip_drag = pip_req.pip_drag;
            input.fingerprint = camera_pip::Fingerprint()
                                    .add(pip_req.fingerprint)
                                    .add(std::uint64_t(weather_runtime::settings_generation()))
                                    .add(std::uint64_t(lens_rain_runtime::settings_generation()))
                                    .add(std::uint64_t(post_fx_runtime::settings_generation()))
                                    .add(std::uint64_t(reshade_enabled() ? 1 : 0))
                                    .value();
            bool start = false, reclaim = false;
            const auto plan = pip_scheduler.update(input, start, reclaim);
            if (reclaim)
                pip_reclaim_transient();
            if (start && pip_req.same_view) {
                pip_mirror = true;
                pip_scheduler.note_burst_end(pip_now);
            } else if (start && pip_machine.start(plan, camera_pip::rendered_frames(),
                                                  camera_pip::main_frames())) {
                pip_latch.arm(pip_machine.burst_id(), pip_req.target, pip_req.fingerprint);
                const auto arm = pip_machine.step(false, camera_pip::rendered_burst(),
                                                  camera_pip::rendered_frames(),
                                                  camera_pip::main_frames());
                pip_action.snapshot_main = arm.snapshot_main;
            }
        }
    } else if (!pip_open) {
        pip_texture_ready = false;
        pip_scheduler.close();
    }
    if (!pip_action.restore_main)
        pip_scheduler.note_live_main_frame();
    const bool pip_skip_effects = pip_action.skip_effects && !pip_action.capture;
    const bool pip_capture = pip_action.capture;
    // W3-2 + W3-1: Optical DOF (True Lens Fill) runs strictly in scene-linear HDR,
    // followed by Pre-Tonemap Post-FX + ODT BEFORE weather_runtime::render() so
    // weather particles are never clobbered and linear shutter captures Optical DOF.
    // H4: Never overwrite Deadlock's Game UI / ESC menu / F7 console / live replay HUD on Present.
    const auto rec_now = video::current_state();
    const bool recording_now =
        (rec_now == video::State::starting || rec_now == video::State::recording);
    const bool game_overlay_ui =
        !recording_now && (editor_game_menu_open() || state.owner == EditorOwner::Console);
    const bool suppress_pre_tm_for_ui =
        !recording_now &&
        (state.owner == EditorOwner::GameUI || state.replay_show_hud || game_overlay_ui);
    const auto opt_present = optical_sampler::active_frame_params();
    ID3D11ShaderResourceView* dof_hdr_srv = nullptr;
    if (!pip_skip_effects && !suppress_pre_tm_for_ui && !opt_present.suppress_post_dof &&
        post_fx_runtime::wants_optical_dof() && hdr_gpu.valid() && scene_sample) {
        DeviceStateScope odof_scope;
        dof_hdr_srv = post_fx_runtime::render_optical_dof(device, immediate, hdr_gpu.srv,
                                                          hdr_gpu.width, hdr_gpu.height,
                                                          scene_sample);
        if (dof_hdr_srv)
            hdr_gpu.srv = dof_hdr_srv;
    }
    bool pre_tonemap_rendered = false;
    if (!pip_skip_effects && !suppress_pre_tm_for_ui && !opt_present.suppress_post_fx &&
        (post_fx_runtime::wants_pre_tonemap() || dof_hdr_srv != nullptr) && hdr_gpu.valid() &&
        !video::shutter_linear_active()) {
        const auto ed = editor_snapshot();
        const bool layered_export =
            recording_now &&
            (ed.video_layer_world || ed.video_layer_players || ed.video_layer_npcs ||
             ed.video_layer_effects || ed.video_layer_sky || ed.video_depth || video::wants_depth() ||
             ed.video_aov_beauty_hdr || ed.video_aov_players_hdr || ed.video_aov_emission ||
             ed.video_aov_shadows || ed.video_aov_normal_mode != 0 ||
             ed.video_aov_crypto_hero || ed.video_aov_crypto_object ||
             ed.video_aov_crypto_material);
        DeviceStateScope pre_tm_scope;
        const double rendered_fov = camera_pip::rendered_fov();
        pre_tonemap_rendered = post_fx_runtime::render_pre_tonemap(
            device, immediate, target, hdr_gpu.srv, hdr_gpu.width, hdr_gpu.height, layered_export,
            pip_capture,
            pip_capture ? float(rendered_fov > 0.0 ? rendered_fov : pip_req.fov) : 0.0f,
            dof_hdr_srv != nullptr);
    }
    const auto plate = video::current_plate();
    depth::SceneFrame custom_mesh_depth_frame{};
    if (!pip_skip_effects && !suppress_pre_tm_for_ui && hero_relight::wants_render() &&
        scene_sample) {
        DeviceStateScope relight_scope;
        hero_relight::render(device, immediate, target, scene_sample);
    }
    if (!pip_skip_effects && !suppress_pre_tm_for_ui && custom_mesh_dx11::wants_render() &&
        scene_sample && plate != video::Plate::EffectsBlack &&
        plate != video::Plate::EffectsWhite &&
        !(plate == video::Plate::World && video::clean_world_plate())) {
        atmosphere::Settings atmo_cfg{};
        const bool has_atmo = weather_runtime::panel_atmosphere(atmo_cfg);
        DeviceStateScope mesh_scope;
        const bool players_only = (plate == video::Plate::Players);
        ID3D11Texture2D* effective_depth = custom_mesh_dx11::render(
            device, immediate, target, scene_sample, players_only, has_atmo ? &atmo_cfg : nullptr);
        if (effective_depth) {
            custom_mesh_depth_frame = *scene_sample;
            custom_mesh_depth_frame.depth_override = effective_depth;
            scene_sample = &custom_mesh_depth_frame;
            reshade_set_scene_depth(effective_depth, custom_mesh_depth_frame.viewport);
        }
    }
    if (!pip_skip_effects && weather_runtime::wants_scene_depth()) {
        const auto ed = editor_snapshot();
        if (ed.citadel_dof_available && ed.citadel_dof_enabled && ed.citadel_dof_focus > 10.0) {
            const float strength =
                (std::clamp)(static_cast<float>(ed.citadel_dof_sensor) * 0.75f, 0.25f, 1.6f);
            weather_runtime::set_dof_optics(static_cast<float>(ed.citadel_dof_focus), strength);
        } else {
            weather_runtime::set_dof_optics(0.0f, 0.0f);
        }
        DeviceStateScope weather_scope;
        weather_runtime::RenderOptions weather_options{};
        weather_options.freeze_simulation = pip_capture || opt_present.freeze_weather;
        weather_runtime::render(device, immediate, chain, target, scene_sample, weather_options);
    }
    if (!pip_skip_effects && !opt_present.suppress_post_fx && lens_rain_runtime::wants_render()) {
        DeviceStateScope lens_scope;
        lens_rain_runtime::render(device, immediate, target, pip_capture);
    }
    if (!pip_skip_effects && !opt_present.suppress_post_fx && !game_overlay_ui &&
        post_fx_runtime::wants_render()) {
        const auto ed = editor_snapshot();
        const auto recording = video::current_state();
        const bool layered_export =
            (recording == video::State::starting || recording == video::State::recording) &&
            (ed.video_layer_world || ed.video_layer_players || ed.video_layer_npcs ||
             ed.video_layer_effects || ed.video_layer_sky || ed.video_depth || video::wants_depth() ||
             ed.video_aov_beauty_hdr || ed.video_aov_players_hdr || ed.video_aov_emission ||
             ed.video_aov_shadows || ed.video_aov_normal_mode != 0 ||
             ed.video_aov_crypto_hero || ed.video_aov_crypto_object ||
             ed.video_aov_crypto_material);
        DeviceStateScope post_fx_scope;
        const double rendered_fov = camera_pip::rendered_fov();
        post_fx_runtime::render(device, immediate, target, layered_export, pip_capture,
                                pip_capture ? float(rendered_fov > 0.0 ? rendered_fov : pip_req.fov)
                                            : 0.0f,
                                scene_sample,
                                pre_tonemap_rendered || video::shutter_linear_active());
    }
    bool killfeed_baked = false;
    // C3-4: Bake Clean Kill-Feed onto the backbuffer strictly BEFORE clean_frame
    // so recorded Color frames capture it cleanly (and never double-draw post-capture).
    // When NOT recording and the Kara rail panel is open, defer to the panel ImGui
    // frame so the killfeed shifts cleanly below the top-right pills.
    const bool panel_open_live = editor_panel_visible() && state.focused;
    if (!pip_skip_effects && !game_overlay_ui && imgui && target_width > 0 && target_height > 0 &&
        (plate == video::Plate::Unspecified || plate == video::Plate::Color) &&
        (recording_now || !panel_open_live) && panel_ui.native_killfeed_visible(state)) {
        GuiContextScope kf_gui(imgui);
        if (!rail_background_attempted) {
            rail_background_attempted = true;
            rail_background_view = load_rail_background(device);
            help_card_backdrop_view = load_help_card_backdrop(device);
            help_card_emblem_view = load_help_card_emblem(device);
            rail_kit::SetHelpCardArt(reinterpret_cast<ImTextureID>(help_card_backdrop_view),
                                     reinterpret_cast<ImTextureID>(help_card_emblem_view));
            rail_kit::SetHeroPortraitProvider(lookup_hero_portrait);
        }
        auto& kf_io = ImGui::GetIO();
        if (!kf_io.Fonts->TexID)
            ImGui_ImplDX11_CreateDeviceObjects();
        if (kf_io.DisplaySize.x <= 0.f || kf_io.DisplaySize.y <= 0.f)
            kf_io.DisplaySize = ImVec2(float(target_width), float(target_height));
        ImDrawList kf_dl(ImGui::GetDrawListSharedData());
        kf_dl._ResetForNewFrame();
        kf_dl.PushTextureID(kf_io.Fonts->TexID);
        kf_dl.PushClipRect(ImVec2(0.f, 0.f), kf_io.DisplaySize, false);
        panel_ui.draw_native_killfeed(state, &kf_dl);
        kf_dl.PopClipRect();
        kf_dl.PopTextureID();
        if (!kf_dl.CmdBuffer.empty() && !kf_dl.VtxBuffer.empty()) {
            ImDrawData dd;
            dd.Valid = true;
            dd.DisplayPos = ImVec2(0.f, 0.f);
            dd.DisplaySize = kf_io.DisplaySize;
            dd.FramebufferScale = ImVec2(float(target_width) / kf_io.DisplaySize.x,
                                         float(target_height) / kf_io.DisplaySize.y);
            dd.AddDrawList(&kf_dl);
            DeviceStateScope kf_scope;
            immediate->OMSetRenderTargets(1, &target, nullptr);
            ImGui_ImplDX11_RenderDrawData(&dd);
        }
        killfeed_baked = true;
    }
    CleanUser clean_user{};
    clean_user.sample = scene_sample;
    clean_user.hdr = hdr_sample;
    clean_user.hdr_gpu = hdr_gpu.valid() ? &hdr_gpu : nullptr;
    clean_user.crypto = crypto_sample;
    clean_user.pip = pip_capture || pip_mirror;
    clean_user.skip_video = pip_action.restore_main;
    clean_user.pip_width = pip_req.image_width;
    auto* frame_user = &clean_user;
    bool effects_handled = false;
    if (plate == video::Plate::EffectsBlack || plate == video::Plate::EffectsWhite ||
        (plate == video::Plate::World && video::clean_world_plate())) {
    } else if (pip_skip_effects) {
        effects_handled = true;
    } else if (reshade_enabled() || reshade_overlay_pending()) {
        DeviceStateScope effects_scope;
        effects_handled = reshade_render(chain, device, immediate, clean_frame, frame_user);
    } else {
        effects_handled = reshade_render(chain, device, immediate, clean_frame, frame_user);
    }
    if (!effects_handled)
        clean_frame(chain, device, immediate, frame_user);
    {
        ID3D11Texture2D* buffer = nullptr;
        if ((pip_action.snapshot_main || pip_action.restore_main) &&
            FAILED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&buffer))))
            buffer = nullptr;
        if (pip_action.snapshot_main &&
            (!buffer || !pip_resources.snapshot(device, immediate, buffer))) {
            pip_machine.reset();
            pip_latch.clear();
            pip_scheduler.note_burst_end(pip_now);
        }
        if (pip_action.restore_main && buffer)
            pip_resources.restore(immediate, buffer, target);
        if (buffer)
            buffer->Release();
        if (pip_machine.idle()) {
            if (!pip_open) {
                if (pip_resources.vram_bytes())
                    pip_resources.release_textures();
                if (weather_runtime::pip_surface_bytes())
                    weather_runtime::reclaim_pip_surfaces();
            } else if (pip_playing_or_rec) {
                pip_reclaim_transient();
            }
        }
        if (pip_machine.override_active()) {
            bool moved = false;
            const auto* held = pip_latch.held(pip_machine.burst_id(), pip_req.fingerprint, moved);
            auto pip_target = held ? *held : pip_req.target;
            if (moved)
                pip_scheduler.mark_dirty();
            pip_target.burst_id = pip_machine.burst_id();
            camera_pip::publish_target(pip_target);
        } else {
            camera_pip::clear_target();
        }
        if (clean_user.pip_done)
            pip_texture_ready = true;
        panel_ui.set_pip_frame(pip_texture_ready && pip_resources.has_frame()
                                   ? reinterpret_cast<ImTextureID>(pip_resources.output())
                                   : ImTextureID(0),
                               pip_resources.output_width(), pip_resources.output_height(),
                               pip_req.same_view, int(pip_machine.state()));
    }
    if (reshade_overlay_open() || reshade_overlay_pending()) {
        panel_ui.cancel_position_graph();
        clear_pending_input();
        editor_text_input_active(false);
        anim_dock_open.store(false, std::memory_order_release);
        curve_ease_key_live.store(false, std::memory_order_release);
        editor_set_anim_camera_lock(false);
        return;
    }
    const bool draw_loading = panel_ui.shader_notice_visible(state);
    {
        static const auto collab_clock_start = std::chrono::steady_clock::now();
        const double collab_now = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - collab_clock_start).count();
        panel_ui.tick_collab_timeline(state, collab_now);
    }
    if (!state.enabled && !draw_loading) {
        panel_ui.cancel_position_graph();
        clear_pending_input();
        editor_text_input_active(false);
        editor_set_anim_camera_lock(false);
        return;
    }
    GuiContextScope gui_scope(imgui);
    const bool panel = editor_panel_visible() && state.focused;
    const auto preview=visualization_preview_snapshot();
    const bool use_preview=preview && panel_ui.preview_guides_visible(state,*preview);
    const bool desktop_preview=use_preview && preview->source==1;
    const auto guides = panel_ui.guides_visible(state,desktop_preview) ?
        use_preview ? preview->path : visualization_snapshot() : nullptr;
    const bool draw_guides = guides && guides->enabled();
    const bool draw_grid = panel_ui.framing_grid_visible(state);
    const bool draw_killfeed = !killfeed_baked && panel_ui.native_killfeed_visible(state);
    if (!panel) panel_ui.cancel_position_graph();
    if (!panel || state.bone_picker || state.playing || recording_now)
        panel_ui.clear_fx_hover_blink(state);
    auto& io = ImGui::GetIO();
    if (panel != last_panel) {
        io.ClearInputKeys();
        io.ClearInputMouse();
        last_panel = panel;
    }
    io.ConfigFlags =
        ImGuiConfigFlags_NoMouseCursorChange |
        (panel && !panel_ui.lite_mode() ? ImGuiConfigFlags_NavEnableKeyboard : 0);
    io.ConfigNavMoveSetMousePos = false;
    io.WantSetMousePos = false;
    io.MouseDrawCursor = panel;
    if (!panel) {
        anim_dock_open.store(false, std::memory_order_release);
        curve_ease_key_live.store(false, std::memory_order_release);
        editor_set_anim_camera_lock(false);
        scene_sandbox_runtime::set_onion_skin_target(0);
        // A focus loss queued while the render lock was busy still releases
        // ImGui's held keys and buttons before the queue is dropped.
        if (pending_focus_state() == 0)
            sync_imgui_focus(io, false);
        clear_pending_input();
        io.ClearEventsQueue();
        editor_text_input_active(false);
        if (!draw_guides && !draw_grid && !draw_loading && !draw_killfeed)
            return;
    } else {
        const bool loss_pending = pending_focus_state() == 0;
        if (!loss_pending && !imgui_latest_focus(io))
            sync_imgui_focus(io, true);
        feed_pending_input();
        if (loss_pending && !imgui_latest_focus(io))
            sync_imgui_focus(io, true);
    }
    if (panel)
        capture_cut_thumbnail(chain);
    DeviceStateScope graphics_scope;
    if (panel)
        post_fx_runtime::render_viewfinder(device, immediate, target, scene_sample);
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    io.DisplayFramebufferScale = io.DisplaySize.x > 0 && io.DisplaySize.y > 0
                                     ? ImVec2(float(target_width) / io.DisplaySize.x,
                                              float(target_height) / io.DisplaySize.y)
                                     : ImVec2(1, 1);
    ImGui::NewFrame();
    panel_ui.reset_guides();
    if (draw_guides && !state.bone_picker && !state.object_picker)
        panel_ui.draw_path_guides(state, guides,desktop_preview);
    if (panel)
        panel_ui.draw_blocking_overlays(state);
    if (draw_grid && !state.bone_picker && !state.object_picker) {
        panel_ui.draw_framing_grid(state);
        diagnostic_grid.fetch_add(1, std::memory_order_relaxed);
    }
    if (panel) {
        if (state.bone_picker)
            panel_ui.draw_bone_picker(state, picker_portrait);
        else {
            if (rail_escape_requested.exchange(false)) panel_ui.escape_rail_drawers();
            if (!rail_background_attempted) {
                rail_background_attempted = true;
                rail_background_view = load_rail_background(device);
                help_card_backdrop_view = load_help_card_backdrop(device);
                help_card_emblem_view = load_help_card_emblem(device);
                rail_kit::SetHelpCardArt(reinterpret_cast<ImTextureID>(help_card_backdrop_view),
                                         reinterpret_cast<ImTextureID>(help_card_emblem_view));
                rail_kit::SetHeroPortraitProvider(lookup_hero_portrait);
            }
            if (!state.playing)
                panel_ui.draw_sandbox_scene(state);
            panel_ui.draw_rail(state, reinterpret_cast<ImTextureID>(rail_background_view));
            panel_ui.draw_camera_pip(state);
            pip_drawn = panel_ui.pip_open();
            rail_drawers_open.store(
                panel_ui.rail_drawers_open() || panel_ui.curve_gesture_active() ||
                    panel_ui.sandbox_has_selection(),
                std::memory_order_release);
        }
    }
    sandbox_interaction_active.store(
        panel && sandbox_drawn &&
            (panel_ui.sandbox_interaction_active() || panel_ui.pip_interaction_active()),
        std::memory_order_release);
    boundless_look = panel && sandbox_drawn &&
                     (panel_ui.viewport_fly_hides_cursor() || panel_ui.pip_aim_active());
    const std::uint32_t scene_keys =
        (panel && sandbox_drawn && !state.playing ? panel_ui.sandbox_transform_keys_mask() : 0u) |
        (panel && !state.bone_picker && !state.object_picker
             ? panel_ui.studio_keys_mask()
             : 0u);
    scene_transform_keys_mask.store(scene_keys, std::memory_order_release);
    curve_ease_key_live.store(panel && !state.bone_picker && !state.object_picker &&
                                  panel_ui.timeline_mode() == 2 &&
                                  panel_ui.curve_ease_key_live(),
                              std::memory_order_release);
    anim_dock_open.store(panel && !state.bone_picker && !state.object_picker &&
                             panel_ui.timeline_mode() == 3,
                         std::memory_order_release);
    // The Anim Camera Lock lives while the Anim or Curves dock shows and the
    // editor owns a paused (or Stage), unattached camera with at least one camera key.
    const bool camera_lock_dock_open =
        anim_dock_open.load(std::memory_order_acquire) ||
        (panel && !state.bone_picker && !state.object_picker &&
         panel_ui.timeline_mode() == 2);
    if (editor_anim_camera_lock() &&
        (!camera_lock_dock_open || state.playing ||
         state.attach_preview || !state.camera_count || state.owner != EditorOwner::Panel ||
         (!state.paused && !state.stage && !panel_ui.anim_replay_scrub_settling())))
        editor_set_anim_camera_lock(false);
    if (!panel) panel_ui.cancel_position_graph();
    if (!panel || state.bone_picker || state.playing || recording_now)
        panel_ui.clear_fx_hover_blink(state);
    if (draw_killfeed)
        panel_ui.draw_native_killfeed(state);
    if (draw_loading) {
        if (!shader_notice_art_attempted && device) {
            shader_notice_art_attempted = true;
            load_shader_notice_art(device, &shader_notice_icon_view, &shader_notice_chalk_view);
            panel_ui.set_shader_notice_art(reinterpret_cast<ImTextureID>(shader_notice_icon_view),
                                           reinterpret_cast<ImTextureID>(shader_notice_chalk_view));
        }
        panel_ui.draw_shader_notice(state.stage);
    } else {
        panel_ui.reset_shader_notice_clock();
    }
    editor_text_input_active(panel && (ImGui::GetIO().WantTextInput ||
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)));
    if (!overlay_draws_cursor(panel, sandbox_drawn,
                              panel_ui.viewport_fly_hides_cursor() || panel_ui.pip_aim_active())) {
        io.MouseDrawCursor = false;
        ImGui::SetMouseCursor(ImGuiMouseCursor_None);
    }
    ImGui::Render();
    panel_ui.flush_layout();
    immediate->OMSetRenderTargets(1, &target, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    diagnostic_draw.fetch_add(1, std::memory_order_relaxed);
    if (draw_guides)
        diagnostic_guides.fetch_add(1, std::memory_order_relaxed);
    diagnostic_guide_lines.store(panel_ui.guide_lines(), std::memory_order_relaxed);
    diagnostic_guide_labels.store(panel_ui.guide_labels(), std::memory_order_relaxed);
    if (panel)
        diagnostic_panel.fetch_add(1, std::memory_order_relaxed);
}

HRESULT STDMETHODCALLTYPE present_hook(IDXGISwapChain* chain, UINT interval, UINT flags) {
    static thread_local bool entered = false;
    if (entered)
        return original_present(chain, interval, flags);
    entered = true;
    ID3D11DeviceContext* fence_ctx = nullptr;
    ID3D11Query* fence_wait = nullptr;
    if (enabled.load(std::memory_order_acquire) && !(flags & DXGI_PRESENT_TEST)) {
        diagnostic_present.fetch_add(1, std::memory_order_relaxed);
        std::unique_lock<std::recursive_mutex> lock(render_mutex, std::try_to_lock);
        if (!lock.owns_lock()) {
            // The game's message thread briefly holds this lock while feeding a
            // UI event. Retry instead of skipping the frame: a skipped Present
            // draws no overlay at all, which reads as the panel blinking off
            // during fast mouse movement. The wait is bounded so a stuck thread
            // cannot stall the game's Present.
            const auto deadline =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
            while (!lock.try_lock()) {
                if (std::chrono::steady_clock::now() >= deadline)
                    break;
                std::this_thread::sleep_for(std::chrono::microseconds(50));
            }
        }
        if (lock.owns_lock()) {
            DiagnosticTimer timer(diagnostic_overlay_last_us, diagnostic_overlay_max_us,
                                  diagnostic_overlay_active_ms);
            try {
                render_overlay(chain);
                if (chain == swapchain && !resizing && device && immediate &&
                    media_session_active()) {
                    frame_fence.step_locked(device, immediate, fence_ctx, fence_wait);
                }
            } catch (...) {
                last_error =
                    "DirectX editor stopped after a rendering error; external controls remain available.";
                release_device();
                enabled = false;
            }
        } else
            diagnostic_lock_skips.fetch_add(1, std::memory_order_relaxed);
    }
    HRESULT result;
    {
        DiagnosticTimer timer(diagnostic_present_last_us, diagnostic_present_max_us,
                              diagnostic_present_active_ms);
        result = original_present(chain, interval, flags);
    }
    if (fence_ctx && fence_wait) {
        if (SUCCEEDED(result))
            wait_frame_fence(fence_ctx, fence_wait);
        fence_wait->Release();
        fence_ctx->Release();
    }
    if (result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET) {
        std::lock_guard<std::recursive_mutex> lock(render_mutex);
        if (chain == swapchain) {
            last_error = "DirectX device reset; waiting for the game renderer to recover.";
            release_device();
        }
    }
    entered = false;
    return result;
}
HRESULT STDMETHODCALLTYPE resize_hook(IDXGISwapChain* chain, UINT count, UINT width, UINT height,
                                      DXGI_FORMAT format, UINT flags) {
    // ResizeBuffers requires ALL references to the backbuffer to be gone first.
    // Do not hold our mutex while the game/other overlays process the resize.
    bool game_resize = false;
    {
        std::lock_guard<std::recursive_mutex> lock(render_mutex);
        if (chain == swapchain) {
            diagnostic_resizes.fetch_add(1, std::memory_order_relaxed);
            game_resize = true;
            resizing = true;
            hdr_tap::begin_resize();
            player_capture::crypto_reset_resources();
            reset_depth_lifecycle();
            video::reset_resources();
            reshade_release_device();
            release_cut_thumbnails();
            pip_abort_burst(true);
            panel_ui.set_pip_frame(0, 0, 0, false, 0);
            frame_fence.reset();
            release_target();
        }
    }
    const HRESULT result = original_resize(chain, count, width, height, format, flags);
    if (game_resize) {
        std::lock_guard<std::recursive_mutex> lock(render_mutex);
        if (chain == swapchain &&
            (result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET))
            release_device();
        hdr_tap::end_resize();
        resizing = false;
    }
    return result;
}
ULONG STDMETHODCALLTYPE release_hook(IDXGISwapChain* chain) {
    const ULONG refs = original_release(chain);
    if (refs == 0 && chain && swapchain_identity.load(std::memory_order_acquire) == chain) {
        std::lock_guard<std::recursive_mutex> lock(render_mutex);
        if (chain == swapchain) {
            last_error = "DirectX swapchain released; waiting for the game renderer.";
            release_device();
        }
    }
    return refs;
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto previous = reinterpret_cast<WNDPROC>(GetPropW(window, kWindowProperty));
    bool consumed = false;
    LRESULT result = 0;
    const bool ui_message = (message >= WM_KEYFIRST && message <= WM_KEYLAST) ||
                            (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) ||
                            message == WM_SETFOCUS || message == WM_KILLFOCUS ||
                            message == WM_ACTIVATEAPP || message == WM_ACTIVATE ||
                            message == WM_SETCURSOR;
    const bool look_live = window == game_window && (enabled.load(std::memory_order_acquire) ||
                                                     editor_boundless_look_engaged());
    const bool look_move =
        look_live && message == WM_MOUSEMOVE && editor_boundless_look_window_tick(message);
    const bool focus_change =
        overlay_focus_message(message, wparam) >= 0 &&
        enabled.load(std::memory_order_acquire) && editor_owner() == EditorOwner::Panel;
    if (window == game_window && ui_message && (editor_panel_visible() || focus_change) &&
        !look_move) {
        std::unique_lock<std::recursive_mutex> lock(render_mutex, std::try_to_lock);
        if (lock.owns_lock() && imgui) {
            GuiContextScope scope(imgui);
            feed_pending_input();
            feed_window_input({window, message, wparam, lparam});
        } else {
            std::lock_guard<std::mutex> input_lock(input_mutex);
            if (pending_input.size() >= 512) {
                pending_input.clear();
                input_overflow = true;
            }
            pending_input.push_back({window, message, wparam, lparam});
        }
    }
    if (enabled.load(std::memory_order_acquire) && window == game_window)
        consumed = editor_window_message(window, message, wparam, lparam, result);
    const bool release_message =
        message == WM_CAPTURECHANGED || message == WM_ENTERSIZEMOVE ||
        message == WM_ENTERMENULOOP || overlay_focus_message(message, wparam) == 0;
    if (look_live && message != WM_MOUSEMOVE && !release_message)
        editor_boundless_look_window_tick(message);
    if (message == WM_NCDESTROY) {
        if (window == game_window)
            editor_force_release_boundless_rmb_look();
        std::lock_guard<std::recursive_mutex> lock(render_mutex);
        if (window == game_window)
            release_device();
        RemovePropW(window, kWindowProperty);
    }
    if (consumed)
        return result;
    return previous ? CallWindowProcW(previous, window, message, wparam, lparam)
                    : DefWindowProcW(window, message, wparam, lparam);
}

// Build a temporary hidden swapchain solely to discover public DXGI method
// addresses; never create graphics resources under the loader lock. Hardware
// first, WARP fallback supports headless/CI and systems without an adapter.
bool discover_swapchain_methods(void*& present, void*& resize, void*& release_fn) noexcept {
    const wchar_t class_name[] = L"DeadlockDolly.DX11.Discovery";
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = instance;
    wc.lpszClassName = class_name;
    const ATOM atom = RegisterClassW(&wc);
    if (!atom)
        return false;
    HWND window = CreateWindowExW(0, class_name, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr,
                                  nullptr, instance, nullptr);
    if (!window) {
        UnregisterClassW(class_name, instance);
        return false;
    }
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferCount = 1;
    desc.BufferDesc.Width = 64;
    desc.BufferDesc.Height = 64;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow = window;
    desc.SampleDesc.Count = 1;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* dummy = nullptr;
    ID3D11Device* dummy_device = nullptr;
    ID3D11DeviceContext* dummy_context = nullptr;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                        D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                               levels, 3, D3D11_SDK_VERSION, &desc, &dummy,
                                               &dummy_device, nullptr, &dummy_context);
    if (FAILED(hr)) {
        release(dummy_context);
        release(dummy_device);
        release(dummy);
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 3,
                                           D3D11_SDK_VERSION, &desc, &dummy, &dummy_device, nullptr,
                                           &dummy_context);
    }
    if (SUCCEEDED(hr) && dummy) {
        auto table = *reinterpret_cast<void***>(dummy);
        release_fn = table[2];
        present = table[8];
        resize = table[13];
        if (player_capture::layout_hook_requested())
            player_capture::install_layout_hook(dummy_device);
    }
    release(dummy_context);
    release(dummy_device);
    release(dummy);
    DestroyWindow(window);
    UnregisterClassW(class_name, instance);
    return present && resize;
}
}

bool install_overlay_hooks() noexcept {
    video::set_resolve_hook(&post_fx_runtime::render_resolved);
    video::set_lut_provider_hook(&post_fx_runtime::active_lut_srv);
    if (installed.load(std::memory_order_acquire)) {
        enabled = true;
        return true;
    }
    try {
        void* present = nullptr;
        void* resize = nullptr;
        void* release_fn = nullptr;
        if (!discover_swapchain_methods(present, resize, release_fn)) {
            last_error =
                "Could not discover DirectX 11 presentation; external controls remain available.";
            return false;
        }
        if (MH_CreateHook(present, reinterpret_cast<void*>(present_hook),
                          reinterpret_cast<void**>(&original_present)) != MH_OK) {
            last_error = "Could not attach the DirectX 11 presentation callback.";
            return false;
        }
        if (MH_CreateHook(resize, reinterpret_cast<void*>(resize_hook),
                          reinterpret_cast<void**>(&original_resize)) != MH_OK) {
            last_error = "Could not attach the DirectX 11 resize callback.";
            MH_RemoveHook(present);
            return false;
        }
        if (MH_EnableHook(resize) != MH_OK) {
            last_error = "Could not enable the DirectX 11 resize callback.";
            MH_RemoveHook(resize);
            MH_RemoveHook(present);
            return false;
        }
        if (MH_EnableHook(present) != MH_OK) {
            last_error = "Could not enable the DirectX 11 presentation callback.";
            MH_DisableHook(resize);
            MH_RemoveHook(present);
            return false;
        }
        if (release_fn &&
            MH_CreateHook(release_fn, reinterpret_cast<void*>(release_hook),
                          reinterpret_cast<void**>(&original_release)) == MH_OK) {
            if (MH_EnableHook(release_fn) != MH_OK)
                MH_RemoveHook(release_fn);
        }
        installed = true;
        enabled = true;
        return true;
    } catch (...) {
        last_error = "DirectX 11 overlay initialization failed.";
        enabled = false;
        return false;
    }
}
OverlayDiagnostics overlay_diagnostics() noexcept {
    OverlayDiagnostics result{diagnostic_present.load(std::memory_order_relaxed),
                              diagnostic_panel.load(std::memory_order_relaxed),
                              diagnostic_init_attempts.load(std::memory_order_relaxed),
                              diagnostic_init_successes.load(std::memory_order_relaxed),
                              diagnostic_releases.load(std::memory_order_relaxed),
                              diagnostic_resizes.load(std::memory_order_relaxed),
                              diagnostic_draw.load(std::memory_order_relaxed),
                              diagnostic_guides.load(std::memory_order_relaxed),
                              diagnostic_overlay_last_us.load(std::memory_order_relaxed),
                              diagnostic_overlay_max_us.load(std::memory_order_relaxed),
                              diagnostic_present_last_us.load(std::memory_order_relaxed),
                              diagnostic_present_max_us.load(std::memory_order_relaxed),
                              diagnostic_lock_skips.load(std::memory_order_relaxed),
                              diagnostic_overlay_active_ms.load(std::memory_order_relaxed),
                              diagnostic_present_active_ms.load(std::memory_order_relaxed),
                              diagnostic_guide_lines.load(std::memory_order_relaxed),
                              diagnostic_guide_labels.load(std::memory_order_relaxed)};
    result.timeline_x0 = panel_ui.timeline_x0();
    result.timeline_x1 = panel_ui.timeline_x1();
    result.timeline_y = panel_ui.timeline_y();
    result.timeline_drags = panel_ui.timeline_drags();
    result.timeline_view_start = panel_ui.timeline_view_start();
    result.timeline_view_end = panel_ui.timeline_view_end();
    result.grid_frames = diagnostic_grid.load(std::memory_order_relaxed);
    return result;
}
const char* overlay_last_error() noexcept {
    return last_error.load(std::memory_order_acquire);
}
void overlay_set_renderer_pressure(bool high) noexcept {
    renderer_pressure.store(high, std::memory_order_release);
}
bool overlay_renderer_pressure() noexcept {
    return renderer_pressure.load(std::memory_order_acquire);
}
bool overlay_close_drawers_on_escape() noexcept {
    if (!rail_drawers_open.exchange(false, std::memory_order_acq_rel)) return false;
    rail_escape_requested.store(true, std::memory_order_release);
    return true;
}
bool overlay_anim_dock_open() noexcept {
    return anim_dock_open.load(std::memory_order_acquire);
}
bool overlay_curve_ease_key_live() noexcept {
    return curve_ease_key_live.load(std::memory_order_acquire);
}
bool overlay_sandbox_interaction_active() noexcept {
    return sandbox_interaction_active.load(std::memory_order_acquire);
}
std::uint32_t overlay_scene_transform_keys_mask() noexcept {
    return scene_transform_keys_mask.load(std::memory_order_acquire);
}
bool overlay_scene_transform_keys_active() noexcept {
    return overlay_scene_transform_keys_mask() != 0;
}
bool overlay_request_sandbox_cancel() noexcept {
    if (!sandbox_interaction_active.load(std::memory_order_acquire))
        return false;
    sandbox_cancel_requested.store(true, std::memory_order_release);
    return true;
}
bool overlay_take_sandbox_cancel() noexcept {
    return sandbox_cancel_requested.exchange(false, std::memory_order_acq_rel);
}
void shutdown_overlay() noexcept {
    enabled = false;
    // Unclip before taking the render lock: a stalled Present must not keep
    // the cursor locked to the window.
    editor_force_release_boundless_rmb_look();
    last_error = "In-game editor stopped.";
    try {
        std::lock_guard<std::recursive_mutex> lock(render_mutex);
        release_device();
    } catch (...) {
    }
}
namespace {
void queue_raw_input(InputMessage message) noexcept {
    if (!enabled.load(std::memory_order_acquire) || !editor_panel_visible())
        return;
    message.window = game_window.load();
    if (!message.window)
        return;
    try {
        std::lock_guard<std::mutex> lock(input_mutex);
        if (pending_input.size() >= 512) {
            pending_input.clear();
            input_overflow = true;
        }
        pending_input.push_back(message);
    } catch (...) {
    } // An input hook must never throw into the game's event pump.
}
}
void overlay_raw_mouse_button(int button, bool down) noexcept {
    if (button < 0 || button > 4)
        return;
    InputMessage message{};
    message.raw_kind = 1;
    message.button = button;
    message.down = down;
    queue_raw_input(message);
}
void overlay_raw_mouse_wheel(float vertical, float horizontal) noexcept {
    InputMessage message{};
    message.raw_kind = 2;
    message.vertical = vertical;
    message.horizontal = horizontal;
    queue_raw_input(message);
}
void overlay_raw_key(unsigned virtual_key, unsigned scan_code, bool down, bool extended) noexcept {
    if (virtual_key > 255)
        return;
    InputMessage message{};
    message.raw_kind = 3;
    message.message = down ? WM_KEYDOWN : WM_KEYUP;
    message.wparam = virtual_key;
    message.lparam = LPARAM(1u | ((scan_code & 255u) << 16) | (extended ? 1u << 24 : 0u) |
                            (down ? 0u : 3u << 30));
    queue_raw_input(message);
}
}
