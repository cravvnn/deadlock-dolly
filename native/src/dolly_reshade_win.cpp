#include "dolly_editor.hpp"
#include "dolly_reshade.hpp"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include "../vendor/reshade/reshade_events.hpp"

extern "C" BOOL WINAPI K32EnumProcessModules(HANDLE process, HMODULE* modules, DWORD size,
                                             DWORD* needed);

namespace dolly {
namespace {
// ReShade 6.x ABI compatibility range (verified against crosire/reshade v6.0.0..v6.9.1):
// all 15 effect_runtime vtable slots Dolly calls, all 3 addon_event enum values,
// and ReShadeCreateEffectRuntime/Destroy/UpdateAndPresent signatures are identical
// from API 10 (v6.0.0) through API 21 (v6.9.1). ReShadeRegisterAddon accepts any
// api_version <= RESHADE_API_VERSION within the 6.x bucket (api_version / 10000 == 0),
// so probing descending from kReShadeApiMax down to kReShadeApiMin works cleanly for
// v6.0..v6.9.1 and remains forward-compatible with newer 6.x releases (6.10+).
constexpr std::uint32_t kReShadeApiMax = 21;
constexpr std::uint32_t kReShadeApiMin = 10;
constexpr std::uint64_t kCleanFrameGrace = 30;
using Runtime = reshade::api::effect_runtime;
using CreateRuntime = bool (*)(reshade::api::device_api, void*, void*, void*, const char*,
                               Runtime**);
using DestroyRuntime = void (*)(Runtime*);
using PresentRuntime = void (*)(Runtime*);
using RegisterAddon = bool (*)(void*, std::uint32_t);
using RegisterEvent = void (*)(void*, reshade::addon_event, void*);

struct Backend {
    HMODULE module = nullptr, addon = nullptr;
    CreateRuntime create = nullptr;
    DestroyRuntime destroy = nullptr;
    PresentRuntime present = nullptr;
    RegisterEvent register_event = nullptr;
    std::uint32_t negotiated_api = 0;
    std::string runtime_version;
    std::wstring library_path, config_path;
    std::string config_utf8;
};
std::shared_ptr<const Backend> backend;
std::mutex initialize_mutex, message_mutex;
std::mutex load_request_mutex;
std::wstring loading_library, loading_config;
char status_message[192] = "ReShade is not configured.";
std::atomic<bool> configured{false}, active{false}, available{false}, opened{false};
std::atomic<bool> wanted{false}, loading{false}, failed{false};
std::atomic<unsigned> requested{0};
std::atomic<std::uint64_t> frames{0}, missing_clean{0};

// Runtime state is accessed exclusively under the caller's render mutex.
Runtime* runtime = nullptr;
IDXGISwapChain* runtime_chain = nullptr;
bool creation_failed = false, applying_request = false;
bool clean_delivered = false, updating = false;
ReShadeCleanFrame frame_callback = nullptr;
void* frame_user = nullptr;
ID3D11Device* frame_device = nullptr;
ID3D11DeviceContext* frame_context = nullptr;

template <class T> struct Com {
    T* p = nullptr;
    ~Com() { reset(); }
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    Com(Com&& other) noexcept : p(other.p) { other.p = nullptr; }
    Com& operator=(Com&& other) noexcept {
        if (this != &other) {
            reset(other.p);
            other.p = nullptr;
        }
        return *this;
    }
    void reset(T* value = nullptr) noexcept {
        if (p)
            p->Release();
        p = value;
    }
    T** put() {
        reset();
        return &p;
    }
};

ID3D11Texture2D* depth_source = nullptr;
depth::DepthViewportRect depth_viewport{};
D3D11_TEXTURE2D_DESC depth_built_desc{};
Com<ID3D11Texture2D> depth_copies[2];
Com<ID3D11ShaderResourceView> depth_views[2];
unsigned depth_ping = 0;
bool depth_bound = false;

constexpr unsigned kInputCapacity = 512;
std::array<ReShadeInputEvent, kInputCapacity> input_events{};
std::atomic<unsigned> input_write{0}, input_read{0};
std::array<bool, 256> forwarded_down{};

void message(const char* text) noexcept {
    std::lock_guard<std::mutex> lock(message_mutex);
    std::snprintf(status_message, sizeof(status_message), "%s", text);
}

bool absolute_path(const wchar_t* path) noexcept {
    if (!path || !*path)
        return false;
    return (path[0] && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) ||
           (path[0] == L'\\' && path[1] == L'\\');
}

std::string utf8(const wchar_t* path) {
    const int count =
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, nullptr, 0, nullptr, nullptr);
    if (count < 2)
        return {};
    std::string result(static_cast<std::size_t>(count), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, result.data(), count, nullptr,
                             nullptr))
        return {};
    result.pop_back();
    return result;
}

