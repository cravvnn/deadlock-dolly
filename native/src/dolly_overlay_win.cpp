// DirectX 11 in-game editor. This is an overlay on the game's swapchain, not a
// second window, console-command renderer, or replacement for path evaluation.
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
#include "dolly_render_class.hpp"
#include "dolly_player_capture.hpp"
#include "dolly_media.hpp"
#include "dolly_reshade.hpp"
#include "dolly_weather_runtime.hpp"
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
// After the rail kit: the D3D / WRL headers define Windows' `small` macro.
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
// Set by the renderer probe when the engine's vertex-buffer retirement queue
// nears its 16-bit capacity. Stops Dolly's optional draw submissions.
std::atomic<bool> renderer_pressure{false};
std::atomic<bool> rail_drawers_open{false}, rail_escape_requested{false};
// A Scene sandbox tile/gizmo gesture owns the pointer; Escape cancels the
// gesture instead of closing drawers or leaving the panel for flight.
std::atomic<bool> sandbox_interaction_active{false}, sandbox_cancel_requested{false};
// The Scene viewport owns the Scene Builder chords (G / R / S / X / Y / Z):
// an object is selected and the pointer is over the stage, or a modal
// transform runs. The key dispatcher then skips Level view for those keys.
std::atomic<std::uint32_t> scene_transform_keys_mask{0};
// The bottom dock shows the Anim timeline in the drawn panel this frame, so
// Backspace belongs to it (delete the selected clip or key) and never to Stop.
std::atomic<bool> anim_dock_open{false};
std::atomic<bool> curve_ease_key_live{false};
bool rail_background_attempted = false; // render-lock-owned, reset with the device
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
IDXGISwapChain* swapchain = nullptr; // Identity only: do not retain a dead game's swapchain.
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
// The target a running burst renders, latched when it arms.
camera_pip::BurstTargetLatch<camera_pip::PipCameraTarget> pip_latch;
bool pip_texture_ready = false;
// The panel drew the PiP window on the previous ImGui frame (its request is fresh).
bool pip_drawn = false;
double pip_now_ms() noexcept {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
        .count();
}
// Drop any burst (the view callback returns to the main camera on its next
// view) and, optionally, every PiP texture.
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
// Drop the full-resolution PiP copies (the frozen main frame, the capture
// source and the weather pass's own colour / depth); the output survives.
void pip_reclaim_transient() noexcept {
    if (pip_resources.transient_bytes())
        pip_resources.release_transient();
    if (weather_runtime::pip_surface_bytes())
        weather_runtime::reclaim_pip_surfaces();
}
ID3D11Texture2D* picker_portrait_texture = nullptr;
ID3D11ShaderResourceView* picker_portrait_view = nullptr;
ID3D11ShaderResourceView* rail_background_view = nullptr;
// Kara's help card art (the (i) cards' backdrop and compass emblem), loaded
// with the rail background and released with the device.
ID3D11ShaderResourceView* help_card_backdrop_view = nullptr;
ID3D11ShaderResourceView* help_card_emblem_view = nullptr;
DXGI_FORMAT picker_portrait_format = DXGI_FORMAT_UNKNOWN;
std::uint32_t picker_portrait_captured_request = 0;
ImGuiContext* imgui = nullptr;
OverlayPanel panel_ui;
std::atomic<HWND> game_window{nullptr};
bool win32_ready = false, dx11_ready = false, last_panel = false;
// Live depth stays default-off until the opt-in controls land. The state
// object only records ownership; a null tracker keeps any installed hooks
// inert.
depth::LiveDepth depth_live;
std::shared_ptr<depth::SceneTracker> depth_tracker;
bool media_suspended = false;
// A failure before the ImGui context exists is cheap and often transient (the
// window is not yet visible); it retries every 2 s. A later failure repeats a
// new context, layout I/O, font reads and shader compiles, so it backs off.
RetryBackoff initialization_backoff{2, 60};
bool initialization_costly = false;
constexpr wchar_t kWindowProperty[] = L"DeadlockDolly.Overlay.OriginalWindowProcedure";