std::string read_dll_file_version(const wchar_t* path) noexcept {
    if (!path || !*path)
        return {};
    HMODULE ver_mod = LoadLibraryExW(L"version.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ver_mod)
        return {};
    using GetSizeFn = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
    using GetInfoFn = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
    using QueryFn = BOOL(WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);
    const auto get_size = reinterpret_cast<GetSizeFn>(GetProcAddress(ver_mod, "GetFileVersionInfoSizeW"));
    const auto get_info = reinterpret_cast<GetInfoFn>(GetProcAddress(ver_mod, "GetFileVersionInfoW"));
    const auto query = reinterpret_cast<QueryFn>(GetProcAddress(ver_mod, "VerQueryValueW"));
    std::string out;
    if (get_size && get_info && query) {
        DWORD handle = 0;
        const DWORD size = get_size(path, &handle);
        if (size > 0 && size <= 1024u * 1024u) {
            std::vector<std::uint8_t> buf(size);
            if (get_info(path, 0, size, buf.data())) {
                VS_FIXEDFILEINFO* fixed = nullptr;
                UINT fixed_len = 0;
                if (query(buf.data(), L"\\", reinterpret_cast<void**>(&fixed), &fixed_len) && fixed &&
                    fixed_len >= sizeof(VS_FIXEDFILEINFO) && fixed->dwSignature == 0xFEEF04BDu) {
                    const unsigned maj = HIWORD(fixed->dwFileVersionMS);
                    const unsigned min = LOWORD(fixed->dwFileVersionMS);
                    const unsigned pat = HIWORD(fixed->dwFileVersionLS);
                    char text[48]{};
                    std::snprintf(text, sizeof(text), "%u.%u.%u", maj, min, pat);
                    out = text;
                }
            }
        }
    }
    FreeLibrary(ver_mod);
    return out;
}

std::uint32_t preferred_api_for_version(const std::string& version) noexcept {
    unsigned maj = 0, min = 0;
    if (std::sscanf(version.c_str(), "%u.%u", &maj, &min) != 2 || maj != 6)
        return 0;
    if (min >= 9)
        return 21;
    switch (min) {
    case 8: return 20;
    case 7: return 19;
    case 6: return 18;
    case 5: return 17;
    case 4: return 16;
    case 3: return 14;
    case 2: return 13;
    case 1: return 12;
    case 0: return 10;
    default: return 0;
    }
}

bool negotiate_reshade_api(RegisterAddon register_addon, void* addon,
                           const std::string& runtime_version,
                           std::uint32_t& negotiated) noexcept {
    if (!register_addon || !addon)
        return false;
    const std::uint32_t preferred = preferred_api_for_version(runtime_version);
    if (preferred >= kReShadeApiMin && preferred <= kReShadeApiMax &&
        register_addon(addon, preferred)) {
        negotiated = preferred;
        return true;
    }
    for (std::uint32_t api = kReShadeApiMax; api >= kReShadeApiMin; --api) {
        if (api == preferred) {
            if (api == kReShadeApiMin)
                break;
            continue;
        }
        if (register_addon(addon, api)) {
            negotiated = api;
            return true;
        }
        if (api == kReShadeApiMin)
            break;
    }
    negotiated = 0;
    return false;
}

std::string format_runtime_label(const std::string& version, std::uint32_t api) {
    char buf[96]{};
    if (!version.empty() && api > 0)
        std::snprintf(buf, sizeof(buf), "ReShade %s (API %u)", version.c_str(), api);
    else if (!version.empty())
        std::snprintf(buf, sizeof(buf), "ReShade %s", version.c_str());
    else if (api > 0)
        std::snprintf(buf, sizeof(buf), "ReShade (API %u)", api);
    else
        std::snprintf(buf, sizeof(buf), "ReShade");
    return buf;
}

bool another_runtime_loaded() noexcept {
    std::array<HMODULE, 2048> modules{};
    DWORD bytes = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), modules.data(), sizeof(modules), &bytes) ||
        bytes > sizeof(modules))
        return true;
    for (DWORD index = 0; index < bytes / sizeof(HMODULE); ++index)
        if (GetProcAddress(modules[index], "ReShadeCreateEffectRuntime") ||
            GetProcAddress(modules[index], "ReShadeRegisterAddon"))
            return true;
    return false;
}

bool publish_existing_raw_registrations() noexcept {
    // ReShade was loaded after the game registered input. Its documented input
    // implementation ignores WM_INPUT buttons unless it observed NOLEGACY at
    // registration time. Republish only the existing mouse/keyboard entries,
    // preserving every flag and target, to let its hook learn those settings.
    std::array<RAWINPUTDEVICE, 128> devices{};
    UINT count = static_cast<UINT>(devices.size());
    const UINT found = GetRegisteredRawInputDevices(devices.data(), &count, sizeof(RAWINPUTDEVICE));
    if (found == UINT(-1) || found > devices.size())
        return false;
    std::array<RAWINPUTDEVICE, 128> replay{};
    UINT replay_count = 0;
    for (UINT index = 0; index < found; ++index)
        if (devices[index].usUsagePage == 1 &&
            (devices[index].usUsage == 2 || devices[index].usUsage == 6))
            replay[replay_count++] = devices[index];
    return replay_count == 0 ||
           RegisterRawInputDevices(replay.data(), replay_count, sizeof(RAWINPUTDEVICE));
}

void push_input(unsigned vk, bool down, unsigned modifiers) noexcept {
    const unsigned write = input_write.load(std::memory_order_relaxed);
    const unsigned next = (write + 1) % kInputCapacity;
    if (next == input_read.load(std::memory_order_acquire)) {
        return;
    }
    input_events[write] = {static_cast<std::uint16_t>(vk), static_cast<std::uint16_t>(modifiers),
                           down};
    forwarded_down[vk] = down;
    input_write.store(next, std::memory_order_release);
}

void release_input() noexcept {
    for (unsigned vk = 1; vk < forwarded_down.size(); ++vk)
        if (forwarded_down[vk])
            push_input(vk, false, 0);
}

bool mouse_key(unsigned vk, unsigned& button) noexcept {
    switch (vk) {
    case VK_LBUTTON:
        button = 0;
        return true;
    case VK_RBUTTON:
        button = 1;
        return true;
    case VK_MBUTTON:
        button = 2;
        return true;
    case VK_XBUTTON1:
        button = 3;
        return true;
    case VK_XBUTTON2:
        button = 4;
        return true;
    default:
        return false;
    }
}

void observe_input(Runtime* source) noexcept {
    const bool menu = opened.load(std::memory_order_acquire);
    const unsigned modifiers = (source->is_key_down(VK_CONTROL) ? 1u : 0u) |
                               (source->is_key_down(VK_MENU) ? 2u : 0u) |
                               (source->is_key_down(VK_SHIFT) ? 4u : 0u);
    for (unsigned vk = 1; vk < forwarded_down.size(); ++vk) {
        unsigned button = 0;
        const bool mouse = mouse_key(vk, button);
        const bool down = mouse ? source->is_mouse_button_down(button) : source->is_key_down(vk);
        const bool pressed =
            mouse ? source->is_mouse_button_pressed(button) : source->is_key_pressed(vk);
        if (menu && pressed && !forwarded_down[vk])
            push_input(vk, true, modifiers);
        else if (!down && forwarded_down[vk])
            push_input(vk, false, modifiers);
    }
}

bool on_open_overlay(Runtime* source, bool open, reshade::api::input_source) noexcept {
    if (source != runtime)
        return false;
    if (applying_request)
        return false;
    if (open)
        return true;
    unsigned expected = 0;
    requested.compare_exchange_strong(expected, 1u, std::memory_order_acq_rel);
    return true;
}

std::mutex gUniformCatalogMutex;
std::vector<ReShadeUniformInfo> gUniformCatalog;
std::atomic<bool> gUniformCatalogDirty{true};

void refresh_uniform_catalog(Runtime* target) noexcept {
    if (!target)
        return;
    std::vector<ReShadeUniformInfo> discovered;
    try {
        target->enumerate_uniform_variables(
            nullptr, [&](Runtime* source, reshade::api::effect_uniform_variable variable) {
                if (discovered.size() >= 128)
                    return;
                reshade::api::format base_type = reshade::api::format::unknown;
                std::uint32_t rows = 1, cols = 1, arr = 0;
                source->get_uniform_variable_type(variable, &base_type, &rows, &cols, &arr);
                if (base_type != reshade::api::format::r32_float)
                    return;
                char uname[64]{};
                std::size_t ulen = sizeof(uname);
                source->get_uniform_variable_name(variable, uname, &ulen);
                if (!uname[0])
                    return;
                char ename[64]{};
                std::size_t elen = sizeof(ename);
                source->get_uniform_variable_effect_name(variable, ename, &elen);
                float vals[4]{};
                const std::uint32_t comps = std::clamp(rows * cols, 1u, 4u);
                source->get_uniform_value_float(variable, vals, comps);
                ReShadeUniformInfo info{};
                std::snprintf(info.uniform_name, sizeof(info.uniform_name), "%.31s", uname);
                std::snprintf(info.effect_name, sizeof(info.effect_name), "%.31s", ename);
                info.current_value = std::isfinite(vals[0]) ? vals[0] : 0.0f;
                info.components = comps;
                discovered.push_back(info);
            });
    } catch (...) {
    }
    std::lock_guard<std::mutex> lock(gUniformCatalogMutex);
    gUniformCatalog.swap(discovered);
    gUniformCatalogDirty.store(false, std::memory_order_release);
}