// Serialize our ImGui context across Present and window-message callbacks,
// restoring the prior context around every call into our backends. Other DLLs
// embedding ImGui retain their own context and render state.
struct GuiContextScope {
    ImGuiContext* previous;
    explicit GuiContextScope(ImGuiContext* current) : previous(ImGui::GetCurrentContext()) {
        ImGui::SetCurrentContext(current);
    }
    ~GuiContextScope() { ImGui::SetCurrentContext(previous); }
};

// Distinguish work inside Dolly from a slow original Present. These counters
// are observational only: they never skip graphics work, flush the device, or
// change replay speed. The active timestamp also survives a stalled call.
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
void clear_pending_input() {
    std::lock_guard<std::mutex> lock(input_mutex);
    pending_input.clear();
    input_overflow = false;
}
// 0: focus lost, 1: focus regained, -1: not a focus message. A WM_ACTIVATE
// whose high word is set (the window is minimized) is a loss whatever its
// activation state says.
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
// The focus state ImGui will hold once its queue drains.
bool imgui_latest_focus(ImGuiIO& io) {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    for (int n = g.InputEventsQueue.Size - 1; n >= 0; --n)
        if (g.InputEventsQueue[n].Type == ImGuiInputEventType_Focus)
            return g.InputEventsQueue[n].AppFocused.Focused;
    return !io.AppFocusLost;
}
// Alt+Tab (and any focus change) starts ImGui from a clean slate: queued
// key / mouse events from before the switch are dropped on loss, held keys, modifiers
// (KeyAlt / KeyCtrl / KeyShift), buttons and the wheel are released, and the
// app focus flag follows. Without dropping the queue, an Alt-down queued
// before the switch re-applied after the clear and stuck Alt; a lost regain
// left AppFocusLost set, which wipes keys and the wheel every frame.
void sync_imgui_focus(ImGuiIO& io, bool focused) {
    // The loss drops the queue; anything queued after it is post-switch input
    // (a W pressed right after returning) and is kept on regain.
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
    // Tab is a game key in Lite, never a request to focus ImGui controls.
    // ImGui tabbing remains enabled even without NavEnableKeyboard.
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
        return; // Native window-message handling owns the OS cursor.
    default:
        break;
    }
    if (button >= 0) {
        io.AddMouseButtonEvent(button, down);
        return;
    }
    // Focus: WM_ACTIVATEAPP / WM_ACTIVATE / WM_SETFOCUS / WM_KILLFOCUS all
    // reach here; only a real change resets, so the second regain message
    // never drops a key pressed right after returning.
    if (const int focus = overlay_focus_message(msg, message.wparam); focus >= 0) {
        if (imgui_latest_focus(io) != (focus == 1))
            sync_imgui_focus(io, focus == 1);
        return;
    }
    // Keyboard and text handling do not change Win32 mouse ownership.
    if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) {
        ImGui_ImplWin32_WndProcHandler(message.window, msg, message.wparam, message.lparam);
        // On the DX11 render thread, ImGui's Win32 backend cannot resolve
        // Left vs Right Alt via thread-local GetKeyState(VK_LMENU). Use the
        // message's KF_EXTENDED bit (24) directly so Left Alt surface snap
        // works reliably on every thread.
        if ((msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) &&
            message.wparam == VK_MENU) {
            const bool key_down = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
            const bool right_alt = (message.lparam & (1 << 24)) != 0;
            io.AddKeyEvent(right_alt ? ImGuiKey_RightAlt : ImGuiKey_LeftAlt, key_down);
        }
    }
}
// The focus state the last focus message waiting in `pending_input` carries
// (-1: none queued). Lets the Present frame order its focus heal around it.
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
    // A device loss skips the scene overlay until the next successful frame;
    // drop every gesture it owned so nothing fades or drags invisibly.
    panel_ui.cancel_sandbox_interaction();
    sandbox_interaction_active.store(false, std::memory_order_release);
    scene_transform_keys_mask.store(0, std::memory_order_release);
    sandbox_cancel_requested.store(false, std::memory_order_release);
    rail_background_attempted = false;
    release(rail_background_view);
    rail_kit::SetHelpCardArt(0, 0);
    rail_kit::SetHeroPortraitProvider(nullptr);
    release(help_card_backdrop_view);
    release(help_card_emblem_view);
    release_cut_thumbnails();
    release_hero_portraits();
    // Release every thumbnail SRV before the device goes away; a reset must not
    // leave a reference behind.
    sandbox_catalog::textures::release_device_resources();
    reset_depth_lifecycle();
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
    // A held boundless look must never outlive the overlay: unclip now.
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

// Upload the installed game's small hero icon once per picker request.
// The catalog worker has already read/validated pixels; no disk or engine calls here.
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

// Expanded cuts' thumbnails: release every cached view (device loss, resize).
void release_cut_thumbnails() noexcept {
    void* views[cut_thumbs::kSlots]{};
    cut_thumbs::take_all(views);
    for (void* view : views)
        if (view)
            static_cast<ID3D11ShaderResourceView*>(view)->Release();
}

// Replay hero head portraits: upload worker-decoded BGRA pixels once per hero
// stem on Present (zero disk I/O on the render thread), released on device reset.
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
        tex->Release(); // SRV retains the texture reference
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

// A pending cut thumbnail request that is due: copy the backbuffer (resolving
// MSAA) to a staging texture once, box-filter it to 112 x 64 on the CPU and
// keep it as an immutable texture. One-off work per clicked / added cut; no
// GPU work at all while nothing is pending. Unsupported formats skip quietly.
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
                        // scRGB (linear) to display: clamp and a plain 2.2 gamma.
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
    texture->Release();  // the view keeps the texture alive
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

// A complete state swap is preferable to assuming what the game or a ReShade
// effect left bound at Present. Restore before the original Present executes.
struct DeviceStateScope {
    ID3DDeviceContextState* saved = nullptr;
    DeviceStateScope() { context1->SwapDeviceContextState(overlay_state, &saved); }
    ~DeviceStateScope() {
        // Context-state objects retain bound targets too. Clear our target before
        // swapping away so ResizeBuffers can release the last backbuffer reference.
        immediate->OMSetRenderTargets(0, nullptr, nullptr);
        context1->SwapDeviceContextState(saved, nullptr);
        release(saved);
    }
};