void push_shader_curves(Runtime* target) noexcept {
    if (!target)
        return;
    if (gUniformCatalogDirty.load(std::memory_order_acquire))
        refresh_uniform_catalog(target);
    const auto curves = editor_wave2_shader_curves();
    if (!curves || curves->count == 0)
        return;
    double shot_t = 0.0;
    if (const auto anim = editor_scene_anim_snapshot())
        shot_t = std::max(0.0, double(anim->playhead));
    else
        shot_t = std::max(0.0, double(editor_snapshot().playhead));
    try {
        target->enumerate_uniform_variables(
            nullptr, [&](Runtime* source, reshade::api::effect_uniform_variable variable) {
                char uname[64]{};
                std::size_t ulen = sizeof(uname);
                source->get_uniform_variable_name(variable, uname, &ulen);
                if (!uname[0])
                    return;
                const std::uint32_t n =
                    std::min<std::uint32_t>(curves->count, std::uint32_t(wave2::kMaxShaderCurves));
                for (std::uint32_t i = 0; i < n; ++i) {
                    const auto& c = curves->curves[i];
                    if (c.uniform_name[0] && std::strncmp(uname, c.uniform_name, 31) == 0) {
                        const float v = wave2::evaluate_shader_curve(c, shot_t);
                        const float vals[4]{v, v, v, v};
                        const std::size_t ncomp =
                            (c.component_mask & 8u) ? 4u : (c.component_mask & 4u) ? 3u
                            : (c.component_mask & 2u) ? 2u : 1u;
                        source->set_uniform_value_float(variable, vals, ncomp);
                        break;
                    }
                }
            });
    } catch (...) {
    }
}

void on_overlay(Runtime* source) noexcept {
    if (source != runtime || !updating)
        return;
    push_shader_curves(source);
    observe_input(source);
    if (opened.load(std::memory_order_acquire))
        source->block_input_next_frame();
    if (!clean_delivered) {
        clean_delivered = true;
        if (frame_callback)
            frame_callback(runtime_chain, frame_device, frame_context, frame_user);
    }
}

void publish_depth_ready(Runtime* target, bool ready) noexcept {
    if (!target)
        return;
    try {
        target->enumerate_uniform_variables(
            nullptr, [ready](Runtime* source, reshade::api::effect_uniform_variable variable) {
                char semantic[32]{};
                if (source->get_annotation_string_from_uniform_variable(variable, "source",
                                                                        semantic) &&
                    std::strcmp(semantic, "bufready_depth") == 0)
                    source->set_uniform_value_bool(variable, ready);
            });
    } catch (...) {
    }
}

void on_effects_reloaded(Runtime* source) noexcept {
    if (source != runtime)
        return;
    publish_depth_ready(runtime, depth_bound);
    gUniformCatalogDirty.store(true, std::memory_order_release);
    refresh_uniform_catalog(runtime);
}

void clear_frame() noexcept {
    updating = false;
    frame_callback = nullptr;
    frame_user = nullptr;
    frame_device = nullptr;
    frame_context = nullptr;
}
}

static bool initialize_impl(const wchar_t* library_path, const wchar_t* config_path) noexcept {
    std::lock_guard<std::mutex> lock(initialize_mutex);
    try {
        configured.store(true, std::memory_order_release);
        if (!absolute_path(library_path) || !absolute_path(config_path)) {
            message("ReShade needs an absolute runtime DLL path and a separate Dolly config path.");
            return false;
        }
        if (auto existing = std::atomic_load(&backend)) {
            if (existing->library_path != library_path || existing->config_path != config_path) {
                message(
                    "Restart the editing session to change the ReShade runtime or configuration.");
                return false;
            }
            active.store(true, std::memory_order_release);
            return true;
        }
        wchar_t disabled[8]{};
        if (GetEnvironmentVariableW(L"RESHADE_DISABLE_GRAPHICS_HOOK", disabled,
                                    static_cast<DWORD>(std::size(disabled))) != 1 ||
            disabled[0] != L'1') {
            message("Start a new Dolly session with its optional ReShade setting enabled.");
            return false;
        }
        // Clear any inherited RESHADE_DISABLE_INPUT_HOOK unconditionally before
        // LoadLibraryExW: ReShade checks variable existence (even "0" disables
        // user32/DirectInput hooks and causes "No keyboard or mouse input available.").
        SetEnvironmentVariableW(L"RESHADE_DISABLE_INPUT_HOOK", nullptr);
        if (another_runtime_loaded()) {
            message(
                "Another ReShade runtime is already loaded. Dolly's managed runtime was not started.");
            return false;
        }
        const auto file_attributes = GetFileAttributesW(library_path);
        if (file_attributes == INVALID_FILE_ATTRIBUTES ||
            (file_attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            message("The selected ReShade runtime DLL does not exist.");
            return false;
        }
        auto candidate = std::make_shared<Backend>();
        candidate->library_path = library_path;
        candidate->config_path = config_path;
        candidate->config_utf8 = utf8(config_path);
        if (candidate->config_utf8.empty()) {
            message("The ReShade configuration path could not be converted to UTF-8.");
            return false;
        }
        candidate->runtime_version = read_dll_file_version(library_path);
        candidate->module = LoadLibraryExW(
            library_path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!candidate->module) {
            const DWORD err = GetLastError();
            if (err == ERROR_BAD_EXE_FORMAT) {
                message(
                    "ReShade could not load (32-bit or invalid DLL). Select a 64-bit ReShade 6.x DLL with full add-on support.");
            } else {
                message(
                    "ReShade could not load. Select an official 64-bit ReShade 6.x runtime with full add-on support.");
            }
            return false;
        }
        candidate->create = reinterpret_cast<CreateRuntime>(
            GetProcAddress(candidate->module, "ReShadeCreateEffectRuntime"));
        candidate->destroy = reinterpret_cast<DestroyRuntime>(
            GetProcAddress(candidate->module, "ReShadeDestroyEffectRuntime"));
        candidate->present = reinterpret_cast<PresentRuntime>(
            GetProcAddress(candidate->module, "ReShadeUpdateAndPresentEffectRuntime"));
        candidate->register_event = reinterpret_cast<RegisterEvent>(
            GetProcAddress(candidate->module, "ReShadeRegisterEventForAddon"));
        const auto register_addon = reinterpret_cast<RegisterAddon>(
            GetProcAddress(candidate->module, "ReShadeRegisterAddon"));
        if (!candidate->create || !candidate->destroy || !candidate->present ||
            !candidate->register_event || !register_addon) {
            message(
                "Selected DLL is missing ReShade 6.x add-on exports. Choose a 64-bit ReShade 6.x DLL with full add-on support and restart.");
            return false;
        }
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&reshade_initialize),
                                &candidate->addon) ||
            !negotiate_reshade_api(register_addon, candidate->addon, candidate->runtime_version,
                                   candidate->negotiated_api)) {
            char detail[192]{};
            if (!candidate->runtime_version.empty()) {
                std::snprintf(
                    detail, sizeof(detail),
                    "Unsupported ReShade %s runtime. Use any 64-bit ReShade 6.x (v6.0-v6.9.1+) with full add-on support and restart.",
                    candidate->runtime_version.c_str());
            } else {
                std::snprintf(
                    detail, sizeof(detail),
                    "Unsupported ReShade runtime. Use any 64-bit ReShade 6.x (v6.0-v6.9.1+) with full add-on support and restart.");
            }
            message(detail);
            return false;
        }
        if (!publish_existing_raw_registrations()) {
            message(
                "ReShade could not synchronize existing mouse input. Restart the editing session.");
            return false;
        }
        candidate->register_event(candidate->addon, reshade::addon_event::reshade_overlay,
                                  reinterpret_cast<void*>(&on_overlay));
        candidate->register_event(candidate->addon, reshade::addon_event::reshade_open_overlay,
                                  reinterpret_cast<void*>(&on_open_overlay));
        candidate->register_event(candidate->addon, reshade::addon_event::reshade_reloaded_effects,
                                  reinterpret_cast<void*>(&on_effects_reloaded));
        const std::string label =
            format_runtime_label(candidate->runtime_version, candidate->negotiated_api);
        std::atomic_store(&backend, std::shared_ptr<const Backend>(candidate));
        active.store(true, std::memory_order_release);
        char loaded_msg[192]{};
        std::snprintf(loaded_msg, sizeof(loaded_msg),
                      "%s loaded; waiting for the DirectX 11 game view.", label.c_str());
        message(loaded_msg);
        return true;
    } catch (...) {
        message("ReShade initialization failed; Dolly's camera remains available.");
        return false;
    }
}

bool reshade_initialize(const wchar_t* library_path, const wchar_t* config_path) noexcept {
    wanted.store(true, std::memory_order_release);
    failed.store(false, std::memory_order_release);
    const bool result = initialize_impl(library_path, config_path);
    if (!result)
        failed.store(true, std::memory_order_release);
    return result;
}