// Diagnostic-only timing for the overlay startup path. Inert unless the game is
// launched with DOLLY_OVERLAY_TIMING=1; writes to %TEMP%\dolly_overlay_timing.log.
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
    // Save ALL D3D state with the Windows 10 D3D11.1 context API. The upstream
    // renderer additionally saves its draw state, but does not restore HS/DS/CS
    // shaders or output UAVs. Context swapping covers those and other overlays.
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
    // Install exactly once on the actual swapchain window. A property retains
    // its original callback even if another overlay chains us during a resize.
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
// Retire effects and capture on the presenting device once until rendering
// resumes; the editor itself stays initialized.
void suspend_media(IDXGISwapChain* chain) {
    if (media_suspended || chain != swapchain || !immediate)
        return;
    reset_depth_lifecycle();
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
    // Boundless RMB look is wanted only while this frame's viewport fly or
    // in-PiP aim holds RMB; every early return below drops it.
    bool boundless_look = false;
    struct LookRequest {
        bool& on;
        ~LookRequest() { editor_set_boundless_rmb_look(on); }
    } look_request{boundless_look};
    // A frame that returns before the PiP step below cannot restore the main
    // frame: drop any burst so the view callback stops rendering the preview.
    bool pip_stepped = false;
    struct PipFrameGuard {
        bool& stepped;
        ~PipFrameGuard() {
            if (!stepped && !pip_machine.idle())
                pip_abort_burst(false);
        }
    } pip_guard{pip_stepped};
    // The scene overlay is the only owner of a sandbox gesture. Whenever it
    // will not be drawn this frame, release the gesture here so a drag
    // override and the chrome fade can never be stranded behind a skipped
    // viewport (playback, pickers, ReShade, disabled panel, renderer pressure).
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
        // Escape must keep its ordinary meaning while no gesture can exist.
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
        // Playback may disable manual editor input. Only a lost session retires
        // media here; control ownership and camera readiness are transient.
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
    // Metadata hooks start after verified startup, before replay shaders are
    // created. Scene capture still requires its separately bounded request.
    if (player_capture::layout_hook_requested())
        player_capture::install_layout_hook(device);
    if (player_capture::draw_hooks_requested())
        player_capture::draw_hooks_result(depth::install_scene_hooks(device, immediate));
    if (player_capture::producer_hook_requested())
        player_capture::install_producer_hook();
    // Scene depth is consumed once per Present here, outside ReShade's add-on
    // event callbacks: ReShade gates those events while it detects high
    // non-local network traffic (its online depth protection), but Dolly
    // publishes its own verified scene depth through the runtime API, which is
    // not gated. Recording capture still uses the post-effects callback below.
    depth::SceneFrame scene_frame{};
    const depth::SceneFrame* scene_sample = nullptr;
    {
        const auto editor = editor_snapshot();
        const auto snapshot = video::status();
        // A requested take may start while desktop controls own focus. The
        // validated game swapchain supplies frames independently of input focus;
        // do not block initialization while the controller waits for recording.
        if (media_session_active() && (snapshot.state == video::State::starting ||
                                       snapshot.state == video::State::recording ||
                                       editor.focused || weather_runtime::wants_scene_depth())) {
            // The recorder reports the size only once a take exists. ReShade
            // also needs depth while merely editing, so fall back to the
            // current backbuffer dimensions.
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
                // Depth observation also feeds ReShade's DEPTH semantic while
                // its runtime is active, so depth-dependent effects work
                // without ReShade's disabled automatic graphics hooks.
                // Weather reconstructs world positions from the same depth.
                depth_live.request(video::wants_depth() || reshade_available() ||
                                   weather_runtime::wants_scene_depth());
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
                // The depth take is also the draw-classification probe window
                // used to design layer filters. ReShade-only depth does not
                // need that probe.
                classify::probe(depth_live.active() && video::wants_depth());
            }
            // Consume the verified scene sample for this exact Present before
            // recording. The recorder owns color/depth pairing and fails closed
            // when a requested depth frame is missing or ambiguous.
            if (depth_live.active() && depth_tracker) {
                scene_frame = depth_tracker->consume(immediate);
                scene_sample = &scene_frame;
                if (scene_frame.result == depth::SceneResult::ready)
                    reshade_set_scene_depth(scene_frame.texture());
            }
        }
    }
    // Both optional effects and capture share this one real game Present.
    // Capture runs after effects but before either editor's UI or path guides.
    // The clean frame also feeds the camera-preview PiP: a capture frame (the
    // preview camera, effects and ReShade applied, no ReShade UI) or the
    // same-view mirror is downsampled here.
    struct CleanUser {
        const depth::SceneFrame* sample = nullptr;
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
        // Prefer the native path clock this view just evaluated: it is the
        // authored frame time and not gated by the editor config round trip,
        // so separate layer takes start on the same frame.
        double replay_time = -1.0;
        const bool native_clock = video::path_replay_time(replay_time);
        if (!native_clock)
            replay_time = editor.playing ? editor.phase : -1.0;
        video::capture(capture_chain, capture_device, capture_context, sample, replay_time,
                       native_clock);
    };
    // ---- Camera-preview PiP burst step (B-16) ----
    const auto pip_req = panel_ui.pip_request();
    const bool pip_fresh = pip_drawn;
    pip_drawn = false;
    const bool pip_open = panel_ui.pip_open();
    const double pip_now = pip_now_ms();
    // A recording (starting, recording or finalizing) owns the camera: no
    // burst, and the full-size copies go at once.
    const bool pip_recording = editor_recording_locks_cameras(video::status().state);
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
            // Effect settings recapture the preview too.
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
                // The preview is the main view: downsample this frame directly.
                pip_mirror = true;
                pip_scheduler.note_burst_end(pip_now);
            } else if (start && pip_machine.start(plan, camera_pip::rendered_frames(),
                                                  camera_pip::main_frames())) {
                // Every hidden frame of this burst renders this exact target.
                pip_latch.arm(pip_machine.burst_id(), pip_req.target, pip_req.fingerprint);
                // Arm now: this Present's finished main frame is the frozen copy.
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
    // Hidden burst frames show the preview camera and are replaced by the
    // frozen main frame below: their effects would be wasted work.
    const bool pip_skip_effects = pip_action.skip_effects && !pip_action.capture;
    const bool pip_capture = pip_action.capture;
    // Weather draws first so ReShade grades it and capture records it.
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
        // A PiP frame never steps the wind or the main viewport's weather state.
        weather_options.freeze_simulation = pip_capture;
        weather_runtime::render(device, immediate, chain, target, scene_sample, weather_options);
    }
    // Lens rain sits on the glass, in front of the weather, before ReShade and capture.
    if (!pip_skip_effects && lens_rain_runtime::wants_render()) {
        DeviceStateScope lens_scope;
        lens_rain_runtime::render(device, immediate, target, pip_capture);
    }
    // The Post-FX grade (B-14) after lens rain, so drops flare and take the grade;
    // before ReShade (a preset still stacks on top), capture (Color records it)
    // and the Kara overlay (drawers and guides are never graded or warped).
    if (!pip_skip_effects && post_fx_runtime::wants_render()) {
        const auto ed = editor_snapshot();
        const auto recording = video::current_state();
        // Warp moves pixels: while an export also records layers or depth, the
        // Color take stays unwarped so every layer lines up with it.
        const bool layered_export =
            (recording == video::State::starting || recording == video::State::recording) &&
            (ed.video_layer_world || ed.video_layer_players || ed.video_layer_effects ||
             ed.video_layer_sky || ed.video_depth || video::wants_depth());
        DeviceStateScope post_fx_scope;
        // Lens warp uses the FOV the view callback really rendered.
        const double rendered_fov = camera_pip::rendered_fov();
        post_fx_runtime::render(device, immediate, target, layered_export, pip_capture,
                                pip_capture ? float(rendered_fov > 0.0 ? rendered_fov : pip_req.fov)
                                            : 0.0f);
    }
    CleanUser clean_user{};
    clean_user.sample = scene_sample;
    clean_user.pip = pip_capture || pip_mirror;
    clean_user.skip_video = pip_action.restore_main;
    clean_user.pip_width = pip_req.image_width;
    auto* frame_user = &clean_user;
    bool effects_handled = false;
    // The Effects layer's alpha comes from the difference between its black and white
    // takes. ReShade shaders such as grading curves, grain or sharpening change the two
    // differently and corrupt that alpha, so both takes are recorded ungraded. (Keyed DOF
    // stays: it is the same linear blur in both takes, so the alpha is still exact.)
    const auto plate = video::current_plate();
    if (plate == video::Plate::EffectsBlack || plate == video::Plate::EffectsWhite ||
        (plate == video::Plate::World && video::clean_world_plate())) {
        // clean_frame below records the ungraded frame.
    } else if (pip_skip_effects) {
        // A hidden PiP burst frame: the frozen main frame replaces it below.
        effects_handled = true;
    } else if (reshade_enabled() || reshade_overlay_pending()) {
        // The manual ReShade API changes graphics state. Restore the exact
        // engine context before Dolly draws or the real Present continues.
        DeviceStateScope effects_scope;
        effects_handled = reshade_render(chain, device, immediate, clean_frame, frame_user);
    } else {
        // Applies pending disable/teardown without adding a state swap to the
        // ordinary camera path when ReShade has never been configured.
        effects_handled = reshade_render(chain, device, immediate, clean_frame, frame_user);
    }
    if (!effects_handled)
        clean_frame(chain, device, immediate, frame_user);
    // ---- Camera-preview PiP: freeze / restore the main frame, hand off the target ----
    {
        ID3D11Texture2D* buffer = nullptr;
        if ((pip_action.snapshot_main || pip_action.restore_main) &&
            FAILED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&buffer))))
            buffer = nullptr;
        if (pip_action.snapshot_main &&
            (!buffer || !pip_resources.snapshot(device, immediate, buffer))) {
            // Without a frozen copy no hidden frame may be shown: never arm.
            pip_machine.reset();
            pip_latch.clear();
            pip_scheduler.note_burst_end(pip_now);
        }
        if (pip_action.restore_main && buffer)
            pip_resources.restore(immediate, buffer, target);
        if (buffer)
            buffer->Release();
        // Reclaim closed / playback / recording PiP surfaces strictly after any
        // pending restore_main has put the frozen main frame back on screen.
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
            // Re-publish the latched target, never the live request: the
            // settle frames converge on the pose this burst captures. A
            // request that moved meanwhile gets its own follow-up burst.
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
    if (!panel) panel_ui.cancel_position_graph();
    auto& io = ImGui::GetIO();
    if (panel != last_panel) {
        // Hidden frames already drop the queue; events fed since then belong
        // to the newly visible panel (a click that opened it must survive).
        io.ClearInputKeys();
        io.ClearInputMouse();
        last_panel = panel;
    }
    // Present must never perform OS cursor updates on the game's behalf.
    io.ConfigFlags =
        ImGuiConfigFlags_NoMouseCursorChange |
        (panel && !panel_ui.lite_mode() ? ImGuiConfigFlags_NavEnableKeyboard : 0);
    io.ConfigNavMoveSetMousePos = false;
    io.WantSetMousePos = false;
    io.MouseDrawCursor = panel;
    // Paused editing keeps render-only guides while desktop controls own
    // focus. Playback, game UI, console and capture still hide them.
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
        if (!draw_guides && !draw_grid && !draw_loading)
            return;
    } else {
        // A visible panel implies the game window has focus. A regain message
        // that never reached ImGui (dropped while the panel was hidden, or
        // cleared with the queue) left AppFocusLost set: ImGui then cleared
        // every key and wheel notch each frame. Heal it here, before the
        // pending input is fed, so Focus(true) precedes any post-regain key or
        // mouse event in the queue. A queued loss is fed first instead (its
        // regain may follow it in the queue), then healed if none did.
        const bool loss_pending = pending_focus_state() == 0;
        if (!loss_pending && !imgui_latest_focus(io))
            sync_imgui_focus(io, true);
        feed_pending_input();
        if (loss_pending && !imgui_latest_focus(io))
            sync_imgui_focus(io, true);
    }
    // A due cut thumbnail copies the game frame before the overlay paints it.
    if (panel)
        capture_cut_thumbnail(chain);
    DeviceStateScope graphics_scope;
    // Non-recorded live focus peaking & zebra viewfinder overlay (L3-04): runs
    // strictly after video capture and cut thumbnails, directly under ImGui.
    if (panel)
        post_fx_runtime::render_viewfinder(device, immediate, target);
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    // Window/input coordinates need not match the swapchain (resolution changes,
    // borderless scaling). Keep layout and mouse input in client coordinates;
    // scale only the renderer's viewport and scissor rectangles to the buffer.
    io.DisplayFramebufferScale = io.DisplaySize.x > 0 && io.DisplaySize.y > 0
                                     ? ImVec2(float(target_width) / io.DisplaySize.x,
                                              float(target_height) / io.DisplaySize.y)
                                     : ImVec2(1, 1);
    ImGui::NewFrame();
    panel_ui.reset_guides();
    // The Object Picker is its own mode: it replaces the normal panel and
    // suppresses the editing guides so the scene reads cleanly.
    if (draw_guides && !state.bone_picker && !state.object_picker)
        panel_ui.draw_path_guides(state, guides,desktop_preview);
    // The Anim dock's motion trail and onion-skin ghosts (its own gate).
    if (panel)
        panel_ui.draw_blocking_overlays(state);
    if (draw_grid && !state.bone_picker && !state.object_picker) {
        panel_ui.draw_framing_grid(state);
        diagnostic_grid.fetch_add(1, std::memory_order_relaxed);
    }
    if (panel) {
        if (state.object_picker)
            panel_ui.draw_object_picker(state);
        else if (state.bone_picker)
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
            // Created before the rail so the drawer, tabs and transport stay on
            // top of the viewport gizmos; the scene window still receives every
            // click outside those rail windows.
            if (!state.playing)
                panel_ui.draw_sandbox_scene(state);
            panel_ui.draw_rail(state, reinterpret_cast<ImTextureID>(rail_background_view));
            // The camera-preview PiP floats above the rail and the viewport.
            panel_ui.draw_camera_pip(state);
            pip_drawn = panel_ui.pip_open();
            rail_drawers_open.store(
                panel_ui.rail_drawers_open() || panel_ui.curve_gesture_active(),
                std::memory_order_release);
        }
    }
    // The Escape handoff reads the gesture state one frame later, so publish it
    // before Render: only a live, visible scene gesture claims Escape.
    sandbox_interaction_active.store(
        panel && sandbox_drawn &&
            (panel_ui.sandbox_interaction_active() || panel_ui.pip_interaction_active()),
        std::memory_order_release);
    // Boundless RMB look for the viewport fly and the in-PiP aim (published by
    // look_request when this function returns).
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
    if (draw_loading)
        panel_ui.draw_shader_notice();
    editor_text_input_active(panel && (ImGui::GetIO().WantTextInput ||
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)));
    // RMB viewport flight hides the software cursor while it is held or
    // arming. The flight state is final for this frame here (release, Escape,
    // focus loss and a skipped viewport all clear it first), and the next
    // frame starts again from io.MouseDrawCursor = panel.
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
            reset_depth_lifecycle();
            video::reset_resources();
            reshade_release_device();
            release_cut_thumbnails();
            // The frozen copy no longer matches the back buffer.
            pip_abort_burst(true);
            panel_ui.set_pip_frame(0, 0, 0, false, 0);
            release_target();
        }
    }
    const HRESULT result = original_resize(chain, count, width, height, format, flags);
    if (game_resize) {
        std::lock_guard<std::recursive_mutex> lock(render_mutex);
        if (chain == swapchain &&
            (result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET))
            release_device();
        resizing = false;
    }
    return result; // Recreate lazily at the next Present, including failed resizes.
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
    // Preserve UI input when the render thread is busy without blocking the
    // game's message thread (which a graphics driver may synchronously need).
    // Raw mouse data and editor bindings are handled immediately below.
    const bool ui_message = (message >= WM_KEYFIRST && message <= WM_KEYLAST) ||
                            (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) ||
                            message == WM_SETFOCUS || message == WM_KILLFOCUS ||
                            message == WM_ACTIVATEAPP || message == WM_ACTIVATE ||
                            message == WM_SETCURSOR;
    // Boundless RMB look: the cursor warps back to its anchor while the look
    // is engaged; those synthetic moves never reach ImGui.
    // A look still engaged after the overlay was disabled keeps ticking so
    // its pending release drains on this thread.
    const bool look_live = window == game_window && (enabled.load(std::memory_order_acquire) ||
                                                     editor_boundless_look_engaged());
    const bool look_move =
        look_live && message == WM_MOUSEMOVE && editor_boundless_look_window_tick(message);
    // Focus changes reach ImGui whenever the Panel owns the editor, even
    // though Windows has already moved the foreground (so focused(), and with
    // it editor_panel_visible(), reads false) by the time WM_ACTIVATE
    // (WA_INACTIVE), WM_ACTIVATEAPP(0) or WM_KILLFOCUS is dispatched: the loss
    // must still release ImGui's held keys, modifiers and buttons.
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
    // Engage / park / release the look on the game window thread (raw input,
    // RMB, keys, focus changes and the posted wake all arrive here). Never
    // re-tick on messages that explicitly force-released the look above.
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
        // The reviewed startup worker has already configured Players support.
        // Observe shader creation now: waiting for the game's first Present
        // misses shaders loaded beforehand, leaving valid player draws unknown.
        // This only records resource metadata; no capture or game draw is armed.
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
} // namespace

bool install_overlay_hooks() noexcept {
    // Post-FX grain is drawn once on each resolved motion-blur frame (B-18).
    // A function pointer keeps the recorder free of any Post-FX include.
    video::set_resolve_hook(&post_fx_runtime::render_resolved);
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
} // namespace dolly