bool reshade_initialize_async(const wchar_t* library_path, const wchar_t* config_path) noexcept {
    try {
        if (!absolute_path(library_path) || !absolute_path(config_path)) {
            configured.store(true, std::memory_order_release);
            failed.store(true, std::memory_order_release);
            message("ReShade needs an absolute runtime DLL path and a separate Dolly config path.");
            return false;
        }
        std::lock_guard<std::mutex> lock(load_request_mutex);
        if (loading.load(std::memory_order_acquire)) {
            const bool same = loading_library == library_path && loading_config == config_path;
            if (same)
                wanted.store(true, std::memory_order_release);
            return same;
        }
        if (auto existing = std::atomic_load(&backend)) {
            if (existing->library_path != library_path || existing->config_path != config_path) {
                message(
                    "Restart the editing session to change the ReShade runtime or configuration.");
                return false;
            }
            if (failed.load(std::memory_order_acquire)) {
                message("Restart the editing session after a ReShade runtime error.");
                return false;
            }
            wanted.store(true, std::memory_order_release);
            active.store(true, std::memory_order_release);
            return true;
        }
        loading_library = library_path;
        loading_config = config_path;
        configured.store(true, std::memory_order_release);
        wanted.store(true, std::memory_order_release);
        failed.store(false, std::memory_order_release);
        loading.store(true, std::memory_order_release);
        message("Loading ReShade.");
        std::thread([dll = loading_library, ini = loading_config] {
            const bool result = initialize_impl(dll.c_str(), ini.c_str());
            if (!result)
                failed.store(true, std::memory_order_release);
            loading.store(false, std::memory_order_release);
        }).detach();
        return true;
    } catch (...) {
        loading.store(false, std::memory_order_release);
        failed.store(true, std::memory_order_release);
        wanted.store(false, std::memory_order_release);
        message("ReShade's loader thread could not start.");
        return false;
    }
}

void reshade_set_enabled(bool enabled) noexcept {
    wanted.store(enabled, std::memory_order_release);
    active.store(enabled && !failed.load(std::memory_order_acquire) &&
                     bool(std::atomic_load(&backend)),
                 std::memory_order_release);
    if (!enabled) {
        const bool has_menu = opened.load() || available.load() || requested.load() == 2;
        requested.store(has_menu ? 1u : 0u, std::memory_order_release);
    }
}

bool reshade_enabled() noexcept {
    return wanted.load(std::memory_order_acquire) && active.load(std::memory_order_acquire);
}

ReShadeStatus reshade_status() noexcept {
    ReShadeStatus result;
    result.configured = configured.load();
    result.loaded = bool(std::atomic_load(&backend));
    result.available = available.load();
    result.overlay_open = opened.load();
    result.overlay_pending = requested.load() != 0;
    result.enabled = reshade_enabled();
    result.loading = loading.load();
    result.failed = failed.load();
    result.rendered_frames = frames.load();
    result.missing_clean_frames = missing_clean.load();
    std::lock_guard<std::mutex> lock(message_mutex);
    std::snprintf(result.message, sizeof(result.message), "%s", status_message);
    return result;
}

bool reshade_request_overlay(bool open) noexcept {
    if (open && !reshade_available())
        return false;
    if (!open && !opened.load() && !requested.load())
        return true;
    requested.store(open ? 2u : 1u, std::memory_order_release);
    return true;
}
bool reshade_overlay_open() noexcept {
    return opened.load(std::memory_order_acquire);
}
bool reshade_overlay_pending() noexcept {
    return requested.load(std::memory_order_acquire) != 0;
}
bool reshade_available() noexcept {
    return reshade_enabled() && available.load(std::memory_order_acquire);
}

bool reshade_pop_input(ReShadeInputEvent& event) noexcept {
    const unsigned read = input_read.load(std::memory_order_relaxed);
    if (read == input_write.load(std::memory_order_acquire))
        return false;
    event = input_events[read];
    input_read.store((read + 1) % kInputCapacity, std::memory_order_release);
    return true;
}

void release_depth_resources(Runtime* target) noexcept {
    if (target && (depth_views[0].p || depth_views[1].p)) {
        try {
            target->update_texture_bindings("DEPTH", reshade::api::resource_view{0},
                                            reshade::api::resource_view{0});
        } catch (...) {
        }
    }
    publish_depth_ready(target, false);
    depth_bound = false;
    depth_ping = 0;
    depth_built_desc = {};
    depth_copies[0].reset();
    depth_copies[1].reset();
    depth_views[0].reset();
    depth_views[1].reset();
}

bool build_depth_resources(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& source,
                           Com<ID3D11Texture2D>* copies,
                           Com<ID3D11ShaderResourceView>* views) noexcept {
    DXGI_FORMAT view_format = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT copy_format = DXGI_FORMAT_UNKNOWN;
    if (source.Format == DXGI_FORMAT_D32_FLOAT || source.Format == DXGI_FORMAT_R32_TYPELESS) {
        view_format = DXGI_FORMAT_R32_FLOAT;
        copy_format = DXGI_FORMAT_R32_TYPELESS;
    } else if (source.Format == DXGI_FORMAT_D24_UNORM_S8_UINT ||
               source.Format == DXGI_FORMAT_R24G8_TYPELESS) {
        view_format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        copy_format = DXGI_FORMAT_R24G8_TYPELESS;
    } else {
        return false;
    }
    D3D11_TEXTURE2D_DESC copy = source;
    copy.Format = copy_format;
    copy.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    copy.Usage = D3D11_USAGE_DEFAULT;
    copy.CPUAccessFlags = 0;
    copy.MiscFlags = 0;
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = view_format;
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    for (auto& texture : {&copies[0], &copies[1]}) {
        if (FAILED(device->CreateTexture2D(&copy, nullptr, texture->put())))
            return false;
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (FAILED(device->CreateShaderResourceView(copies[i].p, &view, views[i].put())))
            return false;
    }
    return true;
}

void publish_depth(ID3D11Device* device, ID3D11DeviceContext* context, Runtime* target) noexcept {
    if (!target || !device || !context)
        return;
    try {
        if (!depth_source) {
            release_depth_resources(target);
            return;
        }
        D3D11_TEXTURE2D_DESC source{};
        depth_source->GetDesc(&source);
        const depth::DepthViewportRect vp =
            (depth_viewport.valid() && depth_viewport.tex_w == source.Width &&
             depth_viewport.tex_h == source.Height)
                ? depth_viewport
                : depth::DepthViewportRect::full(source.Width, source.Height);
        D3D11_TEXTURE2D_DESC cropped = source;
        cropped.Width = vp.vp_w;
        cropped.Height = vp.vp_h;
        const auto copy_depth = [&](ID3D11Texture2D* dst) {
            if (vp.is_subrect()) {
                const D3D11_BOX box{vp.vp_x, vp.vp_y, 0, vp.vp_x + vp.vp_w, vp.vp_y + vp.vp_h, 1};
                context->CopySubresourceRegion(dst, 0, 0, 0, 0, depth_source, 0, &box);
            } else {
                context->CopyResource(dst, depth_source);
            }
        };
        if (!depth_copies[0].p || cropped.Width != depth_built_desc.Width ||
            cropped.Height != depth_built_desc.Height ||
            cropped.Format != depth_built_desc.Format) {
            Com<ID3D11Texture2D> copies[2];
            Com<ID3D11ShaderResourceView> views[2];
            if (!build_depth_resources(device, cropped, copies, views))
                return;
            copy_depth(copies[0].p);
            target->update_texture_bindings(
                "DEPTH",
                reshade::api::resource_view{reinterpret_cast<std::uint64_t>(views[0].p)},
                reshade::api::resource_view{0});
            depth_bound = true;
            for (unsigned i = 0; i < 2; ++i) {
                depth_copies[i] = std::move(copies[i]);
                depth_views[i] = std::move(views[i]);
            }
            depth_built_desc = cropped;
            depth_ping = 1;
            publish_depth_ready(target, true);
            return;
        }
        const unsigned index = depth_ping;
        copy_depth(depth_copies[index].p);
        depth_ping ^= 1;
        target->update_texture_bindings(
            "DEPTH",
            reshade::api::resource_view{reinterpret_cast<std::uint64_t>(depth_views[index].p)},
            reshade::api::resource_view{0});
        depth_bound = true;
    } catch (...) {
    }
}

void reshade_set_scene_depth(ID3D11Texture2D* texture,
                             depth::DepthViewportRect viewport) noexcept {
    depth_viewport = texture ? viewport : depth::DepthViewportRect{};
    if (texture == depth_source)
        return;
    if (texture)
        texture->AddRef();
    if (depth_source)
        depth_source->Release();
    depth_source = texture;
}

bool reshade_render(IDXGISwapChain* chain, ID3D11Device* device, ID3D11DeviceContext* context,
                    ReShadeCleanFrame clean_frame, void* user_data) noexcept {
    const auto api = std::atomic_load(&backend);
    if (!api || !reshade_enabled()) {
        if (runtime)
            reshade_release_device();
        else {
            opened.store(false, std::memory_order_release);
            requested.store(0, std::memory_order_release);
            available.store(false, std::memory_order_release);
        }
        return false;
    }
    if (!chain || !device || !context || creation_failed)
        return false;
    if (runtime && chain != runtime_chain)
        return false;
    bool handled = false;
    try {
        if (!runtime) {
            DXGI_SWAP_CHAIN_DESC desc{};
            const bool described = SUCCEEDED(chain->GetDesc(&desc));
            const bool sdr = desc.BufferDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                             desc.BufferDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                             desc.BufferDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                             desc.BufferDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
            if (!described || desc.SampleDesc.Count != 1 || !sdr) {
                creation_failed = true;
                failed.store(true, std::memory_order_release);
                active.store(false, std::memory_order_release);
                message(
                    "ReShade requires a single-sample SDR RGBA/BGRA game backbuffer. Disable MSAA/HDR and restart the editing session.");
                return false;
            }
            DWORD window_pid = 0;
            if (!desc.OutputWindow ||
                !GetWindowThreadProcessId(desc.OutputWindow, &window_pid) ||
                window_pid != GetCurrentProcessId()) {
                creation_failed = true;
                failed.store(true, std::memory_order_release);
                active.store(false, std::memory_order_release);
                message(
                    "ReShade cannot attach input to a swapchain owned by another process. Disable external overlays (Special K, RivaTuner, capture wrappers) and restart.");
                return false;
            }
            Runtime* created = nullptr;
            if (!api->create(reshade::api::device_api::d3d11, device, context, chain,
                             api->config_utf8.c_str(), &created) ||
                !created) {
                creation_failed = true;
                failed.store(true, std::memory_order_release);
                message("ReShade could not create a runtime for this DirectX 11 view.");
                return false;
            }
            // SDL3 registers raw mouse input on its helper HWND after startup;
            // republish existing mouse/keyboard raw registrations now that the
            // runtime and swapchain window are bound so ReShade sees them.
            publish_existing_raw_registrations();
            runtime = created;
            runtime_chain = chain;
            opened.store(false);
            applying_request = true;
            runtime->open_overlay(false, reshade::api::input_source::none);
            applying_request = false;
            available.store(true, std::memory_order_release);
            const std::string ready_label =
                format_runtime_label(api->runtime_version, api->negotiated_api);
            char ready_msg[192]{};
            std::snprintf(ready_msg, sizeof(ready_msg), "%s is ready.", ready_label.c_str());
            message(ready_msg);
        }
        const unsigned request = requested.load(std::memory_order_acquire);
        if (request) {
            if (request == 2)
                publish_existing_raw_registrations();
            applying_request = true;
            const bool accepted = runtime->open_overlay(
                request == 2, request == 2 ? reshade::api::input_source::mouse
                                           : reshade::api::input_source::none);
            applying_request = false;
            if (accepted)
                opened.store(request == 2, std::memory_order_release);
            else
                message("ReShade declined the menu request.");
            unsigned expected = request;
            requested.compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
        }
        frame_callback = clean_frame;
        frame_user = user_data;
        frame_device = device;
        frame_context = context;
        clean_delivered = false;
        updating = true;
        publish_depth(device, context, runtime);
        handled = true;
        api->present(runtime);
        const auto rendered = ++frames;
        if (!clean_delivered) {
            ++missing_clean;
            if (rendered == 1) {
                failed.store(true, std::memory_order_release);
                active.store(false, std::memory_order_release);
                available.store(false, std::memory_order_release);
                message(
                    "ReShade stopped: its clean-frame callback is unavailable. Select the full add-on runtime and restart.");
            } else if (missing_clean.load(std::memory_order_relaxed) == kCleanFrameGrace) {
                message(
                    "ReShade paused its add-on events (online network traffic). Color effects and Dolly's depth still work; recording needs the events to settle.");
            }
        } else if (missing_clean.exchange(0, std::memory_order_relaxed) != 0) {
            message("ReShade add-on events resumed.");
        }
        clear_frame();
        return true;
    } catch (...) {
        applying_request = false;
        clear_frame();
        active.store(false, std::memory_order_release);
        failed.store(true, std::memory_order_release);
        available.store(false, std::memory_order_release);
        opened.store(false, std::memory_order_release);
        requested.store(0, std::memory_order_release);
        release_input();
        message("ReShade stopped after a runtime error; Dolly's camera remains available.");
        return handled;
    }
}

void reshade_release_device() noexcept {
    available.store(false, std::memory_order_release);
    opened.store(false, std::memory_order_release);
    requested.store(0, std::memory_order_release);
    clear_frame();
    release_input();
    release_depth_resources(runtime);
    if (depth_source) {
        depth_source->Release();
        depth_source = nullptr;
    }
    Runtime* previous = runtime;
    runtime = nullptr;
    runtime_chain = nullptr;
    creation_failed = false;
    if (previous) {
        const auto api = std::atomic_load(&backend);
        if (api) {
            try {
                api->destroy(previous);
            } catch (...) {
                active.store(false, std::memory_order_release);
                failed.store(true, std::memory_order_release);
                message("ReShade could not release its runtime; restart the editing session.");
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(gUniformCatalogMutex);
        gUniformCatalog.clear();
        gUniformCatalogDirty.store(true, std::memory_order_release);
    }
}

std::vector<ReShadeUniformInfo> reshade_uniform_catalog() noexcept {
    std::lock_guard<std::mutex> lock(gUniformCatalogMutex);
    return gUniformCatalog;
}

void reshade_set_uniform_catalog_for_test(std::vector<ReShadeUniformInfo> items) noexcept {
    std::lock_guard<std::mutex> lock(gUniformCatalogMutex);
    gUniformCatalog.swap(items);
    gUniformCatalogDirty.store(false, std::memory_order_release);
}

void reshade_set_overlay_open_for_test(bool open) noexcept {
    opened.store(open, std::memory_order_release);
    requested.store(0u, std::memory_order_release);
}
}
